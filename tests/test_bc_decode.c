/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Unit tests for software BC1/BC2/BC3/BC4/BC5/BC7 -> RGBA8 decoder. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "bc_decode.h"
#include "native_gnm.h"

int main(void) {
    uint8_t rgba[4 * 4 * 4];

    /* BC1: solid red (RGB565 = 0xF800) with c0 > c1, all indices 0. */
    {
        uint8_t blk[8] = {0x00, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
        assert(vw_bc_decode_image(GNM_FMT_BC1, blk, rgba, 4, 4) == 1);
        for (int i = 0; i < 16; ++i) {
            assert(rgba[i * 4 + 0] == 255);
            assert(rgba[i * 4 + 1] == 0);
            assert(rgba[i * 4 + 2] == 0);
            assert(rgba[i * 4 + 3] == 255);
        }
    }

    /* BC1 punchthrough alpha: c0 <= c1, index 3 -> transparent black. */
    {
        uint8_t blk[8] = {0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        assert(vw_bc_decode_image(GNM_FMT_BC1, blk, rgba, 4, 4) == 1);
        for (int i = 0; i < 16; ++i) {
            assert(rgba[i * 4 + 3] == 0);
        }
    }

    /* BC3: alpha0=0x80, alpha1=0x80, indices=0 -> alpha=0x80; solid green RGB565=0x07E0. */
    {
        uint8_t blk[16] = {0x80, 0x80, 0, 0, 0, 0, 0, 0, 0xE0, 0x07, 0x00, 0x00, 0, 0, 0, 0};
        assert(vw_bc_decode_image(GNM_FMT_BC3, blk, rgba, 4, 4) == 1);
        for (int i = 0; i < 16; ++i) {
            assert(rgba[i * 4 + 0] == 0);
            assert(rgba[i * 4 + 1] == 255);
            assert(rgba[i * 4 + 2] == 0);
            assert(rgba[i * 4 + 3] == 0x80);
        }
    }

    /* BC4: single channel = 200. */
    {
        uint8_t blk[8] = {200, 100, 0, 0, 0, 0, 0, 0};
        assert(vw_bc_decode_image(GNM_FMT_BC4, blk, rgba, 4, 4) == 1);
        assert(rgba[0] == 200 && rgba[3] == 255);
    }

    /* BC5: RG = (180, 90). */
    {
        uint8_t blk[16] = {180, 10, 0, 0, 0, 0, 0, 0, 90, 10, 0, 0, 0, 0, 0, 0};
        assert(vw_bc_decode_image(GNM_FMT_BC5, blk, rgba, 4, 4) == 1);
        assert(rgba[0] == 180 && rgba[1] == 90 && rgba[3] == 255);
    }

    /* BC7 mode 6 (bit 6 set = 0x40): 7-bit endpoints + 1 p-bit = 8-bit exact RGBA.
     * Set all bits after mode bit to 1 -> all endpoints = 0xFF, indices = max -> white opaque. */
    {
        uint8_t blk[16];
        memset(blk, 0xFF, sizeof(blk));
        blk[0] = 0xC0; /* mode 6 (bit 6 = 1, bits 0..5 = 0), bit 7 = 1 */
        assert(vw_bc_decode_image(GNM_FMT_BC7, blk, rgba, 4, 4) == 1);
        for (int i = 0; i < 16; ++i) {
            assert(rgba[i * 4 + 0] == 255 && rgba[i * 4 + 1] == 255 &&
                   rgba[i * 4 + 2] == 255 && rgba[i * 4 + 3] == 255);
        }
    }

    /* Non-multiple-of-4 dimensions (3x2). */
    {
        uint8_t blk[8] = {0x1F, 0x00, 0x00, 0x00, 0, 0, 0, 0}; /* solid blue */
        memset(rgba, 0xAA, sizeof(rgba));
        assert(vw_bc_decode_image(GNM_FMT_BC1, blk, rgba, 3, 2) == 1);
        for (int i = 0; i < 6; ++i) {
            assert(rgba[i * 4 + 0] == 0 && rgba[i * 4 + 1] == 0 && rgba[i * 4 + 2] == 255 && rgba[i * 4 + 3] == 255);
        }
        assert(rgba[6 * 4] == 0xAA); /* untouched past 3x2 */
    }

    puts("bc decode: ok");
    return 0;
}
