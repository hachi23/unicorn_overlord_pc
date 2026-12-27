/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "unicorn_grid_count.h"
int main(void) {
    static uint8_t cells[129*97*32], types[1024*80], out[192*160], ref[192*160];
    memset(ref,255,12);
    seed_grid_check(out,ref,3,2,5);
    assert(memcmp(out,ref,8) && out[3]==255 && out[4]==255);
    memset(out,255,3);
    assert(memcmp(out,ref,8));
    memset(out+5,255,3);
    assert(!memcmp(out,ref,8));
    const float scales[]={.001f,.125f,.3f,.5f,.75f,1.f,1.1f,1.5f,2.f,4.f,1024.f};
    for (unsigned i=0;i<sizeof types;i++) types[i]=(uint8_t)rand();
    for (unsigned i=0;i<sizeof cells;i++) cells[i]=(uint8_t)rand();
    for (int k=0;k<1500;k++) {
        int w=1+rand()%160,h=1+rand()%160,pitch=w+rand()%32;
        int cols=1+rand()%129,rows=1+rand()%97;
        float scale=scales[k%11];
        memset(ref,0xa5,sizeof ref);
        memcpy(out,ref,sizeof out);
        int expected=0;
        for (int i=0;i<w*h;i++) {
            int x=(int)((i%w)*(1.f/scale))&~1, y=(int)((i/w)*(1.f/scale));
            if (x<cols && y<rows) {
                uint32_t word;
                memcpy(&word,cells+(y*cols+x)*32+8,4);
                if (word>=0x400000 && (types[(word>>22)*80+33]&4)) expected++;
            }
            ref[(i/w)*pitch+i%w]=255;
        }
        assert(grid_count(out,w,h,pitch,scale,cells,cols,rows,types)==expected);
        assert(!memcmp(ref,out,sizeof out));
    }
    assert(grid_count(out,10,10,9,1,cells,1,1,types)==-1);
    assert(grid_count(out,10,10,10,0,cells,1,1,types)==-1);
    puts("1500 grid count comparisons passed");
}
