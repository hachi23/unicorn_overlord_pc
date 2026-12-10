# Unicorn Overlord PC — Modding & Switch Mod Conversion Guide

This guide covers both:
1. **Players** who want to import and run existing Nintendo Switch mods (from Ryujinx, Yuzu, Eden,
   Atmosphere, GameBanana, NexusMods, or `melisand.re`).
2. **Mod authors** who want to create, test, validate, and package brand-new mods for Unicorn
   Overlord PC.

Your original game dump is **never modified**. Every launch builds a temporary link/overlay view in
`out/mod-game-*` and cleans it up when the game exits.

---

## Part 1: Importing Existing Switch Mods

### Option A — Drop-in (Emulator-style, zero conversion step)

Extract a Switch mod `.zip` into `data/mods/<Mod Name>/` (or `mods/<Mod Name>/` when running from
source). All standard Switch emulator and Atmosphere layouts are detected automatically:

```text
data/mods/
  My Switch Mod/
    romfs/
      UnicornPatch.CPK          # or Unicorn.CPK, Unicorn_US.CPK, or loose folders (Script/, OTM/, ...)
  Another Switch Mod/
    atmosphere/contents/010069401ADB8000/romfs/
      UnicornPatch.CPK
  Wrapped Archive Mod/
    SomeMod v1.2/
      010069401ADB8000/romfs/
        Script/UcBattle.asb
```

On launch, the port automatically:
- Merges Switch `UnicornPatch.CPK`, `Unicorn.CPK`, and loose internal folders (`Script/`, `OTM/`,
  `DbReg/`, `GUI/`, `Chara/`, `CharaImg/`, `NodeNetworkData/`, `Sound/`, etc.) into the overlay's
  `UnicornPatch.CPK` (mounted above `Unicorn.CPK`).
- Preserves all untouched PS4 files and stacks multiple mods cleanly in load order.
- Converts Switch NVT `.ftx` textures to PS4 GNF `.ftx` automatically (using the PS4 game's
  matching texture as template, cached in `out/switch_textures/`). Unconvertible textures are
  skipped safely so the PS4 textures stay intact.
- Caches the merged `UnicornPatch.CPK` in `out/mod_cache/` so subsequent starts are fast and
  automatically rebuild when any mod file or load order changes.

### Option B — One-Command Import & Pre-Conversion

To import a Switch mod `.zip` or folder directly into `mods/` and pre-convert its Switch `.ftx`
textures up front:

```sh
# From source:
python3 scripts/mod_tools.py import path/to/switch_mod.zip \
    --mods-dir data/mods --game path/to/CUSA36381

# Or inspect what is inside a Switch mod before importing:
python3 scripts/mod_tools.py inspect path/to/switch_mod.zip

# Packaged Windows / Linux builds (no Python required):
"Unicorn Overlord.exe" --convert-switch-mod path/to/switch_mod.zip
./Unicorn-Overlord-x86_64.AppImage --convert-switch-mod path/to/switch_mod.zip
```

### Compatibility Matrix (Switch Mods -> PS4 PC Port)

| Switch mod content | Status | Notes |
|---|---|---|
| `UnicornPatch.CPK` / `Unicorn.CPK` (partial or full) | **Supported** | Merged into overlay `UnicornPatch.CPK`; multiple mods stack cleanly |
| `Unicorn_US/FR/DE/IT/ES.CPK` (text / translations) | **Supported** | Merged into language archives & Western language slots |
| Loose `Script/*.asb`, `OTM/*.otm`, `DbReg/*`, `GUI/*.mbs`, `NodeNetworkData/*.nnd`, `Sound/*` | **Supported** | Binary formats are identical between Switch and PS4 |
| Switch `.ftx` textures (NVT `.texI` / `.texM`) | **Auto-converted** | Converted to PS4 GNF tile mode 13 when a PS4 template exists; otherwise skipped |
| `exefs/*.ips` (IPS32) and `exefs/*.pchtxt` | **Not directly runnable** | Switch `exefs` patches modify ARM64 instructions; PS4 `eboot.bin` is x86-64. Detected and reported in the log while any `romfs/` files in the same mod still apply |

### Managing Load Order & Toggling Mods

**GUI Mod Manager (Windows & Linux):**

```sh
# From source:
python3 scripts/mod_manager.py --mods-dir data/mods --config data/mods.json --game path/to/CUSA36381

# Packaged builds:
"Unicorn Overlord.exe" --mods
./Unicorn-Overlord-x86_64.AppImage --mods
```

**CLI:**

