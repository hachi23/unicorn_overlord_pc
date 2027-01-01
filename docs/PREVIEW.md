# Desktop v1.9.3 guide

v1.9.3 follows v1.9.2 with quality-of-life, save/install safety, renderer stability and diagnostic improvements. Close the game before editing any saves. Keep a separate copy of the entire user folder when moving between versions.

## Installation and save recovery

Setup stages the game in `game.install/game.partial` beside `game/`. It can resume a matching copy. Once the copy is ready, setup moves the previous installation aside and renames the staged folder into place. On restart, the launcher restores the previous installation if the swap stopped between renames. If verification fails, keep both folders and the manifest.

The launcher checks for interrupted desktop save transactions before play and save operations. It restores the previous title directory if the replacement never reached its final location. If recovery reports ambiguous or unsafe files, keep the game closed and preserve the entire user folder, including `savedata/1/.CUSA36381-import`. The launcher blocks play and save changes until recovery succeeds.

## Launch recovery and performance

Select **Image → Safe launch** or use `--safe-mode`. The launcher offers this after two unsuccessful exits. It uses a temporary 720p, 30 FPS configuration with VSync off, bypasses the native pipeline cache and disables mods and external patches. Launch normally to use your existing configuration again. Safe launch still uses your real saves.

Choose a preset under **Image** and review the individual options before Play. On Steam Deck try the 40 FPS preset at 40 or 80 Hz, 45 FPS at 90 Hz, or Battery at 30 FPS. Open the controller overlay with R3 + L2. Hardware and driver overrides may lock individual options.

## Skipping the launcher and update checks

To launch straight into the game without opening launch options, select **Tools → Skip launcher on start → On** and press **Play** (this writes `skip_launcher=1` to `vw.ini`). Pass `--launcher` to open launch options again, or `--play` for a one-time direct launch.

For one desktop launch, add `--skip-update-check` to the launcher command. This bypasses the online check even with `--play`. A Steam launch option stays active until you remove it.

To disable future checks, select **Tools → Check for updates → Off** and press **Play**. The current startup check runs before the panel opens. Cancel and Safe launch leave the saved choice alone. The in-game **Check for updates at start** option uses the same `check_updates` key in `vw.ini`. Set `VW_UPDATES=0` to override the preference without changing it. **Skip this version** still checks for later versions. If an update download fails on a poor connection, click **Skip update** or wait for the error to auto-skip and launch the current version.

## Update recovery

Windows waits for the previous launcher to close and stages the new files on the installation drive. Linux stages the AppImage on the same filesystem as the installed image. Allow room for an extra copy of the program.

The updater keeps a backup while the replacement launcher starts. If replacement fails or the new process exits before confirming startup, the updater attempts to restore the previous files. This includes an early exit with code zero. The replacement skips the online update check for that launch.

Startup is confirmed when the launcher constructs the options panel, initializes the setup or recovery dialog, or reaches the direct launch handoff. You can cancel at that point without undoing the update. Crashes after confirmation and gameplay regressions still require manual downgrade.

If startup remains unconfirmed after 30 seconds or the updater cannot determine whether the replacement is still running, it keeps the backup in the recovery folder. It will not overwrite a potentially running program or start a second copy. On Linux the original process continues to wait for the replacement so Steam can track it.

After startup confirmation, the updater writes `COMMITTED` with the value `confirmed` in the recovery folder before cleaning it up. If cleanup fails, the updater can retry it later. A missing or invalid marker leaves the backup protected. Never create the marker manually.

If power loss interrupts an update or restoration fails, close the game and launcher. Keep the installation, the recovery folder and a copy of your data directory, including any custom `VW_DATA_DIR`. An unconfirmed recovery folder blocks another update.

- **Windows** — Look beside the launcher for `.update-old`. The file `plan.json` lists incoming entries and which ones existed before the update. The `original` folder holds entries moved out of the installation. The `staged` folder contains incoming files. For a mixed installation, extract a known working release into a **fresh folder** and copy your saved data directory there. Keep the old installation until you confirm that saves load.
- **Linux** — Show hidden files beside the AppImage. For `Game.AppImage`, the backup is `.Game.AppImage.update-old/original`. Keep the current image separately and copy a complete, verified backup back to its original name with executable permission. If the backup is missing or incomplete, use a known working release instead.

