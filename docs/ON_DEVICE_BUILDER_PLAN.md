<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Unicorn Overlord Android — Native On-Device Game Builder Plan

This plan defines the architecture, deep-module seams (Matt Pocock `codebase-design`), verification gates, and execution phases to make the Unicorn Overlord Android port (`feat/arm64-android`) build and run the game natively on Snapdragon Adreno phones — following the proven patterns of `ducvd89/Bloodborne-Android` (v2.1.0+) and `Bloodborne-android-rebuild-tool`, refined through a technical debate with Codex (`gpt-6.2-sol`).

---

## 1. Architectural Notes from Reference Ports (`Bloodborne-Android`)

1. **Android 12–17 Execution Policy (`libuorecomp.so` in `nativeLibraryDir`):**
   - Android blocks `execve()` from app `filesDir` (W^X / SELinux). Shipping the AOT recompiler as an Android NDK bionic PIE executable named `libuorecomp.so` in `jniLibs/arm64-v8a/` with `useLegacyPackaging = true` causes PackageManager to extract it into `ApplicationInfo.nativeLibraryDir`, where child execution is permitted and bionic syscalls pass Android 16/17 seccomp filters.
2. **Exact Upstream ABI v2 Contract (`RECOMP_ABI.md`):**
   - Unit table: `bbr_units[]` of 16-byte `{ uint64_t vaddr; void (*fn)(GuestState*); }` (NOT 24-byte `{u32, u32, fn}`).
   - Counts: `bbr_unit_count`, `bbr_func_count` are `uint64_t` (NOT `uint32_t`).
   - Exact ABI version check: `bbr_abi_version == 2` (NOT `>= 2`).
   - Writable `bbr_image_base` set by the loader before calling any unit; each unit takes `fn(GuestState*)` (single argument).
   - Vector register stride: 16-byte `xmm.sse` stride (`s.xmm.sse.data[i][0..1]`) + separate `avx_high[i]` (NOT 32-byte `xmm.avx` stride, which corrupts `XMM1..XMM15`).
   - Direct-call hook slots (`bbr_hook_slot[]`) + dirty-unit table (`bbr_dirty[]`, `bbr_dirty_entry(s, vaddr)`) + single clear owner for `GUEST_HOOK_RETURN` stack pop.
3. **Resumable Progress Protocol:**
   - The child worker emits flushed stdout lines (`UOR-PROGRESS <stage> <done> <total>`, `UOR-ERROR <msg>`, `UOR-DONE <rc>`), drained off the render thread while Dear ImGui displays a live progress bar + Cancel (`SIGTERM` preserving completed shards for `--resume`).
4. **Unicorn Overlord Preparation Contracts (`G3PROBE5`):**
   - Single build catalog mapping `eboot.bin` identity + `sce_sys/param.sfo` (`APP_VER=01.04` or HK `APP_VER=01.00` + `VERSION=01.05`) to hook layouts.
   - Exact 5-PRX profile link order (`libc.prx`, `libSceFios2.prx`, `libSceNpToolkit2.prx`, `libSceNpCppWebApi.prx`, `libSceJobManager.prx`), preserving `_init_env` `RET` capability bit, TLS IDs (`2..6` only for modules with `PT_TLS`), full `(NID, (lib,ver), mod)` export binding, unique-candidate `libSceLibcInternal -> libc` fallback, and `fs:[0] -> gs:[0]` rewrite across executable file-backed segments.
   - Generate full-game `content.bin` profile alongside `boot-linked.bin` (required by `runtime_content.c`).

---

## 2. Deep Module Seams & Execution Phases

### Phase 0: Align ARM64 AOT Runtime to Upstream ABI v2 & Prove It
- **Module:** `cpu/guest_cpu_aot.cpp` + `cpu/guest_state.h` + `src/native_rec.c`.
- **Changes:**
  - Align `AotUnit` to 16-byte `{uint64_t vaddr; AotUnitFn fn;}` with `void (*AotUnitFn)(GuestState*)`, `uint64_t` counts, exact `bbr_abi_version == 2`, writable `bbr_image_base`, and `bbr_dirty_entry` / `bbr_dispatch_call` / `bbr_dispatch_tail` / `bbr_hook_slot[]` support.
  - Fix 16-byte `xmm.sse` stride in `InvokeHostStub` and `TryInvokeHook` so `XMM1..XMM15` match FEX/LLVM lowering.
  - Establish single unambiguous stack-pop ownership on `GUEST_HOOK_RETURN`.