```sh
python3 scripts/mod_tools.py status  --mods-dir data/mods --config data/mods.json
python3 scripts/mod_tools.py disable "Mod Name" --config data/mods.json
python3 scripts/mod_tools.py enable  "Mod Name" --config data/mods.json
python3 scripts/mod_tools.py order   "Base Overhaul" "My Tweaks" --config data/mods.json
```

Later mods in `order` win when two mods modify the same file. Set `VW_MODS_ENABLED=0` to launch
once with all mods disabled.

---

## Part 2: Creating New Mods from Scratch

All authoring commands live in `scripts/mod_tools.py` (or `"Unicorn Overlord.exe" --mod-tools ...`
in packaged builds).

### Step 1 — Scaffold a New Mod

```sh
python3 scripts/mod_tools.py new "My Balance Mod" \
    --mods-dir data/mods \
    --author "YourName" \
    --description "Rebalances early-game units and shops" \
    --template data
```

Available `--template` presets:
- `basic`: `Script/` + `MsgSheet/`
- `text`: `MsgSheet/`
- `data`: `Script/` + `OTM/` + `DbReg/`
- `full`: `Script/` + `OTM/` + `DbReg/` + `GUI/` + `MsgSheet/` + `CharaImg/`

This creates `data/mods/My Balance Mod/` with a `mod.json` manifest (ignored by the game's
filesystem overlay) and `README.md`.

### Step 2 — Browse & Extract Vanilla Game Files

List files inside the game's CPKs (automatically resolving `UnicornPatch.CPK` over `Unicorn.CPK`
so you always see the latest version):

```sh
# List all .asb scripts
python3 scripts/mod_tools.py list path/to/CUSA36381 --filter "Script/*.asb" --limit 50

# List all OTM tables
python3 scripts/mod_tools.py list path/to/CUSA36381 --filter "OTM/*.otm" --limit 50

# List files inside a specific archive
python3 scripts/mod_tools.py list path/to/CUSA36381 --archive Unicorn_TW.CPK
```

Extract the files you want to edit directly into your mod folder (CRILAYLA compression is
automatically decompressed so the files are immediately editable):

```sh
python3 scripts/mod_tools.py extract path/to/CUSA36381 "Script/UcBattle*.asb" "data/mods/My Balance Mod"
```

### Step 3 — Edit Files

#### Text / Dialogue / Skill Descriptions (`MsgSheet/*.json`)
Export all text sheets as UTF-8 JSON:

```sh
python3 scripts/mod_tools.py export-text path/to/CUSA36381 "data/mods/My Balance Mod"
```

Edit any sheet in `MsgSheet/*.json` (for example `MsgSheet/UcSysMsg.json`). Delete entries you did
not change so your mod only overrides the specific lines you edited—this lets multiple text mods
combine entry-by-entry without conflicts!

Keep control codes such as `\n`, `#(2)`, and `%.0f` intact, and do not invent entry numbers outside
the sheet's existing range.

#### Game Scripts, Tables & Layouts (`Script/`, `OTM/`, `DbReg/`, `GUI/`, `NodeNetworkData/`)
Edit the extracted `.asb`, `.otm`, `.mbs`, `.nnd`, etc. files in place inside your mod folder.
You do **not** need to repack them into a `.CPK`—leaving them as loose files inside your mod
folder makes your mod tiny, easy to inspect, and automatically compatible with other mods!

#### Textures (`.ftx` ↔ `.dds`)
Inspect any `.ftx` file to check its platform, dimensions, and block format:

```sh
python3 scripts/mod_tools.py ftx-info path/to/CharaImgADL.ftx
```

To edit a PS4 `.ftx` texture (BC1–BC7, including portraits, UI, and fonts) in GIMP, Paint.NET,
Photoshop, or Krita, detile it losslessly to a DX10 `.dds` and retile it back using the vanilla
PS4 `.ftx` as template:

```sh
# 1. Export vanilla PS4 .ftx -> lossless DX10 .dds
python3 scripts/mod_tools.py ftx-to-dds CharaImgADL.ftx CharaImgADL.dds

# 2. Edit CharaImgADL.dds and save as BC7/BC4 DDS, then pack back to PS4 .ftx
python3 scripts/mod_tools.py dds-to-ftx CharaImgADL.dds vanilla/CharaImgADL.ftx "data/mods/My Mod/CharaImg/CharaImgADL.ftx"
```

If you are converting a Switch `.ftx` texture manually against a PS4 template:

```sh
python3 scripts/ftx.py switch_texture.ftx ps4_template.ftx out_ps4.ftx
```

#### Code Patches (`patches/*.xml`) & Built-In Native Gameplay Hooks
To scaffold a shadPS4/GoldHEN XML code patch for PS4 x86-64 `eboot.bin`:

```sh
python3 scripts/mod_tools.py new-patch "My Code Mod" --patches-dir data/patches --author "YourName"
```

To see built-in PS4 native gameplay hooks (such as *Imperfect Battle Preview*, *Hide Battle
Forecast*, *Battle Timer Freeze*, and *Unlock True Zenoiran*) that a mod can activate via
`mod.json` `native_env`:

```sh
python3 scripts/mod_tools.py hooks
```

```xml
<?xml version="1.0" encoding="utf-8"?>
<Patch>
  <TitleID><ID>CUSA36381</ID></TitleID>
  <Metadata Title="Unicorn Overlord" Name="My Code Mod" Author="YourName"
            AppVer="01.04" AppElf="eboot.bin" isEnabled="true">
    <PatchList>
      <Line Type="bytes" Address="0x009ADEDF" Value="05"/>
    </PatchList>
  </Metadata>
</Patch>
```

Notes for XML code patches:
- Addresses are PS4 virtual addresses (eboot base `0x400000`, so file/vaddr offset `0x5ADEDF` is
  `0x009ADEDF`).
- Supported `Type` values: `bytes`, `bytes16`, `bytes32`, `bytes64`, `float32`, `float64`, `utf8`,
  `utf16`.
- `mask` (pattern) lines and out-of-bounds addresses are rejected with a warning in the log.

### Step 4 — Validate & Diff Your Mod

Before testing or publishing, run `validate` and `diff`:

```sh
# Check layout, JSON sheet indices, CPK integrity, Switch .ftx convertibility, and exefs warnings
python3 scripts/mod_tools.py validate "data/mods/My Balance Mod" --game path/to/CUSA36381

# Review every modified/added file and byte delta against vanilla
python3 scripts/mod_tools.py diff "data/mods/My Balance Mod" path/to/CUSA36381
```

### Step 5 — Package for Sharing

Package your mod into a clean `.zip` (automatically skipping `.git`, `__pycache__`, `.DS_Store`,
etc.):

```sh
# PC port format (extract straight into data/mods/):
python3 scripts/mod_tools.py pack "data/mods/My Balance Mod" dist/MyBalanceMod-PC.zip --format pc

# Cross-platform Switch Atmosphere layout (for sharing data/text mods with Switch players):
python3 scripts/mod_tools.py pack "data/mods/My Balance Mod" dist/MyBalanceMod-Switch.zip --format switch
```

---

## Unicorn Overlord Internal Archive Reference

| Directory inside CPK | Typical extensions | Contents |
|---|---|---|
| `Script/` | `.asb` | Compiled game scripts and event/battle logic |
| `OTM/` | `.otm` | Object/map/stage/fort/shop data tables |
| `DbReg/` | `.drg` | Core database registries |
| `NodeNetworkData/` | `.nnd` | Overworld / stage node network graphs |
| `MsgSheet/` | `.fms` (or `.json` in mods) | All dialogue, menus, skills, item names, and UI strings |
| `GUI/` | `.mbs`, `.ftx` | UI layout definitions and interface textures |
| `Chara/`, `CharaNpc/`, `CharaOp/` | `.mbs`, `.ftx` | Character animations and sprite sheets |
| `CharaImg/`, `CharaFace/` | `.ftx`, `.mbs` | Character portraits and dialogue faces |
| `BattleBG/`, `FieldBG/` | `.bbs`, `.ftx`, `.mpd` | Battle and overworld backgrounds |
| `Font_4K/` | `.ftx` | Game fonts |
| `Help/` | `.ftx` | Tutorial and help images |
| `Sound/` | `.acb`, `.awb`, `.acf` | CRI ADX2 audio banks |

---

## Best Practices & Troubleshooting

- **Ship only the files you changed.** Avoid shipping a full 1 GB `UnicornPatch.CPK` when you only
  edited 2 `.asb` files—loose files (`Script/Foo.asb`) or a partial CPK keep downloads small,
  merge faster, and stack cleanly with other players' mods.
- **Check `data/last_run.log`** after starting the game:
  - `Mods: <Name>: N files` confirms your mod was discovered.
  - `Mods: UnicornPatch.CPK: N files merged from ...` confirms your CPK/loose files were merged
    (or `using cached merged archive` on subsequent starts).
  - `Mods: <Name>: Switch ARM64 exefs patch ...` explains if a Switch mod included ARM64 code
    patches that could not run on PS4 x86-64.
- **See also:** [MODS.md](MODS.md) (technical reference) and [LANGUAGE_MODS.md](LANGUAGE_MODS.md)
  (Switch language packs and translations).