After verifying the recovered installation, move any remaining recovery folder outside the installation before updating again.

## Shader cache recovery

If graphics problems start after an update, try **Safe launch** first. It bypasses Vulkan pipeline data and warm-up history for that run. It can still use or regenerate converted shaders.

On Windows and other platforms without safe directory-relative deletion, **Tools → Shader cache** reports usage only. On Linux, close any running game and choose **Tools → Shader cache → Review / clear**. Check the file count and size. Press Back to cancel or confirm again to clear. If the files change between checks, review them again. Expect a longer first launch and possible stutter as pipelines rebuild.

The launcher checks generated files in the active user folder’s `native_shaders` directory and completed `out/shaders-*` generations in the data folder. It leaves saves, mods, settings, unrelated files and external shader directories alone. Clearing also removes the old `pipelines.bin` when present.

Pipeline files are separated by GPU, driver, cache UUID, converter version and blur mode. Startup checks the header and checksum. The log reports a cold, loaded or bypassed cache and indicates when invalid data was ignored.

## Saves

Select a source, an empty destination if needed, and an action. Choose **Run**. Confirm the displayed operation or press Back to cancel.

- **Back up all** snapshots changed saves. The ten most recent snapshots are retained. **Restore all** replaces the full set after copying your current saves.
- **Duplicate** keeps the original. **Export slot** creates a .uosave archive containing one desktop slot and its shared progress block. Treat it as private. **Import slot** keeps local progress. **Import + progress** refuses to replace different global progress. Start the game once to initialize the destination index. Choose an empty slot from 1 to 99.
- **Tools → Switch saves** searches two levels down and accepts mixed-case filenames. Choose one backup at a time. Duplicate slot numbers and multiple backup folders stop the import. Shared progress comes only from the folder containing the selected slots. If the desktop clear record or Library already contains different progress, choose **Yes** to replace it, **No** to keep it and import only slots, or **Cancel** to stop. The result shows the number of known names before scanning the saves and the number of name keys translated. A zero count can mean that the save has no matching keys.
- **Repair import** updates an existing converted Switch save. If gathering spots are damaged, prefer reimporting the original. **Partial recovery** discards damaged spots after confirmation and backs up the old slot.
- **Recover battle** creates a separate map slot for supported imported battle saves. Load the new slot to restart the battle. The original remains available. Direct mid-battle resume may still fail.

### Move all saves between desktops

1. In **Saves → Action**, select **Export snapshot (.uosnap)** and choose **Run**. Pick a separate exchange folder outside the user directory. The launcher creates a uniquely named file.
2. Copy the private `.uosnap` file to a separate exchange folder on the other desktop. Close the game there.
3. Choose **Saves → Action → Import snapshot (.uosnap)** and **Run**. Select the file and review the source, time and slot count. Import replaces all saves, including shared progression. The importer verifies a safety backup of existing saves before replacement.
4. If local saves have diverged, the launcher asks again before overwriting them. Choose **No** to keep them. Export those saves separately before retrying if you want both versions.

## Mod profiles

