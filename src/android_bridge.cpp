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

} // namespace

extern "C" PFN_vkGetInstanceProcAddr vw_android_custom_vk_proc_addr(void) {
    return g_custom_vk_get_instance_proc_addr;
}

int SDL_main(int argc, char* argv[]) {
    // SDL prepends argv[0] to the two paths provided by UnicornActivity.
    if (argc != 3 || !argv[1][0] || !argv[2][0]) return 1;
    const std::string game_dir = argv[1], prepared = argv[2];
    const std::string boot_to_run = prepared + "/boot-linked.bin";
    const std::string content_bin = prepared + "/content.bin";
#if defined(__aarch64__)
    const std::string aot = prepared + "/libuoaot.so";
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
    StartLogcatRedirect();

    const char* ext = SDL_GetAndroidExternalStoragePath();
    const char* intr = SDL_GetAndroidInternalStoragePath();
    const std::string base_dir = (ext && *ext) ? ext : ((intr && *intr) ? intr : "/data/local/tmp/unicorn_overlord");
    const std::string user_dir = base_dir + "/user";
    const std::string config_path = user_dir + "/vw.ini";
    EnsureDir(base_dir);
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
