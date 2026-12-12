/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Software BC1/BC2/BC3/BC4/BC5/BC7 -> RGBA8 decoder for GPUs without textureCompressionBC
 * (e.g. stock Adreno drivers without Turnip, or Android Emulator SwiftShader/ANGLE). */
#include "bc_decode.h"
#include "native_gnm.h"
#include <string.h>

static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static inline uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void rgb565_to_rgba(uint16_t c, uint8_t out[4]) {
    uint32_t r = (c >> 11) & 31u, g = (c >> 5) & 63u, b = c & 31u;
    out[0] = (uint8_t)((r << 3) | (r >> 2));
    out[1] = (uint8_t)((g << 2) | (g >> 4));
    out[2] = (uint8_t)((b << 3) | (b >> 2));
    out[3] = 255;
}

static void decode_bc1_block(const uint8_t *src, uint8_t out[16][4], int allow_punchthrough) {
    uint16_t c0 = rd16(src), c1 = rd16(src + 2);
    uint8_t pal[4][4];
    rgb565_to_rgba(c0, pal[0]);
    rgb565_to_rgba(c1, pal[1]);
    if (!allow_punchthrough || c0 > c1) {
        for (int i = 0; i < 3; ++i) {
            pal[2][i] = (uint8_t)((2 * pal[0][i] + pal[1][i] + 1) / 3);
            pal[3][i] = (uint8_t)((pal[0][i] + 2 * pal[1][i] + 1) / 3);
        }
        pal[2][3] = 255;
        pal[3][3] = 255;
    } else {
        for (int i = 0; i < 3; ++i) {
            pal[2][i] = (uint8_t)((pal[0][i] + pal[1][i]) >> 1);
            pal[3][i] = 0;
        }
        pal[2][3] = 255;
        pal[3][3] = 0;
    }
    uint32_t idx = rd32(src + 4);
    for (int i = 0; i < 16; ++i) {
        memcpy(out[i], pal[(idx >> (i * 2)) & 3u], 4);
    }
}

static void decode_bc4_channel(const uint8_t *src, uint8_t out[16]) {
    uint8_t a[8];
    a[0] = src[0];
    a[1] = src[1];
    if (a[0] > a[1]) {
        for (int i = 1; i <= 6; ++i)
            a[1 + i] = (uint8_t)(((7 - i) * a[0] + i * a[1] + 3) / 7);
    } else {
        for (int i = 1; i <= 4; ++i)
            a[1 + i] = (uint8_t)(((5 - i) * a[0] + i * a[1] + 2) / 5);
        a[6] = 0;
        a[7] = 255;
    }
    uint64_t bits = 0;
    for (int i = 0; i < 6; ++i) bits |= ((uint64_t)src[2 + i]) << (i * 8);
    for (int i = 0; i < 16; ++i) out[i] = a[(bits >> (i * 3)) & 7u];
}

static void decode_bc2_block(const uint8_t *src, uint8_t out[16][4]) {
    decode_bc1_block(src + 8, out, 0);
    for (int i = 0; i < 16; ++i) {
        uint8_t a4 = (src[i >> 1] >> ((i & 1) * 4)) & 0x0fu;
        out[i][3] = (uint8_t)((a4 << 4) | a4);
    }
}

static void decode_bc3_block(const uint8_t *src, uint8_t out[16][4]) {
    uint8_t alpha[16];
    decode_bc4_channel(src, alpha);
    decode_bc1_block(src + 8, out, 0);
    for (int i = 0; i < 16; ++i) out[i][3] = alpha[i];
}

static void decode_bc4_block(const uint8_t *src, uint8_t out[16][4]) {
    uint8_t r[16];
    decode_bc4_channel(src, r);
    for (int i = 0; i < 16; ++i) {
        out[i][0] = r[i]; out[i][1] = 0; out[i][2] = 0; out[i][3] = 255;
    }
}

static void decode_bc5_block(const uint8_t *src, uint8_t out[16][4]) {
    uint8_t r[16], g[16];
    decode_bc4_channel(src, r);
    decode_bc4_channel(src + 8, g);
    for (int i = 0; i < 16; ++i) {
        out[i][0] = r[i]; out[i][1] = g[i]; out[i][2] = 0; out[i][3] = 255;
    }
}

