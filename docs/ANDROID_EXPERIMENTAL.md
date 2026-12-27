# Android experimental pre31

This is a test build for 64-bit Snapdragon Adreno devices with Android 12 or newer and Vulkan 1.3. The target is 60 FPS. Frame rate, temperature and memory use vary by device and scene. Sustained 1080p60 and compatibility with every 8 GB phone remain unverified.

1. Back up saves before upgrading. Install the APK over your existing pre27–pre30 installation. If Android rejects the signature, keep your current installation and saves.
2. Select a merged game folder or use separate PKG files. For CUSA36381 use the base and 01.04 update, including English V1 or V2, or the HK 1.05 base alone. No game files are included.
3. Verify the game, then choose **Build ARM64 code on this phone**. Leave room for the game, build files and any staged update. After an interruption reopen the launcher and follow its verification or build prompt.
4. Start without mods. If Android reports a system driver below Vulkan 1.3 (or if a custom Turnip build is incompatible with your Adreno generation), the renderer automatically falls back to the system Vulkan driver when possible, or you can switch in **GPU Driver** in the launcher. Test [supported mods](MODDING_GUIDE.md) individually on a spare save. Mission mods require 01.04.

The experimental APK continues the pre27 local debug signing key for upgrade compatibility. A release built with a different key cannot update these installs in place. This is a direct-install test channel. Keep the signing key private.

## Diagnostic logs (`Downloads/UnicornOverlord/`)

Logs are written automatically to your phone's public **Downloads** folder (no storage permissions required on Android 10–16):

- `Downloads/UnicornOverlord/last_run.txt` — native startup, device/SoC/page-size/Vulkan diagnostics, crash signal & ARM64 backtrace, and renderer stats.
- `Downloads/UnicornOverlord/launcher.txt` — launcher lifecycle, verification, build, and driver/mod actions.

You can also tap **Diagnostic Logs** right inside the launcher to view or share either file directly. When reporting an issue, attach `last_run.txt` (and `launcher.txt` if it fails before launching the game) and exclude your game files and private data packs.

## Touch controls & menu

Tap the **Menu** button in the upper right to open the landscape side-rail touch menu (**Display**, **Performance**, **Controls**, **Overlay**, **Game**, **Trophies**). Swipe vertically anywhere over the options pane to scroll, or drag the scrollbar.

- **Display** — screen fit, VSync, Anime4K, FSR 1, and RCAS sharpening with inline segmented controls and `[-]`/`[+]` steppers.
- **Performance** — FPS cap, lower-resolution effects, render resolution, and aspect ratio. Close and reopen the game to apply restart settings.
- **Controls** — virtual gamepad toggle, touch button opacity (20%–100%) and size (70%–130%), prompt icon style, stick dead zone, and tabbed Controller/Keyboard button remapping.
- **Overlay** — live performance HUD preview, 2-column metric toggles, corner anchor, layout style, scale, and opacity.
- **Game** — gameplay toggles (True Zenoiran, live Battle Preview mode, live Freeze Battle Timer), text language, and build/log info.

**Resume Game** saves changed settings. Quitting loses unsaved game progress.

## Local PS4-style trophies

**Menu → Trophies** shows your offline trophy collection with Platinum/Gold/Silver/Bronze breakdown, official English descriptions, earned timestamps, and real artwork extracted directly from the game's `sce_sys/trophy/trophy00.trp` archive (with a crisp vector crest fallback when unavailable). Tap **Preview PS4 Notification** to test the animated PS4-style slide-in banner and crystalline bell chime across Bronze, Silver, Gold, and Platinum tiers without unlocking anything. **Show Hidden Trophies** reveals hidden story trophies. Earning all 50 regular trophies automatically awards the **Almighty Unicorn** Platinum trophy.

Trophies are offline and shared across the installation's game saves. They do not sync with PSN. Importing a save does not automatically award past trophies. Records are stored separately from game saves in internal app storage. Clearing app data or uninstalling can erase them.

## GPU drivers

Use **GPU Driver** in the launcher to import a trusted compatible Turnip ZIP or ARM64 shared library. Imported drivers run native code. The importer checks the device page size and preserves the previous file on a failed import. If a custom driver fails to initialize on your GPU (for example, an Adreno 6xx/7xx Turnip build on an Adreno 8xx device), the runtime automatically falls back to the system Vulkan driver and logs the reason to `Downloads/UnicornOverlord/last_run.txt`. You can also switch back via **GPU Driver → Use system driver**. A graphics error does not require rebuilding the game code.

