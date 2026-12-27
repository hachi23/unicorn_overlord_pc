/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "unicorn_refresh.h"

/* A minimal in-memory track, with a counter for key crossings. */
static int crossings;
static void advance_track(unsigned char *track, int speed) {
    int remaining;
    memcpy(&remaining, track + 0xb8, 4);
    remaining -= speed;
    if (remaining <= 0) {
        ++crossings;
        remaining += 3000;
        ++track[0xd6];
    }
    memcpy(track + 0xb8, &remaining, 4);
}
#include "unicorn_tracks.h"

static void persistent_tracks(void) {
    unsigned char track[256] = {0};
    int remaining = 3000;
    memcpy(track + 0xb8, &remaining, 4);
    track_table = calloc(TRACK_SLOTS, sizeof(*track_table));
    assert(track_table);
    track_active = 1;
    track_epoch = 1;
    track_phase = 0;
    split_advance(track, 1000);
    track_between = 1;
    advance_pending(track, 500000000);
    advance_pending(track, 500000000);
    assert(track_time(track) == 2500 && track_extra == 1);
    track_between = 0;
    ++track_epoch;
    advance_pending(track, 1000000000);
    assert(track_time(track) == 2000);
    track_phase = 333333333;
    split_advance(track, 1000);
    assert(track_time(track) == 1667);
    /* Hidden during the next draw. Advance once through the key boundary. */
    ++track_epoch;
    split_advance(track, 1000);
    assert(track_time(track) == 3000 && crossings == 1);
    split_advance(track, 1000);
    track[0xd6]++;
    advance_pending(track, 1000000000);
    assert(track_time(track) == 2667 && crossings == 1);
    free(track_table);
    track_table = NULL;
}

static void cadence(unsigned hz) {
    UnicornClock c = {0};
    unsigned updates = 0, extra = 0;
    for (unsigned i = 0; i < hz * 60; ++i) {
        uint64_t now = 1000000000ull + i * 1000000000ull / hz;
        unsigned n = unicorn_steps(&c, now);
        assert(n <= 1);
        updates += n;
        if (!n) ++extra;
        assert(c.phase < 1000000000);
    }
    assert(updates == 3600 && extra == (hz - 60) * 60);
}

static void camera_guards(void) {
    unsigned char camera[0x500] = {0};
    unsigned char field[0xcf14] = {0};
    camera[0x14] = 3;
    assert(unicorn_follow_allowed(camera, field));
    for (int i = 0; i < 8; ++i) {
        camera[0x1c8 + i * 0x2c] = 1;
        assert(!unicorn_follow_allowed(camera, field));
        camera[0x1c8 + i * 0x2c] = 0;
    }
    field[0xcf10] = 8;
    assert(!unicorn_follow_allowed(camera, field));
    field[0xcf10] = 0;
    field[0xcf0c] = 8;
    assert(!unicorn_follow_allowed(camera, field));
    field[0xcf0c] = 0;
    field[0xcf08] = 1;
    assert(!unicorn_follow_allowed(camera, field));
    field[0xcf08] = 0;
    field[0xcf11] = 1;
    assert(!unicorn_follow_allowed(camera, field));
    field[0xcf11] = 0;
    assert(unicorn_follow_allowed(camera, field));
}

