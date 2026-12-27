# Unicorn Overlord Android battle test

The phone is a Realme RMX3310 with a Snapdragon 888, Adreno 660, Turnip and 12 GB RAM. The renderer uses 1920×1080 with the existing reduced-resolution effects setting. The watchdog monitors resident memory, so this test does not reproduce all the memory pressure of a physical 8 GB device.

## Save compatibility

The phone had global data and no campaign saves. PC CUSA36381 slots 0, 1, 2 and 4, their metadata and the corresponding PC save index were imported. The phone's global data was preserved in its app files under phone-global-backup20. The slot files and index were verified by SHA-256 before use. No save data is bundled in the release.

## What blocked combat

The old runtime stopped at an uncompiled vector routine while loading units. A native implementation reads growth and difficulty data from the user's image and checks the code fingerprint before use. A host comparison of 436,800 combinations matched all 21 outputs of the PC routine. This covers levels 0–51, job indices 0–59, five difficulty modes and seven modifier groups, using selected pairs of growth types. Additional cases checked the positive-ID override, default group for types 3 and 4, and forced difficulty. The comparison does not cover every possible character or mod.

Three functions contain masked loads in a branch that requires a list of at least 32 entries. The largest count in the 194-row table was 13. The runtime checks the table and code fingerprints at initialization before selecting the existing compiled short-list paths. Unsupported layouts retain normal fallback handling. Android now sends fatal dispatch diagnostics directly to logcat before exiting.

## Timing method

Frame rates come from consecutive SurfaceFlinger presentation timestamps on the game's SDL surface. GPU busy readings are device-wide. Timestamps inside Vulkan diagnostic builds measure GPU work and do not measure presentation cadence.

At the command post in slot 04, The Unicorn Ring, the initial 12.19-second window presented 438 intervals at 35.9 FPS with 33.40 ms p95 and 99.8% median GPU busy. Thermal status reached 3. Around this interval the renderer reported 1,221 draws per frame, 2.98 ms of CPU replay and 15.58 ms waiting for the GPU. The command post was first measured after correcting unit initialization and before enabling deployment.

## Combat measurements

After deploying Alain and engaging the Zenoiran unit, two timed captures covered Lean Edge and Smash, including the active and passive skill tutorials. Both captures reached Android thermal status 3. The prime CPU frequency limit was 1.67 GHz and battery temperature ranged from 43.3 to 43.7 °C. The 49.31-second combat-scene sample averaged 53.6 FPS across 2,642 intervals, with the tutorial pauses included. It overlaps the shorter windows.

| Window | Duration | FPS | p95 interval | Median GPU busy |
|---|---:|---:|---:|---:|
| Lean Edge | 9.20 s | 53.6 | 33.32 ms | 74.6% |
| Smash | 10.03 s | 53.5 | 33.34 ms | 72.8% |

One memory snapshot in combat measured 4,821,876 KiB resident (4.60 GiB). The watchdog did not trigger. A six-second sample at the battle menu and transition dipped to about 16 FPS while the GPU was busy above 99%. The transition needs its own profile.

Combat had about 2,200–2,350 submitted draws per frame, roughly 3 ms of CPU replay, and under 0.06 ms waiting for the GPU in nearby runtime samples. CPU recording, guest execution and presentation timing merit separate measurements. These measurements predate the final CPU changes. GPU occupancy alone cannot identify which CPU work is on the critical path.

## Changes after the first captures

The renderer now sets the 32 default constant addresses once per command list and copies the resolved block into each draw. Explicit unbinds restore the current frame's zero buffer. Tests cover binding, unbinding and the change in buffer address between frames. The CPU checks the full unit initialization fingerprint once at image registration. No changes were made to game timing, resolution, effect settings or stat tables.

## Blur experiment on the command-post map

A diagnostic build alternated the existing loop and a loop issuing four texture samples per iteration every 30 frames. Both kept the same 13 or 25 compact taps and accumulation order. Frames 3600–5039 gave 72 samples per variant, one every ten frames. A system USB dialog was visible at the end of the run. These are GPU measurements, with the game continuing to render.

| Median GPU cost | Original | Four at a time |
|---|---:|---:|
| 960×540 blur passes | 5.104 ms | 5.114 ms |
| 1920×1080 passes | 21.146 ms | 21.067 ms |
| All profiled work | 26.694 ms | 26.643 ms |

The four-sample version did not reduce the time spent in the blur passes. The mean difference across 24 neighboring blocks was only 0.034 ms per frame overall. The release retains the original shader. Among the 57 original-loop frames with 14 passes, one 1080p pass took a median 8.85 ms and another after the blur took 3.97 ms. Those two passes warrant draw-level profiling. Neither pass can be attributed to a single shader from its end marker.

## Signed pre20 verification

The release APK was installed on the same phone, its SHA-256 matched the local file, and slot 04 was loaded again. The game reached the same encounter with the original blur shader and the final CPU changes. The monitoring script ran alongside SurfaceFlinger captures. These are short samples including tutorial prompts and some screenshot capture overhead.

| View | Duration | FPS | p95 | Median GPU busy | Max thermal status |
|---|---:|---:|---:|---:|---:|
| Command post | 12.25 s | 35.9 | 33.56 ms | 99.7% | 0 |
| Lean Edge | 12.24 s | 54.2 | 33.33 ms | 72.8% | 3 |
| Smash | 10.14 s | 54.2 | 33.33 ms | 72.9% | 3 |

The overlapping 01:29:08–01:29:44 IST interval on December 14 in release-fight.csv contained 1,947 presentations over 35.95 seconds at 54.2 FPS. The process used 4,802,604 KiB RSS (4.58 GiB) in one combat snapshot. The two short combat samples were 0.6–0.7 FPS above the earlier development run. Different clock limits, temperatures, tutorial timing and sampling windows mean the difference cannot be attributed to the code changes. The map remains GPU-bound even when cool. Sustained 60 FPS remains unmet.

The APK contains neither the benchmark instrumentation nor the PC save files. The imported PC index remains active on the test phone. The original global data is backed up both on the phone and in out/battle20/phone-global. The PC save files were left intact.

## Signed pre23 verification

The signed Android build ran on the same RMX3310 with Turnip at native 1080p. Slot 04 loaded The Unicorn Ring. After deploying Alain and moving him to the Zenoiran unit, the 32.25-second encounter sample captured 1,698 presentation intervals. It includes the Lean Edge and Smash animations, the active and passive skill tutorial overlays, and the overhead from capturing screenshots.

| Scene | Seconds | Average FPS | p95 ms | GPU busy | Battery °C |
|---|---:|---:|---:|---:|---:|
| Day at the command post | 30.23 | 52.0 | 33.38 | 91.9% | 41.6–42.3 |
| Dusk into night | 30.26 | 37.9 | 33.48 | 99.6% | 42.7–43.3 |
| Blue night lighting | 20.29 | 33.5 | 33.50 | 99.7% | 43.4–43.9 |
| Lean Edge and Smash | 32.25 | 52.6 | 33.37 | 76.3% | 44.5–44.7 |

All four windows reached thermal status 3. The earlier pre22 night measurement of 39.2 FPS had thermal status 0 with battery temperature under 31 °C. The two measurements cannot isolate the effect of the new shaders. A 3-second window during the transition into combat reached 20.8 FPS. The battle average excludes this transition. The peak sampled app RSS was 3.91 GiB on a 12 GB handset with an RSS watchdog. The optional audio meter was enabled for this run.
