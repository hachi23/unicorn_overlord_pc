// SPDX-License-Identifier: GPL-2.0-or-later
// ARM64 AOT guest CPU runtime (libvwcpu):
// Executes ahead-of-time recompiled PS4 x86-64 units (libuoaot.so / ABI v2) natively on AArch64,
// bridges guest->host calls via vwcpu_host_call (host_call_arm64.S), and dispatches native hook
// slots (used by src/native_rec.c for the 29 Gnmx renderer hooks without runtime code patching).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "guest_cpu.h"
#include "guest_state.h"

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <memory>
#include <mutex>
#include <signal.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>
#include <vector>

extern "C" {

struct HostArgs {
    uint64_t x[8];
    uint64_t stack_count;
    const uint64_t* stack;
    alignas(16) uint64_t v[8][2];
};
struct HostResult {
    uint64_t x[2];
    alignas(16) uint64_t v[2][2];
};

static_assert(offsetof(HostArgs, x) == 0 && offsetof(HostArgs, stack_count) == 64 &&
              offsetof(HostArgs, stack) == 72 && offsetof(HostArgs, v) == 80 &&
              offsetof(HostResult, x) == 0 && offsetof(HostResult, v) == 16,
              "HostArgs/HostResult layout must match host_call_arm64.S");

#if defined(__aarch64__)
void vwcpu_host_call(void* fn, const HostArgs* args, HostResult* result);
#else
static void vwcpu_host_call(void* fn, const HostArgs* args, HostResult* result) {
    (void)fn; (void)args; (void)result;
    std::fprintf(stderr, "STOP: vwcpu_host_call is ARM64-only\n");
    std::_Exit(21);
}
#endif

} // extern "C"

