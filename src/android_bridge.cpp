// SPDX-License-Identifier: GPL-2.0-or-later
// Android entry point (SDL_main), Snapdragon Adreno Turnip driver loader (libadrenotools),
// logcat redirection, storage path discovery, and verified game launch.
#if defined(__ANDROID__)

#include <android/log.h>
#include <jni.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <vulkan/vulkan.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "../gpu/vwgpu.h"
#include "guest_cpu.h"

#if defined(VW_HAS_ADRENOTOOLS) && defined(__aarch64__)
#include <adrenotools/driver.h>
#endif

extern "C" int vwport_main(int argc, char** argv);

namespace {

constexpr const char* kLogTag = "UnicornOverlord";
std::atomic<int> g_log_fd{-1};

void WriteAllFd(int fd, const char* data, size_t len) {
    while (len > 0) {
        ssize_t n = write(fd, data, len);
        if (n <= 0) break;
        data += n;
        len -= static_cast<size_t>(n);
    }
}

int TakeAndroidLogFd() {
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    if (!env) return -1;
    jclass cls = env->FindClass("com/vwport/unicornoverlord/UnicornActivity");
    if (!cls) {
        env->ExceptionClear();
        return -1;
    }
    jmethodID mid = env->GetStaticMethodID(cls, "takeLogFd", "()I");
    int fd = -1;
    if (mid) {
        fd = static_cast<int>(env->CallStaticIntMethod(cls, mid));
    }
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
    return fd;
}

std::string GetAndroidLogDir() {
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    if (!env) return {};
    jclass cls = env->FindClass("com/vwport/unicornoverlord/UnicornActivity");
    if (!cls) {
        env->ExceptionClear();
        return {};
    }
    jmethodID mid = env->GetStaticMethodID(cls, "getLogDirPath", "()Ljava/lang/String;");
    std::string out;
    if (mid) {
        auto jstr = static_cast<jstring>(env->CallStaticObjectMethod(cls, mid));
        if (jstr) {
            const char* chars = env->GetStringUTFChars(jstr, nullptr);
            if (chars) {
                out = chars;
                env->ReleaseStringUTFChars(jstr, chars);
            }
            env->DeleteLocalRef(jstr);
        }
    }
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
    return out;
}

void StartLogcatRedirect() {
    const int log_fd = TakeAndroidLogFd();
    if (log_fd >= 0) {
        g_log_fd.store(log_fd, std::memory_order_release);
    }
    int pipe_fd[2];
    if (pipe(pipe_fd) != 0) return;
    dup2(pipe_fd[1], STDOUT_FILENO);
    dup2(pipe_fd[1], STDERR_FILENO);
    if (pipe_fd[1] != STDOUT_FILENO && pipe_fd[1] != STDERR_FILENO) {
        close(pipe_fd[1]);
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    const auto start_tp = std::chrono::steady_clock::now();
    std::thread([fd = pipe_fd[0], start_tp]() {
        char buf[1024];
        std::string line;
        auto emit_line = [&](const std::string& text) {
            __android_log_write(ANDROID_LOG_INFO, kLogTag, text.c_str());
            const int file_fd = g_log_fd.load(std::memory_order_acquire);
            if (file_fd >= 0) {
                const double sec = std::chrono::duration<double>(
                    std::chrono::steady_clock::now() - start_tp).count();
                char prefix[32];
                const int plen = std::snprintf(prefix, sizeof(prefix), "[%8.3f] ", sec);
                if (plen > 0) WriteAllFd(file_fd, prefix, static_cast<size_t>(plen));
                WriteAllFd(file_fd, text.data(), text.size());
                WriteAllFd(file_fd, "\n", 1);
            }
        };
        for (;;) {
            ssize_t n = read(fd, buf, sizeof(buf));
            if (n <= 0) break;
            for (ssize_t i = 0; i < n; ++i) {
                if (buf[i] == '\n') {
                    emit_line(line);
                    line.clear();
                } else {
                    line.push_back(buf[i]);
                }
            }
        }
        if (!line.empty()) emit_line(line);
        close(fd);
    }).detach();
}

bool FileExists(const std::string& path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0;
}

void EnsureDir(const std::string& path) {
    mkdir(path.c_str(), 0755);
}

std::string GetAndroidNativeLibDir() {
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    if (!env) return {};
    jclass cls = env->FindClass("com/vwport/unicornoverlord/UnicornActivity");
    if (!cls) {
        env->ExceptionClear();
        return {};
    }
    jmethodID mid = env->GetStaticMethodID(cls, "getNativeLibDirPath", "()Ljava/lang/String;");
    std::string out;
    if (mid) {
        auto jstr = static_cast<jstring>(env->CallStaticObjectMethod(cls, mid));
        if (jstr) {
            const char* chars = env->GetStringUTFChars(jstr, nullptr);
            if (chars) {
                out = chars;
                env->ReleaseStringUTFChars(jstr, chars);
            }
            env->DeleteLocalRef(jstr);
        }
    }
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
    if (!out.empty() && out.back() != '/') out.push_back('/');
    return out;
}

PFN_vkGetInstanceProcAddr g_custom_vk_get_instance_proc_addr = nullptr;
std::string g_driver_status = "System Vulkan driver";

void TryLoadCustomAdrenoDriver(const std::string& base_dir) {
#if defined(VW_HAS_ADRENOTOOLS) && defined(__aarch64__)
    // VW_TURNIP_DRIVER: optional absolute path to a custom Mesa Turnip libvulkan_freedreno.so.
    std::string driver_path;
    if (const char* env = std::getenv("VW_TURNIP_DRIVER"); env && *env && FileExists(env)) {
        driver_path = env;
    } else {
        const std::string candidate = base_dir + "/drivers/libvulkan_freedreno.so";
        if (FileExists(candidate)) driver_path = candidate;
    }
    if (driver_path.empty()) {
        g_driver_status = "System Adreno Vulkan driver (tap Import Turnip Driver to load Mesa Turnip)";
        std::printf("Vulkan: %s\n", g_driver_status.c_str());
        return;
    }
    const size_t slash = driver_path.find_last_of('/');
    const std::string driver_dir = slash != std::string::npos ? driver_path.substr(0, slash + 1) : (base_dir + "/drivers/");
    const std::string driver_name = slash != std::string::npos ? driver_path.substr(slash + 1) : driver_path;
    const std::string tmp_dir = base_dir + "/adreno_tmp/";
    EnsureDir(tmp_dir);

    // Prefer ApplicationInfo.nativeLibraryDir for libadrenotools hook libs, falling back to dladdr.
    std::string hook_dir = GetAndroidNativeLibDir();
    if (hook_dir.empty()) {
        Dl_info dl{};
        if (dladdr(reinterpret_cast<void*>(&TryLoadCustomAdrenoDriver), &dl) && dl.dli_fname) {
            std::string self_path(dl.dli_fname);
            size_t s = self_path.find_last_of('/');
            if (s != std::string::npos) hook_dir = self_path.substr(0, s + 1);
        }
    }

    std::printf("Vulkan: loading custom driver %s (hook_dir=%s, tmp_dir=%s)\n",
                driver_path.c_str(), hook_dir.c_str(), tmp_dir.c_str());
    void* handle = adrenotools_open_libvulkan(
        RTLD_NOW,
        ADRENOTOOLS_DRIVER_CUSTOM,
        tmp_dir.c_str(),
        hook_dir.c_str(),
        driver_dir.c_str(),
        driver_name.c_str(),
        nullptr,
        nullptr);
    if (!handle) {
        const char* err = dlerror();
        std::printf("Vulkan: adrenotools_open_libvulkan failed for %s (%s); falling back to system driver\n",
                    driver_path.c_str(), err ? err : "unknown error");
        g_driver_status = "Turnip load failed; using system driver";
        return;
    }
    auto proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(handle, "vkGetInstanceProcAddr"));
    if (proc) {
        g_custom_vk_get_instance_proc_addr = proc;
        g_driver_status = "Custom Adreno Turnip driver loaded: " + driver_name;
        std::printf("Vulkan: %s\n", g_driver_status.c_str());
    } else {
        std::printf("Vulkan: custom driver %s has no vkGetInstanceProcAddr; falling back to system driver\n",
                    driver_name.c_str());
    }
#else
    (void)base_dir;
    g_driver_status = "System Vulkan driver (non-arm64 or adrenotools disabled)";
#endif
}

} // namespace

