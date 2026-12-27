# Variable FPS handoff · 21 December 2026

Paused at the user's request to focus on default native Vulkan performance. Changes are in the working tree. No release or commit was made. Preserve other renderer, launcher and runtime edits when resuming.

## Reproduce

Use Linux Release `out/static/vwport`, CUSA36381 v01.04, native renderer, FPS limit off, 60 Hz default vblank, 1280×800 internal and Mailbox. The benchmark GPU was Vega 8 (RADV RAVEN). Set `VW_VARIABLE_FPS=120` and `VW_FRAME_STATS=1`. Remove both `VW_VARIABLE_FPS` and `VW_HIGH_REFRESH` for normal play. A standalone vblank increase accelerates gameplay. No game files were patched.

- `VW_HIGH_REFRESH=90` or `120` runs fixed 60 Hz logic with temporary animation samples.
- `VW_VARIABLE_FPS=61…240` takes precedence. It persists elapsed-time changes to eligible sprite tracks, stick-driven cursor motion and cursor-follow camera movement. Digital host buttons are sampled between ticks. Game consumption, scripts, attacks, key boundaries and most other systems still use whole ticks. Free pan, scripted camera paths, particles and audio sync need separate work.
- See [research and timing model](VARIABLE_TIMING_RESEARCH.md), [benchmarks](../NATIVE_PERFORMANCE.md#variable-timing-experiment), `src/probe.c`, `src/unicorn_refresh.h`, `src/unicorn_tracks.h`, `src/runtime_pad.c` and `tests/test_unicorn_refresh.c`. The loader validates call sites in memory. Shared helper 0x3cf4ea must only use scaled timing after the cursor-follow clamp at 0x3cbeaa. The view builder 0x3cc420 calls 0x2799c0, which consumes shake timers. Skip frozen views and active shake channels. Read-only Ghidra project is in ~/uo_re2/ghidra-project.

## Last result and next check

Before the camera hook, startup took 22.516 s and the charge 13.683 s. First battle reached victory at 65.44 FPS over 30 s with 20 intervals above 25 ms. Default had two. With the camera prototype, startup took 22.517 s and the charge 13.700 s at 76.35 FPS. All 111 observed intermediate camera moves changed the view corners. That proves changes to engine state only. The wall-clock pad sequence missed the selection, so the camera build has no verified battle result. The older default build also occasionally missed this route. No cause established. A later guard revision built and passed the C/C++ tests, shader validation and 222 Python tests. It needs a fresh live run. The interrupted camera process was stopped during handoff.

1. Compare the same map start at 60, 90 and 120 Hz using input changes aligned to game ticks. Record cursor X/Z, camera target, view corners and selected unit. Compare camera on/off with identical stick samples before attributing the miss. The prior Linux script was /tmp/uo-play-var2.sh and logs were /tmp/uo-{var2120,cam120}.log. Temporary files can disappear.
2. Confirm Ilenia and Valmore by capture before starting the timer. Compare attack order, damage and victory, pauses, slow frames and short digital taps. Check for drift during shake and camera mode changes. Keep the experiment opt-in.
3. Rebuild with `ninja -C out/static -j3 vwport`, run `bash build.sh --test` and `python3 -m unittest discover -s tests -q`. Steam Deck and Windows remain unverified.
