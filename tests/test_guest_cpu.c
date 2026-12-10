/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Unit test for guest_cpu.h interface on x86-64 (native) and ARM64 (AOT). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "guest_cpu.h"

static uint64_t sample_add(uint64_t a, uint64_t b) { return a + b; }

int main(void) {
    guest_cpu_init(NULL);
    guest_cpu_code(0x10000000ULL, 0x100000);
    assert(guest_cpu_image_base() == 0x10000000ULL);
    assert(guest_cpu_tsc_frequency() > 0);
    uint64_t t0 = guest_cpu_tsc();
    (void)t0;
    uintptr_t fn = guest_cpu_host_function((void *)(uintptr_t)sample_add);
    assert(fn != 0);
    uint64_t args[2] = {19, 23};
    if (guest_cpu_is_native()) {
        assert(guest_cpu_call(fn, 2, args) == 42);
    } else {
        /* On ARM64, calling a registered host stub via guest_cpu_call bridges through vwcpu_host_call. */
        assert(guest_cpu_call(fn, 2, args) == 42);
    }
    puts("guest cpu: ok");
    return 0;
}
