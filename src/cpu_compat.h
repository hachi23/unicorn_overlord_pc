/* SPDX-License-Identifier: GPL-2.0-or-later */
/* x86-64 pre-Haswell CPU compatibility layer (Intel Sandy Bridge / Ivy Bridge, AMD Bulldozer /
 * Piledriver, and VMs lacking BMI1 / MOVBE / LZCNT).
 *
 * PS4's AMD Jaguar CPU includes AVX, BMI1, MOVBE, and LZCNT. Modern CPUs (Haswell+, Excavator+,
 * Ryzen+) run with zero overhead and zero patching. On older CPUs that have AVX but lack BMI1,
 * MOVBE, or LZCNT:
 *   - Load-time: patches LZCNT (when !has_lzcnt) and TZCNT (when !has_bmi1) inside executable
 *     segments, since pre-Haswell CPUs silently execute F3 0F BD/BC as BSR/BSF without trapping.
 *     5+ byte sites become direct native baseline x86-64 stubs; 4-byte sites become UD2 entries
 *     emulated in the SIGILL / Windows VEH handler.
 *   - Runtime (first trap): SIGILL (Linux) / EXCEPTION_ILLEGAL_INSTRUCTION (Windows) decodes and
 *     emulates BMI1 VEX instructions (andn, bextr, blsr, blsi, blsmsk) and MOVBE (16/32/64-bit
 *     load/store), and lazily patches every 5+ byte site (100% of BMI1, ~96% of MOVBE) with a
 *     red-zone-safe native x86-64 trampoline stub so subsequent executions run at full CPU speed.
 */
#ifndef VW_CPU_COMPAT_H
#define VW_CPU_COMPAT_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
/* Load MinGW's two-argument __cpuid declaration before cpuid.h. */
#include <intrin.h>
#else
#include <signal.h>
#include <ucontext.h>
#endif
#include <cpuid.h>

typedef struct {
    int has_avx;
    int has_bmi1;
    int has_movbe;
    int has_lzcnt;
    int needed; /* 1 when any of BMI1 / MOVBE / LZCNT is missing */
} CpuCompatCaps;

enum {
    CC_OP_NONE = 0,
    CC_OP_ANDN,
    CC_OP_BEXTR,
    CC_OP_BLSR,
    CC_OP_BLSMSK,
    CC_OP_BLSI,
    CC_OP_MOVBE_LOAD,
    CC_OP_MOVBE_STORE,
    CC_OP_LZCNT,
    CC_OP_TZCNT,
};

typedef struct {
    int op;
    int len;      /* total instruction length in bytes */
    int bits;     /* 16, 32, or 64 */
    int dst_reg;  /* 0..15 (for MOVBE_STORE, this is the source register) */
    int vvvv_reg; /* 0..15 (for ANDN/BEXTR) */
    int is_mem;   /* 1 if r/m operand is memory, 0 if register */
    int rm_reg;   /* when !is_mem: register 0..15 */
    /* Memory addressing (when is_mem == 1): */
    int rip_rel;
    int has_base;
    int base_reg;
    int has_index;
    int index_reg;
    int scale; /* 1, 2, 4, 8 */
    int32_t disp;
} CpuCompatInsn;

/* Saved 4-byte UD2-replaced LZCNT/TZCNT instructions (cannot fit a 5-byte JMP rel32). */
enum { CC_MAX_TRAP_SITES = 512, CC_STUB_CAP = 256 * 1024 };
typedef struct {
    uintptr_t addr;
    CpuCompatInsn insn;
} CpuCompatTrapSite;

static CpuCompatCaps cc_caps;
static unsigned char *cc_image;
static size_t cc_image_size;
static unsigned char *cc_slab;
static size_t cc_slab_used;
static size_t cc_slab_cap;
static volatile int cc_lock;
static CpuCompatTrapSite cc_traps[CC_MAX_TRAP_SITES];
static size_t cc_trap_count;
static uint64_t cc_stat_emulated;
static uint64_t cc_stat_jitted;

static void cc_spin_lock(void) {
    while (__atomic_exchange_n(&cc_lock, 1, __ATOMIC_ACQUIRE)) {
        __asm__ volatile("pause");
    }
}
static void cc_spin_unlock(void) {
    __atomic_store_n(&cc_lock, 0, __ATOMIC_RELEASE);
}

static uint64_t cc_xgetbv0(void) {
    uint32_t eax = 0, edx = 0;
    __asm__ volatile("xgetbv" : "=a"(eax), "=d"(edx) : "c"(0));
    return ((uint64_t)edx << 32) | eax;
}

static CpuCompatCaps cpu_compat_detect(void) {
    CpuCompatCaps c = {0, 0, 0, 0, 0};
    unsigned eax = 0, ebx = 0, ecx = 0, edx = 0;
    if (__get_cpuid(1, &eax, &ebx, &ecx, &edx)) {
        const int osxsave = (ecx & (1u << 27)) != 0;
        const int avx = (ecx & (1u << 28)) != 0;
        c.has_avx = avx && osxsave && ((cc_xgetbv0() & 0x6u) == 0x6u);
        c.has_movbe = (ecx & (1u << 22)) != 0;
    }
    if (__get_cpuid_max(0, NULL) >= 7) {
        __cpuid_count(7, 0, eax, ebx, ecx, edx);
        c.has_bmi1 = (ebx & (1u << 3)) != 0;
    }
    if (__get_cpuid(0x80000001u, &eax, &ebx, &ecx, &edx)) {
        c.has_lzcnt = (ecx & (1u << 5)) != 0;
    }
    const char *force = getenv("VW_FORCE_CPU_COMPAT");
    if (force && force[0] == '1') {
        c.has_bmi1 = 0;
        c.has_movbe = 0;
        c.has_lzcnt = 0;
    }
    c.needed = c.has_avx && (!c.has_bmi1 || !c.has_movbe || !c.has_lzcnt);
    cc_caps = c;
    return c;
}

static int cpu_compat_needed(void) { return cc_caps.needed; }

