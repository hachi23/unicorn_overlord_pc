# Unicorn Overlord ARM64 Linux & Android (Adreno) Port — Status Log

**Branch:** `feat/arm64-android` (based on `main` @ `fb110cc` / `v1.7.0`)
**Target:** ARM64 Linux & Android `arm64-v8a` (Snapdragon Adreno GPUs, 16 KiB ELF page-aligned)

## Checklist
- [x] **Phase 0: Investigation** — Audited `unicorn_overlord_pc` (`v1.7.0`), `Bloodborne-Android`, `GR2port-android`, Android NDK `27.2.12479018`, and verified x86-64 baseline tests pass.
- [x] **Phase 1: Workspace & Tracking** — Created `feat/arm64-android` worktree, plan (`docs/ARM64_ANDROID_PLAN.md`), and status log (`docs/ARM64_ANDROID_STATUS.md`).
- [x] **Phase 2: Guest CPU Abstraction & ARM64 AOT Runtime** — Implemented `src/guest_cpu.h`, `src/runtime_cpu.c` (x86-64 passthrough), `cpu/guest_state.h`, `cpu/host_call_arm64.S`, `cpu/guest_cpu_aot.cpp` (`-O3`, lock-free atomic hook-table snapshot, bounds-checked 6-qword stack marshaling, per-thread stack cleanup on `guest_cpu_thread_end`), `cpu/CMakeLists.txt`, `tools/recomp/uo_hooks.txt` (all 29 Gnmx hooks), and refactored `src/probe.c`, `src/runtime.c`, `src/runtime_kernel.c`, `src/runtime_thread.c`, `src/runtime_memory.c` (39-bit VA clamp on Android), and `src/native_rec.c` (ARM64 hook-slot dispatch).
- [x] **Phase 3: Vulkan Renderer & Codebase Health Fixes** — Implemented:
  - Snapdragon Adreno-only GPU guard on Android (`vendorID == 0x5143` / Adreno / Turnip / Freedreno, rejecting Mali/PowerVR while allowing Android Emulator GPUs for PC testing).
  - Explicit `synchronization2` + `dynamicRendering` feature validation and dynamic Vulkan 1.3 device-proc dispatch for Android API 31 `libvulkan.so`.
  - Complete non-`VK_KHR_push_descriptor` fallback in `gpu/platform/presenter.cpp` (including `SAMPLED_IMAGE` + `SAMPLER` pool entries for FSR 1 / Anime4K, unresolved proc fallback, and `VK_NO_PUSH_DESCRIPTOR=1` test switch) plus `VK_ERROR_SURFACE_LOST_KHR` swapchain recovery.
  - Software BC1/BC2/BC3/BC4/BC5/BC7 -> RGBA8 fallback decoder (`src/bc_decode.h`, `src/bc_decode.c`) when `!textureCompressionBC`.
  - Safe explicit Vulkan feature enabling in `gpu/platform/vulkan.cpp` + UMA-friendly memory selection in `src/native_vk.c`.
  - Android `VK_FORMAT_R8G8B8A8_UNORM` frame format + fullscreen SDL3 windowing + portable `__atomic_store_n`.
- [x] **Phase 4: ARM64 Linux & Android Build System** — Added `tools/arm64/aarch64-linux-gnu.cmake`, `tools/arm64/build_arm64_linux.sh`, native ARM64 Linux support in `build.sh`, and portable `tools/android/build_android.sh` with 16 KiB ELF page alignment (`-Wl,-z,max-page-size=16384` / `ANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON`).
- [x] **Phase 5: Android App (`android/`), Touch Controls & PC Feature Parity** — Implemented `src/android_bridge.cpp` (logcat redirect without FD leak, writable `VW_CONFIG=user/vw.ini`, `VW_DATA_DIR`, `VW_MODS_DIR`, `VW_DLC_DIR`, `VW_LOG_DIR`, `drivers/`/`mods/`/`dlc/`/`languages/` auto-creation), top-right touch **Menu** pill + clickable ChoiceBox + toggleable multi-touch **Virtual Gamepad** (auto-yields to Bluetooth/USB controllers) in `gpu/platform/vw_overlay.cpp` & `src/runtime_pad.c`.
- [x] **Phase 6: Verification & Pre-Release** —
  - All 27 x86-64 C unit tests pass (`bash build.sh --test`), including expanded `bc decode` (BC1–BC5 + BC7 modes 0..7 + invalid mode) and `guest cpu` (host stubs + hook slots).
  - All 199 Python unit tests pass (`python3 -m unittest discover -s tests`).
  - Verified `0x4000` (16 KiB) ELF LOAD alignment across all 6 packaged `arm64-v8a` `.so` libraries (`libmain.so`, `libc++_shared.so`, and all 4 `libadrenotools` hook libs).
  - Built `out/UnicornOverlord-arm64-adreno.apk` (`v1.7.0-arm64-adreno-pre1`) for Snapdragon Adreno phone testing.

## Known Pre-Release Caveats (For Phone Testing)
- Custom Mesa Turnip driver loading (`libadrenotools`) is packaged in the APK, but `gpu/platform/vulkan.cpp` still initializes via the system Vulkan loader (stock Adreno driver); full `VK_NO_PROTOTYPES` Turnip dispatch is planned next.
- In-game gameplay on ARM64 requires an AOT-recompiled `aot/libuoaot.so` generated from your own `eboot.bin` alongside `boot.bin` in app external storage (`Android/data/com.vwport.unicornoverlord/files/game/`).