/* ---- BC7 decoder (modes 0..7) ---- */
typedef struct { const uint8_t *data; uint32_t pos; } BitReader;
static uint32_t br_read(BitReader *br, uint32_t n) {
    /* BC7 fields are at most eight bits. Keep the last read inside the block. */
    const uint32_t byte = br->pos >> 3;
    const uint32_t shift = br->pos & 7u;
    const uint32_t bits = byte < 15 ? rd16(br->data + byte) : br->data[15];
    br->pos += n;
    return (bits >> shift) & ((1u << n) - 1u);
}

static const uint8_t bc7_weights2[4]  = {0, 21, 43, 64};
static const uint8_t bc7_weights3[8]  = {0, 9, 18, 27, 37, 46, 55, 64};
static const uint8_t bc7_weights4[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};

static uint8_t bc7_interp(uint8_t e0, uint8_t e1, uint32_t idx, uint32_t bits) {
    uint32_t w = bits == 2 ? bc7_weights2[idx] : bits == 3 ? bc7_weights3[idx] : bc7_weights4[idx];
    return (uint8_t)(((64u - w) * e0 + w * e1 + 32u) >> 6);
}

static uint8_t bc7_unquant(uint32_t v, uint32_t bits) {
    v <<= (8u - bits);
    return (uint8_t)(v | (v >> bits));
}

