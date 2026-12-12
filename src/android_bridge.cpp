// SPDX-License-Identifier: GPL-2.0-or-later
// Android entry point (SDL_main), Snapdragon Adreno Turnip driver loader (libadrenotools),
// logcat redirection, storage path discovery, and first-run Vulkan/UI setup loop.
#if defined(__ANDROID__)

#include <android/log.h>
#include <jni.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <vulkan/vulkan.h>

#include <atomic>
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
#include "android_builder.h"
#include "guest_cpu.h"
#include "prepare_boot.h"

#if defined(VW_HAS_ADRENOTOOLS) && defined(__aarch64__)
#include <adrenotools/driver.h>
#endif

extern "C" int vwport_main(int argc, char** argv);

namespace {

constexpr const char* kLogTag = "UnicornOverlord";

void StartLogcatRedirect() {
    int pipe_fd[2];
    if (pipe(pipe_fd) != 0) return;
    dup2(pipe_fd[1], STDOUT_FILENO);
    dup2(pipe_fd[1], STDERR_FILENO);
    if (pipe_fd[1] != STDOUT_FILENO && pipe_fd[1] != STDERR_FILENO) {
        close(pipe_fd[1]);
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    std::thread([fd = pipe_fd[0]]() {
        char buf[1024];
        std::string line;
        for (;;) {
            ssize_t n = read(fd, buf, sizeof(buf));
            if (n <= 0) break;
            for (ssize_t i = 0; i < n; ++i) {
                if (buf[i] == '\n') {
                    __android_log_write(ANDROID_LOG_INFO, kLogTag, line.c_str());
                    line.clear();
                } else {
                    line.push_back(buf[i]);
                }
            }
        }
        if (!line.empty()) __android_log_write(ANDROID_LOG_INFO, kLogTag, line.c_str());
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

void LaunchAndroidGameFolderPicker() {
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    if (!env) return;
    jclass cls = env->FindClass("com/vwport/unicornoverlord/UnicornActivity");
    if (!cls) {
        env->ExceptionClear();
        return;
    }
    jmethodID mid = env->GetStaticMethodID(cls, "launchGameFolderPicker", "()V");
    if (mid) env->CallStaticVoidMethod(cls, mid);
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
}

std::string ReadSavedGameDir(const std::string& user_dir) {
    FILE* f = std::fopen((user_dir + "/game_dir.txt").c_str(), "rb");
    if (!f) return {};
    char buf[1024]{};
    const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    std::string s(buf, n);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

void LaunchAndroidTurnipPicker() {
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    if (!env) return;
    jclass cls = env->FindClass("com/vwport/unicornoverlord/UnicornActivity");
    if (!cls) {
        env->ExceptionClear();
        return;
    }
    jmethodID mid = env->GetStaticMethodID(cls, "launchTurnipPicker", "()V");
    if (mid) env->CallStaticVoidMethod(cls, mid);
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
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
        __android_log_print(ANDROID_LOG_WARN, kLogTag,
                            "adrenotools_open_libvulkan failed for %s; falling back to system driver",
                            driver_path.c_str());
        g_driver_status = "Turnip load failed; using system driver";
        return;
    }
    auto proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(handle, "vkGetInstanceProcAddr"));
    if (proc) {
        g_custom_vk_get_instance_proc_addr = proc;
        g_driver_status = "Custom Adreno Turnip driver loaded: " + driver_name;
        __android_log_print(ANDROID_LOG_INFO, kLogTag, "%s", g_driver_status.c_str());
    }
#else
    (void)base_dir;
    g_driver_status = "System Vulkan driver (non-arm64 or adrenotools disabled)";
#endif
}

// First-run / setup mode when boot.bin has not been copied to the device yet:
// initializes the real Vulkan window, presenter, and ImGui overlay so GPU compatibility,
// Adreno/Turnip driver status, and swapchain presentation are verified live.
int RunSetupMode(const std::string& base_dir, const std::string& game_dir, const std::string& user_dir,
                 const std::string& prepared_info, const std::string& boot_linked_path) {
    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                        "Setup mode: game_dir=%s | %s", game_dir.c_str(), prepared_info.c_str());
    VwGpuConfig cfg{};
    cfg.title = "Unicorn Overlord (Android)";
    cfg.serial = "CUSA36381";
    cfg.user_dir = user_dir.c_str();
    cfg.sdk_version = 0x09000000u;
    cfg.psf_attributes = 0;
    cfg.width = 1920;
    cfg.height = 1080;

    if (vwgpu_init(&cfg) != 0) {
        __android_log_print(ANDROID_LOG_ERROR, kLogTag, "vwgpu_init failed in Android setup mode");
        return 1;
    }

    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                        "Vulkan presenter initialized cleanly! Driver: %s | CPU: %s | BaseDir: %s",
                        g_driver_status.c_str(), guest_cpu_aot_status(), base_dir.c_str());

    const std::string turnip_path = base_dir + "/drivers/libvulkan_freedreno.so";
    const std::string native_lib_dir = GetAndroidNativeLibDir();
    const std::string worker_exe = native_lib_dir + "libuorecomp.so";
    const std::string out_aot_dir = boot_linked_path.substr(0, boot_linked_path.rfind('/')) + "/aot";
    EnsureDir(out_aot_dir);
    const std::string out_aot_so = out_aot_dir + "/libuoaot.so";
    std::string status_line = prepared_info;

    auto open_setup_dialog = [&]() {
        const std::string saved_dir = ReadSavedGameDir(user_dir);
        const std::string active_game_dir = saved_dir.empty() ? game_dir : saved_dir;
        VwBuildSnapshot snap{};
        vw_builder_snapshot(&snap);
        const bool has_boot = FileExists(boot_linked_path);
        const bool has_worker = FileExists(worker_exe);

        const std::string item0 = "Select Game Folder (PS4 Dump)  [" + active_game_dir + "]";
        std::string item1;
        if (snap.state == VW_BUILD_RUNNING) {
            char pbuf[192];
            std::snprintf(pbuf, sizeof(pbuf), "Building Native ARM64 Code: %d%% (%s) — Tap to Pause",
                          int(snap.fraction * 100.0f), snap.stage);
            item1 = pbuf;
        } else if (has_boot && has_worker) {
            item1 = "Build Native ARM64 Code on This Phone (keep charger connected)";
        } else if (has_boot) {
            item1 = "Boot Ready! Place aot/libuoaot.so in game/aot/ (on-device compiler pending)";
        } else {
            item1 = "Status: " + status_line;
        }
        const std::string item2 = "Import Custom Mesa Turnip Driver (.zip or .so)";
        const std::string item3 = FileExists(turnip_path)
            ? "Reset to System Adreno Driver (remove custom Turnip)"
            : ("Driver: " + g_driver_status);
        const std::string item4 = "Tap 'Menu' (top-right) for FSR 1, Anime4K, FPS limit & touch controls";
        const char* items[5] = {item0.c_str(), item1.c_str(), item2.c_str(), item3.c_str(), item4.c_str()};
        vwgpu_choice_begin("Unicorn Overlord (Android / Adreno)", items, nullptr, 5, 0);
    };
    open_setup_dialog();

    // Keep presenting the Vulkan swapchain + ImGui setup dialog at 60 Hz until the activity ends.
    int frames = 0;
    for (;;) {
        vwgpu_present_frame();
        ++frames;
        if (frames == 1 || frames == 60) {
            __android_log_print(ANDROID_LOG_INFO, kLogTag,
                                "Android Vulkan presenter heartbeat: frame %d presented", frames);
        }
        VwBuildSnapshot snap{};
        vw_builder_snapshot(&snap);
        if (snap.state == VW_BUILD_RUNNING && (frames % 30) == 0) {
            open_setup_dialog();
        }
        const int picked = vwgpu_choice_poll();
        if (picked == 0) {
            LaunchAndroidGameFolderPicker();
            open_setup_dialog();
        } else if (picked == 1) {
            if (snap.state == VW_BUILD_RUNNING) {
                vw_builder_cancel();
            } else if (FileExists(boot_linked_path) && FileExists(worker_exe)) {
                const std::string saved_dir = ReadSavedGameDir(user_dir);
                const std::string active_game_dir = saved_dir.empty() ? game_dir : saved_dir;
                if (active_game_dir != game_dir) { open_setup_dialog(); continue; }
                vw_builder_start(worker_exe.c_str(), boot_linked_path.c_str(), active_game_dir.c_str(),
                                 (base_dir + "/bundle").c_str(), (base_dir + "/variants").c_str(),
                                 out_aot_so.c_str(), 4);
            }
            open_setup_dialog();
        } else if (picked == 2) {
            LaunchAndroidTurnipPicker();
            open_setup_dialog();
        } else if (picked == 3 && FileExists(turnip_path)) {
            std::remove(turnip_path.c_str());
            g_driver_status = "Custom Turnip removed; restart app to use system driver";
            open_setup_dialog();
        } else if (picked >= 0 || picked == -2) {
            open_setup_dialog();
        }
        SDL_Delay(16);
    }
}

} // namespace

extern "C" PFN_vkGetInstanceProcAddr vw_android_custom_vk_proc_addr(void) {
    return g_custom_vk_get_instance_proc_addr;
}

int SDL_main(int argc, char* argv[]) {
    (void)argc;
    (void)argv;
    StartLogcatRedirect();

    const char* ext = SDL_GetAndroidExternalStoragePath();
    const char* intr = SDL_GetAndroidInternalStoragePath();
    const std::string base_dir = (ext && *ext) ? ext : ((intr && *intr) ? intr : "/data/local/tmp/unicorn_overlord");
    const std::string default_game_dir = base_dir + "/game";
    const std::string user_dir = base_dir + "/user";
    const std::string saved_game_dir = ReadSavedGameDir(user_dir);
    const std::string game_dir = saved_game_dir.empty() ? default_game_dir : saved_game_dir;
    const std::string config_path = user_dir + "/vw.ini";
    EnsureDir(base_dir);
    EnsureDir(default_game_dir);
    EnsureDir(user_dir);
    EnsureDir(base_dir + "/drivers");
    EnsureDir(base_dir + "/mods");
    EnsureDir(base_dir + "/dlc");
    EnsureDir(base_dir + "/languages");
    EnsureDir(base_dir + "/logs");

    // Ensure vw.ini, mods, DLC, and logs resolve to writable app storage instead of '/'.
    setenv("VW_CONFIG", config_path.c_str(), 0);
    setenv("VW_DATA_DIR", base_dir.c_str(), 0);
    setenv("VW_MODS_DIR", (base_dir + "/mods").c_str(), 0);
    setenv("VW_DLC_DIR", (base_dir + "/dlc").c_str(), 0);
    setenv("VW_LOG_DIR", (base_dir + "/logs").c_str(), 0);
    (void)chdir(base_dir.c_str());

    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                        "Unicorn Overlord Android starting (arch=%s, base=%s)",
#if defined(__aarch64__)
                        "arm64-v8a",
#elif defined(__x86_64__)
                        "x86_64",
#else
                        "unknown",
#endif
                        base_dir.c_str());

