# Troubleshooting

## Where things are

The **data directory** holds settings, saves and logs:

| How you run the port | Data directory |
|---|---|
| Packaged build (`.exe` or `.AppImage`) | `data/` beside the program |
| From the source tree | `run_uo/` in the repository (or `VW_DATA_DIR`) |

Inside it: `vw.ini` (settings), `launcher.json` (the game folder), `game/` (the installed dump),
`user/` (saves and shader caches), `out/` (the prepared game image, rebuilt when needed), `logs/` (one unique log per run,
newest 10 kept), `last_run.log` (live copy of the newest log segment). Each run has at most
two 8 MiB segments (`.log` and `.log.1`) and a small system summary (`.json`). Saves are backed up automatically
before each start.

`launcher.json` keeps `game_dir` and `source_dir` relative to the program folder when they are inside it
(`data/game`), so the program folder can be moved or copied to another drive and still finds its game.
A relative path there is always read from the program folder, whatever directory the program is started from.
An older setting pointing to an installed data/game copy is updated at launch when the moved program
has a valid data/game folder. On Linux, the program folder is the folder containing the AppImage.

## Setup refuses the game folder

- The folder must contain `eboot.bin`, `sce_module/` and `sce_sys/` directly.
- For **CUSA36381 version 01.04**, merge the 1.04 update into the base game and replace
  matching files. Both the official Asia version and the fan English patch work.
- The **Hong Kong 1.05 package** (`HP0177-CUSA36381_00-UNICORNOVERLORD0-A0100-V0105`)
  also works. It reports app version 01.00 and master version 1.05. The original 01.00 base
  game alone is unsupported.
- To choose another folder later, open the in-game menu (**Insert**) → **Extras** → **Change game folder**,
  or start the program with `--choose-game`.
- Installing needs about 7 GB free in the data directory when the dump is on another drive (on
  the same drive the files are hard-linked and need no space). A cancelled or failed install
  continues where it stopped on the next start.

## The game does not start or closes at once

1. Open `last_run.log` or `logs/` in the data directory (the error dialog offers to open it).
2. Look for a line starting with `STOP:` (something the port does not support yet) or
   `Guest fault` / `Host fault` (a crash, followed by where it happened).
3. Check the GPU line near the top: the port needs a Vulkan 1.3 GPU and an up-to-date driver.
4. `Failed to query surface capabilities: ErrorUnknown`: the graphics driver cannot show any
   Vulkan window at the moment. Seen on Windows with an AMD driver after the PC woke from sleep
   (other Vulkan programs failed too); restarting the PC fixes it.
5. `STOP: cannot create 6080 MiB of guest memory (error 1450)` (Windows): the game reserves its
   console's memory (about 6 GB) at start, and Windows had too little RAM and page file left.
   Most often an earlier copy closed with Alt+F4 is still running: end `vwport.exe` in Task
   Manager (the launcher offers to do it), or restart the PC. Otherwise close other programs and
   let Windows manage the page file size (System → Advanced system settings → Performance).
6. If the game closes right after the `GPU selected:` line, start it once with the environment
   variable `VW_PIPELINE_BINARIES=0` (already the default on NVIDIA) and attach both logs to
   a bug report.
7. `STOP: CPU lacks required x86-64 AVX instruction set`: PS4 game binaries use AVX instructions
   throughout the executable and require a CPU with AVX (Intel Sandy Bridge 2nd-gen Core / AMD
   Bulldozer, 2011 or newer). On pre-Haswell CPUs that have AVX but lack BMI1, MOVBE, or LZCNT
   (such as Intel Sandy Bridge / Ivy Bridge or AMD Bulldozer / Piledriver), the port automatically
   enables a built-in compatibility + native JIT trampoline layer at startup with zero impact on
   modern CPUs.

## Controller left stick also moves the mouse cursor

If moving the controller's left stick drifts the battle-map cursor or fights your stick input while
Steam is running in the background, Steam Input's **Desktop Layout** is translating controller stick
motion into mouse movement. The port automatically suppresses brief host mouse motion while a
physical controller stick is deflected; for best results you can also disable Steam's Desktop
Configuration for controllers or add the launcher as a non-Steam game with a Gamepad template.

## Local PS4-style trophies

Trophies are tracked offline in `user/trophies.bin` inside your data directory and display a
PS4-style notification banner with chime and artwork extracted from your game dump's
`sce_sys/trophy/trophy00.trp`. Open **Insert** (or **L2 + R3**) → **Trophies** to view progress,
reveal hidden trophies, or preview the notification banner. Trophies are local-only and do not sync
with PSN.

## Which log should I attach?

The failure dialog opens or exports the log from the failed launch, even if another launch has since started. It checks both the current and previous log segments for an error message. If no log was created, the dialog says so. **Tools → Diagnostics** independently selects the latest available run. Review the ZIP contents before sharing.

## The log says the graphics device was lost

`GPU crash: the graphics device was lost` (exit code 23) identifies a Vulkan device-loss
failure. This alone does not establish whether the cause is in the port, driver or hardware.
Try a current driver and native render resolution; report the exact scene, graphics settings
and driver version with the failed run's diagnostics.

## Black screen, wrong colours or missing graphics

- Try the [safe launch option](PREVIEW.md) on development builds. Report the scene, driver, screenshot and the log lines starting with `Native:`. The last desktop release with a shadPS4 option was [v1.8.0](https://github.com/hachi23/unicorn_overlord_pc/releases/tag/v1.8.0). Keep that installation separate and back up saves before testing it.
- Set the render resolution back to native (1080p).
- If an option change stops the game from starting, the next start restores the previous
  options by itself.

## The game freezes

Start it with `VW_HANG_DUMP=5`. Every 5 seconds the log then shows where each game thread is.
Attach that log to the bug report.

## Reporting a bug

When the game stops with an error, answer **Yes** in the error dialog: it shows the newest run's
log with your folders redacted, lets you edit it and saves a ZIP. You can also start the program
with `--export-diagnostics` (for example `"Unicorn Overlord.exe" --export-diagnostics`). Attach it to an issue using the bug report template.
The export includes only that run's log segments and system/settings summary. It excludes
game data, saves, keys and shader caches. Known local paths are redacted; review for other
personal information before sharing. During a hang, run the program a second time with
`--export-diagnostics` to export the active run without closing the game. Very large legacy logs are limited to 16 MiB per exported segment.

You can also attach the timestamped `.log` and `.log.1` manually, after checking for personal
paths. If you restarted the game, select the earlier failed run rather than `last_run.log`. See
[CONTRIBUTING.md](../CONTRIBUTING.md#reporting-bugs) for what helps most.