/* Partition tables (2-subset and 3-subset anchor indices + compact subset lookup). */
static const uint8_t bc7_part2[64][16] = {
    {0,0,1,1,0,0,1,1,0,0,1,1,0,0,1,1},{0,0,0,1,0,0,0,1,0,0,0,1,0,0,0,1},
    {0,1,1,1,0,1,1,1,0,1,1,1,0,1,1,1},{0,0,0,1,0,0,1,1,0,0,1,1,0,1,1,1},
    {0,0,0,0,0,0,0,1,0,0,0,1,0,0,1,1},{0,0,1,1,0,1,1,1,0,1,1,1,1,1,1,1},
    {0,0,0,1,0,0,1,1,0,1,1,1,1,1,1,1},{0,0,0,0,0,0,0,1,0,0,1,1,0,1,1,1},
    {0,0,0,0,0,0,0,0,0,0,0,1,0,0,1,1},{0,0,1,1,0,1,1,1,1,1,1,1,1,1,1,1},
    {0,0,0,0,0,0,0,1,0,1,1,1,1,1,1,1},{0,0,0,0,0,0,0,0,0,0,0,1,0,1,1,1},
    {0,0,0,1,0,1,1,1,1,1,1,1,1,1,1,1},{0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1},
    {0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1},{0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1},
    {0,0,0,0,1,0,0,0,1,1,1,0,1,1,1,1},{0,1,1,1,0,0,0,1,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,1,0,0,0,1,1,1,0},{0,1,1,1,0,0,1,1,0,0,0,1,0,0,0,0},
    {0,0,1,1,0,0,0,1,0,0,0,0,0,0,0,0},{0,0,0,0,1,0,0,0,1,1,0,0,1,1,1,0},
    {0,0,0,0,0,0,0,0,1,0,0,0,1,1,0,0},{0,1,1,1,0,0,1,1,0,0,1,1,0,0,0,1},
    {0,0,1,1,0,0,0,1,0,0,0,1,0,0,0,0},{0,0,0,0,1,0,0,0,1,0,0,0,1,1,0,0},
    {0,1,1,0,0,1,1,0,0,1,1,0,0,1,1,0},{0,0,1,1,0,1,1,0,0,1,1,0,1,1,0,0},
    {0,0,0,1,0,1,1,1,1,1,1,0,1,0,0,0},{0,0,0,0,1,1,1,1,1,1,1,1,0,0,0,0},
    {0,1,1,1,0,0,0,1,1,0,0,0,1,1,1,0},{0,0,1,1,1,0,0,1,1,0,0,1,1,1,0,0},
    {0,1,0,1,0,1,0,1,0,1,0,1,0,1,0,1},{0,0,0,0,1,1,1,1,0,0,0,0,1,1,1,1},
    {0,1,0,1,1,0,1,0,0,1,0,1,1,0,1,0},{0,0,1,1,0,0,1,1,1,1,0,0,1,1,0,0},
    {0,0,1,1,1,1,0,0,0,0,1,1,1,1,0,0},{0,1,0,1,0,1,0,1,1,0,1,0,1,0,1,0},
    {0,1,1,0,1,0,0,1,0,1,1,0,1,0,0,1},{0,1,0,1,1,0,1,0,1,0,1,0,0,1,0,1},
    {0,1,1,1,0,0,1,1,1,1,0,0,1,1,1,0},{0,0,0,1,0,0,1,1,1,1,0,0,1,0,0,0},
    {0,0,1,1,0,0,1,0,0,1,0,0,1,1,0,0},{0,0,1,1,1,0,1,1,1,1,0,1,1,1,0,0},
    {0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0},{0,0,1,1,1,1,0,0,1,1,0,0,0,0,1,1},
    {0,1,1,0,0,1,1,0,1,0,0,1,1,0,0,1},{0,0,0,0,0,1,1,0,0,1,1,0,0,0,0,0},
    {0,1,0,0,1,1,1,0,0,1,0,0,0,0,0,0},{0,0,1,0,0,1,1,1,0,0,1,0,0,0,0,0},
    {0,0,0,0,0,0,1,0,0,1,1,1,0,0,1,0},{0,0,0,0,0,1,0,0,1,1,1,0,0,1,0,0},
    {0,1,1,0,1,1,0,0,1,0,0,1,0,0,1,1},{0,0,1,1,0,1,1,0,1,1,0,0,1,0,0,1},
    {0,1,1,0,0,0,1,1,1,0,0,1,1,1,0,0},{0,0,1,1,1,0,0,1,1,1,0,0,0,1,1,0},
    {0,1,1,0,1,1,0,0,1,1,0,0,1,0,0,1},{0,1,1,0,0,0,1,1,0,0,1,1,1,0,0,1},
    {0,1,1,1,1,1,1,0,1,0,0,0,0,0,0,1},{0,0,0,1,1,0,0,0,1,1,1,0,0,1,1,1},
    {0,0,0,0,1,1,1,1,0,0,1,1,0,0,1,1},{0,0,1,1,0,0,1,1,1,1,1,1,0,0,0,0},
    {0,0,1,0,0,0,1,0,1,1,1,0,1,1,1,0},{0,1,0,0,0,1,0,0,0,1,1,1,0,1,1,1}
};
static const uint8_t bc7_anchor2[64] = {
    15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,2,8,2,2,8,8,15,2,8,2,2,8,8,2,2,
    15,15,6,8,2,8,15,15,2,8,2,2,2,15,15,6,6,2,6,8,15,15,2,2,15,15,15,15,15,2,2,15
};
static const uint8_t bc7_part3[64][16] = {
    {0,0,1,1,0,0,1,1,0,2,2,1,2,2,2,2},{0,0,0,1,0,0,1,1,2,2,1,1,2,2,2,1},
    {0,0,0,0,2,0,0,1,2,2,1,1,2,2,1,1},{0,2,2,2,0,0,2,2,0,0,1,1,0,1,1,1},
    {0,0,0,0,0,0,0,0,1,1,2,2,1,1,2,2},{0,0,1,1,0,0,1,1,0,0,2,2,0,0,2,2},
    {0,0,2,2,0,0,2,2,1,1,1,1,1,1,1,1},{0,0,1,1,0,0,1,1,2,2,1,1,2,2,1,1},
    {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2},{0,0,0,0,1,1,1,1,1,1,1,1,2,2,2,2},
    {0,0,0,0,1,1,1,1,2,2,2,2,2,2,2,2},{0,0,1,2,0,0,1,2,0,0,1,2,0,0,1,2},
    {0,1,1,2,0,1,1,2,0,1,1,2,0,1,1,2},{0,1,2,2,0,1,2,2,0,1,2,2,0,1,2,2},
    {0,0,1,1,0,1,1,2,1,1,2,2,1,2,2,2},{0,0,1,1,2,0,0,1,2,2,0,0,2,2,2,0},
    {0,0,0,1,0,0,1,1,0,1,1,2,1,1,2,2},{0,1,1,1,0,0,1,1,2,0,0,1,2,2,0,0},
    {0,0,0,0,1,1,2,2,1,1,2,2,1,1,2,2},{0,0,2,2,0,0,2,2,0,0,2,2,1,1,1,1},
    {0,1,1,1,0,1,1,1,0,2,2,2,0,2,2,2},{0,0,0,1,0,0,0,1,2,2,2,1,2,2,2,1},
    {0,0,0,0,0,0,1,1,0,1,2,2,0,1,2,2},{0,0,0,0,1,1,0,0,2,2,1,0,2,2,1,0},
    {0,1,2,2,0,1,2,2,0,0,1,1,0,0,0,0},{0,0,1,2,0,0,1,2,1,1,2,2,2,2,2,2},
    {0,1,1,0,1,2,2,1,1,2,2,1,0,1,1,0},{0,0,0,0,0,1,1,0,1,2,2,1,1,2,2,1},
    {0,0,2,2,1,1,0,2,1,1,0,2,0,0,2,2},{0,1,1,0,0,1,1,0,2,0,0,2,2,2,2,2},
    {0,0,1,1,0,1,2,2,0,1,2,2,0,0,1,1},{0,0,0,0,2,0,0,0,2,2,1,1,2,2,2,1},
    {0,0,0,0,0,0,0,2,1,1,2,2,1,2,2,2},{0,2,2,2,0,0,2,2,0,0,1,2,0,0,1,1},
    {0,0,1,1,0,0,1,2,0,0,2,2,0,2,2,2},{0,1,2,0,0,1,2,0,0,1,2,0,0,1,2,0},
    {0,0,0,0,1,1,1,1,2,2,2,2,0,0,0,0},{0,1,2,0,1,2,0,1,2,0,1,2,0,1,2,0},
    {0,1,2,0,2,0,1,2,1,2,0,1,0,1,2,0},{0,0,1,1,2,2,0,0,1,1,2,2,0,0,1,1},
    {0,0,1,1,1,1,2,2,2,2,0,0,0,0,1,1},{0,1,0,1,0,1,0,1,2,2,2,2,2,2,2,2},
    {0,0,0,0,0,0,0,0,2,1,2,1,2,1,2,1},{0,0,2,2,1,1,2,2,0,0,2,2,1,1,2,2},
    {0,0,2,2,0,0,1,1,0,0,2,2,0,0,1,1},{0,2,2,0,1,2,2,1,0,2,2,0,1,2,2,1},
    {0,1,0,1,2,2,2,2,2,2,2,2,0,1,0,1},{0,0,0,0,2,1,2,1,2,1,2,1,2,1,2,1},
    {0,1,0,1,0,1,0,1,0,1,0,1,2,2,2,2},{0,2,2,2,0,1,1,1,0,2,2,2,0,1,1,1},
    {0,0,0,2,1,1,1,2,0,0,0,2,1,1,1,2},{0,0,0,0,2,1,1,2,2,1,1,2,2,1,1,2},
    {0,2,2,2,0,1,1,1,0,1,1,1,0,2,2,2},{0,0,0,2,1,1,1,2,1,1,1,2,0,0,0,2},
    {0,1,1,0,0,1,1,0,0,1,1,0,2,2,2,2},{0,0,0,0,0,0,0,0,2,1,1,2,2,1,1,2},
    {0,1,1,0,0,1,1,0,2,2,2,2,2,2,2,2},{0,0,2,2,0,0,1,1,0,0,1,1,0,0,2,2},
    {0,0,2,2,1,1,2,2,1,1,2,2,0,0,2,2},{0,0,0,0,0,0,0,0,0,0,0,0,2,1,1,2},
    {0,0,0,2,0,0,0,1,0,0,0,2,0,0,0,1},{0,2,2,2,1,2,2,2,0,2,2,2,1,2,2,2},
    {0,1,0,1,2,2,2,2,2,2,2,2,2,2,2,2},{0,1,1,1,2,0,1,1,2,2,0,1,2,2,2,0}
};
static const uint8_t bc7_anchor3a[64] = {
    3,3,15,15,8,3,15,15,8,8,6,6,6,5,3,3,3,3,8,15,3,3,6,10,5,8,8,6,8,5,15,15,
    8,15,3,5,6,10,8,15,15,3,15,5,15,15,15,15,3,15,5,5,5,8,5,10,5,10,8,13,15,12,3,3
};
static const uint8_t bc7_anchor3b[64] = {
    15,8,8,3,15,15,3,8,15,15,15,15,15,15,15,8,15,8,15,3,15,8,15,8,3,15,6,10,15,15,10,8,
    15,3,15,10,10,8,9,10,6,15,8,15,3,6,6,8,15,3,15,15,15,15,15,15,15,15,15,15,3,15,15,8
};

