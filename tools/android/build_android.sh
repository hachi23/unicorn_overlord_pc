#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build Unicorn Overlord Android APK:
#   - Default: arm64-v8a (Snapdragon Adreno GPUs only, with libadrenotools Turnip loader + ARM64 AOT CPU)
#   - With --emulator: builds arm64-v8a + x86_64 APK for local PC Android Emulator testing.
set -euo pipefail
ROOT="$(cd -- "$(dirname -- "$0")/../.." && pwd)"
cd "$ROOT"

SDK="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}"
if [[ -z "$SDK" ]]; then
    echo "Error: set ANDROID_HOME or ANDROID_SDK_ROOT to your Android SDK directory" >&2
    exit 1
fi
NDK="${ANDROID_NDK_HOME:-$(ls -d "$SDK"/ndk/* 2>/dev/null | sort -V | tail -n 1)}"
SDL3_ARM64="${VW_SDL3_ARM64:-}"
SDL3_X86="${VW_SDL3_X86:-}"
FFMPEG_ARM64="${VW_FFMPEG_ARM64:-}"
ADRENO="${VW_ADRENOTOOLS_DIR:-}"
JNI="$ROOT/android/app/src/main/jniLibs"

build_pkg_reader() {
    local abi="$1" build="$ROOT/out/pkg-$1"
    cmake -S "$ROOT/gpu/pkg" -B "$build" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI="$abi" -DANDROID_PLATFORM=android-31 -DANDROID_STL=c++_shared \
        -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON -DCMAKE_BUILD_TYPE=Release
    ninja -C "$build" -j4 uopkg
    cp "$build/libuopkg.so" "$JNI/$abi/"
    mkdir -p "$ROOT/android/app/src/main/assets/licenses"
    cp "$build/licenses/"* "$ROOT/android/app/src/main/assets/licenses/"
}

BUILD_EMU=0
if [[ "${1:-}" == "--emulator" ]]; then
    BUILD_EMU=1
fi

cmake -S "$ROOT/gpu" -B "$ROOT/out/android-arm64" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI=arm64-v8a \
    -DANDROID_PLATFORM=android-31 \
    -DANDROID_STL=c++_shared \
    -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
    -DCMAKE_SHARED_LINKER_FLAGS="-Wl,-z,max-page-size=16384" \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_C_FLAGS_RELWITHDEBINFO="-O3 -g -DNDEBUG" \
    -DCMAKE_CXX_FLAGS_RELWITHDEBINFO="-O3 -g -DNDEBUG" \
    -DVW_LTO=OFF -DVW_PGO=off \
    ${SDL3_ARM64:+-DVW_SDL3_DIR="$SDL3_ARM64"} \
    ${FFMPEG_ARM64:+-DVW_FFMPEG_DIR="$FFMPEG_ARM64"} \
    ${ADRENO:+-DVW_ADRENOTOOLS_DIR="$ADRENO"}
ninja -C "$ROOT/out/android-arm64" main main_hook hook_impl file_redirect_hook gsl_alloc_hook

mkdir -p "$JNI/arm64-v8a"
build_pkg_reader arm64-v8a
cp "$ROOT/out/android-arm64/libmain.so" "$JNI/arm64-v8a/"
cp "$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so" "$JNI/arm64-v8a/"
find "$ROOT/out/android-arm64/adrenotools" -name "*.so" -exec cp {} "$JNI/arm64-v8a/" \;

if [[ "$BUILD_EMU" == "1" ]]; then
    cmake -S "$ROOT/gpu" -B "$ROOT/out/android-x86_64" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI=x86_64 \
        -DANDROID_PLATFORM=android-31 \
        -DANDROID_STL=c++_shared \
        -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
        -DCMAKE_SHARED_LINKER_FLAGS="-Wl,-z,max-page-size=16384" \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DVW_LTO=OFF -DVW_PGO=off \
        -DVW_NO_FFMPEG=ON \
        ${SDL3_X86:+-DVW_SDL3_DIR="$SDL3_X86"}
    ninja -C "$ROOT/out/android-x86_64" main
    mkdir -p "$JNI/x86_64"
    build_pkg_reader x86_64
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
