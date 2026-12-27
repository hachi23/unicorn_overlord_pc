/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef UNICORN_REFRESH_H
#define UNICORN_REFRESH_H
#include <stdint.h>
#include <math.h>
#include <string.h>

typedef struct {
    uint64_t last, phase, last_update;
} UnicornClock;

/* Fractional steps in billionths. Half a step of initial phase absorbs timer
 * jitter around a vblank. Limit catch-up after stalls as the engine does. */
static inline unsigned unicorn_steps(UnicornClock *clock, uint64_t now) {
    if (!clock->last || now < clock->last) {
        *clock = (UnicornClock){now, 500000000, now};
        return 1;
    }
    uint64_t elapsed = now - clock->last;
    clock->last = now;
    if (elapsed > 50000000) elapsed = 50000000;
    clock->phase += elapsed * 60;
    unsigned steps = (unsigned)(clock->phase / 1000000000);
    clock->phase %= 1000000000;
    if (steps) clock->last_update = now;
    return steps;
}

/* Elapsed time for the first continuous movement in this call. Each
 * additional catch-up iteration gets one full step. Start at phase zero. */
static inline unsigned unicorn_variable_steps(UnicornClock *clock, uint64_t now, double *dt) {
    const int reset = !clock->last || now < clock->last;
    const double old = reset ? 0 : (double)clock->phase;
    const unsigned steps = unicorn_steps(clock, now);
    if (reset) clock->phase = 0;
    *dt = (steps ? 1.0 : 0.0) + ((double)clock->phase - old) / 1e9;
    return steps;
}

/* The engine stores time remaining in thousandths of a tick. The end
 * pass already advanced the track. Sample back toward the previous pose
 * without crossing a key boundary or dispatching a key's game event. */
static inline int32_t unicorn_sample_time(int32_t remaining, uint16_t duration, int32_t speed, uint64_t elapsed) {
    if (speed <= 0 || remaining <= 0 || elapsed >= 16666667) return remaining;
    int64_t back = speed * (int64_t)(1000000000 - elapsed * 60) / 1000000000;
    if (remaining + back > duration * 1000) return remaining;
    return remaining + (int32_t)back;
}

/* Round the cumulative target once, including the last fraction of a tick. */
static inline int unicorn_due(int speed, int used, unsigned phase) {
    int target = (int)(((int64_t)speed * phase + 500000000) / 1000000000);
    return target > used ? target - used : 0;
}

/* Fractional powers of v' = (1-rate)*v + rate*target, x' = x + v'.
 * The geometric sum preserves the original distance over a whole tick. */
static inline void unicorn_motion(double *x, double *v, double target, double rate, double dt) {
    double decay = 1 - rate;
    double blend = 1 - pow(decay, dt);
    *x += target * dt + (*v - target) * decay * blend / rate;
    *v += (target - *v) * blend;
}

static inline int unicorn_refresh_supported(const unsigned char *code, size_t size) {
    return size >= 0x1603228 &&
        !memcmp(code + 0x41d54, "\xe8\x87\x8d\xfc\xff\xb0\x01", 7) &&
        !memcmp(code + 0xaae0, "\x55\x48\x89\xe5\x53\x50\xc7\x87\x24\x03", 10) &&
        !memcmp(code + 0x2b200, "\x55\x48\x89\xe5\x41\x56\x53\x48\x89\xf3\x49\x89\xfe", 13) &&
        !memcmp(code + 0x1a312, "\xe8\x29\xc7\xff\xff\x41\x8b\x47\x04", 9) &&
        !memcmp(code + 0x16a40, "\x55\x41\x56\x53\x48\x8d\x05\x25\x96\x5e\x01", 11);
}
/* 0x3cc420 skips frozen views. 0x2799c0 mutates each active shake
 * channel, so never rebuild those views on an intermediate update. */
static inline int unicorn_follow_allowed(const unsigned char *camera, const unsigned char *field) {
    uint16_t state;
    memcpy(&state, camera + 0x14, sizeof(state));
    if (field[0xcf11] & 1) return 0;
    if (state == 3 && ((field[0xcf08] & 1) || ((field[0xcf10] | field[0xcf0c]) & 8)))
        return 0;
    for (int i = 0; i < 8; ++i)
        if (camera[0x1c8 + i * 0x2c]) return 0;
    return 1;
}

static inline double unicorn_follow_rate(double rate, double dt) {
    return dt > 0 ? 1 - pow(1 - rate, dt) : 0;
}

static inline int unicorn_variable_supported(const unsigned char *code, size_t size) {
    return size >= 0x234eed8 &&
        !memcmp(code + 0x3cbeaa, "\xe8\x41\x37\x00\x00\xe9\xc3\x00", 8) &&
        !memcmp(code + 0x3cf4ea, "\xe8\xd1\x38\xc4\xff\xc5\xfa\x10", 8) &&
        !memcmp(code + 0x3cf5f0, "\x55\x48\x89\xe5\x53\x48\x83\xec", 8) &&
        !memcmp(code + 0x3cc420, "\x55\x48\x89\xe5\x41\x57\x41\x56", 8) &&
        !memcmp(code + 0x12dc0, "\xc5\xfa\x10\x1f\xc5\xfa\x10\x26", 8) &&
        !memcmp(code + 0x3cbfad, "\xe8\xbe\x34\x00\x00\x41\x80\xbd", 8) &&
        !memcmp(code + 0x45697d, "\xe8\xfe\x0f\x00\x00\x49\x8b\x45", 8) &&
        !memcmp(code + 0x457980, "\x55\x48\x89\xe5\x41\x56\x53\xc5", 8) &&
        !memcmp(code + 0x1a016, "\xe8\xe5\xcb\xff\xff\x48\x81\xc3", 8) &&
        !memcmp(code + 0x16c00, "\x55\x48\x89\xe5\x41\x57\x41\x56", 8);
}
#endif
