# Native Vulkan at 60 FPS

## Plan for the Ryzen 5 2500U PC and Steam Deck

1. Reproduce on [main at 55dc923](https://github.com/hachi23/unicorn_overlord_pc/commit/55dc923216d409eda30e816e9d7b509cf05388d1) from the same save. Check the actual GPU in the log against the [RX 560X test machine](../KNOWN_ISSUES.md). Capture normal settings first. Separate cold launch from steady play.
2. Reduce repeated CPU work in draw records and synchronization in texture reload bursts. Test the recorded Vulkan operations and compare CPU cost before attempting more invasive pass changes.
3. Measure flip intervals, render work, presentation and memory separately. Pick the next optimization from the slow scene. Keep the PC at default 1080p for acceptance. Report Deck results separately.
4. Target 60 FPS with a proposed 20% work margin (13.33 ms of 16.67 ms). Require p99 CPU critical work and p99 GPU work each below 13.33 ms, sustained 60 at 60 Hz, no missed refreshes in three warm 60 s runs per scene and no new visual differences. Check 30 minutes of travel and army selection for drift. Track peak process RSS below 8 GB as a secondary target. Report device allocations separately to avoid double counting shared memory.

## Issue check on 21 December 2026

- [#139](https://github.com/hachi23/unicorn_overlord_pc/issues/139) reports a Windows v1.8.0 exit after 237 seconds. The excerpt shows repeated guest thread creation and no confirmed cause. No replies yet.
- [#138](https://github.com/hachi23/unicorn_overlord_pc/issues/138) reports an Android launch failure without replies. [#137](https://github.com/hachi23/unicorn_overlord_pc/issues/137#issuecomment-7758925529) confirms the mod fix in 1.8.0.
- The [latest reply on #131](https://github.com/hachi23/unicorn_overlord_pc/issues/131#issuecomment-7775629251) found the backend switch in Insert and flags old edition updates. The renderer symptom was last seen on 1.7.0. Brief wrong graphics appear when selecting an army and may worsen over time. Recheck 1.8.0 before linking it to [#104](https://github.com/hachi23/unicorn_overlord_pc/issues/104).
- [#129](https://github.com/hachi23/unicorn_overlord_pc/issues/129#issuecomment-7462573365) describes getting through a chapter on Deck. It contains no Deck performance measurement. [#74](https://github.com/hachi23/unicorn_overlord_pc/issues/74#issuecomment-6774722572) concerns Windows AMD blur before the native backend. Reuse its scenes without assuming a shared cause.

## Repeatable baseline

Use title blur, a fixed world-map pan, a busy battle and repeated army selection. Keep game version, save, camera, mods, display mode and power settings fixed. On Deck record LCD/OLED, SteamOS, Mesa, refresh, TDP and Gamescope limit. [Valve specifies a 4–15 W APU](https://www.steamdeck.com/en/tech). Compare the same device at steady temperatures. First test the reported configuration, then isolate variables.

- Start with a single 60 Hz game clock and no external cap. Disable Anime4K, FSR and sharpening for the control. Only legacy v1.8.0 builds offer the **Insert → Performance** switch to compare native and shadPS4 after restart. Compare 1080p and 720p at fixed 16:9, then independently test 16:10. 720p removes 56% of pixels at fixed aspect. Record actual target sizes.
- For a diagnostic run use these Steam launch options with the Linux build. Change one option per comparison.

```
VW_FRAME_STATS=1 VW_NATIVE_TIMINGS=1 VW_NATIVE_SLOW_LOG=13.33 VW_RENDER_SCALE=1080p VW_VBLANK_HZ=60 VW_FPS_LIMIT=0 %command%
```

- Repeat with VW_VSYNC=0. Confirm swapchain mode and VideoOut limit in logs. [VSync changes presentation](../../gpu/platform/presenter.cpp#L551-L565) while [VideoOut still clocks the game](../../gpu/platform/video_out.cpp#L163-L190). A flat 60 alone says little about margin. [bench.sh](../../tools/native/bench.sh) only drives the opening and stops all vwport processes. Use an isolated session.
- [Flip stats](../../gpu/platform/video_out.cpp#L113-L149) report five-second averages and worst intervals. Collect per-frame intervals for percentiles and compare compositor frame times. [Native slow logs](https://github.com/hachi23/unicorn_overlord_pc/blob/55dc923216d409eda30e816e9d7b509cf05388d1/src/native_vk.c#L1849-L1908) omit periodic pipeline saves before the fence timer. Fence wait measures CPU blocking on slot reuse. Replay includes queue submission. Neither measures GPU duration.
- The opt-in profiler uses [Vulkan timestamps](https://docs.vulkan.org/samples/latest/samples/api/timestamp_queries/README.html) around replay including the display copy and separately around presenter work. It reads completed slots after fences and checks valid bits and period. Use [timings.py](../../tools/native/timings.py) for separate distributions. Future work should correlate submissions and flips by frame ID. Measure acquire, queue lock and present separately because [present holds the shared queue lock](../../gpu/platform/presenter.cpp#L908-L915).
- If resolution matters, time blur, blend overdraw and postprocessing first. If replay dominates at both sizes, profile recording, state changes and copies. If only presentation stalls, test FIFO versus mailbox at identical refresh before touching shaders. For cold spikes correlate VW_NATIVE_PIPELINE_LOG=1 and upload bytes. Test VW_LOW_MEMORY=1 only against measured pressure, watching overflow and tail latency.

## Army selection regression

[Texture checks](https://github.com/hachi23/unicorn_overlord_pc/blob/55dc923216d409eda30e816e9d7b509cf05388d1/src/native_vk.c#L835-L903) sample 64 bytes per 16 KiB plus the tail, rotating through 64 MiB of texture spans per frame. In a local C probe using those functions, changing byte 4096 of a zeroed 32 KiB buffer changed the full hash but left the sample unchanged. Changing byte zero changed both. Two mechanisms deserve separate tests. A sampled change may wait for the cursor. An unsampled change can stay invisible indefinitely.

For a longer reproduction, record the first and second opening before and after travel. For suspect textures compare a debug-only full source snapshot at first use against uploaded bytes, descriptor layout, last check frame and image generation. If mismatches precede a bad frame, test invalidation on a confirmed writer or revalidation on reactivation. Preserve in-flight images and pitch changes. Avoid a full-cache scan every frame. This probe alone cannot identify the cause of #131.

## What other PS4 runtimes do

These comparisons suggest experiments for the Deck. Keep the native hook and replay architecture. It already [batches compatible indirect draws](https://github.com/hachi23/unicorn_overlord_pc/blob/55dc923216d409eda30e816e9d7b509cf05388d1/src/native_vk.c#L628-L654), [persists pipelines and warms known keys](https://github.com/hachi23/unicorn_overlord_pc/blob/55dc923216d409eda30e816e9d7b509cf05388d1/src/native_vk.c#L184-L248), and [resolves dirty texture slots](https://github.com/hachi23/unicorn_overlord_pc/blob/55dc923216d409eda30e816e9d7b509cf05388d1/src/native_vk.c#L1430-L1459).

1. **Fold full clears into rendering.** [shadPS4’s scheduler](https://github.com/shadps4-emu/shadPS4/blob/main/src/video_core/renderer_vulkan/vk_scheduler.cpp#L31-L84) selects CLEAR or LOAD per attachment. [GPCS4](https://github.com/Inori/GPCS4/blob/master/GPCS4/Graphics/Violet/VltContext.cpp#L2602-L2616) checks full size and attachment identity before associating a deferred clear with a pass. Here [NC_FILL](https://github.com/hachi23/unicorn_overlord_pc/blob/55dc923216d409eda30e816e9d7b509cf05388d1/src/native_vk.c#L1538-L1550) ends rendering, clears via transfer and issues a global barrier. [The next pass](https://github.com/hachi23/unicorn_overlord_pc/blob/55dc923216d409eda30e816e9d7b509cf05388d1/src/native_vk.c#L638-L654) always loads. The second revision starts a full CLEAR pass at the fill, preserving the exact target and fill color. The following draw on that image can reuse the pass. An image switch, upload or list end closes it even if there are no draws.
2. **Group uploads with known ordering.** shadPS4 [allocates an upload buffer on demand](https://github.com/shadps4-emu/shadPS4/blob/main/src/video_core/renderer_vulkan/vk_scheduler.cpp#L94-L105) and [orders it before its session’s primary commands](https://github.com/shadps4-emu/shadPS4/blob/main/src/video_core/renderer_vulkan/vk_scheduler.cpp#L206-L216). Before this patch [texture_fill ended every copy with a barrier](https://github.com/hachi23/unicorn_overlord_pc/blob/55dc923216d409eda30e816e9d7b509cf05388d1/src/native_vk.c#L870-L903). This patch batches the post-copy dependency for distinct images in the pre-replay textures_check loop. Retain the earlier-frame read dependency. Leave [mid-draw misses](https://github.com/hachi23/unicorn_overlord_pc/blob/55dc923216d409eda30e816e9d7b509cf05388d1/src/native_vk.c#L1052-L1054) in order. Check atlas updates and stale textures on consecutive frames.
3. **Measure unnecessary synchronization.** [GPCS4 checks pending hazards by image and subresource](https://github.com/Inori/GPCS4/blob/master/GPCS4/Graphics/Violet/VltContext.cpp#L1377-L1393) before flushing barriers at pass start. Here [every pass end issues a global dependency](https://github.com/hachi23/unicorn_overlord_pc/blob/55dc923216d409eda30e816e9d7b509cf05388d1/src/native_vk.c#L607-L642), including [list boundaries](https://github.com/hachi23/unicorn_overlord_pc/blob/55dc923216d409eda30e816e9d7b509cf05388d1/src/native_vk.c#L1558). Trace producer and consumer image identities across lists first. Only prototype deferred dependencies if independent passes dominate and GPU time is high. Keep the conservative path for unknown aliases and frame boundaries. Compare GPU timestamps, CPU tracking cost, synchronization validation and matched captures for each change separately.
4. **Log missing pipeline recipes.** The [Bloodborne direct Vulkan port](https://github.com/lapothecary/bloodborne-pc-vulkan) documents collecting unknown recipes. Compare slow first-use keys against [our existing warm-up list](https://github.com/hachi23/unicorn_overlord_pc/blob/55dc923216d409eda30e816e9d7b509cf05388d1/src/native_vk.c#L1296-L1325). Promote repeatable misses only after checking startup cost. Keep device-specific caches local.

## First measurements on 20 December 2026

Ryzen 5 2500U, discrete RADV POLARIS11, Mesa 26.2.5. Static Release build, 1080p internal, 1381×776 captured output, Mailbox, 60 Hz game clock, no extra FPS cap. The test used a private copy of CUSA36381 1.04 save slot 4. Measurements come from the three timing streams above. Each row covers a separate consecutive interval in one session.

| Scene | Flips | FPS | Native GPU p99 ms | Presenter GPU p99 ms | Flip p99 ms | Worst flip ms |
|---|---:|---:|---:|---:|---:|---:|
| Command Post minute 1 | 3600 | 60.000 | 11.745 | 0.687 | 16.923 | 17.250 |
| Command Post minute 2 | 3600 | 60.000 | 11.874 | 0.768 | 16.956 | 17.225 |
| Command Post minute 3 | 3600 | 60.000 | 11.938 | 0.762 | 16.923 | 17.233 |
| Deploy menu, warm | 600 | 60.000 | 12.865 | 0.686 | 16.927 | 17.046 |

At load, 25 new textures totaled 139 MiB in one submission. The CPU slow log measured 73 ms including 60 ms of detiling. The enclosing five-second interval had a worst flip of 250.1 ms. Loading also includes guest work. Profile it separately. The previous build also reached 60 at the title. These numbers characterize the revised build and cannot establish a whole-game speedup.

The first revision resolves empty constant slots when starting a list or unbinding, groups barriers after pre-replay texture reloads, and copies adjacent Morton pairs for elements up to eight bytes. An isolated 16 MiB CPU test favored the previous implementation for 16-byte blocks, so those retain individual copies. The presenter skips black clears for complete blits and takes a fixed four-sample path for 2×2 downsampling. The latter keeps the same sample positions and ordering.

Across the 10,800 map flips the p99 interval was 16.939 ms with zero intervals above 25 ms. During repeated command-post inputs without screenshots, the last 1,060 flips averaged 59.999 FPS, p99 16.927 ms and worst 17.182 ms. The renderer process reached VmHWM 3,543,896 KiB (3.38 GiB). These are application flips in a window. They do not measure physical display scanout, all system RAM or Steam Deck performance. The 20% margin remains a proposed target across scenes. Neither the complete CPU critical path nor a sustained late-game world-map run was measured.

Next, compare first entry and re-entry to a loaded map using a matched save. Split cold staging allocation, memory faults, detiling and device transfer time before choosing between retaining upload chunks and moving work earlier. Preserve the low-memory fallback. Capture a separate Deck run with SteamOS and power settings recorded. Verify the longer-session army-selection report independently.

## Follow-up measurements

The Command Post capture contained 16 fills. An experimental binary switched between transfer clears and attachment clears every 300 frames. With the camera stationary, median native GPU time in the first complete pair of windows was 11.030 ms for transfer and 10.975 ms for attachment clears. The next pair was 11.018 and 10.889 ms. Each window excludes the first 20 samples. Clocks changed later, so regard this as a small scene-specific reduction.

Separate per-pass probes measured about 1.75 ms each for two 960×540 passes in the loaded battle. Converter v6 reuses a sampled image within the same basic block, preserving the non-uniform decorations and all texture fetches. It omits subgroup votes for mask-derived SCC values in shaders without SCC branches. Shader 8eb82c2a retained all 127 samples and went from 127 sampled-image constructions to one. Its generated module shrank from about 357 to 322 KiB. This is a reduction in generated code. Driver optimization can already remove redundant operations. All 1,728 modules translated and passed spirv-val for Vulkan 1.3.

The cache no longer spends the background check budget reading inactive textures. After a frame of absence, a bind validates the image before use. For spans up to 32 KiB this includes a full-buffer hash. The memory test mutates byte 4096 in a 32 KiB atlas, verifies the periodic sample is unchanged, and checks that the returning draw receives the new byte in staging exactly once. Larger or continuously used images can still miss unsampled writes. The user's long-session report in #131 remains unconfirmed.

### Final PC check with the cache change

Each measurement covers 3,600 consecutive flips on the same loaded map after startup, loading and screen capture. The graphics menu default uses FIFO. Both runs used the discrete Radeon and 1080p internal resolution.

| Presentation | FPS | Native GPU p99 ms | Presenter GPU p99 ms | Flip p99 ms | Worst flip ms | Process peak KiB |
|---|---:|---:|---:|---:|---:|---:|
| FIFO | 60.000 | 11.837 | 0.708 | 16.986 | 17.205 | 3,506,772 |
| Mailbox | 60.000 | 11.858 | 0.743 | 16.966 | 17.217 | 3,508,432 |

Neither run had an interval over 25 ms in the measured window. Switching command-post menus for 1,060 flips with Mailbox gave 60.000 FPS, a 17.017 ms p99 interval and a 17.196 ms worst interval. During the FIFO load the worst interval was 333.2 ms. The 139 MiB upload frame took 82.3 ms of host work including 68.1 ms of detiling. This variability rules out claiming a loading speedup from a single run.

## New Game and prologue, 21 December

Use New Game and let the riders pass before advancing the dialogue. Measure the first texture load, the cavalry, the overhead map, the preview with both units visible and the animated fight separately. At the tutorial, select Ilenia, choose Move, hover Valmore and leave the preview open. Confirm Battle and let the Zenoiran Cavalry intercept Ilenia. Use the same camera and battle speed. Avoid screen captures in timed windows because readback can add a frame or more.

The recorder now accumulates statistics on the recording thread and aggregates them at submission. This removes a second walk over about 46,000 commands per charge frame. Replay retires the list before its storage can be reused. The spare capacity limit across contexts is 32 MiB. Vertex fetch addresses survive range merging so they only need to be decoded once. Per-draw clocks now require `VW_NATIVE_DRAW_TIMINGS=1` so ordinary frame measurements avoid thousands of extra clock reads.

On the RX 560X with 1080p internal rendering, Mailbox and the 60 Hz game clock, the two 600-frame windows ending at native frame 4200 averaged 6,780 and 6,820 draws. Recording fell from 6.24 to 2.10 ms per frame. Replay took 3.45 and 3.47 ms. Native GPU p99 was 9.08 ms in both. The repeat without captures averaged 59.900 FPS with a 17.046 ms p99 flip and one 33.191 ms interval. The first run included two screen captures and had ten intervals above 25 ms. The repeat also benefited from a populated pipeline cache. Treat these as observations from separate runs.

Loading before the charge still hit 133 ms. At frame 3185 the renderer uploaded 20 textures totaling 125 MiB and spent 24.1 ms detiling. First appearances of some attacks in the initial fight took 35–48 ms of host replay with three new pipelines and no new textures. The warmup list incorporates the additional combinations recorded locally, including the opening and battle. It only contains shader hashes and render state.

### Integrated graphics

On this PC's Vega 8, 720p at 16:10 renders at 1280×800. In a separate loaded Command Post scene, the original blur averaged 41.885 FPS over 400 flips, with median native GPU time of 21.428 ms. The approximate 17-tap blur averaged 60.000 FPS over 3,600 flips, with 13.551 ms median and 15.004 ms p99 native GPU time. The worst flip was 19.630 ms. Deployment menus still fell to around 55–57 FPS. The reduced kernel can alter softness. Compare `VW_NATIVE_FAST_BLUR=0` and `=1` on the same GPU. These measurements do not establish Steam Deck performance.

### Selecting Valmore and fighting the cavalry

With both panels open the RX 560X recorded about 6,900 draws and 67,000 commands per frame. A short stationary sample before the recorder changes gave 30.89 FPS across 121 intervals. After reuse, 669 intervals averaged 55.60 FPS with 53 above 25 ms. Native GPU median and p99 were 15.23 and 15.53 ms. With `VW_NATIVE_FAST_BLUR=1`, 1,080 intervals averaged 59.83 FPS with three above 25 ms. GPU median and p99 fell to 12.24 and 12.36 ms. This is the strongest reason to try the optional filter on this discrete GPU. It made little difference to the charge, which again averaged 59.90 FPS over 600 intervals with a single missed refresh.

The first animated fight with the original blur after the recorder change averaged 59.87 FPS over 1,380 flips. Native GPU p99 was 10.27 ms and flip p99 was 17.02 ms. Three intervals exceeded 25 ms. The first run before the recorder change gave 55.10 FPS over 900 intervals, including a capture and first pipeline builds. Fight duration and attack timing vary. These samples are not a controlled estimate of how much each change contributed.

### Final comparison with the optional blur

These are windowed application flips. Both runs used the same static Release build and the 176-entry pipeline list. The discrete run explicitly enabled the 17-tap filter. The integrated run selected it automatically. The measurements exclude screen captures and loading. They cover the intercepted fight with the Zenoiran Cavalry, before a direct encounter with Valmore.

| GPU and internal size | Scene | Flips | FPS | Native GPU median / p99 ms | Intervals over 25 ms |
|---|---|---:|---:|---:|---:|
| RX 560X 1920×1080 | Charge | 600 | 59.90 | 7.75 / 9.06 | 1 |
| RX 560X 1920×1080 | Valmore preview | 1080 | 59.83 | 12.24 / 12.36 | 3 |
| RX 560X 1920×1080 | Cavalry fight | 1501 | 59.96 | 9.27 / 10.27 | 1 |
| Vega 8 1280×800 | Charge | 600 | 59.31 | 13.81 / 16.66 | 7 |
| Vega 8 1280×800 | Valmore preview | 704 | 50.11 | 17.53 / 19.66 | 139 |
| Vega 8 1280×800 | Cavalry fight | 1361 | 56.63 | 15.32 / 18.20 | 81 |

Peak process RSS through the measured fight was 3,592,464 KiB on the discrete run and 3,517,792 KiB on the integrated run. The first load in the discrete run still produced a 166.6 ms interval. A strict 60 FPS lock remains unverified. On the RX 560X the next measurement should trace late flips back to CPU submission and presentation deadlines. On Vega 8, isolate the cost of sprite overdraw in the two unit panels. Keep resolution and camera fixed for each comparison.

## Follow-up on missed frames

Two experiments were removed. Allowing one late arrival in an empty 60 Hz slot raised the preview's p99 flip interval to 18.57 ms, with nine flips over 25 ms in 61 seconds. The game can miss its next tick even if the presenter accepts the late image. Preferring cached coherent system memory for draw buffers also raised replay cost to about 6.1 ms in the preview compared with 5.55 ms previously. The renderer retains the original game clock and memory policy.

A profile of the preview with the experimental memory policy showed 4.61% of sampled user cycles in context lookup and 5.01% in the vertex shader hook. The recorder now remembers the last context slot per thread, reacquiring the current list on each access. The fetch shader log publishes new entries once and avoids locking for previously seen shaders. The recorder still decodes the fetch code on every bind because a guest address can be reused. A test switches contexts and changes code at the same address to exercise this case.

Replay now compares the last constant block per slot within the same command list. Identical bytes can share an upload between stages, even when their guest addresses differ. A change at the same guest address must keep both versions live. A regression test checks that both shader stages receive their expected bytes. Every list starts with an empty cache.

The next RX 560X run with the 17-tap filter held 60 FPS in the charge and the two-panel preview. The 3,600 flips ending at native timing 9900 in the preview had a worst interval of 17.226 ms. Combat still missed one refresh in 1,501 intervals. That 33.449 ms interval coincided with the 11,400th submission, when the renderer checks for a dirty disk cache. This coincidence alone does not establish that the save caused the miss.

### Pipeline lifetime

Previously the startup thread built handles, destroyed them immediately and left driver cache entries behind. The first draw for each recipe still had to create a pipeline and mark the disk cache dirty. The warm-up worker now publishes up to 256 live pipelines. First use checks the vertex and fragment hashes, blend word, write mask and topology before using a published handle. Subsequent draws use the regular map. A draw that arrives early can still create a pipeline without waiting for the worker. Low-memory mode retains the previous driver-cache-only behavior. An additional test checks every key field, reuse without setting the dirty flag and destruction at the cap.

Use `VW_NATIVE_PIPELINE_LOG=1` to log builds during play. The slow-frame summary's pipeline count includes first uses of warmed handles. It does not directly count compilations. The cache is created with default [Vulkan cache flags](https://docs.vulkan.org/refpages/latest/refpages/source/VkPipelineCacheCreateFlagBits.html), and the normal save path still handles [cache growth while querying](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetPipelineCacheData.html).

### Uninterrupted prologue run

The final RX 560X run used the static Release binary, 1920×1080 internal, Mailbox, 60 Hz game clock, no extra FPS cap and `VW_NATIVE_FAST_BLUR=1`. Frame timing and pipeline logging were enabled, with CPU draw clocks off. The input script started New Game, let the charge finish, skipped dialogue, selected Ilenia, opened the preview for Valmore and confirmed the cavalry interception. There were no screenshots or live log scans. Scene boundaries below refer to the recorded native timing stream. Asynchronous presentation can shift a boundary by a frame.

| Scene | Native timing range | Flips | FPS | Native GPU p99 ms | Flip p99 ms | Worst flip ms | Over 25 ms |
|---|---|---:|---:|---:|---:|---:|---:|
| Charge | 3551–4150 | 600 | 60.000 | 9.018 | 16.990 | 17.295 | 0 |
| Valmore preview | 5966–9565 | 3600 | 60.000 | 12.310 | 16.983 | 17.337 | 0 |
| March to interception | 9776–10455 | 680 | 60.000 | 12.177 | 17.003 | 17.156 | 0 |
| Battle including transition | 10456–12255 | 1800 | 59.967 | 11.413 | 16.994 | 33.357 | 1 |

Peak process RSS was 3,580,564 KiB (3.41 GiB). The renderer warmed 176 recipes, used 160 and logged zero in-play pipeline builds. The 125 MiB upload frame spent 22.3 ms detiling. The worst interval around initial loading was 149.853 ms. The battle drop occurred near native timing 11675, where GPU times were around 9.9 ms. The sole late frame cannot be attributed to pipeline creation. The previous instrumented run had two missed refreshes in 61 seconds of preview, so this is not a guarantee of a lock. These are application flips and do not measure scanout. The Vega 8 results above predate this last set of CPU changes.

### Host timing and recorder follow-up

Normal recording now omits diagnostic commands that the Vulkan replay switch ignores. The index-size hook still updates the stride consumed by the next draw. Setting either `VW_NATIVE_DUMP_TRIGGER` or `VW_NATIVE_DUMP_DIR` restores the full command stream for captures and reports. The two-panel preview averaged 56,044 recorded commands instead of 67,166, with 6,915 draws in both cases.

On the same RX 560X configuration with fast blur, the charge sample at native timings 3600–4199 averaged 60.000 FPS with no intervals above 25 ms. Extending the window to 3500–4200 includes a 52.436 ms interval at timing 3567 and gives 59.831 FPS. Nearby host work took about 5 ms and native GPU time was about 8 ms. These streams alone cannot identify where the remaining delay occurred.

| Scene | Native timing range | FPS | Host p99 ms | Native GPU p99 ms | Worst flip ms | Over 25 ms |
|---|---|---:|---:|---:|---:|---:|
| Charge sample | 3600–4199 | 60.000 | 10.407 | 9.031 | 17.101 | 0 |
| Preview | 6068–9667 | 59.983 | 13.551 | 12.285 | 33.445 | 1 |
| Interception including transition | 10557–12356 | 59.999 | 12.333 | 11.435 | 17.168 | 0 |

The initial 125 MiB transfer took 23.1 ms of CPU detiling and its frame took 51.2 ms on the GPU. The load included a 133.3 ms flip. Over the entire 429,351-flip session the log showed 20 intervals above 25 ms. The scripted inputs only cover the beginning. The remainder is not evidence of two hours of active gameplay.

## Vega 8 prologue follow-up

The integrated run used RADV RAVEN, the Linux static Release build, 1280×800 internal resolution, 16:10, Mailbox, the 60 Hz game clock and the default integrated blur. The output frame was 1243×776 in a window. No external power or clock settings were changed.

A temporary Vulkan timestamp probe sampled render passes twice per second. The preview still cleared a 3840×2160 canvas to transparent black at 1280×800. The frame dump showed no following draw into that canvas. Its pass measured about 1.1 ms. A full clear now stays valid across reads until the next draw, a different clear color or image replacement. The probe was removed before the performance runs.

The sprite passes contained thousands of small indexed draws. The renderer now merges adjacent draws within the existing batch when their primitive and index snapshots match. Shader state, viewport, scissor, index buffer and render-pass changes still separate batches. Per-instance records retain the original draw order and resource selection. Tests cover equal indices stored at different addresses, a changed index, primitive changes, command count limits and explicit flushes. With the preview open, 6,571 rendered draws became 1,083 indirect commands per frame on average. This does not count Vulkan API calls because a single call can already contain several commands.

Before sharing the index upload, the 61-second preview averaged 59.984 FPS over 3,662 flips with one interval over 25 ms. Native GPU p99 was 14.966 ms. Combat including entry averaged 59.901 FPS with three intervals over 25 ms in 1,800 flips. These runs are sensitive to system load. The earlier 50.11 FPS measurement predates multiple changes and is not an isolated estimate of the benefit of instancing.

### Vega 8 with shared index uploads

Matching instances now share one converted index range. The following run used the same integrated settings above. The scripted selection initially missed Ilenia. After correcting the selection, I verified both panels before starting the preview timer and checked the victory screen after the battle. No frame dumps occurred inside these samples. Idle map time and loading are excluded.

| Scene | Native timing range | Flips | FPS | Host p99 ms | Native GPU p99 ms | Present GPU p99 ms | Worst flip ms | Over 25 ms |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| Opening charge | 3607–4206 | 600 | 60.000 | 10.435 | 13.059 | 1.943 | 17.587 | 0 |
| Valmore preview | 20889–24552 | 3664 | 59.983 | 13.096 | 14.554 | 1.560 | 33.431 | 1 |
| March to interception | 24563–25344 | 782 | 60.000 | 11.495 | 14.384 | 1.436 | 17.506 | 0 |
| First battle including transition | 25345–27144 | 1800 | 59.967 | 12.517 | 14.484 | 1.363 | 33.228 | 1 |

Peak process RSS was 3,508,980 KiB (3.35 GiB). This excludes any separate accounting for graphics allocations. The preview and battle each missed a refresh near native timings 21683 and 25585. The queues report asynchronously, so the individual p99 times cannot be added to estimate a frame. The native GPU alone still exceeded the proposed 13.33 ms p99 target outside the charge. These measurements cover application flips on Vega 8. Steam Deck performance remains unverified.

The opening load still stutters. Native timings 3191–3299 averaged 54.502 FPS with eight intervals over 25 ms and a worst interval of 66.654 ms. Frame 3191 uploaded 20 textures totaling 125 MiB. Host work took 43.4 ms, including 18.1 ms allocating staging buffers and 18.7 ms detiling. From timing 3300 through 5267, including the charge, all 1,968 flips stayed below 18 ms and averaged 60.000 FPS.

## Follow-up on issue reports

### Texture validation and renderer selection

For [#131](https://github.com/hachi23/unicorn_overlord_pc/issues/131#issuecomment-7775629251), two cache cases failed in the memory test. The old hash discarded high bits when shifting three of the four input words. It also sampled the last block twice when the sampling stride landed exactly on it. The hash now rotates the words and visits that last block once. A test toggles each of the 512 bits of a 64-byte block independently.

The return check now covers all bytes up to 256 KiB, including a 256×256 RGBA image. A test changes a byte outside the periodic sample, rebinds the same image and checks the staged byte and upload count. This leaves larger images and unsampled edits during continuous use as possible sources of missed changes. The prologue preview alone cannot establish whether this fixes the long-session symptom. The test did not exhaust the descriptor cache as in [#104](https://github.com/hachi23/unicorn_overlord_pc/issues/104).

The [v1.8.0 assets](https://github.com/hachi23/unicorn_overlord_pc/releases/tag/v1.8.0) include standard desktop packages and a shadPS4 source archive. The separate desktop binaries the old updater expects are absent. README and launcher guidance now point to the included renderer. Existing v1.6.4 installations still need a manual upgrade.

### Guest thread lifetime

The [#139 log](https://github.com/hachi23/unicorn_overlord_pc/issues/139) ends near 180 seconds, while the launcher reports an exit at 237 seconds. It contains thread creation messages without a fatal diagnostic. Recreating thread bursts on Linux revealed a separate lifetime problem. Linux allocates low stacks in the runtime and Windows lets the host allocate stacks. The Linux change cannot establish the cause of the Windows exit.

To check this on Linux, count guest creations in the game log and compare the live thread count in /proc/PID/status with anonymous writable mappings of exactly 1,310,720 bytes below 64 GiB in /proc/PID/maps. That size includes a 1 MiB default stack and 256 KiB host margin. These are virtual mappings, not resident memory. Check both the initial title and repeated preview cancellation and reselection.

| Linux Vega 8 sample | Guest creations | Live host threads | Default-size stack mappings |
|---|---:|---:|---:|
| Startup before cleanup | 330 | 35 | 324 |
| Startup with only explicit join cleanup | 330 | 35 | 324 |
| Startup with detached cleanup as well | 330 | 35 | 14 |
| Repeated preview selection before cleanup | 1947 | 35 | 1941 |
| Repeated preview selection after cleanup | 1826 | 35 | 14 |

The two preview runs each included a 20-cycle cancel and reselect loop. The samples differ in timing and total creations. The two-panel captures showed both armies and the renderer reported 332 textures. No visible corruption was confirmed in those captures.

A guest join releases private thread storage after the host join. On Linux the runtime keeps detached guest workers joinable on the host and tries to collect finished workers at the next creation. The final group may remain until another worker starts or the process exits. Handle records remain valid for error checks. The low-address allocator still advances through its range. The regression test checks that a stack page becomes unmapped after join and after detached cleanup.

### Other issue checks

- [#138](https://github.com/hachi23/unicorn_overlord_pc/issues/138) reports Recompa 0.6.3 on a Nubia NX809J. It contains no crash log. The direct-install Android pre29 package is a different distribution path. No matching hardware was available.
- [#137](https://github.com/hachi23/unicorn_overlord_pc/issues/137#issuecomment-7758925529) was closed after the reporter confirmed v1.8.0. The Switch mod import tests passed. The specific overhaul archives were not replayed here.
- [#130](https://github.com/hachi23/unicorn_overlord_pc/issues/130) works in the Vega 8 run. The log reports a 1280×800 internal surface and a 1.600 aspect ratio with vertical expansion. The graphics settings and aspect ratio tests passed.
- [#136](https://github.com/hachi23/unicorn_overlord_pc/issues/136) is available as an experimental 2560×1440 render scale. The Vega 8 Command Post averaged 33.488 FPS over 240 flips with a 27.538 ms median native GPU time. Three foreground captures during camera motion showed no obvious block artifacts at the 1381×776 window output. This does not rule out the RX 9070 XT report or artifacts at full output size.

After the thread changes, the 1280×800 run reached victory and continued past 237 seconds. The first battle including its transition averaged 59.934 FPS over 1,800 flips, with two intervals over 25 ms. The native GPU p99 was 14.468 ms. The Windows crash remains unverified.

## Why raising vblank speeds up the game

The Linux native build on Vega 8 can submit 120 flips per second on light scenes. In CUSA36381 01.04 the game also uses the virtual vertical blank as a simulation clock. The panel refresh, Vulkan present mode, application flip limit and guest clock are separate controls. Keep the guest clock at 60 Hz for normal play. A higher panel refresh by itself is fine.

### Timing experiment

All runs used 1280×800, Mailbox and the same game data. The table measures the startup interval between the end of one burst of guest worker creation and the beginning of the next, before button input. With this build these are the 330th and 331st creation messages. Sum the intervening `Flip timing: interval_ms` lines from `VW_NATIVE_TIMINGS=1 VW_FRAME_STATS=1`. The worker numbers are local landmarks and may change in another build. Rates are application flips, not measured panel scanout.

| Guest vblank Hz | FPS limit | Temporary change | Approx. flips/s | Interval in seconds |
|---:|---:|---|---:|---:|
| 60 | Off | None | 60 | 22.50 |
| 60 | 120 | None | 60 | 22.50 |
| 120 | Off | None | 120 | 11.30 |
| 120 | 60 | None | 60 | 11.28 |
| 120 | Off | Signal only 60 queued vblank events per second | 120 | 11.29 |
| 120 | Off | Wake direct vblank waits only 60 times per second | 60 | 22.50 |
| 120 | Off | Accumulate 60 simulation steps per second | 120 | 22.52 |

The decisive pair is 120 Hz with a 60 FPS cap versus 60 Hz with a 120 FPS cap. Both showed 60 flips per second and the sequence took twice as long in the latter. In [VideoOut](../../gpu/platform/video_out.cpp), the cap controls pending display requests. The flip thread separately increments the vblank counter and wakes waiters even on ticks without a flip. The guest's direct wait returned to image offset `0x41e92`. Slowing only queued events had no effect.

### Which work has to be separated

In the tested build the call at `0x41e66` plans updates before the wait. The routine at `0xaa50` normally starts with one step, can add catch-up work and writes the count at scheduler offset `+0x328`. The loop at `0xaae0` can skip its body for zero steps. This explains how the engine can catch up at a lower rendering rate while still advancing too often at a higher tick rate. The stage timer also converts its increment to an integer before adding it at `0x4ccee8`. Simply halving every increment risks losing fractional time.

A temporary hook accumulated monotonic elapsed time at 60 steps per second, capped a single delta at 50 ms and preserved a zero request. The opening interval between workers 700 and 750 took 13.66 seconds in both runs. During dialogue, 3 of 12 consecutive readbacks were completely black, interspersed with valid frames. A fresh unmodified 60 Hz run showed zero black frames in 12 opening dialogue readbacks. The dialogue lines differed between samples. Readback perturbs frame times, so this sample measures correctness only. The game appears to need some work inside the update loop to produce a drawable frame. The temporary hooks and wait changes were removed.

### High-refresh design

1. Keep game decisions, scripts, damage, RNG, input edges and timers at 60 ticks per second. Capture the two most recent completed scene states with stable object identities and a generation for each reused object slot.
2. Start with the tactical map camera. Interpolate its transform at display time, redraw the map layers together and leave UI in screen space. Retain a complete previous frame when a snapshot is incomplete. Snap to the newest complete state on a cut, teleport, scene change or resource mismatch.
3. Extend to unit transforms only after verifying stable identities. Keep discrete sprite poses and texture changes on the simulation tick. [The previous experiment](https://github.com/hachi23/unicorn_overlord_pc/commit/33ed95eb35ccc141789d636c1328d6fb791b30f9) matched draws by proximity and scrambled scenery on fast pans.
4. Validate wall-clock charge duration, equal stick travel, battle outcomes, dialogue and music sync at 60, 90 and 120 Hz. Check consecutive frames for blank output and repeated poses during pans. Report distinct motion separately from flips. A 120 Hz display allows 8.33 ms per output frame. The Vega 8 preview already takes about 13 ms of native GPU time alone, so plan for a cheaper camera pass or a lower presentation rate there.

## Experimental high-refresh mode

`VW_HIGH_REFRESH=90` and `VW_HIGH_REFRESH=120` enable the native experiment on CUSA36381 v01.04. Keep the menu FPS limiter off. The normal path is unchanged when the variable is absent. The loader checks the build and instruction signatures before changing either call in the in-memory image. It selects the higher VideoOut frequency only after installing both calls. No game file is rewritten. A separate manual vblank override can still alter normal playback.

### What Ghidra showed

The main loop at 0xda0 invokes the scheduler through 0x41d50 before the wait and submission work at 0x41d60. The call at 0x41d54 normally runs 0xaae0. That function polls for user events, reads controllers and dispatches the object passes through 0x2afa0. The fourth pass at 0x2b200 has a special branch for the final update. For example, following the cursor's virtual methods shows a draw at 0x457590 and finalization at 0x457730. Repeating the entire loop would repeat controller polling and finalization.

The hook counts elapsed monotonic time in units of 60 ticks per second. It limits catch-up to three ticks per call. If no update is due, it runs the engine's zero-step bookkeeping and the final draw traversal. This supplies the scene content that was missing in the first prototype.

The second call at 0x1a312 goes to the engine's own curve sampler at 0x16a40. The animation routine at 0x16c00 stores the remaining time in thousandths of a tick at track offset +0xb8. During the extra traversal the hook samples back toward the previous pose within the current key. It restores the countdown and cached coefficients after sampling. New keys, stopped tracks and reverse playback keep the engine's value. No nearest-sprite search or blending of finished images is involved.

Enable `VW_FRAME_STATS=1` to see update counts, extra traversals and fractional sample requests. Those counts are measured at the scheduler. The renderer may deliver fewer flips than the number of traversals, and a fractional sample need not change a pixel on a held pose.

### Vega 8 measurements with the new hooks

Linux, RADV RAVEN, 1280×800 internal, Mailbox, FPS limit off. The 60 Hz reference used the same native renderer without the hooks. The opening range uses the worker 700 and 750 markers. Battle covers the first 30 seconds after confirming the interception, including the transition. Timing windows exclude frame captures.

| Scene | Default | 90 Hz mode | 120 Hz mode |
|---|---:|---:|---:|
| Startup interval | 22.50 s at 60.00 FPS | 22.50 s at 90.00 FPS | 22.52 s at 120.00 FPS |
| Opening charge | 13.70 s at 59.93 FPS | Untested | 13.68 s at 79.66 FPS |
| First battle | 59.93 FPS | Untested | 67.04 FPS |
| Battle flip p99 | 17.18 ms | Untested | 25.01 ms |
| Battle intervals over 25 ms | 2 of 1,798 | Untested | 21 of 2,010 |

The first battle reached victory. Twelve consecutive dialogue captures and twelve battle captures showed no black frames. The 120 Hz run reached 3,504,884 KiB peak process RSS. At 90 Hz steady startup windows counted 400 updates and 200 redraws per 600 scheduler calls. At 120 Hz the counts were 300 and 300. The default delivered steadier battle pacing on this GPU. These figures measure application flips. They do not establish that every displayed pose is distinct, or that every timer, camera, scripted event or audio cue stays synchronized throughout the campaign. Windows and Steam Deck hardware have not been checked.

### Variable timing experiment

See the [reverse engineering notes, cited port research and limitations](unicorn/VARIABLE_TIMING_RESEARCH.md). Use `VW_VARIABLE_FPS=120` with the in-game limiter off to test elapsed-time animation tracks and stick-driven map cursor movement. This supersedes `VW_HIGH_REFRESH` when both are set. The number controls vblank frequency. Whole gameplay steps still run at 60 Hz.

The Linux Vega 8 run used the same resolution, presentation mode and opening markers as above. Startup took 22.516 s. The opening took 13.683 s at 76.37 application FPS. In two movement windows, 30 of 65 and 45 of 94 cursor position changes occurred on intermediate scheduler calls. These are writes to world coordinates. The scripted inputs selected the intended enemy. Constant target distance was checked separately in the mathematical tests. A complete live input-to-position comparison at every supported rate remains open.

The first battle reached victory. In the 30 s window starting at the final confirmation, 1,962 flip intervals covered 29.984 s, averaging 65.44 FPS. The 99th percentile was 25.05 ms with 20 intervals over 25 ms. The 60 Hz reference had two such intervals. Prefer the default for steadier combat pacing on this hardware. The live run preceded extraction of the track and clock helpers for regression tests. The rebuilt release and test suites passed after extraction.

## Opening texture uploads and active atlases

The [variable timing handoff](unicorn/VARIABLE_FPS_HANDOFF.md) is separate from this run. Both samples here used the default game clock, no high-refresh overrides, Linux static Release, RADV RAVEN on Vega 8, 1280×800 internal, 16:10 and Mailbox.

Tile mode 13 puts each pair of horizontal texels next to the pair below it. Reading both at once reduced CPU time in the isolated 16 MiB texture runs for 1, 2 and 4 byte elements. The 8 byte result was close. The 16 byte path retains single-row reads. Contiguous linear uploads use a single copy. The renderer memory test checks 2,125 width, height and element-size combinations against a per-element Morton reference with padded pitches and output canaries.

A second test kept two 256 KiB atlases active, changed byte 4096 in each and kept drawing. The old sampled check missed both changes indefinitely because neither texture went idle. Full verification now rotates over one eligible active image per frame, in addition to the ordinary sampled scan. Both images reloaded once in the test. The active image check can take multiple frames to reach a given texture. Images over 256 KiB still use sampling. A connection to issue #131 is unconfirmed.

| Measurement | Before | After |
|---|---:|---:|
| Frame with 125 MiB of new textures | 3193 | 3189 |
| Detiling and CPU copies | 25.6 ms | 22.4 ms |
| Replay in that frame | 34.7 ms | 30.4 ms |
| Following 109 flips including load | 53.61 FPS | 54.50 FPS |
| Flip intervals over 25 ms during load | 8 | 6 |
| Worst interval during load | 83.65 ms | 83.30 ms |
| Charge between worker markers 700 and 750 | 59.93 FPS | 59.93 FPS |
| Native GPU p99 during charge | 13.68 ms | 14.01 ms |

Each column is one run. The earlier 73.2 MiB upload took 11.5 and 12.2 ms of CPU copy time respectively. Neither the upload improvement nor a GPU benefit is established across scenes. Each charge missed one refresh. The first load still exceeds the frame budget.

After the scripted stick sequence missed the selection, I adjusted the cursor and confirmed both panels before measuring. The preview averaged 59.80 FPS for 1,800 flips ending at native frame 10261, with six intervals over 25 ms and native GPU p99 of 15.77 ms. The first 30 s from the last confirmation included 1,795 flips at 59.83 FPS, five intervals over 25 ms and native GPU p99 of 15.61 ms. The battle reached victory. Peak process RSS was 3,500,736 KiB (3.34 GiB). These are application measurements on this PC. The preview and battle do not meet the 13.33 ms GPU target. The active atlas test exercises a synthetic change. No reload was observed in the preview diagnostic window.

## Battle output checks

The [headless route](../../tools/native/README.md#resolution-checks) completed the same English CUSA36381 v01.04 encounter on Linux with virtual KWin, RADV Polaris 11, VSync off and a 30 FPS cap. Each run reached all 15 gameplay checkpoints and closed through the stage menu. The last accepted native frames matched both the registered display dimensions and the scene landmarks before and after combat.

| Output | Largest sampled render-target allocation total | Largest sampled texture total |
| --- | ---: | ---: |
| 1280×720 | 149.9 MiB | 596.6 MiB |
| 1920×1080 | 241.4 MiB | 596.6 MiB |
| 2560×1440 | 417.2 MiB | 596.6 MiB |

Each run yielded three resource samples, one every 600 frames. These are observed values during one encounter. The counters omit transient peaks between samples and other allocations. Use a separate run without frame captures for timing.

The pause banner animates. The first native captures missed its reference, so the test retains rejected images and checks fresh frames with the original threshold. A timed movement order can land about 12 pixels away from the reference at 512×288. The route allows that horizontal displacement only for the destination beacon. A battle forecast, combat and victory must still follow.

1440p remains experimental. These checks leave moving-camera blur, other GPUs and sustained performance open.

### Aspect ratio checks

The [aspect replay](../../tools/native/README.md#aspect-ratio-checks) uses the same battle and 720p preset. The virtual display widens for ultrawide runs to preserve HUD detail. The 16:10 projection shifts the enemy, Move prompt and post-battle formation, so the replay uses separately reviewed local crops for those landmarks. The victory check compares the WIN lettering to avoid animated scenery around it.

All three runs passed 15 checkpoints, matched both native captures against VideoOut and exited through the stage menu. The original save files remained unchanged.

| Aspect | Presenter | Native before and after combat |
| --- | --- | --- |
| 16:10 | 1036×647 | 1280×800 |
| 21:9 | 1535×648 | 1706×720 |
| 32:9 | 2304×648 | 2560×720 |

Inspect the full frames even when the automated checks pass. At 32:9 the map has dark diagonal bands in both upper corners and parts of the combat background are black near the edges. Both sides still contain enough detailed scenery to pass the extension check. Physical ultrawide displays remain unverified.

### Paused map frame pacing

The [capture-free measurement](../../tools/native/README.md#paused-map-measurement) ran on the Defeat Hodrick map at 1280×800 with a 1036×647 presenter, virtual KWin, Linux RADV Polaris 11, VSync off and the default 60 Hz clock. After discarding the first summary following the native capture, all 12 five-second windows reported 60.0 FPS. The longest application flip interval was 17.2 ms. The map matched its verified initial frame after the hold. The replay then finished the encounter and exited normally.

Six samples showed 153.0 MiB in render targets, 459.5 MiB in textures and zero overflow chunks. The samples cover one paused scene and can miss transient peaks. Combat, scene transitions, longer sessions and physical display pacing need separate measurements.

An earlier attempt reported about 23 FPS with GPU clock readings of 214 MHz. That attempt failed its post-hold banner comparison and is excluded from the verified result. The successful run showed 1275 MHz in spot checks. Power settings were unchanged. Record clock observations when comparing runs, as the same configuration produced different results.

### Combat and resource transitions

Three fresh Linux RADV Polaris 11 runs completed the [combat profile](../../tools/native/README.md#combat-profiling) on the same English Defeat Hodrick save. Each used 1920×1080 native rendering, a 1152×648 presenter, the 60 Hz game clock, VSync off and audio disabled. All 15 route checkpoints, the additional post-sample flag check and both native captures passed. Each eight-second combat interval began one second after the combat HUD appeared.

| Run | FPS | Flip p99 ms | Worst flip ms | Host p99 ms | Native GPU p99 ms | Present GPU p99 ms | Over 25 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 60.00 | 16.965 | 17.045 | 5.323 | 4.912 | 0.569 | 0 |
| 2 | 60.00 | 16.845 | 17.008 | 4.745 | 4.916 | 0.570 | 0 |
| 3 | 60.00 | 16.875 | 17.215 | 5.355 | 4.908 | 0.570 | 0 |

These short samples cover the attack sequence. The game can still stutter during loads or transitions. Timing streams overlap and their percentiles cannot be added. These results do not cover the longer 60-second assessment per scene or physical scanout.

The most recent renderer samples at each checkpoint agreed across all three runs to 0.1 MiB. Tracked textures rose from 459.5 MiB on the paused map to 474.5 MiB at preview, 586.5 MiB during combat and 596.6 MiB at victory. They remained at 596.6 MiB through return and exit confirmation. Targets rose from 232.9 to 241.4 MiB. One encounter per fresh process cannot distinguish cache retention from a leak.

An additional 1080p pass collected the game's Linux DRM counters. Resident VRAM measured 747.6 MiB on the paused map, 763.0 MiB at preview, 883.5 MiB at both combat checkpoints and 893.6 MiB at victory and return. These figures include other allocations for the same DRM client. They cannot identify the physical placement of individual textures.

### Moving camera

The [camera probe](../../tools/native/README.md#camera-motion-comparison) used the 720p preset and normal 60 Hz clock. A right-stick probe left the castle stationary. A left-stick pan moved the castle 192 pixels left with the original filter and 206 pixels with the optional fast filter. All three stationary patches matched at zero displacement. The three moving patches matched across runs with a median horizontal offset of 14 pixels and normalized correlations of 0.967 to 0.989.

The median fast-to-original Laplacian RMS ratio was 1.000 while stationary and 0.998 during motion. This comparison found similar detail in those patches. It leaves the GPU-specific default unchanged. Different scenes, motion on a physical display and other resolutions may give different results.

### Super ultrawide presentation

On a virtual 2560×720 KWin desktop, the launcher’s 32:9 Safe settings produced a 1706×720 active image. Independent desktop captures at pause, in combat, at victory, after returning to the map and in the stage menu had exactly 427 black columns on each side. The full battle passed all 15 checkpoints and both native dimension checks. The centered mode avoids the exposed corners by using the narrower camera. Unrestricted 32:9 remains experimental. A physical monitor was unavailable.

### Repeated selection over 30 minutes

The [selection regression](../../tools/native/README.md#repeated-unit-selection) completed 180 cycles at native 1920×1080 on Linux RADV Polaris 11. Each cycle selected Alain’s unit, verified the Move command, cancelled and verified the map commands and enemy position. The initial map was confirmed at 28.42 seconds and the next stage menu at 1830.47 seconds. All 360 observations included both renderer and driver counters.

| Counter | Minimum MiB | Maximum MiB |
| --- | ---: | ---: |
| Renderer textures | 459.47 | 459.47 |
| Renderer targets | 232.91 | 232.91 |
| Resident VRAM | 747.57 | 747.57 |
| Resident GTT | 307.64 | 307.64 |
| Process RSS | 3448.74 | 3479.72 |

All 360 selection observations showed zero overflow chunks. The renderer temporarily used up to 13 overflow chunks during initial loading and three during the combat transition. Both returned to zero. Process RSS reached 3477.50 MiB at five minutes and 3479.72 MiB at ten minutes. It was still 3479.72 MiB at thirty minutes. The subsequent eight-second combat sample covered 480 flips at 60.00 FPS with a 17.182 ms maximum and zero intervals over 25 ms. The battle ended in victory and the game exited normally. The source save and fixture remained identical.

These results cover selection on one battle map. They leave travel across different maps and other hardware unverified. Landmark checks can miss brief corruption outside the sampled regions.
