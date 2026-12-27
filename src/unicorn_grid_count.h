/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdint.h>
#include <string.h>

/* The reference already contains the result. Ensure skipped writes fail
 * the comparison while keeping row padding available for overrun checks. */
static void seed_grid_check(uint8_t *dst,const uint8_t *ref,int width,int height,int pitch) {
    for (int y=0;y<height;y++) {
        size_t offset=(size_t)y*pitch;
        memset(dst+offset,0,width);
        if (y+1<height) memcpy(dst+offset+width,ref+offset+width,pitch-width);
    }
}

/* Compute the count and fill only the active area of each output row.
 * The guest samples even columns of 32-byte records. Adjacent output
 * rows that sample the same input row contribute identical counts. */
static int grid_count(uint8_t *out, int width, int height, int pitch, float scale,
                      const uint8_t *cells, int cols, int rows, const uint8_t *types) {
    if (!out || !types || width<1 || height<1 || width>8192 || height>8192 || pitch<width || pitch>16384 ||
        !cells || cols<1 || rows<1 || (int64_t)cols*rows>INT32_MAX ||
        !(scale>=0.001f && scale<=1024.f)) return -1;
    if (scale==1.f && width<=cols && height<=rows) {
        /* The even-column mask maps both members of a pair to its first
         * record. Count a final odd column only once. */
        uint8_t marked[1024]={0};
        for (unsigned t=1;t<1024;t++) marked[t]=(types[t*80+33]>>2)&1;
        int total=0;
        for (int y=0;y<height;y++) {
            const uint8_t *row=cells+(size_t)y*cols*32;
            int pairs=0;
            for (int x=0;x<width-1;x+=2) {
                uint32_t word;
                memcpy(&word,row+(size_t)x*32+8,4);
                pairs+=marked[word>>22];
            }
            total+=pairs*2;
            if (width&1) {
                uint32_t word;
                memcpy(&word,row+(size_t)(width-1)*32+8,4);
                total+=marked[word>>22];
            }
            memset(out+(size_t)y*pitch,255,width);
        }
        return total;
    }
    const float step = 1.f / scale;
    uint32_t xmap[8192];
    int valid=0;
    while (valid<width) {
        int x=(int)((float)valid*step)&~1;
        if (x>=cols) break;
        xmap[valid++]=x;
    }
    int total=0, previous=-1, row_count=0;
    for (int i=0;i<height;i++) {
        int y=(int)((float)i*step);
        if (y!=previous) {
            previous=y;
            row_count=0;
            if (y<rows) {
                const uint8_t *row=cells+(size_t)y*cols*32;
                for (int j=0;j<valid;j++) {
                    uint32_t word;
                    memcpy(&word,row+(size_t)xmap[j]*32+8,4);
                    unsigned type=word>>22;
                    row_count+=type && (types[type*80+33]&4);
                }
            }
        }
        total+=row_count;
        memset(out+(size_t)i*pitch,255,width);
    }
    return total;
}
