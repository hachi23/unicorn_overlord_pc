// SPDX-License-Identifier: GPL-2.0-or-later
#include <cstdlib>
#include <chrono>
#include <cstdint>
#include <cstddef>
#include <setjmp.h>
// Renderer tests have no guest process. Clock/host-thread services work; guest accesses abort.
extern "C" {
thread_local sigjmp_buf* runtime_fault_recover = nullptr;
uint32_t runtime_disabled_optimizations = 0;
uint64_t runtime_tsc_frequency() { return 1000000000; }
int runtime_file_translate(const char*, char*, size_t) { std::abort(); }
uint64_t runtime_memory_clamp(uintptr_t, uint64_t) { std::abort(); }
uint64_t runtime_process_time_us() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
int runtime_memory_region(uintptr_t, uintptr_t*, uintptr_t*, int*) { std::abort(); }
void runtime_memory_set_gpu_hooks(void (*)(uintptr_t, uint64_t),
    void (*)(uintptr_t, uint64_t), void (*)(uintptr_t, uint64_t)) { std::abort(); }
void runtime_thread_attach_host(const char*) {}
void runtime_memory_gpu_protect(uintptr_t, uint64_t, int, int) { std::abort(); }
void runtime_restart() { std::abort(); }
void runtime_restart_with(const char*) { std::abort(); }
void runtime_pad_capture_mouse() {}
void runtime_pad_mouse_release(uint32_t) {}
int runtime_pad_matches(uint32_t) { return 0; }
int runtime_pad_pulse(uint32_t, int, int) { return 0; }
int runtime_pad_button_count() { return 0; }
const char* runtime_pad_button_name(int) { return ""; }
void runtime_pad_describe(int, int, char* out, size_t size) { if (size) out[0] = 0; }
void runtime_pad_bind(int, int, int) {}
void runtime_pad_reset(int) {}
void runtime_pad_spec(int, char* out, size_t size) { if (size) out[0] = 0; }
uint64_t runtime_process_time_counter() { return runtime_process_time_us() * 1000; }
int32_t* runtime_errno() { std::abort(); }
int runtime_memory_write_backing(uintptr_t, const void*, uint64_t) { std::abort(); }
int runtime_neo_mode() { return 0; }
const uint64_t* runtime_memory_generation() { static const uint64_t generation = 0; return &generation; }
const char* runtime_file_app_dir() { return ""; }
const char* runtime_file_user_dir() { return ""; }
int vw_trophy_pending() { return 0; }
const char* vw_trophy_pop(int*) { return nullptr; }
int vw_trophy_list(const char**, uint64_t*, int, int) { return 0; }
int vw_trophy_grade(int) { return 0; }
const char* vw_trophy_desc(int, int) { return ""; }
int vw_trophy_scan_all_saves() { return 0; }
}

