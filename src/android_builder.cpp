// SPDX-License-Identifier: GPL-2.0-or-later
// On-device AOT builder orchestrator (Bloodborne-Android libbbrecomp.so protocol).
#include "android_builder.h"

#include <algorithm>
#include <cerrno>
#ifdef __ANDROID__
#include <sys/prctl.h>
#endif
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <signal.h>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

std::mutex g_build_mutex;
VwBuildSnapshot g_snap{};
std::atomic<pid_t> g_worker_pid{0};
std::atomic<bool> g_cancel_requested{false};

// Weighted stage progress matching Bloodborne-android-rebuild-tool arm64/README-ANDROID.md:
// scan 1%, discover 2%, lift 2%, compile 93%, variants 1%, link 1%.
float ComputeWeightedFraction(const char* stage, uint64_t done, uint64_t total) {
    const float local = (total > 0) ? std::clamp(float(done) / float(total), 0.0f, 1.0f) : 0.0f;
    if (std::strcmp(stage, "scan") == 0) return 0.00f + 0.01f * local;
    if (std::strcmp(stage, "discover") == 0) return 0.01f + 0.02f * local;
    if (std::strcmp(stage, "lift") == 0) return 0.03f + 0.02f * local;
    if (std::strcmp(stage, "compile") == 0) return 0.05f + 0.93f * local;
    if (std::strcmp(stage, "variants") == 0) return 0.98f + 0.01f * local;
    if (std::strcmp(stage, "link") == 0 || std::strcmp(stage, "json") == 0) return 0.99f + 0.01f * local;
    if (std::strcmp(stage, "done") == 0) return 1.00f;
    return local;
}

} // namespace

extern "C" int vw_builder_parse_line(const char* line, VwBuildSnapshot* snap) {
    if (!line || !snap) return 0;
    // Accept both UOR-* (Unicorn Overlord) and BBR-* (upstream Bloodborne-android-rebuild-tool).
    if (std::strncmp(line, "UOR-PROGRESS ", 13) == 0 || std::strncmp(line, "BBR-PROGRESS ", 13) == 0) {
        char st[32]{};
        unsigned long long d = 0, t = 0;
        if (std::sscanf(line + 13, "%31s %llu %llu", st, &d, &t) == 3) {
            std::snprintf(snap->stage, sizeof(snap->stage), "%s", st);
            snap->done = d;
            snap->total = t;
            snap->fraction = ComputeWeightedFraction(st, d, t);
            std::snprintf(snap->message, sizeof(snap->message), "Building native ARM64 code: %s (%llu/%llu)",
                          st, d, t);
            return 1;
        }
        return 0;
    }
    if (std::strncmp(line, "UOR-ERROR ", 10) == 0 || std::strncmp(line, "BBR-ERROR ", 10) == 0) {
        std::snprintf(snap->message, sizeof(snap->message), "%s", line + 10);
        snap->state = VW_BUILD_FAILED;
        return 1;
    }
    if (std::strncmp(line, "UOR-DONE ", 9) == 0 || std::strncmp(line, "BBR-DONE ", 9) == 0) {
        int rc = 1;
        std::sscanf(line + 9, "%d", &rc);
        snap->exit_code = rc;
        if (rc == 0) {
            snap->state = VW_BUILD_SUCCEEDED;
            snap->fraction = 1.0f;
            std::snprintf(snap->stage, sizeof(snap->stage), "done");
            std::snprintf(snap->message, sizeof(snap->message), "Native ARM64 build complete!");
        } else if (rc == 130 || rc == 143) {
            snap->state = VW_BUILD_CANCELLED;
            std::snprintf(snap->message, sizeof(snap->message), "Build paused (completed shards saved for resume)");
        } else {
            snap->state = VW_BUILD_FAILED;
            if (!snap->message[0]) {
                std::snprintf(snap->message, sizeof(snap->message), "Builder exited with code %d", rc);
            }
        }
        return 1;
    }
    return 0;
}