extern "C" PFN_vkGetInstanceProcAddr vw_android_custom_vk_proc_addr(void) {
    return g_custom_vk_get_instance_proc_addr;
}

// Async-signal-safe direct write into Downloads/UnicornOverlord/last_run.log for fatal crashes.
extern "C" void vw_android_log_crash(const char* text) {
    if (!text) return;
    const size_t len = std::strlen(text);
    const int fd = g_log_fd.load(std::memory_order_acquire);
    if (fd >= 0 && len > 0) {
        WriteAllFd(fd, text, len);
        if (text[len - 1] != '\n') WriteAllFd(fd, "\n", 1);
        (void)fsync(fd);
    }
}

// The launcher runs in another process. Keep this dialog alive until acknowledged
// before the game process exits, including failures before the first frame.
extern "C" void vw_android_launch_error(const char* message) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "Launch failed: %s", message);
    vw_android_log_crash("Launch failed: ");
    vw_android_log_crash(message);
    std::string body = std::string(message ? message : "Unknown error")
                       + "\n\nLog saved to Downloads/UnicornOverlord/last_run.txt";
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Unicorn Overlord could not start", body.c_str(), nullptr);
}

// Wait at frame boundaries, outside the recorder and Vulkan queue locks.
// The event pump must remain free to process resume and surface recreation.
static std::atomic<bool> game_visible{true};

