/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <stdint.h>
#include <string.h>

#define NATIVE_BLUR_PS 0x8eb82c2au

/* Read the recorded PS0 constants once per blur draw. Only trim a centered,
 * nonnegative kernel when the omitted taps carry under 1/4096 of its weight.
 * Missing data or different kernels keep all 127 samples. */
static inline uint32_t native_blur_trim(const uint8_t *data, uint32_t bytes) {
    if (!data || bytes < 128 * 16 + 8) return 0;
    float total = 0, tails = 0;
    for (int i = 0; i < 127; ++i) {
        float weight;
        memcpy(&weight, data + i * 16 + 12, sizeof(weight));
        if (!(weight >= 0 && weight <= 1)) return 0;
        total += weight;
        if (i < 39 || i >= 88) tails += weight;
    }
    return tails * 4096 < total ? 39 : 0;
}

/* Approximate the two dense linear-filtered blur passes by replacing each
 * group of nearby samples with its weighted centroid. Keep the center tap
 * separate and group outward symmetrically. Reject other sample spacing. */
static inline unsigned native_blur_pack(const uint8_t *data, uint32_t bytes, uint32_t width,
                                       uint32_t height, float packed[25][4]) {
    if (native_blur_trim(data, bytes) != 39) return 0;
    const int horizontal = width == 1920 && height == 1080;
    if (!horizontal && !(width == 960 && height == 540)) return 0;
    const int axis = horizontal ? 0 : 1;
    const int group = 4;
    const float step = horizontal ? 0.000372f : 0.000661f;
    unsigned count = 0;
    float total_weight = 0.0f;
    for (int first = 39; first < 88;) {
        int end = first + (first == 63 ? 1 : group);
        float moment = 0, weight = 0;
        for (int i = first; i < end; ++i) {
            float tap[4];
            memcpy(tap, data + i * 16, sizeof(tap));
            float delta = tap[axis] - (i - 63) * step;
            if (tap[1 - axis] != 0 || !(delta >= -0.00002f && delta <= 0.00002f)) return 0;
            moment += tap[axis] * tap[3];
            weight += tap[3];
        }
        if (!(weight > 0)) return 0;
        memset(packed[count], 0, 4 * sizeof(float));
        packed[count][axis] = moment / weight;
        packed[count++][3] = weight;
        total_weight += weight;
        first = end;
    }
    if (!(total_weight > 0.0f)) return 0;
    const float inv = 1.0f / total_weight;
    for (unsigned i = 0; i < count; ++i) packed[i][3] *= inv;
    return count;
}
