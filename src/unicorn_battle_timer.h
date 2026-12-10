/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Battle Timer Freeze (port of melisand.re Battle Timer Freeze, #128).
 *
 * Freezes the in-stage battle clock while keeping all other game timers intact.
 *
 * PS4 CUSA36381 v01.04 address:
 *   0x4ccec0 (UcStageClock::Update, exclusive vtable 0x1569bd8 used only by [0x234eec0] + 0x970):
 *   0x4ccec6: cmp byte ptr [rdi + 0x50], 0  (80 7f 50 00)
 *             jne 0x4cceec                  (75 20)
 *   When unicorn_battle_timer_freeze != 0, the hook jumps straight to 0x4cceec (early return),
 *   skipping `add qword ptr [rbx + 0x48], rax` so elapsed stage frames never advance.
 */
#ifndef UNICORN_BATTLE_TIMER_H
#define UNICORN_BATTLE_TIMER_H

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
    UNICORN_BATTLE_TIMER_CHECK_OFFSET  = 0x4ccec6u,
    UNICORN_BATTLE_TIMER_RETURN_DELTA  = 0x20u,
};

static uint32_t unicorn_battle_timer_freeze; /* 0 = Normal (vanilla), 1 = Frozen */

/* Emits the timer-freeze trampoline into `stub` (needs >= 48 bytes, within +/-2 GiB of `site`).
 * Preserves all registers and stack alignment. */
static inline size_t unicorn_battle_timer_emit_stub(unsigned char *stub,
                                                    const unsigned char *continue_addr,
                                                    const unsigned char *return_addr,
                                                    const uint32_t *flag_ptr) {
    const uintptr_t flag_addr = (uintptr_t)flag_ptr;
    static const unsigned char pre[] = {
        0x50,                   /* push rax */
        0x48, 0xb8,             /* movabs rax, &unicorn_battle_timer_freeze */
    };
    static const unsigned char mid[] = {
        0x83, 0x38, 0x00,       /* cmp dword ptr [rax], 0 */
        0x58,                   /* pop rax (preserves flags) */
        0x75, 0x0b,             /* jne frozen (+11 bytes) */
        0x80, 0x7f, 0x50, 0x00, /* cmp byte ptr [rdi + 0x50], 0 */
        0x75, 0x05,             /* jne frozen (+5 bytes) */
    };
    size_t n = 0;
    memcpy(stub + n, pre, sizeof(pre)); n += sizeof(pre);
    memcpy(stub + n, &flag_addr, 8); n += 8;
    memcpy(stub + n, mid, sizeof(mid)); n += sizeof(mid);

    const int64_t disp_cont = (int64_t)(uintptr_t)continue_addr - (int64_t)(uintptr_t)(stub + n + 5);
    if (disp_cont < INT32_MIN || disp_cont > INT32_MAX) return 0;
    const int32_t rel_cont = (int32_t)disp_cont;
    stub[n++] = 0xe9;
    memcpy(stub + n, &rel_cont, 4); n += 4;

    const int64_t disp_ret = (int64_t)(uintptr_t)return_addr - (int64_t)(uintptr_t)(stub + n + 5);
    if (disp_ret < INT32_MIN || disp_ret > INT32_MAX) return 0;
    const int32_t rel_ret = (int32_t)disp_ret;
    stub[n++] = 0xe9;
    memcpy(stub + n, &rel_ret, 4); n += 4;
    return n;
}

/* Patches `image + check_off` to jump to the trampoline written into `stub_page` (>= 64 bytes,
 * executable, within +/-2 GiB of `image + check_off`). Returns 1 on success, 0 on mismatch. */
static inline int unicorn_battle_timer_patch(unsigned char *image, uint64_t image_size,
                                             uint32_t check_off, unsigned char *stub_page,
                                             uint32_t initial_freeze) {
    static const unsigned char expected[6] = {
        0x80, 0x7f, 0x50, 0x00, 0x75, 0x20
    };
    if (!image || !stub_page || !check_off) return 0;
    if ((uint64_t)check_off + sizeof(expected) + UNICORN_BATTLE_TIMER_RETURN_DELTA > image_size) return 0;
    if (memcmp(image + check_off, expected, sizeof(expected)) != 0) return 0;

    const unsigned char *continue_addr = image + check_off + sizeof(expected);
    const unsigned char *return_addr = continue_addr + UNICORN_BATTLE_TIMER_RETURN_DELTA;
    if (!unicorn_battle_timer_emit_stub(stub_page, continue_addr, return_addr,
                                        &unicorn_battle_timer_freeze)) {
        return 0;
    }

    const int64_t disp = (int64_t)(uintptr_t)stub_page - (int64_t)(uintptr_t)(image + check_off + 5);
    if (disp < INT32_MIN || disp > INT32_MAX) return 0;

    __atomic_store_n(&unicorn_battle_timer_freeze, initial_freeze ? 1u : 0u, __ATOMIC_RELEASE);

    const int32_t rel = (int32_t)disp;
    image[check_off] = 0xe9;
    memcpy(image + check_off + 1, &rel, 4);
    image[check_off + 5] = 0x90;
    return 1;
}

#endif
