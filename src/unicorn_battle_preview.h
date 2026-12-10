/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Imperfect Battle Preview (5-run averaged forecast, port of melisand.re/LvZo9pKrMX, #128).
 *
 * By default Unicorn Overlord simulates the battle once with the exact RNG seed the real
 * battle will use. This hook runs the preview simulation 5 times with different seeds
 * (seed ^ 0 .. seed ^ 4), averages both squads' simulated remaining HP, and writes the
 * averaged values back to UcBattle before marking the preview complete. Real battles
 * (without the preview flag bit 0x100000) are untouched and run once with the exact seed.
 *
 * PS4 CUSA36381 v01.04 addresses & UcBattle struct offsets:
 *   0x312688 (FUN_0030fef0): or byte ptr [r12 + 0x1a424], 8  (9 bytes: 41 80 8c 24 24 a4 01 00 08)
 *   0x3149b9 (FUN_00314370): mov edi, dword ptr [r13 + 0xd488] (7 bytes: 41 8b bd 88 d4 00 00)
 *   0x98bc8d (UcUI_StBattleForecast):  test byte ptr [rax + 0x1a424], 8 (7 bytes: f6 80 24 a4 01 00 08)
 *   0x98f1a1 (UcUI_FlBattleForecast):  test byte ptr [rbx + 0x1a424], 8 (7 bytes: f6 83 24 a4 01 00 08)
 *   0x98feff (UcUI_StBattleForecast2): test byte ptr [rax + 0x1a424], 8 (7 bytes: f6 80 24 a4 01 00 08)
 *   UcBattle + 0x0014: uint16_t state (reset to 0 to re-run simulation)
 *   UcBattle + 0x0016: uint16_t substate (reset to 0)
 *   UcBattle + 0x0d488: uint32_t rng_seed
 *   UcBattle + 0x0dbec: uint32_t team1_end_hp (Switch: 0xdba8, +0x44 on PS4)
 *   UcBattle + 0x1425c: uint32_t team0_end_hp (Switch: 0x14218, +0x44 on PS4; stride 0x6670)
 *   UcBattle + 0x1a424: battle flags byte 0 (bit 0x08 = simulation complete)
 *   UcBattle + 0x1a426: battle flags byte 2 (bit 0x10 = 0x100000 = preview simulation)
 */
#ifndef UNICORN_BATTLE_PREVIEW_H
#define UNICORN_BATTLE_PREVIEW_H

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifndef ABI
#ifndef ABI
#if defined(__x86_64__) || defined(_M_X64)
#define ABI __attribute__((sysv_abi))
#else
#define ABI
#endif
#endif
#endif

enum {
    UNICORN_BATTLE_PREVIEW_FINISH_OFFSET = 0x312688u,
    UNICORN_BATTLE_PREVIEW_SEED_OFFSET   = 0x3149b9u,
    UNICORN_BATTLE_FORECAST_ST_OFFSET    = 0x98bc8du,
    UNICORN_BATTLE_FORECAST_FL_OFFSET    = 0x98f1a1u,
    UNICORN_BATTLE_FORECAST_ST2_OFFSET   = 0x98feffu,
    UNICORN_BATTLE_STATE_OFFSET          = 0x00014u,
    UNICORN_BATTLE_SUBSTATE_OFFSET       = 0x00016u,
    UNICORN_BATTLE_SEED_FIELD            = 0x0d488u,
    UNICORN_BATTLE_HP1_OFFSET            = 0x0dbecu,
    UNICORN_BATTLE_HP0_OFFSET            = 0x1425cu,
    UNICORN_BATTLE_FLAGS_DONE_BYTE       = 0x1a424u,
    UNICORN_BATTLE_FLAGS_DONE_BIT        = 0x08u,
    UNICORN_BATTLE_FLAGS_PREVIEW_BYTE    = 0x1a426u,
    UNICORN_BATTLE_FLAGS_PREVIEW_BIT     = 0x10u,
    UNICORN_BATTLE_PREVIEW_RUNS          = 5u,
};

typedef struct {
    uint32_t sim_count;
    uint32_t sum_hp0;
    uint32_t sum_hp1;
} UnicornBattlePreviewState;

static UnicornBattlePreviewState unicorn_battle_preview_state;
static uint32_t unicorn_battle_preview_mode; /* 0 = Exact (vanilla), 1 = Imperfect (5-run avg), 2 = Hidden */

static void ABI unicorn_battle_preview_on_finish(unsigned char *battle) {
    const uint32_t mode = __atomic_load_n(&unicorn_battle_preview_mode, __ATOMIC_ACQUIRE);
    const int is_preview = (battle[UNICORN_BATTLE_FLAGS_PREVIEW_BYTE] & UNICORN_BATTLE_FLAGS_PREVIEW_BIT) != 0;
    if (mode != 1u || !is_preview) {
        if (!is_preview) {
            unicorn_battle_preview_state.sim_count = 0;
            unicorn_battle_preview_state.sum_hp0 = 0;
            unicorn_battle_preview_state.sum_hp1 = 0;
        }
        battle[UNICORN_BATTLE_FLAGS_DONE_BYTE] |= UNICORN_BATTLE_FLAGS_DONE_BIT;
        return;
    }

    uint32_t hp0 = 0, hp1 = 0;
    memcpy(&hp0, battle + UNICORN_BATTLE_HP0_OFFSET, 4);
    memcpy(&hp1, battle + UNICORN_BATTLE_HP1_OFFSET, 4);
    unicorn_battle_preview_state.sim_count += 1u;
    unicorn_battle_preview_state.sum_hp0 += hp0;
    unicorn_battle_preview_state.sum_hp1 += hp1;

    if (unicorn_battle_preview_state.sim_count < UNICORN_BATTLE_PREVIEW_RUNS) {
        uint16_t zero = 0;
        memcpy(battle + UNICORN_BATTLE_STATE_OFFSET, &zero, 2);
        memcpy(battle + UNICORN_BATTLE_SUBSTATE_OFFSET, &zero, 2);
        return;
    }

    const uint32_t avg0 = unicorn_battle_preview_state.sum_hp0 / UNICORN_BATTLE_PREVIEW_RUNS;
    const uint32_t avg1 = unicorn_battle_preview_state.sum_hp1 / UNICORN_BATTLE_PREVIEW_RUNS;
    memcpy(battle + UNICORN_BATTLE_HP0_OFFSET, &avg0, 4);
    memcpy(battle + UNICORN_BATTLE_HP1_OFFSET, &avg1, 4);
    unicorn_battle_preview_state.sim_count = 0;
    unicorn_battle_preview_state.sum_hp0 = 0;
    unicorn_battle_preview_state.sum_hp1 = 0;
    battle[UNICORN_BATTLE_FLAGS_PREVIEW_BYTE] &= (unsigned char)~UNICORN_BATTLE_FLAGS_PREVIEW_BIT;
    battle[UNICORN_BATTLE_FLAGS_DONE_BYTE] |= UNICORN_BATTLE_FLAGS_DONE_BIT;
}

static uint32_t ABI unicorn_battle_preview_on_seed(const unsigned char *battle) {
    uint32_t seed = 0;
    memcpy(&seed, battle + UNICORN_BATTLE_SEED_FIELD, 4);
    const uint32_t mode = __atomic_load_n(&unicorn_battle_preview_mode, __ATOMIC_ACQUIRE);
    if (mode == 1u && (battle[UNICORN_BATTLE_FLAGS_PREVIEW_BYTE] & UNICORN_BATTLE_FLAGS_PREVIEW_BIT)) {
        seed ^= unicorn_battle_preview_state.sim_count;
    }
    return seed;
}

/* Emits the finish trampoline into `stub` (needs >= 48 bytes).
 * Entry from `call stub` at 0x312688 (rsp % 16 == 8); 9 pushes align rsp to 16 bytes. */
static inline size_t unicorn_battle_preview_emit_finish_stub(unsigned char *stub, uintptr_t target) {
    static const unsigned char pre[] = {
        0x50,                   /* push rax */
        0x51,                   /* push rcx */
        0x52,                   /* push rdx */
        0x56,                   /* push rsi */
        0x57,                   /* push rdi */
        0x41, 0x50,             /* push r8 */
        0x41, 0x51,             /* push r9 */
        0x41, 0x52,             /* push r10 */
        0x41, 0x53,             /* push r11 */
        0x4c, 0x89, 0xe7,       /* mov rdi, r12 */
        0x48, 0xb8,             /* movabs rax, imm64 */
    };
    static const unsigned char post[] = {
        0xff, 0xd0,             /* call rax */
        0x41, 0x5b,             /* pop r11 */
        0x41, 0x5a,             /* pop r10 */
        0x41, 0x59,             /* pop r9 */
        0x41, 0x58,             /* pop r8 */
        0x5f,                   /* pop rdi */
        0x5e,                   /* pop rsi */
        0x5a,                   /* pop rdx */
        0x59,                   /* pop rcx */
        0x58,                   /* pop rax */
        0xc3,                   /* ret */
    };
    size_t n = 0;
    memcpy(stub + n, pre, sizeof(pre)); n += sizeof(pre);
    memcpy(stub + n, &target, 8); n += 8;
    memcpy(stub + n, post, sizeof(post)); n += sizeof(post);
    return n;
}

/* Emits the seed trampoline into `stub` (needs >= 64 bytes).
 * Entry from `call stub` at 0x3149b9 (rsp % 16 == 8); 8 pushes + sub rsp, 8 align rsp to 16 bytes.
 * Returns the (possibly XOR'd) seed in edi, preserving all other registers. */
static inline size_t unicorn_battle_preview_emit_seed_stub(unsigned char *stub, uintptr_t target) {
    static const unsigned char pre[] = {
        0x50,                   /* push rax */
        0x51,                   /* push rcx */
        0x52,                   /* push rdx */
        0x56,                   /* push rsi */
        0x41, 0x50,             /* push r8 */
        0x41, 0x51,             /* push r9 */
        0x41, 0x52,             /* push r10 */
        0x41, 0x53,             /* push r11 */
        0x48, 0x83, 0xec, 0x08, /* sub rsp, 8 */
        0x4c, 0x89, 0xef,       /* mov rdi, r13 */
        0x48, 0xb8,             /* movabs rax, imm64 */
    };
    static const unsigned char post[] = {
        0xff, 0xd0,             /* call rax */
        0x89, 0xc7,             /* mov edi, eax */
        0x48, 0x83, 0xc4, 0x08, /* add rsp, 8 */
        0x41, 0x5b,             /* pop r11 */
        0x41, 0x5a,             /* pop r10 */
        0x41, 0x59,             /* pop r9 */
        0x41, 0x58,             /* pop r8 */
        0x5e,                   /* pop rsi */
        0x5a,                   /* pop rdx */
        0x59,                   /* pop rcx */
        0x58,                   /* pop rax */
        0xc3,                   /* ret */
    };
    size_t n = 0;
    memcpy(stub + n, pre, sizeof(pre)); n += sizeof(pre);
    memcpy(stub + n, &target, 8); n += 8;
    memcpy(stub + n, post, sizeof(post)); n += sizeof(post);
    return n;
}

/* Emits a forecast-hide check trampoline into `stub` (needs >= 32 bytes).
 * `modrm` is 0x80 for [rax + 0x1a424] or 0x83 for [rbx + 0x1a424].
 * When mode == 2 (Hidden), returns with ZF=1 (forecast suppressed) without clobbering any register;
 * otherwise executes the original `test byte ptr [reg + 0x1a424], 8`. */
static inline size_t unicorn_battle_preview_emit_hide_stub(unsigned char *stub,
                                                           unsigned char modrm,
                                                           const uint32_t *mode_ptr) {
    const uintptr_t mode_addr = (uintptr_t)mode_ptr;
    static const unsigned char pre[] = {
        0x51,                   /* push rcx */
        0x48, 0xb9,             /* movabs rcx, &unicorn_battle_preview_mode */
    };
    const unsigned char post[] = {
        0x83, 0x39, 0x02,       /* cmp dword ptr [rcx], 2 */
        0x59,                   /* pop rcx (preserves flags) */
        0x74, 0x08,             /* je .hidden (+8 bytes) */
        0xf6, modrm, 0x24, 0xa4, 0x01, 0x00, 0x08, /* test byte ptr [reg + 0x1a424], 8 */
        0xc3,                   /* ret */
        0xa8, 0x00,             /* .hidden: test al, 0 (ZF=1, preserves all regs) */
        0xc3,                   /* ret */
    };
    size_t n = 0;
    memcpy(stub + n, pre, sizeof(pre)); n += sizeof(pre);
    memcpy(stub + n, &mode_addr, 8); n += 8;
    memcpy(stub + n, post, sizeof(post)); n += sizeof(post);
    return n;
}

/* Patches the 3 Battle Forecast UI sites (optional: any 0 offset or byte mismatch is skipped)
 * so mode == 2 (Hidden) suppresses predicted HP/damage display. Returns count of patched sites. */
static inline int unicorn_battle_preview_patch_hide(unsigned char *image, uint64_t image_size,
                                                    uint32_t st_off, uint32_t fl_off, uint32_t st2_off,
                                                    unsigned char *stub_buf) {
    if (!image || !stub_buf) return 0;
    const struct { uint32_t off; unsigned char modrm; } sites[3] = {
        { st_off,  0x80 }, /* test byte ptr [rax + 0x1a424], 8 */
        { fl_off,  0x83 }, /* test byte ptr [rbx + 0x1a424], 8 */
        { st2_off, 0x80 }, /* test byte ptr [rax + 0x1a424], 8 */
    };
    unsigned char *rax_stub = stub_buf;
    const size_t rax_len = unicorn_battle_preview_emit_hide_stub(
        rax_stub, 0x80, &unicorn_battle_preview_mode);
    unsigned char *rbx_stub = stub_buf + ((rax_len + 15u) & ~(size_t)15u);
    unicorn_battle_preview_emit_hide_stub(rbx_stub, 0x83, &unicorn_battle_preview_mode);

    int patched = 0;
    for (int i = 0; i < 3; ++i) {
        const uint32_t off = sites[i].off;
        if (!off || (uint64_t)off + 7u > image_size) continue;
        const unsigned char expected[7] = {
            0xf6, sites[i].modrm, 0x24, 0xa4, 0x01, 0x00, 0x08
        };
        if (memcmp(image + off, expected, 7) != 0) continue;
        unsigned char *target = sites[i].modrm == 0x80 ? rax_stub : rbx_stub;
        const int64_t disp = (int64_t)(uintptr_t)target - (int64_t)(uintptr_t)(image + off + 5);
        if (disp < INT32_MIN || disp > INT32_MAX) continue;
        const int32_t rel = (int32_t)disp;
        image[off] = 0xe8;
        memcpy(image + off + 1, &rel, 4);
        image[off + 5] = 0x90;
        image[off + 6] = 0x90;
        patched++;
    }
    return patched;
}

/* Patches both sites in `image` to call trampolines written into `stub_page` (>= 128 bytes,
 * executable, within +/-2 GiB of both sites). Returns 1 on success, 0 on mismatch/out-of-range. */
static inline int unicorn_battle_preview_patch(unsigned char *image, uint64_t image_size,
                                               uint32_t finish_off, uint32_t seed_off,
                                               unsigned char *stub_page, uint32_t initial_mode) {
    static const unsigned char expected_finish[9] = {
        0x41, 0x80, 0x8c, 0x24, 0x24, 0xa4, 0x01, 0x00, 0x08
    };
    static const unsigned char expected_seed[7] = {
        0x41, 0x8b, 0xbd, 0x88, 0xd4, 0x00, 0x00
    };
    if (!image || !stub_page || !finish_off || !seed_off) return 0;
    if ((uint64_t)finish_off + sizeof(expected_finish) > image_size) return 0;
    if ((uint64_t)seed_off + sizeof(expected_seed) > image_size) return 0;
    if (memcmp(image + finish_off, expected_finish, sizeof(expected_finish)) != 0) return 0;
    if (memcmp(image + seed_off, expected_seed, sizeof(expected_seed)) != 0) return 0;

    unsigned char *finish_stub = stub_page;
    size_t used = unicorn_battle_preview_emit_finish_stub(
        finish_stub, (uintptr_t)unicorn_battle_preview_on_finish);
    unsigned char *seed_stub = stub_page + ((used + 15u) & ~(size_t)15u);
    unicorn_battle_preview_emit_seed_stub(
        seed_stub, (uintptr_t)unicorn_battle_preview_on_seed);

    const int64_t disp_finish = (int64_t)(uintptr_t)finish_stub - (int64_t)(uintptr_t)(image + finish_off + 5);
    const int64_t disp_seed = (int64_t)(uintptr_t)seed_stub - (int64_t)(uintptr_t)(image + seed_off + 5);
    if (disp_finish < INT32_MIN || disp_finish > INT32_MAX) return 0;
    if (disp_seed < INT32_MIN || disp_seed > INT32_MAX) return 0;

    __atomic_store_n(&unicorn_battle_preview_mode, initial_mode <= 2u ? initial_mode : 0u, __ATOMIC_RELEASE);

    const int32_t rel_finish = (int32_t)disp_finish;
    image[finish_off] = 0xe8;
    memcpy(image + finish_off + 1, &rel_finish, 4);
    memset(image + finish_off + 5, 0x90, 4);

    const int32_t rel_seed = (int32_t)disp_seed;
    image[seed_off] = 0xe8;
    memcpy(image + seed_off + 1, &rel_seed, 4);
    memset(image + seed_off + 5, 0x90, 2);
    return 1;
}

#endif
