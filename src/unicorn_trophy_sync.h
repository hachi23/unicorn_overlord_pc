/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Retroactive trophy evaluator for Unicorn Overlord (CUSA36381) saves.
 * Inspects PS4 UCSAVEFILE.DATA (0x4DF720 bytes, "UCSD" v0x1C50D5) and
 * UCGLOBALDATA.DAT ("UCSG" v0x1C50D5) read-only using offsets verified from
 * CUSA36381 v01.04 eboot.elf. Included by src/trophies.h. */
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    UO_SAVE_SIZE = 0x4DF720u,
    UO_SAVE_VERSION = 0x1C50D5u,
    UO_SAVE_RENOWN_OFF = 0x24u,          /* v01.04 0x281c6b: int32_t renown */
    UO_SAVE_QUESTS_OFF = 0x420890u,      /* v01.04 0x2818b3: uint32_t quests[256] (3 = cleared) */
    UO_SAVE_QUESTS_COUNT = 256u,
    UO_QUEST_CLEARED = 3u,
    UO_SAVE_TREASURES_START = 149u,      /* v01.04 0x8f2a81: save+0x420ae4 (30 treasure quests) */
    UO_SAVE_TREASURES_COUNT = 30u,
    UO_SAVE_DINING_OFF = 0x425D90u,      /* v01.04 0x885c73: int32_t tavern_dining_count */
    UO_GLOBAL_MIN_SIZE = 0x40u,
    UO_GLOBAL_CLEARED_ONCE_OFF = 0x3Cu   /* v01.04 0x510e80 / 0x5adecf: uint8_t cleared_once */
};

static uint32_t uo_read_u32(const uint8_t *buf, size_t off) {
    uint32_t v;
    memcpy(&v, buf + off, sizeof v);
    return v;
}

static int32_t uo_read_i32(const uint8_t *buf, size_t off) {
    int32_t v;
    memcpy(&v, buf + off, sizeof v);
    return v;
}