/* ---- x86-64 ModR/M + SIB decoder ---- */
static int cc_decode_modrm(const uint8_t *code, int max_len, int pos, int rex_b, int rex_x,
                           CpuCompatInsn *out, int *reg_field) {
    if (pos >= max_len) return 0;
    const uint8_t modrm = code[pos++];
    const int mod = (modrm >> 6) & 3;
    *reg_field = (modrm >> 3) & 7;
    const int rm = modrm & 7;
    out->is_mem = (mod != 3);
    out->rip_rel = 0;
    out->has_base = 0;
    out->base_reg = 0;
    out->has_index = 0;
    out->index_reg = 0;
    out->scale = 1;
    out->disp = 0;
    if (mod == 3) {
        out->rm_reg = rm | (rex_b ? 8 : 0);
        return pos;
    }
    int disp_bytes = 0;
    if (rm == 4) {
        if (pos >= max_len) return 0;
        const uint8_t sib = code[pos++];
        out->scale = 1 << ((sib >> 6) & 3);
        const int idx = ((sib >> 3) & 7) | (rex_x ? 8 : 0);
        const int base = (sib & 7) | (rex_b ? 8 : 0);
        if (idx != 4) {
            out->has_index = 1;
            out->index_reg = idx;
        }
        if ((sib & 7) == 5 && mod == 0) {
            out->has_base = 0;
            disp_bytes = 4;
        } else {
            out->has_base = 1;
            out->base_reg = base;
            disp_bytes = (mod == 1) ? 1 : (mod == 2 ? 4 : 0);
        }
    } else if (rm == 5 && mod == 0) {
        out->rip_rel = 1;
        disp_bytes = 4;
    } else {
        out->has_base = 1;
        out->base_reg = rm | (rex_b ? 8 : 0);
        disp_bytes = (mod == 1) ? 1 : (mod == 2 ? 4 : 0);
    }
    if (pos + disp_bytes > max_len) return 0;
    if (disp_bytes == 1) {
        out->disp = (int8_t)code[pos];
        pos += 1;
    } else if (disp_bytes == 4) {
        memcpy(&out->disp, code + pos, 4);
        pos += 4;
    }
    return pos;
}

static int cpu_compat_decode(const uint8_t *code, int max_len, CpuCompatInsn *out) {
    memset(out, 0, sizeof(*out));
    if (max_len < 4) return 0;

    /* 1. BMI1 3-byte VEX (0xC4): ANDN, BEXTR, BLSR, BLSMSK, BLSI */
    if (code[0] == 0xC4) {
        if (max_len < 5) return 0;
        const uint8_t b1 = code[1], b2 = code[2], op = code[3];
        const int rex_r = !(b1 & 0x80);
        const int rex_x = !(b1 & 0x40);
        const int rex_b = !(b1 & 0x20);
        const int mmmmm = b1 & 0x1F;
        const int vex_w = (b2 >> 7) & 1;
        const int vvvv = ((~b2) >> 3) & 0x0F;
        const int vex_l = (b2 >> 2) & 1;
        const int pp = b2 & 3;
        if (mmmmm != 2 || vex_l != 0 || pp != 0) return 0;
        int reg_field = 0;
        int end = cc_decode_modrm(code, max_len, 4, rex_b, rex_x, out, &reg_field);
        if (!end) return 0;
        out->bits = vex_w ? 64 : 32;
        out->len = end;
        if (op == 0xF2) {
            out->op = CC_OP_ANDN;
            out->dst_reg = reg_field | (rex_r ? 8 : 0);
            out->vvvv_reg = vvvv;
            return 1;
        }
        if (op == 0xF7) {
            out->op = CC_OP_BEXTR;
            out->dst_reg = reg_field | (rex_r ? 8 : 0);
            out->vvvv_reg = vvvv;
            return 1;
        }
        if (op == 0xF3) {
            if (reg_field == 1) out->op = CC_OP_BLSR;
            else if (reg_field == 2) out->op = CC_OP_BLSMSK;
            else if (reg_field == 3) out->op = CC_OP_BLSI;
            else return 0;
            out->dst_reg = vvvv;
            return 1;
        }
        return 0;
    }

    /* 2. MOVBE: [66] [REX] 0F 38 F0/F1 ModR/M (memory operand only) */
    {
        int pos = 0, p66 = 0, rex = 0;
        if (code[pos] == 0x66) { p66 = 1; ++pos; }
        if (pos < max_len && (code[pos] & 0xF0) == 0x40) { rex = code[pos++]; }
        if (pos + 3 <= max_len && code[pos] == 0x0F && code[pos + 1] == 0x38 &&
            (code[pos + 2] == 0xF0 || code[pos + 2] == 0xF1)) {
            const uint8_t op = code[pos + 2];
            int reg_field = 0;
            int end = cc_decode_modrm(code, max_len, pos + 3, (rex & 1) != 0, (rex & 2) != 0, out, &reg_field);
            if (!end || !out->is_mem) return 0;
            out->op = (op == 0xF0) ? CC_OP_MOVBE_LOAD : CC_OP_MOVBE_STORE;
            out->bits = (rex & 8) ? 64 : (p66 ? 16 : 32);
            out->dst_reg = reg_field | ((rex & 4) ? 8 : 0);
            out->len = end;
            return 1;
        }
    }

    /* 3. LZCNT / TZCNT: F3 [66] [REX] 0F BD/BC ModR/M */
    if (code[0] == 0xF3) {
        int pos = 1, p66 = 0, rex = 0;
        if (pos < max_len && code[pos] == 0x66) { p66 = 1; ++pos; }
        if (pos < max_len && (code[pos] & 0xF0) == 0x40) { rex = code[pos++]; }
        if (pos + 2 <= max_len && code[pos] == 0x0F && (code[pos + 1] == 0xBD || code[pos + 1] == 0xBC)) {
            const uint8_t op = code[pos + 1];
            int reg_field = 0;
            int end = cc_decode_modrm(code, max_len, pos + 2, (rex & 1) != 0, (rex & 2) != 0, out, &reg_field);
            if (!end) return 0;
            out->op = (op == 0xBD) ? CC_OP_LZCNT : CC_OP_TZCNT;
            out->bits = (rex & 8) ? 64 : (p66 ? 16 : 32);
            out->dst_reg = reg_field | ((rex & 4) ? 8 : 0);
            out->len = end;
            return 1;
        }
    }
    return 0;
}

/* ---- Software emulator (exact Intel/AMD SDM register + RFLAGS behavior) ---- */
enum {
    CC_CF = 1u << 0,
    CC_ZF = 1u << 6,
    CC_SF = 1u << 7,
    CC_OF = 1u << 11,
};

static uintptr_t cc_eval_ea(const CpuCompatInsn *in, const uint64_t regs[16], uintptr_t rip) {
    int64_t ea = in->disp;
    if (in->rip_rel) {
        ea += (int64_t)(rip + (uintptr_t)in->len);
    } else {
        if (in->has_base) ea += (int64_t)regs[in->base_reg];
        if (in->has_index) ea += (int64_t)regs[in->index_reg] * in->scale;
    }
    return (uintptr_t)ea;
}

