/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Unlock True Zenoiran difficulty at the New Game prompt without a cleared save (#110).
 *
 * In UcUI_DifficultyChoice (v01.04 0x5adecf, HK 1.05 0x5af34f), the game builds the
 * difficulty count (4 or 5) from the UCGLOBALDATA cleared_once flag (+0x3C):
 *   5adecf: 44 08 f8          or     al, r15b
 *   5aded2: 0f b6 c0          movzx  eax, al
 *   5aded5: 83 e0 01          and    eax, 0x1
 *   5aded8: 83 c8 04          or     eax, 0x4
 *
 * Replacing the 9 bytes at 0x5aded2 with:
 *   5aded2: 83 e0 01          and    eax, 0x1          (clears bits 1..31 of eax)
 *   5aded5: 0b 05 <disp32>    or     eax, [rip+disp32] (reads aligned writable dword: 4 or 5)
 * applies live with no code stub, no register clobber, and no save mutation. When the
 * writable slot is out of +/-2 GiB RIP-relative reach, falls back to patching 04 -> 05
 * at startup when enabled. */
#ifndef UNICORN_TRUE_ZENOIRAN_H
#define UNICORN_TRUE_ZENOIRAN_H

#include <limits.h>
#include <stdint.h>
#include <string.h>

enum { UNICORN_TRUE_ZENOIRAN_OFFSET = 0x5adecf };

/* Returns 2 for live RIP-relative patch, 1 for startup-only 1-byte patch, 0 if skipped/mismatch. */
static inline int unicorn_true_zenoiran_patch(unsigned char *image, uint64_t image_size, uint32_t offset,
                                              uint32_t *live_slot, int initial_enabled) {
    static const unsigned char expected[12] = {
        0x44, 0x08, 0xf8,       /* or al, r15b */
        0x0f, 0xb6, 0xc0,       /* movzx eax, al */
        0x83, 0xe0, 0x01,       /* and eax, 1 */
        0x83, 0xc8, 0x04        /* or eax, 4 */
    };
    if (!image || !offset || (uint64_t)offset + sizeof(expected) > image_size) return 0;
    unsigned char *code = image + offset;
    if (memcmp(code, expected, sizeof(expected)) != 0) return 0;

    if (live_slot) {
        const int64_t disp = (int64_t)(uintptr_t)live_slot - (int64_t)(uintptr_t)(code + 12);
        if (disp >= INT32_MIN && disp <= INT32_MAX) {
            const uint32_t val = initial_enabled ? 5u : 4u;
            __atomic_store_n(live_slot, val, __ATOMIC_RELEASE);
            const int32_t rel = (int32_t)disp;
            code[3] = 0x83; code[4] = 0xe0; code[5] = 0x01; /* and eax, 1 */
            code[6] = 0x0b; code[7] = 0x05;                 /* or eax, dword ptr [rip + disp32] */
            memcpy(code + 8, &rel, 4);
            return 2;
        }
    }
    if (initial_enabled) {
        code[11] = 0x05; /* or eax, 5 */
        return 1;
    }
    return 0;
}

#endif
