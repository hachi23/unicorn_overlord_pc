/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "unicorn_names.h"
static _Thread_local NameIndex *current_names;
static int verify_names;
typedef uintptr_t (ABI *NamePass)(uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t);
static NamePass original_name_pass;

static ABI uintptr_t name_pass(uintptr_t a,uintptr_t b,uintptr_t c,uintptr_t d,uintptr_t e,uintptr_t f) {
    NameIndex names={0}, *outer=current_names;
    current_names=&names;
    uintptr_t result=original_name_pass(a,b,c,d,e,f);
    current_names=outer;
    if (verify_names && names.calls)
        printf("Name pass: queries %u scanned %u mismatches %u\n",names.calls,names.scanned,names.mismatches);
    free(names.slots);
    return result;
}

static ABI unsigned char *lookup_name(unsigned char *base,unsigned char *end,const char *key) {
    NameIndex *idx=current_names;
    unsigned char *p=find_name(idx,base,end,key);
    if (verify_names && idx) {
        unsigned char *expected=linear_name(base,end,key);
        idx->mismatches+=p!=expected;
        return expected;
    }
    return p;
}

/* v01.04 only. Check the entire enclosing pass before changing any site.
 * Each loop consumes rbx (first), r14 (end) and r13 (query). The success
 * continuation checks rbx against end, including the empty-table path. */
static void install_name_pass(const char *app0,Segment *segments,uint64_t count) {
    /* VW_NAME_INDEX=1 enables the optimization, verify compares with the original. */
    const char *opt=getenv("VW_NAME_INDEX");
    if (!deck_mode(app0,opt,&verify_names)) return;
    const unsigned start=0x57cc60, limit=0x57e080;
    if (!mapped(segments,count,start,limit-start)) return;
    if (deck_signature(start,limit)!=0x7d33a960u) return;
    const unsigned loops[]={0x57d3e0,0x57d460}, resume[]={0x57d9e5,0x57da55};
    unsigned char *stub=allocate(page_size);
    if (!jump_reaches(start,stub)) return;
    unsigned char *original=deck_entry(stub,(uintptr_t)name_pass,start);
    for (unsigned i=0;i<2;i++) {
        unsigned char *p=stub+64*(i+1);
        if (!jump_reaches(loops[i],p)) return;
        /* mov rdi,rbx; mov rsi,r14; mov rdx,r13; call lookup; mov rbx,rax */
        memcpy(p,"\x48\x89\xdf\x4c\x89\xf6\x4c\x89\xea\x48\xb8",11);
        uintptr_t fn=(uintptr_t)lookup_name;
        memcpy(p+11,&fn,8);
        memcpy(p+19,"\xff\xd0\x48\x89\xc3\xe9",6);
        int64_t delta=(intptr_t)(image+resume[i])-(intptr_t)(p+29);
        if (delta<INT32_MIN || delta>INT32_MAX) return;
        int32_t rel=(int32_t)delta;
        memcpy(p+25,&rel,4);
    }
    protect(stub,page_size,5);
    original_name_pass=(NamePass)(uintptr_t)original;
    install_jump(start,6,stub);
    for (unsigned i=0;i<2;i++) install_jump(loops[i],6,stub+64*(i+1));
    printf("Name indexing: %s\n",opt);
}