extern "C" JNIEXPORT void JNICALL
Java_com_vwport_unicornoverlord_UnicornActivity_setGameVisible(JNIEnv*, jclass, jboolean visible) {
    game_visible.store(visible != JNI_FALSE);
    if (visible) game_visible.notify_all();
}

extern "C" void vw_android_wait_visible(void) {
    if (!game_visible.load(std::memory_order_relaxed)) game_visible.wait(false);
}

int SDL_main(int argc, char* argv[]) {
    // SDL prepends argv[0] to the two paths provided by UnicornActivity.
    if (argc != 3 || !argv[1][0] || !argv[2][0]) return 1;
    const std::string game_dir = argv[1], prepared = argv[2];
    StartLogcatRedirect();
    const std::string boot_to_run = prepared + "/boot-linked.bin";
    const std::string mission = prepared + "/mission.pchtxt";
    if (FileExists(mission)) setenv("VW_MISSION_PATCH", mission.c_str(), 1);
    else unsetenv("VW_MISSION_PATCH");
    const std::string content_bin = prepared + "/content.bin";
#if defined(__aarch64__)
    const std::string aot = prepared + (FileExists(mission) ? "/slots-v1/libuoaot.so" : "/libuoaot.so");
    if (!guest_cpu_load_aot(aot.c_str())) {
        __android_log_print(ANDROID_LOG_ERROR, kLogTag, "%s", guest_cpu_aot_status());
        auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
        auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
        if (env && activity) {
            jmethodID method = env->GetMethodID(env->GetObjectClass(activity), "buildError", "(Ljava/lang/String;)V");
            if (method) env->CallVoidMethod(activity, method, env->NewStringUTF(guest_cpu_aot_status()));
            env->DeleteLocalRef(activity);
        }
        return 1;
    }
    setenv("VW_AOT_LIB", aot.c_str(), 1);
#endif

    const char* ext = SDL_GetAndroidExternalStoragePath();
    const char* intr = SDL_GetAndroidInternalStoragePath();
    const std::string base_dir = (ext && *ext) ? ext : ((intr && *intr) ? intr : "/data/local/tmp/unicorn_overlord");
    const std::string user_dir = base_dir + "/user";
    const std::string config_path = user_dir + "/vw.ini";
    setenv("VW_TROPHY_DIR", intr && *intr ? intr : user_dir.c_str(), 1);
    EnsureDir(base_dir);
    EnsureDir(user_dir);
    EnsureDir(base_dir + "/drivers");
    EnsureDir(base_dir + "/mods");
    EnsureDir(base_dir + "/dlc");
    EnsureDir(base_dir + "/languages");

    const std::string log_dir = GetAndroidLogDir();
    const std::string resolved_log_dir = !log_dir.empty() ? log_dir : "/storage/emulated/0/Download/UnicornOverlord";

    // Ensure vw.ini, mods, DLC, and logs resolve to writable storage (logs go to public Downloads).
    setenv("VW_CONFIG", config_path.c_str(), 0);
    setenv("VW_DATA_DIR", base_dir.c_str(), 0);
    setenv("VW_MODS_DIR", (base_dir + "/mods").c_str(), 0);
    setenv("VW_DLC_DIR", (base_dir + "/dlc").c_str(), 0);
    setenv("VW_LOG_DIR", resolved_log_dir.c_str(), 1);
    if (FileExists(user_dir + "/music-trace.enabled")) setenv("VW_MUSIC_TRACE", "1", 0);
    (void)chdir(base_dir.c_str());

    std::printf("Unicorn Overlord Android starting (arch=%s, base=%s, logs=%s, page_size=%ld)\n",
#if defined(__aarch64__)
                "arm64-v8a",
#elif defined(__x86_64__)
                "x86_64",
#else
                "unknown",
#endif
                base_dir.c_str(), resolved_log_dir.c_str(), sysconf(_SC_PAGESIZE));

    TryLoadCustomAdrenoDriver(intr && *intr ? intr : base_dir);

    std::vector<std::string> arg_storage = {
        "vwport",
        boot_to_run,
        "--app0", game_dir,
        "--user", user_dir,
        "--timeout", "0"
    };
    if (FileExists(content_bin)) {
        arg_storage.push_back("--content-profile");
        arg_storage.push_back(content_bin);
    }
    std::vector<char*> c_argv;
    c_argv.reserve(arg_storage.size() + 1);
    for (auto& s : arg_storage) c_argv.push_back(s.data());
    c_argv.push_back(nullptr);

    return vwport_main(static_cast<int>(arg_storage.size()), c_argv.data());
}

#endif /* __ANDROID__ */