namespace {

// AOT library ABI v2 structures (exact match to Bloodborne-android-rebuild-tool docs/RECOMP_ABI.md).
using AotUnitFn = void (*)(GuestState* s);

struct AotUnit {
    uint64_t vaddr;
    AotUnitFn fn;
};
static_assert(sizeof(AotUnit) == 16, "AotUnit must match 16-byte ABI v2 layout");

struct AotFunc {
    uint64_t start;
    uint64_t end;
    uint32_t first_unit;
    uint32_t unit_count;
};

// Synthetic guest address space for host HLE functions: [HOST_STUB_BASE, HOST_STUB_BASE + MAX_HOST_STUBS * 16).
constexpr uintptr_t HOST_STUB_BASE = 0x0000000010000000ULL;
constexpr size_t MAX_HOST_STUBS = 8192;
constexpr size_t HOST_STUB_STRIDE = 16;
constexpr uintptr_t RETURN_SENTINEL = 0x000000000FFFF000ULL;

std::mutex g_lock;
uintptr_t g_image_base = 0;
size_t g_image_size = 0;
void* (*g_map_fn)(size_t, int) = nullptr;

// Host function bridge table.
void* g_host_fns[MAX_HOST_STUBS];
std::atomic<size_t> g_host_fn_count{0};

// Hook slot table (sorted by guest address; lock-free read-side snapshot).
struct HookEntry {
    uintptr_t address;
    size_t size;
    GuestHookEx hook;
    void* context;
};
struct HookTable {
    std::vector<HookEntry> entries;
};
std::vector<HookEntry> g_hooks;
std::vector<std::unique_ptr<HookTable>> g_hook_snapshots;
std::atomic<const HookTable*> g_hook_table{nullptr};
std::atomic<size_t> g_hook_count{0};

void PublishHookTableLocked() {
    auto snap = std::make_unique<HookTable>();
    snap->entries = g_hooks;
    const HookTable* ptr = snap.get();
    g_hook_snapshots.push_back(std::move(snap));
    g_hook_table.store(ptr, std::memory_order_release);
    g_hook_count.store(g_hooks.size(), std::memory_order_release);
}

// Loaded AOT shared library state.
void* g_aot_handle = nullptr;
const AotUnit* g_units = nullptr;
uint64_t g_unit_count = 0;
const AotFunc* g_funcs = nullptr;
uint64_t g_func_count = 0;
uint64_t* g_aot_image_base_ptr = nullptr;
uint8_t* g_aot_dirty = nullptr;
uint64_t g_abi_flags = 0;
char g_aot_status[256] = "AOT library not loaded (set VW_AOT_LIB or place aot/libuoaot.so in game folder)";

// Per-thread guest execution state.
struct ThreadCtx {
    GuestState state;
    void* stack_top = nullptr;
    size_t stack_size = 0;
    void* owned_stack_base = nullptr;
    size_t owned_stack_size = 0;
    bool initialized = false;
    bool in_guest = false;
    bool in_host_call = false;
    uintptr_t last_return_addr = 0;
};

thread_local ThreadCtx t_ctx;

ThreadCtx& CurrentCtx() {
    if (!t_ctx.initialized) {
        t_ctx.state = GuestState{};
        vwaot::ResetGuestState(t_ctx.state);
        t_ctx.initialized = true;
    }
    return t_ctx;
}

const AotUnit* FindUnit(uint64_t offset, uint64_t* out_index = nullptr) {
    if (!g_units || g_unit_count == 0) return nullptr;
    uint64_t lo = 0, hi = g_unit_count;
    while (lo < hi) {
        const uint64_t mid = lo + (hi - lo) / 2;
        if (g_units[mid].vaddr < offset) lo = mid + 1;
        else hi = mid;
    }
    if (lo < g_unit_count && g_units[lo].vaddr == offset) {
        if (out_index) *out_index = lo;
        return &g_units[lo];
    }
    return nullptr;
}

const AotFunc* FindFuncContaining(uint64_t offset) {
    if (!g_funcs || g_func_count == 0) return nullptr;
    uint64_t lo = 0, hi = g_func_count;
    while (lo < hi) {
        const uint64_t mid = lo + (hi - lo) / 2;
        if (g_funcs[mid].end <= offset) lo = mid + 1;
        else hi = mid;
    }
    if (lo < g_func_count && offset >= g_funcs[lo].start && offset < g_funcs[lo].end)
        return &g_funcs[lo];
    return nullptr;
}

bool TryInvokeHook(GuestState& s) {
    const HookTable* table = g_hook_table.load(std::memory_order_acquire);
    if (!table || table->entries.empty()) return false;
    const auto& entries = table->entries;
    auto it = std::lower_bound(entries.begin(), entries.end(), s.rip,
                               [](const HookEntry& e, uintptr_t addr) { return e.address < addr; });
    if (it == entries.end() || it->address != s.rip || !it->hook) return false;
    const HookEntry match = *it;

    GuestRegsEx regs{};
    std::memcpy(regs.gpr, s.gregs, sizeof(regs.gpr));
    regs.rip = s.rip;
    regs.mxcsr = s.mxcsr;
    for (int i = 0; i < 16; ++i) {
        std::memcpy(regs.ymm[i], s.xmm.sse.data[i], 16);
        std::memcpy(regs.ymm[i] + 16, s.avx_high[i], 16);
    }

    ThreadCtx& ctx = CurrentCtx();
    const bool prev_host = ctx.in_host_call;
    ctx.in_host_call = true;
    const uint32_t action = match.hook(match.context, &regs);
    ctx.in_host_call = prev_host;

    std::memcpy(s.gregs, regs.gpr, sizeof(s.gregs));
    s.rip = regs.rip;
    for (int i = 0; i < 16; ++i) {
        std::memcpy(s.xmm.sse.data[i], regs.ymm[i], 16);
        std::memcpy(s.avx_high[i], regs.ymm[i] + 16, 16);
    }
    return action != GUEST_HOOK_CONTINUE;
}

bool InvokeHostStub(GuestState& s) {
    if (s.rip < HOST_STUB_BASE) return false;
    const uintptr_t delta = s.rip - HOST_STUB_BASE;
    if ((delta % HOST_STUB_STRIDE) != 0) return false;
    const size_t idx = delta / HOST_STUB_STRIDE;
    if (idx >= g_host_fn_count.load(std::memory_order_acquire)) return false;
    void* fn = g_host_fns[idx];
    if (!fn) return false;

    // Pop SysV x86-64 return address from guest stack.
    uint64_t ret_addr = 0;
    std::memcpy(&ret_addr, reinterpret_cast<const void*>(s.gregs[vwaot::RSP]), sizeof(ret_addr));
    const uintptr_t guest_args_addr = static_cast<uintptr_t>(s.gregs[vwaot::RSP] + 8);
    s.gregs[vwaot::RSP] += 8;

    // Safely read up to 6 stack qwords (2 for x6/x7 + 4 for AAPCS64 stack spill) without
    // reading past the end of the guest stack mapping when RSP is near stack_top.
    ThreadCtx& ctx = CurrentCtx();
    const uintptr_t stack_top = reinterpret_cast<uintptr_t>(ctx.stack_top);
    const uintptr_t stack_base = (stack_top && ctx.stack_size <= stack_top) ? (stack_top - ctx.stack_size) : 0;
    uint64_t safe_stack_args[6] = {};
    for (size_t i = 0; i < 6; ++i) {
        const uintptr_t p = guest_args_addr + i * sizeof(uint64_t);
        if (stack_top && (p < stack_base || p + sizeof(uint64_t) > stack_top)) break;
        std::memcpy(&safe_stack_args[i], reinterpret_cast<const void*>(p), sizeof(uint64_t));
    }

    // Pack SysV x86-64 registers (rdi, rsi, rdx, rcx, r8, r9 + up to 2 stack args -> x0..x7, xmm0..7 -> q0..q7).
    HostArgs args{};
    args.x[0] = s.gregs[vwaot::RDI];
    args.x[1] = s.gregs[vwaot::RSI];
    args.x[2] = s.gregs[vwaot::RDX];
    args.x[3] = s.gregs[vwaot::RCX];
    args.x[4] = s.gregs[vwaot::R8];
    args.x[5] = s.gregs[vwaot::R9];
    args.x[6] = safe_stack_args[0];
    args.x[7] = safe_stack_args[1];
    args.stack_count = 4;
    args.stack = safe_stack_args + 2;
    for (int i = 0; i < 8; ++i) {
        args.v[i][0] = s.xmm.sse.data[i][0];
        args.v[i][1] = s.xmm.sse.data[i][1];
    }

    HostResult res{};
    const bool prev_host = ctx.in_host_call;
    const uintptr_t prev_ret = ctx.last_return_addr;
    ctx.in_host_call = true;
    ctx.last_return_addr = ret_addr;

    vwcpu_host_call(fn, &args, &res);

    ctx.in_host_call = prev_host;
    ctx.last_return_addr = prev_ret;

    s.gregs[vwaot::RAX] = res.x[0];
    s.gregs[vwaot::RDX] = res.x[1];
    s.xmm.sse.data[0][0] = res.v[0][0];
    s.xmm.sse.data[0][1] = res.v[0][1];
    s.xmm.sse.data[1][0] = res.v[1][0];
    s.xmm.sse.data[1][1] = res.v[1][1];
    s.rip = ret_addr;
    return true;
}

void RunDispatchLoop(GuestState& s) {
    ThreadCtx& ctx = CurrentCtx();
    const bool prev_in_guest = ctx.in_guest;
    ctx.in_guest = true;

    while (s.rip != RETURN_SENTINEL) {
        if (InvokeHostStub(s)) continue;
        if (TryInvokeHook(s)) continue;

        if (!g_units || s.rip < g_image_base || s.rip - g_image_base >= g_image_size) {
            std::fprintf(stderr, "STOP: ARM64 AOT dispatch miss at RIP=0x%" PRIx64 " (image=0x%" PRIxPTR ", AOT=%s)\n",
                         s.rip, g_image_base, g_aot_status);
            std::fflush(stderr);
            std::_Exit(22);
        }

        const uint64_t offset = s.rip - g_image_base;
        if (const AotUnit* unit = FindUnit(offset)) {
            unit->fn(&s);
            continue;
        }

        // Resume-entry fallback for mid-function return addresses (if AOT built with --resume-entries).
        bool resumed = false;
        if (g_abi_flags & 1u) {
            if (const AotFunc* fn = FindFuncContaining(offset)) {
                for (uint32_t i = 0; i < fn->unit_count; ++i) {
                    const uint64_t uidx = static_cast<uint64_t>(fn->first_unit) + i;
                    if (uidx >= g_unit_count) break;
                    s.resume = 1;
                    g_units[uidx].fn(&s);
                    if (s.resume == 0) {
                        resumed = true;
                        break;
                    }
                }
                s.resume = 0;
            }
        }
        if (!resumed) {
            std::fprintf(stderr, "STOP: ARM64 AOT missing unit for guest offset +0x%" PRIx64 " (RIP=0x%" PRIx64 ")\n",
                         offset, s.rip);
            std::fflush(stderr);
            std::_Exit(22);
        }
    }

    ctx.in_guest = prev_in_guest;
}

} // namespace