extern "C" int vw_builder_start(const char* worker_exe, const char* boot_path, const char* game_dir,
                                const char* bundle_dir, const char* variants_dir,
                                const char* out_so_path, int jobs) {
    if (!worker_exe || !*worker_exe || !boot_path || !*boot_path || !game_dir || !*game_dir ||
        !out_so_path || !*out_so_path) {
        return 0;
    }
    {
        std::lock_guard<std::mutex> lk(g_build_mutex);
        if (g_snap.state == VW_BUILD_RUNNING) return 0;
        std::memset(&g_snap, 0, sizeof(g_snap));
        g_cancel_requested.store(false, std::memory_order_release);
        g_snap.state = VW_BUILD_RUNNING;
        std::snprintf(g_snap.stage, sizeof(g_snap.stage), "starting");
        std::snprintf(g_snap.message, sizeof(g_snap.message), "Starting on-device ARM64 recompiler...");
    }

    std::vector<std::string> args = {
        worker_exe,
        "--boot", boot_path,
        // --game-dir also generates Bloodborne metadata requiring libbbcpu.so.
        // Our dispatcher lives in libmain.so and the launcher owns build metadata.
        "--elf", std::string(game_dir) + "/eboot.bin",
        "--prx-dir", std::string(game_dir) + "/sce_module",
        "--so", out_so_path,
        "--jobs", std::to_string(std::clamp(jobs, 1, 8)),
        "--shards", "64",
        "-O1",
        "--no-nice",
        "--progress",
        "--resume",
        "--clean-work",
    };
    if (bundle_dir && *bundle_dir) {
        args.push_back("--bundle-dir");
        args.push_back(bundle_dir);
    }
    if (variants_dir && *variants_dir) {
        args.push_back("--variants");
        args.push_back(variants_dir);
    }

    std::thread([args = std::move(args)]() mutable {
        int pipe_fd[2];
        if (pipe(pipe_fd) != 0) {
            std::lock_guard<std::mutex> lk(g_build_mutex);
            g_snap.state = VW_BUILD_FAILED;
            std::snprintf(g_snap.message, sizeof(g_snap.message), "pipe() failed");
            return;
        }
        std::vector<char*> c_argv;
        for (auto& s : args) c_argv.push_back(s.data());
        c_argv.push_back(nullptr);
#ifdef __ANDROID__
        const pid_t parent = getpid();
#endif
        const pid_t pid = fork();
        if (pid < 0) {
            close(pipe_fd[0]);
            close(pipe_fd[1]);
            std::lock_guard<std::mutex> lk(g_build_mutex);
            g_snap.state = VW_BUILD_FAILED;
            std::snprintf(g_snap.message, sizeof(g_snap.message), "fork() failed");
            return;
        }
        if (pid == 0) {
#ifdef __ANDROID__
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            if (getppid() != parent) _exit(143);
#endif
            close(pipe_fd[0]);
            dup2(pipe_fd[1], STDOUT_FILENO);
            dup2(pipe_fd[1], STDERR_FILENO);
            close(pipe_fd[1]);
            execv(c_argv[0], c_argv.data());
            static constexpr char msg[] = "UOR-ERROR Cannot execute the packaged compiler.\n";
            (void)write(STDERR_FILENO, msg, sizeof(msg) - 1);
            _exit(127);
        }
        close(pipe_fd[1]);
        g_worker_pid.store(pid, std::memory_order_release);

        if (g_cancel_requested.load(std::memory_order_acquire)) kill(pid, SIGTERM);
        // A DONE line can arrive before the worker has closed its output.
        // Publish terminal state only after waitpid has reaped the process.
        VwBuildSnapshot result{};
        result.state = VW_BUILD_RUNNING;
        char buf[1024];
        std::string line;
        for (;;) {
            const ssize_t n = read(pipe_fd[0], buf, sizeof(buf));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            for (ssize_t i = 0; i < n; ++i) {
                if (buf[i] == '\n') {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (result.state == VW_BUILD_RUNNING && vw_builder_parse_line(line.c_str(), &result)
                        && result.state == VW_BUILD_RUNNING) {
                        std::lock_guard<std::mutex> lk(g_build_mutex);
                        g_snap = result;
                    }
                    line.clear();
                } else {
                    line.push_back(buf[i]);
                }
            }
        }
        close(pipe_fd[0]);
        int status = 0;
        while (waitpid(pid, &status, 0) < 0) { if (errno != EINTR) { status = -1; break; } }
        g_worker_pid.store(0, std::memory_order_release);

        std::lock_guard<std::mutex> lk(g_build_mutex);
        if (g_cancel_requested.load(std::memory_order_acquire) || result.state == VW_BUILD_CANCELLED) {
            g_snap.state = VW_BUILD_CANCELLED;
            std::snprintf(g_snap.message, sizeof(g_snap.message), "Build paused");
        } else if (result.state == VW_BUILD_FAILED) {
            g_snap = result;
        } else if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
            g_snap.state = VW_BUILD_SUCCEEDED;
            g_snap.fraction = 1.0f;
            std::snprintf(g_snap.message, sizeof(g_snap.message), "Native ARM64 build complete!");
        } else {
            g_snap.state = VW_BUILD_FAILED;
            g_snap.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            std::snprintf(g_snap.message, sizeof(g_snap.message),
                          "Builder stopped unexpectedly (status %d)", g_snap.exit_code);
        }
    }).detach();
    return 1;
}

extern "C" void vw_builder_cancel(void) {
    g_cancel_requested.store(true, std::memory_order_release);
    const pid_t pid = g_worker_pid.load(std::memory_order_acquire);
    if (pid > 0) kill(pid, SIGTERM);
}

extern "C" void vw_builder_snapshot(VwBuildSnapshot* out) {
    if (!out) return;
    std::lock_guard<std::mutex> lk(g_build_mutex);
    *out = g_snap;
}
