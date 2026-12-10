/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Executable x86-64 unit tests for Battle Timer Freeze (src/unicorn_battle_timer.h, #128). */
#define _GNU_SOURCE
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "../src/unicorn_battle_timer.h"

typedef void (*timer_tick_fn)(unsigned char *clock_obj);

static void test_timer_freeze_trampoline_execution(void) {
    const size_t total = 0x2000;
    unsigned char *mem = mmap(NULL, total, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(mem != MAP_FAILED);

    /* Minimal synthetic UcStageClock::Update mirroring PS4 0x4ccec6:
     *   +0x00: cmp byte ptr [rdi + 0x50], 0   (80 7f 50 00)
     *   +0x04: jne +0x20 -> +0x26             (75 20)
     *   +0x06: add qword ptr [rdi + 0x48], 1  (48 83 47 48 01)
     *   +0x0b..+0x25: nops (27 bytes)
     *   +0x26: ret                            (c3)
     */
    const uint32_t check_off = 0x100;
    unsigned char *fn_code = mem + check_off;
    static const unsigned char sig[6] = {0x80, 0x7f, 0x50, 0x00, 0x75, 0x20};
    memcpy(fn_code, sig, sizeof(sig));
    static const unsigned char inc_body[5] = {0x48, 0x83, 0x47, 0x48, 0x01};
    memcpy(fn_code + 6, inc_body, sizeof(inc_body));
    memset(fn_code + 11, 0x90, 27);
    fn_code[6 + UNICORN_BATTLE_TIMER_RETURN_DELTA] = 0xc3;

    unsigned char *stub = mem + 0x1000;
    int ok = unicorn_battle_timer_patch(mem, 0x1000, check_off, stub, 0u);
    assert(ok == 1);
    assert(fn_code[0] == 0xe9);
    assert(fn_code[5] == 0x90);

    /* Refuses already-patched/mismatched bytes cleanly. */
    assert(unicorn_battle_timer_patch(mem, 0x1000, check_off, stub, 0u) == 0);

    assert(mprotect(mem, total, PROT_READ | PROT_EXEC) == 0);

    unsigned char clock_obj[0x60];
    memset(clock_obj, 0, sizeof(clock_obj));
    timer_tick_fn tick = (timer_tick_fn)(uintptr_t)fn_code;

    /* 1. Freeze=0, game paused=0 -> ticks normally. */
    __atomic_store_n(&unicorn_battle_timer_freeze, 0u, __ATOMIC_RELEASE);
    tick(clock_obj);
    uint64_t frames = 0;
    memcpy(&frames, clock_obj + 0x48, 8);
    assert(frames == 1u);

    /* 2. Freeze=0, game paused=1 -> does NOT tick (vanilla pause preserved). */
    clock_obj[0x50] = 1;
    tick(clock_obj);
    memcpy(&frames, clock_obj + 0x48, 8);
    assert(frames == 1u);

    /* 3. Freeze=1, game paused=0 -> frozen! */
    clock_obj[0x50] = 0;
    __atomic_store_n(&unicorn_battle_timer_freeze, 1u, __ATOMIC_RELEASE);
    tick(clock_obj);
    tick(clock_obj);
    memcpy(&frames, clock_obj + 0x48, 8);
    assert(frames == 1u);

    /* 4. Live unfreeze: Freeze=0 -> resumes ticking. */
    __atomic_store_n(&unicorn_battle_timer_freeze, 0u, __ATOMIC_RELEASE);
    tick(clock_obj);
    memcpy(&frames, clock_obj + 0x48, 8);
    assert(frames == 2u);

    munmap(mem, total);
}

int main(void) {
    test_timer_freeze_trampoline_execution();
    printf("test_battle_timer: OK\n");
    return 0;
}
