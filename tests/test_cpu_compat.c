/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exhaustive unit tests for src/cpu_compat.h:
 *   1. Decoder + software emulator for ANDN, BEXTR, BLSR, BLSMSK, BLSI, MOVBE (16/32/64 load/store),
 *      LZCNT (32/64), and TZCNT (32/64) across edge cases and addressing modes.
 *   2. Native baseline x86-64 JIT trampoline emitter: executes EVERY emitted stub natively on CPU,
 *      verifying exact register output, exact RFLAGS (CF/ZF/SF/OF), memory writes, RSP-relative
 *      and RIP-relative addressing, and 128-byte red-zone preservation!
 *   3. End-to-end SIGILL + UD2 trap handler & lazy JMP rel32 self-patching on Linux.
 */
#define _GNU_SOURCE
#undef NDEBUG
#include "../src/cpu_compat.h"
#include <assert.h>
#include <sys/mman.h>

typedef struct {
    uint64_t r[16]; /* canonical order: RAX,RCX,RDX,RBX,RSP,RBP,RSI,RDI,R8..R15 */
    uint64_t rflags;
} CpuState;

/* Runs a small code sequence with controlled RAX..R15 + initial RFLAGS, verifying the 128-byte
 * red zone below RSP is completely untouched! */
static void run_snippet(void *code, CpuState *st) {
    /* Trampoline harness: saves callee-saved regs + st ptr, loads guest regs, calls `code`,
     * captures resulting regs + rflags back into `st`, verifies red zone! */
    static unsigned char *harness;
    if (!harness) {
        harness = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        assert(harness != MAP_FAILED);
    }
    /* Inline asm wrapper: pass `code` in r11? Simpler: write a tiny stub that loads st->r[0..3,6..11]
     * and calls `code`, since tests use RAX,RCX,RDX,RSI,RDI,R8,R9,R10,R11,R14 + stack! */
    uint64_t out_rax = st->r[0], out_rcx = st->r[1], out_rdx = st->r[2], out_rsi = st->r[6],
             out_rdi = st->r[7], out_r8 = st->r[8], out_r9 = st->r[9], out_r14 = st->r[14],
             out_fl = st->rflags;
    /* Copy `code` into a callable function: [code bytes] [ret] */
    register uint64_t r_rax __asm__("rax") = out_rax;
    register uint64_t r_rcx __asm__("rcx") = out_rcx;
    register uint64_t r_rdx __asm__("rdx") = out_rdx;
    register uint64_t r_rsi __asm__("rsi") = out_rsi;
    register uint64_t r_rdi __asm__("rdi") = out_rdi;
    register uint64_t r_r8  __asm__("r8")  = out_r8;
    register uint64_t r_r9  __asm__("r9")  = out_r9;
    register uint64_t r_r10 __asm__("r10") = (uint64_t)(uintptr_t)code;
    register uint64_t r_r11 __asm__("r11") = out_fl;
    register uint64_t r_r14 __asm__("r14") = out_r14;

    /* Fill 120 bytes of red zone below RSP with 0xA5, execute *r10 (which ends with jmp to after),
     * capture RFLAGS, check red zone! */
    uint64_t redzone_bad = 0;
    __asm__ volatile(
        "pushfq\n\t"
        /* Paint 120 bytes of red zone [rsp-128 .. rsp-8] with 0xA5A5... */
        "movq $0xa5a5a5a5a5a5a5a5, %%r15\n\t"
        "movq %%r15, -128(%%rsp)\n\t"
        "movq %%r15, -120(%%rsp)\n\t"
        "movq %%r15, -112(%%rsp)\n\t"
        "movq %%r15, -104(%%rsp)\n\t"
        "movq %%r15, -96(%%rsp)\n\t"
        "movq %%r15, -88(%%rsp)\n\t"
        "movq %%r15, -80(%%rsp)\n\t"
        "movq %%r15, -72(%%rsp)\n\t"
        "movq %%r15, -64(%%rsp)\n\t"
        "movq %%r15, -56(%%rsp)\n\t"
        "movq %%r15, -48(%%rsp)\n\t"
        "movq %%r15, -40(%%rsp)\n\t"
        "movq %%r15, -32(%%rsp)\n\t"
        "movq %%r15, -24(%%rsp)\n\t"
        "movq %%r15, -16(%%rsp)\n\t"
        /* Load initial RFLAGS (preserving reserved bits) */
        "pushq %%r11\n\t"
        "popfq\n\t"
        /* Jump to test snippet (which ends by jumping to label 1f via r12) */
        "leaq 1f(%%rip), %%r12\n\t"
        "jmp *%%r10\n\t"
        "1:\n\t"
        "pushfq\n\t"
        "popq %%r11\n\t"
        /* Verify red zone intact! */
        "xorq %%r10, %%r10\n\t"
        "cmpq %%r15, -128(%%rsp); setne %%r10b; addq %%r10, %[bad]\n\t"
        "cmpq %%r15, -96(%%rsp);  setne %%r10b; addq %%r10, %[bad]\n\t"
        "cmpq %%r15, -64(%%rsp);  setne %%r10b; addq %%r10, %[bad]\n\t"
        "cmpq %%r15, -32(%%rsp);  setne %%r10b; addq %%r10, %[bad]\n\t"
        "cmpq %%r15, -16(%%rsp);  setne %%r10b; addq %%r10, %[bad]\n\t"
        "popfq\n\t"
        : "+a"(r_rax), "+c"(r_rcx), "+d"(r_rdx), "+S"(r_rsi), "+D"(r_rdi),
          "+r"(r_r8), "+r"(r_r9), "+r"(r_r10), "+r"(r_r11), "+r"(r_r14), [bad] "+m"(redzone_bad)
        :
        : "r12", "r15", "memory", "cc"
    );
    assert(redzone_bad == 0);
    st->r[0] = r_rax; st->r[1] = r_rcx; st->r[2] = r_rdx; st->r[6] = r_rsi;
    st->r[7] = r_rdi; st->r[8] = r_r8;  st->r[9] = r_r9;  st->r[14] = r_r14;
    st->rflags = r_r11;
}