    TryLoadCustomAdrenoDriver(base_dir);

    // A PKG replacement must never inherit boot data or native code from an older install.
    const bool packaged = game_dir.rfind(base_dir + "/packages/install-", 0) == 0;
    const std::string prepared = packaged ? game_dir.substr(0, game_dir.rfind('/')) : user_dir;
    const std::string boot_linked = prepared + "/boot-linked.bin";
    const std::string content_bin = prepared + "/content.bin";
    const std::string package_aot = prepared + "/aot/libuoaot.so";
    if (packaged) setenv("VW_AOT_LIB", package_aot.c_str(), 1);
    std::string prep_status = "Select your PS4 dump folder containing eboot.bin + sce_module/";

    if (!FileExists(boot_linked) && FileExists(game_dir + "/eboot.bin")) {
        VwPrepareRequest preq{};
        preq.game_dir = game_dir.c_str();
        preq.out_boot_path = boot_linked.c_str();
        preq.out_content_path = content_bin.c_str();
        VwPrepareResult pres{};
        char perr[256]{};
        __android_log_print(ANDROID_LOG_INFO, kLogTag, "Preparing G3PROBE5 boot-linked.bin on-device from %s",
                            game_dir.c_str());
        if (vw_prepare_game_boot(&preq, &pres, perr, sizeof(perr))) {
            __android_log_print(ANDROID_LOG_INFO, kLogTag,
                                "Prepared %s (%s/%s): %llu bytes, %u PRXs, %u bindings, fs->gs=%u, ret=%d",
                                pres.title_id, pres.app_ver, pres.version,
                                static_cast<unsigned long long>(pres.image_size),
                                pres.module_count, pres.binding_count, pres.fs_patched, pres.init_env_is_ret);
            prep_status = std::string("Prepared ") + pres.title_id + " (" + pres.app_ver + ")";
        } else {
            __android_log_print(ANDROID_LOG_ERROR, kLogTag, "On-device prepare failed: %s", perr);
            prep_status = std::string("Prepare error: ") + perr;
        }
    }