Open the Mod Manager with `--mods`. Save a .uomods file to record folder order and enabled states. Profiles contain no mod files. Loading refuses missing folders and disables newly installed mods absent from the profile. **Check conflicts** reviews dependencies, gameplay edits, selected external XML patches, native setting overrides and overlapping file contents. [Read the conflict report](MODDING_GUIDE.md#reading-a-conflict-report) before playing. The check cannot predict every interaction between scripts or merged data.

Select a mod and open **File inventory** to compare paths and sizes against the base and patch archives. An existing path can contain unchanged data. For loose translation JSON the inventory counts distinct numbered entries.

**Tools → Translation template → Export JSON** creates `Translation template/MsgSheet` under the folder you choose. Export refuses to replace an existing sheet folder. Choose a location outside the mods directory while editing. Simplified Chinese uses `Unicorn_CN.CPK`. Other selections use `Unicorn_TW.CPK`. Keep only the entries you want to replace before importing your mod.

Authors can add optional arrays of folder names to mod.json. For example, `{"requires":["Base"],"conflicts":["Alternative"]}` warns if Base is absent or loads later, or if Alternative is enabled.

## Tools and controller feedback

Use **Tools** to open Mod Manager, import a Switch save folder, review diagnostics before export or open your save directory. Focus **Diagnostics** to see the latest log’s modification time, size and whether a system summary file exists. This reads file metadata only. Select **Review log** to inspect the redacted export before saving a ZIP.

Use **LB/RB** to switch files and the **D-pad** to scroll by line (up/down) or page (left/right). Check every tab for personal details. You can edit the text with a keyboard. Press **A** twice to save a new ZIP under `data/diagnostics/`. Press **B** to cancel confirmation or close the preview. The desktop save button opens a file picker. Nothing is uploaded.

Launcher vibration is optional. Choose a strength to feel a short pulse while navigating with a controller. **Vibrate** sends a test pulse even if navigation feedback is off. This setting applies only to the launcher.

The Saves tab shows the recorded date and format when available. **Delete manual** requires confirmation, snapshots the save set and refuses autosaves or an inconsistent index. It needs an existing empty record as a template. Restore the snapshot to undo deletion. Restoring replaces the entire save set.

## Toggle R2

By default, hold R2 to fast-forward. Enable **Controls → Toggle fast-forward (R2)** in the overlay to press once to hold R2 and again to release it. This applies to every R2 binding, including other uses of R2. The setting is `fast_forward_toggle=1` in `vw.ini`, with `VW_FAST_FORWARD_TOGGLE=1` as an override.

## Automatic controller profiles

Connect a controller and open **Controls** in the in-game overlay. Check **Remember controls for this model** before changing bindings or tuning the sticks. The first profile copies the current shared settings. Close the overlay to save your changes.

The runtime recalls controller button mappings, both dead zones, their linked state, both response curves and the trigger threshold when that model reconnects. Uncheck the option to return to shared settings. Checking it again recalls the saved profile. Reset affects only the currently selected settings.

**Reset controller** returns the current button layout to factory defaults. With a model profile enabled, this leaves the shared layout intact. **Reset keyboard** always applies globally. If you disconnect the controller during a remap, start that remap again after reconnecting.

Profiles use the SDL controller identifier. Identical models can share a profile. USB, Bluetooth and Steam Input can present different identifiers for the same device. If the checkbox is absent, the runtime is using shared settings.

## In-game overlay feedback

Under **Controls → Controller vibration**, raise **Overlay feedback** above zero for a short pulse on directional input and button navigation in the settings overlay. Feedback is off by default. Enable **Remember controls for this model** first to save a separate intensity for the current controller.

**Test vibration** sends a short pulse at the chosen strength, or 25% when navigation pulses are off. A successful test means SDL accepted the request. Some controllers and wireless receivers lack motor support. Uncheck **Allow vibration in game** to stop active vibration and mute all runtime requests across controllers, including the test. The launcher's navigation setting is independent.

This preview does not generate combat impacts or vibrate in the game's own menus.

## In-game controller tuning

Open the overlay with Insert or R3 + L2, then open **Controls → Stick response and triggers**. The original 15% dead zone applies to both sticks until you unlink them. Raise the affected stick’s dead zone just enough to stop unwanted movement. Negative response values slow fine movements near the center, while positive values speed them up. Full travel is preserved. Use **Reset stick and trigger settings** to restore linked dead zones, linear response and 12% trigger activation.

If Steam Input produces unwanted mouse movement, try **Controls → Battle map mouse → Cursor speed** at zero. This keeps mouse clicks active. The normal value is 100%. Mouse speed and keyboard mappings remain shared.

## Verification status

The [2.0 release gates](dev/ROADMAP.md#20-release-evidence) require reports from the same clean commit with verified artifact hashes. Automated checks cover the workflows above. Full campaign, DLC and physical hardware coverage remain open.