int main(void) {
    camera_guards();
    persistent_tracks();
    for (unsigned hz = 61; hz <= 240; ++hz) {
        double remaining = 1;
        for (unsigned i = 0; i < hz; ++i)
            remaining *= 1 - unicorn_follow_rate(0.05, 60.0 / hz);
        assert(fabs(remaining - pow(0.95, 60)) < 1e-10);
    }
    assert(unicorn_follow_rate(0.2, 0) == 0);
    assert(unicorn_follow_rate(1, 0.5) == 1);
    UnicornClock var = {0};
    double dt;
    assert(unicorn_variable_steps(&var, 1000000000, &dt) == 1 && dt == 1);
    double elapsed = 0;
    unsigned ticks = 0;
    uint64_t now = 1000000000;
    for (int i = 0; i < 600; ++i) {
        now += i % 2 ? 25000000 : 8333334;
        unsigned n = unicorn_variable_steps(&var, now, &dt);
        ticks += n;
        elapsed += dt + (n > 1 ? n - 1 : 0);
    }
    assert(ticks == 600 && fabs(elapsed - 600.000012) < 1e-8);
    assert(unicorn_variable_steps(&var, now + 1000000000, &dt) == 3);
    assert(fabs(dt - 1) < 1e-9);
    int paid = 0;
    assert(unicorn_due(1000, paid, 500000000) == 500);
    paid += 500;
    assert(unicorn_due(1000, paid, 500000000) == 0);
    assert(unicorn_due(1000, paid, 1000000000) == 500);
    for (unsigned hz = 61; hz <= 240; ++hz) {
        uint64_t total = 0;
        int used = 0;
        for (unsigned i = 1; i <= hz; ++i) {
            unsigned ticks = i * 60 / hz - (i - 1) * 60 / hz;
            if (ticks) {
                total += unicorn_due(713, used, 1000000000);
                used = 0;
            }
            int part = unicorn_due(713, used, (i * 60 % hz) * 1000000000ull / hz);
            total += part;
            used += part;
        }
        assert(total == 60 * 713);
    }
    for (unsigned hz = 61; hz <= 240; ++hz) {
        double x = 0, v = 0, ref_x = 0, ref_v = 0;
        for (unsigned i = 0; i < hz; ++i)
            unicorn_motion(&x, &v, 8, 0.17, 60.0 / hz);
        for (unsigned i = 0; i < 60; ++i) {
            ref_v += (8 - ref_v) * 0.17;
            ref_x += ref_v;
        }
        assert(fabs(x - ref_x) < 1e-9 && fabs(v - ref_v) < 1e-9);
    }
    cadence(60);
    cadence(90);
    cadence(120);
    UnicornClock c = {0};
    assert(unicorn_steps(&c, 1000000000) == 1);
    assert(unicorn_steps(&c, 1008000000) == 0);
    assert(unicorn_steps(&c, 1016700000) == 1);
    assert(unicorn_steps(&c, 1050000000) == 2);
    assert(unicorn_steps(&c, 2050000000) == 3);
    assert(unicorn_steps(&c, 2051000000) == 0);
    assert(unicorn_steps(&c, 1000) == 1);
    assert(unicorn_sample_time(2000, 3, 1000, 8333333) == 2500);
    assert(unicorn_sample_time(2000, 3, 500, 8333333) == 2250);
    assert(unicorn_sample_time(2000, 2, 1000, 8333333) == 2000);
    assert(unicorn_sample_time(1000, 3, 0, 8333333) == 1000);
    assert(unicorn_sample_time(1000, 3, -1, 8333333) == 1000);
    assert(unicorn_sample_time(1000, 3, 1000, 16666667) == 1000);
    assert(unicorn_sample_time(0, 3, 1000, 8333333) == 0);
    assert(!unicorn_refresh_supported(NULL, 0));
    const size_t size = 0x234eed8;
    unsigned char *game = calloc(1, size);
    assert(game && !unicorn_refresh_supported(game, size));
    memcpy(game + 0x41d54, "\xe8\x87\x8d\xfc\xff\xb0\x01", 7);
    memcpy(game + 0xaae0, "\x55\x48\x89\xe5\x53\x50\xc7\x87\x24\x03", 10);
    memcpy(game + 0x2b200, "\x55\x48\x89\xe5\x41\x56\x53\x48\x89\xf3\x49\x89\xfe", 13);
    memcpy(game + 0x1a312, "\xe8\x29\xc7\xff\xff\x41\x8b\x47\x04", 9);
    memcpy(game + 0x16a40, "\x55\x41\x56\x53\x48\x8d\x05\x25\x96\x5e\x01", 11);
    assert(unicorn_refresh_supported(game, size));
    game[0x1a314] ^= 1;
    assert(!unicorn_refresh_supported(game, size));
    assert(!unicorn_variable_supported(game, size));
    memcpy(game + 0x3cbeaa, "\xe8\x41\x37\x00\x00\xe9\xc3\x00", 8);
    memcpy(game + 0x3cf4ea, "\xe8\xd1\x38\xc4\xff\xc5\xfa\x10", 8);
    memcpy(game + 0x3cf5f0, "\x55\x48\x89\xe5\x53\x48\x83\xec", 8);
    memcpy(game + 0x3cc420, "\x55\x48\x89\xe5\x41\x57\x41\x56", 8);
    memcpy(game + 0x12dc0, "\xc5\xfa\x10\x1f\xc5\xfa\x10\x26", 8);
    memcpy(game + 0x3cbfad, "\xe8\xbe\x34\x00\x00\x41\x80\xbd", 8);
    memcpy(game + 0x45697d, "\xe8\xfe\x0f\x00\x00\x49\x8b\x45", 8);
    memcpy(game + 0x457980, "\x55\x48\x89\xe5\x41\x56\x53\xc5", 8);
    memcpy(game + 0x1a016, "\xe8\xe5\xcb\xff\xff\x48\x81\xc3", 8);
    memcpy(game + 0x16c00, "\x55\x48\x89\xe5\x41\x57\x41\x56", 8);
    assert(unicorn_variable_supported(game, size));
    assert(!unicorn_variable_supported(game, size - 1));
    game[0x3cf4eb] ^= 1;
    assert(!unicorn_variable_supported(game, size));
    game[0x3cf4eb] ^= 1;
    game[0x45697e] ^= 1;
    assert(!unicorn_variable_supported(game, size));
    free(game);
    puts("Unicorn high refresh: ok");
}