// Exported AOT runtime callbacks (referenced by recompiled libuoaot.so units).
extern "C" {

__attribute__((visibility("default")))
void bbr_dispatch(GuestState* s) {
    if (!s) return;
    if (s->rip == RETURN_SENTINEL) return;
    if (InvokeHostStub(*s)) return;
    if (TryInvokeHook(*s)) return;
    if (g_units && s->rip >= g_image_base && s->rip - g_image_base < g_image_size) {
        const uint64_t offset = s->rip - g_image_base;
        if (const AotUnit* unit = FindUnit(offset)) {
            unit->fn(s);
            return;
        }
    }
    std::fprintf(stderr, "STOP: bbr_dispatch miss at RIP=0x%" PRIx64 "\n", s->rip);
    std::fflush(stderr);
    std::_Exit(22);
}

__attribute__((visibility("default")))
void bbr_dispatch_call(GuestState* s) {
    bbr_dispatch(s);
}

__attribute__((visibility("default")))
void bbr_dispatch_tail(GuestState* s) {
    bbr_dispatch(s);
}

__attribute__((visibility("default")))
void bbr_dirty_entry(GuestState* s, uint64_t vaddr) {
    if (!s) return;
    s->rip = g_image_base + vaddr;
    if (TryInvokeHook(*s)) return;
    if (InvokeHostStub(*s)) return;
    if (const AotUnit* unit = FindUnit(vaddr)) {
        unit->fn(s);
        return;
    }
    std::fprintf(stderr, "STOP: bbr_dirty_entry miss at vaddr=0x%" PRIx64 "\n", vaddr);
    std::fflush(stderr);
    std::_Exit(22);
}

__attribute__((visibility("default")))
int guest_cpu_is_native(void) { return 0; }

__attribute__((visibility("default")))
void guest_cpu_init(void* (*map)(size_t size, int prot)) {
    std::lock_guard<std::mutex> lk(g_lock);
    g_map_fn = map;
}

__attribute__((visibility("default")))
void guest_cpu_code(uintptr_t base, size_t size) {
    std::lock_guard<std::mutex> lk(g_lock);
    if (!g_image_base) {
        g_image_base = base;
        g_image_size = size;
    } else if (base + size > g_image_base + g_image_size) {
        g_image_size = (base + size) - g_image_base;
    }
    if (g_aot_image_base_ptr) {
        *g_aot_image_base_ptr = static_cast<uint64_t>(g_image_base);
    }
}

__attribute__((visibility("default")))
uintptr_t guest_cpu_image_base(void) {
    return g_image_base;
}

__attribute__((visibility("default")))
int guest_cpu_load_aot(const char* so_path) {
    std::lock_guard<std::mutex> lk(g_lock);
    if (g_aot_handle) return 1;
    const char* path = (so_path && *so_path) ? so_path : std::getenv("VW_AOT_LIB");
    if (!path || !*path) {
        std::snprintf(g_aot_status, sizeof(g_aot_status),
                      "no AOT library path provided (build libuoaot.so from your eboot.bin)");
        return 0;
    }
    void* handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        std::snprintf(g_aot_status, sizeof(g_aot_status), "dlopen(%s) failed: %s", path, dlerror());
        return 0;
    }
    const auto* abi_ver = static_cast<const uint32_t*>(dlsym(handle, "bbr_abi_version"));
    const auto* units = static_cast<const AotUnit*>(dlsym(handle, "bbr_units"));
    const auto* unit_count = static_cast<const uint64_t*>(dlsym(handle, "bbr_unit_count"));
    if (!abi_ver || *abi_ver != 2 || !units || !unit_count || *unit_count == 0) {
        std::snprintf(g_aot_status, sizeof(g_aot_status),
                      "%s: incompatible or incomplete AOT library (need exact ABI v2)", path);
        dlclose(handle);
        return 0;
    }
    g_aot_handle = handle;
    g_units = units;
    g_unit_count = *unit_count;
    g_funcs = static_cast<const AotFunc*>(dlsym(handle, "bbr_funcs"));
    const auto* func_count = static_cast<const uint64_t*>(dlsym(handle, "bbr_func_count"));
    g_func_count = func_count ? *func_count : 0;
    g_aot_image_base_ptr = static_cast<uint64_t*>(dlsym(handle, "bbr_image_base"));
    if (g_aot_image_base_ptr && g_image_base) {
        *g_aot_image_base_ptr = static_cast<uint64_t>(g_image_base);
    }
    g_aot_dirty = static_cast<uint8_t*>(dlsym(handle, "bbr_dirty"));
    const auto* abi_flags = static_cast<const uint64_t*>(dlsym(handle, "bbr_abi_flags"));
    g_abi_flags = abi_flags ? *abi_flags : 0;
    std::snprintf(g_aot_status, sizeof(g_aot_status),
                  "loaded %s (ABI v%u, %" PRIu64 " units, %" PRIu64 " funcs)", path, *abi_ver, g_unit_count, g_func_count);
    std::printf("CPU: ARM64 AOT %s\n", g_aot_status);
    return 1;
}