static uint64_t cc_read_rm(const CpuCompatInsn *in, const uint64_t regs[16], uintptr_t rip) {
    uint64_t v = 0;
    if (!in->is_mem) {
        v = regs[in->rm_reg];
    } else {
        const uintptr_t ea = cc_eval_ea(in, regs, rip);
        if (in->bits == 16) { uint16_t t; memcpy(&t, (const void *)ea, 2); v = t; }
        else if (in->bits == 32) { uint32_t t; memcpy(&t, (const void *)ea, 4); v = t; }
        else { memcpy(&v, (const void *)ea, 8); }
    }
    if (in->bits == 16) v &= 0xFFFFu;
    else if (in->bits == 32) v &= 0xFFFFFFFFu;
    return v;
}

static void cc_write_reg(uint64_t regs[16], int reg, int bits, uint64_t val) {
    if (bits == 16) regs[reg] = (regs[reg] & ~UINT64_C(0xFFFF)) | (val & 0xFFFFu);
    else if (bits == 32) regs[reg] = (uint32_t)val; /* 32-bit writes zero-extend to 64 bits */
    else regs[reg] = val;
}

static void cpu_compat_execute(const CpuCompatInsn *in, uint64_t regs[16], uintptr_t rip, uint64_t *rflags) {
    const uint64_t mask = (in->bits == 64) ? ~UINT64_C(0) : (in->bits == 32 ? UINT64_C(0xFFFFFFFF) : UINT64_C(0xFFFF));
    const uint64_t sign_bit = UINT64_C(1) << (in->bits - 1);
    uint64_t fl = *rflags;

    switch (in->op) {
    case CC_OP_ANDN: {
        const uint64_t s1 = regs[in->vvvv_reg] & mask;
        const uint64_t s2 = cc_read_rm(in, regs, rip);
        const uint64_t r = (~s1) & s2 & mask;
        cc_write_reg(regs, in->dst_reg, in->bits, r);
        fl &= ~(uint64_t)(CC_CF | CC_OF | CC_ZF | CC_SF);
        if (r == 0) fl |= CC_ZF;
        if (r & sign_bit) fl |= CC_SF;
        break;
    }
    case CC_OP_BEXTR: {
        const uint64_t src = cc_read_rm(in, regs, rip);
        const uint64_t ctrl = regs[in->vvvv_reg];
        const unsigned start = (unsigned)(ctrl & 0xFFu);
        const unsigned len = (unsigned)((ctrl >> 8) & 0xFFu);
        uint64_t r = 0;
        if (start < (unsigned)in->bits && len > 0) {
            r = src >> start;
            if (len < (unsigned)in->bits) r &= (UINT64_C(1) << len) - 1;
            r &= mask;
        }
        cc_write_reg(regs, in->dst_reg, in->bits, r);
        fl &= ~(uint64_t)(CC_CF | CC_OF | CC_ZF);
        if (r == 0) fl |= CC_ZF;
        break;
    }
    case CC_OP_BLSR: {
        const uint64_t s = cc_read_rm(in, regs, rip);
        const uint64_t r = (s & (s - 1)) & mask;
        cc_write_reg(regs, in->dst_reg, in->bits, r);
        fl &= ~(uint64_t)(CC_CF | CC_OF | CC_ZF | CC_SF);
        if (s == 0) fl |= CC_CF;
        if (r == 0) fl |= CC_ZF;
        if (r & sign_bit) fl |= CC_SF;
        break;
    }
    case CC_OP_BLSMSK: {
        const uint64_t s = cc_read_rm(in, regs, rip);
        const uint64_t r = (s ^ (s - 1)) & mask;
        cc_write_reg(regs, in->dst_reg, in->bits, r);
        fl &= ~(uint64_t)(CC_CF | CC_OF | CC_ZF | CC_SF);
        if (s == 0) fl |= CC_CF;
        if (r & sign_bit) fl |= CC_SF;
        break;
    }
    case CC_OP_BLSI: {
        const uint64_t s = cc_read_rm(in, regs, rip);
        const uint64_t r = (s & (0 - s)) & mask;
        cc_write_reg(regs, in->dst_reg, in->bits, r);
        fl &= ~(uint64_t)(CC_CF | CC_OF | CC_ZF | CC_SF);
        if (s != 0) fl |= CC_CF;
        if (r == 0) fl |= CC_ZF;
        if (r & sign_bit) fl |= CC_SF;
        break;
    }
    case CC_OP_MOVBE_LOAD: {
        const uint64_t raw = cc_read_rm(in, regs, rip);
        uint64_t swapped = 0;
        if (in->bits == 16) swapped = __builtin_bswap16((uint16_t)raw);
        else if (in->bits == 32) swapped = __builtin_bswap32((uint32_t)raw);
        else swapped = __builtin_bswap64(raw);
        cc_write_reg(regs, in->dst_reg, in->bits, swapped);
        break;
    }
    case CC_OP_MOVBE_STORE: {
        const uintptr_t ea = cc_eval_ea(in, regs, rip);
        const uint64_t val = regs[in->dst_reg];
        if (in->bits == 16) { uint16_t s = __builtin_bswap16((uint16_t)val); memcpy((void *)ea, &s, 2); }
        else if (in->bits == 32) { uint32_t s = __builtin_bswap32((uint32_t)val); memcpy((void *)ea, &s, 4); }
        else { uint64_t s = __builtin_bswap64(val); memcpy((void *)ea, &s, 8); }
        break;
    }
    case CC_OP_LZCNT: {
        const uint64_t s = cc_read_rm(in, regs, rip);
        uint64_t r;
        if (s == 0) r = (uint64_t)in->bits;
        else if (in->bits == 64) r = (uint64_t)__builtin_clzll(s);
        else if (in->bits == 32) r = (uint64_t)__builtin_clz((uint32_t)s);
        else r = (uint64_t)(__builtin_clz((uint32_t)s) - 16);
        cc_write_reg(regs, in->dst_reg, in->bits, r);
        fl &= ~(uint64_t)(CC_CF | CC_ZF);
        if (s == 0) fl |= CC_CF;
        if (r == 0) fl |= CC_ZF;
        break;
    }
    case CC_OP_TZCNT: {
        const uint64_t s = cc_read_rm(in, regs, rip);
        uint64_t r;
        if (s == 0) r = (uint64_t)in->bits;
        else if (in->bits == 64) r = (uint64_t)__builtin_ctzll(s);
        else r = (uint64_t)__builtin_ctz((uint32_t)s);
        cc_write_reg(regs, in->dst_reg, in->bits, r);
        fl &= ~(uint64_t)(CC_CF | CC_ZF);
        if (s == 0) fl |= CC_CF;
        if (r == 0) fl |= CC_ZF;
        break;
    }
    default:
        break;
    }
    *rflags = fl;
}

/* ---- Red-zone-safe native x86-64 baseline JIT trampoline emitter ---- */
typedef struct {
    uint8_t *buf;
    size_t pos;
    size_t cap;
    int err;
} CcEmit;