- **Verification Gate:** Add `tests/test_aot_abi.cpp` (builds a real synthetic ABI-v2 `.so` with multiple units, nonzero `bbr_image_base`, `XMM1` host call, direct hook slot, and `bbr_dirty_entry`, loads it via `guest_cpu_load_aot`, and verifies end-to-end execution).

### Phase 1: Deep C++ On-Device ELF/PRX Preparer Module (`G3PROBE5` + `content.bin`)
- **Module:** `src/prepare_boot.h` + `src/prepare_boot.cpp` (deep module, small C seam: `vw_prepare_game_boot(const VwPrepareRequest* req, VwPrepareResult* out)`).
- **Capabilities:**
  - Validates `sce_sys/param.sfo` and `eboot.bin` build identity (v01.04 / HK 1.05).
  - Parses plaintext PS4 SELF (`eboot.bin` + the 5 profile PRXs in exact order), verifies `_init_env == 0xc3` (`RET`) capability bit, maps `PT_LOAD` + `PT_SCE_RELRO`, merges relocations & NID imports (`NID#library`), binds native exports with `libSceLibcInternal -> libc` unique fallback, assigns `PT_TLS` IDs (`2..7`) + patches `DTPMOD64`, rewrites `mov rax, fs:[0]` → `gs:[0]`, and atomically writes `G3PROBE5` `boot-linked.bin` + full-game `content.bin` via temp staging + rename.
  - Never modifies the user's PS4 dump folder (read-only input).
- **Verification Gate:**
  - Byte-for-byte differential parity test (`tests/test_prepare_boot.py` + `tests/test_prepare_boot_cli.cpp`) comparing C++ `vw_prepare_game_boot` against Python `scripts/prepare.py` + `scripts/link_modules.py` on a 5-PRX synthetic SELF+PRX fixture (including TLS, relocations, `_init_env`, `fs->gs`, and malformed-input rejection).
  - Wired into `src/android_bridge.cpp`: selecting a PS4 dump folder on the phone automatically prepares `user/boot-linked.bin` + `user/content.bin` on-device and displays validated game title/version/build status.

### Phase 2: Unicorn Overlord AOT Recompiler (`tools/recomp/`) — Host & Android Bionic PIE
- **Scope:**
  - Convert `tools/recomp/uo_hooks.txt` (29 Gnmx hooks for v01.04 & HK 1.05) to upstream hook catalog format with instruction lengths.
  - Adapt `Bloodborne-android-rebuild-tool`'s FEX-IR + LLVM AArch64 + in-process `ld.lld` pipeline for `G3PROBE5` + 5 Unicorn Overlord PRXs (`uo-recomp`).
  - Provide a reproducible GitHub Actions workflow (`.github/workflows/build-android-recomp.yml`) to cross-compile the Android NDK `arm64-v8a` bionic PIE `libuorecomp.so` + `bundle/` assets cleanly without OOMing 14.5 GiB local laptops, while allowing local host spikes against system LLVM 23.1.4.
- **Verification Gate:** Synthetic x86-64 `G3PROBE5` → `uo-recomp` → `libuoaot.so` → `guest_cpu_load_aot` execution test, plus 16 KiB ELF alignment and bionic-only `DT_NEEDED` (`libc.so`, `libm.so`, `libdl.so`) check on `libuorecomp.so`.

### Phase 3: Android On-Device Builder Orchestrator & Live Progress UI
- **Module:** `src/android_builder.h` + `src/android_builder.cpp` + `src/android_bridge.cpp`.
- **Capabilities:**
  - Extracts `bundle/` and `variants/` from APK assets into private app storage.
  - Detects when `boot-linked.bin` is prepared but `aot/libuoaot.so` is missing or stale (hash/ABI mismatch in `libuoaot.json`).
  - Spawns `<nativeLibraryDir>/libuorecomp.so` off the render thread, parses `UOR-PROGRESS` / `UOR-ERROR` / `UOR-DONE` over a non-blocking pipe, renders a live Dear ImGui progress overlay + thermal/charger notice + Cancel (`SIGTERM` preserving shards for `--resume`), and atomically publishes `libuoaot.so` + `libuoaot.json`.
  - Also supports pre-built PC `aot/libuoaot.so` seamlessly.

### Phase 4: Matt Pocock Two-Axis Review, Full Verification & Pre-Release
- Run `bash build.sh --test`, `python3 -m unittest discover -s tests`, byte-parity preparer tests, synthetic AOT ABI v2 tests, and Android APK verification (16 KiB alignment, zero `libvulkan.so` link).
- Run Matt Pocock two-axis review (**Standards** + **Spec**), resolve all blocking findings, and publish GitHub pre-release on `hachi23/unicorn_overlord_pc`.
