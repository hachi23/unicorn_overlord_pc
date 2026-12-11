<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Unicorn Overlord Android — Native On-Device Game Builder Status Log

**Branch:** `feat/arm64-android` (starting from `e90d06b` / `v1.7.0-arm64-adreno-pre2`)
**Plan:** `docs/ON_DEVICE_BUILDER_PLAN.md`

## Phase Checklist
- [x] **Research & Codex Debate:** Studied `Bloodborne-Android` / `Bloodborne-android-rebuild-tool` (`arm64/README-ANDROID.md`, `docs/RECOMP_ABI.md`, `shared/prepare/`), analyzed Unicorn Overlord's `prepare.py` + `link_modules.py` (`G3PROBE5`, 5 PRXs, 29 Gnmx hooks), and debated the 4-phase plan with Codex (`gpt-6.2-sol`) using Matt Pocock `codebase-design` principles.
- [x] **Phase 0: Align ARM64 AOT Runtime to Upstream ABI v2 & Prove It**
  - Aligned `cpu/guest_cpu_aot.cpp` to 16-byte `{u64 vaddr, fn}` units, `u64` counts, writable `bbr_image_base`, exact `bbr_abi_version == 2`, 16-byte `xmm.sse` stride, `bbr_dirty[]`/`bbr_dirty_entry`, and `bbr_dispatch_call`/`bbr_dispatch_tail`.
  - Added and verified synthetic ABI-v2 `.so` test (`tests/test_aot_abi.cpp` + `tests/test_aot_abi_lib.cpp` -> `aot abi v2: ok`, wired into `build.sh --test`).
- [x] **Phase 1: Deep C++ On-Device ELF/PRX Preparer (`G3PROBE5` + `content.bin`)**
  - Implemented `src/prepare_boot.h` + `src/prepare_boot.cpp` (plaintext SELF strip, `param.sfo` parser, `_init_env` `0xC3` RET verification, 5-PRX Unicorn Overlord profile linker, TLS IDs + `DTPMOD64`, `libSceLibcInternal -> libc` unique fallback, `fs:[0] -> gs:[0]`, atomic `.tmp` + rename, full-game `G3CONT01` `content.bin`).
  - Verified **100% byte-for-byte parity** against Python `prepare.py + link_modules.py + content_profile.py` across a 5-PRX synthetic dump (`tests/test_prepare_boot.py` + `tests/test_prepare_boot_cli.cpp`).
  - Wired automatic on-device preparation into `src/android_bridge.cpp` (leaves the user's PS4 dump folder read-only).
- [x] **Phase 2: Unicorn Overlord AOT Recompiler (`libuorecomp.so`)**
  - Created `tools/recomp/apply_uo_patch.py`, `tools/recomp/gen_hooks_catalog.py` (29 Gnmx hooks for v01.04 + HK 1.05 in `android/app/src/main/assets/variants/`), and `.github/workflows/build-android-recomp.yml`.
  - Cross-compiled Android NDK r29 bionic PIE `libuorecomp.so` (51 MB, `DT_NEEDED: libc.so, libm.so, libdl.so`, `/system/bin/linker64`, `0x4000` 16 KiB ELF alignment) + `bundle/` (`libbbcpu-stub.so` soname=`libmain.so`, `helpers-aarch64.o`, `libm.so`, `libclang_rt.builtins-aarch64-android.a`, `licenses/`) on GitHub Actions (run `48688529845`).
  - Packaged into `UnicornOverlord-arm64-adreno.apk` (`v1.7.0-arm64-adreno-pre4`) with automatic APK asset extraction in `UnicornActivity.java`.
- [x] **Phase 3: Android On-Device Builder Orchestrator & Live Progress UI**
  - Implemented `src/android_builder.h` + `src/android_builder.cpp` (`fork`/`execv` from `<nativeLibraryDir>/libuorecomp.so`, `UOR-PROGRESS`/`BBR-PROGRESS` weighted progress parser, `SIGTERM` pause preserving `--resume` shards) + unit test (`tests/test_android_builder.c` -> `android builder: ok`).
  - Wired into `src/android_bridge.cpp` setup flow alongside SAF Game Folder Picker and Custom Mesa Turnip Driver Importer.
- [x] **Phase 4: Verification & Pre-Release (`v1.7.0-arm64-adreno-pre3`)**
  - All 200 Python unit tests + `aot-abi-test` + `android-builder-test` + `prepare-boot` byte-parity test pass.
  - Verified zero `DT_NEEDED: libvulkan.so` on `libmain.so` and `0x4000` (16 KiB) ELF alignment across all 6 packaged `arm64-v8a` libraries.
