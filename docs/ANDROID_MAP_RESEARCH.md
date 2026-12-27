# Android command-post map at 1080p

The [pre20 Snapdragon 888 captures](ANDROID_BATTLE_RESEARCH.md) measured 35.9 FPS at the command post. In a separate diagnostic run the original shader took a median 26.694 ms across profiled work, including 21.146 ms in 1080p passes. Two 1080p passes individually measured 8.85 and 3.97 ms. Profile their attachment traffic and draws first. The 60 Hz frame budget is 16.67 ms.

## Preserve known clear colors

The [renderer](../src/native_vk.c) cycles through targets with one RGBA8 color attachment per dynamic rendering instance. A 1920×1080 image contains 7.91 MiB of uncompressed pixels. One full read per frame at 60 FPS represents 475 MiB/s before compression or caching. This is a traffic estimate using the [Khronos attachment sample](https://docs.vulkan.org/samples/latest/samples/performance/render_passes/README.html). Actual Turnip savings require device measurements.

1. Check for a repeated, identical Android `NC_FILL` before ending an unrelated pass. In [target_get and begin_rendering](../src/native_vk.c), allocation establishes transparent black and beginning a draw pass invalidates `known_clear`. A skipped duplicate must leave the original pending fill intact. This can keep a batch open across a redundant command.
2. When beginning a pass, prefer the matching pending fill. If a previous full clear already ran and the target still has `known_clear`, reconstruct the identical four normalized channels from `clear_rgba` and use `LOAD_OP_CLEAR`. Keep flushing any unrelated pending fill before sampling. The [render area](../src/native_vk.c) spans the actual raster, so [attachment clear semantics](https://docs.vulkan.org/refpages/latest/refpages/source/VkRenderingAttachmentInfo.html) provide the destination even for partial draws and blending. Invalidate the proof on every future direct image write.

## Keep stores and ordering until proven redundant

[Dynamic rendering takes the store operation at pass start](https://docs.vulkan.org/refpages/latest/refpages/source/VkRenderingAttachmentInfo.html). Choose [STORE_OP_DONT_CARE](https://docs.vulkan.org/refpages/latest/refpages/source/VkAttachmentStoreOp.html) only if a lookahead proves that the same image receives a full overwrite before any consumer. Track the actual image through [target replacement, resolved texture bindings, loads, presentation and readbacks](../src/native_vk.c). Preserve stores across unknown frame boundaries. A sample between two clears requires the first result. A full-screen scissor alone leaves coverage, blending and channel masks unresolved.

Keep [barrier_cmd](../src/native_vk.c) for this experiment. If batching independent transfer clears, order them after earlier readers and writers, then publish writes before any dependent sample, load or copy. Repeated writes to the same image require ordering too. [Khronos synchronization examples](https://docs.vulkan.org/guide/latest/synchronization_examples.html) distinguish execution dependencies for read-before-write from memory dependencies for write-before-read and write-before-write.

## Count clipped draws before adding CPU work

[draw](../src/native_vk.c) already rejects empty target-clamped scissors before allocating records. For triangle draws with no shader side effects, count cases where the final viewport lies entirely outside the scissor. Use both endpoints of the negative-height viewport and the outward-rounded raster scissor. Preserve edge cases where rounding could touch a sample. For finer sprite culling, require verified transformed bounds for every vertex. Raw stream coordinates alone omit [clipping and viewport transformation](https://docs.vulkan.org/spec/latest/chapters/vertexpostproc.html) before the [sample scissor test](https://docs.vulkan.org/spec/latest/chapters/fragops.html).

Compare matched slot 04 captures with pass counts, loads replaced, stores preserved, GPU times, presentation intervals and image differences. Include a clear followed by sampling then blending, a replacement at the same guest address and a frame ending with a pending clear. These are proposed checks. The pre20 measurements predate these recommendations.

## Snapdragon 888 experiments

The slot 04 command post on the RMX3310 uses three consecutive passes on the same 1080p attachment. In frame 3900 they took 2.17, 3.07 and 9.70 ms. The slowest pass contains multiple shader groups, including sprite and overlay draws. The shader bound at a pass boundary alone cannot identify which draws dominate.

The combined prototype lost the Vulkan device during startup after frame 360. This single failure does not establish the cause. Further tests isolated changes in separate diagnostic APKs, alternating the baseline and candidate every 60 frames with timestamps every tenth frame. Timings include clears, passes and the presentation copy. They measure GPU work, not displayed FPS.

Restoring a flushed clear replaced two attachment loads per map frame. Across frames 3420–3899 (24 samples per path), median GPU time increased from 26.603 to 27.141 ms. The first HUD pass after composition consistently became more expensive. Keep the original load behavior.

Keeping an unrelated attachment open across duplicate clears while flushing queued draws removed one HUD pass. In the same frame range the median changed from 26.777 to 26.776 ms. This is indistinguishable from noise. The three costly map passes remained separate.

Keeping the same attachment across guest command lists, with a draw flush at each boundary, merged the three main passes. The median pass count fell from 14 to 11. Median GPU time changed from 26.746 to 26.765 ms over frames 3480–3959 (24 samples per path). Thermal status reached 3 by frame 4070, so this short run cannot establish small sustained differences.

All three experiments were removed from the production renderer. The installed pre20 APK was verified by SHA-256. The largest observed app RSS in the monitoring log was 4,200,236 KiB (4.01 GiB). This was a 12 GB handset with a process watchdog. It does not replicate system memory pressure on an 8 GB handset.

## Next measurement

The merged map work still costs about 14 ms. To locate the cost within it, split the third map pass at one draw-group boundary per diagnostic run, record the time on both sides and compare the sum with the unsplit control. Start at the change from sprites to the two-sample overlay around record 690 in frame 3900. Match shader transitions and target identity across frames because record indices move with animations. A split itself adds a store and a load. Report that overhead before attributing time to a shader. Avoid inferring overdraw solely from draw counts.

## Distortion and map layers

Splitting selected draw groups in the third map pass raised the median GPU total from 26.784 to 26.981 ms over 24 samples per path. The split path used a median 36 passes versus 14. In frame 3700 the two overlay groups at records 681 and 714 took about 0.04 and 0.02 ms. The group starting at 782 took 2.75 ms. These are group measurements with extra pass boundaries.

The composition shader uses the luminance of texture 2 to scale a procedural vertical displacement. When all RGB channels remain cleared to black the displacement vanishes. The Android path checks the vertex and fragment program pair, the resolved descriptor, target ownership and clear state before using a simpler shader. Draws against the distortion map invalidate that proof. The blur mask in slot 7 remains active.

Vulkan timestamps on the RMX3310 showed a median 3.968 ms for the original composition pass and 1.401 ms for the alternate pass. Overall GPU work measured 26.883 and 24.173 ms respectively (18 samples per path, frames 3480–3839). The diagnostic switched every 60 frames and sampled every tenth frame.

An independent build saved the contents of the destination, rendered the original, restored the destination and rendered the alternate from the same inputs. All 8,294,400 RGBA bytes matched at each of frames 3360, 3480, 3600, 3720, 3840 and 3960. This comparison covers the sampled command-post frames only.

## Map sprites

In the command-post trace at frame 4080, three shader pairs together covered about 23 million samples in a single 1920×1080 frame. Coverage includes overdraw. Hashes of the recorded constants changed across frames even when the geometry was stable, so caching drawn layers by geometry alone would risk freezing lighting.

The new path checks the exact shader pairs and requires an identity RGBA scale. It carries live contrast and brightness straight from PS10 or PS13, plus the fog color and factor from PS0 when required. The texture index and lighting travel in Vulkan push constants. A change submits the pending batch before recording the new values. Other shaders and unsupported lighting states still use the converted shaders.

| Test at the command post | Control GPU ms | Candidate GPU ms | Samples per path |
|---|---:|---:|---:|
| Fixed blur coefficients | 24.346 | 24.382 | 24 |
| Sprite parameters in the draw record | 24.290 | 19.862 | 24 |
| Texture and sprite parameters in push constants | 24.275 | 17.089 | 24 |

Each row used the new black-map composition shader for both paths. The tests alternated variants every 60 frames and sampled every tenth frame from 3480 through 3959. These are separate runs. Only the push constant version was retained. The fixed blur had no measurable benefit, and the existing kernel remains in use.

## Signed pre21 verification

SurfaceFlinger captured 1,546 presentation intervals over 30.23 seconds at the command post with the game running at native 1080p. The mean was 51.1 FPS, with a median interval of 16.66 ms and a 95th percentile of 33.37 ms. Android reported a maximum thermal status of 3. The previous pre20 run averaged 35.9 FPS over 12.25 seconds. This is a scene-specific result.

Of 90 sprite draw comparisons, 35 changed the destination, including 11 sprite draws, 11 wave draws and 13 fog draws. All 90 comparisons matched the original shaders byte for byte.

## Signed pre22 verification

Snapdragon 888, Adreno 660, Turnip, native 1080p, PC slot 04. The command post immediately after load averaged 54.4 FPS over 30.27 seconds (1,647 intervals, median 16.65 ms, p95 33.31 ms). A separate run sampled later as the map moved into night averaged 39.2 FPS over 30.20 seconds (1,183 intervals, median 16.75 ms, p95 49.85 ms). Both reported a median GPU busy fraction of 98.8% and maximum thermal status 0. Peak sampled app RSS across the runs was 3.96 GiB on a 12 GB device.

The pre21 run reached thermal status 3. The difference between builds cannot be attributed to a speedup. For future comparisons, match the time since load and test both phases. In the longer run pipeline count rose from 63 to 70 and GPU wait rose from 0.15 ms to about 5 ms while draws stayed around 1,220. Profile the extra night passes before changing shader behavior.

## Night lighting in pre23

An occlusion-query capture at the command post showed about 40 million covered samples per frame in both phases. At frame 5280 the nighttime sprite, fog and wave pixel shaders accounted for about 10.6, 7.5 and 4.1 million samples respectively. This includes overdraw and other vertex pairings. The night versions sample a second texture at a luminance-dependent coordinate.

The new Android paths match pixel shaders `0902f52e` and `76b92563` only with vertex shader `c60b2031`, and `9d491e76` only with `11023290`. PS13 carries the sprite lookup strength and row. Waves take those values from PS8 and the other lighting parameters from PS10. The fog calculation precedes the lookup. The draw batch ends before any descriptor, row, strength, color scale or fog change. Short constant blocks and unmatched shader pairs use the original renderer.

A diagnostic build saved each destination, drew the original shader, restored the destination, then drew the optimized shader. In two retained log windows, 290 full RGBA comparisons had zero differing bytes. Of those draws, 189 visibly changed the target. These checks sample three paths at the command post. They do not cover every environment. The release omits the comparison and query code.

### Paired GPU timings

A separate diagnostic on slot 04 alternated the converted night shaders and the optimized night paths every 30 frames. The first five frames of each block were excluded for queue turnover. Vulkan bottom-of-pipe timestamps bracketed the render command buffer through the display copy. Across 27 complete adjacent block pairs (675 retained frames per path), the median of block medians was 27.005 ms for the original and 19.258 ms for the optimized shaders. The median paired reduction was 7.996 ms and all 27 pairs favored the new path. The phone reached thermal status 3. The final sample showed the camera at Palavis Town. This measures GPU work on the night map, separate from the [signed APK presentation measurements](ANDROID_BATTLE_RESEARCH.md#signed-pre23-verification).

The signed release showed 37.9 FPS as dusk changed to night and 33.5 FPS under fully blue lighting on a hot phone. A 50 FPS sustained target still needs headroom for presentation and frame pacing. Next, compare the lookup cost on transparent source-alpha sprites and use draw-level timings to establish the remaining cost of the full-screen passes. Preserve the original color and alpha for other blend modes.
