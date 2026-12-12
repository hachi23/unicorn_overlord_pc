// SPDX-License-Identifier: GPL-2.0-or-later
#include <jni.h>
#include <cstring>
#include <fstream>
#include <string>
#include "android_builder.h"
#include "prepare_boot.h"

namespace {
std::string text(JNIEnv* env, jstring value) {
    const char* s = env->GetStringUTFChars(value, nullptr);
    if (!s) return {};
    std::string result(s);
    env->ReleaseStringUTFChars(value, s);
    return result;
}

void fail(JNIEnv* env, const char* message) {
    env->ThrowNew(env->FindClass("java/io/IOException"), message);
}
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_vwport_unicornoverlord_LauncherSession_prepare(
        JNIEnv* env, jobject, jstring source, jstring output) {
    const auto game = text(env, source), dir = text(env, output);
    for (auto name : {"Unicorn.CPK", "UnicornPatch.CPK"}) {
        std::ifstream file(game + "/" + name, std::ios::binary);
        char magic[4];
        if (!file.read(magic, 4) || std::memcmp(magic, "CPK ", 4)) {
            fail(env, (std::string("Missing or invalid ") + name + ". Select the updated game folder.").c_str());
            return nullptr;
        }
    }
    const auto boot = dir + "/boot-linked.bin", content = dir + "/content.bin";
    VwPrepareRequest req{game.c_str(), boot.c_str(), content.c_str(), nullptr, 0};
    VwPrepareResult result{};
    char error[512]{};
    if (!vw_prepare_game_boot(&req, &result, error, sizeof(error))) {
        fail(env, error);
        return nullptr;
    }
    if (std::strcmp(result.title_id, "CUSA36381") ||
        (!result.is_hk_105 && std::strcmp(result.app_ver, "01.04"))) {
        fail(env, "Expected CUSA36381 with update 01.04 or standalone HK 1.05.");
        return nullptr;
    }
    return env->NewStringUTF(result.is_hk_105 ? "HK 1.05" : "01.04");
}

extern "C" JNIEXPORT void JNICALL
Java_com_vwport_unicornoverlord_LauncherSession_beginBuild(
        JNIEnv* env, jobject, jstring executable, jstring source, jstring output) {
    const auto worker = text(env, executable), game = text(env, source), dir = text(env, output);
    if (!vw_builder_start(worker.c_str(), (dir + "/boot-linked.bin").c_str(), game.c_str(),
                          (dir + "/bundle").c_str(), (dir + "/variants").c_str(),
                          (dir + "/libuoaot.so").c_str(), 2))
        fail(env, "Could not start the ARM64 compiler.");
}

extern "C" JNIEXPORT jint JNICALL
Java_com_vwport_unicornoverlord_LauncherSession_pollBuild(JNIEnv* env, jobject session) {
    VwBuildSnapshot snap{};
    vw_builder_snapshot(&snap);
    if (snap.state == VW_BUILD_FAILED || snap.state == VW_BUILD_IDLE)
        fail(env, snap.message[0] ? snap.message : "Compiler stopped.");
    if (snap.state == VW_BUILD_CANCELLED) return -1;
    if (snap.state == VW_BUILD_SUCCEEDED) return 100;
    auto callback = env->GetMethodID(env->GetObjectClass(session), "buildProgress", "(Ljava/lang/String;I)V");
    if (callback) env->CallVoidMethod(session, callback, env->NewStringUTF(snap.message),
                                      jint(snap.fraction * 100));
    return 0;
}

extern "C" JNIEXPORT void JNICALL
Java_com_vwport_unicornoverlord_LauncherSession_pauseBuild(JNIEnv*, jobject) {
    vw_builder_cancel();
}
