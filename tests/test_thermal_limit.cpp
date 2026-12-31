// SPDX-License-Identifier: GPL-2.0-or-later
#include "../gpu/platform/thermal_limit.h"
#include <initializer_list>
#include <cassert>
int main() {
    for (unsigned hz : {60u, 80u, 90u, 120u}) {
        for (bool oscillate : {false, true}) {
            VwThermal::Limiter limit;
            limit.sample(3, 0, hz);
            for (int s = 0; s <= 120; ++s) {
                int status = oscillate ? (s % 2 ? 1 : 2) : (s < 20 ? 2 : s < 40 ? 1 : 0);
                if (hz == 60 || s >= 60) status = 0;
                limit.sample(status, s + 1, hz);
                const unsigned step = hz == 60 ? 0 : hz == 90 ? 45 : 40;
                assert(limit.cap == (s < 60 ? 30 : s < 120 ? step : 0));
                assert(limit.apply(24) == 24);
            }
        }
    }
    for (int interruption : {0, 1, 2, 3, 4, 5}) {
        VwThermal::Limiter limit;
        limit.sample(3, 0);
        for (int s = 5; s <= 60; s += 5) limit.sample(2, s);
        int start = 65;
        unsigned hz = 120;
        switch (interruption) {
        case 0: limit.sample(3, 61); break;
        case 1: limit.sample(-1, 61); break;
        case 2: start = 59; break;
        case 3: start = 71; break;
        case 4: hz = 90; break;
        case 5: hz = 80; break;
        }
        for (int s = 0; s < 60; ++s) {
            limit.sample(1, start + s, hz);
            assert(limit.cap == 30);
        }
        limit.sample(0, start + 60, hz);
        assert(limit.cap == (hz == 90 ? 45u : 40u));
    }
    VwThermal::Limiter lcd, oled;
    lcd.sample(2, 0, 60);
    oled.sample(2, 0, 90);
    assert(lcd.apply(60) == 30 && oled.apply(60) == 45);
    oled.sample(3, 5, 90);
    for (int sec = 10; sec <= 70; sec += 5) oled.sample(0, sec, 90);
    assert(oled.apply(60) == 45);
    for (int sec = 75; sec <= 130; sec += 5) oled.sample(0, sec, 90);
    assert(oled.apply(60) == 60);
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
    // Missing thermal readings must still clamp an existing cap when refresh drops.
    VwThermal::Limiter missing;
    missing.sample(2, 0, 90);
    assert(missing.cap == 45);
    missing.sample(-1, 5, 60);
    assert(missing.cap == 30);
    assert(missing.last == -1);
}
