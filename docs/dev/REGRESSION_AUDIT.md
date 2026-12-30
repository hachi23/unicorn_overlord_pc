# Desktop 2.0 development audit

Local checks on 30 December 2026 covered changes since v1.9.2 through desktop commit `3407756` and Android pre32 commit `c8b0539`. No release was created. The desktop runs used Linux, a Ryzen 5 2500U, RADV Polaris 11, virtual KWin displays and disposable copies of an English CUSA36381 v01.04 battle autosave.

## Wave 1–2 hardening follow-up (31 December 2026)

**102 focused Linux Python tests passed** on the working tree with the
system interpreter. The initial PATH interpreter skipped six tests.
The command below completed with zero skips.

```bash
PYTHONDONTWRITEBYTECODE=1 PYTHONPATH=tests /usr/bin/python3 -m unittest test_native_verify test_rc_evidence test_map_measurement test_pan_analysis test_save_transaction test_save_exchange test_switch_save test_stage_import test_mod_manager test_patches test_switch_mods
```

| Area | Regression coverage |
| --- | --- |
| Verification | Partial RSS observations without DRM data, optional versus required skips, blocked prerequisites, pan analysis and capture options, missing RC rows, revision checks and artifact integrity. |
| Saves | Batch conversion, slot and Load list consistency, optional global progress, interrupted directory swaps, snapshot validation and divergent local saves. |
| Mods | Gameplay compatibility without XML, attribution of multiple writers, repeated patch names, duplicate Switch translations and unsafe or oversized archive inputs. |

This run exercised test fixtures and simulated failures. It did not rebuild
the native runtime, run a live pan or battle, or repeat the earlier packaging
trials. Full campaign completion, final-stage stability, DLC gameplay and all
five physical targets remain **BLOCKED** in the [RC checklist](RC_CHECKLIST.md).
The results below belong to earlier revisions.

## Fixes and regression coverage

| Area | Finding and verification |
| --- | --- |
| Update checks | The updater previously used the first exact key while the launch panel accepted whitespace and later keys. They now share one reader. The native overlay also honors spaces and tabs when loading and saving the preference. A C++ round-trip test verifies that the last setting survives as a single entry. The one-launch [`--skip-update-check`](../PREVIEW.md) flag made zero fetch calls and the next ordinary start made one. The virtual controller turned checks off and reopened the saved preference. Cancel, Safe launch and environment locks preserve the stored choice. |
| Saves | With all ten backups present, a clock rollback could prune the safety copy made during restore. The regression test restores the displaced progress a second time. A separate trial exported and reimported a real battle save into an empty manual slot, removed it and restored the full original data byte for byte. |
| Safe launch | Malformed inherited gameplay data could abort recovery, and native gameplay overrides could stay enabled. Recovery now clears those variables and bypasses external gameplay and XML selection. The injected-error replay logged zero writes, cache bypass and a 30 FPS limit. |
| Controller profiles | A second controller could supply a binding for the active profile. Capture checks the SDL instance ID. The virtual pad test covers two connected devices, zero IDs and disconnection. Physical rumble and Steam Input remain hardware checks. |
| Audio | Explicit mono now takes precedence over the optional downmix override for 7.1 sources on mono or stereo outputs. SDL disk output tests check actual samples. The combat replay used a virtual stereo device. |
| Updates and recovery | Simulated failed copies, locked moves, interrupted installs, unsuccessful relaunches, incomplete restorations and cross-volume Linux downloads. The original audit covered recovery through process creation. See the launcher follow-up below. |
| Mods and cache | Tested archive limits, cancellation, gameplay edits and conflicts, translated patches, load order, damaged manifests, shader cache replacement and safe clearing. External hook interactions and translation conflicts within a sheet remain incomplete. |

## Phase 7 desktop conflict review

The desktop suite passed 417 Python tests and the launcher smoke check. Windows Python under Wine passed 53 focused tests. Coverage includes disabled patches, duplicate patch names, invalid selection data, native setting precedence and partial results when the review reaches its limits.

A read-only scan against CUSA36381 version 01.04 detected a synthetic XML patch writing the same bytes as a gameplay edit. Disabling the XML patch cleared the finding. The scan produced no prepared game output. This check did not launch the game or verify runtime interactions between XML and native hooks.

## Verification sequence

