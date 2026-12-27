// SPDX-License-Identifier: GPL-2.0-or-later
#include "../cpu/unit_stats.h"
#include <array>
#include <cassert>
#include <vector>

int main() {
    using namespace unit_stats;
    assert(rounded(-1.f) == 0 && rounded(0.5f) == 1 && rounded(999.5f) == 999);
    assert(growth(149.f, 1.f, 0.f) == 1);
    assert(growth(150.f, 1.f, 0.f) == 2);
    assert(growth(149.f, 1.f, 0.5f) == 2);
    std::array<char, 0x228> unit{};
    std::vector<char> image(0x234ef08);
    auto put = [](char* dst, auto value) { std::memcpy(dst, &value, sizeof(value)); };
    const size_t last = 0x14c4ef0 + 193 * 24 + 4;
    assert(!shortLists(image.data(), last));
    put(image.data() + last, 31u);
    assert(shortLists(image.data(), image.size()));
    put(image.data() + last, 32u);
    assert(!shortLists(image.data(), image.size()));
    unit[0x3c] = 1;
    unit[0x40] = 4;
    unit[0x45] = 7;
    put(image.data() + 0xd3e744, 100.f);
    put(image.data() + 0xd3febc, 20.f);
    assert(!calculate(unit.data(), image.data(), 0));
    assert(calculate(unit.data(), image.data(), image.size()));
    assert(read<float>(&unit[0x1d0]) == 20);
    assert(read<float>(&unit[0x1fc]) == 8);
    assert(read<float>(&unit[0x210]) == 14);
    std::array<char, 256> root{};
    std::vector<char> settings(0x4df720);
    put(image.data() + 0x234ef00, root.data());
    put(root.data() + 0xf8, settings.data());
    unit[0x14] = 6;
    put(image.data() + 0xd40f80 + 6 * 240, 60.f);
    assert(calculate(unit.data(), image.data(), image.size()));
    assert(read<float>(&unit[0x1d0]) == 12);
    unit[0x14] = 7;
    assert(!calculate(unit.data(), image.data(), image.size()));
}
