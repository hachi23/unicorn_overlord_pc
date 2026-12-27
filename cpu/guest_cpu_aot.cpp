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
#include "unit_stats.h"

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

#include <cstdarg>
#ifdef __ANDROID__
#include <android/log.h>
#endif

[[noreturn]] static void FatalDispatch(const char* format, ...) {
    va_list args;
    va_start(args, format);
#ifdef __ANDROID__
    __android_log_vprint(ANDROID_LOG_ERROR, "UnicornOverlord", format, args);
#else
    std::vfprintf(stderr, format, args);
    std::fflush(stderr);
#endif
    va_end(args);
    std::_Exit(22);
}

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
    uint32_t start;
    uint32_t end;
    uint32_t first_unit;
    uint32_t unit_count;
};
static_assert(sizeof(AotFunc) == 16);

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
    GuestGraphicsHook graphics;
    void* context;
    uint8_t prior_dirty = 0;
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
bool g_unit_stats_match = false;
uint64_t g_abi_flags = 0;
const uint8_t* g_granular = nullptr;
struct HookSite { uint64_t offset; uint32_t len, flags, first, count; };
using HookSlot = uint64_t (*)(GuestState*, uint64_t);
HookSlot* g_slots = nullptr;
const HookSite* g_sites = nullptr;
uint64_t g_site_count = 0;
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

HookSlot* SlotAt(uint64_t offset);

bool TryInvokeHook(GuestState& s, bool dispatch = false) {
    const HookTable* table = g_hook_table.load(std::memory_order_acquire);
    if (!table || table->entries.empty()) return false;
    const auto& entries = table->entries;
    auto it = std::lower_bound(entries.begin(), entries.end(), s.rip,
                               [](const HookEntry& e, uintptr_t addr) { return e.address < addr; });
    if (it == entries.end() || it->address != s.rip) return false;
    if (dispatch && SlotAt(s.rip - g_image_base)) return false;
    const HookEntry match = *it;

    if (match.graphics) {
        GuestGraphicsRegs args{s.gregs, s.rip, {}};
        for (int i = 0; i < 2; ++i)
            std::memcpy(&args.xmm[i], s.xmm.sse.data[i], sizeof(float));
        ThreadCtx& ctx = CurrentCtx();
        const bool was_host = ctx.in_host_call;
        ctx.in_host_call = true;
        const uint32_t action = match.graphics(match.context, &args);
        ctx.in_host_call = was_host;
        s.rip = args.rip;
        return action != GUEST_HOOK_CONTINUE;
    }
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

// Small jump-table leaves can be omitted from the compiled unit table.
// Decode the complete constant-store sequence before committing guest writes.
bool RunStoreLeaf(GuestState& s, uint64_t offset) {
    if (g_image_size - offset < 21) return false;
    const auto* code = reinterpret_cast<const uint8_t*>(s.rip);
    if (code[0] != 0x48 || code[1] != 0xb8 ||
        std::memcmp(code + 10, "\x48\x89\x07\xc7\x47\x08", 6) || code[20] != 0xc3) return false;
    auto* dst = reinterpret_cast<uint8_t*>(s.gregs[vwaot::RDI]);
    std::memcpy(&s.gregs[vwaot::RAX], code + 2, 8);
    std::memcpy(dst, code + 2, 8);
    std::memcpy(dst + 8, code + 16, 4);
    std::memcpy(&s.rip, reinterpret_cast<void*>(s.gregs[vwaot::RSP]), 8);
    s.gregs[vwaot::RSP] += 8;
    return true;
}

bool ResumeAt(GuestState& s, uint64_t offset) {
    if (RunStoreLeaf(s, offset)) return true;
    const auto* fn = FindFuncContaining(offset);
    if (!fn || (!(g_abi_flags & 1u) && (!g_granular || !g_granular[fn - g_funcs]))) return false;
    for (uint64_t i = fn->first_unit; i < uint64_t(fn->first_unit) + fn->unit_count && i < g_unit_count; ++i) {
        s.resume = 1;
        g_units[i].fn(&s);
        if (!s.resume) return true;
    }
    s.resume = 0;
    return false;
}

uint64_t CompiledHook(GuestState* s, uint64_t) {
    return TryInvokeHook(*s) ? 2 : 0;
}

HookSlot* SlotAt(uint64_t offset) {
    for (uint64_t i = 0; i < g_site_count; ++i)
        if (g_sites[i].offset == offset && (g_sites[i].flags & 1)) return g_slots + i;
    return nullptr;
}

void RunDispatchLoop(GuestState& s) {
    ThreadCtx& ctx = CurrentCtx();
    const bool prev_in_guest = ctx.in_guest;
    ctx.in_guest = true;

    while (s.rip != RETURN_SENTINEL) {
        if (InvokeHostStub(s)) continue;
        if (TryInvokeHook(s, true)) continue;

        if (!g_units || s.rip < g_image_base || s.rip - g_image_base >= g_image_size) {
            FatalDispatch("STOP: ARM64 AOT dispatch miss at RIP=0x%" PRIx64 " (image=0x%" PRIxPTR ", AOT=%s)\n",
                         s.rip, g_image_base, g_aot_status);
        }

        const uint64_t offset = s.rip - g_image_base;
        if (const AotUnit* unit = FindUnit(offset)) {
            unit->fn(&s);
            continue;
        }

        if (!ResumeAt(s, offset)) {
            FatalDispatch("STOP: ARM64 AOT missing unit for guest offset +0x%" PRIx64 " (RIP=0x%" PRIx64 ")\n",
                         offset, s.rip);
        }
    }

    ctx.in_guest = prev_in_guest;
}

} // namespace

