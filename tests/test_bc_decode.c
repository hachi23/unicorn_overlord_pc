/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Unit tests for software BC1/BC2/BC3/BC4/BC5/BC7 -> RGBA8 decoder. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "bc_decode.h"
#include "native_gnm.h"

/* Cross both tile boundaries with a padded pitch and a clipped final block. */
static void check_surface_layouts(void) {
    enum { width = 39, height = 35, cols = 10, rows = 9, pitch = 17 };
    uint8_t packed[rows * cols * 16], linear[rows * pitch * 16], tiled[6 * 64 * 16];
    uint8_t expected[width * height * 4], actual[sizeof(expected)], morton[64];
    const unsigned formats[] = {GNM_FMT_BC1, GNM_FMT_BC2, GNM_FMT_BC3, GNM_FMT_BC4, GNM_FMT_BC5, GNM_FMT_BC7};
    for (unsigned i = 0; i < 64; ++i) {
        unsigned x = i % 8, y = i / 8;
        morton[i] = (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) |
                    ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);
    }
    for (unsigned i = 0; i < sizeof(packed); ++i) packed[i] = (uint8_t)(i * 71 + i / 16);
    for (unsigned f = 0; f < sizeof(formats) / sizeof(formats[0]); ++f) {
        unsigned fmt = formats[f];
        unsigned bytes = fmt == GNM_FMT_BC1 || fmt == GNM_FMT_BC4 ? 8 : 16;
        for (unsigned y = 0; y < rows; ++y) {
            for (unsigned x = 0; x < cols; ++x) {
                const uint8_t *block = packed + (y * cols + x) * bytes;
                unsigned tile = (y / 8) * 3 + x / 8;
                unsigned offset = tile * 64 + morton[(y % 8) * 8 + x % 8];
                memcpy(linear + (y * pitch + x) * bytes, block, bytes);
                memcpy(tiled + offset * bytes, block, bytes);
            }
        }
        assert(vw_bc_decode_image(fmt, packed, expected, width, height));
        assert(vw_bc_decode_surface(fmt, linear, actual, width, height, pitch, NULL));
        assert(!memcmp(actual, expected, sizeof(actual)));
        assert(vw_bc_decode_surface(fmt, tiled, actual, width, height, pitch, morton));
        assert(!memcmp(actual, expected, sizeof(actual)));
    }
}

int main(void) {
    check_surface_layouts();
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

    /* BC2: explicit 4-bit alpha (0xF -> 0xFF, 0x0 -> 0x00) + solid blue RGB565=0x001F. */
    {
        uint8_t blk[16] = {0xF0, 0xF0, 0xF0, 0xF0, 0xF0, 0xF0, 0xF0, 0xF0,
                           0x1F, 0x00, 0x00, 0x00, 0, 0, 0, 0};
        assert(vw_bc_decode_image(GNM_FMT_BC2, blk, rgba, 4, 4) == 1);
        for (int i = 0; i < 16; ++i) {
            assert(rgba[i * 4 + 0] == 0 && rgba[i * 4 + 1] == 0 && rgba[i * 4 + 2] == 255);
            assert(rgba[i * 4 + 3] == ((i & 1) ? 255 : 0));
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

    /* BC7 modes 0..7: verify every mode decodes valid opaque/alpha endpoints without OOB. */
    for (int mode = 0; mode < 8; ++mode) {
        uint8_t blk[16];
        memset(blk, 0xFF, sizeof(blk));
        /* Mode m has m trailing zero bits followed by a 1 bit, rest 1s -> max endpoints = 255. */
        blk[0] = (uint8_t)(0xFFu << mode);
        assert(vw_bc_decode_image(GNM_FMT_BC7, blk, rgba, 4, 4) == 1);
        for (int i = 0; i < 16; ++i) {
            assert(rgba[i * 4 + 0] == 255 && rgba[i * 4 + 1] == 255 &&
                   rgba[i * 4 + 2] == 255 && rgba[i * 4 + 3] == 255);
        }
    }

    /* BC7 invalid mode (first byte 0x00): must decode cleanly to transparent black. */
    {
        uint8_t blk[16] = {0};
        assert(vw_bc_decode_image(GNM_FMT_BC7, blk, rgba, 4, 4) == 1);
        for (int i = 0; i < 16; ++i) {
            assert(rgba[i * 4 + 0] == 0 && rgba[i * 4 + 1] == 0 &&
                   rgba[i * 4 + 2] == 0 && rgba[i * 4 + 3] == 0);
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
