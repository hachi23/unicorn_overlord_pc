# Steam Deck Optimization Handoff — Unicorn Overlord PC (`v1.9.0` prep)

**Date:** 2026-12-26  
**Base commit:** `55dc923` (`main`, `v1.8.0`) — **uncommitted, not pushed or tagged yet**  
**Goal on Steam Deck:** Profile, optimize, and verify Unicorn Overlord PC on Steam Deck (Van Gogh RDNA2 APU, RADV, Gamescope, 1280×800 16:10 LCD 60 Hz / OLED 90 Hz, Steam Input) before pushing and tagging **`v1.9.0`**.

---

## 1. What Is Already Implemented & Verified in This Tree

All changes below are already applied, reviewed via two-axis Standards + Spec review, and passing `build.sh --test`, C++ settings/overlay/PNG tests, all 222 Python tests, and a live Linux RADV Vulkan run:

1. **PS4-Style Offline Trophies (Linux & Windows)**
   - `src/trophies.h`, `src/runtime_online.c`: Persistent atomic `<user>/trophies.bin` (51 trophies + automatic *Almighty Unicorn* Platinum), lock-free atomic SPSC unlock queue (`vw_trophy_pending` / `vw_trophy_pop`), official English descriptions.
   - `gpu/platform/trophy_trp.h`: Indexes `<app0>/sce_sys/trophy/trophy00.trp` (with `user_dir` / `VW_TROPHY_DIR` fallbacks) and decodes all 51 `240×240` `TROP000.PNG`–`TROP050.PNG` icons via `VwPng::DecodeRgba`.
   - `gpu/platform/trophy_ui.h`, `gpu/platform/vw_overlay.cpp`, `gpu/platform/vw_settings.cpp`:
     - Authentic PS4-style slide-in Trophy Earned banner (`steady_clock` animation, metallic Platinum/Gold/Silver/Bronze borders, specular sweep, 48 kHz SDL3 bell chime). `VwOverlay::Visible()` wakes automatically even when HUD/menu are hidden.
     - New **Trophies** tab in the in-game menu (`Insert` / `L2+R3`, switchable with `L1/R1` or `Q/E`) with grade breakdown, progress bar, All/Earned/Locked filter, Show Hidden toggle, and **Preview PS4 Notification**.
     - `DescriptorPoolSize` bumped to `256` for trophy PNGs + save thumbnails.
   - Unit test: `tests/test_trophies.c` (wired in `build.sh --test`).

