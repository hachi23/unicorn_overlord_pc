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

## Android pre17 transparent sprites

Pre17 skips fully transparent sprites before allocating draw records or uploading vertex data. The check requires a known vertex and fragment shader pair, source-alpha blending, valid RGBA8 UNORM color data and zero alpha at all four or six vertices. [Dragon’s Crown Pro’s draw filter](https://github.com/saulob/dragons-crown-pro-pc/blob/7c982f3451d65547827f02d80cb4a5650aac673c/gpu/shim/dcp_narrow_water_reader.h) informed the use of narrow state checks. This port uses its own shader analysis. The optional `--histogram` flag in `tools/android/frame_times.py` groups presented intervals by 60 Hz refresh duration.

On RMX3310 at 1080p with pre16 effects settings, two 12-second mounted-knights runs measured 44.1 and 48.3 FPS (p95 49.71 and 33.40 ms). The first courtyard sample measured 50.1 FPS. Consecutive samples on the repeat run measured 57.6 and 58.0 FPS. Across the first 600-frame window ending at frame 3600, the renderer skipped 854.6 transparent draws per frame. The repeat run ended at 4,721,160 KiB total RSS and 39.7 °C battery temperature. The draw reduction is confirmed. Run-to-run variation prevents claiming a consistent FPS gain or sustained 60 FPS. Visual inspection was limited to gameplay spot checks.

## Android pre16 GPU timings and courtyard check

Pre16 restores the pre14 zero-alpha output and keeps inline tone values. It folds a full clear into the next render pass when both use the same Vulkan image. A different pass, a clear of a different image, or presentation first commits the pending clear. The renderer keeps the pre14 display and effects dimensions. No profiling queries or changes to game timing ship in the APK.

A diagnostic build rotated pre15, pre14 and inline-only shaders every 150 frames on the Snapdragon 888, with Vulkan timestamps every 15 frames. The medians below include synchronization between passes and exclude the Android presenter. The columns are independent medians. They cannot be added to CPU times.

| Scene | GPU total | 1080p passes | 640×360 passes | Clears | Presentation copy | Over 16.67 ms |
|---|---:|---:|---:|---:|---:|---:|
| Mounted knights | 19.45 ms | 13.14 ms | 3.79 ms | 1.07 ms | 0.19 ms | 35/38 |
| Courtyard | 11.84 ms | 8.19 ms | 1.13 ms | 1.33 ms | 0.23 ms | 16/117 |

The courtyard GPU medians were 11.93, 11.72 and 11.69 ms respectively. The spread does not explain the whole FPS drop. In a second run, comparing every 30th frame at matching frame numbers, standalone clears went from 1.07 to 0.91 ms in the knights scene and from 1.33 to 1.15 ms in the courtyard. The runs had different clocks and animation timing.

A trial accepting one late flip during unused vblank intervals measured 47.8 FPS in the courtyard versus 47.9 FPS without it. This change was removed. After the warm trial, policy7 was limited to 1900.8 of 2841.6 MHz and policy4 to 1881.6 of 2419.2 MHz despite Android thermal status 0. Use `python3 tools/android/frame_times.py --seconds 12 --device-stats` with the game in front to record the CPU limits, GPU busy samples and temperature alongside timing. The tool rejects captures if it observes loss of focus.

The next GPU tests should prioritize transparent sprite bounds with conservative filtering margins and unchanged mask reuse with versioned inputs. Both need image comparisons against the same game state. The final presentation copy alone is too small to close the gap.

The signed pre16 APK measured 44.2 FPS (535 intervals, p95 33.47 ms) in the mounted-knights scene using the lightweight capture. Consecutive courtyard captures measured 59.3 and 56.4 FPS (717 and 682 intervals, p95 16.80 and 33.26 ms). Each window lasted about 12 seconds. Battery temperature reached 39.0 °C, thermal status was 0, and total RSS was 4,706,608 KiB. An earlier run with additional device polling measured 40.8 and 51.6 FPS respectively, then 55.3 FPS in a separate lightweight courtyard capture. A USB panel interrupted another sample, which was excluded. The best courtyard window approached pre14 but sustained recovery remains unverified.

## Android pre15 sprite rendering

The two Android sprite shaders now read the two PS8 tone values directly from the draw record at byte 272. This removes one dependent buffer read per shaded pixel. The original PS8 binding remains available to other shaders. When the blend state preserves destination RGB and alpha for a transparent source, the shaders discard zero-alpha fragments before lighting, tone mapping and blending. Other blends retain the full path.

Short 1080p mounted-knights trials on the Snapdragon 888 with **Lower resolution effects** enabled measured 44.0 FPS with inline tone values alone and 46.1 FPS with transparent fragment discard added. Sharing lighting and tone via push constants measured 41.9 FPS, or 44.0 FPS when also sharing the base texture. Those variants split batches on material changes and were dropped. Each trial sampled about 12 seconds of SurfaceFlinger presentation intervals. Animation timing, temperature and GPU clocks varied, so these differences are estimates.

The signed pre15 APK measured 42.7 FPS over 514 mounted-knights intervals in 12.04 seconds (median 16.71 ms, p95 33.52 ms). The higher trial average did not repeat. A USB dialog interrupted the first courtyard sample. After dismissal the courtyard measured 48.1 FPS over 581 intervals in 12.08 seconds (p95 33.40 ms), below pre14. Battery temperature reached 40.3 °C with thermal status 0. This comparison does not isolate temperature from rendering changes. Android meminfo reported 4,715,108 KiB total RSS during the courtyard test on a 12 GB phone. Sustained 60 FPS and physical 8 GB performance remain unverified.

## Android pre14 overdraw

The main image and display remain at native 1920×1080 by default. In the Android graphics menu, **Lower resolution effects** halves both dimensions of offscreen 1280×720 targets to 640×360. This includes masks and lighting and may soften other layers using that size. Disable it and restart to restore the original offscreen dimensions. The game still addresses these layers using its original coordinates. Display buffers are excluded.

A diagnostic build counted Vulkan occlusion samples by batch on the RMX3310. In frame 3000, batches above 20,000 samples accounted for 44.8 million samples, including 21.5 million in a mask shader on 1280×720 targets. These counts include overlapping fragments and cover several render targets. The diagnostic queries were removed from the release.

Two Android sprite shaders can skip color mapping on fully transparent pixels for the source-alpha blend state. Other blend states retain the color path. The fast path requires matching minification and magnification filters for the dependent reads. The APK includes the shaders and uses the existing game build.

Short mounted-knights captures on the Snapdragon 888 measured 42.1 FPS with the smaller offscreen layers alone and 37.9 FPS with only the first sprite shader change. Android showed a USB dialog during the combined trial, so the release measurement below is the comparison to use. Starting temperature and animation timing varied between captures.

The pre14 release captured 510 displayed intervals in 12.07 seconds during the mounted-knights scene (42.2 FPS, median 16.70 ms, p95 49.82 ms). The game retained focus through this sample. The USB panel appeared six seconds later and was dismissed before the courtyard capture. Courtyard dialogue averaged 59.7 FPS over 723 intervals in 12.10 seconds (p95 16.72 ms). Android reported thermal status 0. Total RSS sampled at 4,785,476 KiB during the knights scene. The phone has 12 GB of RAM and ran with a 7.5 GB RSS watchdog. These short runs do not establish sustained performance or compatibility with physical 8 GB hardware.

## Android pre13 native 1080p

Android defaults to native 1920×1080 with optional sharpening disabled. Explicit settings are preserved. On the 2400×1080 RMX3310, a 1920×1080 game image fits between the side bars. The direct path reads the sRGB bytes of a matching native image via a UNORM view and writes those bytes to the display attachment. Touch controls render in the same pass. Enabling sharpening, another upscaler, or a frame dump can select the intermediate path.

The Snapdragon 888 baseline with native resolution and sharpening averaged 36.0 FPS in a 12-second mounted-knights capture. Direct presentation with sharpening disabled reached 38.4 FPS. In the corresponding 600-frame windows the renderer averaged 4,675 and 4,637 draws, and GPU waits averaged 7.34 and 4.22 ms. The trials started at different temperatures. One scene pass alone took around 9–13 ms in a later GPU trace.

The Android blur shader uses weighted sample positions for the interior of the two known dense, linear-filtered kernels. This approximates the original blur, with 25 horizontal and 13 vertical taps. It retains the original edge handling and falls back for other sizes and spacing. Median combined GPU time for these two passes was 11.46 ms before grouping and 8.75 ms after grouping across 11 paired observations per run at intro frames 240 through 840. These observations cover the intro only.

The final pre13 APK measured 38.0 FPS over 458 display intervals in 12.04 seconds during the mounted-knights sequence (p95 49.98 ms). Courtyard dialogue averaged 59.3 FPS over 718 intervals in 12.11 seconds (p95 16.74 ms). Android reported thermal status 0 and a battery temperature of 40.4 °C at the end. Total RSS during the knights scene sampled at 4,806,056 KiB including graphics. This 12 GB device had a temporary 7.5 GB RSS watchdog. The measurements do not verify sustained 60 FPS or operation on 8 GB hardware.

## Android pre12 performance experiments

On Android the default 16:9 render area is 1280×720. The guest still uses 1920×1080 coordinates. The Vulkan renderer scales screen attachments, viewports, scissors and readback coordinates while retaining the original texture and UI coordinate systems. Explicit native and 900p settings remain available. Android also offers 960×540 in the resolution menu.

The recorder reuses bounded command storage, counts work per list, and borrows live guest registers during AOT graphics calls. Consecutive matching sprite draws share one index upload. The Android presenter can draw the game and touch overlay into the same swapchain attachment when upscaling to a matching RGBA8 surface. Frame dumps and optional upscalers keep the intermediate image path.

On the Snapdragon 888 test phone, a 600-frame prologue window at 720p took 15.193 seconds (39.5 FPS, 4,606 draws per frame). A repeat took 14.555 seconds (41.2 FPS, 6,531 draws per frame). With the combined display pass the window took 15.378 seconds (39.0 FPS, 5,677 draws per frame). Draw counts, animation phase and starting temperature differed. These measurements do not establish a speedup for the combined pass. A separate sample during the combined pass reported 4,619,548 KiB total RSS including graphics. The target is sustained 60 FPS on Snapdragon 8 Gen 2 with 8 GB of RAM. It remains unverified.

Profiling then isolated 16–18 ms after queue presentation in several 120-frame windows. On Android a suboptimal presentation now retains the swapchain while the window size and vsync setting remain unchanged. Resize, out-of-date and lost surfaces still follow the recovery paths. On the same device at 720p a continuous SurfaceFlinger capture during the mounted-knights sequence covered 631 intervals over 12.01 seconds (52.6 FPS, median 16.66 ms, p95 33.34 ms). The courtyard dialogue covered 495 intervals in 10.15 seconds (48.8 FPS, p95 33.37 ms). The previous and revised captures cover different animation phases.

Run `python3 tools/android/frame_times.py --seconds 12` during a repeatable scene with one authorized phone connected. This reads actual display timestamps, removes overlapping samples and fails if it loses the previous sample. A short 60 FPS sample during the intro does not establish sustained gameplay performance.

## Android pre11 sprite instancing

The Android renderer combines consecutive indexed draws inside an existing state batch when the primitive, index width, count and index bytes match. It compares at most 64 indices. Each instance still reads its own draw record and vertex streams. A state change or gap in record numbers ends the batch.

The same Snapdragon 888 phone ran the mounted-knights sequence twice with temporary timing instrumentation at the existing resolution. Each sample covers the first eight 60-frame windows after loading. Animation phases and draw counts differed slightly.

| Metric | Pre10 | Instancing trial |
| --- | ---: | ---: |
| Renderer frame interval | 38.79 ms | 29.64 ms |
| Renderer throughput | 25.8 FPS | 33.7 FPS |
| Mean logical draws per frame | 5,083 | 4,951 |
| Command replay recording | 2.39 ms | 2.61 ms |
| Queue submission through snapshot publication | 10.02 ms | 3.50 ms |

In one heavy window, 7,448 logical draws became 459 indirect commands per frame. SurfaceFlinger samples measured 32.9 and 37.0 FPS during the trial. Thermal status reached severe after the scene. These short runs do not measure sustained performance. The installed build removes profiling and explicitly flushes on a record gap. The next targets are the remaining 1080p composition work and redundant per-instance index uploads.

## Android pre10 performance measurements

Tested on the same Snapdragon 888 and Turnip configuration as pre9. Run `python3 tools/android/frame_times.py` while the game is visible to sample recent SurfaceFlinger presentation intervals. The windows below cover about 125 intervals each. They include different animation phases and do not establish sustained throughput.

| Scene | Pre10 FPS | Frame time p95 |
| --- | ---: | ---: |
| Flash warning | 57.7–58.7 | — |
| Title menu | 41.5 | — |
| Mounted knights in rain | 22.4–27.1 | 50 ms |
| Courtyard | 32.2–37.5 | 34–50 ms |

On the warning screen the original two 960×540 blur passes cost roughly 64 ms combined by Vulkan timestamps. The loop version took 29 ms with all 127 samples. The 49-sample trial took 11.4 ms. The release checks each kernel and uses 49 taps only when the omitted weight is below 1/4096 of the total. The shader normalizes the remaining valid samples. Set `VW_NATIVE_ORIGINAL_BLUR=1` before renderer initialization to compare with the translated shader. Native-size sharpening now skips the EASU upscale pass, saving a 15.82 MiB RGBA16F intermediate at 1080p. Both changes can slightly alter pixels.

The mounted-knights sequence was the next profiling target. Its 600-frame window averaged 6,150 draws, 2.33 ms recording and 13.71 ms replay including submission. GPU busy samples were around 97%. Measure GPU duration by render pass and overdraw before reducing draw count. CPU replay and GPU times overlap. The courtyard sample averaged 3,379 draws and 7.65 ms replay across a window including the transition.

## Android pre9 device testing

On a Realme RMX3310 with Android 14, Snapdragon 888 and Adreno 660, the system driver did not expose Vulkan 1.3. Use **GPU driver → Import Turnip** in the launcher. Mesa Turnip 26.0.0 R7 exposed Vulkan 1.3.335 on this phone. The launcher stores the imported library in app-private files. Reimport a driver previously installed in external storage.

For audio, build Android SDL3 with `-DSDL_AUDIO=ON` and point `VW_SDL3_ARM64` at its CMake package. Check the startup log for `Runtime: audio backend AAudio`. SDL3 builds with audio disabled use a silent timer.

The launcher builds the ARM64 library in private storage. The compiler receives the game executable and module directory separately to avoid generating metadata specific to a different runtime. The library exports the hook and function tables used by the port. The 01.04 English V2 package pair passed verification, and touch input started New Game and reached the prologue. The courtyard ran at roughly 24–29 FPS. Android reported severe thermal throttling during the run. A sample from `dumpsys meminfo` showed 5.04 GB RSS including graphics. The temporary ADB monitor sampled process RSS once per second with a 7.5 GB stop threshold. It did not enforce a kernel memory limit. This device has 12 GB RAM. Measurements here cannot establish compatibility with a physical 8 GB phone.

The Android presenter recreates a lost Vulkan surface using the current SDL native window. Two Home and resume cycles during startup kept the same game process and continued presenting frames.
