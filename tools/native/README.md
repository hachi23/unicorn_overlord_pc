# Renderer tools

For working on the renderer ([docs/dev/NATIVE_RENDERER.md](../../docs/dev/NATIVE_RENDERER.md)).
Linux, run from anywhere in the repository. The older shell scripts that start the game need
`VW_GAME_DIR` (the game folder) and use `run_uo/` as the data folder; they kill a running game
first (`pkill -x vwport`). Don't pipe their output into another command: the game inherits the
pipe and the command never ends.

## Unattended verification on Linux

Run from the repository root with a fresh results directory outside the checkout.
Use the English game and fixture layout described below.

```bash
/usr/bin/python3 -m tools.native.verify "$RESULTS" --game "$VW_GAME_DIR" --fixtures "$FIXTURES"
```

- Add `--progression` to `full` or `extended` for a [second encounter](#two-consecutive-encounters) in one session. This requires seven additional private frames.
- The default `full` profile runs Python discovery, the native build and tests, five C++
  tests, shader and import validation, three battle replays and the launcher smoke test. It rebuilds
  the local development binary before Python discovery. It never calls the legacy static installer or publishes packages.
- `--profile quick` runs Python, native and C++ checks without game files.
- `--profile extended` adds 32:9 Safe, map and combat profiling, and 180 selection cycles.
  Budget at least 40 minutes on the test machine.

Read `summary.json` for progress, status, log names, timings and unverified areas. Require
both `complete` and `passed` for the selected profile. Missing required inputs and failed
checks give a nonzero exit. Keep results private because logs and screenshots may include
game content or personal paths. Reruns need a fresh directory.

**SKIP != PASS.** Only an explicitly optional SKIP (such as quick's integration
row) permits a successful suite. A required SKIP, any BLOCKED prerequisite or
a FAIL makes verification unsuccessful. A timeout or missing expected output
after launch is a failure. A missing tool before launch is BLOCKED.

For release review, use the [RC checklist](../../docs/dev/RC_CHECKLIST.md).
`rc_evidence.py` exposes `aggregate()` to verify hashed artifacts against one
clean revision. Missing or skipped mandatory gates become BLOCKED. A suite
summary alone cannot certify campaign or physical hardware coverage.

The launcher check uses a temporary home, private D-Bus, virtual KWin, Xwayland and Bubblewrap.
An SDL3 virtual controller navigates the real Tk window, changes audio and language settings,
saves them and checks persistence on reopen. The test also verifies that cancel preserves
the file after editing. All ten language settings are saved and reopened. The test focuses
Diagnostics without writing a ZIP. A separate preview test uses synthetic logs to check
controller tab navigation, cancellation and a confirmed local ZIP with edits preserved.
It also checks that the load order review displays
more than 18 rows, responds during a scan and handles cancellation and worker errors. A separate X11
disconnect check exercises the handler on the same private display. These checks need Tk,
SDL3 and X11 development headers, pkg-config, C and C++23 compilers and permission to
run Bubblewrap with a private device tree. Run it alone with
`/usr/bin/python3 -m tools.native.launcher_smoke "$RESULTS"` using an absolute path.

## Headless battle replay on Linux

Run this optional check from the repository root after building the native desktop executable. It needs Python 3.10+, Pillow, Bubblewrap, GPU access through `/dev/dri`, KWin with the virtual Wayland backend, `dbus-run-session`, Vulkan and your own English CUSA36381 v01.04 installation. The runner pins `out/vwport`, hides physical input devices and launches the real game on a private display at 720p by default with a 30 FPS cap. Mods are disabled. Audio is off by default. Use a short temporary directory path with space for shaders and prepared game data.

```bash
python3 -m tools.native.gameplay "$VW_GAME_DIR" "$FIXTURES" "$RESULTS" --timeout 240
```

Choose a **new** results directory. Keep the fixtures and results outside the repository. The runner copies only `$FIXTURES/savedata` into temporary storage. It rejects linked save entries. Each run has its own pad input file, private home directory and process groups. It leaves other running games alone.

### Resolution checks

Use `--resolution 720p`, `--resolution native` (1080p) or `--resolution 1440p`. Use a separate results directory for each run. For example, from the repository root run

```bash
for preset in 720p native 1440p; do
    python3 -m tools.native.gameplay "$VW_GAME_DIR" "$FIXTURES" "$RESULTS/$preset" --resolution "$preset" || break
done
```

At the initial pause and the first stage menu after victory, the test checks the latest VideoOut buffer dimensions and the full native display PNG against the requested size. A size mismatch fails immediately. The same scene landmarks used for the presenter must match the original reference. An animated landmark can trigger up to three new captures within one ten-second deadline. The runner saves each attempt and its comparison data, including failures. The virtual window size can differ from the render target.

The report lists elapsed seconds, mean absolute RGB differences in 8-bit channel values and sampled renderer memory counters. Only the landmark comparisons determine scene acceptance. Whole-frame differences include animation and are diagnostic. The counts are snapshots every 600 frames, so a reported maximum may miss short peaks. Check `telemetry_present` before interpreting measurements. A passing run confirms the two output sizes and the tested route. It cannot rule out dynamic blur, upscaling or defects away from the tested landmarks. Capture stalls affect timing. Use the separate timing procedure below for performance work.

### Aspect ratio checks

Add `--aspect 16:10`, `--aspect 21:9` or `--aspect 32:9` to the replay command. The default is `16:9`. At 720p the additional modes request 1280×800, 1706×720 and 2560×720 respectively. The port interprets 21:9 as 64:27 and rounds to an even width.

Presenter and native screenshots keep the entire image. The test compares the centered 16:9 region with the baseline and reports its native pixel coordinates in `center_box`. At the first pause, `extensions` reports the additional rows or columns on each side separately. A solid bar, a repeated edge or an exact two- to four-pixel stripe pattern fails the check. Inspect the full captures for distorted scenery, missing effects and misplaced UI. Pixel variation alone cannot establish that the extra area is correct.

Keep the shared reference images at 16:9. When a verified aspect shifts a unit or its Move prompt, place a separately reviewed full frame under `references/16x10/` as `paused.png`, `move.png` or `return.png` in the local fixtures. Use `21x9` or `32x9` for those modes. Only the unit or Move prompt region is taken from this frame. Other menus and the pause banner still use the common baseline. Check that the same save, camera, selected unit and outcome are visible before adding an image.

The virtual display stays 720 pixels tall and widens for ultrawide runs so the central HUD remains legible. Check `presenter_sizes` and `reference_overrides` in `report.json` for the actual window sizes and the local references used.

Use `--aspect 21:9 --safe-wide` to verify 32:9 Safe on a 2560×720 virtual desktop. The expected borderless Fit presenter is 1706×720. Presenter dumps come from before the final blit and exclude the bars. For independent checks, capture the entire **private virtual desktop** at pause, stage, combat, victory and return. Run `python3 -m tools.native.framing desktop-*.png` on those unscaled screenshots. The checker expects 427 black pixels per side and visible content in the middle. Inspect the HUD and scenery separately.

### Paused map measurement

Add `--measure` to the battle replay to remove the 30 FPS limit for the entire run. The game uses its normal 60 Hz clock. Allow an extra 65 seconds in the session deadline. For example,

```bash
python3 -m tools.native.gameplay "$VW_GAME_DIR" "$FIXTURES" "$RESULTS" --aspect 16:10 --measure --timeout 305
```

After verifying the initial paused map and native capture, the runner stops taking screenshots and sending input. It discards the next five-second summary because that interval can include a capture stall. It records the following 12 complete windows. The separate `resource_evidence` flag is true when at least three renderer samples fall inside that interval. A slower run can still yield valid frame timings with fewer samples. It then checks the paused map again before resuming the battle.

In `report.json`, check `map_measurement.scene_confirmed` and the overall `completed` flag. Each window gives application FPS, the worst flip interval in milliseconds and the configured vblank rate. The target, texture and overflow observations include first, last, maximum and change from first to last. The separate `capture_diagnostics` covers the whole run including screenshots. These observations cannot establish physical display smoothness, combat frame rates or total GPU memory usage. For per-frame percentiles use the separate timing procedure below.

### Reproducing this route

Use a local copy of the early battle autosave with the objective **Defeat Hodrick**. The game must continue from slot 0, paused on Alain's unit, with the first enemy immediately to the right. The route assumes that two short pushes to the right on the left stick target that enemy and that the encounter ends in victory. Different saves need separate routes.

Capture trusted full presenter frames with `VW_FRAME_DUMP_TRIGGER` and `VW_DUMP_DIR` during a manual run. Convert each raw file using `python3 tools/uo_raw2png.py INPUT.raw OUTPUT.png`. Save the following English 16:9 frames under `$FIXTURES/references/` using the listed names and a `.png` extension.

| Files | Visible state |
| --- | --- |
| `start`, `continue` | Title prompt, then the highlighted Continue entry |
| `paused`, `stage` | Initial battlefield, then Stage Menu with Unit Overview highlighted |
| `unit`, `move`, `ordered` | Move command highlighted, destination selection, then paused map with destination marker |
| `preview`, `combat`, `win` | Battle forecast, active combat with faction banners, then WIN |
| `return`, `system`, `exit`, `confirm` | Paused map after victory, System submenu, Exit Game highlighted, then confirmation |

The test compares UI regions across two consecutive presenter frames at each checkpoint. It also checks the slot mount, native renderer and normal exit. Review `report.json` for elapsed seconds at each milestone, `game.log` for frame statistics and `kwin.log` for compositor errors. A timeout can leave a `failed-*.png` with the last available frame. Captures and logs can contain private information. Never refresh reference images automatically after a failure.

This route covers one encounter. It does not verify an entire campaign, save compatibility across machines, physical audio or display output or sustained performance. The standard Python suite uses synthetic inputs and needs no game files.

### Two consecutive encounters

Run the additional route alone after building the native executable.

```bash
/usr/bin/python3 -m tools.native.gameplay "$VW_GAME_DIR" "$FIXTURES" "$RESULTS" --resolution native --progression
```

Use the same 16:9 autosave and shared frames. Continue from the first victory by closing the stage menu, selecting Alain again and targeting the Zenoiran Spearbearer to the right. Capture these additional full presenter frames in `$FIXTURES/references/progression/`.

| File | Visible state |
| --- | --- |
| `unit-2.png` | Move highlighted with the extra command beside it |
| `move-2.png` | Move and Adjust Route prompts over the new formation |
| `target-2.png` | Cursor on the Spearbearer with the enemy portrait and Select prompt |
| `attack-2.png` | Battle command highlighted before sending the order |
| `ordered-2.png` | Paused map showing the new destination and enemy formation |
| `preview-2.png` | Spearbearer portrait and Battle command immediately before combat |
| `return-2.png` | Paused map after the second win, changed formation and four stamina remaining |

The route reuses the combat flags and WIN banner. The verifier checks all 25 milestones in order, a single numbered save mount and three native captures. A mistargeted order must fail before confirmation. Both encounters belong to the same stage. Completing this route leaves the Defeat Hodrick objective open.

### Combat audio

```bash
python3 -m tools.native.gameplay "$VW_GAME_DIR" "$FIXTURES" "$RESULTS" --resolution native --audio-check
```

The report separates startup queue health from combat signal quality. The first five-second
main-port interval appears under `startup_audio`. It may be silent. Missing or inconsistent
counters fail the check. An empty queue sets `healthy` to false and prints a warning because
the simulated device shares the host scheduler. Check the log before attributing a dropout
to the game. The combat interval still requires a positive queue and a nonzero signal.

The command sets `mono_audio=1` in the isolated configuration, runs SDL with a dummy stereo device and
checks the eight-channel main port. It records aggregate levels and timing in `report.json`
under `combat_audio`. It saves no audio samples. The encounter must still be in combat after
10.5 seconds. The first five-second interval can overlap the transition, so the test checks
the last complete interval for signal, zero downmix clipping, a positive minimum sampled queue
and zero observed starvation. At 48 kHz with 256 frames per buffer it allows 10% deviation from
937 buffers and an eight-period maximum gap (42.67 ms). These are regression bounds for this
fixture. They cannot establish audible quality, physical device latency or music balance.

The December 29, 2026 Linux baseline recorded three empty queue samples during a silent
startup interval. The stream now starts after the first game buffer and a short silence
pad have been submitted. The first submission starts the clock. Queue sampling begins
on the next submission. On the 1,024-frame dummy device the pad grew from 256 to 1,280
frames, adding 21.3 ms of startup buffering. This is a one-time cost per port.

Six subsequent 1080p runs each had a minimum of 2,048 queued bytes and zero empty samples
at startup. All passed 15 checkpoints and exited normally. The last control run measured
950 buffers in combat, a 5.69 ms maximum gap, zero observed starvation and zero clipped samples.
Physical speakers, Steam Deck and Windows still need listening tests.

### Fast-forward comparison

The default suite runs `--audio-check` separately from a matched `--timed-control` and
`--fast-forward` pair. It requires observed R2 input and at least a 20% reduction in elapsed
combat time for this fixture. This leaves headroom below the roughly 43% reduction measured
locally while rejecting small timing differences. A failure calls for reviewing the saved
checkpoints and timing logs. It does not diagnose music processing.

With the same save and dummy stereo settings, measure from confirmed combat to the win
screen. Hold the test button from the combat checkpoint until the win checkpoint, then
release it. Check the pad log for the button mask. Use the same scene checks for every run.

| Input | Run 1 | Run 2 |
| --- | ---: | ---: |
| No button | 16.21 s | 16.19 s |
| R1 (`0x800`) | 16.24 s | 16.01 s |
| R2 (`0x200`) | 9.38 s | 9.14 s |

R2 accelerated this encounter. The times include transitions and checkpoint detection.
The fixed 10.5-second combat check exceeds the accelerated encounter, so these timing
comparisons used a separate local harness. Only one R2 run contained a complete five-second
interval after excluding the transition. The main port carried the combined mix, leaving
music-specific attenuation in [#133](https://github.com/hachi23/unicorn_overlord_pc/issues/133)
unresolved.

## Building and checking

| Tool | What it does |
|---|---|
| `build.sh` | Static build into `out/static`, copied to `out/vwport`. Removes a foreign toolchain from the environment (CC, CXX, CMAKE_SYSROOT, LDFLAGS) first |
| `check.sh [EBOOT]` | Every check that needs no game window: build, C/C++/Python tests, and with an eboot every game shader translated and checked with `spirv-val` (in a temporary folder, deleted afterwards) |
| `ns_dump.c` | The shader translator from the command line. Build: `cc -std=c11 -O2 -Isrc tools/native/ns_dump.c src/native_shader*.c -o out/ns_dump`. `ns_dump EBOOT` lists every instruction of every shader; `ns_dump EBOOT HASH` disassembles one with its header; `ns_dump EBOOT --spirv DIR` translates all (`NS_HEADERS=1`: one line per shader) |

## Running the game

| Tool | What it does |
|---|---|
| `go.sh [seconds]` | Start the game and stop at the title menu (after 42 s of boot by default). `VW_PROBE=<binary>` runs another build |
| `tour.sh MOVE OUT_DIR steps...` | From the title: Load Game, move MOVE rows from the last saved slot, load, then run each step (a `tools/uo_pad.sh` token string) and save a frame after it as `OUT_DIR/NN.png` |
| `parity.sh OUT_DIR SCENARIO [key=value...]` | The same scenario (`title`, `opening`, `options`, `load:MOVE`) with this build and a reference build (`VW_PARITY_REF`, default `out/ref/vwport_shadps4`), frames side by side in `OUT_DIR/side_NN.png`, with the RMSE of each pair. `key=value` are `vw.ini` lines for both runs; environment such as `VW_TEXT_LANGUAGE`, `VW_ASPECT_RATIO`, `VW_LANGUAGES_DIR` passes through |
| `bench.sh [seconds]` | The New Game opening uncapped (`VW_VSYNC=0`), printing the flip thread's `Frame stats` lines. `VW_PROBE=<binary>` measures another build |
| `dump.sh` | While the game runs: the next frame's recorded lists (text) and its display image (PNG) into `run_uo/drive/native/` |
| `../uo_pad.sh` | Drive the running game's pad from scripts (`cross wait800 lx=0:1500 dump`); `dump` saves the presented frame as PNG |
| `../uo_story.sh` | New Game through the prologue into chapter 1, saving frames at checkpoints |

A reference build: check out the commit to compare against (for the last shadPS4 renderer,
`0b09c1a`) in another worktree, run its `tools/native/build.sh`, and copy its `out/vwport` to
`out/ref/vwport_shadps4` here. Kill it with `pkill -x vwport_shadps4`.

Examples:

```sh
bash tools/native/check.sh ~/dumps/CUSA36381/eboot.bin
VW_GAME_DIR=~/dumps/CUSA36381 bash tools/native/parity.sh /tmp/p/title title > /tmp/p.log
VW_GAME_DIR=~/dumps/CUSA36381 VW_ASPECT_RATIO=32:9 bash tools/native/parity.sh /tmp/p/uw load:0 > /tmp/p.log
VW_GAME_DIR=~/dumps/en VW_LANGUAGES_DIR=~/switch VW_TEXT_LANGUAGE=french bash tools/native/parity.sh /tmp/p/fr opening > /tmp/p.log
VW_GAME_DIR=~/dumps/CUSA36381 bash tools/native/bench.sh 60 > /tmp/bench.log
```

## Reading the game

| Tool | What it does |
|---|---|
| `analysis/names.py HASH...` | A shader's reflection names (uniforms, buffers, inputs) from the eboot |
| `analysis/slots.py FRAME_DUMP HASH...` | For draws using a shader in a frame dump: the bound constant and texture slots |
| `analysis/show.py`, `sumfn.py`, `fsum.py` | Filters over frame dumps and Ghidra output (research aids) |
| `analysis/shaders.py`, `fam.py`, `stab.py`, `srefs.py` | The 2026-11-12 survey of the eboot's shader table and shader families (`UO_ELF` = `eboot_ghidra.elf`) |
| `VW_RE_WATCH=<vtable>:<bytes>` | Not a script: run the game with it (Linux) and every 250 ms it prints which 4-byte fields of a live object of that class changed (`src/re_watch.h`). How the battle map cursor's position was found (`src/unicorn_mouse.h`) |
| `ghidra/gh.sh Script.java out.txt [args]` | A Ghidra script, headless, on the project in `UO_GHIDRA_PROJECT` (`GHIDRA_HOME`, default `/opt/ghidra`) |
| `ghidra/*.java` | Call trees, decompilation to C, the Gnmx survey and prologue checks used to find the hooks |

`spirv-cross --version 450 --vulkan-semantics run_uo/user/native_shaders/<hash>.spv` shows a
translated shader as GLSL. `tools/re/map_addresses.py` maps addresses between two builds
(how the HK 1.05 hooks were found).

## Measure the 60 Hz frame budget

Set both `VW_FRAME_STATS=1` and `VW_NATIVE_TIMINGS=1` when starting the native renderer.
Hold a single scene for at least 65 seconds after loading, without dumps or the menu open.
Run `python3 tools/native/timings.py run_uo/drive/game.log` to summarize the last 3600
samples per stream. Use `--last 600 --through-frame 4200` for a shorter diagnostic ending
at the native frame 4200 log entry. Locate the charge in each run before choosing the frame. See the
[performance plan](../../docs/dev/NATIVE_PERFORMANCE.md) for controls.

Native covers GPU replay through the display copy. Present covers the GPU display pass
including scaling and overlay. Both use timestamp queries collected after slot reuse fences.
Flip measures the CPU interval between completed calls to PresentNative. The streams can
overlap and are sampled independently. Avoid adding their percentiles. An interval over
25 ms is a warning at 60 Hz. For other caps pass `--target-fps` to the analysis script.
It counts intervals longer than 1.5 times the target frame duration. For example,
`--target-fps 30 --last 1800` uses 50 ms for the last 1,800 samples. The runtime still
prints its own slow-flip details at 25 ms. These statistics describe presentation calls
and cannot measure physical scanout. Disable logging for
ordinary play. Unsupported queue timestamps leave the GPU streams absent.

Add `VW_NATIVE_DRAW_TIMINGS=1` to include CPU time spent inside the indexed draw
hook in the 600-frame log. This adds two clock reads per draw. Leave it unset for
frame pacing tests. Use `VW_NATIVE_PIPELINE_LOG=1` to log actual pipeline builds
during play. A first use of an already warmed pipeline only increments the count.

The optional host timing stream measures elapsed time from the first recorded list
to publication after queue submission. Record includes intervening guest work and
scheduling delays. Wait measures the frame fence. Replay includes query collection,
command generation and submission. Host measures the complete interval directly.
The tool aligns these samples by native frame number when using `--through-frame`.
A flip can belong to a different frame. Host time excludes guest work before the
first list, and does not measure physical scanout.

## Combat profiling

Run the [battle replay](#headless-battle-replay-on-linux) with `--resolution native --combat-profile` for 1080p at the normal 60 Hz clock. This enables timing logs independently of the optional paused-map hold. Repeat the same encounter at least three times. Keep game state, drivers, power settings and compositor configuration fixed.

After combat appears, the runner waits one second, then records eight seconds without screenshots or input. It checks both animated flags afterward. Require `completed` and `combat_profile.scene_confirmed` in the final report. The byte offsets delimit the sampled portion of game.log. The profiler compares total flip time to the measured duration, rejecting discrepancies over 250 ms. Each stream has its own count and percentiles. GPU timestamps may be unavailable. Loading, the transition into combat and the remainder of the fight fall outside this window.

The latest renderer sample at each checkpoint appears in `resource_checkpoints`. The renderer reports every 30 frames during profiling. Peak texture and target bytes track allocations since startup. These counters exclude other graphics allocations. On Linux, `drm_resident_mib` records separately sampled resident VRAM and GTT for the game client when available. Treat this as a partial observation. A readable `process_rss` (MiB) survives missing or inaccessible DRM `fdinfo`. Missing GPU readings are unknown, never zero. RSS measures host process memory. Avoid adding these values to renderer totals.

### Repeated unit selection

Use `--selection-cycles 3` for a short check. For a half-hour hold followed by the normal battle replay, run

```bash
python3 -m tools.native.gameplay "$VW_GAME_DIR" "$FIXTURES" "$RESULTS" --resolution native --selection-cycles 180 --combat-profile --timeout 2100
```

The route holds the unit menu and the cancelled state for at least five seconds each. It verifies the Move command on selection. On cancellation it checks the map instructions and enemy position against the previously verified pause. The animated banner changes brightness independently of the selection. Evidence is saved for the first two cycles, every thirtieth cycle, the final cycle and failures. Compare matching states after warmup using `resource_checkpoints` and `drm_resident_mib`. The latter also includes `process_rss` if available. Check for missing observations before interpreting the results. This loop exercises repeated unit selection on one map. It does not exercise overworld travel.

## Camera motion comparison

Run the pan probe separately from timing tests. Use the same fixtures as the battle replay. It takes four native captures (1280×720 by default) per run, then closes its isolated game session. The analysis needs NumPy and Pillow.

```bash
for blur in original fast; do
    python3 -m tools.native.pan "$VW_GAME_DIR" "$FIXTURES" "$RESULTS/$blur" --blur "$blur" || break
done
python3 -m tools.native.pan_analysis "$RESULTS/original" "$RESULTS/fast"
```

`--resolution` controls the capture target (720p, native for 1080p, or 1440p).
Independently, `--display WIDTH HEIGHT` sets the virtual KWin display and requests
borderless presentation. For example, append `--resolution 720p --display 1920 1080`
to **both** capture commands for 720p frames on a 1080p display. Use fresh output
directories for each pair.

Inspect the stationary, moving, just-released and settled frames. The comparison uses castle details on the Defeat Hodrick map. Check `comparable` before interpreting the moving sharpness ratio. It requires both runs to show displacement, the stationary controls to agree and multiple moving patches to match across runs. A ratio near one means similar edge energy on those patches. It cannot establish that the shaders look identical across the game.
