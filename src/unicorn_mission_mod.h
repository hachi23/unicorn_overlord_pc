/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "unicorn_mission_slots.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Known Mission Squad Editor data fields, in unshifted editor coordinates.
 * The +0x100 in the text header is a Switch file header, not an image RVA.
 * The six Switch instruction patches are deliberately never mapped. */
static inline uint32_t mission_field(uint32_t key, unsigned bytes) {
    if (key >= 0x28120b8 && key < 0x28120b8 + 2100*136 && bytes == 4) {
        uint32_t n = key - 0x28120b8;
        if (n%136 >= 60 && n%136 <= 128 && !(n%4)) return 0x150a288 + n;
    } else if (key >= 0x2787f28 && key < 0x2787f28 + 468*304 && bytes == 4) {
        uint32_t n = key - 0x2787f28;
        /* Skill conditions have 296-byte rows on CUSA36381 01.04. */
        if (n%304 == 172 || n%304 == 176) return 0x148fa60 + n/304*296 + n%304;
    } else if (key >= 0x276dd68 && key < 0x276dd68 + 600*72 && bytes == 2) {
        uint32_t n = key - 0x276dd68;
        if (n%72 >= 56 && n%72 <= 62 && !(n%2)) return 0x146b200 + n;
    } else if (key >= 0x270af48 && key < 0x270af48 + 203*72 && bytes == 4) {
        uint32_t n = key - 0x270af48;
        if (!(n%4)) return 0x140c9c0 + n;
    } else if (key >= 0xd36d94 && key < 0xd36d94 + 74*140 && bytes == 4) {
        uint32_t n = key - 0xd36d94, field = n%140;
        if (!(n%4) && ((field >= 32 && field < 64) || (field >= 80 && field < 112))) return 0xd62be0 + n;
    } else if (key >= 0xd13e30 && key < 0xd13e30 + 56*12 && bytes == 2) {
        uint32_t n = key - 0xd13e30;
        if (n%12 <= 4 && !(n%2)) return 0xd41610 + n;
    }
    return 0;
}

static inline uint64_t mission_fingerprint(uint64_t h, const unsigned char *data, size_t length) {
    for (size_t i=0; i<length; ++i) h = (h ^ data[i]) * UINT64_C(1099511628211);
    return h;
}

/* Call before relocation. Fingerprint every destination before changing any
 * data, including repeated condition writes in the author's original order. */
static int mission_apply(unsigned char *memory, size_t size, const char *path) {
    struct Edit { uint32_t offset; unsigned char value[4], bytes; };
    const uint64_t seed = UINT64_C(14695981039346656037);
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    struct Edit *edits = calloc(6918, sizeof(*edits));
    uint64_t source = seed, original = seed;
    char line[256];
    int count = 0, applied = 0;
    if (!edits) goto done;
    while (fgets(line,sizeof(line),file)) {
        size_t length = strlen(line);
        source = mission_fingerprint(source,(const unsigned char *)line,length);
        if (line[0]=='@' || line[0]=='/') continue;
        if (length && line[length-1]=='\n') --length;
        if ((length!=13 && length!=17) || line[8]!=' ') goto done;
        line[8]=0;
        uint32_t key = (uint32_t)strtoul(line,NULL,16);
        if (key < 0xd13e30) continue;
        unsigned bytes = (unsigned)(length-9)/2;
        uint32_t at = mission_field(key,bytes);
        if (!at || at+bytes > size || count >= 6918) goto done;
        struct Edit *e = &edits[count++];
        e->offset = at;
        e->bytes = (unsigned char)bytes;
        for (unsigned j=0;j<bytes;++j) {
            char hex[3] = {line[9+j*2],line[10+j*2],0};
            e->value[j] = (unsigned char)strtoul(hex,NULL,16);
        }
        original = mission_fingerprint(original,memory+at,bytes);
    }
    if (ferror(file)) goto done;
    if (!(count==1850 && source==UINT64_C(0xdb41d00f32e2a938) && original==UINT64_C(0x743f440eb6652e06)) &&
        !(count==6918 && source==UINT64_C(0x36d513cccfedc59f) && original==UINT64_C(0x295e03fefa82052f))) goto done;
    if (size < MISSION_SLOT_END || !mission_fixed_slots(memory + MISSION_SLOT_START, size - MISSION_SLOT_START)) goto done;
    for (int i=0;i<count;++i) {
        /* The editor writes zero padding over the PC tactics name pointer.
         * Keep it in the verified fingerprint but leave relocation data intact. */
        uint32_t n = edits[i].offset - 0x140c9c0;
        if (n < 203*72 && n%72 >= 64) continue;
        memcpy(memory+edits[i].offset,edits[i].value,edits[i].bytes);
        ++applied;
    }
done:
    free(edits);
    fclose(file);
    return applied;
}