__attribute__((visibility("default")))
const char* guest_cpu_aot_status(void) {
    return g_aot_status;
}

__attribute__((visibility("default")))
uintptr_t guest_cpu_host_function(void* fn) {
    if (!fn) return 0;
    std::lock_guard<std::mutex> lk(g_lock);
    const size_t count = g_host_fn_count.load(std::memory_order_relaxed);
    for (size_t i = 0; i < count; ++i) {
        if (g_host_fns[i] == fn) return HOST_STUB_BASE + i * HOST_STUB_STRIDE;
    }
    if (count >= MAX_HOST_STUBS) {
        std::fprintf(stderr, "STOP: exceeded MAX_HOST_STUBS (%zu)\n", MAX_HOST_STUBS);
        std::_Exit(21);
    }
    g_host_fns[count] = fn;
    g_host_fn_count.store(count + 1, std::memory_order_release);
    return HOST_STUB_BASE + count * HOST_STUB_STRIDE;
}

__attribute__((visibility("default")))
uint64_t guest_cpu_call(uintptr_t fn, unsigned count, const uint64_t* args) {
    if (count > 6) {
        std::fprintf(stderr, "STOP: guest_cpu_call with more than 6 arguments (%u)\n", count);
        std::_Exit(21);
    }
    ThreadCtx& ctx = CurrentCtx();
    GuestState& s = ctx.state;

    // Ensure guest stack is allocated for this thread.
    if (!s.gregs[vwaot::RSP]) {
        if (ctx.stack_top) {
            s.gregs[vwaot::RSP] = reinterpret_cast<uintptr_t>(ctx.stack_top) & ~uintptr_t(15);
        } else {
            const size_t sz = 4 * 1024 * 1024;
            void* mem = g_map_fn ? g_map_fn(sz, PROT_READ | PROT_WRITE)
                                 : mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (!mem || mem == MAP_FAILED) {
                std::fprintf(stderr, "STOP: cannot allocate guest stack\n");
                std::_Exit(21);
            }
            ctx.stack_size = sz;
            ctx.stack_top = static_cast<uint8_t*>(mem) + sz;
            ctx.owned_stack_base = mem;
            ctx.owned_stack_size = sz;
            s.gregs[vwaot::RSP] = (reinterpret_cast<uintptr_t>(ctx.stack_top) - 64u) & ~uintptr_t(15);
        }
    }

    // Save re-entrant state.
    const uint64_t saved_rip = s.rip;
    const uint64_t saved_rsp = s.gregs[vwaot::RSP];

    // Push return sentinel onto guest stack (SysV x86-64 ABI: 16-byte aligned before call, rsp%16==8 at callee entry).
    s.gregs[vwaot::RSP] = (s.gregs[vwaot::RSP] & ~uint64_t(15)) - 8;
    const uint64_t sentinel = RETURN_SENTINEL;
    std::memcpy(reinterpret_cast<void*>(s.gregs[vwaot::RSP]), &sentinel, sizeof(sentinel));

    static constexpr unsigned arg_regs[6] = {
        vwaot::RDI, vwaot::RSI, vwaot::RDX, vwaot::RCX, vwaot::R8, vwaot::R9
    };
    for (unsigned i = 0; i < count; ++i) s.gregs[arg_regs[i]] = args[i];
    s.rip = fn;

    RunDispatchLoop(s);

    const uint64_t ret = s.gregs[vwaot::RAX];
    s.rip = saved_rip;
    s.gregs[vwaot::RSP] = saved_rsp;
    return ret;
}