static void ce_u8(CcEmit *e, uint8_t b) {
    if (e->pos < e->cap) e->buf[e->pos++] = b;
    else e->err = 1;
}
static void ce_u32(CcEmit *e, uint32_t v) {
    if (e->pos + 4 <= e->cap) { memcpy(e->buf + e->pos, &v, 4); e->pos += 4; }
    else e->err = 1;
}
static void ce_rex(CcEmit *e, int w, int r, int x, int b) {
    const uint8_t rex = (uint8_t)(0x40 | (w ? 8 : 0) | ((r & 8) ? 4 : 0) | ((x & 8) ? 2 : 0) | ((b & 8) ? 1 : 0));
    if (rex != 0x40) ce_u8(e, rex);
}
static void ce_push(CcEmit *e, int reg) {
    if (reg & 8) ce_u8(e, 0x41);
    ce_u8(e, (uint8_t)(0x50 | (reg & 7)));
}
static void ce_pop(CcEmit *e, int reg) {
    if (reg & 8) ce_u8(e, 0x41);
    ce_u8(e, (uint8_t)(0x58 | (reg & 7)));
}
/* lea disp32(%rsp), %rsp (modifies ZERO flags!) */
static void ce_adj_rsp(CcEmit *e, int32_t delta) {
    ce_u8(e, 0x48); ce_u8(e, 0x8D); ce_u8(e, 0xA4); ce_u8(e, 0x24); ce_u32(e, (uint32_t)delta);
}
/* mov r_dst, r_src (32 or 64-bit) */
static void ce_mov_rr(CcEmit *e, int bits, int dst, int src) {
    if (bits == 64 && dst == src) return;
    ce_rex(e, bits == 64, src, 0, dst);
    ce_u8(e, 0x89);
    ce_u8(e, (uint8_t)(0xC0 | ((src & 7) << 3) | (dst & 7)));
}
/* mov r_dst, [rsp + off] (64-bit) */
static void ce_load_rsp(CcEmit *e, int dst, int8_t off) {
    ce_rex(e, 1, dst, 0, 4);
    ce_u8(e, 0x8B);
    ce_u8(e, (uint8_t)(0x44 | ((dst & 7) << 3)));
    ce_u8(e, 0x24);
    ce_u8(e, (uint8_t)off);
}
/* mov [rsp + off], r_src (64-bit) */
static void ce_store_rsp(CcEmit *e, int8_t off, int src) {
    ce_rex(e, 1, src, 0, 4);
    ce_u8(e, 0x89);
    ce_u8(e, (uint8_t)(0x44 | ((src & 7) << 3)));
    ce_u8(e, 0x24);
    ce_u8(e, (uint8_t)off);
}
/* Emit ModR/M [+ SIB] [+ disp] for an operand from `in` with reg field `reg`, adjusting RSP by
 * `rsp_delta` when base==RSP and recomputing RIP-relative disp against `orig_next_rip`. */
static int ce_emit_rm(CcEmit *e, const CpuCompatInsn *in, int reg, int32_t rsp_delta, uintptr_t orig_next_rip) {
    const int r = reg & 7;
    if (!in->is_mem) {
        ce_u8(e, (uint8_t)(0xC0 | (r << 3) | (in->rm_reg & 7)));
        return 1;
    }
    if (in->rip_rel) {
        const uintptr_t target = (uintptr_t)((int64_t)orig_next_rip + in->disp);
        const uintptr_t stub_next = (uintptr_t)(e->buf + e->pos + 5); /* modrm(1) + disp32(4) */
        const int64_t rel = (int64_t)target - (int64_t)stub_next;
        if (rel < INT32_MIN || rel > INT32_MAX) { e->err = 1; return 0; }
        ce_u8(e, (uint8_t)((r << 3) | 5));
        ce_u32(e, (uint32_t)(int32_t)rel);
        return 1;
    }
    int64_t disp = in->disp;
    if (in->has_base && in->base_reg == 4) disp += rsp_delta;
    if (disp < INT32_MIN || disp > INT32_MAX) { e->err = 1; return 0; }
    const int need_sib = in->has_index || !in->has_base || ((in->base_reg & 7) == 4);
    if (!need_sib) {
        const int b = in->base_reg & 7;
        if (disp == 0 && b != 5) {
            ce_u8(e, (uint8_t)((r << 3) | b));
        } else if (disp >= -128 && disp <= 127) {
            ce_u8(e, (uint8_t)(0x40 | (r << 3) | b));
            ce_u8(e, (uint8_t)(int8_t)disp);
        } else {
            ce_u8(e, (uint8_t)(0x80 | (r << 3) | b));
            ce_u32(e, (uint32_t)(int32_t)disp);
        }
        return 1;
    }
    const int ss = (in->scale == 8) ? 3 : (in->scale == 4 ? 2 : (in->scale == 2 ? 1 : 0));
    const int idx = in->has_index ? (in->index_reg & 7) : 4;
    if (!in->has_base) {
        ce_u8(e, (uint8_t)((r << 3) | 4));
        ce_u8(e, (uint8_t)((ss << 6) | (idx << 3) | 5));
        ce_u32(e, (uint32_t)(int32_t)disp);
        return 1;
    }
    const int b = in->base_reg & 7;
    if (disp == 0 && b != 5) {
        ce_u8(e, (uint8_t)((r << 3) | 4));
        ce_u8(e, (uint8_t)((ss << 6) | (idx << 3) | b));
    } else if (disp >= -128 && disp <= 127) {
        ce_u8(e, (uint8_t)(0x40 | (r << 3) | 4));
        ce_u8(e, (uint8_t)((ss << 6) | (idx << 3) | b));
        ce_u8(e, (uint8_t)(int8_t)disp);
    } else {
        ce_u8(e, (uint8_t)(0x80 | (r << 3) | 4));
        ce_u8(e, (uint8_t)((ss << 6) | (idx << 3) | b));
        ce_u32(e, (uint32_t)(int32_t)disp);
    }
    return 1;
}
/* Emit `mov reg, rm` (16/32/64) or `mov rm, reg` (store=1). */
static void ce_mov_rm(CcEmit *e, const CpuCompatInsn *in, int reg, int store, int32_t rsp_delta, uintptr_t orig_next) {
    if (in->bits == 16) ce_u8(e, 0x66);
    const int rex_b = in->is_mem ? (in->has_base ? in->base_reg : 0) : in->rm_reg;
    const int rex_x = (in->is_mem && in->has_index) ? in->index_reg : 0;
    ce_rex(e, in->bits == 64, reg, rex_x, rex_b);
    ce_u8(e, store ? 0x89 : 0x8B);
    ce_emit_rm(e, in, reg, rsp_delta, orig_next);
}
static void ce_jmp_abs(CcEmit *e, uintptr_t target) {
    const int64_t rel = (int64_t)target - (int64_t)(uintptr_t)(e->buf + e->pos + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) { e->err = 1; return; }
    ce_u8(e, 0xE9);
    ce_u32(e, (uint32_t)(int32_t)rel);
}
static int ce_pick_scratch(const CpuCompatInsn *in, int avoid1, int avoid2) {
    static const int pool[] = {0, 2, 1, 8, 9, 10, 11, 6, 7};
    for (size_t i = 0; i < sizeof(pool) / sizeof(*pool); ++i) {
        int r = pool[i];
        if (r == 4 || r == avoid1 || r == avoid2) continue;
        if (in->is_mem) {
            if (in->has_base && r == in->base_reg) continue;
            if (in->has_index && r == in->index_reg) continue;
        } else if (r == in->rm_reg) {
            continue;
        }
        return r;
    }
    return -1;
}

