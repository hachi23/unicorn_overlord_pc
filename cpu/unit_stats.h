// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace unit_stats {
template<class T> inline T read(const char* p) {
    T value;
    std::memcpy(&value, p, sizeof(value));
    return value;
}

// CUSA36381 v01.04 guest routines +0x563000, +0x74dc20 and +0x878880
// enter the masked AVX loop only for counts of at least 32.
inline bool shortLists(const char* image, size_t size) {
    constexpr size_t table = 0x14c4ef0, rows = 194, stride = 24;
    if (size < table + rows * stride) return false;
    for (size_t row = 0; row < rows; ++row)
        if (read<uint32_t>(image + table + row * stride + 4) >= 32) return false;
    return true;
}

inline float rounded(float value) {
    return std::clamp(std::trunc(value + std::copysign(0x1.fffffep-2f, value)), 0.f, 999.f);
}

// The guest truncates to hundredths before rounding the tens digit.
inline float growth(float rate, float levelFactor, float bonus) {
    const float product = rate * levelFactor;
    // Out-of-range CVTTPS2DQ yields INT_MIN, which clamps to zero.
    int scaled = product >= 0 && product < 0x1p31f ? static_cast<int>(product) : 0;
    int base = std::clamp(scaled / 100 + (scaled / 10 % 10 > 4), 0, 999);
    return rounded(float(base) + bonus);
}

// CUSA36381 v01.04 guest +0x2f2240 unit initialization. All balance data comes from the loaded image.
inline bool calculate(char* unit, const char* image, size_t size) {
#ifdef __clang__
#pragma clang fp contract(off)
#endif
    if (!unit || !image || size < 0x234ef08) return false;
    const int level = read<int16_t>(unit + 0x3c);
    float stats[21] = {};
    if (level >= 1 && level <= 50) {
        const int job = read<int8_t>(unit + 0x28);
        const int first = read<int8_t>(unit + 0x29);
        const int second = read<int8_t>(unit + 0x2a);
        for (int i = 0; i < 11; ++i) {
            auto average = [&](int start) {
                return (read<float>(image + start + first * 44 + i * 4) +
                        read<float>(image + start + second * 44 + i * 4)) * 0.5f;
            };
            float rate = read<float>(image + 0xd3e744 + job * 80 + i * 4) + average(0xd40c00);
            float factor = read<float>(image + 0xd3fe84 + level * 56 + i * 4);
            stats[i] = growth(rate, factor, average(0xd40dc0));
        }
    }
    for (int i = 0; i < 10; ++i)
        stats[11 + i] = read<uint8_t>(unit + 0x40 + i) * (i == 0 || i == 5 || i == 6 ? 2 : 1);

    int group = read<int32_t>(unit + 0x14);
    const auto type = read<uint32_t>(unit + 0x10);
    if (!group && (type == 3 || type == 4)) group = 2;
    const int id = read<int32_t>(unit + 0x34);
    if (id > 0) {
        size_t offset = 0x146b21e + size_t(id) * 72;
        if (offset >= size) return false;
        if (auto overrideGroup = read<uint8_t>(image + offset)) group = overrideGroup;
    }
    if (group) {
        const auto* root = read<const char*>(image + 0x234ef00);
        if (!root) return false;
        const auto* settings = read<const char*>(root + 0xf8);
        if (!settings) return false;
        float difficulty = read<int32_t>(settings + 0x4df71c) ? 4.f : read<float>(settings + 0x4d76ac);
        if (!(difficulty >= 0 && difficulty < 5) || group < 0 || group > 6) return false;
        const int mode = static_cast<int>(difficulty);
        const char* modifiers = image + 0xd40f80 + group * 240 + mode * 48;
        for (int i = 0; i < 11; ++i) {
            float scale = read<float>(modifiers + i * 4);
            if (group == 5 && scale < 100.f) {
                float adjust = read<float>(image + 0xd3e2b0 + (std::clamp(level, 20, 50) - 20) * 4);
                scale += (100.f - scale) * adjust;
            }
            stats[i] = rounded((stats[i] * 0.01f) * scale);
        }
    }
    std::memcpy(unit + 0x1d0, stats, sizeof(stats));
    return true;
}
} // namespace unit_stats
