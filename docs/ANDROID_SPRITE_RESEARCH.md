# Sprite shading on Adreno 660 with Turnip

## Simplify the light and tone samples

The [native renderer](../src/native_vk.c) clamps both sampler LOD bounds to zero, including the fallback sampler, and leaves anisotropy disabled. [Khronos specifies that a zero maximum LOD always selects the magnification filter](https://docs.vulkan.org/refpages/latest/refpages/source/VkSamplerCreateInfo.html). A single mip alone would not guarantee this. Even when minification and magnification filters differ, explicit level zero preserves the current filter choice.

In [both sprite variants](../gpu/platform/shaders/sprite_tone.frag), keep the base texture fetch before the alpha test. Use a single explicit level-zero fetch per remaining lookup, retaining the nonuniform descriptor qualifiers. This removes the need to branch between implicit and explicit sampling or compare sampler keys on the CPU. Revisit this if the renderer enables mipmapping or anisotropy.

A transparent fragment can return while its neighbors continue. [Vulkan derivative rules](https://docs.vulkan.org/spec/latest/chapters/shaders.html#shaders-derivative-operations) make implicit derivative results unreliable in divergent control flow. Explicit LOD avoids depending on those derivatives after the return.

## Preserve the blend result

Keep the exact zero-alpha check after tint and restrict it to blend word `0x61010504`. The [renderer’s blend translation](../src/native_vk.c) and [Vulkan blend equations](https://docs.vulkan.org/spec/latest/chapters/framebuffer.html#framebuffer-blending) give RGB = source RGB × source alpha + destination RGB × (1 − source alpha), and alpha = source alpha + destination alpha. Returning transparent black therefore preserves both destination terms for finite colors. A positive threshold could change faint sprite edges.

## Measure before expanding

Compare the [mounted knights and courtyard windows](ANDROID_CLEAR_RESEARCH.md) at the same resolution and effects settings. Record median and p95 GPU time and compare matched frames, including translucent edges and lit sprites. Removing shader branches alone establishes no device speedup.

For a separate experiment, count draws with exactly zero tone strength. For finite inputs the [tone expression](../gpu/platform/shaders/sprite_tone.frag) then returns the lit or unlit base unchanged. If common, test skipping the dependent lookup for those draws and measure whether the branch pays for itself.

## Snapdragon 888 results for pre19

The Android build retains the pre18 fragment shader. Only the CPU eligibility test changed. The source-alpha blend guard now suffices because both sampler constructors clamp LOD to zero. The previous comparison read up to two sampler keys and compared filter bits on every eligible draw. In the two windows below, the counter recorded zero changes in eligibility across 659,578 sprite draws. The CPU change therefore has no expected GPU benefit in these samples.

Each diagnostic build alternated its candidate with the pre18 shader and flag every 15 frames on the same RMX3310 running Turnip. Vulkan timestamps sampled every fifth frame. The mounted knights window used frames 2730–3269 (54 samples per variant) and the courtyard used 4050–4379 (33 each). Values are median / p95 GPU milliseconds per frame, including presentation copy. Compare within rows. Different frames, changing temperature and clock speeds limit the precision of these comparisons.

| Candidate | Knights pre18 | Knights candidate | Courtyard pre18 | Courtyard candidate |
|---|---:|---:|---:|---:|
| Explicit level zero on both paths | 18.05 / 20.35 | 18.53 / 20.55 | 11.37 / 13.86 | 11.61 / 15.36 |
| Same plus grouped sprite reads | 17.61 / 20.03 | 18.71 / 20.77 | 10.93 / 12.57 | 11.73 / 12.93 |
| Skip lookup at zero strength | 17.79 / 21.42 | 18.02 / 20.25 | 11.74 / 13.28 | 11.77 / 12.56 |
| CPU eligibility only | 17.69 / 20.29 | 17.86 / 20.24 | 11.70 / 18.19 | 11.46 / 13.94 |

The first two candidates increased median GPU time in both scenes. The third found zero eligible draws among 22,755 sprites sampled every 30 frames. All three shader edits were dropped. The final comparison shows mixed timing and establishes no frame-rate improvement.

The knights run still spends a median 13.31 ms in 1920×1080 passes and 3.13 ms in 640×360 passes. The next useful measurement is how many pixels each sprite batch actually shades, especially where several translucent sprites overlap. Timing alone cannot establish how much of that work can be removed safely.

In the CPU-only candidate, 43 of 54 sampled knights frames exceeded the 16.67 ms GPU budget. Each had five 1080p passes. The longest took a median 9.57 ms and accounted for a median 74.1% of the 1080p work. In 48 frames it was the second pass, and in six it was the first. The reported shader ID is the state at the end of the pass. A pass can contain many different shaders, so assigning its full cost to that ID would be misleading.

## Signed release run

The uninstrumented APK ran at 1920×1080 with the existing reduced-resolution effects setting. Three approximately 12-second SurfaceFlinger captures measured 39.9 FPS in mounted knights and 48.1 and 57.3 FPS in the courtyard. The corresponding p95 presentation intervals were 33.48, 33.45 and 17.14 ms. In the courtyard the battery read 41.5–41.7 °C and the prime CPU frequency limit was 1.90 GHz, compared with 2.27 GHz in the earlier warm pre18 run. These conditions prevent attributing the variation to the CPU change.

Final process RSS was 4,708,556 KiB on the 12 GB device. The memory watchdog did not trigger. This run does not reproduce an 8 GB device's system memory pressure. Visual verification was limited to spot checks, with no pixel comparison for newly eligible draws, world map or battle test.