// Exported AOT runtime callbacks (referenced by recompiled libuoaot.so units).
extern "C" {

#if defined(__aarch64__)
static uint64_t ReadFpcr() {
    uint64_t fpcr;
    asm volatile("mrs %0, fpcr" : "=r"(fpcr));
    return fpcr;
}
static void WriteFpcr(uint64_t fpcr) {
    asm volatile("msr fpcr, %0" :: "r"(fpcr) : "memory");
}
// x86 orders downward before upward, AArch64 orders upward before downward.
static uint64_t SwapRounding(uint64_t mode) {
    return ((mode & 1) << 1) | ((mode & 2) >> 1);
}
#pragma GCC visibility push(default)
uint64_t bbr_get_rounding() { return SwapRounding(ReadFpcr() >> 22); }
uint64_t bbr_push_rounding(uint64_t mode) {
    const auto saved = ReadFpcr();
    WriteFpcr((saved & ~(3ULL << 22)) | (SwapRounding(mode) << 22));
    return saved;
}
void bbr_pop_rounding(uint64_t saved) { WriteFpcr(saved); }
void bbr_set_rounding(uint64_t mode, uint64_t, uint64_t) {
    WriteFpcr((ReadFpcr() & ~(7ULL << 22)) | ((SwapRounding(mode) | (mode & 4)) << 22));
}
uint64_t bbr_rdtsc() { return guest_cpu_tsc(); }
uint64_t bbr_processor_id() { return 0; }
uint64_t bbr_xgetbv(uint64_t index) { return index == 0 ? 7 : 0; }
#pragma GCC visibility pop
#endif

// A nonlocal guest return can land at a unit, or continue unwinding
// through callers until their saved return address matches.
__attribute__((visibility("default")))
void bbr_unwound(GuestState* s) {
    if (!s || s->rip == RETURN_SENTINEL || s->rip < g_image_base ||
        s->rip - g_image_base >= g_image_size) return;
    if (const AotUnit* unit = FindUnit(s->rip - g_image_base)) unit->fn(s);
    else ResumeAt(*s, s->rip - g_image_base);
}

__attribute__((visibility("default")))
void bbr_trap(GuestState* s, uint64_t kind) {
    FatalDispatch("STOP: guest trap 0x%" PRIx64 " at RIP=0x%" PRIx64 "\n", kind, s->rip);
}

__attribute__((visibility("default")))
void bbr_dispatch(GuestState* s) {
    if (!s) return;
    if (s->rip == RETURN_SENTINEL) return;
    if (InvokeHostStub(*s)) return;
    if (TryInvokeHook(*s, true)) return;
    if (g_units && s->rip >= g_image_base && s->rip - g_image_base < g_image_size) {
        const uint64_t offset = s->rip - g_image_base;
        if (const AotUnit* unit = FindUnit(offset)) {
            unit->fn(s);
            return;
        }
        if (ResumeAt(*s, offset)) return;
    }
    FatalDispatch("STOP: bbr_dispatch miss at RIP=0x%" PRIx64 "\n", s->rip);
}

__attribute__((visibility("default")))
void bbr_dispatch_call(GuestState* s) {
    bbr_dispatch(s);
}

__attribute__((visibility("default")))
void bbr_dispatch_tail(GuestState* s) {
    bbr_dispatch(s);
}

static uint64_t RegionHash(const uint8_t* data, size_t size) {
    uint64_t hash = 14695981039346656037ULL;
    for (size_t i = 0; i < size; ++i) hash = (hash ^ data[i]) * 1099511628211ULL;
    return hash;
}

__attribute__((visibility("default")))
void bbr_dirty_entry(GuestState* s, uint64_t vaddr) {
    if (!s) return;
    s->rip = g_image_base + vaddr;
    if (TryInvokeHook(*s)) return;
    if (InvokeHostStub(*s)) return;
    // A dirty unit re-enters this callback, so never dispatch it recursively.
    // Match the unrelocated entry bytes of the bundled libc vector routines.
    if (vaddr + 64 <= g_image_size) {
        const auto* code = reinterpret_cast<const uint8_t*>(s->rip);
        const uint64_t key = RegionHash(code, 64);
        auto* dst = reinterpret_cast<char*>(s->gregs[vwaot::RDI]);
        const auto arg = s->gregs[vwaot::RSI];
        const auto* src = reinterpret_cast<const char*>(arg);
        const size_t n = s->gregs[vwaot::RDX];
        uint64_t result;
        switch (key) {
        case 0x2df680c14e54c039ULL: {
            // Only this image layout has the matching unit and table offsets.
            if (vaddr != 0x2f2240 || !g_unit_stats_match ||
                !unit_stats::calculate(dst, reinterpret_cast<const char*>(g_image_base), g_image_size))
                goto unsupported;
            result = 0;
            break;
        }
        // The three cursor operations share a masked vector loop. Apply the
        // scalar equivalent to each non-null pointer, preserving empty slots.
        case 0x6f1dc38a4ddc6281ULL:
        case 0x2ac2faf002cdcbc8ULL:
        case 0xbda7729b514ef873ULL: {
            uint32_t capacity, remaining;
            std::memcpy(&capacity, dst + 32, 4);
            std::memcpy(&remaining, dst + 36, 4);
            const auto count = static_cast<uint8_t>(dst[17]);
            const bool advance = key == 0xbda7729b514ef873ULL;
            const bool assign = key == 0x6f1dc38a4ddc6281ULL;
            int64_t delta = 0;
            if (advance) {
                delta = std::min(remaining, uint32_t(arg));
                remaining -= delta;
            } else {
                const int32_t used = int32_t(capacity - remaining);
                if (used > 0) delta = -int64_t(used);
                if (!assign || used > 0) remaining = capacity = assign ? 0 : uint32_t(arg);
            }
            for (unsigned i = 0; delta && i < count; ++i) {
                auto* slot = dst + 40 + i * 8;
                uint64_t pointer;
                std::memcpy(&pointer, slot, 8);
                if (pointer) {
                    pointer += delta;
                    std::memcpy(slot, &pointer, 8);
                }
            }
            std::memcpy(dst + 32, &capacity, 4);
            std::memcpy(dst + 36, &remaining, 4);
            if (assign) std::memcpy(dst + 40 + uint32_t(arg) * 8ULL, &n, 8);
            result = assign ? uint32_t(arg) : count;
            break;
        }
        case 0x524d1a161620017aULL: result = reinterpret_cast<uintptr_t>(std::memchr(dst, int(arg), n)); break;
        case 0x235d65abb351384aULL: result = reinterpret_cast<uintptr_t>(std::strchr(dst, int(arg))); break;
        case 0xb3e9d9a1ea184badULL: result = std::strlen(dst); break;
        case 0x5aeae7ce7100ddc1ULL: result = uint32_t(std::strncmp(dst, src, n)); break;
        case 0xe988621e7ade2d38ULL: result = reinterpret_cast<uintptr_t>(std::strncpy(dst, src, n)); break;
        case 0x7e2d7bfbd357d6efULL: result = dst ? strnlen(dst, arg) : 0; break;
        case 0xb1c968e0e2e7f159ULL: result = reinterpret_cast<uintptr_t>(std::strrchr(dst, int(arg))); break;
        default: goto unsupported;
        }
        s->gregs[vwaot::RAX] = result;
        std::memcpy(&s->rip, reinterpret_cast<void*>(s->gregs[vwaot::RSP]), 8);
        s->gregs[vwaot::RSP] += 8;
        return;
    }
unsupported:
    FatalDispatch("STOP: bbr_dirty_entry miss at vaddr=0x%" PRIx64 "\n", vaddr);
}

__attribute__((visibility("default")))
int guest_cpu_is_native(void) { return 0; }

__attribute__((visibility("default")))
void guest_cpu_init(void* (*map)(size_t size, int prot)) {
    std::lock_guard<std::mutex> lk(g_lock);
    g_map_fn = map;
}

// The compiler flags these units because their long-list path uses masked
// AVX loads. Each reads a count from the same immutable 194-row table.
// Use the compiled short-list path only when no row reaches the vector loop.
static void SelectShortListUnits() {
    if (!g_image_base || !g_aot_dirty) return;
    const auto* image = reinterpret_cast<const uint8_t*>(g_image_base);
    if (!unit_stats::shortLists(reinterpret_cast<const char*>(image), g_image_size)) return;
    struct Unit { uint64_t entry, bytes, hash; };
    constexpr Unit units[] = {
        {0x563000, 0x1dc0, 0xa4173536132dec2aULL},
        {0x74dc20, 0x600, 0x3ec24da08c7ccdc5ULL},
        {0x878880, 0x4000, 0x82397980dd244340ULL},
    };
    for (const auto& unit : units) {
        uint64_t index;
        if (!FindUnit(unit.entry, &index) || !g_aot_dirty[index]) continue;
        if (RegionHash(image + unit.entry, unit.bytes) == unit.hash) g_aot_dirty[index] = 0;
    }
}

__attribute__((visibility("default")))
void guest_cpu_code(uintptr_t base, size_t size) {
    std::lock_guard<std::mutex> lk(g_lock);
    if (!g_image_base) {
        g_image_base = base;
        g_image_size = size;
        // The code image is fixed for the lifetime of this runtime. Check the
        // full routine once, before dispatching any unit initialization.
        if (size >= 0x234ef08) {
            const auto* image = reinterpret_cast<const uint8_t*>(base);
            g_unit_stats_match = RegionHash(image + 0x2f2240, 0x2f2dd1 - 0x2f2240) == 0x61791a929c31b1c3ULL;
        }
        SelectShortListUnits();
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
    SelectShortListUnits();
    const auto* abi_flags = static_cast<const uint64_t*>(dlsym(handle, "bbr_abi_flags"));
    g_abi_flags = abi_flags ? *abi_flags : 0;
    g_granular = static_cast<const uint8_t*>(dlsym(handle, "bbr_func_granular"));
    g_sites = static_cast<const HookSite*>(dlsym(handle, "bbr_hook_sites"));
    g_slots = static_cast<HookSlot*>(dlsym(handle, "bbr_hook_slot"));
    const auto* count = static_cast<const uint64_t*>(dlsym(handle, "bbr_hook_count"));
    g_site_count = count && g_sites && g_slots ? *count : 0;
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

static int RegisterHook(uintptr_t address, size_t size, GuestHookEx hook, GuestGraphicsHook graphics, void* context) {
    if (!address || (!hook && !graphics)) return 0;
    std::lock_guard<std::mutex> lk(g_lock);
    auto it = std::lower_bound(g_hooks.begin(), g_hooks.end(), address,
                               [](const HookEntry& e, uintptr_t addr) { return e.address < addr; });
    const bool replacing = it != g_hooks.end() && it->address == address;
    HookEntry entry{address, size, hook, graphics, context};
    auto slot = SlotAt(address - g_image_base);
    uint64_t index = 0;
    const bool fallback = !slot && g_aot_dirty && g_image_base && address >= g_image_base
        && address - g_image_base < g_image_size && FindUnit(address - g_image_base, &index);
    // A replacement sees the forced dirty bit. Keep the original unit state.
    if (fallback) entry.prior_dirty = replacing ? it->prior_dirty : g_aot_dirty[index];
    if (replacing) *it = entry;
    else g_hooks.insert(it, entry);
    PublishHookTableLocked();
    if (slot) *slot = CompiledHook;
    else if (fallback) g_aot_dirty[index] = 1;
    return 1;
}

__attribute__((visibility("default")))
int guest_cpu_hook_slot(uintptr_t address, size_t size, GuestHookEx hook, void* context) {
    return RegisterHook(address, size, hook, nullptr, context);
}

__attribute__((visibility("default")))
int guest_cpu_graphics_slot(uintptr_t address, GuestGraphicsHook hook, void* context) {
    return RegisterHook(address, 1, nullptr, hook, context);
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
        const auto prior_dirty = it->prior_dirty;
        g_hooks.erase(it);
        PublishHookTableLocked();
        if (auto slot = SlotAt(address - g_image_base)) *slot = nullptr;
        else if (g_aot_dirty && g_image_base && address >= g_image_base && address - g_image_base < g_image_size) {
            uint64_t uidx = 0;
            if (FindUnit(address - g_image_base, &uidx)) {
                g_aot_dirty[uidx] = prior_dirty;
            }
        }
    }
}

} // extern "C"
