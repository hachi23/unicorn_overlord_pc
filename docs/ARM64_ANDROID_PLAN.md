# Unicorn Overlord ARM64 Linux & Android (Snapdragon Adreno) Port Plan

## 1. Investigation Summary & Architectural Cues
Unicorn Overlord PC (`vwport`, `unicorn_overlord_pc_mods` @ `v1.7.0`, commit `fb110cc`) shares its exact runtime lineage (`probe.c`, `runtime_*.c`, `gpu/`, `scripts/`) with **Bloodborne-Android** (`ducvd89/Bloodborne-Android`) and uses a native Vulkan renderer (`src/native_rec.c`, `src/native_vk.c`, `src/native_shader_spirv.c`, `gpu/platform/`).

Taking cues from **Bloodborne-Android**, **GR2port-android**, and PS4 ARM64 recompilation projects:
1. **CPU Execution on ARM64 (`src/guest_cpu.h` + `cpu/`):**
   - On x86-64 PC, `probe.c` executes the PS4 x86-64 `eboot.bin` directly (`GUEST_CPU_NATIVE`).
   - On ARM64 (both **ARM64 Linux** and **Android `arm64-v8a`**), x86-64 guest code cannot execute natively; instead, we adopt the exact `Bloodborne-Android` AOT native-CPU boundary (`src/guest_cpu.h`, `cpu/guest_state.h`, `cpu/guest_cpu_aot.cpp`, `cpu/guest_cpu_native.cpp`, `cpu/host_call_arm64.S`) which loads the ahead-of-time recompiled `libuoaot.so` (produced from the user's own `eboot.bin`), dispatches units natively on AArch64, bridges SysV x86-64 <-> AAPCS64 host calls, and exposes `guest_cpu_hook_slot` for the 29 Gnmx renderer hooks without runtime code patching.
2. **Snapdragon Adreno-Only GPU Support on Android (`libadrenotools` + Turnip + Vulkan Fixes):**
   - Integrate `libadrenotools` (available locally at `/home/tushar/Downloads/Contra/port/.local/toolchains/libadrenotools`) to load custom Mesa Turnip Vulkan drivers on Snapdragon Adreno 6xx/7xx/8xx devices.
   - Enforce Snapdragon/Adreno GPU validation on Android (`vendorID == 0x5143` or Adreno/Turnip device name), rejecting unsupported GPUs (Mali/PowerVR) with a clear diagnostic message while allowing Android Emulator GPUs (`SwiftShader`/`ANGLE`/`Lavapipe`) when emulator mode or `VW_ANDROID_ALLOW_EMULATOR=1` is active for PC testing.
3. **Vulkan Renderer & Platform Fixes:**
   - **Dynamic Vulkan function loading** via `PFN_vkGetInstanceProcAddr` / `vkGetDeviceProcAddr` so custom Adreno Turnip drivers work seamlessly (bypassing SDL's system Vulkan loader when Turnip is active, using `vkCreateAndroidSurfaceKHR` + `ANativeWindow*`).
   - **Software BC1/BC2/BC3/BC4/BC5/BC7 -> RGBA8 fallback** in `src/native_vk.c` when `textureCompressionBC` is unavailable (stock Adreno drivers & Android Emulator).
   - **Explicit Vulkan feature enabling** in `gpu/platform/vulkan.cpp` (only enable features `vwport` actually needs instead of blindly echoing all `VkPhysicalDeviceFeatures2` back to `vkCreateDevice`, avoiding Adreno/Turnip slow paths and validation errors).
   - **UMA memory selection** in `src/native_vk.c` (handle Adreno unified `DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT | HOST_CACHED` heaps cleanly).
   - **Android swapchain & format hygiene** in `gpu/platform/presenter.cpp` (support `VK_FORMAT_R8G8B8A8_UNORM` frame image when `B8G8R8A8_UNORM` isn't optimal/supported, handle `VK_SUBOPTIMAL_KHR` / `VK_ERROR_OUT_OF_DATE_KHR` cleanly on Android lifecycle events).
   - **39-bit VA clamp** in `src/runtime_memory.c` (Android ARM64 kernels often cap VA space at 512 GiB; clamp `USER_MAX` dynamically below 448 GiB on 39-bit VA).
   - **Bionic / Android / ARM64 C/C++ fixes:** remove `#error x86-64`, abstract `ABI`, `rdtsc`, `arch_prctl(ARCH_SET_GS)`, `ucontext_t`, `backtrace()`, and disable `-ftls-model=initial-exec` on Android (`dlopen`-ed `libmain.so`).

---

## 2. Execution Phases

### Phase 1: Workspace Setup & Persistent Tracking
- Create dedicated git worktree `/home/tushar/unicorn_overlord_pc_arm64` on branch `feat/arm64-android` (from `main`).
- Commit plan (`docs/ARM64_ANDROID_PLAN.md`) and status log (`docs/ARM64_ANDROID_STATUS.md`) in the repo and mirror in artifacts.

### Phase 2: Guest CPU Abstraction & ARM64 AOT Runtime (`src/guest_cpu.h`, `src/runtime_cpu.c`, `cpu/`)
- Introduce `src/guest_cpu.h` and x86-64 passthrough `src/runtime_cpu.c` (`GUEST_CPU_NATIVE`).
- Implement ARM64 AOT runtime `cpu/` (`guest_state.h`, `guest_cpu_aot.cpp`, `guest_cpu_native.cpp`, `host_call_arm64.S`, `CMakeLists.txt`).
- Refactor `src/probe.c`, `src/runtime.h`, `src/runtime_kernel.c`, `src/runtime_thread.c`, `src/runtime_memory.c`, and `src/native_rec.c` to use `guest_cpu_*` cleanly on both x86-64 and ARM64.
- Guard x86-64-only inline trampoline mod headers under `GUEST_CPU_NATIVE` while preserving data patches on ARM64.
- Add `tools/recomp/uo_hooks.txt` & `tools/recomp/README.md` documenting all 29 Gnmx hook slots for CUSA36381 v01.04 & HK v01.05.

### Phase 3: Vulkan Renderer Fixes (Adreno / Android / Codebase Health)
- Implement dynamic Vulkan dispatch + Adreno-only guard + `libadrenotools` Turnip loader hook in `gpu/platform/vulkan.cpp` and `gpu/platform/vk_dispatch.h`.
- Replace blind all-features enable in `gpu/platform/vulkan.cpp` with explicit required + optional features.
- Add BC1/BC2/BC3/BC4/BC5/BC7 software decoder fallback in `src/native_vk.c` when `!textureCompressionBC`, plus UMA-friendly memory type selection and allocation safety improvements.
- Fix `gpu/platform/presenter.cpp` (`R8G8B8A8_UNORM` frame format compatibility, Android `preTransform`/`compositeAlpha`, swapchain recreation resilience) and `gpu/platform/window.cpp` (Android fullscreen/lifecycle/touch events).
- Add unit tests: `tests/test_bc_decode.c` (BC1-BC7 software decoder verification) and `tests/test_guest_cpu.c`.

### Phase 4: ARM64 Linux Build System & Cross-Compilation
- Update `gpu/CMakeLists.txt` and `build.sh` for clean cross-compilation (no host `pkg-config` pollution, optional `VW_ANDROID`, `VW_ARM64`, disable `-ftls-model=initial-exec` on Android, fix `NDEBUG`/warning hygiene).
- Add `tools/arm64/build_arm64_linux.sh` and `tools/arm64/aarch64-linux-gnu.cmake` to build ARM64 Linux `vwport`, `libvwgpu.so`, and `libvwcpu.so`.
- Verify ARM64 Linux build compiles cleanly with zero errors/warnings and inspect ELF binaries/symbols.

### Phase 5: Android App (`android/`), JNI Bridge & Adreno Packaging
- Implement `src/android_bridge.cpp` (logcat bridge, storage paths, `libadrenotools` Turnip driver loader, `ANativeWindow` surface helper, touch gamepad bridge).
- Create Android Gradle project in `android/` (SDL3 `UnicornActivity`, `AndroidManifest.xml`, `build.gradle.kts`, on-screen touch controls / virtual gamepad, Turnip driver selection, native CMake integration for `arm64-v8a` + `x86_64`).
- Add `tools/android/build_android.sh` to build dependencies (SDL3, FFmpeg or minimal stub/build, libadrenotools, `libvwcpu.so`, `libvwgpu.so`, `libmain.so`) and assemble the APK.

### Phase 6: Verification & Android Emulator Testing
- Run full x86-64 unit test suite (`bash build.sh --test`) + new tests (`test_bc_decode`, `test_guest_cpu`).
- Verify `spirv-val` on translated shaders (if eboot is available locally).
- Build ARM64 Linux binaries and verify ELF/symbols.
- Build Android APK (`arm64-v8a` for Snapdragon Adreno + `x86_64` for local Android Emulator).
- Boot local Android Emulator (`contra_test_avd`), install APK via `adb`, launch `UnicornActivity`, capture `adb logcat` and screenshot (`adb exec-out screencap -p`), debug any runtime/Vulkan/JNI issues until clean boot & rendering are verified!