/* Emits a native baseline x86-64 stub into cc_slab and returns its entry pointer (or NULL). */
static void *cpu_compat_emit_stub(const CpuCompatInsn *in, uintptr_t pc) {
    if (!cc_slab || cc_slab_used + 160 > cc_slab_cap) return NULL;
    if (in->bits == 16 && (in->op == CC_OP_LZCNT || in->op == CC_OP_TZCNT)) return NULL;
    const uintptr_t next_rip = pc + (uintptr_t)in->len;
    CcEmit e = {cc_slab + cc_slab_used, 0, cc_slab_cap - cc_slab_used, 0};
    const int w = (in->bits == 64);

    if (in->op == CC_OP_MOVBE_LOAD) {
        if (in->bits == 16) {
            ce_adj_rsp(&e, -128);
            ce_u8(&e, 0x9C); /* pushfq */
            ce_mov_rm(&e, in, in->dst_reg, 0, 136, next_rip);
            /* rolw $8, dst16 */
            ce_u8(&e, 0x66);
            ce_rex(&e, 0, 0, 0, in->dst_reg);
            ce_u8(&e, 0xC1); ce_u8(&e, (uint8_t)(0xC0 | (in->dst_reg & 7))); ce_u8(&e, 8);
            ce_u8(&e, 0x9D); /* popfq */
            ce_adj_rsp(&e, 128);
        } else {
            /* Zero stack, zero flags touched! */
            ce_mov_rm(&e, in, in->dst_reg, 0, 0, next_rip);
            ce_rex(&e, w, 0, 0, in->dst_reg);
            ce_u8(&e, 0x0F); ce_u8(&e, (uint8_t)(0xC8 | (in->dst_reg & 7))); /* bswap dst */
        }
        ce_jmp_abs(&e, next_rip);
    } else if (in->op == CC_OP_MOVBE_STORE) {
        const int t = ce_pick_scratch(in, in->dst_reg, -1);
        if (t < 0) return NULL;
        ce_adj_rsp(&e, -128);
        ce_push(&e, t);
        if (in->bits == 16) {
            ce_u8(&e, 0x9C); /* pushfq */
            ce_mov_rr(&e, 32, t, in->dst_reg);
            ce_u8(&e, 0x66);
            ce_rex(&e, 0, 0, 0, t);
            ce_u8(&e, 0xC1); ce_u8(&e, (uint8_t)(0xC0 | (t & 7))); ce_u8(&e, 8);
            ce_mov_rm(&e, in, t, 1, 144, next_rip);
            ce_u8(&e, 0x9D); /* popfq */
        } else {
            ce_mov_rr(&e, in->bits, t, in->dst_reg);
            ce_rex(&e, w, 0, 0, t);
            ce_u8(&e, 0x0F); ce_u8(&e, (uint8_t)(0xC8 | (t & 7))); /* bswap t */
            ce_mov_rm(&e, in, t, 1, 136, next_rip);
        }
        ce_pop(&e, t);
        ce_adj_rsp(&e, 128);
        ce_jmp_abs(&e, next_rip);
    } else if (in->op == CC_OP_ANDN) {
        const int t = ce_pick_scratch(in, in->dst_reg, in->vvvv_reg);
        if (t < 0) return NULL;
        ce_adj_rsp(&e, -128);
        ce_push(&e, t);
        ce_mov_rm(&e, in, t, 0, 136, next_rip);   /* t = src2 */
        ce_mov_rr(&e, in->bits, in->dst_reg, in->vvvv_reg); /* dst = src1 */
        ce_rex(&e, w, 0, 0, in->dst_reg);
        ce_u8(&e, 0xF7); ce_u8(&e, (uint8_t)(0xD0 | (in->dst_reg & 7))); /* not dst (no flags) */
        ce_rex(&e, w, t, 0, in->dst_reg);
        ce_u8(&e, 0x21); ce_u8(&e, (uint8_t)(0xC0 | ((t & 7) << 3) | (in->dst_reg & 7))); /* and dst, t */
        ce_pop(&e, t);
        ce_adj_rsp(&e, 128);
        ce_jmp_abs(&e, next_rip);
    } else if (in->op == CC_OP_BEXTR) {
        /* Save RAX [rsp+16], RCX [rsp+8], RDX [rsp+0]; rsp_delta = 152. */
        ce_adj_rsp(&e, -128);
        ce_push(&e, 0); /* RAX */
        ce_push(&e, 1); /* RCX */
        ce_push(&e, 2); /* RDX */
        /* All original GPRs untouched: load src1 (r/m) into RDX. */
        ce_mov_rm(&e, in, 2, 0, 152, next_rip);
        /* Load ctrl (vvvv_reg) into RAX (reading saved RDX if ctrl == RDX). */
        if (in->vvvv_reg == 2) ce_load_rsp(&e, 0, 0);
        else ce_mov_rr(&e, 64, 0, in->vvvv_reg);
        /* movzx ecx, al  (start) */
        ce_u8(&e, 0x0F); ce_u8(&e, 0xB6); ce_u8(&e, 0xC8);
        /* movzx eax, ah  (len) */
        ce_u8(&e, 0x0F); ce_u8(&e, 0xB6); ce_u8(&e, 0xC4);
        /* cmp ecx, BITS; jae .zero */
        ce_u8(&e, 0x83); ce_u8(&e, 0xF9); ce_u8(&e, (uint8_t)in->bits);
        ce_u8(&e, 0x73); size_t jae_zero = e.pos; ce_u8(&e, 0);
        /* test eax, eax; jz .zero */
        ce_u8(&e, 0x85); ce_u8(&e, 0xC0);
        ce_u8(&e, 0x74); size_t jz_zero = e.pos; ce_u8(&e, 0);
        /* shr rdx/edx, cl */
        if (w) ce_u8(&e, 0x48);
        ce_u8(&e, 0xD3); ce_u8(&e, 0xEA);
        /* cmp eax, BITS; jae .done */
        ce_u8(&e, 0x83); ce_u8(&e, 0xF8); ce_u8(&e, (uint8_t)in->bits);
        ce_u8(&e, 0x73); size_t jae_done = e.pos; ce_u8(&e, 0);
        /* mov ecx, eax; mov eax, 1; shl rax/eax, cl; sub rax/eax, 1; and rdx/edx, rax/eax; jmp .done */
        ce_u8(&e, 0x89); ce_u8(&e, 0xC1);
        ce_u8(&e, 0xB8); ce_u32(&e, 1);
        if (w) ce_u8(&e, 0x48);
        ce_u8(&e, 0xD3); ce_u8(&e, 0xE0);
        if (w) ce_u8(&e, 0x48);
        ce_u8(&e, 0x83); ce_u8(&e, 0xE8); ce_u8(&e, 1);
        if (w) ce_u8(&e, 0x48);
        ce_u8(&e, 0x21); ce_u8(&e, 0xC2);
        ce_u8(&e, 0xEB); size_t jmp_done = e.pos; ce_u8(&e, 0);
        /* .zero: xor edx, edx */
        size_t lbl_zero = e.pos;
        ce_u8(&e, 0x31); ce_u8(&e, 0xD2);
        /* .done: test rdx/edx, rdx/edx (sets ZF, clears CF & OF!) */
        size_t lbl_done = e.pos;
        if (w) ce_u8(&e, 0x48);
        ce_u8(&e, 0x85); ce_u8(&e, 0xD2);
        e.buf[jae_zero] = (uint8_t)(lbl_zero - (jae_zero + 1));
        e.buf[jz_zero]  = (uint8_t)(lbl_zero - (jz_zero + 1));
        e.buf[jae_done] = (uint8_t)(lbl_done - (jae_done + 1));
        e.buf[jmp_done] = (uint8_t)(lbl_done - (jmp_done + 1));
        /* Write result (rdx, already zero-extended in 32-bit mode) to dst_reg. */
        if (in->dst_reg == 0) ce_store_rsp(&e, 16, 2);
        else if (in->dst_reg == 1) ce_store_rsp(&e, 8, 2);
        else if (in->dst_reg == 2) ce_store_rsp(&e, 0, 2);
        else ce_mov_rr(&e, in->bits, in->dst_reg, 2);
        ce_pop(&e, 2);
        ce_pop(&e, 1);
        ce_pop(&e, 0);
        ce_adj_rsp(&e, 128);
        ce_jmp_abs(&e, next_rip);
    } else if (in->op == CC_OP_BLSR || in->op == CC_OP_BLSMSK || in->op == CC_OP_BLSI ||
               in->op == CC_OP_LZCNT || in->op == CC_OP_TZCNT) {
        /* Save RAX [rsp+8], RDX [rsp+0]; rsp_delta = 144. Load src -> RAX, compute into RDX. */
        ce_adj_rsp(&e, -128);
        ce_push(&e, 0); /* RAX */
        ce_push(&e, 2); /* RDX */
        ce_mov_rm(&e, in, 0, 0, 144, next_rip);
        if (in->op == CC_OP_BLSR || in->op == CC_OP_BLSMSK || in->op == CC_OP_BLSI) {
            /* test rax/eax, rax/eax; jz .zero */
            if (w) ce_u8(&e, 0x48);
            ce_u8(&e, 0x85); ce_u8(&e, 0xC0);
            ce_u8(&e, 0x74); size_t jz_z = e.pos; ce_u8(&e, 0);
            if (in->op == CC_OP_BLSR) {
                /* lea rdx/edx, [rax-1]; and rdx/edx, rax/eax */
                if (w) ce_u8(&e, 0x48);
                ce_u8(&e, 0x8D); ce_u8(&e, 0x50); ce_u8(&e, 0xFF);
                if (w) ce_u8(&e, 0x48);
                ce_u8(&e, 0x21); ce_u8(&e, 0xC2);
            } else if (in->op == CC_OP_BLSMSK) {
                /* lea rdx/edx, [rax-1]; xor rdx/edx, rax/eax */
                if (w) ce_u8(&e, 0x48);
                ce_u8(&e, 0x8D); ce_u8(&e, 0x50); ce_u8(&e, 0xFF);
                if (w) ce_u8(&e, 0x48);
                ce_u8(&e, 0x31); ce_u8(&e, 0xC2);
            } else { /* BLSI */
                /* mov rdx, rax; neg rdx; and rdx, rax; stc */
                ce_mov_rr(&e, in->bits, 2, 0);
                if (w) ce_u8(&e, 0x48);
                ce_u8(&e, 0xF7); ce_u8(&e, 0xDA);
                if (w) ce_u8(&e, 0x48);
                ce_u8(&e, 0x21); ce_u8(&e, 0xC2);
                ce_u8(&e, 0xF9); /* stc (CF=1 for nonzero) */
            }
            ce_u8(&e, 0xEB); size_t jmp_s = e.pos; ce_u8(&e, 0);
            size_t lbl_z = e.pos;
            if (in->op == CC_OP_BLSMSK) {
                /* mov rdx/edx, -1; test rdx, rdx (SF=1,ZF=0,OF=0); stc (CF=1) */
                if (w) { ce_u8(&e, 0x48); ce_u8(&e, 0xC7); ce_u8(&e, 0xC2); ce_u32(&e, 0xFFFFFFFFu); }
                else { ce_u8(&e, 0xBA); ce_u32(&e, 0xFFFFFFFFu); }
                if (w) ce_u8(&e, 0x48);
                ce_u8(&e, 0x85); ce_u8(&e, 0xD2);
                ce_u8(&e, 0xF9);
            } else {
                ce_u8(&e, 0x31); ce_u8(&e, 0xD2); /* xor edx, edx (ZF=1,SF=0,OF=0,CF=0) */
                if (in->op == CC_OP_BLSR) ce_u8(&e, 0xF9); /* stc (CF=1) */
            }
            size_t lbl_s = e.pos;
            e.buf[jz_z]  = (uint8_t)(lbl_z - (jz_z + 1));
            e.buf[jmp_s] = (uint8_t)(lbl_s - (jmp_s + 1));
        } else if (in->op == CC_OP_LZCNT) {
            /* bsr rdx/edx, rax/eax; jz .zero; xor rdx/edx, (BITS-1); jmp .store */
            if (w) ce_u8(&e, 0x48);
            ce_u8(&e, 0x0F); ce_u8(&e, 0xBD); ce_u8(&e, 0xD0);
            ce_u8(&e, 0x74); size_t jz_z = e.pos; ce_u8(&e, 0);
            if (w) ce_u8(&e, 0x48);
            ce_u8(&e, 0x83); ce_u8(&e, 0xF2); ce_u8(&e, (uint8_t)(in->bits - 1));
            ce_u8(&e, 0xEB); size_t jmp_s = e.pos; ce_u8(&e, 0);
            size_t lbl_z = e.pos;
            ce_u8(&e, 0xBA); ce_u32(&e, (uint32_t)in->bits);
            ce_u8(&e, 0x85); ce_u8(&e, 0xD2); /* ZF=0 */
            ce_u8(&e, 0xF9);                  /* CF=1 */
            size_t lbl_s = e.pos;
            e.buf[jz_z]  = (uint8_t)(lbl_z - (jz_z + 1));
            e.buf[jmp_s] = (uint8_t)(lbl_s - (jmp_s + 1));
        } else { /* TZCNT */
            /* bsf rdx/edx, rax/eax; jz .zero; test rdx/edx, rdx/edx; jmp .store */
            if (w) ce_u8(&e, 0x48);
            ce_u8(&e, 0x0F); ce_u8(&e, 0xBC); ce_u8(&e, 0xD0);
            ce_u8(&e, 0x74); size_t jz_z = e.pos; ce_u8(&e, 0);
            if (w) ce_u8(&e, 0x48);
            ce_u8(&e, 0x85); ce_u8(&e, 0xD2); /* ZF=(dst==0), CF=0 */
            ce_u8(&e, 0xEB); size_t jmp_s = e.pos; ce_u8(&e, 0);
            size_t lbl_z = e.pos;
            ce_u8(&e, 0xBA); ce_u32(&e, (uint32_t)in->bits);
            ce_u8(&e, 0x85); ce_u8(&e, 0xD2); /* ZF=0 */
            ce_u8(&e, 0xF9);                  /* CF=1 */
            size_t lbl_s = e.pos;
            e.buf[jz_z]  = (uint8_t)(lbl_z - (jz_z + 1));
            e.buf[jmp_s] = (uint8_t)(lbl_s - (jmp_s + 1));
        }
        if (in->dst_reg == 0) ce_store_rsp(&e, 8, 2);
        else if (in->dst_reg == 2) ce_store_rsp(&e, 0, 2);
        else ce_mov_rr(&e, in->bits, in->dst_reg, 2);
        ce_pop(&e, 2);
        ce_pop(&e, 0);
        ce_adj_rsp(&e, 128);
        ce_jmp_abs(&e, next_rip);
    } else {
        return NULL;
    }

    if (e.err) return NULL;
    void *entry = e.buf;
    cc_slab_used = (cc_slab_used + e.pos + 15u) & ~((size_t)15);
#ifdef _WIN32
    FlushInstructionCache(GetCurrentProcess(), entry, e.pos);
#endif
    return entry;
}

