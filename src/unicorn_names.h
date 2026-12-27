/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef UNICORN_NAMES_H
#define UNICORN_NAMES_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* v01.04 loops 0x57d3e0 and 0x57d460 step 184 bytes per name. */
enum { NAME_STRIDE=184 };
typedef struct {
    unsigned char *base, *end;
    uint32_t *slots;
    unsigned mask, scanned, calls, mismatches;
} NameIndex;

static const char *record_name(const unsigned char *record) {
    const char *s;
    memcpy(&s,record,sizeof(s));
    return s;
}
static int name_range(const unsigned char *p,const unsigned char *end) {
    return p && end && (uintptr_t)end>=(uintptr_t)p &&
           ((uintptr_t)end-(uintptr_t)p)%NAME_STRIDE==0;
}
static unsigned char *linear_name(unsigned char *p,unsigned char *end,const char *name) {
    if (!name_range(p,end) || !name) return end;
    while (p!=end && strcmp(name,record_name(p))) p+=NAME_STRIDE;
    return p;
}
static unsigned name_bucket(const char *s) {
    unsigned h=2166136261u;
    for (;*s;s++) h=(h^(unsigned char)*s)*16777619u;
    return h;
}

/* The two queries in a single visibility pass read the same ordered
 * record names. Index only the prefix a linear search would have read.
 * Store offsets, keep the first duplicate and check collisions by name. */
static unsigned char *find_name(NameIndex *idx,unsigned char *base,unsigned char *end,const char *name) {
    if (!name_range(base,end) || !name) return end;
    size_t bytes=(uintptr_t)end-(uintptr_t)base;
    if (!idx || idx->mismatches || bytes<NAME_STRIDE*32 || bytes>NAME_STRIDE*65536u) return linear_name(base,end,name);
    unsigned n=bytes/NAME_STRIDE;
    ++idx->calls;
    if (idx->base!=base || idx->end!=end) {
        free(idx->slots);
        idx->base=base;
        idx->end=end;
        idx->scanned=0;
        unsigned size=64;
        while (size<2*n) size*=2;
        idx->mask=size-1;
        idx->slots=calloc(size,sizeof(*idx->slots));
    }
    if (!idx->slots) return linear_name(base,end,name);
    unsigned pos=name_bucket(name)&idx->mask;
    while (idx->slots[pos]) {
        unsigned char *p=base+(idx->slots[pos]-1)*NAME_STRIDE;
        if (!strcmp(name,record_name(p))) return p;
        pos=(pos+1)&idx->mask;
    }
    while (idx->scanned<n) {
        unsigned char *p=base+idx->scanned*NAME_STRIDE;
        const char *key=record_name(p);
        unsigned slot=name_bucket(key)&idx->mask;
        while (idx->slots[slot]) slot=(slot+1)&idx->mask;
        idx->slots[slot]=++idx->scanned;
        if (!strcmp(key,name)) return p;
    }
    return end;
}
#endif
