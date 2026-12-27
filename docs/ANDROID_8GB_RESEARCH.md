# Targeting 60 FPS on Snapdragon 8 Gen 2 with 8 GB RAM

**Unicorn Overlord · ARM64 Adreno · December 12, 2026**
Reviewed [pre5, commit 79e4d35](https://github.com/hachi23/unicorn_overlord_pc/tree/79e4d359d21362683f69740be4fac8b06f7ea804). This is a development plan. The tests here exercise host code and the packaged compiler's advertised options. There are no physical phone measurements, emulator runs or claims of measured battery or temperature savings.

## Recommendation

Target **60 FPS during normal gameplay**. Maximize time at 60 over long sessions while allowing temporary thermal reductions. Keep operating system protections active. Record when the game slows, why and how quickly it returns to 60. A thermal reduction alone does not fail a trial. A persistent low frame rate on a cool device needs investigation.

Start with VSync on, Anime4K, FSR 1 and sharpening off. Compare native 1080p against verified 900p and 720p at the same 60 FPS target. Choose the highest readable resolution that sustains good pacing without frequent thermal drops. Measure pre5 unchanged as the control.

The first three decisions should come from a trace.

| If this happens | Change first | Evidence of improvement |
|---|---|---|
| Cool phone misses 16.67 ms and lower resolution barely helps | Profile game thread, AOT dispatch, synchronization, texture decode and shader creation | Shorter CPU critical path and fewer missed frames |
| Lower resolution restores 60 FPS or delays thermal events | Measure equal-size sharpening, the final blit and bandwidth | Lower GPU time and energy per frame |
| Hitches coincide with software texture uploads | Profile by format, compact BC4/5, reduce repeated decoding | Lower upload bytes and p99 stalls without extra reloads |
| Available memory falls as maps change | Separate guest, textures, transient allocations and stale targets | Memory stabilizes on repeat visits instead of climbing |
| Heat builds before gameplay | Limit compiler jobs, throttle setup redraws and defer optional pipeline work | Lower peak pressure and fewer thermal events across install, compile and first battle |

8 GB is shared by Android, other processes, the CPU and the integrated GPU. A fixed RAM label does not predict cooling, memory bandwidth, Vulkan features or a reliable application allocation limit. Qualify each device and driver combination separately. [Android memory overview](https://developer.android.com/topic/performance/memory-management) and [Khronos memory budget specification](https://docs.vulkan.org/refpages/latest/refpages/source/VK_EXT_memory_budget.html).

## 1. What the port actually does

### Equal-size sharpening is the fastest experiment

I compiled a small probe against the real defaults and sizing functions in [vw_settings.h](../gpu/platform/vw_settings.h) and [vw_graphics.h](../gpu/platform/vw_graphics.h). On a simulated 2400×1080 surface, Fit produces a 1920×1080 game rectangle. With a 1080p source, the default RCAS sharpening flag activates the compute path even with FSR 1 off. [Fsr::Render](../gpu/platform/presenter.cpp#L401-L445) dispatches EASU, the upscaling filter, before RCAS, the sharpening filter. The [shader](../gpu/platform/shaders/fsr.comp) writes RGBA16F images.

| Surface | Source | FSR 1 | Sharpen | Compute path | Logical scratch size |
|---|---|---|---|---|---|
| 2400×1080 | 1080p | Off | On | EASU + RCAS | 31.64 MiB |
| 2400×1080 | 1080p | Off | Off | Bypass | 0 |
| 2400×1080 | 720p | Off | On | Bypass | 0 |
| 2400×1080 | 720p | On | On | EASU + RCAS | 31.64 MiB |
| 2560×1440 | 1080p | Off | On | Bypass | 0 |

The probe tests the branch. The dispatch count follows from source inspection. Two images × 1920 × 1080 × 8 bytes = 31.64 MiB before allocation padding. The two output writes alone represent about 1,898 MiB/s at 60 FPS. This is logical shader output, not measured external DRAM traffic. Cache, compression, tiling and actual dimensions matter.

**Experiment A.** Turn sharpening off in the 60 FPS preset. Independently test direct RCAS sampling of the original 1:1 image when sharpening is requested. That would eliminate one intermediate image and one dispatch. Compare alpha, sRGB and linear conversion, edges, portraits, fine fonts and odd extents before enabling it. The existing EASU pass can change pixels even at 1:1.

**Experiment B.** Preserve the [published display snapshot](../src/native_vk.c#L1652-L1770) that decouples game rendering and presentation. Investigate drawing the final presentation shader straight into the acquired swapchain color attachment to avoid the [extra frame image and blit](../gpu/platform/presenter.cpp#L903-L975). Preserve letterboxing, overlay composition, format conversion, screenshots, menu redraw without a new game frame and surface recreation. Retain the current route as fallback. Measure actual passes and bandwidth on Adreno. [Khronos explains attachment loads and stores on mobile](https://docs.vulkan.org/samples/latest/samples/performance/render_passes/README.html).

### Measure gameplay cadence and verify thermal fallback

The [recorder](../src/native_rec.c#L530-L575) joins lists and calls native_render_frame on flip. [VideoOut](../gpu/platform/video_out.cpp#L164-L250) independently controls the flip queue and emulated vblank. Waiting for released display labels may already slow the producer. The code alone cannot tell us how much. The current overlay counts presentation activity, which can include menu redraws. Its FPS figure cannot answer this question.

1. Add monotonically increasing IDs and timestamps at recorder flip, native submission, queued flip, present request and completion where observable. Count repeated images separately. Sample queue depth, label waits, draw count and CPU work per second.
2. At 60 FPS the frame interval is 16.67 ms. Measure CPU critical path, GPU timestamps and queue depth independently because CPU and GPU work can overlap. During a thermal reduction verify that native submissions also slow. If the queue grows, test bounded frame credits without holding guest or renderer locks. Preserve guest timing, readbacks and audio.
3. Prefer 60 FPS on a 60 or 120 Hz display. For thermal relief trial 40 on 120 Hz, 45 on 90 Hz or 30 on 60 Hz. Choose a cadence compatible with the actual display mode. Keep FIFO for the baseline.
4. Compare the existing scheduler with [Android Frame Pacing](https://developer.android.com/games/sdk/frame-pacing) in a separate experiment. Let one mechanism own final presentation timing. Preserve the emulated vblank contract. Check Vulkan extension negotiation, custom Turnip dispatch and recreated windows. Avoid stacking another independent sleep or queue limiter. [Android frame-rate API](https://developer.android.com/media/optimize/performance/frame-rate).

### Verify the ARM64 resolution path before advertising dynamic scaling

[probe.c](../src/probe.c#L506-L584) recognizes 720p and 900p, selects the Pro rendering path and rewrites immediate values in the loaded game image. The ARM64 port executes ahead-of-time compiled code. An updated guest instruction does not prove an already compiled constant changed. There may also be runtime size inputs. This is an open compatibility question.

Compare requested size, actual display target from native_present_image, presenter input, surface size and a cropped screenshot for both 01.04 and HK 1.05. Check the battle map, UI clipping, save thumbnails and text. If constants are baked in, introduce a validated AOT variant or a runtime size hook at the render-target creation boundary. Keep resolution a restart setting until this works. Recreating targets under heat can introduce allocation spikes and queue drains.

| 16:9 game image | Pixels per frame | Relative to 1080p | At 60 FPS |
|---|---:|---:|---:|
| 1920×1080 | 2,073,600 | 100% | 124.42 million pixels/s |
| 1600×900 | 1,440,000 | 69.4% | 86.40 million pixels/s |
| 1280×720 | 921,600 | 44.4% | 55.30 million pixels/s |

These ratios apply to resolution-dependent work. CPU simulation, texture storage, fixed passes and the display compositor can remain unchanged. A 720p game upscaled with two full-resolution compute passes may lose much of its advantage.

## 2. Keep setup from heating the phone before play

The installer, compiler and game are distinct workloads. Record a separate peak for each and also test them back to back.

- **PKG import.** The [reader](../gpu/pkg/importer.cpp) already streams local descriptors, skips replaced archives and stages the result. Keep that. Add storage estimates including build scratch space, an explicit cancel option, cooperative pauses between blocks and a visible retry path. The existing callback reports whole percentages, so it may be too slow to serve as the only thermal check. Preserve the active install and saves. Do not assume free space for a second full installation.
- **Builder.** [Setup](../src/android_bridge.cpp#L233-L311) requests four jobs. [The worker launch](../src/android_builder.cpp#L101-L123) specifies 64 shards, O1, resume, cleanup after success and --no-nice. The packaged worker's help reports a default memory fraction of 0.6 and a planner that may reduce concurrency. Four is a request. Log the actual worker count, peak of the full process tree and the separate linker peak.
- **Experiment.** Compare pre5 with two jobs at the existing fraction, then with two jobs at 0.4, then one job. Separately test restoring the worker's normal lower priority. Change one variable at a time. Lower concurrency can lengthen the build, so compare total charge used, duration and peak thermal status. At severe pressure request a resumable pause, wait for worker exit and verify shard reuse. Keep the same shard plan when resuming unless compatibility is proven.
- **Setup graphics.** The setup loop presents then delays 16 ms and refreshes build status every 30 iterations. Move progress to a monotonic timer. Try 2 updates/s for static progress, immediate input redraw and 15–30 FPS during interaction. First measure actual presents. An even better candidate is a lightweight Android build screen that avoids starting the game renderer until it is needed.
- **Correctness.** [The Java activity](../android/app/src/main/java/com/vwport/unicornoverlord/UnicornActivity.java) copies builder assets asynchronously and skips existing nonempty files. Gate Build on a verified versioned bundle and atomic replacement. [Setup checks file existence](../src/android_bridge.cpp#L390-L405), while [the loader checks the ABI later](../cpu/guest_cpu_aot.cpp#L402-L428). Validate game identity, tool version, ABI, hashes and loadability before declaring success. Test app-specific external storage on actual phones. Keep generated executable artifacts in trusted app storage and retain a rebuild path. [Android guidance on dynamically loaded code](https://developer.android.com/privacy-and-security/risks/dynamic-code-loading).
- **Recovery.** Refresh immediately on build success, failure and cancellation. Offer Play, Resume, Retry or export diagnostics. Verify interrupted builds never replace the last known-good output. Test installer process death, low storage, backgrounding and the transition from installation to compilation.

## 3. Treat thermal pressure and memory pressure separately

Use a single policy owner. Java owns lifecycle, system callbacks and device capabilities. Publish a small immutable snapshot to the renderer and build controller. Because the installer uses a separate process, initialize monitoring there too and release listeners when inactive. Never perform Vulkan destruction in a Java callback. Keep user preferences separate from temporary limits.

### Suggested thermal policy for an experiment

Use PowerManager thermal status notifications plus a 10-second forecast sampled every 10 seconds in the foreground. A headroom value approaching 1.0 means approaching the severe threshold. It is not a temperature. Use OEM thresholds on API 35+ when present. With NaN or missing sensors, fall back to status, frame measurements and the conservative preset. Never promote quality because telemetry disappeared. [Android Thermal API](https://developer.android.com/games/optimize/adpf/thermal) and [PowerManager reference](https://developer.android.com/reference/android/os/PowerManager).

| Signal | Gameplay action | Installation or build |
|---|---|---|
| Cool and stable | Target 60 FPS at the selected quality | Use measured job budget |
| Light or rising forecast | Stop optional pipeline warm-up. Disable expensive enhancement passes first | Reduce progress redraws and defer optional work |
| Moderate, or two consecutive high forecasts | Remove optional effects. Temporarily reduce FPS if heat persists. Log the thermal signal and new cap | Use one job at the next safe boundary or checkpoint if necessary |
| Severe | Pause at a safe game boundary, show a low-work cooldown screen and keep save access where safe | Pause extraction or checkpoint compilation. Keep current data intact |
| Critical or worse | Stop heavy work immediately, avoid starting new saves or compilation and respect Android's lifecycle | Remain stopped until recovery |

For unsupported OEM thresholds, trial 0.85 as a forecast warning only. Start recovery after 60 seconds below the trigger, with a lower recovery threshold such as 0.70 and no elevated status. Restore one step at a time, prioritizing a return to 60 before optional effects. If signals worsen, back off again. These numbers are experimental policy, not hardware safety thresholds. Explicit severe status takes precedence immediately. Never modify OS thermal controls. At 30 FPS with effects already off, a cooldown pause must remain available.

Use [Game Mode](https://developer.android.com/games/optimize/adpf/gamemode/gamemode-api) battery preference to lower the ceiling. Later test [performance hint sessions](https://developer.android.com/reference/android/os/PerformanceHintManager.Session) on the actual sustained CPU work threads. Report work durations per cycle, excluding deliberate pacing sleeps. Recreate sessions after thread changes. Try power-efficiency preference on API 35+. Retain the baseline when hints are unsupported. Avoid fixed CPU affinity and forced high clocks.

### Memory accounting and reclaim order

[Guest memory](../src/runtime_memory.c#L25-L43) starts with a 5,056 MiB direct pool plus a 1,024 MiB flexible address span. The [Android mapping](../src/runtime_memory.c#L258-L282) uses a shared memfd, sparse mapping and aliases. A 6,080 MiB virtual span cannot be treated as 6,080 MiB of physical RAM. Preserve guest addresses and allocation semantics. Measure touched pages, discard failures and reuse. The hole-punch return value is currently ignored. Check it and test zero-on-reuse. Avoid touching an entire sparse pool to clear it.

| Known pre5 resources | Size or policy | Action |
|---|---|---|
| [Two frame slots](../src/native_vk.c#L2038-L2050) | Each starts with 4+8+2+8 MiB for constants, vertices, indices and uploads. Together 44 MiB | Keep the small defaults. Log high water marks, spill bytes and growth events |
| [Draw records](../src/native_abi.h) and indirect commands | 2 × 16,384 × (544 + 20) bytes = 17.625 MiB | The fixed initial rings above plus these total 61.625 MiB of requested storage. They exclude padding and all image allocations |
| [Upload buffers](../src/native_vk.c#L457-L474) | Up to 64 MiB per slot plus overflow staging | Sum outstanding staging and ring bytes. Prevent optional work from causing another overflow during pressure |
| [Texture cache](../src/native_vk.c#L962-L972) | 512 MiB soft threshold. At most four eligible evictions every eight rendered frames after sufficient inactivity | Track budget overruns and reuse. Test 384 MiB under pressure only, with time-based aging and a reload guard |
| [Presenter](../gpu/platform/presenter.cpp#L787-L818) | Surface, scratch images, last frame and snapshots are separate from texture bytes | Track actual Vulkan allocation sizes, including images awaiting retirement |
| Pipelines and shaders | Driver-dependent resident cost, persisted cache and warm-up thread | Measure cache hit rate, build time and first-use stutters. Pause speculative work during heat or high pressure |

At 60 rendered FPS the 240-frame idle window is about 4 seconds. At 30 it doubles to 8 seconds and the maximum eviction rate halves. Changing the FPS cap can therefore change memory behavior. Use wall time for coldness while retaining completed-fence checks for safety.

1. Sample ActivityManager.MemoryInfo available memory, threshold and lowMemory. Track PSS and swap at longer intervals, plus separate installer and worker peaks. Inspect [historical exit reasons](https://developer.android.com/reference/android/app/ApplicationExitInfo) on the next launch. Record unknown reasons as unknown.
2. Reuse [Vulkan memory budget support](../gpu/platform/vulkan.cpp#L357-L368). Retain per-heap values when possible, flag unsupported or zero budgets, and track application allocations separately. Process PSS and device-local heap usage may overlap on Adreno. Do not add them into one phone RAM total.
3. Defer optional compilation, then release unused enhancement targets, completed staging and idle overflow buffers. Evict superseded textures before cold ones. Preserve active images, frame references and presentation snapshots. Reduce admission of new optional assets before cutting the live working set.
4. A/B test lower texture thresholds against bytes decoded again per second, missed frames and energy. If reloads rise, relax eviction and address representation instead. Never assume freeing cache always lowers heat.
5. SDL already forwards trim notifications. Add explicit app-level handling for visibility and safe renderer reclamation. On Android 14+ several foreground trim levels no longer arrive. Handle UI hidden and background separately and sample pressure while visible. Test multi-window, lock screen and resume. [ComponentCallbacks2](https://developer.android.com/reference/android/content/ComponentCallbacks2) and [Android game LMK guidance](https://developer.android.com/games/optimize/vitals/lmk).

### Texture fallback experiment

The [Vulkan path](../src/native_vk.c#L750-L761) tests textureCompressionBC. With the capability absent it [decodes directly into staging](../src/native_vk.c#L863-L900). This already avoids an extra full-image CPU copy. Find out which formats dominate before changing representation. Log each format's uploads, resident bytes, decoded pixels, CPU time and repeat uploads per scene. Compare system and compatible Turnip drivers independently.

| 2048² single mip | Compressed payload | Current fallback | Median CPU decode on host |
|---|---:|---:|---:|
| BC1 | 2 MiB | 16 MiB | 6.65 ms |
| BC3 | 4 MiB | 16 MiB | 11.42 ms |
| BC4 | 2 MiB | 16 MiB | 10.21 ms |
| BC5 | 4 MiB | 16 MiB | 13.86 ms |
| BC7 mode 6 | 4 MiB | 16 MiB | 32.29 ms |

I ran the existing C decoder with synthetic deterministic tiled input on an AMD Ryzen 5 2500U, GCC 16.2.1, O3, one thread, two warmups and 15 timed iterations per format. These are relative host costs for one image, not Snapdragon timings, game texture frequencies or a measured FPS effect. The BC7 fixture covers one mode. Raw samples and sources are in the accompanying research kit.

- **BC4 and BC5.** [The decoder](../src/bc_decode.c#L80-L95) fills unused channels with zeros and alpha with one. Test R8 and RG8 UNORM outputs wherever format support, filtering, color semantics and component mapping permit. That changes a 2048² destination from 16 to 4 or 8 MiB. Update both staging stride and image format. Compare sampled output for every guest swizzle, odd dimensions and tiled layouts. Savings depend on the real texture mix.
- **BC7.** If it dominates, first prevent repeat decodes during map transitions. Compare a bounded ARM NEON implementation with the scalar reference across all modes. Only test compute decoding if GPU bandwidth and timing leave room. Live ASTC transcoding adds work and image-quality risk.
- **Invalidation.** The 64 MiB scan limit in textures_check covers sparse hash samples across spans. It does not read 64 MiB of texture payload each frame. Measure time and stale-image incidents before changing it. Preserve title transitions, portraits and dynamic UI correctness.
- **Driver selection.** Check [all required features](../src/native_vk.c#L80-L128), including descriptor limits, before launch. Present a readable reason on failure, offer system-driver recovery and record the exact driver version. Keep conservative fallback behavior if changing the driver breaks rendering. Separate cache identity by driver pipeline cache UUID, game and converter version.

## 4. Lessons from shipping games and community Android ports

| Project and evidence | What transfers to this port |
|---|---|
| [Bloodborne Android](https://github.com/ducvd89/Bloodborne-Android) documents 1–4 memory-aware compiler jobs, resumable builds, output validation and preparing recently used pipelines first | Closest example for the same builder family. Use its workflow, measure Unicorn's own worker peaks and avoid adopting another game's RAM requirements. Pre5 already has caching and a warm-up thread. Prioritize the first battle and menus instead of compiling the full list immediately |
| [ProtoDroid](https://github.com/Nazatric/ProtoDroid) documents a 30 FPS engine limit, FIFO, ADPF, persistent state caching, battery controls and a driver selector | Offer an engine-aware cap, driver recovery and a battery preset. Its D3D9/DXVK renderer differs from this native Vulkan renderer. Its performance numbers would not transfer |
| [Ship of Harkinian Android](https://github.com/Waterdish/Shipwright-Android) documents first-launch extraction and a controller-accessible enhancement menu | After successful setup, default to Continue. Keep reinstall, controller mapping, diagnostics and save backup accessible without repeating import |
| [Netmarble's Kingsroad case study](https://developer.android.com/stories/games/netmarble-got-adpf) reports testing graphics settings before selecting resolution and adaptive frame rate, with gradual recovery | Apply the experiment design. Remove optional effects first and use thermal caps when needed. Gate game resolution changes on ARM64 verification. Do not project their thermal gains onto this game |

### Additional improvements after stability

- A safe-launch screen with last working driver, actual render size, package version, build status, free storage and last exit reason. Add a one-tap reset for settings and pipeline caches that preserves saves and game data.
- A save export and restore flow before installer replacement or signing changes. Verify a round trip on a second install. Keep diagnostic exports opt-in and remove local file paths, title assets and save data.
- Battery and performance presets with separate user ceilings. Add a touch-layout editor with opacity, safe areas and controller auto-hide. Keep menus reachable while a physical controller is connected.
- Test the same late-game save, large battle, zoom/pan, world map, dialogue, videos and save thumbnails on each driver. The [renderer notes](dev/NATIVE_RENDERER.md) identify gaps beyond early chapters. Recheck older limitations against pre5 code.
- Defer frame generation, high-resolution filters, large decoded caches and forced clock changes. None should displace the 60 FPS gameplay target.

## 5. Physical-device validation and release gates

**Instrumentation first.** [The non-Windows performance sampler](../gpu/platform/vw_perf_stats.cpp#L122-L135) currently populates the GPU name. The overlay separately supplies FPS, frame time and image size. Extend it with a bounded in-memory history and opt-in CSV export at 1 Hz. Use actual per-frame samples to calculate percentiles. Keep timestamps for screen visibility, phase, pressure, policy transitions, real resolution, refresh and driver. Distinguish render replay CPU time, fence wait and GPU time. The existing 600-frame renderer log reports averages, and waiting for a fence is not a GPU timer. Use timestamp queries if supported, retrieve them after completion and avoid per-frame waits.

For external checks, use [dumpsys meminfo](https://developer.android.com/tools/dumpsys) on the game, installer and active worker PID. Use Perfetto scheduling traces for runnable time and wakeups. [FrameTimeline](https://perfetto.dev/docs/data-sources/frametimeline) documents limitations for SurfaceView, so cross-check the SDL surface with in-app counters. [Perfetto power data](https://perfetto.dev/docs/data-sources/battery-counters) varies by device. Battery counters cover the whole phone. Compare equal time and scene at fixed brightness, same radios, discharge state and ambient conditions. If charge is reported in µAh, mAh/hour = charge drop ÷ 1000 ÷ duration in hours. Do not infer watts from battery percentage. Avoid USB charging during discharge tests.

### Controlled matrix

1. Qualify on a physical Snapdragon 8 Gen 2 phone with 8 GB RAM. Repeat on another model with different cooling before generalizing. Record Android release, driver, refresh, brightness, game mode, ambient conditions and starting thermal status. Alternate A/B order. Separate battery and charging runs.
2. Compare pre5 unchanged with a 60 FPS target at 1080p, 900p and 720p with optional filters off. Verify actual render dimensions. Compare system and compatible Turnip drivers separately. Repeat the best candidate with automatic thermal relief and check its recovery.
3. Screen candidates with a 10-minute route. For finalists run three 45-minute trials each. Use five minutes of menus/dialogue, ten of map pan and zoom, fifteen of repeat battles, ten of scene transitions and five back at the same initial scene. Repeat a 90-minute soak for the winning profile. Record the save, chapter and actions. Keep loading intervals labeled instead of deleting them.
4. Separately measure fresh PKG extraction, interrupted install, first build, resume after interruption, linker peak, warm boot and immediate play after build. Test low storage, background for five minutes, screen lock, incoming interruption and repeated driver switches. Never deliberately push a phone past severe thermal status.
5. For the controller, inject synthetic status changes in a test build. Verify immediate severe response, stale or NaN samples, missing budgets, recovery delay and manual cap preservation. Do not override system thermal protection.

**Proposed acceptance criteria** for each qualified device and driver, subject to baseline measurements.

| Area | Pass condition |
|---|---|
| Thermal | Allow temporary reductions associated with thermal telemetry. Record time at each cap, longest reduction, severe events and recovery delay after cooling. Investigate repeated cycling or persistent throttling. Stop heavy work at severe status. Missing telemetry leaves attribution unverified |
| Pacing | During thermally unrestricted gameplay aim for 60 distinct game frames/s, p95 interval ≤18 ms and p99 ≤33.4 ms. Report the full session alongside unrestricted periods, including time near 60, thermal reductions and unexplained dips. Do not count repeated presents as new game frames |
| Energy | Compare charge per hour and energy per rendered frame at matched cadence and scene. Rank profiles by time at 60, pacing and thermal recovery. Report median and range |
| Memory | No foreground low-memory kill, allocation failure or persistent scene-to-scene growth. Investigate over 100 MiB extra PSS at the same settled scene after warm-up and repeated loops. Cross-check swaps, heap counters and shader caches |
| Correctness | No new skipped draws, stale textures, lost input, audio drift or broken saves. Compare game time, battle duration and video sync with the reference route |
| Setup | Both supported builds complete, recover after interruption and launch with verified code. Prior saves survive failed replacement and updating the APK |

### Suggested delivery order

**Pre6 — 60 FPS baseline.** Add frame IDs, Android telemetry, thermal monitoring, build diagnostics and asset readiness. Disable sharpening for the 60 FPS profile and verify actual render sizes on ARM64. Compare two compiler jobs against pre5. Measure the first battle and a warmed-up repeat.

**Pre7 — sustained performance.** Add tested thermal policy, lifecycle handling, time-based cache aging and pressure-aware trimming. Ship driver recovery and a diagnostic export. Implement producer pacing only if the traces justify it.

**Pre8 — targeted renderer changes.** Choose the highest measured opportunity from direct RCAS, final-pass rendering, BC fallback, wait polling or pipeline warm-up. Verify real 720p and 900p before enabling automatic resolution choices. [The command thread](../gpu/platform/gnm.cpp#L168-L179) yields and then polls at 100 µs for memory waits. Only replace waits whose writers can signal reliably. Preserve a bounded fallback for guest writes.

### Reproducing the host checks

Run from the repository root with the research kit extracted to out/android-study. GCC and G++ were used on Linux.

```sh
d=out/android-study
gcc -std=c11 -O3 -Isrc "$d/decoder.c" src/bc_decode.c -o "$d/bench"
"$d/bench" > "$d/decode.csv"
g++ -std=c++20 -Igpu/platform "$d/passes.cpp" -o "$d/passes"
"$d/passes" > "$d/passes.csv"
```

The existing mobile and desktop memory test binaries, BC decoder tests, Android builder tests and four PKG validation tests passed during this review. These are host checks. They cannot establish sustained device performance.