The [extended suite](../../tools/native/README.md#unattended-verification-on-linux) passed 13 checks on the starting native binary. It ran six battles through victory and normal exit. All 180 selection and cancellation cycles completed over about 31 minutes. None of 360 selection samples showed overflow. Process resident memory was 3,476.87 MiB at cycle 30 and 3,476.84 MiB at cycle 180. Eleven of twelve paused-map windows averaged 60 FPS. One averaged 59.6 FPS, with a worst frame of 47.2 ms. These samples cover one battle and map.

The full suite passed all ten checks both before and after the last settings fix, including 389 Python tests, the native tests, five C++ programs, 1,728 shaders, the launcher, import validation and three battle replays. On the final build, normal combat had zero clipped samples and zero buffer starvation events. The timing comparison measured 16.25 seconds at normal speed and 9.12 seconds with R2. Both known 01.04 executables and the Hong Kong build had zero missing imports. Only the English 01.04 build went through the battle route. The endurance test preceded the final native rebuild. The original save directory matched the reference copy byte for byte after testing. Testing also covered controller navigation and preference persistence for all ten launcher languages.

## Additional Linux battles

All 12 additional trials passed. They used desktop commit `316ba26` except for the packaged launcher, which included the final settings fix. Each passed all 15 checkpoints from startup through combat, victory, return to the stage and exit. Each run also checked native captures before and after combat. The medians below use periodic frame logs and can hide individual stalls. Virtual window dimensions differ from the internal render size.

| Configuration | Render size | FPS limit | Median FPS |
| --- | --- | ---: | ---: |
| Safe launch with malformed mod input | 1280 × 720 | 30 | 30 |
| Mono with downmix disabled | 1920 × 1080 | 30 | 30 |
| 16:10 with FSR 1 and RCAS selected | 1280 × 800 | 40 | 40 |
| 21:9 | 1706 × 720 | 45 | 45 |
| Unrestricted 32:9 | 2560 × 720 | 50 | 49.9 |
| 1440p | 2560 × 1440 | 30 | 30 |
| Frozen Linux launcher, offline | 1920 × 1080 | 30 | 30 |
| Anime4K selected | 1280 × 720 | 30 | 30 |

The remaining four trials repeated 1080p combat at 30 FPS. Normal speed took 15.99 seconds and R2 took 9.11 seconds. Reversing the order gave 9.31 seconds with R2 and 16.01 seconds at normal speed. Both comparisons met the requirement that R2 take at most 80% of the matched control time.

The upscaling checks confirmed launch options and larger presentation sizes. They did not measure filter quality. The 32:9 combat capture still shows gaps at the outer edges of the scenery. **32:9 Safe** centers a 21:9 view with side bars.

The packaged trial passed `--play --skip-update-check` with checks enabled, networking isolated and a marker in the staging directory. The marker survived. The game listed the installed PRIVILEGEDEMBLEM entitlement. This checks discovery only.

## Platform coverage

- **Linux** — The frozen launcher passed its bundled SDL and Tk smoke check after the build environment exposed the Python toolchain's Tcl/Tk libraries to PyInstaller. The initial local packaging attempt omitted these libraries. An AppImage distribution upgrade on a separate machine remains unverified.
- **Windows** — Windows Python 3.12 under Wine passed 125 tests, with five Linux-specific skips. The checks included file operations, save backups, launcher logic, diagnostics, mods and updates. Native Windows packaging, rendering and hardware interaction remain unverified.
- **Android experimental** — Host thermal, Java and frame-time tests passed. The thermal test compiled for ARM64. Android lint reported zero errors and 66 warnings, including five potential static context leaks flagged in the bundled SDL code. A fresh local APK build used cached dependencies and the existing ARM64 compiler payload. Verification covered signatures, version progression, ABI, alignment, assets and checksums. A fresh Android 14 emulator upgraded the published pre31 package to pre32, retained its installation time and reopened the launcher after backgrounding and cold restart. Folder and package pickers returned to the launcher on cancellation. No physical Adreno, battery, sustained thermal or Android 16 gameplay result is implied.

## Launcher follow-up for Phases 1 and 8

The local Python suite passed 413 tests. A separate virtual desktop check confirmed that a real launcher panel existed when startup was acknowledged. Under Wine, 84 selected Windows Python tests passed and four platform-specific tests were skipped. The Windows process wait also observed an actual child exit.

A local frozen Linux launcher with no game executable exercised the AppImage file replacement procedure. Removing display access forced startup to fail and restored the prior file. With a private display, the replacement confirmed startup and the folder chooser closed normally on cancellation. This test did not exercise AppImage mounting or a native Windows distribution upgrade.

Synthetic failure logs checked that a Vulkan device-loss message in the previous segment survives rotation and that a concurrent launch cannot substitute its own log in the failure dialog. No gameplay or GPU fault injection was involved.

## Phase 9 follow-up

The [two-encounter route](../../tools/native/README.md#two-consecutive-encounters) passed twice consecutively at 1920 × 1080 on the same Linux test system. Each session loaded one disposable autosave, defeated the Swordbearer, selected the Spearbearer, issued a second order, won again and exited normally. All 25 checkpoints and three native captures passed per run. A third replay passed after a rebuild as part of `tools.native.verify --progression`. All 11 checks passed, including 391 Python tests and validation of 1,728 shaders. The original saves matched the reference copy byte for byte.

The measured intervals from combat detection to the WIN banner were 15.93, 15.95 and 16.03 seconds for the first fight and 17.15, 17.40 and 15.12 seconds for the second. The banners can match after the first hit, so these intervals are unsuitable for comparing encounter speed.

Early automation attempts stopped at the changed unit menu, the movement prompt and moving scenery behind the combat banner. The route now checks the second menu and movement prompt separately and recognizes combat using both flags. Seven additional landmarks rejected every original-route frame from three runs (315 comparisons). The target check also rejected a cursor overshoot. The second return requires the changed formation and four stamina remaining.

## Limits

Both encounters take place on the Defeat Hodrick map. The stage objective remains open. The full campaign, endgame, cross-map travel, mid-battle Switch resume, every language, physical ultrawide panels, real audio routing, suspend, physical Steam Deck runtime and GPU coverage beyond this AMD system remain outside these automated results. Earlier Steam Deck verification was reported by the maintainer. This audit did not repeat it on hardware. Treat 1440p and unrestricted 32:9 as experimental. See [known issues](../KNOWN_ISSUES.md).
