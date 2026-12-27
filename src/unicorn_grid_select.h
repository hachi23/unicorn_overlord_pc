/* SPDX-License-Identifier: GPL-2.0-or-later */
typedef struct { void *unused; const float *bounds; uint32_t flags[2]; } GridRegion;
static int covers(const float *a, const float *b) {
    return a[0]<=b[0] && a[2]<=b[2] && a[3]>=b[3] && a[5]>=b[5];
}

/* Select maximal rectangles only within this invocation, retaining the
 * last occurrence of a tie. The rebuild reads visibility bit 1, while
 * the caller consumes dirty bit 0. Never cache across invocations. */
static unsigned grid_select(const GridRegion *regions, unsigned n, unsigned *kept) {
    unsigned k=0;
    for (unsigned i=0;i<n;i++) {
        const float *a=regions[i].bounds;
        if (!a || !(a[0]<=a[3] && a[2]<=a[5])) return 0;
        unsigned j=0;
        while (j<k) {
            const float *b=regions[kept[j]].bounds;
            if (covers(a,b)) { kept[j]=kept[--k]; continue; }
            if (covers(b,a)) break;
            ++j;
        }
        if (j==k) kept[k++]=i;
    }
    return k;
}
