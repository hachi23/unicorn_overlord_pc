# SPDX-License-Identifier: GPL-2.0-or-later
# libvwcpu: ARM64 ahead-of-time guest CPU runtime (src/guest_cpu.h).
# Built on ARM64 Linux and Android arm64-v8a; x86-64 hosts use src/runtime_cpu.c instead.
cmake_minimum_required(VERSION 3.20)
project(vwcpu C CXX ASM)

option(VW_CPU_STATIC "Build vwcpu as a static library" OFF)
if (VW_CPU_STATIC)
    set(VWCPU_KIND STATIC)
else()
    set(VWCPU_KIND SHARED)
endif()

add_library(vwcpu ${VWCPU_KIND}
    "${CMAKE_CURRENT_LIST_DIR}/guest_cpu_aot.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/host_call_arm64.S"
)
target_include_directories(vwcpu PRIVATE "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/../src")
target_compile_features(vwcpu PRIVATE cxx_std_20)
target_compile_options(vwcpu PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-O2 -g -Wall -Wextra -Werror -fno-strict-aliasing>
)
if (NOT ANDROID AND NOT WIN32)
    target_link_libraries(vwcpu PRIVATE dl)
endif()
set_target_properties(vwcpu PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN TRUE
)
