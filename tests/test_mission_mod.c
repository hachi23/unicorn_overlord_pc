/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "../src/unicorn_mission_mod.h"
#include <assert.h>

/* Optional integration arguments: boot-linked.bin and both original main.pchtxt files. */
int main(int argc, char **argv) {
    assert(mission_field(0xdd138,4)==0);
    assert(mission_field(0x276dd68+56,2)==0x146b200+56);
    assert(mission_field(0x276dd68+56,4)==0);
    assert(mission_field(0x276dd68+64,2)==0);
    assert(mission_field(0x2787f28+304*467+176,4)==0x148fa60+296*467+176);
    assert(mission_field(0x2787f28+304*468+176,4)==0);
    assert(mission_field(0x28120b8+136*2099+128,4)==0x150a288+136*2099+128);
    assert(mission_field(0x28120b8+136*2100+60,4)==0);
    if (argc==1) return 0;
    assert(argc==4);
    FILE *file=fopen(argv[1],"rb");
    assert(file);
    uint64_t size;
    assert(!fseek(file,8,SEEK_SET) && fread(&size,8,1,file)==1);
    assert(size>0x1550000 && size<128*1024*1024);
    unsigned char *base=malloc(size), *working=malloc(size);
    assert(base && working && !fseek(file,-(long)size,SEEK_END));
    assert(fread(base,1,size,file)==size);
    fclose(file);
    for (int i=2;i<=3;++i) {
        memcpy(working,base,size);
        assert(mission_apply(working,size,argv[i])==(i==2 ? 1850 : 6888));
        assert(memcmp(working,base,size));
        for (unsigned row=0; row<203; ++row) {
            unsigned ptr=0x140c9c0 + row*72 + 64;
            assert(!memcmp(working+ptr,base+ptr,8));
        }
        const unsigned sites[] = {0x2f3f70,0x2f3f8e,0x2f3fe8,0x2f4003,0x2f405a,0x2f407a};
        for (int j=0;j<6;++j) {
            for (int k=0;k<6;++k) assert(working[sites[j]+k]==0x90);
            memcpy(working+sites[j],base+sites[j],6);
        }
        assert(!memcmp(working,base,0xd41610));
        assert(!mission_apply(working,size,argv[i]));
        memcpy(working,base,size);
        working[sites[5]] ^= 1;
        assert(!mission_apply(working,size,argv[i]));
        working[sites[5]] ^= 1;
        assert(!memcmp(working,base,size));
        assert(!mission_apply(working,0x1400000,argv[i]));
        assert(!memcmp(working,base,size));
    }
    free(base);
    free(working);
}
