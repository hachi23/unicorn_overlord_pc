# Unicorn Overlord · PC, Steam Deck & Android

[**Release notes · v1.9.3**](https://github.com/hachi23/unicorn_overlord_pc/releases/tag/v1.9.3) · [Setup](#requirements) · [Switch saves](#switch-save-recovery) · [Renderer changes](#retired-support) · [Report an issue](https://github.com/hachi23/unicorn_overlord_pc/issues/new/choose)

This community port runs your copy of Unicorn Overlord with a native Vulkan renderer. On Windows and Linux, the game's x86-64 code runs directly on your CPU. Android builds ARM64 code on your phone.

**Bring your own game files.** No game data is included. This project is independent of Sony Interactive Entertainment, Atlus, Sega and Vanillaware.

## Download

| Platform | v1.9.3 release files | First steps |
| --- | --- | --- |
| Windows 10 (1903+) or 11 · x64 | [Windows ZIP](https://github.com/hachi23/unicorn_overlord_pc/releases/download/v1.9.3/Unicorn-Overlord-PC-windows.zip) | Extract the entire ZIP to a fresh folder. Keep the launcher and supporting files together. |
| Linux x86-64 and Steam Deck · glibc 2.35+ | [Linux AppImage](https://github.com/hachi23/unicorn_overlord_pc/releases/download/v1.9.3/Unicorn-Overlord-x86_64.AppImage) | Allow execution in file properties and launch the AppImage. On Deck, start in Desktop Mode. |
| Android 12+ · ARM64 Snapdragon Adreno | [**Experimental** pre31 APK](https://github.com/hachi23/unicorn_overlord_pc/releases/download/v1.9.2/UnicornOverlord-Experimental-pre31-arm64-Adreno.apk) | [Android setup](https://github.com/hachi23/unicorn_overlord_pc/releases/download/v1.9.2/ANDROID_EXPERIMENTAL.md) · [Modding guide](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.3/docs/MODDING_GUIDE.md) |

[Verify downloads with SHA256SUMS](https://github.com/hachi23/unicorn_overlord_pc/releases/download/v1.9.3/SHA256SUMS) · [Desktop source](https://github.com/hachi23/unicorn_overlord_pc/tree/v1.9.3) · [Android source](https://github.com/hachi23/unicorn_overlord_pc/tree/android-experimental-pre31)

**Updating?** Back up your saves and settings first. On desktop, keep your existing `data` folder beside the new launcher or AppImage. On Android, pre30 can upgrade in place. If Android rejects the signature, keep the existing installation and saves intact.

## What's new in v1.9.3

- **Crash-safe saves and portable `.uosnap` exchange.** Save transactions, Switch imports, restores and game installations now stage atomically with per-user/per-target locks and automatic startup recovery. Export and import full save sets across PC and Steam Deck with `.uosnap` snapshots, conflict confirmation and verified safety backups.
- **Self-healing updater, Safe Launch and direct launch.** Updates verify startup before cleanup, roll back on early failure and skip failed downloads without blocking launch. **Tools → Skip launcher on start** launches straight into the game (pass `--launcher` to reopen options), while Safe Launch (`--safe-mode`) runs pure vanilla without touching your saved settings.
- **Renderer stability and optional SDR dithering.** Deduplicated background pipeline warm-up (`2048` resident handles), async pipeline cache writes, clean shutdown on exit/restart, GPU fence-stall flight recorder, optional `VW_RENDER_STATS=1` telemetry and opt-in triangular SDR dithering (`sdr_dither=1`).
- **Controls, audio and diagnostics.** Opt-in **Toggle fast-forward (R2)**, per-controller-model profiles, stick curves and trigger thresholds, opt-in mono audio (preserving surround setups), unified build capability reporting and controller-accessible redacted diagnostics export.
- **Mod Manager hardening.** Shareable `.uomods` profiles, conflict review across gameplay/XML/archive/JSON overlaps, translation JSON template export and hardened ZIP/CPK/FMS archive bounds.

## What's new since v1.8.0

- **Launcher and controls.** The overhauled launcher supports controller navigation and Linux Steam shortcuts with custom artwork. Press **Insert** or hold **L2/LT and click R3** to open the controller-friendly in-game overlay. Adjust image settings, frame limits, bindings and button icons, or browse trophies.
- **Offline trophies.** Track 51 trophies locally, filter earned and locked entries and preview notifications. Load an older save to sync earlier progress.
- **Graphics and memory.** The renderer reuses texture workers, reclaims idle render targets under memory pressure and checks buffer ranges and Vulkan surface capabilities before drawing. Desktop settings include 16:10 framing, FSR 1, sharpening and Anime4K. Ultrawide, 1440p and 90/120 Hz modes remain experimental.
- **Desktop compatibility.** Older AVX processors without BMI1, MOVBE or LZCNT have better support. Windows fixes cover startup races, thread leaks, pipeline cache replacement, trophy reads and Steam file handling. Linux improves X11 disconnect handling, resolution presets and controller filtering.
- **Saves and mods.** The Switch importer now converts overworld gathering points and matches map identifiers using your game folder. See [recovery steps](#switch-save-recovery) for older imports. The [desktop mod guide](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/docs/MODDING_GUIDE.md) covers the Mod Manager, compatible Switch mods and XML patches.

### Steam Deck

In hands-on testing with the v1.9.0 runtime, the maintainer measured **60 FPS**, **50–60% GPU use** and **about 3 hours of battery life**. Results vary with settings and scene. These are community test results, independent of Valve's Deck Verified program.

Start with **720p and 16:10**. To add a library shortcut, exit Steam, select **Steam → Add to Steam** in the launcher and restart Steam. Use **LB/RB** to change tabs and **Menu** to play.

### Android · Experimental pre31

Select your merged game folder or supported base and update packages, verify the files and choose **Build ARM64 code on this phone**. Start without mods. The APK still displays version `1.7.0-arm64-adreno-experimental-pre31` (code 33).

- Adjust touch control size, opacity and visibility. Choose a compatible Turnip driver under **GPU Driver**. The launcher can fall back to the system driver where supported.
- Sprite batching, transparent sprite skipping and fewer blur samples reduce GPU work. Offline trophies and notification previews are available.
- On the RMX3310 at 720p, deployment averaged **52.39 FPS** and the nighttime map averaged **55.11 FPS** in two roughly 32-second captures. Sustained performance under heat and compatibility across 8 GB devices remain open. The [Nubia black screen report](https://github.com/hachi23/unicorn_overlord_pc/issues/138) still needs confirmation on pre31.

## Retired support

**Native Vulkan is the only supported renderer since v1.9.0.** The shadPS4 backend, startup renderer prompt and in-game renderer switch are gone. Older instructions to set `renderer=shadps4` or use **Apply and restart** to switch backends apply only to legacy builds.

If native Vulkan fails, please [report the problem](#report-a-problem). For a fallback, back up your data and install [v1.8.0](https://github.com/hachi23/unicorn_overlord_pc/releases/tag/v1.8.0) in a separate folder. Its standard [Windows ZIP](https://github.com/hachi23/unicorn_overlord_pc/releases/download/v1.8.0/Unicorn-Overlord-PC-windows.zip) and [Linux AppImage](https://github.com/hachi23/unicorn_overlord_pc/releases/download/v1.8.0/Unicorn-Overlord-x86_64.AppImage) include both renderers. Select shadPS4 in that version's renderer settings.

Use the versioned downloads above. The older prerelease tagged `latest` predates v1.9.3. The separate Android pre31 release contains the same optimized APK.

## Requirements

All three platforms require **Vulkan 1.3**. Desktop also requires buffer device addresses, descriptor indexing, 64-bit shader integers, subgroup ballot/vote and push descriptors. Check the startup log for missing features.

Use **CUSA36381 (Asia) with update 01.04 merged** or the **Hong Kong 1.05 package** on desktop. The Asia version supports Japanese and Chinese text, with English available through a fan patch. See the [language guide](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/docs/LANGUAGES.md) and the [Android setup guide](https://github.com/hachi23/unicorn_overlord_pc/releases/download/v1.9.2/ANDROID_EXPERIMENTAL.md) for platform-specific instructions.

## Playing

Choose the folder containing `eboot.bin`, `sce_module`, `sce_sys` and the CPK files. The desktop launcher checks the title and version, then installs into `data/game`. Allow about 7 GB for a cross-drive copy. Select **Play**. Settings live in `data/vw.ini`.

## Switch save recovery

**Desktop only · [Issue #143](https://github.com/hachi23/unicorn_overlord_pc/issues/143)**

1. Close the game, copy the entire `data/user` folder somewhere safe and keep the original Switch files. Select your game folder in the launcher before importing.
2. If you have no newer progress, reimport the original files. Otherwise run the launcher with `--repair-switch-save 7`, replacing 7 with each affected slot. Accepting partial recovery removes damaged gathering points and can leave resources missing. Decline to leave the slot unchanged. Backups go in `data/user/savedata_backups`.
3. **Mid-battle resume can hang after a version warning.** Skip battle slots when importing if possible. For an existing import, use `--recover-switch-stage 8 9` with your battle slot and an empty manual destination. Load the new overworld copy to restart the battle. The original stays intact. Current-turn progress cannot be recovered, and some stages or autosaves may fail.

## Report a problem

[Open an issue](https://github.com/hachi23/unicorn_overlord_pc/issues/new/choose) with your build, OS or phone model, GPU, driver, steps to reproduce and any relevant screenshots. Mention active mods. Review logs before uploading.

- **Desktop** — attach the launcher's diagnostics ZIP or the relevant log from `data/logs/`, including lines starting with `Native:`.
- **Android** — include `last_run.txt` and `launcher.txt` from `Downloads/UnicornOverlord/`.

## In development

These features are **outside the v1.9.2 and pre31 downloads**. See the [desktop preview](https://github.com/hachi23/unicorn_overlord_pc/pull/145), [testing guide](https://github.com/hachi23/unicorn_overlord_pc/blob/development/native-roadmap/docs/PREVIEW.md) and [roadmap](https://github.com/hachi23/unicorn_overlord_pc/blob/development/native-roadmap/docs/dev/ROADMAP.md).

| Area | Preview work |
| --- | --- |
| Startup and performance | Skip the startup check with `--skip-update-check` or disable future checks under **Tools → Check for updates**. Safe launch after repeated failures, isolated settings with mods and patches disabled, and quality, performance, balanced and battery presets |
| Accessibility | Open **Access** in the desktop launcher for mono audio and text language. The launcher explains which language files you need. In **Insert → Controls**, focus a binding and press **Delete** to clear it. |
| Saves and tools | Controller-accessible backup, restore, duplicate, delete, slot transfer via `.uosave`, Switch import and recovery, diagnostics and mod management |
| Mods | Shareable `.uomods` profiles with dependency and conflict checks |
| Controls | Per-model bindings, separate stick dead zones, response curves, trigger thresholds, battle map mouse speed and vibration in the launcher and overlay. Combat rumble remains open. |
| [Android pre32](https://github.com/hachi23/unicorn_overlord_pc/blob/development/android-pre32/docs/ANDROID_PRE32.md) | Optional temperature-based frame limits and timed performance reports for longer tests |

<details>
<summary><strong>Desktop guide · launch options, graphics, languages, DLC and controls</strong></summary>

### Launch options

Choose **Display** for resolution, aspect ratio, window settings, frame rate and VSync.
**Image** controls Anime4K, FSR 1, sharpening, and the performance overlay. Press **Play** to save and start with
these settings. Use `--play` to skip this panel on later launches.

Use LB/RB or Q/E to switch tabs. Move up and down to select a setting and left or right
to change it. The Menu button or P starts the game. B or Escape returns to Play, then exits
without saving. Once in the game, changing resolution or aspect ratio requires a restart.

### Steam library on Linux

Sign in to the Steam desktop client once, then exit Steam before adding a new shortcut.
Open the launcher and choose **Steam → Add to Steam**. Select the account first if several
are installed. The launcher preserves existing shortcuts and backs up replaced artwork
under the account's `config/vw-backups`. Restart Steam to reload the library art.

Artwork uses local game files. Install `rsvg-convert` for the framed tiles, map background
and transparent wordmark. To supply your own images, choose **PNG folder** and select a
directory containing any of `cover.png`, `wide.png`, `hero.png`, `logo.png` or `icon.png`.
Use a transparent PNG for the logo. The folder chooser works best in Desktop Mode.

### In-game settings

In game, **Insert** (R3+L2 on a controller) opens the port's overlay menu with every setting, and a
**Quit game** button at the bottom. The game's own menus also get an **Exit Game** entry: on the
title menu and in the System submenu of the battle map's Stage Menu and the world map's
Overworld Menu (with the game's Yes/No question). The menu has five tabs.

- **Image:** display mode, **Screen fit** (Fit with bars, or Stretch to fill non-16:9 screens
  such as 16:10), VSync, **Anime4K**, FSR 1 and RCAS sharpening. Anime4K (Fast or
  Quality) redraws the game's line art sharper; when the window is more than 1.2 times the game's
  image both ways, it also doubles the image before FSR 1 and the scaling. It costs GPU time per
  frame, measured on an RX 560X-class GPU at 1080p: Fast 3.3 ms, Quality 7.5 ms (a frame at 60 FPS
  has 16.7 ms), so Quality is meant for a stronger GPU.
- **Performance:** **FPS limit** (Off, 50, 45, 40 or 30: less GPU work, heat and battery use;
  the game keeps its normal speed; on a 60 Hz screen 30 is the smoothest) and render resolution.
- **Extras** includes the performance overlay, language choice, **Unlock True Zenoiran difficulty**
  (offers True Zenoiran at the New Game difficulty prompt after Palevia Harbor without needing a
  cleared save; `unlock_true_zenoiran=1` in `vw.ini` or `VW_UNLOCK_TRUE_ZENOIRAN=1`), and update checks.
- **Controls:** keyboard and controller button bindings, saved in `vw.ini`, and the
  **button icons** the game shows: Auto (follows the controller in use), PlayStation, Xbox or
  Nintendo. The Xbox and Nintendo icons are the game's own, from its Xbox and Switch releases.
  The **stick dead zone** (15% by default) stops sticks that rest off centre from drifting:
  raise it if the cursor or camera still moves by itself.

- **Trophies** shows progress, filters and notification previews.

Settings are kept in `vw.ini` in the data directory. The Extras tab also has a
**Change game folder** button to reopen setup.

**Updates:** at start the program looks for a newer release on GitHub and asks before
downloading it; the update keeps your settings, saves and installed game. Turn it off with
**Check for updates at start** in the Insert menu.

See [troubleshooting](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/docs/TROUBLESHOOTING.md). Every run writes a log to `logs/` in the
data directory. When the game stops with an error, the start program offers to save a
diagnostics ZIP (the run log with your folders redacted, shown for review first) to attach to
your issue. No game files or saves are included.

### Experimental high refresh

On the native renderer with CUSA36381 v01.04, set `VW_HIGH_REFRESH=90` or
`VW_HIGH_REFRESH=120` before launch. Leave the FPS limit off. For Steam on Linux,
use `VW_HIGH_REFRESH=120 %command%`. Remove the variable to return to the default.
Leave `VW_VBLANK_HZ` alone. Raising it by itself speeds up the game.

The game targets 60 simulation updates per second and samples compatible sprite
animations between updates. Discrete poses and camera motion may still repeat.
A high-refresh display and enough GPU headroom are needed to see the extra frames.
This mode is experimental. See [timing and compatibility](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/docs/dev/NATIVE_PERFORMANCE.md#experimental-high-refresh-mode).

For the separate variable timing experiment, use `VW_VARIABLE_FPS=120 %command%`
on Steam for Linux. It accepts a ceiling of 61–240 Hz and takes precedence over
`VW_HIGH_REFRESH`. It advances supported animation tracks and map cursor motion
using elapsed time. Gameplay scripts, combat and input consumption still run at
60 Hz. See [scope and tests](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/docs/dev/unicorn/VARIABLE_TIMING_RESEARCH.md).

### Render resolution

On integrated AMD graphics, the native renderer uses a faster 17-sample blur for the
title and map effects. It approximates the original 127-sample filter, so blurred edges
can look different. Set `VW_NATIVE_FAST_BLUR=0` before starting to restore the original,
or `VW_NATIVE_FAST_BLUR=1` to try it on other GPUs. For a 1280×800 handheld, try 720p
with the 16:10 aspect ratio. [Measurements and test setup](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/docs/dev/NATIVE_PERFORMANCE.md).

The Linux launcher uses the same resolution and aspect settings on handhelds and desktops.
The Deck shortcut starts at 720p with 16:10 framing (1280×800) and respects saved choices.
Open **System → Options → PC** or hold LT and click the right stick, then select **Performance**.
Save your game before applying a restart. Frame limits are under **Performance**.

After a resolution or aspect change, let the game display 600 frames
(about 10 seconds at 60 fps). Confirmation works with the overlay closed.
If the game exits sooner, the next launch can restore the previous settings.

Steam's `SteamDeck=1` enables the Deck defaults. Set `VW_DECK=0` to opt out,
or disable individual optimizations with `VW_WHOLE_TILES=0` or `VW_NATIVE_PREALLOC_UPLOAD=0`.
The older `UO_ECO=1` shortcut forces 60% scale unless `VW_RENDER_SCALE` is set.

At 16:10, Eco renders at 1152×720, 900p at 1600×1000, native at 1920×1200,
1440p at 2560×1600, 1800p at 3200×2000 and 4K at 3840×2400.
These are internal render sizes. Higher settings can increase power use and reduce frame rate.
For a 4K TV, 16:9 with 4K targets 3840×2160.

The standard desktop configuration renders at 1920×1080 by default. Set another size in the menu (Performance, applied on
restart) or with `VW_RENDER_SCALE`: `720p` and `900p` for weak GPUs, `1440p` (experimental, see [map blur](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/docs/KNOWN_ISSUES.md)), `1800p` and `4K`
for supersampling: the game is drawn larger and averaged down to the window, which gives smooth
edges and sharper art (the port has no separate anti-aliasing setting; the game's art is mostly
2D sprites, which anti-aliasing filters blur). Every size uses the game's own PS4 Pro path (`VW_NEO_MODE=1`)
at that size, which lays out the 2D layers from the target size, so the framing and the HUD stay
the same at every resolution.

### Ultrawide (experimental)

**Aspect ratio** in the menu (Performance, applied on restart), `aspect_ratio=` in `vw.ini` or
`VW_ASPECT_RATIO`: `21:9` (2560×1080 at native resolution) or `32:9` show more of the battle map
and scenes at the sides instead of stretching them; menus and text stay 16:9 in the middle.
`VW_ASPECT_RATIO` also takes any `W:H`, such as `43:18` for 3440×1440. It combines with the
render resolution: 4K at 21:9 renders 5120×2160. On a 16:9 screen a wider image gets black bars
above and below.

On a 32:9 display, choose **32:9 Safe** in the launcher's Aspect ratio setting to center
a 21:9 image with side bars. This selects Borderless and Fit. The launcher shows the saved
21:9 setting when reopened. **32:9 Experimental** keeps the full width. Some maps expose
dark diagonal bands and combat can show black gaps at the edges. Existing 32:9 settings
keep the full width. Physical ultrawide monitors still need testing.
Reports are welcome, whether it looks right or wrong. Open an issue with the **Ultrawide report**
template and attach:

- the diagnostics ZIP: start the program with `--export-diagnostics` (or answer **Yes** in the
  error dialog after a crash). It holds the log with the `Aspect ratio:` and `Render scale:`
  lines and your `vw.ini` settings, with your folders redacted.
- screenshots of the battle map, a story scene with text, a menu, and anything stretched,
  cut off or misplaced (Win+Shift+S on Windows, Spectacle or your desktop's tool on Linux);
- your monitor's resolution and the display mode (Windowed, Borderless or Fullscreen).

### Other languages (experimental)

**New to this? Start with [docs/LANGUAGES.md](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/docs/LANGUAGES.md)**: which language you get, how
to change it, and how to add more, step by step.

With the Switch version dumped from your own console, the game also runs in English, French,
German, Italian or Spanish: copy that language's `Unicorn_XX.CPK` from the Switch dump into
`data/languages/` and pick it under **Text language** (Insert menu). Fan translations made for
the Switch version (`Unicorn_US.CPK`, such as the Brazilian Portuguese one) and translations you
write yourself as JSON files work as mods in `data/mods/`. Only the title menu and the opening
dialogue have been checked so far. Step by step:
[docs/LANGUAGE_MODS.md](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/docs/LANGUAGE_MODS.md). Reports are welcome with the
**Translation report** issue template.

### DLC

Put the DLC you own in a `dlc` folder in the data directory (next to `vw.ini`): the PS4
package as it is (for example `HP0177-CUSA36381_00-PRIVILEGEDEMBLEM-A0000-V0100.pkg`), or its
extracted folder. A `.zip` must be unpacked first. At the next start the log lists each one
(`DLC: PRIVILEGEDEMBLEM (...)`) and the game sees it as owned. Only the package's name is read:
Unicorn Overlord's DLC unlocks content that is already in the game. The game's DLC menus
show what it unlocked.

### Keyboard

The game's prompts show controller buttons (Xbox letters when you play with the keyboard only).
Press **F1** in the game to see which key is which button, with your own bindings; change them
in the port's menu (Insert) > Controls.

In the desktop preview, **F1** also lists mouse controls. Left click sends Cross and right click
sends Circle. Release a held click after closing the overlay before clicking again. Mouse movement
controls the battle map cursor. Use the keyboard or controller to navigate menus.

The default bindings are below.

| Key | Button |
|---|---|
| WASD | left stick |
| Arrows | right stick |
| Space | Cross |
| Left Shift | Circle |
| E | Square |
| Q | Triangle |
| 1 and 3 | L1 and R1 |
| R and F | L2 and R2 |
| Z and C | L3 and R3 |
| I, K, J, L | d-pad |
| Enter | Options |
| Tab (Backspace: its right side) | touchpad |
| Insert | the port's menu |
| F1 | the key list |

Hold **R2 / RT** (**F** by default) during combat to fast-forward battle animations.

### Mouse

On the battle map the mouse moves the game's cursor (the glove); the system pointer is hidden
over the window there. Left click is Cross and right click is Circle, everywhere. Menus are
still chosen with the keys or a controller: the game has no pointer in its menus. The click
that brings the window to the front is not passed to the game. `VW_MOUSE=0` turns the cursor
movement off. Works with v01.04 and the Hong Kong 1.05 package.

</details>

## Building

Use the [v1.9.3 source tree](https://github.com/hachi23/unicorn_overlord_pc/tree/v1.9.3) to match the desktop downloads. The default branch can differ from the packaged release.

<details>
<summary><strong>Desktop build instructions, tests and runtime architecture</strong></summary>

Linux needs GCC or Clang, CMake, Ninja, Python 3, and the Vulkan, SDL3 and FFmpeg development
packages. `shell.nix` lists them.

```bash
git clone --branch v1.9.3 --recursive https://github.com/hachi23/unicorn_overlord_pc
cd unicorn_overlord_pc
bash build.sh                                  # out/vwport and out/gpu/libvwgpu.so
VW_GAME_DIR=/path/to/CUSA36381 bash run.sh     # builds, prepares the game and starts it
```

`run.sh` builds first and then runs `run.py`, which does the same on every platform. `run.py`
prepares the game image in `out/`, applies the mods and patches, and starts `vwport`. Saves
and shader caches go to `user/` in the data directory (`VW_DATA_DIR`, by default the port
folder).

On Windows, build in an MSYS2 CLANG64 shell. See
[packaging/windows/README.md](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/packaging/windows/README.md).

To package a release, run `python packaging/package.py unicorn`. On Linux it builds
`packaging/deps.sh` (pinned static FFmpeg with only the decoders the port uses, SDL3, zlib; a few
minutes the first time) and a `vwport` with them and the GPU library linked
in (`build.sh --static`), which needs only libc, libm and the Vulkan loader. `dist/<Title> PC/`
then holds the start program, `_internal/` (its Python runtime, the runtime scripts and
`vwport`), `LICENSE`, `licenses/` and `README.txt`. Releases also retain matching debug symbols and an archive of the source.

### Tests

```bash
python -m unittest discover -s tests
bash build.sh --test                           # C tests; the shader translator test needs spirv-val
bash tools/native/check.sh [path/to/eboot.bin] # everything, and every game shader through spirv-val
```

The C++ tests are `EXCLUDE_FROM_ALL` targets in [gpu/CMakeLists.txt](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/gpu/CMakeLists.txt). For
example:

```bash
ninja -C out/gpu gpu-platform-test && out/gpu/gpu-platform-test
```

To check that every system function a game imports is implemented, without starting it:

```bash
out/vwport out/boot-linked.bin --app0 <game folder> --check-imports
```

## How it works

| Part | Where | What it does |
|---|---|---|
| Preparation | `scripts/` | Reads `eboot.bin`, applies its relocations and links the game's own system modules into one image (cached in `out/` between starts) |
| Loader | `src/probe.c` | Loads the image, applies the per-game code patches (render resolution) and starts the game's code |
| Runtime | `src/runtime_*.c` | The PS4 system functions: memory, threads, files, audio, video, controller, saves and services |
| Renderer (experimental) | `src/native_rec.c`, `src/native_vk.c` | Hooks the game's graphics library (Gnmx), records each frame and draws it with Vulkan ([notes](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/docs/dev/NATIVE_RENDERER.md)) |
| Shader translator | `src/native_shader.c`, `src/native_shader_spirv.c` | GCN shaders from `eboot.bin` to SPIR-V at the first start (`tools/native/ns_dump.c` from the command line) |
| Graphics platform | `gpu/platform/` | Window, Vulkan device, presenter (FSR 1, CAS, Anime4K), and the PS4 libraries around drawing: GnmDriver, VideoOut, event queues |
| In-game menu | `gpu/platform/vw_overlay.cpp` | The Dear ImGui menu and FPS overlay; settings in `gpu/platform/vw_settings.cpp` |
| Per-game settings | `scripts/game_profiles.py` | Launch defaults and GPU workarounds for each title |
| Mods and patches | `scripts/mods.py`, `scripts/mod_manager.py`, `scripts/mod_tools.py`, `scripts/patches.py` | GUI Mod Manager, Switch mod support, texture/authoring CLI, and XML patches ([Beginner's Modding Guide](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/docs/MODDING_GUIDE.md), [reference](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/docs/MODS.md)) |
| Start program | `launcher/` | Game setup, graphics selection and Steam integration |
| Game hooks | `src/unicorn_*.h` | Render size, button icon layouts |

Developer notes (state, open problems, reverse-engineering findings) are in
[docs/dev/](https://github.com/hachi23/unicorn_overlord_pc/tree/v1.9.2/docs/dev/): [handoff](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/docs/dev/unicorn/HANDOFF.md),
[native settings research](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/docs/dev/unicorn/NATIVE_SETTINGS.md),
[renderer](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/docs/dev/NATIVE_RENDERER.md) and [its tools](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/tools/native/README.md),
[Ghidra tools](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/tools/re/README.md).

</details>

## Contributing

See [CONTRIBUTING.md](https://github.com/hachi23/unicorn_overlord_pc/blob/v1.9.2/CONTRIBUTING.md). Bugs: open an issue with the bug report template and
attach the run log.

## Credits

This port stands on the work of others. In order of descent:

- **deadinside28**: [bloodborne_pc](https://github.com/deadinside28/bloodborne_pc), the original
  native port that this approach comes from.
- **Supermedo**: [bloodborne_pc for Windows](https://github.com/Supermedo/bloodborne_pc).
- **Felipe Prado**: [gow3_pc](https://github.com/FelipePrado0/gow3_pc), the God of War III port
  this repository was forked from.
- **cuesta4**: [shadPS4 fork](https://github.com/cuesta4/shadPS4), for its GNM blend rewrite,
  depth/stencil state and image aliasing fixes.
- **shadPS4 team**: the [shadPS4](https://github.com/shadps4-emu/shadPS4) video core and shader
  recompiler, which drew the game up to v1.5.2 in the original port, and its PS4 function names and library layouts,
  which the port still follows (see [gpu/VENDOR.txt](gpu/VENDOR.txt)).
- **yogesh1239**: CI builds for Windows and Linux, run logs, contributing docs and templates.
- **rufaswan**: [Web2D_Games](https://github.com/rufaswan/Web2D_Games), whose notes on
  Vanillaware's sprite files (FMBS) made the Xbox and Nintendo button icons possible.


- **[XexuWilder](https://github.com/XexuWilder)** submitted portable launcher paths in [#116](https://github.com/hachi23/unicorn_overlord_pc/pull/116).
- **[CozyM3dia](https://github.com/CozyM3dia)** submitted the native renderer’s Screen fit option in [#118](https://github.com/hachi23/unicorn_overlord_pc/pull/118).

Libraries and tools used:

| What | Used for |
|---|---|
| [LibAtrac9](https://github.com/Thealexbarney/LibAtrac9) | ATRAC9 audio decoding |
| [FFmpeg](https://ffmpeg.org) | Movies (H.264/HEVC), MP3/AAC audio, PNG |
| [SDL3](https://github.com/libsdl-org/SDL) | Window, keyboard and controllers |
| [Dear ImGui](https://github.com/ocornut/imgui) | In-game menu and overlay |
| [glslang](https://github.com/KhronosGroup/glslang) | Compiles the presenter's shaders at build time |
| [SPIRV-Tools](https://github.com/KhronosGroup/SPIRV-Tools) | `spirv-val` checks the translated shaders in the tests |
| [Vulkan](https://www.vulkan.org) headers and loader | Graphics API |
| AMD FidelityFX FSR 1 and CAS | Upscaling and sharpening |
| [Anime4K](https://github.com/bloc97/Anime4K) | Line-art restore and upscale (Image tab) |
| [zlib](https://zlib.net) | Support library |
| [DejaVu fonts](https://dejavu-fonts.github.io) | Menu font |
| [Pillow](https://python-pillow.org), [PyInstaller](https://pyinstaller.org) | Launcher images and packaging |

## License

GNU GPL v2 or later ([LICENSE](LICENSE)). Third-party components keep their own licenses.

Unicorn Overlord is a trademark of its owners. This project
contains no game code or assets; it only runs a copy you dumped yourself.