/* Thread-safe 5-byte JMP rel32 patch using Intel's atomic INT3 cross-modifying protocol. */
static int cpu_compat_patch_jmp(uintptr_t pc, int insn_len, void *stub) {
    if (insn_len < 5 || !stub) return 0;
    const int64_t rel = (int64_t)(uintptr_t)stub - (int64_t)(pc + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) return 0;
    volatile uint8_t *p = (volatile uint8_t *)pc;
    const uint32_t rel32 = (uint32_t)(int32_t)rel;
    p[0] = 0xCC; /* atomic 1-byte INT3 while bytes 1..4 are updated */
    __sync_synchronize();
    memcpy((void *)(pc + 1), &rel32, 4);
    for (int i = 5; i < insn_len; ++i) p[i] = 0x90;
    __sync_synchronize();
    p[0] = 0xE9; /* atomic 1-byte JMP rel32 */
    __sync_synchronize();
#ifdef _WIN32
    FlushInstructionCache(GetCurrentProcess(), (void *)pc, (SIZE_T)insn_len);
#endif
    return 1;
}

/* Load-time setup: called BEFORE any guest thread runs, while image segments are writable. */
static void cpu_compat_setup(unsigned char *img, size_t img_size, unsigned char *slab, size_t slab_cap,
                             const uint64_t *seg_addrs, const uint64_t *seg_sizes, const uint64_t *seg_flags,
                             uint64_t seg_count) {
    cc_image = img;
    cc_image_size = img_size;
    cc_slab = slab;
    cc_slab_used = 0;
    cc_slab_cap = slab_cap;
    cc_trap_count = 0;
    if (!cc_caps.needed) return;

    size_t lz_jitted = 0, lz_trapped = 0, tz_jitted = 0, tz_trapped = 0;
    for (uint64_t s = 0; s < seg_count; ++s) {
        if (!(seg_flags[s] & 1)) continue;
        const size_t base = (size_t)seg_addrs[s];
        const size_t end = base + (size_t)seg_sizes[s];
        for (size_t off = base; off + 4 <= end; ) {
            if (img[off] == 0xF3) {
                CpuCompatInsn in;
                const int avail = (int)((end - off > 15) ? 15 : (end - off));
                if (cpu_compat_decode(img + off, avail, &in) &&
                    ((in.op == CC_OP_LZCNT && !cc_caps.has_lzcnt) ||
                     (in.op == CC_OP_TZCNT && !cc_caps.has_bmi1))) {
                    const uintptr_t pc = (uintptr_t)(img + off);
                    if (in.len >= 5) {
                        void *stub = cpu_compat_emit_stub(&in, pc);
                        if (stub && cpu_compat_patch_jmp(pc, in.len, stub)) {
                            if (in.op == CC_OP_LZCNT) ++lz_jitted; else ++tz_jitted;
                            off += (size_t)in.len;
                            continue;
                        }
                    }
                    if (cc_trap_count < CC_MAX_TRAP_SITES) {
                        cc_traps[cc_trap_count].addr = pc;
                        cc_traps[cc_trap_count].insn = in;
                        ++cc_trap_count;
                        img[off] = 0x0F;
                        img[off + 1] = 0x0B; /* UD2: forces clean SIGILL/VEH trap */
                        if (in.op == CC_OP_LZCNT) ++lz_trapped; else ++tz_trapped;
                        off += (size_t)in.len;
                        continue;
                    }
                }
            }
            ++off;
        }
    }
    printf("CPU: pre-Haswell compatibility active (BMI1=%s, MOVBE=%s, LZCNT=%s; "
           "lzcnt %zu JIT + %zu trap, tzcnt %zu JIT + %zu trap)\n",
           cc_caps.has_bmi1 ? "hw" : "emu+JIT",
           cc_caps.has_movbe ? "hw" : "emu+JIT",
           cc_caps.has_lzcnt ? "hw" : "JIT/trap",
           lz_jitted, lz_trapped, tz_jitted, tz_trapped);
}

