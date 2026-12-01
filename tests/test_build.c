/* src/unicorn_build.h: v01.04 addresses stay; in the Hong Kong 1.05 build they move to where
 * tools/re/map_addresses.py found the same bytes; outside the known ranges there is none. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "unicorn_build.h"
#include "unicorn_true_zenoiran.h"

int main(void) {
    assert(unicorn_address(0x233e34) == 0x233e34);
    assert(unicorn_address(UNICORN_TRUE_ZENOIRAN_OFFSET) == 0x5adecf);
    unicorn_build = UNICORN_HK0105;
    assert(unicorn_address(UNICORN_TRUE_ZENOIRAN_OFFSET) == 0x5af34f); /* True Zenoiran (#110) */
    assert(unicorn_address(0x233e34) == 0x2341f4); /* text language */
    assert(unicorn_address(0x1fdfc0) == 0x1fe370); /* CRILAYLA decompressor */
    assert(unicorn_address(0x735490) == 0x732dc0); /* Options: open */
    assert(unicorn_address(0x2b590) == 0x2b710);   /* text lookup */
    assert(unicorn_address(0xd7c9f0) == 0xd7a930); /* Options rows table */
    assert(unicorn_address(0xaf3350) == 0xaf11a0); /* 9/16 */
    assert(unicorn_address(0xaf26f0) == 0xaf0510); /* RENDERBUFFER heap size */
    /* the graphics library entries the native renderer hooks (src/native_rec.c) */
    assert(unicorn_address(0x2146d0) == 0x214a80); /* Gnmx: target mask */
    assert(unicorn_address(0x215b10) == 0x215ec0); /* Gnmx: primitive setup */
    assert(unicorn_address(0x218ae0) == 0x218ea0); /* Gnmx: colour target */
    assert(unicorn_address(0x21c050) == 0x21c410); /* Gnmx: submit and flip */
    assert(unicorn_address(0x21c1f0) == 0x21c5b0); /* Gnmx: viewport */
    assert(unicorn_address(0x3ede0) == 0x3ef70);   /* engine: fill memory */
    assert(unicorn_address(0x20df20) == 0x20e2d0); /* detile a surface region */
    assert(unicorn_address(0x1602ad8) == 0x1602ad8);
    assert(unicorn_address(0x500000) == 0);

    /* True Zenoiran patch (#110): live RIP-relative patch, startup fallback, and signature check. */
    static const unsigned char sig[12] = {0x44, 0x08, 0xf8, 0x0f, 0xb6, 0xc0, 0x83, 0xe0, 0x01, 0x83, 0xc8, 0x04};
    unsigned char buf[64];
    memset(buf, 0x90, sizeof(buf));
    memcpy(buf + 16, sig, sizeof(sig));
    uint32_t *slot = (uint32_t *)(buf + 48);
    assert(unicorn_true_zenoiran_patch(buf, sizeof(buf), 16, slot, 0) == 2);
    assert(*slot == 4u);
    assert(buf[19] == 0x83 && buf[20] == 0xe0 && buf[21] == 0x01);
    assert(buf[22] == 0x0b && buf[23] == 0x05);
    int32_t disp = 0;
    memcpy(&disp, buf + 24, 4);
    assert(disp == (int32_t)(48 - (16 + 12)));

    /* Fallback 1-byte startup patch when no live slot is provided. */
    memcpy(buf + 16, sig, sizeof(sig));
    assert(unicorn_true_zenoiran_patch(buf, sizeof(buf), 16, NULL, 0) == 0 && buf[27] == 0x04);
    assert(unicorn_true_zenoiran_patch(buf, sizeof(buf), 16, NULL, 1) == 1 && buf[27] == 0x05);

    /* Wrong signature must be rejected untouched. */
    buf[16] = 0x00;
    assert(unicorn_true_zenoiran_patch(buf, sizeof(buf), 16, slot, 1) == 0);

    puts("build: ok");
    return 0;
}