Android keeps separate compiled Vulkan pipelines for each driver cache UUID. The first trip through a scene with a new driver can take longer. Repeat the same scene with the same resolution and effects settings before comparing frame times.

## Checking a candidate build

With Android SDK build-tools on PATH, run the following from the source checkout. Supply the previous trusted APK for the same distribution channel.

```sh
tools/android/verify_experimental.sh candidate.apk previous.apk
```

This checks the signing certificate, version increase, native library set, page alignment and required compiler assets. Also run Gradle lint and test an in-place upgrade before publishing.

## Turnip driver comparison & optimization results on RMX3310

All measurements below ran on **Realme GT2 (`RMX3310`)**, Android 14, Snapdragon 888 (`SM8350`), Adreno 660, CUSA36381 `01.04` at **1080p**, VSync on, reduced effects on, Anime4K/FSR/RCAS off, at the same daytime Command Post scene in *The Unicorn Ring* using `python3 tools/android/frame_times.py --seconds 10 --device-stats --histogram` (two consecutive 10 s captures per launch).

### 8-Driver Turnip Sweep (pre31 baseline build)

| Rank | Driver | Mesa Revision | Run 1 FPS | Run 2 FPS | Replay CPU | GPU Busy | Battery Temp |
|---:|---|---|---:|---:|---:|---:|---:|
| **1** | **Turnip v26.0.0 R8** (standard) | Mesa 26.0.0 (`5ac41be677`, K11MCH1) | **56.0** | **54.7** | **2.73 ms** | 98.1% | 35.4→36.7 °C |
| **2** | **Turnip v26.0.0 R7** (standard) | Mesa 26.0.0 (`e0fbf9a908`, K11MCH1) | **55.9** | **54.3** | 3.05 ms | 98.6% | 32.0→33.7 °C |
| 3 | Turnip v26.0.0 R7 GMEM | Mesa 26.0.0 (`68fb3a601c`, forced GMEM) | 53.2 | 51.8 | 3.15 ms | 99.1% | 33.7→35.4 °C |
| 4 | Turnip v26.0.0 R8 GMEM | Mesa 26.0.0 (`5ac41be677`, forced GMEM) | 52.8 | 51.4 | 3.48 ms | 99.6% | 36.7→38.0 °C |
| 5 | Turnip v26.0.0 R8 Sysmem | Mesa 26.0.0 (`5ac41be677`, forced Sysmem) | 52.4 | 50.4 | 3.81 ms | 93.0% | 37.5→37.7 °C |
| 6 | Turnip v25.3.0 R11 | Mesa 25.3.0 (`07f3b62d59`, K11MCH1) | 49.6 | 49.0 | 3.46 ms | 99.2% | 30.3→32.0 °C |
| 7 | stable-turnip V2 | Mesa 26.2.3 (`fbc44a3bcc`, whitebelyash) | 44.4 | 49.3 | 3.89 ms | 93.8% | 36.4→36.7 °C |
| 8 | mainline-turnip V32 | Mesa 26.3.0 (`9c7e022677`, whitebelyash) | 45.5 | 44.6 | 4.36 ms | 96.3% | 35.9→36.3 °C |

**Recommendation for Adreno 6xx:** Use standard auto-tiling **Turnip v26.0.0 R8** (or R7). Forced GMEM and forced Sysmem variants are 3–4 FPS slower than auto-tiling, and newer Mesa 26.2/26.3 experimental builds currently exhibit higher command replay CPU overhead on this workload.

### Pre31 Shader + `-O3` Optimization Gain (on winning Turnip v26.0.0 R8)

Early transparent-pixel `discard` in `map_sprite.frag` and `sprite_tone.frag`, conditional `blur` texture sampling in `map_composite.frag` (skipping the blur fetch across ~70% of the screen where `mask <= 0`), CPU zero-alpha map draw skipping, and `-O3` ARM64 native compilation produced a dramatic frame-pacing improvement at full 1080p:

| Build (Turnip v26.0.0 R8) | Run 1 FPS | Run 2 FPS | p95 Frame Time | Frames ≤ 16.8 ms | Replay CPU | GPU Wait | Battery Temp |
|---|---:|---:|---:|---:|---:|---:|---:|
| Baseline | 56.0 | 54.7 | 33.30 ms | 86.7% (490/565) | 2.73 ms | 0.59 ms | 35.4→36.7 °C |
| **Optimized pre31** | **59.3** | **57.3** | **16.89 ms** | **90.8% (546/601)** | **2.38 ms** | **0.10 ms** | 37.0→37.5 °C |