/* Handles a SIGILL / EXCEPTION_ILLEGAL_INSTRUCTION inside guest code. Returns 1 if resumed. */
static int cpu_compat_handle_ud(uint64_t regs[16], uintptr_t *rip_io, uint64_t *rflags_io) {
    if (!cc_caps.needed || !cc_image) return 0;
    const uintptr_t rip = *rip_io;
    if (rip < (uintptr_t)cc_image || rip >= (uintptr_t)cc_image + cc_image_size) return 0;

    cc_spin_lock();
    /* Another thread may have finished patching this exact address with JMP rel32! */
    if (*(volatile uint8_t *)rip == 0xE9) {
        cc_spin_unlock();
        return 1; /* re-execute JMP at rip */
    }
    CpuCompatInsn in;
    int found = 0;
    if (*(volatile uint8_t *)rip == 0x0F && rip + 1 < (uintptr_t)cc_image + cc_image_size &&
        *(volatile uint8_t *)(rip + 1) == 0x0B) {
        for (size_t i = 0; i < cc_trap_count; ++i) {
            if (cc_traps[i].addr == rip) {
                in = cc_traps[i].insn;
                found = 1;
                break;
            }
        }
    } else {
        const size_t rem = ((uintptr_t)cc_image + cc_image_size) - rip;
        found = cpu_compat_decode((const uint8_t *)rip, (int)(rem > 15 ? 15 : rem), &in);
    }
    if (!found) {
        cc_spin_unlock();
        return 0;
    }

    /* Lazily JIT-patch any 5+ byte BMI1/MOVBE site so all future executions run natively. */
    if (in.len >= 5 && in.op != CC_OP_LZCNT && in.op != CC_OP_TZCNT) {
        void *stub = cpu_compat_emit_stub(&in, rip);
        if (stub && cpu_compat_patch_jmp(rip, in.len, stub)) {
            ++cc_stat_jitted;
        }
    }
    ++cc_stat_emulated;
    cc_spin_unlock();

    cpu_compat_execute(&in, regs, rip, rflags_io);
    *rip_io = rip + (uintptr_t)in.len;
    return 1;
}

