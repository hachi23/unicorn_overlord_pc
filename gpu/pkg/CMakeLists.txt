# SPDX-License-Identifier: GPL-2.0-or-later
cmake_minimum_required(VERSION 3.22)
project(UnicornPkg LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 23)
include(FetchContent)
FetchContent_Declare(pkgreader
    GIT_REPOSITORY https://github.com/not-so-vishal/pkg-extractor-android.git
    GIT_TAG e7ca4f3d8b54d4f08eec8e9ebf5124570d19b2c9
    GIT_SUBMODULES "")
FetchContent_MakeAvailable(pkgreader)
set(SP "${pkgreader_SOURCE_DIR}/app/src/main/cpp/shadps4")
file(GLOB crypto_sources "${SP}/externals/cryptopp/*.cpp")
list(FILTER crypto_sources EXCLUDE REGEX ".*/(bench[0-9]*|test|validat[0-9]*|datatest|regtest[0-9]*|fipsalgt|dlltest|cryptlib_bds|fipstest|adhoc|ppc_power[0-9]*|ppc_simd|.*_armv4|neon_simd)\\.cpp$")
add_library(pkgcrypto STATIC ${crypto_sources})
set_target_properties(pkgcrypto PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_definitions(pkgcrypto PUBLIC CRYPTOPP_DISABLE_ASM=1 CRYPTOPP_NO_CXX17_UNCAUGHT_EXCEPTIONS=1)
target_compile_options(pkgcrypto PRIVATE -w)
option(UO_HOST_JNI "Build JNI launcher for desktop smoke tests" OFF)
if(ANDROID)
    target_include_directories(pkgcrypto PUBLIC ${ANDROID_NDK}/sources/android/cpufeatures)
    target_sources(pkgcrypto PRIVATE ${ANDROID_NDK}/sources/android/cpufeatures/cpu-features.c)
endif()
if(ANDROID OR UO_HOST_JNI)
    add_library(uopkg SHARED importer.cpp launcher.cpp ../../src/prepare_boot.cpp ../../src/android_builder.cpp)
    target_include_directories(uopkg PRIVATE ../../src)
    if(ANDROID)
        target_link_libraries(uopkg PRIVATE log)
    else()
        find_package(JNI REQUIRED)
        target_include_directories(uopkg PRIVATE ${JNI_INCLUDE_DIRS})
        target_compile_definitions(uopkg PRIVATE UO_HOST_JNI)
    endif()
else()
    add_executable(uopkg importer.cpp)
endif()
configure_file(reader.patch reader.patch COPYONLY)
execute_process(COMMAND patch -s -o ${CMAKE_CURRENT_BINARY_DIR}/reader.cpp ${SP}/src/core/file_format/pkg.cpp -i ${CMAKE_CURRENT_BINARY_DIR}/reader.patch COMMAND_ERROR_IS_FATAL ANY)
configure_file(io.patch io.patch COPYONLY)
execute_process(COMMAND patch -s -o ${CMAKE_CURRENT_BINARY_DIR}/io.cpp ${SP}/src/common/io_file.cpp -i ${CMAKE_CURRENT_BINARY_DIR}/io.patch COMMAND_ERROR_IS_FATAL ANY)
target_sources(uopkg PRIVATE
    ${CMAKE_CURRENT_BINARY_DIR}/reader.cpp
    ${SP}/src/core/file_format/psf.cpp
    ${SP}/src/core/file_format/pkg_type.cpp
    ${SP}/src/core/crypto/crypto.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/io.cpp
    ${SP}/src/common/assert.cpp
    ${SP}/src/common/error.cpp
    ${SP}/src/common/path_util.cpp
    ${SP}/src/common/string_util.cpp)
target_include_directories(uopkg PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${SP}/src ${SP}/externals ${SP}/externals/fmt/include)
target_compile_definitions(uopkg PRIVATE FMT_HEADER_ONLY=1)
# Use the same inflater for host tests and every Android vendor.
FetchContent_Declare(pkgz
    URL https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
    URL_HASH SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
    SOURCE_SUBDIR unused)
FetchContent_MakeAvailable(pkgz)
add_library(pkginflate STATIC
    ${pkgz_SOURCE_DIR}/adler32.c ${pkgz_SOURCE_DIR}/crc32.c
    ${pkgz_SOURCE_DIR}/inflate.c ${pkgz_SOURCE_DIR}/inffast.c
    ${pkgz_SOURCE_DIR}/inftrees.c ${pkgz_SOURCE_DIR}/zutil.c ${pkgz_SOURCE_DIR}/uncompr.c)
set_target_properties(pkginflate PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
target_include_directories(pkginflate PUBLIC ${pkgz_SOURCE_DIR})
target_link_libraries(uopkg PRIVATE pkgcrypto pkginflate)
if(ANDROID)
    set(notices "${CMAKE_CURRENT_BINARY_DIR}/licenses")
    file(MAKE_DIRECTORY "${notices}")
    configure_file("${pkgreader_SOURCE_DIR}/README.md" "${notices}/PKG-credits.md" COPYONLY)
    configure_file("${pkgreader_SOURCE_DIR}/LICENSE" "${notices}/PKG-GPL.txt" COPYONLY)
    configure_file("${SP}/externals/cryptopp/License.txt" "${notices}/CryptoPP.txt" COPYONLY)
    configure_file("${SP}/externals/fmt/LICENSE" "${notices}/fmt.txt" COPYONLY)
    target_link_options(uopkg PRIVATE -Wl,--strip-debug -Wl,--exclude-libs,ALL)
endif()
