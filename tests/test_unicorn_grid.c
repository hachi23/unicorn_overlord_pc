/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include "unicorn_grid_select.h"

int main(void) {
    GridRegion r[192]={0};
    float bounds[192][6]={0};
    unsigned kept[192];
    assert(!grid_select(r,1,kept));
    for (unsigned trial=0;trial<800;trial++) {
        unsigned n=2+rand()%191;
        for (unsigned i=0;i<n;i++) {
            float *p=bounds[i];
            p[0]=rand()%30-15; p[2]=rand()%30-15;
            p[3]=p[0]+rand()%24; p[5]=p[2]+rand()%24;
            r[i].bounds=i && rand()%5==0 ? r[i-1].bounds : p;
            r[i].flags[0]=rand()%4; r[i].flags[1]=rand()%4;
        }
        unsigned k=grid_select(r,n,kept);
        unsigned expected=0;
        for (unsigned i=0;i<n;i++) {
            int needed=1;
            for (unsigned j=0;j<n;j++) {
                if (i==j) continue;
                const float *a=r[i].bounds,*b=r[j].bounds;
                if (a[0]<b[0] || a[2]<b[2] || a[3]>b[3] || a[5]>b[5]) continue;
                if (j>i || a[0]!=b[0] || a[2]!=b[2] || a[3]!=b[3] || a[5]!=b[5]) needed=0;
            }
            int found=0;
            for (unsigned j=0;j<k;j++) found+=kept[j]==i;
            assert(found==needed);
            expected+=needed;
        }
        assert(expected==k);
    }
    puts("800 batch comparisons passed");
}
