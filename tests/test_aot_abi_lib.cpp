// SPDX-License-Identifier: GPL-2.0-or-later
// Synthetic ABI v2 AOT shared library used by tests/test_aot_abi.cpp to verify
// cpu/guest_cpu_aot.cpp matches upstream Bloodborne-android-rebuild-tool RECOMP_ABI.md.
#include <cstdint>
#include <cstring>
#include "../cpu/guest_state.h"

extern "C" {

void bbr_dispatch(GuestState* s);
void bbr_dirty_entry(GuestState* s, uint64_t vaddr);

__attribute__((visibility("default"))) uint32_t bbr_abi_version = 2;
__attribute__((visibility("default"))) uint64_t bbr_abi_flags = 24;
struct Func { uint32_t start, end, first, count; };
Func bbr_funcs[] = {{0x1000,0x1100,0,1}, {0x2000,0x2100,1,1}};
uint64_t bbr_func_count = 2;
uint8_t bbr_func_granular[] = {0, 1};
struct Site { uint64_t offset; uint32_t length, flags, first, count; };
Site bbr_hook_sites[] = {{0x2000, 5, 1, 0, 0}};
uint64_t bbr_hook_count = 1;
uint64_t (*bbr_hook_slot[1])(GuestState*, uint64_t) = {};
__attribute__((visibility("default"))) uint64_t bbr_image_base = 0;
__attribute__((visibility("default"))) uint8_t bbr_dirty[3] = {0, 0, 0};

struct AotUnit {
    uint64_t vaddr;
    void (*fn)(GuestState*);
};

// Unit 0 (vaddr 0x1000): adds rdi + rsi + (bbr_image_base != 0 ? 1 : 0), writes XMM1,
// then tail-jumps to Unit 1 (vaddr 0x2000) via bbr_image_base + 0x2000.
static void unit_0(GuestState* s) {
    if (bbr_dirty[0]) {
        bbr_dirty_entry(s, 0x1000);
        return;
    }
    s->gregs[vwaot::RAX] = s->gregs[vwaot::RDI] + s->gregs[vwaot::RSI] + (bbr_image_base ? 1 : 0);
    // Store sentinel in XMM1 (16-byte SSE stride) to catch 32-byte AVX-stride bugs.
    s->xmm.sse.data[1][0] = 0x1122334455667788ULL;
    s->xmm.sse.data[1][1] = 0x99AABBCCDDEEFF00ULL;
    s->rip = bbr_image_base + 0x2000;
}

// Unit 1 (vaddr 0x2000): doubles RAX, then pops return address from guest RSP and returns.
static void unit_1(GuestState* s) {
    if (s->resume) {
        if (s->rip != bbr_image_base + 0x2004) return;
        s->resume = 0;
        s->gregs[vwaot::RAX] = 21;
    } else if (bbr_hook_slot[0] && bbr_hook_slot[0](s, 0) == 2) return;
    if (bbr_dirty[1]) {
        bbr_dirty_entry(s, 0x2000);
        return;
    }
    s->gregs[vwaot::RAX] *= 2;
    uint64_t ret = 0;
    std::memcpy(&ret, reinterpret_cast<const void*>(s->gregs[vwaot::RSP]), sizeof(ret));
    s->gregs[vwaot::RSP] += 8;
    s->rip = ret;
}

// Unit 2 (vaddr 0x3000): target for hook-slot interception via bbr_dirty[2].
static void unit_2(GuestState* s) {
    if (bbr_dirty[2]) {
        bbr_dirty_entry(s, 0x3000);
        return;
    }
    // Should NOT execute when hooked.
    s->gregs[vwaot::RAX] = 0xBAD;
    uint64_t ret = 0;
    std::memcpy(&ret, reinterpret_cast<const void*>(s->gregs[vwaot::RSP]), sizeof(ret));
    s->gregs[vwaot::RSP] += 8;
    s->rip = ret;
}

__attribute__((visibility("default"))) AotUnit bbr_units[3] = {
    {0x1000, unit_0},
    {0x2000, unit_1},
    {0x3000, unit_2},
};
__attribute__((visibility("default"))) uint64_t bbr_unit_count = 3;

} // extern "C"