2. **Pre-Haswell x86-64 CPU Compatibility + Lazy Native JIT (#140)**
   - `src/cpu_compat.h`, `src/probe.c`: Zero overhead on Haswell+ / Ryzen+ / Steam Deck (Zen 2). On AVX CPUs lacking BMI1, MOVBE, or LZCNT (Sandy/Ivy Bridge, Bulldozer/Piledriver, VMs), patches `lzcnt`/`tzcnt` at load time and lazily JIT-patches 5+ byte BMI1/MOVBE instructions on first trap into red-zone-safe baseline x86-64 stubs (both Linux `SIGILL`/`SIGTRAP` and Windows VEH `EXCEPTION_ILLEGAL_INSTRUCTION`/`EXCEPTION_BREAKPOINT`).
   - Unit test: `tests/test_cpu_compat.c` (wired in `build.sh --test`).

3. **Bug Fixes & Vulkan Resilience**
   - **#139** (`src/runtime_thread.c`): Fixed Windows detached guest-thread `tls_block` leak (`_aligned_free`) and `host_ready` / `pthread_detach` startup race.
   - **#141** (`src/runtime_pad.c`): Suppresses host relative mouse deltas for 150 ms while a physical controller stick is deflected (prevents Steam Input Desktop Layout mouse bleed).
   - **Vulkan `VK_TIMEOUT` resilience** (`src/native_vk.c`, `gpu/platform/presenter.cpp`): Added `WAIT_FENCE` / `WaitFence` retry loops instead of aborting on transient fence timeouts.
   - **Docs** (`docs/TROUBLESHOOTING.md`): Updated with AVX/pre-Haswell compatibility, Steam Input mouse bleed, and local trophies.

4. **Pre-Existing In-Progress `main` Work (Preserved Intact)**
   - Shader converter v6 (`src/native_shader_spirv.c`, `src/native_vk.c`), 17-tap fast blur (`gpu/platform/shaders/native_blur.frag`), clear-only target optimization, variable-refresh timing work (`src/unicorn_refresh.h`, `src/unicorn_tracks.h`, `tools/native/timings.py`, `docs/dev/NATIVE_PERFORMANCE.md`).

---

## 2. How to Unpack & Build on Steam Deck

This archive contains:
- `unicorn_overlord_pc/` — complete working source tree (ready to build directly; excludes `out/`, `run_uo/`, `dist/`, `user/`, `logs/`, and `.git`).
- `pc_main_since_v1.8.0.patch` — unified diff of all tracked-file modifications against `v1.8.0` (`55dc923`), if you prefer applying on top of a fresh `git clone`.

### Option A: Build directly from extracted archive
```bash
tar -xzf unicorn_overlord_pc_v1.9.0_deck_handoff.tar.gz
cd unicorn_overlord_pc
bash build.sh --test
python3 -m unittest discover -s tests
```

### Option B: Overlay onto a fresh git clone (to preserve git history & commit/push from Deck)
```bash
git clone https://github.com/hachi23/unicorn_overlord_pc.git
cd unicorn_overlord_pc
tar -xzf ../unicorn_overlord_pc_v1.9.0_deck_handoff.tar.gz --strip-components=1 unicorn_overlord_pc/
git status
bash build.sh --test
```

### Running the game on Steam Deck
```bash
VW_GAME_DIR=/path/to/CUSA36381 VW_FPS_LOG=1 python3 run.py
```
*(Note: On SteamOS with read-only rootfs, build inside a `distrobox` Arch/Ubuntu container with `gcc/g++`, `cmake`, `ninja`, `pkg-config`, `sdl3`, `ffmpeg`, `vulkan-headers`, `glslang`, `python3`, or install deps in your dev container.)*

---

## 3. Steam Deck Optimization Priorities

### A. GPU / RADV Van Gogh (RDNA2 APU, 15W TDP, 16 GB UMA)
1. **Baseline profiling** on heavy scenes (Overworld map day/night, Command Post, 5v5 battle, town):
   - Capture frame times with `VW_FPS_LOG=1`, `tools/native/timings.py`, and MangoHud/Gamescope HUD (CPU/GPU %, wattage, clocks, frametime p95/p99).
   - Check `RADV_DEBUG=nohiz` auto-detection in `run.py` / `scripts/` — verify whether Van Gogh (RDNA2) needs `nohiz` or runs faster **without** it (older Vega/Polaris needed `nohiz`, RDNA2 may perform better with HiZ enabled!).
2. **Port verified shader wins from Android (`feat/arm64-android`) if GPU-bound**:
   - Early transparent-pixel `discard` on alpha-blended sprite draws (`sprite_tone.frag` / map sprite shaders) and conditional blur fetch when vignette/blur mask `<= 0` (cut p95 frame time in half on Adreno 660!).
3. **UMA memory & pipeline warmup**:
   - Profile RAM + VRAM footprint on Steam Deck's 16 GB shared UMA; verify whether `low_memory` ring sizing or pipeline warmup (`warmed[WARM_HANDLES]`) reduces hitching and power draw without hurting FPS.

### B. 1280×800 (16:10) Display & Gamescope (LCD 60 Hz / OLED 90 Hz)
1. Test **native `1280×800` (16:10 Vert+)** and `1080p` downscaled inside **Gamescope (Gaming Mode)** and **Desktop Mode**.
2. Verify fullscreen/borderless window sizing under Gamescope, VSync vs Mailbox pacing at **60 Hz**, **45 Hz**, and **90 Hz (OLED)**, and power draw (watts at 60 FPS lock).
3. Visually verify **ImGui menu (`L2+R3`)**, **Trophies tab**, and **PS4 Trophy Notification banner** (via **Preview PS4 Notification**) at `1280×800` — confirm zero clipping, crisp `TROPxxx.PNG` artwork, and audible chime.

### C. Controller & Steam Input UX
1. Verify full **controller-only navigation** of the in-game menu (`L2+R3` open, `L1/R1` switch tabs including **Trophies**, D-pad scroll, A/B select/back).
2. Test Steam Input in both **Gaming Mode** and **Desktop Mode** (verify #141 mouse suppression cleanly prevents left-stick mouse bleed).

---

## 4. Release Plan (After Steam Deck Work)
- **PC (`main`)**: Commit & push to trigger GitHub Actions (`Linux` AppImage + `Windows` MSYS2 CLANG64 ZIP) so `#ifdef _WIN32` paths are verified on Windows CI, then push annotated tag **`v1.9.0`**.
- **Android (`feat/arm64-android`, on host machine)**: Already verified at **59.0 FPS (p95 16.77 ms)** on RMX3310 and passing `verify_experimental.sh`; ready to commit, push, and tag **`v1.7.0-arm64-adreno-pre31`** (and remove the temporary `v1.7.0-arm64-adreno-diag-pre31` tag).
