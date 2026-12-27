/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef UNICORN_TRACKS_H
#define UNICORN_TRACKS_H
#include "unicorn_refresh.h"

/* The loader supplies advance_track, tests supply a counting version. */
/* The track updater accepts thousandths of a frame. Only split advances
 * wholly inside one key. The engine owns key changes, callbacks and stops.
 * Look up by identity only when the engine supplies a live track again. */
typedef struct {
    uintptr_t track, owner;
    uint64_t key;
    int remaining, speed, used;
    unsigned epoch;
} TrackAdvance;
enum { TRACK_SLOTS = 16384 };
static TrackAdvance *track_table;
static _Thread_local unsigned track_epoch, track_phase, track_writes, track_extra;
static _Thread_local int track_active, track_between;

static int track_time(unsigned char *track) {
    int value;
    memcpy(&value, track + 0xb8, 4);
    return value;
}

static TrackAdvance *track_slot(unsigned char *track) {
    uintptr_t id = (uintptr_t)track;
    return &track_table[((id >> 4) ^ (id >> 16)) & (TRACK_SLOTS - 1)];
}

static void advance_pending(unsigned char *track, unsigned phase) {
    TrackAdvance *a = track_slot(track);
    if (a->track != (uintptr_t)track) return;
    uintptr_t owner;
    uint64_t key;
    memcpy(&owner, track + 0xb0, 8);
    memcpy(&key, track + 0xd0, 8);
    if (a->owner != owner || a->key != key || a->remaining != track_time(track) ||
        track_epoch - a->epoch > 1) {
        a->track = 0;
        return;
    }
    int delta = unicorn_due(a->speed, a->used, phase);
    if (!delta) return;
    advance_track(track, delta);
    a->used += delta;
    a->remaining -= delta;
    if (track_time(track) != a->remaining || a->used == a->speed) a->track = 0;
    if (track_time(track) == a->remaining) {
        ++track_writes;
        if (track_between) ++track_extra;
    }
}

static void split_advance(unsigned char *track, int speed) {
    if (!track_active) {
        advance_track(track, speed);
        return;
    }
    advance_pending(track, 1000000000);
    TrackAdvance *a = track_slot(track);
    int remaining = track_time(track);
    if (speed <= 0 || remaining <= speed || (a->track && track_epoch - a->epoch <= 1)) {
        advance_track(track, speed);
        return;
    }
    /* Let the original function process entry events and flags now. */
    advance_track(track, 0);
    if (track_time(track) != remaining) return;
    *a = (TrackAdvance){.track=(uintptr_t)track, .remaining=remaining,
                        .speed=speed, .epoch=track_epoch};
    memcpy(&a->owner, track + 0xb0, 8);
    memcpy(&a->key, track + 0xd0, 8);
    advance_pending(track, track_phase);
}

#endif
