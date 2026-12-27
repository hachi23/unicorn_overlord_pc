/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <stdint.h>
#include <string.h>

/* CUSA36381 01.04 unit init. Each non-weapon slot branches to its
 * first-free search on either a range or a bit-test failure. Fall through
 * to the game's existing indexed stores. Keep zero/default handling intact.
 * Validate the entire block before editing the private image. */
#define MISSION_SLOT_START 0x2f3f70u
#define MISSION_SLOT_END   0x2f4080u
static inline int mission_fixed_slots(unsigned char *block, size_t length) {
    static const struct { uint32_t pc; unsigned char branch[6]; } sites[] = {
        {0x2f3f70,{0x0f,0x87,0x70,2,0,0}}, {0x2f3f8e,{0x0f,0x83,0x52,2,0,0}},
        {0x2f3fe8,{0x0f,0x87,0x4e,2,0,0}}, {0x2f4003,{0x0f,0x83,0x33,2,0,0}},
        {0x2f405a,{0x0f,0x87,0x32,2,0,0}}, {0x2f407a,{0x0f,0x83,0x12,2,0,0}}
    };
    if (length < MISSION_SLOT_END - MISSION_SLOT_START) return 0;
    for (unsigned i=0; i<6; ++i)
        if (memcmp(block + (sites[i].pc - MISSION_SLOT_START), sites[i].branch, 6)) return 0;
    for (unsigned i=0; i<6; ++i)
        memset(block + (sites[i].pc - MISSION_SLOT_START), 0x90, 6);
    return 1;
}