/* Handles a transient INT3 (SIGTRAP / EXCEPTION_BREAKPOINT) from a concurrent JIT patch.
 * Linux SIGTRAP delivers RIP = pc + 1 (rip_after_int3=1); Windows EXCEPTION_BREAKPOINT
 * delivers RIP = pc (rip_after_int3=0). */
static int cpu_compat_handle_trap(uintptr_t *rip_io, int rip_after_int3) {
    if (!cc_caps.needed || !cc_image) return 0;
    const uintptr_t at = *rip_io - (uintptr_t)(rip_after_int3 ? 1 : 0);
    if (at < (uintptr_t)cc_image || at >= (uintptr_t)cc_image + cc_image_size) return 0;
    cc_spin_lock();
    const int patched = (*(volatile uint8_t *)at == 0xE9);
    cc_spin_unlock();
    if (!patched) return 0;
    *rip_io = at;
    return 1;
}

#ifdef _WIN32
static void cc_context_to_regs(const CONTEXT *c, uint64_t r[16]) {
    r[0]=c->Rax; r[1]=c->Rcx; r[2]=c->Rdx; r[3]=c->Rbx;
    r[4]=c->Rsp; r[5]=c->Rbp; r[6]=c->Rsi; r[7]=c->Rdi;
    r[8]=c->R8;  r[9]=c->R9;  r[10]=c->R10; r[11]=c->R11;
    r[12]=c->R12; r[13]=c->R13; r[14]=c->R14; r[15]=c->R15;
}
static void cc_regs_to_context(CONTEXT *c, const uint64_t r[16]) {
    c->Rax=r[0]; c->Rcx=r[1]; c->Rdx=r[2]; c->Rbx=r[3];
    c->Rsp=r[4]; c->Rbp=r[5]; c->Rsi=r[6]; c->Rdi=r[7];
    c->R8=r[8];  c->R9=r[9];  c->R10=r[10]; c->R11=r[11];
    c->R12=r[12]; c->R13=r[13]; c->R14=r[14]; c->R15=r[15];
}
static int cpu_compat_handle_win32(EXCEPTION_POINTERS *info) {
    DWORD code = info->ExceptionRecord->ExceptionCode;
    CONTEXT *c = info->ContextRecord;
    if (code == EXCEPTION_ILLEGAL_INSTRUCTION) {
        uint64_t r[16];
        cc_context_to_regs(c, r);
        uintptr_t rip = (uintptr_t)c->Rip;
        uint64_t fl = c->EFlags;
        if (cpu_compat_handle_ud(r, &rip, &fl)) {
            cc_regs_to_context(c, r);
            c->Rip = (DWORD64)rip;
            c->EFlags = (DWORD)fl;
            return 1;
        }
    } else if (code == EXCEPTION_BREAKPOINT) {
        uintptr_t rip = (uintptr_t)c->Rip;
        if (cpu_compat_handle_trap(&rip, 0)) {
            c->Rip = (DWORD64)rip;
            return 1;
        }
    }
    return 0;
}
#else
static const int cc_linux_gregs[16] = {
    REG_RAX, REG_RCX, REG_RDX, REG_RBX, REG_RSP, REG_RBP, REG_RSI, REG_RDI,
    REG_R8,  REG_R9,  REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15
};
static int cpu_compat_handle_linux(int sig, ucontext_t *uc) {
    if (sig == SIGILL) {
        uint64_t r[16];
        for (int i = 0; i < 16; ++i) r[i] = (uint64_t)uc->uc_mcontext.gregs[cc_linux_gregs[i]];
        uintptr_t rip = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
        uint64_t fl = (uint64_t)uc->uc_mcontext.gregs[REG_EFL];
        if (cpu_compat_handle_ud(r, &rip, &fl)) {
            for (int i = 0; i < 16; ++i) uc->uc_mcontext.gregs[cc_linux_gregs[i]] = (greg_t)r[i];
            uc->uc_mcontext.gregs[REG_RIP] = (greg_t)rip;
            uc->uc_mcontext.gregs[REG_EFL] = (greg_t)fl;
            return 1;
        }
    } else if (sig == SIGTRAP) {
        uintptr_t rip = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
        if (cpu_compat_handle_trap(&rip, 1)) {
            uc->uc_mcontext.gregs[REG_RIP] = (greg_t)rip;
            return 1;
        }
    }
    return 0;
}
#endif

#endif /* VW_CPU_COMPAT_H */
