// SPDX-License-Identifier: GPL-2.0-or-later
#include "../gpu/platform/thermal_limit.h"
#include <cassert>
int main() {
    VwThermal::Limiter t;
    assert(t.apply(0) == 0);
    t.sample(2, 0);
    assert(t.apply(60) == 40 && t.apply(30) == 30);
    t.sample(3, 5);
    assert(t.apply(0) == 30);
    t.sample(1, 10);
    t.sample(1, 100);
    assert(t.cap == 30);
    for (int sec = 105; sec <= 155; sec += 5) t.sample(2, sec);
    assert(t.cap == 30);
    t.sample(-1, 160);
    for (int sec = 165; sec <= 225; sec += 5) t.sample(2, sec);
    assert(t.cap == 40);
    for (int sec = 230; sec <= 290; sec += 5) t.sample(0, sec);
    assert(t.apply(60) == 60);
}
