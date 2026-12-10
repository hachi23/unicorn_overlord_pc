/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Unit tests for Imperfect Battle Preview (src/unicorn_battle_preview.h, #128). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "../src/unicorn_battle_preview.h"

static void test_five_run_average_and_seed_xor(void) {
    unsigned char *battle = calloc(1, 0x1a500);
    assert(battle != NULL);

    const uint32_t base_seed = 0x12345678u;
    memcpy(battle + UNICORN_BATTLE_SEED_FIELD, &base_seed, 4);
    battle[UNICORN_BATTLE_FLAGS_PREVIEW_BYTE] = UNICORN_BATTLE_FLAGS_PREVIEW_BIT;

    __atomic_store_n(&unicorn_battle_preview_mode, 1u, __ATOMIC_RELEASE);
    unicorn_battle_preview_state = (UnicornBattlePreviewState){0, 0, 0};

    const uint32_t hp0_runs[5] = {100, 120, 80, 110, 90}; /* sum = 500, avg = 100 */
    const uint32_t hp1_runs[5] = {50,  40,  60, 70,  30}; /* sum = 250, avg = 50  */

    for (uint32_t run = 0; run < 5; ++run) {
        /* Each run gets a distinct XOR'd seed (seed ^ 0 .. seed ^ 4). */
        const uint32_t got_seed = unicorn_battle_preview_on_seed(battle);
        assert(got_seed == (base_seed ^ run));

        uint16_t state = 11, substate = 3;
        memcpy(battle + UNICORN_BATTLE_STATE_OFFSET, &state, 2);
        memcpy(battle + UNICORN_BATTLE_SUBSTATE_OFFSET, &substate, 2);
        memcpy(battle + UNICORN_BATTLE_HP0_OFFSET, &hp0_runs[run], 4);
        memcpy(battle + UNICORN_BATTLE_HP1_OFFSET, &hp1_runs[run], 4);

        unicorn_battle_preview_on_finish(battle);

        if (run < 4) {
            /* Must NOT mark simulation complete yet; must reset state & substate to 0. */
            assert((battle[UNICORN_BATTLE_FLAGS_DONE_BYTE] & UNICORN_BATTLE_FLAGS_DONE_BIT) == 0);
            uint16_t s = 99, sub = 99;
            memcpy(&s, battle + UNICORN_BATTLE_STATE_OFFSET, 2);
            memcpy(&sub, battle + UNICORN_BATTLE_SUBSTATE_OFFSET, 2);
            assert(s == 0 && sub == 0);
        } else {
            /* 5th run: averaged HP written back, preview flag cleared, done flag set. */
            assert((battle[UNICORN_BATTLE_FLAGS_DONE_BYTE] & UNICORN_BATTLE_FLAGS_DONE_BIT) != 0);
            assert((battle[UNICORN_BATTLE_FLAGS_PREVIEW_BYTE] & UNICORN_BATTLE_FLAGS_PREVIEW_BIT) == 0);
            uint32_t out0 = 0, out1 = 0;
            memcpy(&out0, battle + UNICORN_BATTLE_HP0_OFFSET, 4);
            memcpy(&out1, battle + UNICORN_BATTLE_HP1_OFFSET, 4);
            assert(out0 == 100u && out1 == 50u);
            assert(unicorn_battle_preview_state.sim_count == 0);
        }
    }

    /* Real battle (no preview flag) runs once with exact base seed even when mode == 1. */
    battle[UNICORN_BATTLE_FLAGS_DONE_BYTE] = 0;
    battle[UNICORN_BATTLE_FLAGS_PREVIEW_BYTE] = 0;
    assert(unicorn_battle_preview_on_seed(battle) == base_seed);
    uint32_t real_hp0 = 77u;
    memcpy(battle + UNICORN_BATTLE_HP0_OFFSET, &real_hp0, 4);
    unicorn_battle_preview_on_finish(battle);
    assert((battle[UNICORN_BATTLE_FLAGS_DONE_BYTE] & UNICORN_BATTLE_FLAGS_DONE_BIT) != 0);
    uint32_t got_real = 0;
    memcpy(&got_real, battle + UNICORN_BATTLE_HP0_OFFSET, 4);
    assert(got_real == 77u);

    free(battle);
}

static void test_patch_signature_and_trampoline_emission(void) {
    /* Allocate image + stub within +/-2 GiB of each other. */
    const size_t total = 0x400000;
    unsigned char *mem = mmap(NULL, total, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(mem != MAP_FAILED);

    unsigned char *image = mem;
    unsigned char *stub = mem + 0x3f0000;
    static const unsigned char finish_sig[9] = {0x41, 0x80, 0x8c, 0x24, 0x24, 0xa4, 0x01, 0x00, 0x08};
    static const unsigned char seed_sig[7]   = {0x41, 0x8b, 0xbd, 0x88, 0xd4, 0x00, 0x00};

    memcpy(image + UNICORN_BATTLE_PREVIEW_FINISH_OFFSET, finish_sig, sizeof(finish_sig));
    memcpy(image + UNICORN_BATTLE_PREVIEW_SEED_OFFSET, seed_sig, sizeof(seed_sig));

    int ok = unicorn_battle_preview_patch(image, 0x3f0000,
                                          UNICORN_BATTLE_PREVIEW_FINISH_OFFSET,
                                          UNICORN_BATTLE_PREVIEW_SEED_OFFSET,
                                          stub, 1u);
    assert(ok == 1);
    assert(image[UNICORN_BATTLE_PREVIEW_FINISH_OFFSET] == 0xe8);
    assert(image[UNICORN_BATTLE_PREVIEW_SEED_OFFSET] == 0xe8);
    assert(__atomic_load_n(&unicorn_battle_preview_mode, __ATOMIC_RELAXED) == 1u);

    /* Mismatched bytes must be refused cleanly. */
    assert(unicorn_battle_preview_patch(image, 0x3f0000,
                                        UNICORN_BATTLE_PREVIEW_FINISH_OFFSET,
                                        UNICORN_BATTLE_PREVIEW_SEED_OFFSET,
                                        stub, 1u) == 0);
    munmap(mem, total);
}

typedef int (*hide_check_fn)(unsigned char *battle);

static void test_hide_battle_forecast_execution(void) {
    const size_t total = 0x2000;
    unsigned char *mem = mmap(NULL, total, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(mem != MAP_FAILED);

    /* Wrapper 1 (rax-based, like UcUI_StBattleForecast @ 0x98bc8d):
     *   mov rax, rdi                         (48 89 f8)
     *   test byte ptr [rax + 0x1a424], 8     (f6 80 24 a4 01 00 08) <- patched
     *   setne al; movzx eax, al; ret         (0f 95 c0 0f b6 c0 c3)
     */
    const uint32_t fn1_off = 0x100;
    const uint32_t site1 = fn1_off + 3;
    static const unsigned char w1[] = {
        0x48, 0x89, 0xf8,
        0xf6, 0x80, 0x24, 0xa4, 0x01, 0x00, 0x08,
        0x0f, 0x95, 0xc0, 0x0f, 0xb6, 0xc0, 0xc3,
    };
    memcpy(mem + fn1_off, w1, sizeof(w1));

    /* Wrapper 2 (rbx-based, like UcUI_FlBattleForecast @ 0x98f1a1):
     *   push rbx; mov rbx, rdi               (53 48 89 fb)
     *   test byte ptr [rbx + 0x1a424], 8     (f6 83 24 a4 01 00 08) <- patched
     *   setne al; movzx eax, al; pop rbx; ret(0f 95 c0 0f b6 c0 5b c3)
     */
    const uint32_t fn2_off = 0x180;
    const uint32_t site2 = fn2_off + 4;
    static const unsigned char w2[] = {
        0x53, 0x48, 0x89, 0xfb,
        0xf6, 0x83, 0x24, 0xa4, 0x01, 0x00, 0x08,
        0x0f, 0x95, 0xc0, 0x0f, 0xb6, 0xc0, 0x5b, 0xc3,
    };
    memcpy(mem + fn2_off, w2, sizeof(w2));

    unsigned char *stub = mem + 0x1000;
    int patched = unicorn_battle_preview_patch_hide(mem, 0x1000, site1, site2, 0, stub);
    assert(patched == 2);
    assert(mprotect(mem, total, PROT_READ | PROT_EXEC) == 0);

    unsigned char *battle = calloc(1, 0x1a500);
    assert(battle != NULL);
    battle[UNICORN_BATTLE_FLAGS_DONE_BYTE] = UNICORN_BATTLE_FLAGS_DONE_BIT;

    hide_check_fn check_rax = (hide_check_fn)(uintptr_t)(mem + fn1_off);
    hide_check_fn check_rbx = (hide_check_fn)(uintptr_t)(mem + fn2_off);

    /* Mode 0 (Exact) & Mode 1 (Imperfect): DONE bit visible (returns 1). */
    __atomic_store_n(&unicorn_battle_preview_mode, 0u, __ATOMIC_RELEASE);
    assert(check_rax(battle) == 1 && check_rbx(battle) == 1);
    __atomic_store_n(&unicorn_battle_preview_mode, 1u, __ATOMIC_RELEASE);
    assert(check_rax(battle) == 1 && check_rbx(battle) == 1);

    /* Mode 2 (Hidden): forecast suppressed (returns 0 even when DONE bit is set). */
    __atomic_store_n(&unicorn_battle_preview_mode, 2u, __ATOMIC_RELEASE);
    assert(check_rax(battle) == 0 && check_rbx(battle) == 0);

    /* Mode 0 with DONE bit clear: returns 0. */
    battle[UNICORN_BATTLE_FLAGS_DONE_BYTE] = 0;
    __atomic_store_n(&unicorn_battle_preview_mode, 0u, __ATOMIC_RELEASE);
    assert(check_rax(battle) == 0 && check_rbx(battle) == 0);

    free(battle);
    munmap(mem, total);
}

int main(void) {
    test_five_run_average_and_seed_xor();
    test_patch_signature_and_trampoline_emission();
    test_hide_battle_forecast_execution();
    printf("test_battle_preview: OK\n");
    return 0;
}
