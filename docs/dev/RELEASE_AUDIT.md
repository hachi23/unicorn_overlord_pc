# PC RC2 and experimental Android pre29 issue review

Reviewed 22 open reports on December 15, 2026. This records local evidence. GitHub issue states are unchanged.

## Implemented or available

- [#137](https://github.com/hachi23/unicorn_overlord_pc/issues/137) and [#128](https://github.com/hachi23/unicorn_overlord_pc/issues/128). CUSA36381 01.04 on PC accepts the tested True Overlord and Smart Enemies exports and the known Imperfect Preview hook. Confirm 1,856 or 6,894 writes respectively in the log. A zero count for loose files alone says nothing about executable writes. Test each overhaul separately. Campaign behavior still needs playtesting.
- [#132](https://github.com/hachi23/unicorn_overlord_pc/issues/132). The save importer translates recognized Switch name keys. Back up existing imports before using the repair command in SWITCH_SAVES.md. Unknown names and names exclusive to archives can still be missed. The reported stage needs a retest with the original save.
- [#136](https://github.com/hachi23/unicorn_overlord_pc/issues/136). 1440p is experimental. Both RC2 packages read render_resolution=1440p in vw.ini. Fresh native source builds also have the menu entry. Both rendered 2560×1440 during local checks, Windows under Wine. Check foreground blur on the battle map before keeping this setting.
- [#131](https://github.com/hachi23/unicorn_overlord_pc/issues/131). Both desktop packages include native and shadPS4 renderers. Choose the renderer in settings, then restart.
- [#130](https://github.com/hachi23/unicorn_overlord_pc/issues/130) and [#14](https://github.com/hachi23/unicorn_overlord_pc/issues/14). Select 16:10 for more vertical view, 720p or 900p for lower GPU cost, and Xbox for controller icons. After setup the launcher starts the game automatically.
- [#129](https://github.com/hachi23/unicorn_overlord_pc/issues/129) and [#42](https://github.com/hachi23/unicorn_overlord_pc/issues/42). Android arm64 Adreno is available for experimental testing. No general ARM Linux claim or sustained 60 FPS guarantee.
- [#72](https://github.com/hachi23/unicorn_overlord_pc/issues/72). The port uses the supplied dump with the full content profile. No chapter-one limit in that profile. A complete campaign has yet to be verified here.
- [#57](https://github.com/hachi23/unicorn_overlord_pc/issues/57) and [#51](https://github.com/hachi23/unicorn_overlord_pc/issues/51). Select the text language in settings. Put each mod in its own data/mods folder. Language packages go in data/languages. Switch title IDs alone cannot establish compatibility. See the PC modding and language guides for supported builds.
- [#50](https://github.com/hachi23/unicorn_overlord_pc/issues/50). Open the overlay with Insert and select Controls to view or rebind keys. Bindings persist in vw.ini.

## Retest or reproduction needed

- [#117](https://github.com/hachi23/unicorn_overlord_pc/issues/117). Three older logs showed GPU allocation failures and one showed vertex buffer exhaustion. The current renderer includes memory and vertex allocation changes. The original scenes under the same GPU pressure remain unverified.
- [#35](https://github.com/hachi23/unicorn_overlord_pc/issues/35). The Windows launcher detects a leftover game process holding guest memory. Save progress in any active game before ending it. A fresh run log is needed if the error persists.
- [#126](https://github.com/hachi23/unicorn_overlord_pc/issues/126). The HK 01.00 diagnostic shows a read fault at offset 0xf6a3 on v1.6.4. Reproduce with the same save and scene before changing pointer handling. [#109](https://github.com/hachi23/unicorn_overlord_pc/issues/109) has no reproducible steps. Exit code 3 alone cannot distinguish these faults. Export diagnostics from the failed run and record the action immediately before failure.
- [#55](https://github.com/hachi23/unicorn_overlord_pc/issues/55) and [#47](https://github.com/hachi23/unicorn_overlord_pc/issues/47). These device loss and graphics pipeline reports concern older graphics paths. Try native at default settings and compare the fallback on the affected hardware. Current tests do not establish a driver fix.
- [#56](https://github.com/hachi23/unicorn_overlord_pc/issues/56). The reported 4K sprite quality and Anime4K output on the 5090D v2 need captures on that configuration. Disable Anime4K if output is white or striped. FSR needs a lower input resolution than the output to upscale.

## Still missing

- [#133](https://github.com/hachi23/unicorn_overlord_pc/issues/133). Android measurements show a shared audio mix. Changing master gain would affect effects and voices. A matched normal and fast-forward passage is needed to isolate the game's music processing.
- [#120](https://github.com/hachi23/unicorn_overlord_pc/issues/120). CUSA35792 needs a verified layout and tests with that version. Existing executable checks stay in place.
- Enemy Scaling and six-member units still require separate PC implementations. The supported Lite Overhaul class stamina change is independent of infinite battle stamina. See MODDING_GUIDE.md for the tested scope.
