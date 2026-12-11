/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Deep on-device PS4 SELF + PRX preparer (ports scripts/prepare.py, scripts/link_modules.py,
 * and scripts/content_profile.py into a single C-callable module producing byte-identical
 * G3PROBE5 boot-linked.bin and G3CONT01 content.bin directly on Android/ARM64/PC). */
#ifndef VW_PREPARE_BOOT_H
#define VW_PREPARE_BOOT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *game_dir;          /* Read-only PS4 dump folder (eboot.bin, sce_module/, sce_sys/param.sfo) */
    const char *out_boot_path;     /* Output G3PROBE5 boot-linked.bin (written atomically via .tmp + rename) */
    const char *out_content_path;  /* Optional output G3CONT01 content.bin (may be NULL) */
    const char *const *modules;    /* Optional explicit PRX filenames; NULL = Unicorn Overlord 5-PRX profile */
    size_t module_count;
} VwPrepareRequest;

typedef struct {
    char title_id[32];
    char app_ver[32];
    char version[32];
    char title[128];
    uint64_t image_size;
    uint64_t entry_vaddr;
    uint32_t module_count;
    uint32_t binding_count;
    uint32_t import_count;
    uint32_t fs_patched;
    int init_env_is_ret;
    int is_hk_105;
} VwPrepareResult;

/* Validates param.sfo, strips plaintext PS4 SELF headers, links eboot.bin + bundled PRXs into
 * G3PROBE5 boot-linked.bin, and optionally writes full-game G3CONT01 content.bin.
 * Never modifies game_dir. Returns 1 on success, 0 on error (writing message to err). */
int vw_prepare_game_boot(const VwPrepareRequest *req, VwPrepareResult *out,
                         char *err, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif /* VW_PREPARE_BOOT_H */
