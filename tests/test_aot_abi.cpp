// SPDX-License-Identifier: GPL-2.0-or-later
// End-to-end ABI v2 contract test for cpu/guest_cpu_aot.cpp.
// Loads a synthetic ABI v2 .so (tests/test_aot_abi_lib.cpp) and verifies:
//   - 16-byte {u64 vaddr, fn} unit table + u64 counts + exact bbr_abi_version == 2
//   - writable bbr_image_base propagation from guest_cpu_code()
//   - multi-unit dispatch + return sentinel
//   - 16-byte xmm.sse stride (XMM1 preservation across hook bridge)
//   - dirty-bit hook interception + single-owner GUEST_HOOK_RETURN stack pop
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "../src/guest_cpu.h"

static bool g_hook_ran = false;
static uint64_t g_hook_seen_xmm1_lo = 0;
static uint64_t g_hook_seen_xmm1_hi = 0;

static uint32_t test_hook_fn(void* ctx, GuestRegsEx* regs) {
    (void)ctx;
    g_hook_ran = true;
    std::memcpy(&g_hook_seen_xmm1_lo, regs->ymm[1], 8);
    std::memcpy(&g_hook_seen_xmm1_hi, regs->ymm[1] + 8, 8);
    regs->gpr[GUEST_RAX] = 777;
    // Hook owns popping guest return address on GUEST_HOOK_RETURN (matches src/native_rec.c).
    uint64_t ret = 0;
    std::memcpy(&ret, reinterpret_cast<const void*>(regs->gpr[GUEST_RSP]), sizeof(ret));
    regs->gpr[GUEST_RSP] += 8;
    regs->rip = ret;
    return GUEST_HOOK_RETURN;
}

int main(int argc, char** argv) {
    assert(argc >= 2 && "usage: test_aot_abi <path/to/libtest_aot_abi.so>");
    guest_cpu_init(nullptr);
    const uintptr_t base = 0x800000000ULL;
    guest_cpu_code(base, 0x100000);
    assert(guest_cpu_load_aot(argv[1]) == 1);

    // 1. Multi-unit execution at nonzero bbr_image_base: (10 + 15 + 1) * 2 = 52.
    const uint64_t args[2] = {10, 15};
    const uint64_t res = guest_cpu_call(base + 0x1000, 2, args);
    assert(res == 52);

    // 2. Hook slot on Unit 2 (0x3000) sets bbr_dirty[2] and intercepts, preserving XMM1.
    assert(guest_cpu_hook_slot(base + 0x3000, 16, test_hook_fn, nullptr) == 1);
    assert(guest_cpu_has_hook_slot(base + 0x3000) == 1);
    const uint64_t hres = guest_cpu_call(base + 0x3000, 0, nullptr);
    assert(g_hook_ran);
    assert(hres == 777);
    assert(g_hook_seen_xmm1_lo == 0x1122334455667788ULL);
    assert(g_hook_seen_xmm1_hi == 0x99AABBCCDDEEFF00ULL);

    // 3. Clearing hook slot restores original Unit 2 (returns 0xBAD).
    guest_cpu_hook_slot_clear(base + 0x3000);
    assert(guest_cpu_has_hook_slot(base + 0x3000) == 0);
    assert(guest_cpu_call(base + 0x3000, 0, nullptr) == 0xBAD);

    guest_cpu_thread_end();
    std::puts("aot abi v2: ok");
    return 0;
}