    const std::string boot_to_run = FileExists(boot_linked) ? boot_linked : (game_dir + "/boot.bin");
    const bool has_boot = FileExists(boot_to_run);
    const bool has_aot =
#if defined(__aarch64__)
        packaged ? FileExists(package_aot) :
        FileExists(game_dir + "/aot/libuoaot.so") || FileExists(user_dir + "/aot/libuoaot.so") ||
        (std::getenv("VW_AOT_LIB") && FileExists(std::getenv("VW_AOT_LIB")));
#else
        true;
#endif
    if (!has_boot || !has_aot) {
        return RunSetupMode(base_dir, game_dir, user_dir, prep_status, boot_linked);
    }

    std::vector<std::string> arg_storage = {
        "vwport",
        boot_to_run,
        "--app0", game_dir,
        "--user", user_dir,
        "--timeout", "0"
    };
    if (FileExists(content_bin)) {
        arg_storage.push_back("--content");
        arg_storage.push_back(content_bin);
    }
    std::vector<char*> c_argv;
    c_argv.reserve(arg_storage.size() + 1);
    for (auto& s : arg_storage) c_argv.push_back(s.data());
    c_argv.push_back(nullptr);

    return vwport_main(static_cast<int>(arg_storage.size()), c_argv.data());
}

#endif /* __ANDROID__ */
