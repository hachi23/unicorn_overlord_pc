/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "unicorn_grid_select.h"
typedef void (ABI *GridBatch)(unsigned char *, unsigned, unsigned);
static GridBatch grid_original;
static int grid_verify;

static ABI void grid_batch(unsigned char *grid, unsigned slot, unsigned force) {
    /* Restrict optimization to full rebuilds. Leave incremental updates alone. */
    if ((force & 255) != 1 || slot > 1) {
        grid_original(grid,slot,force);
        return;
    }
    /* v01.04 0x3cfcd0 reads the region vector at grid+104. */
    GridRegion *r, *end;
    memcpy(&r,grid+104,8);
    memcpy(&end,grid+112,8);
    const uintptr_t size=(uintptr_t)end-(uintptr_t)r;
    if (!r || size<48 || size>1024*sizeof(*r) || size%sizeof(*r)) {
        grid_original(grid,slot,force);
        return;
    }
    uint64_t t=monotonic_ns();
    unsigned n=size/sizeof(*r), kept[1024];
    unsigned k=grid_select(r,n,kept);
    if (!k || k==n) {
        grid_original(grid,slot,force);
        return;
    }
    unsigned char *cells, *last, *before=NULL, *after=NULL;
    memcpy(&cells,grid+8,8);
    memcpy(&last,grid+16,8);
    size_t bytes=(uintptr_t)last-(uintptr_t)cells;
    GridRegion *backup=NULL;
    if (grid_verify) {
        if (!cells || !bytes || bytes>128u*1024*1024 || !(before=malloc(bytes)) ||
            !(after=malloc(bytes)) || !(backup=malloc(2*size))) {
            free(before); free(after);
            grid_original(grid,slot,force);
            return;
        }
        memcpy(before,cells,bytes);
        memcpy(backup,r,size);
        t=monotonic_ns();
    }
    /* Mark survivors in the original list so traversal order is unchanged. */
    for (unsigned i=0;i<n;i++) r[i].flags[slot]&=~1u;
    for (unsigned i=0;i<k;i++) r[kept[i]].flags[slot]|=1u;
    grid_original(grid,slot,0);
    double ms=(monotonic_ns()-t)*1e-6;
    if (grid_verify) {
        /* Compare both flag words to the actual reference pass, including
         * any side effects outside the selected slot. */
        memcpy(backup+n,r,size);
        memcpy(after,cells,bytes);
        memcpy(cells,before,bytes);
        memcpy(r,backup,size);
        t=monotonic_ns();
        grid_original(grid,slot,force);
        double ref=(monotonic_ns()-t)*1e-6;
        unsigned flag_diff=0;
        for (unsigned i=0;i<n;i++)
            flag_diff+=memcmp(r[i].flags,backup[n+i].flags,sizeof(r[i].flags))!=0;
        size_t diff=0;
        if (memcmp(after,cells,bytes)) for(size_t i=0;i<bytes;i+=32)
            diff+=memcmp(after+i,cells+i,bytes-i<32?bytes-i:32)!=0;
        printf("Grid verify: %u/%u slot %u force %u cells %zu diff %zu flag_diff %u time %.3f original %.3f\n",
               k,n,slot,force&255,bytes/32,diff,flag_diff,ms,ref);
        free(after); free(before); free(backup);
    } else if (n>=10) printf("Grid batch: %u/%u time %.3f\n",k,n,ms);
}

static void install_grid_batch(const char *app0, Segment *segments, uint64_t count) {
    /* VW_GRID_BATCH=1 enables the optimization, verify compares with the original. */
    const char *env=getenv("VW_GRID_BATCH");
    if (!deck_mode(app0,env,&grid_verify)) return;
    const uint64_t at=0x3cfcd0;
    if (!mapped(segments,count,0x3cf7e0,0x3cfe68-0x3cf7e0)) return;
    if (deck_signature(at,0x3cfe68)!=0xc17ecc3du ||
        deck_signature(0x3cf7e0,0x3cfccb)!=0xfab05297u) return;
    unsigned char *stub=allocate(page_size);
    unsigned char *original=deck_entry(stub,(uintptr_t)grid_batch,at);
    protect(stub,page_size,5);
    grid_original=(GridBatch)(uintptr_t)original;
    if (install_jump(at,6,stub)) printf("Grid batching: %s\n",env);
}
