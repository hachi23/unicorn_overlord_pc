/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <stdio.h>
#include "unicorn_names.h"
int main(void) {
    unsigned char records[257*NAME_STRIDE];
    char labels[257][24];
    for (unsigned i=0;i<257;i++) {
        snprintf(labels[i],sizeof labels[i],"layer-%u",i%211);
        const char *s=labels[i];
        memcpy(records+i*NAME_STRIDE,&s,sizeof s);
    }
    NameIndex index={0};
    unsigned char *end=records+sizeof records;
    assert(find_name(&index,records,end,labels[3])==records+3*NAME_STRIDE);
    assert(index.scanned==4);
    assert(find_name(&index,records,end,"absent")==end);
    for (unsigned k=0;k<10000;k++) {
        const char *key=labels[rand()%257];
        unsigned char *base=records+(k/1000)*NAME_STRIDE;
        assert(find_name(&index,base,end,key)==linear_name(base,end,key));
    }
    assert(find_name(&index,end,end,"")==end);
    assert(find_name(&index,end,records,"absent")==records);
    assert(find_name(&index,records,end-1,"absent")==end-1);
    assert(linear_name(records,end-1,"absent")==end-1);
    assert(linear_name(end,records,"absent")==records);
    assert(find_name(&index,NULL,end,"absent")==end);
    index.mismatches=1;
    assert(find_name(&index,records,end,labels[3])==records+3*NAME_STRIDE);
    free(index.slots);
    puts("Name index: 10000 comparisons passed");
}
