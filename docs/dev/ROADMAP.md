# Native port development

Desktop v1.9.3 integrates the post-v1.9.2 quality-of-life, safety and renderer stability work into `main`. Android pre32 builds on experimental pre31. Relative to their shared ancestor fb110cc, the released branches changed 111 and 174 paths respectively. Review shared save conversion, mod tools, Vulkan presentation and settings changes individually. Keep Android lifecycle, ARM64 compilation and desktop packaging separate.

## 2.0 release evidence

Automated tests cover the opt-in R2 toggle, portable `.uosnap` export and import with conflict confirmation, staged game installation, interrupted save recovery and updater cleanup after a confirmed `COMMITTED` marker. Physical device checks and a complete campaign remain open.

[`rc_evidence.py`](../../tools/native/rc_evidence.py) requires a clean candidate, no unresolved campaign blockers and a passing report for every campaign gate (C01–C12) and hardware target (Linux AMD, Windows NVIDIA, Windows Intel, Steam Deck OLED and Android pre32). Each pass must match the full candidate commit, record a clean tree and supply artifacts whose SHA-256 hashes verify. Missing or skipped mandatory checks block release.

The [regression audit](REGRESSION_AUDIT.md) records tested builds, fixes, gameplay results and the remaining hardware checks.

| Phase | Development preview | Remaining acceptance work |
|---|---|---|
| 0. Repository and releases | Checks, package smoke tests, tagged drafts, pinned Android inputs | Reviewed integration into main and full clean Android dependency build |
| 1. Reliability | Two-failure recovery prompt, isolated graphics settings, cache bypass, run-specific crash reports and Vulkan device-loss guidance | Reproduce hardware issues, run longer stress tests and investigate device-loss recovery |
| 2. Saves | Slot archives, backups, duplication, repair, map recovery, mixed-case Switch backup discovery and map name conversion counts | Direct battle resume, cross-device validation and further name coverage |
| 3. Android | Opt-in thermal pacing in the separate pre32 branch | Device measurements, Android 16 startup, memory pressure and signing migration |
| 4. Steam Deck | Controller-operated saves, presets, launcher and overlay feedback, automatic button, stick and trigger profiles by SDL model | Suspend, battery comparisons, combat rumble and Steam Input device testing |
| 5. Rendering | Vulkan caches and recovery, FSR, Anime4K, high refresh, [resolution and aspect checks](NATIVE_PERFORMANCE.md#battle-output-checks), 32:9 Safe, [combat timings](NATIVE_PERFORMANCE.md#combat-and-resource-transitions), camera comparison and [30-minute selection test](NATIVE_PERFORMANCE.md#repeated-selection-over-30-minutes) | Physical ultrawide sign-off, unrestricted 32:9 edge gaps and cross-map travel coverage |
| 6. Audio and accessibility | Desktop Access tab, opt-in mono, language file hints, keyboard binding removal, mouse capture fixes and [combat audio checks](../../tools/native/README.md#combat-audio) | Fast-forward music isolation, physical audio devices, controller navigation and in-game language coverage |
| 7. Modding | Profiles, minimum versions, native hook precedence, [gameplay, external XML, archive and JSON entry overlap review](../MODDING_GUIDE.md#reading-a-conflict-report) | Runtime interactions between XML patches and native hooks, whole-sheet translation analysis, tooling and Android parity |
| 8. Launcher | Recovery, saves, graphics, controller-driven language persistence, controller-operated diagnostics review, ZIP export, translation templates, file inventory and [update rollback through launcher initialization](../PREVIEW.md#update-recovery) | Integrate remaining authoring utilities, verify distributed package upgrades and assess failures after launcher initialization |
| 9. Full-game verification | [Unattended Linux checks](../../tools/native/README.md#unattended-verification-on-linux) for imports, shaders, controller navigation, normal and accelerated battle replays, and [two consecutive encounters](../../tools/native/README.md#two-consecutive-encounters) | Finish the stage, verify map transitions, complete the campaign and DLC, test endgame and clean upgrades, and verify physical hardware before v2.0 |
| 10. Future targets | Research only | Revisit experimental platforms after the core releases are stable |

See the [preview guide](../PREVIEW.md), [known issues](../KNOWN_ISSUES.md) and [release procedure](../RELEASING.md).
