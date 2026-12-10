#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build Unicorn Overlord Android APK:
#   - Default: arm64-v8a (Snapdragon Adreno GPUs only, with libadrenotools Turnip loader + ARM64 AOT CPU)
#   - With --emulator: builds arm64-v8a + x86_64 APK for local PC Android Emulator testing.
set -euo pipefail
ROOT="$(cd -- "$(dirname -- "$0")/../.." && pwd)"
cd "$ROOT"

SDK="${ANDROID_HOME:-/home/tushar/Downloads/Contra/port/.local/toolchains/android-sdk}"
NDK="${ANDROID_NDK_HOME:-$SDK/ndk/27.2.12479018}"
SDL3_ARM64="${VW_SDL3_ARM64:-/home/tushar/Downloads/Contra/port/.local/android-arm64-build/_deps/sdl3-build}"
SDL3_X86="${VW_SDL3_X86:-/home/tushar/Downloads/Contra/port/.local/android-x86_64-build/_deps/sdl3-build}"
FFMPEG_ARM64="${VW_FFMPEG_ARM64:-/home/tushar/Downloads/Contra/port/.local/ffmpeg-android/prefix-arm64}"
ADRENO="${VW_ADRENOTOOLS_DIR:-/home/tushar/Downloads/Contra/port/.local/toolchains/libadrenotools}"
JNI="$ROOT/android/app/src/main/jniLibs"

BUILD_EMU=0
if [[ "${1:-}" == "--emulator" ]]; then
    BUILD_EMU=1
fi

cmake -S "$ROOT/gpu" -B "$ROOT/out/android-arm64" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI=arm64-v8a \
    -DANDROID_PLATFORM=android-31 \
    -DANDROID_STL=c++_shared \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DVW_LTO=OFF -DVW_PGO=off \
    -DVW_SDL3_DIR="$SDL3_ARM64" \
    -DVW_FFMPEG_DIR="$FFMPEG_ARM64" \
    -DVW_ADRENOTOOLS_DIR="$ADRENO"
ninja -C "$ROOT/out/android-arm64" main main_hook hook_impl file_redirect_hook gsl_alloc_hook

mkdir -p "$JNI/arm64-v8a"
cp "$ROOT/out/android-arm64/libmain.so" "$JNI/arm64-v8a/"
cp "$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so" "$JNI/arm64-v8a/"
find "$ROOT/out/android-arm64/adrenotools" -name "*.so" -exec cp {} "$JNI/arm64-v8a/" \;

if [[ "$BUILD_EMU" == "1" ]]; then
    cmake -S "$ROOT/gpu" -B "$ROOT/out/android-x86_64" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI=x86_64 \
        -DANDROID_PLATFORM=android-31 \
        -DANDROID_STL=c++_shared \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DVW_LTO=OFF -DVW_PGO=off \
        -DVW_NO_FFMPEG=ON \
        -DVW_SDL3_DIR="$SDL3_X86"
    ninja -C "$ROOT/out/android-x86_64" main
    mkdir -p "$JNI/x86_64"
    cp "$ROOT/out/android-x86_64/libmain.so" "$JNI/x86_64/"
    cp "$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/x86_64-linux-android/libc++_shared.so" "$JNI/x86_64/"
    (cd "$ROOT/android" && ANDROID_HOME="$SDK" ./gradlew assembleDebug -PvwAbis=arm64-v8a,x86_64)
    cp "$ROOT/android/app/build/outputs/apk/debug/app-debug.apk" "$ROOT/out/UnicornOverlord-emulator-test.apk"
    echo "Built: $ROOT/out/UnicornOverlord-emulator-test.apk"
else
    (cd "$ROOT/android" && ANDROID_HOME="$SDK" ./gradlew assembleRelease -PvwAbis=arm64-v8a)
    cp "$ROOT/android/app/build/outputs/apk/release/app-release.apk" "$ROOT/out/UnicornOverlord-arm64-adreno.apk"
    echo "Built: $ROOT/out/UnicornOverlord-arm64-adreno.apk"
fi
