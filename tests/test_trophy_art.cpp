// SPDX-License-Identifier: GPL-2.0-or-later
#include "../gpu/platform/trophy_trp.h"
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>

extern "C" const char* runtime_file_app_dir() { return nullptr; }
extern "C" const char* runtime_file_user_dir() {
    static const std::string dir = "test-trophy-art-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    return dir.c_str();
}

int main() {
    namespace fs = std::filesystem;
    const fs::path dir(runtime_file_user_dir());
    assert(fs::create_directory(dir));
    const auto path = dir / "trophy00.trp";
    std::vector<uint8_t> trp(176);
    trp[0] = 0xdc; trp[1] = 0xa2; trp[2] = 0x4d;
    trp[7] = 3;
    trp[19] = 1;
    trp[23] = 64;
    std::memcpy(&trp[96], "TROP050.PNG", 11);
    trp[135] = 160;
    trp[143] = 16;
    VwTrophyArt::Cache cache;
    auto read = [&](size_t length) {
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(trp.data()), length);
        cache.Clear();
        cache.Scan();
        return cache.entries[50];
    };
    assert(!read(12).size);
    trp[0] = 0;
    assert(!read(176).size);
    trp[0] = 0xdc;
    assert(!read(130).size);
    assert(read(176).offset == 160 && cache.entries[50].size == 16);
    trp[143] = 17;
    assert(!read(176).size);
    trp[143] = 16;
    trp[128] = 255;
    assert(!read(176).size);
    trp[128] = 0;
    trp[19] = 2; // The first icon looks valid but the second record is truncated.
    assert(!read(176).size);
    trp[19] = 1;
    trp[23] = 47;
    assert(!read(176).size);
    trp[23] = 64;
    trp[7] = 2;
    std::memmove(&trp[64], &trp[96], 64);
    assert(read(176).size == 16);
    assert(!read(0).size);
    fs::remove(path);
    fs::remove(dir);
    std::puts("PASS: trophy archive index");
}
