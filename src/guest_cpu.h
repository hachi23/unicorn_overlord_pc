/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Guest CPU abstraction:
 * - On x86-64 hosts (GUEST_CPU_NATIVE), guest code runs directly on the host CPU (src/runtime_cpu.c).
 * - On ARM64 hosts (ARM64 Linux & Android arm64-v8a), libvwcpu (cpu/) executes AOT-recompiled guest
 *   units (libuoaot.so), bridges SysV x86-64 <-> AAPCS64 host calls, and dispatches native hook slots. */
#ifndef VW_GUEST_CPU_H
#define VW_GUEST_CPU_H

#include <stddef.h>
#include <stdint.h>

#if defined(__x86_64__) || defined(_M_X64)
#define GUEST_CPU_NATIVE 1
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum { GUEST_GPRS = 16 };
enum {
    GUEST_RAX = 0, GUEST_RCX = 1, GUEST_RDX = 2, GUEST_RBX = 3,
    GUEST_RSP = 4, GUEST_RBP = 5, GUEST_RSI = 6, GUEST_RDI = 7,
    GUEST_R8  = 8, GUEST_R9  = 9, GUEST_R10 = 10, GUEST_R11 = 11,
    GUEST_R12 = 12, GUEST_R13 = 13, GUEST_R14 = 14, GUEST_R15 = 15
};

typedef struct {
    uint64_t gpr[GUEST_GPRS];
    uint64_t rip;
} GuestRegs;

typedef struct {
    uint64_t gpr[GUEST_GPRS];
    uint64_t rip;
    uint64_t rflags;
    uint32_t mxcsr;
    uint32_t reserved;
    uint8_t ymm[16][32];
} GuestRegsEx;

enum { GUEST_CPU_IN_GUEST = 1, GUEST_CPU_IN_HOST_CALL = 2 };
enum { GUEST_HOOK_CONTINUE = 0, GUEST_HOOK_JUMP = 1, GUEST_HOOK_RETURN = 2 };

typedef uint32_t (*GuestHookEx)(void *context, GuestRegsEx *regs);

int guest_cpu_is_native(void);
void guest_cpu_init(void *(*map)(size_t size, int prot));
void guest_cpu_code(uintptr_t base, size_t size);
uintptr_t guest_cpu_image_base(void);

/* Load AOT-recompiled guest library (ARM64 only; no-op returning 1 on x86-64). */
int guest_cpu_load_aot(const char *so_path);
const char *guest_cpu_aot_status(void);

/* Map a host C function pointer into a guest-callable address (identity on x86-64, stub ID on ARM64). */
uintptr_t guest_cpu_host_function(void *fn);

/* Call a guest function pointer with up to 6 integer arguments (SysV x86-64 ABI). */
uint64_t guest_cpu_call(uintptr_t fn, unsigned count, const uint64_t *args);

/* Per-thread guest stack and TLS (GS base) management. */
void guest_cpu_thread_stack(void *top, size_t size);
void guest_cpu_thread_end(void);
void guest_cpu_set_gs(void *base);

/* Guest cycle counter (RDTSC on x86-64, CNTVCT_EL0 on ARM64). */
uint64_t guest_cpu_tsc(void);
uint64_t guest_cpu_tsc_frequency(void);

/* Return address / stack pointer / signal inspection. */
uintptr_t guest_cpu_return_address(uintptr_t native);
uintptr_t guest_cpu_stack_pointer(void);
int guest_cpu_signal_regs(const void *ucontext, GuestRegs *regs);
uintptr_t guest_cpu_host_pc(const void *ucontext);
int guest_cpu_handle_fault(int sig, void *siginfo, void *ucontext);

/* Native hook slots (used by src/native_rec.c on ARM64 instead of x86-64 inline trampolines). */
int guest_cpu_hook_slot(uintptr_t address, size_t size, GuestHookEx hook, void *context);
/* AOT recorder hooks only need the live integer registers and the low
 * floats of XMM0/1. The borrowed register view is valid for this call. */
typedef struct {
    uint64_t *gpr;
    uint64_t rip;
    float xmm[2];
} GuestGraphicsRegs;
typedef uint32_t (*GuestGraphicsHook)(void *context, GuestGraphicsRegs *regs);
int guest_cpu_graphics_slot(uintptr_t address, GuestGraphicsHook hook, void *context);
int guest_cpu_has_hook_slot(uintptr_t address);
void guest_cpu_hook_slot_clear(uintptr_t address);

#ifdef __cplusplus
}
#endif

#endif /* VW_GUEST_CPU_H */