static void decode_bc7_block(const uint8_t *src, uint8_t out[16][4]) {
    static const struct {
        uint8_t ns, pb, rb, isb, cb, ab, epb, spb, ib, ib2;
    } modes[8] = {
        {3, 4, 0, 0, 4, 0, 1, 0, 3, 0},
        {2, 6, 0, 0, 6, 0, 0, 1, 3, 0},
        {3, 6, 0, 0, 5, 0, 0, 0, 2, 0},
        {2, 6, 0, 0, 7, 0, 1, 0, 2, 0},
        {1, 0, 2, 1, 5, 6, 0, 0, 2, 3},
        {1, 0, 2, 0, 7, 8, 0, 0, 2, 2},
        {1, 0, 0, 0, 7, 7, 1, 0, 4, 0},
        {2, 6, 0, 0, 5, 5, 1, 0, 2, 0},
    };
    int mode = 0;
    while (mode < 8 && !((src[0] >> mode) & 1u)) ++mode;
    if (mode >= 8) { memset(out, 0, 64); return; }

    BitReader br = {src, (uint32_t)(mode + 1)};
    const uint32_t ns = modes[mode].ns;
    const uint32_t part = modes[mode].pb ? br_read(&br, modes[mode].pb) : 0;
    const uint32_t rot = modes[mode].rb ? br_read(&br, modes[mode].rb) : 0;
    const uint32_t idx_sel = modes[mode].isb ? br_read(&br, modes[mode].isb) : 0;

    uint32_t ep[6][4] = {{0}};
    for (uint32_t c = 0; c < 3; ++c)
        for (uint32_t i = 0; i < ns * 2; ++i) ep[i][c] = br_read(&br, modes[mode].cb);
    if (modes[mode].ab) {
        for (uint32_t i = 0; i < ns * 2; ++i) ep[i][3] = br_read(&br, modes[mode].ab);
    } else {
        for (uint32_t i = 0; i < ns * 2; ++i) ep[i][3] = 255;
    }

    uint32_t cb = modes[mode].cb, ab = modes[mode].ab;
    if (modes[mode].epb) {
        for (uint32_t i = 0; i < ns * 2; ++i) {
            uint32_t p = br_read(&br, 1);
            for (uint32_t c = 0; c < 3; ++c) ep[i][c] = (ep[i][c] << 1) | p;
            if (ab) ep[i][3] = (ep[i][3] << 1) | p;
        }
        ++cb;
        if (ab) ++ab;
    } else if (modes[mode].spb) {
        for (uint32_t s = 0; s < ns; ++s) {
            uint32_t p = br_read(&br, 1);
            for (uint32_t c = 0; c < 3; ++c) {
                ep[s * 2][c] = (ep[s * 2][c] << 1) | p;
                ep[s * 2 + 1][c] = (ep[s * 2 + 1][c] << 1) | p;
            }
        }
        ++cb;
    }

    uint8_t uep[6][4];
    for (uint32_t i = 0; i < ns * 2; ++i) {
        for (uint32_t c = 0; c < 3; ++c) uep[i][c] = bc7_unquant(ep[i][c], cb);
        uep[i][3] = ab ? bc7_unquant(ep[i][3], ab) : 255;
    }

    uint32_t idx1[16], idx2[16];
    for (uint32_t i = 0; i < 16; ++i) {
        int anchor = (i == 0) || (ns == 2 && i == bc7_anchor2[part]) ||
                     (ns == 3 && (i == bc7_anchor3a[part] || i == bc7_anchor3b[part]));
        idx1[i] = br_read(&br, modes[mode].ib - (uint32_t)anchor);
    }
    if (modes[mode].ib2) {
        for (uint32_t i = 0; i < 16; ++i)
            idx2[i] = br_read(&br, modes[mode].ib2 - (uint32_t)(i == 0));
    }

    for (uint32_t i = 0; i < 16; ++i) {
        uint32_t s = ns == 1 ? 0 : ns == 2 ? bc7_part2[part][i] : bc7_part3[part][i];
        uint32_t ci = idx_sel ? idx2[i] : idx1[i];
        uint32_t cb_bits = idx_sel ? modes[mode].ib2 : modes[mode].ib;
        uint32_t ai = modes[mode].ib2 ? (idx_sel ? idx1[i] : idx2[i]) : idx1[i];
        uint32_t ab_bits = modes[mode].ib2 ? (idx_sel ? modes[mode].ib : modes[mode].ib2) : modes[mode].ib;
        uint8_t px[4];
        for (uint32_t c = 0; c < 3; ++c) px[c] = bc7_interp(uep[s * 2][c], uep[s * 2 + 1][c], ci, cb_bits);
        px[3] = ab ? bc7_interp(uep[s * 2][3], uep[s * 2 + 1][3], ai, ab_bits) : 255;
        if (rot == 1) { uint8_t t = px[3]; px[3] = px[0]; px[0] = t; }
        else if (rot == 2) { uint8_t t = px[3]; px[3] = px[1]; px[1] = t; }
        else if (rot == 3) { uint8_t t = px[3]; px[3] = px[2]; px[2] = t; }
        memcpy(out[i], px, 4);
    }
}

