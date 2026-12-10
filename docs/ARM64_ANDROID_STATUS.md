# Unicorn Overlord ARM64 Linux & Android (Adreno) Port — Status Log

**Repo Worktree:** `/home/tushar/unicorn_overlord_pc_arm64` (branch `feat/arm64-android`, based on `main` @ `fb110cc`)
**Android SDK:** `/home/tushar/Downloads/Contra/port/.local/toolchains/android-sdk` (NDK `27.2.12479018`)
**libadrenotools:** `/home/tushar/Downloads/Contra/port/.local/toolchains/libadrenotools`
**Android Emulator AVD:** `contra_test_avd` (`android-34`, `x86_64`, KVM + host Vulkan)

## Checklist
- [x] **Phase 0: Investigation** — Audited `unicorn_overlord_pc_mods`, `Bloodborne-Android`, `GR2port-android`, local Android SDK/NDK/AVD, and verified x86-64 baseline tests pass.
- [x] **Phase 1: Workspace & Tracking** — Created `feat/arm64-android` worktree at `/home/tushar/unicorn_overlord_pc_arm64`, committed plan (`docs/ARM64_ANDROID_PLAN.md`) & status log (`docs/ARM64_ANDROID_STATUS.md`).
- [x] **Phase 2: Guest CPU Abstraction & ARM64 AOT Runtime** — Implemented `src/guest_cpu.h`, `src/runtime_cpu.c` (x86-64 passthrough), `cpu/guest_state.h`, `cpu/host_call_arm64.S`, `cpu/guest_cpu_aot.cpp`, `cpu/CMakeLists.txt`, `tools/recomp/uo_hooks.txt` (all 29 Gnmx hooks), and refactored `src/probe.c`, `src/runtime.c`, `src/runtime_kernel.c`, `src/runtime_thread.c`, `src/runtime_memory.c` (39-bit VA clamp on Android), and `src/native_rec.c` (ARM64 hook-slot dispatch).
- [x] **Phase 3: Vulkan Renderer & Codebase Health Fixes** — Implemented:
  - Snapdragon Adreno-only GPU guard on Android (`vendorID == 0x5143` / Adreno / Turnip / Freedreno, rejecting Mali/PowerVR while allowing Android Emulator GPUs for testing).
  - `libadrenotools` custom Turnip driver loader in `src/android_bridge.cpp`.
  - Dynamic Vulkan 1.3 device-proc dispatch (`vkCmdBeginRendering`, `vkCmdEndRendering`, `vkCmdPipelineBarrier2` with KHR fallbacks) for Android API 31 `libvulkan.so`.
  - Optional `VK_KHR_push_descriptor` with per-frame `VkDescriptorPool` fallback in `gpu/platform/presenter.cpp` (fixed real runtime failure caught on Android Emulator / stock Adreno!).
  - Software BC1/BC2/BC3/BC4/BC5/BC7 -> RGBA8 fallback decoder (`src/bc_decode.h`, `src/bc_decode.c`) when `!textureCompressionBC`.
  - Safe explicit Vulkan feature enabling in `gpu/platform/vulkan.cpp` (no blind all-features echo-back) + UMA-friendly memory selection in `src/native_vk.c`.
  - Android `VK_FORMAT_R8G8B8A8_UNORM` frame format + fullscreen SDL3 windowing + portable `__atomic_store_n` replacing NDK-unsupported `std::atomic_ref`.
- [x] **Phase 4: ARM64 Linux Build & Verification** — Added `tools/arm64/aarch64-linux-gnu.cmake`, `tools/arm64/build_arm64_linux.sh`, and native ARM64 Linux support in `build.sh` and `gpu/CMakeLists.txt`.
- [x] **Phase 5: Android App & APK Build** — Created `src/android_bridge.cpp`, `android/` Gradle project (`UnicornActivity.java`, `AndroidManifest.xml`, `build.gradle.kts`, SDL3 Java bridge), and `tools/android/build_android.sh`. Built both:
  - `out/UnicornOverlord-arm64-adreno.apk` (7.4 MB — `arm64-v8a` with `libmain.so`, `libc++_shared.so`, and all 4 `libadrenotools` hook libraries).
  - `out/UnicornOverlord-emulator-test.apk` (16 MB — `arm64-v8a` + `x86_64`).
- [x] **Phase 6: Verification & Android Emulator Testing** —
  - All 27 x86-64 C unit tests pass (including new `bc decode: ok` and `guest cpu: ok`).
  - Booted local Android Emulator (`contra_test_avd`), installed `UnicornOverlord-emulator-test.apk`, caught and fixed `VK_KHR_push_descriptor` absence, re-ran, verified Vulkan 1.3 init + `Swapchain: VSync on (Fifo)` + Dear ImGui overlay presenting 60+ frames cleanly with zero crashes, and captured live screenshot (`android_emulator_vulkan_ui.png`).

## Output Artifacts
- **Snapdragon Adreno ARM64 APK:** `/home/tushar/unicorn_overlord_pc_arm64/out/UnicornOverlord-arm64-adreno.apk`
- **Emulator Test APK (`arm64-v8a` + `x86_64`):** `/home/tushar/unicorn_overlord_pc_arm64/out/UnicornOverlord-emulator-test.apk`
- **Android Emulator Screenshot:** `/home/tushar/.gemini/antigravity-cli/brain/2a098ec5-325e-4b9f-8787-c5c8eb0bab5e/android_emulator_vulkan_ui.png`
