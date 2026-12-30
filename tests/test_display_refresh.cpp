// SPDX-License-Identifier: GPL-2.0-or-later
#include "../gpu/platform/display_refresh.h"
#include <cassert>
#include <cmath>
#include <initializer_list>

int main() {
    using namespace VwDisplay;
    assert(hz() == 60);
    for (unsigned rate : {80u, 90u, 120u, 144u, 60u}) {
        update(rate - 0.06f);
        assert(hz() == rate);
        assert(preset_limit(true, hz()) == (rate > 120 ? 120 : rate));
        assert(preset_limit(false, hz()) == 0);
    }
    for (float invalid : {0.f, -1.f, 48.f, NAN, INFINITY, 1e30f}) {
        update(120);
        update(invalid);
        assert(hz() == 60);
    }
}