int vw_bc_decode_image(uint32_t gnm_fmt, const uint8_t *src, uint8_t *dst_rgba, uint32_t width, uint32_t height) {
    return vw_bc_decode_surface(gnm_fmt, src, dst_rgba, width, height, (width + 3u) / 4u, NULL);
}

int vw_bc_decode_surface(uint32_t gnm_fmt, const uint8_t *src, uint8_t *dst_rgba,
                         uint32_t width, uint32_t height, uint32_t pitch, const uint8_t *morton) {
    uint32_t block_bytes = 0;
    switch (gnm_fmt) {
    case GNM_FMT_BC1: case GNM_FMT_BC4: block_bytes = 8; break;
    case GNM_FMT_BC2: case GNM_FMT_BC3: case GNM_FMT_BC5: case GNM_FMT_BC7: block_bytes = 16; break;
    default: return 0;
    }
    const uint32_t bw = (width + 3u) / 4u;
    const uint32_t bh = (height + 3u) / 4u;
    uint8_t block[16][4];
    for (uint32_t by = 0; by < bh; ++by) {
        const size_t row_start = morton ? (size_t)(by / 8) * ((pitch + 7) / 8) * 64 : (size_t)by * pitch;
        const uint8_t *row = src + row_start * block_bytes;
        for (uint32_t bx = 0; bx < bw; ++bx) {
            size_t index = bx;
            if (morton) index = (size_t)(bx / 8) * 64 + morton[(by & 7) * 8 + (bx & 7)];
            const uint8_t *b = row + index * block_bytes;
            switch (gnm_fmt) {
            case GNM_FMT_BC1: decode_bc1_block(b, block, 1); break;
            case GNM_FMT_BC2: decode_bc2_block(b, block); break;
            case GNM_FMT_BC3: decode_bc3_block(b, block); break;
            case GNM_FMT_BC4: decode_bc4_block(b, block); break;
            case GNM_FMT_BC5: decode_bc5_block(b, block); break;
            case GNM_FMT_BC7: decode_bc7_block(b, block); break;
            }
            const size_t stride = (size_t)width * 4;
            uint8_t *dst = dst_rgba + (size_t)by * 4 * stride + bx * 16;
            if (bx < width / 4 && by < height / 4) {
                for (unsigned y = 0; y < 4; ++y)
                    memcpy(dst + y * stride, block[y * 4], 16);
            } else {
                const uint32_t cols = bx < width / 4 ? 4 : width % 4;
                for (unsigned y = 0; y < 4 && by * 4 + y < height; ++y)
                    memcpy(dst + y * stride, block[y * 4], cols * 4);
            }
        }
    }
    return 1;
}