__attribute__((visibility("default")))
void guest_cpu_thread_stack(void* top, size_t size) {
    ThreadCtx& ctx = CurrentCtx();
    ctx.stack_top = top;
    ctx.stack_size = size;
    ctx.state.gregs[vwaot::RSP] = reinterpret_cast<uintptr_t>(top) & ~uintptr_t(15);
}

__attribute__((visibility("default")))
void guest_cpu_thread_end(void) {
    t_ctx.in_guest = false;
    t_ctx.in_host_call = false;
    if (t_ctx.owned_stack_base && t_ctx.owned_stack_size) {
        munmap(t_ctx.owned_stack_base, t_ctx.owned_stack_size);
        t_ctx.owned_stack_base = nullptr;
        t_ctx.owned_stack_size = 0;
        t_ctx.stack_top = nullptr;
        t_ctx.stack_size = 0;
        t_ctx.state.gregs[vwaot::RSP] = 0;
    }
}

__attribute__((visibility("default")))
void guest_cpu_set_gs(void* base) {
    CurrentCtx().state.gs_cached = reinterpret_cast<uintptr_t>(base);
}

__attribute__((visibility("default")))
uint64_t guest_cpu_tsc(void) {
#if defined(__aarch64__)
    uint64_t v = 0;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
    return v;
#else
    return 0;
#endif
}

