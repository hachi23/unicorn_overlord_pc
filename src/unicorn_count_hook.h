/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "unicorn_grid_count.h"
static int verify_count;
static ABI int count_cells(unsigned char *state, unsigned char *scene, uint8_t *out, int original) {
    /* Grid dimensions and cell stride from the v01.04 loop at 0x406e3c. */
    if (!state || !scene || !out) return verify_count ? original:-1;
    int width,height,pitch,cols,rows;
    float scale;
    const uint8_t *cells;
    memcpy(&pitch,state+0x2c0f4,4);
    memcpy(&width,state+0x2c104,4);
    memcpy(&height,state+0x2c108,4);
    memcpy(&scale,state+0x2c10c,4);
    memcpy(&cols,scene+0x240,4);
    memcpy(&rows,scene+0x244,4);
    memcpy(&cells,scene+0x228,8);
    size_t span=width>0 && height>0 && height<=8192 && pitch>=width && pitch<=16384 ?
        (size_t)(height-1)*pitch+width : 0;
    uint8_t *dst=verify_count ? (span ? malloc(span):NULL) : out;
    if (!dst) return verify_count ? original:-1;
    if (verify_count) seed_grid_check(dst,out,width,height,pitch);
    uint64_t start=monotonic_ns();
    int n=grid_count(dst,width,height,pitch,scale,cells,cols,rows,image+0x14f4c40);
    double ms=(monotonic_ns()-start)*1e-6;
    if (verify_count) {
        if (n<0) {
            puts("Count verify: unsupported input, skipped");
            free(dst);
            return original;
        }
        printf("Count verify: %dx%d pitch %d scale %g grid %dx%d count %d original %d output_diff %d time %.3f\n",
               width,height,pitch,scale,cols,rows,n,original,memcmp(dst,out,span)!=0,ms);
        free(dst);
        return original;
    }
    printf("Grid count: %d time %.3f\n",n,ms);
    return n;
}

/* SysV x86-64. In verification mode intercept the result store. Otherwise
 * replace the loop setup and branch back to the original on unsupported sizes. */
static void install_count_hook(const char *app0, Segment *segments, uint64_t count) {
    /* VW_GRID_COUNT=1 enables the optimization, verify compares with the original. */
    const char *env=getenv("VW_GRID_COUNT");
    if (!deck_mode(app0,env,&verify_count)) return;
    const uint32_t entry=0x406e3c, finish=0x40771e;
    if (!mapped(segments,count,entry,finish+9-entry) ||
        !mapped(segments,count,0x14f4c40,1024*80)) return;
    if (deck_signature(entry,0x406f3e)!=0x3f89784au ||
        deck_signature(finish,finish+9)!=0x82bf9a58u) return;
    unsigned char *stub=allocate(page_size), *p=stub;
    const uintptr_t hook=(uintptr_t)count_cells;
    /* sub eax,esi; mov ecx,eax (reference count); pass r13,r15,r14. */
    if (verify_count) { memcpy(p,"\x29\xf0\x89\xc1",4); p+=4; }
    memcpy(p,"\x4c\x89\xef\x4c\x89\xfe\x4c\x89\xf2\x48\xb8",11); p+=11;
    memcpy(p,&hook,8); p+=8;
    memcpy(p,"\xff\xd0",2); p+=2;
    if (!verify_count) {
        /* On success, jump to the result store. Otherwise replay the
         * displaced width load and restore the original zero accumulator. */
        memcpy(p,"\x85\xc0\x78\x07\x31\xf6\xe9",7); p+=7;
        int64_t rel=(intptr_t)(image+finish)-(intptr_t)(p+4);
        if (rel<INT32_MIN || rel>INT32_MAX) return;
        int32_t d=(int32_t)rel;
        memcpy(p,&d,4); p+=4;
        *p++=0x31; *p++=0xf6;
        memcpy(p,image+entry,7); p+=7;
    } else { memcpy(p,image+finish+2,7); p+=7; }
    *p++=0xe9;
    const unsigned at=verify_count ? finish:entry, len=verify_count ? 9:7;
    int64_t rel=(intptr_t)(image+at+len)-(intptr_t)(p+4);
    if (rel<INT32_MIN || rel>INT32_MAX) return;
    int32_t d=(int32_t)rel;
    memcpy(p,&d,4);
    protect(stub,page_size,5);
    if (install_jump(at,len,stub)) printf("Grid counting: %s\n",env);
}
