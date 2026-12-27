# Variable timing in Unicorn Overlord

## What would establish variable updates?

A useful test is to inspect persistent state after two consecutive 8.33 ms frames. A normal-speed animation track inside a long key should consume about 500 thousandths of a tick **on each frame**, totaling 1,000. A draw that temporarily changes the track and restores it contributes zero. Check movement and input separately before claiming variable gameplay. The [initial Ghidra trace and timing results](../NATIVE_PERFORMANCE.md#experimental-high-refresh-mode) and [runtime hooks](../../../src/probe.c) identify where to measure.

## Evidence from other ports

* **Perfect Dark PC** measures elapsed cycles and carries rounding error at two resolutions in [timing.c](https://github.com/perfect-dark-pc-port/perfect_dark/blob/a4b58e6dd14d5842d588e9841efa8bceb8b86fc3/src/game/timing.c#L35-L64). Its [level update](https://github.com/perfect-dark-pc-port/perfect_dark/blob/a4b58e6dd14d5842d588e9841efa8bceb8b86fc3/src/game/lv.c#L2183-L2195) derives fractional 60 Hz units from quarter ticks and carries the remainder for integer counters. [Turning acceleration](https://github.com/perfect-dark-pc-port/perfect_dark/blob/a4b58e6dd14d5842d588e9841efa8bceb8b86fc3/src/game/bondmove.c#L349-L430) consumes fractional time. This is a useful pattern for preserving script counters while updating continuous movement more frequently.
* **Unleashed Recompiled** bounds elapsed time and adjusts camera smoothing separately from simulation speed in its [timing hooks](https://github.com/hedge-dev/UnleashedRecomp/blob/4d0ca156021e67ff9412d0ec3c1beb34bcee5b8a/UnleashedRecomp/patches/fps_patches.cpp#L42-L105). The same port [retains a fixed step for a boss, handles a particle threshold and scales a per-frame transform](https://github.com/hedge-dev/UnleashedRecomp/blob/4d0ca156021e67ff9412d0ec3c1beb34bcee5b8a/UnleashedRecomp/patches/fps_patches.cpp#L140-L210). Search for independent increments, comparisons and smoothing factors even after finding the main clock.
* **Bloodborne on PS4** has a [120 FPS preset](https://github.com/shadps4-emu/ps4_cheats/blob/c0744c3aa4404e394c0f666e7876e2661e8e440f/PATCHES/Bloodborne.xml#L986-L995) and a separate [uncapped patch](https://github.com/shadps4-emu/ps4_cheats/blob/c0744c3aa4404e394c0f666e7876e2661e8e440f/PATCHES/Bloodborne.xml#L2324-L2331) whose authors warn that timestep corrections vary with fluctuating rates. Test slow sections at their actual cadence.

## Proposed checks for CUSA36381 v01.04

1. Trace writes to track offset `+0xb8`, reads of owner speed `+0x260`, and key transition callbacks. Use one monotonic interval per scheduler invocation. Accumulate elapsed nanoseconds multiplied by 60,000 and carry the division remainder modulo one billion. At 90 Hz a full second must consume 60,000 units. Rounding every frame to 667 would add 30 units per second. Preserve pause, local speed and intentional slow motion.
2. Verify a key crossed by a long frame fires its event once and carries excess elapsed time into the next key. Check zero-duration keys, loops and destruction during callbacks. Track any fractional residue per object only while that object lives.
3. Compare steady 60, 90 and 120 Hz with alternating 8.33 and 25 ms frames. Log actual interval, persistent track position, camera displacement, input edges and event counts. Use a short tap between two original ticks and verify a single action. Check pause and resume for a jump.
4. Replay the opening charge and first battle. Compare elapsed time at identical script markers, attack order, damage, victory and audio cue offsets against the default run. Report each subsystem independently. Matching startup duration alone cannot establish correct combat timing.

## Implemented scope

On CUSA36381 v01.04, set `VW_VARIABLE_FPS=120` with the menu FPS limit off and the vblank setting at its default. The integer sets the requested vblank frequency from 61 through 240 Hz. Remove it to disable the experiment. It takes precedence over `VW_HIGH_REFRESH`. The loader checks the build and call sites before enabling any hook. The original game files stay unchanged.

The following offsets are relative to the v01.04 image, from read-only Ghidra analysis of the local executable. See [loader](../../../src/probe.c), [clock](../../../src/unicorn_refresh.h), [track updates](../../../src/unicorn_tracks.h) and [tests](../../../tests/test_unicorn_refresh.c).

| Subsystem | Timing and evidence |
|---|---|
| Scheduler | The call at `0x41d54` enters `0xaae0`, which dispatches controller reads and the five object passes once per whole step. The monotonic clock carries the fractional remainder between calls and bounds catch-up to 50 ms. A longer stall loses time. |
| Sprite tracks | At `0x1a016` the caller supplies the speed from owner offset `+0x260`. The game function at `0x16c00` subtracts that amount from track offset `+0xb8`. If a whole step stays inside the key, the hook partitions it using elapsed time. The draw call at `0x1a312` commits any newly due portion through the engine before sampling. The next update finishes any outstanding portion if the track was hidden. Collisions use the original update. Identity or key changes discard outstanding work. |
| Discrete events | A step that can cross a key stays whole. The engine dispatches key callbacks and loops. Speed changes take effect on the next whole update. The owner's aggregate clock, fades at `+0x228` through `+0x22c`, combat events, scripts and scripted camera logic remain on whole steps. A one-tick key can still repeat. |
| Map cursor | The stick path at `0x45697d` calls `0x457980`. It smooths velocity at `+0xc0` toward the target with parameter `0x70b` or `0x70c`, then adds it to position at `+0xa0`. The hook uses a fractional power for velocity decay and a geometric sum for displacement. It checks the live cursor and previous position before continuing with the last target on an intermediate frame. The draw method at `0x457590` reads those coordinates directly. The release threshold, map edges and changes in input can affect the path. |
| Input | [Host polling](../../../src/runtime_pad.c) retains short digital presses for the next logic tick. Touch and analog triggers are excluded. Guest processing at `0x1d750` increments held counters per call, so it stays on whole ticks. Stick targets and the camera can lag intermediate cursor motion. |

### Verification boundaries

The synthetic tests cover constant target motion at 61–240 Hz, variable intervals alternating between about 8.33 and 25 ms, a one-second stall, duplicate samples and a hidden track crossing a key. They do not establish timing parity for arbitrary scripts. With `VW_FRAME_STATS=1`, the variable diagnostics count scheduler calls, persistent changes to track time and actual cursor coordinate changes. The engine can run multiple scheduler calls per submitted frame. Use flip intervals for application FPS. Monitor scanout and distinct displayed poses require separate measurements.
