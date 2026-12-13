# Android Vulkan clear costs on Snapdragon 888

## Device finding

A Snapdragon 888 trace showed 36 sampled clears of the same 3840×2160 offscreen image and no sampled draws to that image. In frame 3000 the [pre17 replay code](../src/native_vk.c) issued clears of seven different images before returning to a different 1080p target. A larger queue of pending clears would still have to commit those seven before that pass. I kept the existing single pending fill and tracked the last known clear color on each live target instead.

The renderer initializes each new image to transparent black, including a replacement allocated at an existing guest address. Each full fill records its packed color. The next render pass writing the image invalidates that information before its first draw. A repeat fill of the same color can be omitted because the first fill is still queued or has been recorded. Reads, including presentation and screenshots, do not change the image. This relies on [all target writes going through allocation, NC_FILL or begin_rendering](../src/native_vk.c). Any future direct writes must also invalidate the tracked color.

## GPU measurements

Two diagnostic APKs used identical Vulkan timestamp queries every 30 frames, with pre17 and pre18 renderer code respectively. Both used the 1080p raster with the existing lower-resolution effects option. The exported timing CSV covers frames 2730–3270 and 4050–4380. Each row below gives independent medians in milliseconds.

| Scene | Samples per build | Pre17 clears | Pre18 clears | Pre17 renderer | Pre18 renderer |
|---|---:|---:|---:|---:|---:|
| Mounted knights | 19 | 0.909 | 0.105 | 18.681 | 17.526 |
| Courtyard | 12 | 1.149 | 0.145 | 11.742 | 11.676 |

Frame 3000 skipped nine identical clears. GPU timestamps include intervening synchronization and exclude the Android presenter. These are separate runs with different animation timing and device temperatures. The clear savings are measurable, but the courtyard totals illustrate why they do not directly predict displayed FPS. The release has no timestamp queries or per-image logging.

## Evidence and limits

The pre16 device measurements show standalone clear time falling from 1.07 to 0.91 ms in the mounted-knights scene and from 1.33 to 1.15 ms in the courtyard after folding one clear. Clocks and animation varied. The earlier 19.45 ms renderer median exceeded the 60 Hz budget by 2.78 ms. Clear time alone cannot explain that gap. Pre17 reduced draw counts but did not establish a sustained FPS gain.

[The Khronos tile rendering guide](https://docs.vulkan.org/guide/latest/tile_based_rendering_best_practices.html) explains how an attachment clear can initialize the tile directly and avoid reading previous pixels. [Mesa's Adreno architecture notes](https://docs.mesa3d.org/drivers/freedreno.html#hardware-architecture) describe both tile mode and direct system-memory rendering. The driver may choose either, so measure the complete pass and standalone clear times together.

## Correctness checks

The [renderer tests](../tests/test_native_memory.c) check repeated identical fills, changing one channel, an intervening render pass, an unrelated pending fill, a folded fill and image replacement. The desktop path still issues explicit clears. A future implementation using partial regions, additional layers or mips must track those separately. See the [Vulkan load operation reference](https://docs.vulkan.org/refpages/latest/refpages/source/VkAttachmentLoadOp.html) and [Khronos attachment sample](https://docs.vulkan.org/samples/latest/samples/performance/render_passes/README.html).

## Signed APK results

SurfaceFlinger measurements on the 12 GB Snapdragon 888 RMX3310, native 1920×1080 raster, pre17 effects settings, 12-second windows.

| Capture | First run FPS | Repeat FPS | Repeat p95 |
|---|---:|---:|---:|
| Mounted knights | 42.5 | 48.4 | 33.46 ms |
| Courtyard 1 | 44.6 | 56.2 | 33.31 ms |
| Courtyard 2 | 57.4 | 58.0 | 16.91 ms |

The repeat followed a longer cooldown. Total RSS was 4,716,668 KiB at the end of that run. Pre17 measured 44.1 and 48.3 FPS in the same heavy scene. These short samples establish no sustained frame-rate gain. The memory tests passed in desktop and mobile configurations and with address and undefined-behavior sanitizers. Visual checks were limited to spot checks. No pixel-identical replay, physical 8 GB, world map or battle verification was performed.