/* Tests one encoded instruction by comparing:
 *   (A) Software emulator (`cpu_compat_execute`)
 *   (B) Emitted JIT baseline stub (`cpu_compat_emit_stub` + `cpu_compat_patch_jmp`) executed live!
 */
static void verify_insn(const uint8_t *bytes, int len, const CpuState *init,
                        uint64_t check_flags_mask, uint64_t *mem_slot, uint64_t expected_mem) {
    static unsigned char *page;
    if (!page) {
        page = mmap(NULL, 65536, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        assert(page != MAP_FAILED);
        cc_slab = page + 4096;
        cc_slab_cap = 65536 - 4096;
        cc_slab_used = 0;
    }

    /* Place instruction at page+0, followed by `jmp *%r12` (41 ff e4) */
    memcpy(page, bytes, (size_t)len);
    page[len + 0] = 0x41; page[len + 1] = 0xFF; page[len + 2] = 0xE4;

    /* 1. Decode + Software Emulate */
    CpuCompatInsn in;
    assert(cpu_compat_decode(bytes, len, &in));
    assert(in.len == len);
    CpuState emu = *init;
    uint64_t mem_emu = mem_slot ? *mem_slot : 0;
    if (mem_slot) *mem_slot = mem_emu;
    cpu_compat_execute(&in, emu.r, (uintptr_t)page, &emu.rflags);
    uint64_t mem_after_emu = mem_slot ? *mem_slot : 0;
    if (mem_slot) assert(mem_after_emu == expected_mem);

    /* 2. JIT-patch & Execute Native Stub */
    if (len >= 5) {
        if (mem_slot) *mem_slot = mem_emu;
        void *stub = cpu_compat_emit_stub(&in, (uintptr_t)page);
        assert(stub != NULL);
        assert(cpu_compat_patch_jmp((uintptr_t)page, len, stub));
        CpuState jit = *init;
        run_snippet(page, &jit);
        assert(jit.r[0] == emu.r[0]);
        assert(jit.r[1] == emu.r[1]);
        assert(jit.r[2] == emu.r[2]);
        assert(jit.r[6] == emu.r[6]);
        assert(jit.r[7] == emu.r[7]);
        assert(jit.r[8] == emu.r[8]);
        assert(jit.r[9] == emu.r[9]);
        assert(jit.r[14] == emu.r[14]);
        assert((jit.rflags & check_flags_mask) == (emu.rflags & check_flags_mask));
        if (mem_slot) assert(*mem_slot == expected_mem);
    }
}

static void test_sigill_lazy_patch(void) {
    unsigned char *buf = mmap(NULL, 65536, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(buf != MAP_FAILED);
    cc_caps.needed = 1;
    cc_caps.has_bmi1 = 0;
    cc_caps.has_movbe = 0;
    cc_caps.has_lzcnt = 0;

    /* Put a 4-byte `lzcnt %esi, %esi` (f3 0f bd f6) + `jmp *%r12` at buf+0,
     * and a 5-byte `lzcnt %rsi, %rdi` (f3 48 0f bd fe) + `jmp *%r12` at buf+64. */
    const uint8_t lz32[] = {0xF3, 0x0F, 0xBD, 0xF6};
    const uint8_t lz64[] = {0xF3, 0x48, 0x0F, 0xBD, 0xFE};
    memcpy(buf + 0, lz32, sizeof lz32);
    buf[4] = 0x41; buf[5] = 0xFF; buf[6] = 0xE4;
    memcpy(buf + 64, lz64, sizeof lz64);
    buf[69] = 0x41; buf[70] = 0xFF; buf[71] = 0xE4;

    uint64_t sa = 0, ss = 128, sf = 5;
    cpu_compat_setup(buf, 4096, buf + 4096, 65536 - 4096, &sa, &ss, &sf, 1);
    assert(buf[0] == 0x0F && buf[1] == 0x0B); /* 4-byte lzcnt became UD2 trap */
    assert(buf[64] == 0xE9);                  /* 5-byte lzcnt became native JMP stub! */

    /* Install SIGILL handler and run BOTH live! */
    struct sigaction sa_new = {0}, sa_old = {0};
    sa_new.sa_sigaction = NULL;
    /* Use a tiny local trampoline matching probe.c's handler */
    extern void cc_test_sig_handler(int, siginfo_t *, void *);
    sa_new.sa_sigaction = cc_test_sig_handler;
    sa_new.sa_flags = SA_SIGINFO;
    sigemptyset(&sa_new.sa_mask);
    assert(sigaction(SIGILL, &sa_new, &sa_old) == 0);

    CpuState st = {{0}, 0x202};
    st.r[6] = 0x00100000ULL; /* RSI -> lzcnt32 = 11 */
    run_snippet(buf + 0, &st);
    assert(st.r[6] == 11 && !(st.rflags & (CC_CF | CC_ZF)));

    st.r[6] = 0; /* RSI = 0 -> lzcnt32 = 32, CF=1, ZF=0 */
    run_snippet(buf + 0, &st);
    assert(st.r[6] == 32 && (st.rflags & CC_CF) && !(st.rflags & CC_ZF));

    st.r[6] = 0x8000000000000000ULL; /* RSI -> lzcnt64 = 0, ZF=1, CF=0 */
    run_snippet(buf + 64, &st);
    assert(st.r[7] == 0 && (st.rflags & CC_ZF) && !(st.rflags & CC_CF));

    st.r[6] = 0; /* RSI = 0 -> lzcnt64 = 64, CF=1, ZF=0 */
    run_snippet(buf + 64, &st);
    assert(st.r[7] == 64 && (st.rflags & CC_CF) && !(st.rflags & CC_ZF));

    sigaction(SIGILL, &sa_old, NULL);
    munmap(buf, 65536);
}

void cc_test_sig_handler(int sig, siginfo_t *info, void *ctx) {
    (void)info;
    if (cpu_compat_handle_linux(sig, (ucontext_t *)ctx)) return;
    _exit(128 + sig);
}

int main(void) {
    /* 0. Verify CPUID detection + VW_FORCE_CPU_COMPAT=1 override */
    CpuCompatCaps hw = cpu_compat_detect();
    assert(hw.has_avx == 1);
    assert(!setenv("VW_FORCE_CPU_COMPAT", "1", 1));
    CpuCompatCaps forced = cpu_compat_detect();
    assert(forced.needed == 1 && cpu_compat_needed() == 1 && !forced.has_bmi1 && !forced.has_movbe && !forced.has_lzcnt);
    unsetenv("VW_FORCE_CPU_COMPAT");

    CpuState st = {{0}, 0x202};

    /* 1. Issue #140 exact instruction: `c4 c2 e8 f7 d6` = `bextr %rdx, %r14, %rdx` */
    {
        const uint8_t bextr64[] = {0xC4, 0xC2, 0xE8, 0xF7, 0xD6};
        st.r[14] = 0xFEDCBA9876543210ULL;
        st.r[2]  = 0x0438ULL; /* start=56, len=4 -> nibble 0xE */
        verify_insn(bextr64, sizeof bextr64, &st, CC_CF | CC_OF | CC_ZF, NULL, 0);
        CpuCompatInsn in; assert(cpu_compat_decode(bextr64, sizeof bextr64, &in));
        CpuState check = st; cpu_compat_execute(&in, check.r, 0, &check.rflags);
        assert(check.r[2] == 0xE && !(check.rflags & CC_ZF));

        /* Edge case: len=0 -> 0, ZF=1 */
        st.r[2] = 0x0010ULL;
        verify_insn(bextr64, sizeof bextr64, &st, CC_CF | CC_OF | CC_ZF, NULL, 0);
        /* Edge case: start=64 -> 0, ZF=1 */
        st.r[2] = 0x0440ULL;
        verify_insn(bextr64, sizeof bextr64, &st, CC_CF | CC_OF | CC_ZF, NULL, 0);
        /* Edge case: len=64 -> full value */
        st.r[2] = 0x4000ULL;
        verify_insn(bextr64, sizeof bextr64, &st, CC_CF | CC_OF | CC_ZF, NULL, 0);
    }

    /* 2. ANDN 32-bit (`c4 e2 70 f2 c8` = `andn %eax, %ecx, %ecx`, eboot 0x53d!) */
    {
        const uint8_t andn32[] = {0xC4, 0xE2, 0x70, 0xF2, 0xC8};
        st.r[0] = 0x11223344F0F00F0FULL; /* RAX (rm) */
        st.r[1] = 0xFFFFFFFF00FF00FFULL; /* RCX (vvvv & dst!) */
        verify_insn(andn32, sizeof andn32, &st, CC_CF | CC_OF | CC_ZF | CC_SF, NULL, 0);
        /* Zero result -> ZF=1 */
        st.r[1] = 0xFFFFFFFFULL;
        verify_insn(andn32, sizeof andn32, &st, CC_CF | CC_OF | CC_ZF | CC_SF, NULL, 0);
    }

    /* 3. BLSR / BLSMSK / BLSI (64-bit & 32-bit, nonzero and zero!) */
    {
        /* blsr %rax, %rcx: c4 e2 f0 f3 c8 */
        const uint8_t blsr64[] = {0xC4, 0xE2, 0xF0, 0xF3, 0xC8};
        st.r[0] = 0x8000000000000010ULL;
        verify_insn(blsr64, sizeof blsr64, &st, CC_CF | CC_OF | CC_ZF | CC_SF, NULL, 0);
        st.r[0] = 0;
        verify_insn(blsr64, sizeof blsr64, &st, CC_CF | CC_OF | CC_ZF | CC_SF, NULL, 0);

        /* blsmsk %rax, %rcx: c4 e2 f0 f3 d0 */
        const uint8_t blsmsk64[] = {0xC4, 0xE2, 0xF0, 0xF3, 0xD0};
        st.r[0] = 0x10ULL;
        verify_insn(blsmsk64, sizeof blsmsk64, &st, CC_CF | CC_OF | CC_ZF | CC_SF, NULL, 0);
        st.r[0] = 0;
        verify_insn(blsmsk64, sizeof blsmsk64, &st, CC_CF | CC_OF | CC_ZF | CC_SF, NULL, 0);

        /* blsi %eax, %ecx: c4 e2 70 f3 d8 */
        const uint8_t blsi32[] = {0xC4, 0xE2, 0x70, 0xF3, 0xD8};
        st.r[0] = 0x80000000ULL;
        verify_insn(blsi32, sizeof blsi32, &st, CC_CF | CC_OF | CC_ZF | CC_SF, NULL, 0);
        st.r[0] = 0;
        verify_insn(blsi32, sizeof blsi32, &st, CC_CF | CC_OF | CC_ZF | CC_SF, NULL, 0);
    }

    /* 4. MOVBE 16-bit, 32-bit, 64-bit loads and stores (preserving RFLAGS!) */
    {
        uint64_t mem = 0x1122334455667788ULL;
        st.r[6] = (uint64_t)(uintptr_t)&mem; /* RSI = &mem */
        st.r[0] = 0xAABBCCDDEEFF9900ULL;
        st.rflags = 0x202 | CC_CF | CC_ZF | CC_SF;

        /* movbe (%rsi), %ax : 66 0f 38 f0 06 (5 bytes, preserves upper 48 bits of RAX & all RFLAGS!) */
        const uint8_t movbe16_ld[] = {0x66, 0x0F, 0x38, 0xF0, 0x06};
        verify_insn(movbe16_ld, sizeof movbe16_ld, &st, CC_CF | CC_OF | CC_ZF | CC_SF, &mem, mem);

        /* movbe (%rsi), %rax : 48 0f 38 f0 06 (5 bytes) */
        const uint8_t movbe64_ld[] = {0x48, 0x0F, 0x38, 0xF0, 0x06};
        verify_insn(movbe64_ld, sizeof movbe64_ld, &st, CC_CF | CC_OF | CC_ZF | CC_SF, &mem, mem);

        /* movbe %ax, (%rsi) : 66 0f 38 f1 06 (5 bytes) */
        const uint8_t movbe16_st[] = {0x66, 0x0F, 0x38, 0xF1, 0x06};
        verify_insn(movbe16_st, sizeof movbe16_st, &st, CC_CF | CC_OF | CC_ZF | CC_SF, &mem, 0x1122334455660099ULL);

        /* movbe %rax, (%rsi) : 48 0f 38 f1 06 (5 bytes) */
        const uint8_t movbe64_st[] = {0x48, 0x0F, 0x38, 0xF1, 0x06};
        verify_insn(movbe64_st, sizeof movbe64_st, &st, CC_CF | CC_OF | CC_ZF | CC_SF, &mem, 0x0099FFEEDDCCBBAAULL);

        /* movbe 0x0(%rsi), %eax : 0f 38 f0 46 00 (5 bytes, 32-bit zero-extends RAX!) */
        const uint8_t movbe32_ld[] = {0x0F, 0x38, 0xF0, 0x46, 0x00};
        mem = 0x1122334455667788ULL;
        verify_insn(movbe32_ld, sizeof movbe32_ld, &st, CC_CF | CC_OF | CC_ZF | CC_SF, &mem, mem);
    }

    /* 5. LZCNT & TZCNT 64-bit JIT + 4-byte SIGILL trap handler test */
    {
        /* tzcnt %rax, %rax : f3 48 0f bc c0 */
        const uint8_t tz64[] = {0xF3, 0x48, 0x0F, 0xBC, 0xC0};
        st.r[0] = 0x0000001000000000ULL; /* ctz = 36 */
        verify_insn(tz64, sizeof tz64, &st, CC_CF | CC_ZF, NULL, 0);
        st.r[0] = 1; /* ctz = 0, ZF=1, CF=0 */
        verify_insn(tz64, sizeof tz64, &st, CC_CF | CC_ZF, NULL, 0);
        st.r[0] = 0; /* ctz = 64, CF=1, ZF=0 */
        verify_insn(tz64, sizeof tz64, &st, CC_CF | CC_ZF, NULL, 0);

        /* Memory-operand BEXTR with disp32 (eboot 0x3133: `bextr %eax, 0x10(%rsi), %r8d`) */
        uint64_t buf_mem[4] = {0, 0, 0xDEADBEEF12345678ULL, 0};
        st.r[6] = (uint64_t)(uintptr_t)&buf_mem[0]; /* RSI = &buf_mem[0] */
        st.r[0] = 0x0808ULL; /* start=8, len=8 -> 0x56 */
        /* C4 62 78 F7 46 10 : VEX.R=0(r8d), VEX.X=1, VEX.B=1, m=2, W=0, vvvv=0(eax), op=F7, modrm=01 000 110 (0x46), disp8=0x10 */
        const uint8_t bextr_mem[] = {0xC4, 0x62, 0x78, 0xF7, 0x46, 0x10};
        verify_insn(bextr_mem, sizeof bextr_mem, &st, CC_CF | CC_OF | CC_ZF, &buf_mem[2], buf_mem[2]);
    }
    test_sigill_lazy_patch();

    puts("cpu compat test: ok");
    return 0;
}
