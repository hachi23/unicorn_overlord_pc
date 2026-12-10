#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build Unicorn Overlord (vwport + libvwgpu + libvwcpu) for ARM64 Linux (aarch64-linux-gnu).
# Works natively on ARM64 Linux hosts or cross-compiling from x86-64 Linux with VW_ARM64_SYSROOT
# (or aarch64-linux-gnu-gcc + sysroot).
set -euo pipefail
ROOT="$(cd -- "$(dirname -- "$0")/../.." && pwd)"
cd "$ROOT"

BUILD_DIR="${VW_ARM64_BUILD_DIR:-out/arm64-linux}"
CMAKE_ARGS=(
    -S gpu -B "$BUILD_DIR" -G Ninja
    -DCMAKE_BUILD_TYPE=RelWithDebInfo
    -DVW_STATIC=ON
    -DVW_LTO="${VW_LTO:-OFF}"
    -DVW_PGO=off
    -DVW_NO_FFMPEG="${VW_NO_FFMPEG:-OFF}"
)

if [[ "$(uname -m)" != "aarch64" && "$(uname -m)" != "arm64" ]]; then
    CMAKE_ARGS+=(-DCMAKE_TOOLCHAIN_FILE="$ROOT/tools/arm64/aarch64-linux-gnu.cmake")
    if [[ -n "${VW_ARM64_SYSROOT:-}" ]]; then
        CMAKE_ARGS+=(-DVW_ARM64_SYSROOT="$VW_ARM64_SYSROOT")
    fi
fi

if [[ -n "${VW_SDL3_DIR:-}" ]]; then
    CMAKE_ARGS+=(-DVW_SDL3_DIR="$VW_SDL3_DIR")
fi
if [[ -n "${VW_FFMPEG_DIR:-}" ]]; then
    CMAKE_ARGS+=(-DVW_FFMPEG_DIR="$VW_FFMPEG_DIR")
fi

cmake "${CMAKE_ARGS[@]}"
ninja -C "$BUILD_DIR" vwport
echo "Built ARM64 Linux binary: $ROOT/$BUILD_DIR/vwport"
file "$ROOT/$BUILD_DIR/vwport" || true
