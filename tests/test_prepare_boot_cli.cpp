// SPDX-License-Identifier: GPL-2.0-or-later
// Thin CLI wrapper around src/prepare_boot.cpp for byte-for-byte differential tests.
#include <cstdio>
#include "../src/prepare_boot.h"

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: prepare-boot-cli <game_dir> <out_boot_path> [out_content_path]\n");
        return 2;
    }
    VwPrepareRequest req{};
    req.game_dir = argv[1];
    req.out_boot_path = argv[2];
    req.out_content_path = (argc >= 4) ? argv[3] : nullptr;
    VwPrepareResult res{};
    char err[512]{};
    if (!vw_prepare_game_boot(&req, &res, err, sizeof(err))) {
        std::fprintf(stderr, "prepare failed: %s\n", err);
        return 1;
    }
    std::printf("OK: %s %s/%s | img=%llu | mods=%u | binds=%u | imps=%u | fs=%u | ret=%d\n",
                res.title_id, res.app_ver, res.version,
                static_cast<unsigned long long>(res.image_size),
                res.module_count, res.binding_count, res.import_count,
                res.fs_patched, res.init_env_is_ret);
    return 0;
}