__attribute__((visibility("default")))
uint64_t guest_cpu_tsc_frequency(void) {
#if defined(__aarch64__)
    uint64_t hz = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    return hz ? hz : 1000000000ULL;
#else
    return 1000000000ULL;
#endif
}

__attribute__((visibility("default")))
uintptr_t guest_cpu_return_address(uintptr_t native) {
    (void)native;
    return t_ctx.last_return_addr;
}

__attribute__((visibility("default")))
uintptr_t guest_cpu_stack_pointer(void) {
    return t_ctx.initialized ? static_cast<uintptr_t>(t_ctx.state.gregs[vwaot::RSP]) : 0;
}

__attribute__((visibility("default")))
int guest_cpu_signal_regs(const void* ucontext, GuestRegs* regs) {
    std::memset(regs, 0, sizeof(*regs));
    if (t_ctx.initialized && (t_ctx.in_guest || t_ctx.in_host_call)) {
        std::memcpy(regs->gpr, t_ctx.state.gregs, sizeof(regs->gpr));
        regs->rip = t_ctx.in_host_call ? t_ctx.last_return_addr : t_ctx.state.rip;
        return t_ctx.in_host_call ? GUEST_CPU_IN_HOST_CALL : GUEST_CPU_IN_GUEST;
    }
#if defined(__aarch64__)
    const auto* uc = static_cast<const ucontext_t*>(ucontext);
    regs->rip = static_cast<uint64_t>(uc->uc_mcontext.pc);
    regs->gpr[GUEST_RSP] = static_cast<uint64_t>(uc->uc_mcontext.sp);
#else
    (void)ucontext;
#endif
    return 0;
}