static uint64_t uo_trophy_mask_from_buffers(const uint8_t *save, size_t save_len,
                                            const uint8_t *global, size_t global_len) {
    uint64_t mask = 0;

    if (save && save_len == UO_SAVE_SIZE &&
        memcmp(save + 4, "UCSD", 4) == 0 &&
        uo_read_u32(save, 8) == UO_SAVE_VERSION) {

        /* Main quest completion trophies (v01.04 0x281f00 switch table @ 0xaf4a08). */
        static const struct { uint16_t quest_id; uint8_t trophy_id; } main_quests[] = {
            { 5,  2}, /* The Priestess, Abducted */
            {16,  3}, /* Another Prince */
            {18,  4}, /* Heir to the Dragonlands */
            {24,  5}, /* O'er Wood and Water */
            {27,  6}, /* The Witch's Word */
            {33,  7}, /* Legacy of the Lion Kings */
            {36,  8}, /* A Fleeting Dream */
            {41,  9}, /* Bound by Sacred Oath */
            {42, 10}, /* The Holy March */
            {43, 11}, /* Unicorn Overlord */
            {44, 12}, /* Dying Breath of an Empire Fallen */
        };
        for (size_t i = 0; i < sizeof main_quests / sizeof *main_quests; ++i) {
            uint32_t st = uo_read_u32(save, UO_SAVE_QUESTS_OFF + (size_t)main_quests[i].quest_id * 4u);
            if (st == UO_QUEST_CLEARED) mask |= 1ULL << main_quests[i].trophy_id;
        }

        /* Cleared quest count milestones (v01.04 0x281880..0x281c2f). */
        uint32_t cleared_quests = 0;
        for (uint32_t i = 0; i < UO_SAVE_QUESTS_COUNT; ++i) {
            if (uo_read_u32(save, UO_SAVE_QUESTS_OFF + (size_t)i * 4u) == UO_QUEST_CLEARED)
                ++cleared_quests;
        }
        if (cleared_quests >= 30u)  mask |= 1ULL << 17; /* It's a Start */
        if (cleared_quests >= 60u)  mask |= 1ULL << 18; /* A Hero's Journey */
        if (cleared_quests >= 90u)  mask |= 1ULL << 19; /* Liberator of Nations */
        if (cleared_quests >= 120u) mask |= 1ULL << 20; /* Legendary Champion */
        if (cleared_quests >= 150u) mask |= 1ULL << 21; /* Savior of Fevrith */

        /* Buried treasures (v01.04 0x8f2a5d..0x8f2ac3: 30 treasure quests at +0x420ae4). */
        uint32_t treasures = 0;
        for (uint32_t i = 0; i < UO_SAVE_TREASURES_COUNT; ++i) {
            uint32_t q = UO_SAVE_TREASURES_START + i;
            if (uo_read_u32(save, UO_SAVE_QUESTS_OFF + (size_t)q * 4u) == UO_QUEST_CLEARED)
                ++treasures;
        }
        if (treasures >= 5u)  mask |= 1ULL << 40; /* Treasure Hunter */
        if (treasures >= 10u) mask |= 1ULL << 41; /* Treasure Collector */
        if (treasures >= 20u) mask |= 1ULL << 42; /* Treasure Master */

        /* Renown Rank D/C/B/A/S (v01.04 0x281c40..0x281cff). */
        int32_t renown = uo_read_i32(save, UO_SAVE_RENOWN_OFF);
        if (renown >= 120)  mask |= 1ULL << 43; /* Nascent Days (D) */
        if (renown >= 450)  mask |= 1ULL << 44; /* Whispers in the Streets (C) */
        if (renown >= 1750) mask |= 1ULL << 45; /* Growing Cries of Revolution (B) */
        if (renown >= 3000) mask |= 1ULL << 46; /* Beloved by All (A) */
        if (renown >= 5000) mask |= 1ULL << 47; /* History Shall Speak their Names (S) */

        /* Entered Cornia overworld after prologue (v01.04 0x9aa705). */
        if (renown > 0 || cleared_quests > 0) mask |= 1ULL << 1; /* The Unicorn Ring */

        /* Tavern dining (v01.04 0x885c73: >= 10 meals). */
        int32_t dining = uo_read_i32(save, UO_SAVE_DINING_OFF);
        if (dining >= 10) mask |= 1ULL << 30; /* Foodie */
    }

    if (global && global_len >= UO_GLOBAL_MIN_SIZE &&
        memcmp(global + 4, "UCSG", 4) == 0 &&
        uo_read_u32(global, 8) == UO_SAVE_VERSION) {
        if (global[UO_GLOBAL_CLEARED_ONCE_OFF] != 0)
            mask |= 1ULL << 15; /* Peace in Our Time */
    }

    return mask;
}

static uint64_t uo_trophy_mask_from_files(const char *save_path, const char *global_path) {
    uint8_t *save_buf = NULL;
    size_t save_len = 0;
    uint8_t global_buf[UO_GLOBAL_MIN_SIZE];
    size_t global_len = 0;

    if (save_path && *save_path) {
        FILE *f = fopen(save_path, "rb");
        if (f) {
            if (!fseek(f, 0, SEEK_END)) {
                long sz = ftell(f);
                if (sz == (long)UO_SAVE_SIZE && !fseek(f, 0, SEEK_SET)) {
                    save_buf = (uint8_t *)malloc(UO_SAVE_SIZE);
                    if (save_buf && fread(save_buf, 1, UO_SAVE_SIZE, f) == UO_SAVE_SIZE)
                        save_len = UO_SAVE_SIZE;
                }
            }
            fclose(f);
        }
    }

    if (global_path && *global_path) {
        FILE *f = fopen(global_path, "rb");
        if (f) {
            if (fread(global_buf, 1, sizeof global_buf, f) == sizeof global_buf)
                global_len = sizeof global_buf;
            fclose(f);
        }
    }

    uint64_t mask = uo_trophy_mask_from_buffers(save_buf, save_len, global_buf, global_len);
    free(save_buf);
    return mask;
}
