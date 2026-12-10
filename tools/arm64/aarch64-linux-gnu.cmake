# SPDX-License-Identifier: GPL-2.0-or-later
# CMake toolchain file for cross-compiling Unicorn Overlord (vwport) to ARM64 Linux (aarch64-linux-gnu).
# Usage:
#   cmake -S gpu -B out/arm64-linux -G Ninja \
#     -DCMAKE_TOOLCHAIN_FILE=tools/arm64/aarch64-linux-gnu.cmake \
#     -DVW_ARM64_SYSROOT=/path/to/aarch64-sysroot -DVW_STATIC=ON -DVW_LTO=OFF

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

if (DEFINED VW_ARM64_SYSROOT AND EXISTS "${VW_ARM64_SYSROOT}")
    set(CMAKE_SYSROOT "${VW_ARM64_SYSROOT}")
    set(CMAKE_FIND_ROOT_PATH "${VW_ARM64_SYSROOT}")
    set(ENV{PKG_CONFIG_SYSROOT_DIR} "${VW_ARM64_SYSROOT}")
    set(ENV{PKG_CONFIG_LIBDIR} "${VW_ARM64_SYSROOT}/usr/lib/aarch64-linux-gnu/pkgconfig:${VW_ARM64_SYSROOT}/usr/lib/pkgconfig:${VW_ARM64_SYSROOT}/usr/share/pkgconfig")
endif()

find_program(AARCH64_GCC aarch64-linux-gnu-gcc)
find_program(AARCH64_GXX aarch64-linux-gnu-g++)
if (AARCH64_GCC AND AARCH64_GXX)
    set(CMAKE_C_COMPILER "${AARCH64_GCC}")
    set(CMAKE_CXX_COMPILER "${AARCH64_GXX}")
else()
    find_program(CLANG_BIN clang REQUIRED)
    find_program(CLANGXX_BIN clang++ REQUIRED)
    set(CMAKE_C_COMPILER "${CLANG_BIN}")
    set(CMAKE_CXX_COMPILER "${CLANGXX_BIN}")
    set(CMAKE_C_COMPILER_TARGET aarch64-linux-gnu)
    set(CMAKE_CXX_COMPILER_TARGET aarch64-linux-gnu)
    set(CMAKE_ASM_COMPILER_TARGET aarch64-linux-gnu)
endif()

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