__attribute__((visibility("default")))
uintptr_t guest_cpu_host_pc(const void* ucontext) {
#if defined(__aarch64__)
    return static_cast<uintptr_t>(static_cast<const ucontext_t*>(ucontext)->uc_mcontext.pc);
#else
    (void)ucontext;
    return 0;
#endif
}

__attribute__((visibility("default")))
int guest_cpu_handle_fault(int sig, void* siginfo, void* ucontext) {
    (void)sig; (void)siginfo; (void)ucontext;
    return 0;
}

__attribute__((visibility("default")))
int guest_cpu_hook_slot(uintptr_t address, size_t size, GuestHookEx hook, void* context) {
    if (!address || !hook) return 0;
    std::lock_guard<std::mutex> lk(g_lock);
    auto it = std::lower_bound(g_hooks.begin(), g_hooks.end(), address,
                               [](const HookEntry& e, uintptr_t addr) { return e.address < addr; });
    if (it != g_hooks.end() && it->address == address) {
        it->size = size;
        it->hook = hook;
        it->context = context;
    } else {
        g_hooks.insert(it, HookEntry{address, size, hook, context});
    }
    PublishHookTableLocked();
    if (g_aot_dirty && g_image_base && address >= g_image_base && address - g_image_base < g_image_size) {
        uint64_t uidx = 0;
        if (FindUnit(address - g_image_base, &uidx)) {
            g_aot_dirty[uidx] = 1;
        }
    }
    return 1;
}

__attribute__((visibility("default")))
int guest_cpu_has_hook_slot(uintptr_t address) {
    const HookTable* table = g_hook_table.load(std::memory_order_acquire);
    if (!table) return 0;
    auto it = std::lower_bound(table->entries.begin(), table->entries.end(), address,
                               [](const HookEntry& e, uintptr_t addr) { return e.address < addr; });
    return (it != table->entries.end() && it->address == address) ? 1 : 0;
}

__attribute__((visibility("default")))
void guest_cpu_hook_slot_clear(uintptr_t address) {
    std::lock_guard<std::mutex> lk(g_lock);
    auto it = std::lower_bound(g_hooks.begin(), g_hooks.end(), address,
                               [](const HookEntry& e, uintptr_t addr) { return e.address < addr; });
    if (it != g_hooks.end() && it->address == address) {
        g_hooks.erase(it);
        PublishHookTableLocked();
        if (g_aot_dirty && g_image_base && address >= g_image_base && address - g_image_base < g_image_size) {
            uint64_t uidx = 0;
            if (FindUnit(address - g_image_base, &uidx)) {
                g_aot_dirty[uidx] = 0;
            }
        }
    }
}

} // extern "C"
