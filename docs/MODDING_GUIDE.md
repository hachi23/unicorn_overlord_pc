# Unicorn Overlord PC — Beginner's Modding & Switch Mod Guide

Welcome! Whether you just want to **install existing Nintendo Switch mods** in 30 seconds or **build your very first custom mod** from scratch, this guide walks you through every step in plain English.

> **Your game files are always safe.** The port **never** modifies your original game dump. Every time you launch, it creates a temporary overlay in `out/mod-game-*` and cleans it up when you exit. If a mod ever misbehaves, just uncheck it in the Mod Manager (or delete its folder from `data/mods/`).

---

## What Can You Accomplish?

| What you want to do | Difficulty | How it works on Unicorn Overlord PC |
|---|---|---|
| **Install Switch overhauls & AI mods** (*True Overlord*, *Smart Enemies*, *Unicorn Overlord +*, `melisand.re` Fort/Shop/Mine editors) | Beginner (1 min) | Drop the Switch `.zip` into the **Mod Manager** (or extract to `data/mods/`). Data files are identical to PS4 and merge automatically. |
| **Install Switch translations & text fixes** (*UnicornOverlordTextFixes*, fan translations) | Beginner (1 min) | Drop into `data/mods/`. Text sheets merge entry-by-entry and Switch fonts auto-convert to PS4 format. |
| **Use `melisand.re` gameplay tweaks** (*Imperfect Battle Preview*, *Hide Battle Forecast*, *Battle Timer Freeze*) | Beginner (10 sec) | Built directly into the in-game menu (**Insert** or **R3+L2**) — and Switch `melisand.re` bundles auto-activate them too! |
| **Edit dialogue, skill descriptions, or item names** | Beginner (5 min) | Export text to plain UTF-8 `.json` files, edit in Notepad/VS Code, and launch. |
| **Replace character portraits, UI icons, or fonts** | Intermediate (10 min) | Convert PS4 `.ftx` → `.dds`, edit in GIMP / Paint.NET / Photoshop / Krita, and convert `.dds` → `.ftx` losslessly. |
| **Rebalance stats, shops, forts, or battle scripts** | Intermediate | Extract loose `.otm` / `.asb` / `DbReg` files, edit them, and ship only the changed files (no huge CPK repacking needed). |
| **Write executable code patches** | Advanced | Use shadPS4/GoldHEN XML patches (`data/patches/*.xml`) targeting PS4 x86-64 `eboot.bin`. |

---

## Part 1: Installing Mods (No Coding Required)

### Option A — Use the GUI Mod Manager (Recommended)

Open the built-in Mod Manager:
- **Windows:** Run `"Unicorn Overlord.exe" --mods` (or create a shortcut with `--mods` at the end of Target).
- **Linux (AppImage):** Run `./Unicorn-Overlord-x86_64.AppImage --mods`.
- **From source:** Run `python3 scripts/mod_manager.py --mods-dir data/mods --config data/mods.json`.

Inside the Mod Manager:
1. Click **Import Mod (.zip)…** (or **Import Mod Folder…**) and select any PC mod or Nintendo Switch mod (from GameBanana, GitHub, or `melisand.re`).
2. Toggle mods on or off with **Enable / Disable** (or double-click a mod).
3. If two mods edit the same file, use **Move Up / Move Down** to set load order — **later mods in the list win**.
4. Click **Validate** to check for any warnings, then click **Launch Game**!

### Option B — Manual Drag-and-Drop

Extract any PC mod or Switch mod straight into `data/mods/<Mod Name>/` (or `mods/<Mod Name>/` when running from source). All standard Switch layouts are recognized automatically:

```text
data/mods/
  True Overlord/
    romfs/
      UnicornPatch.CPK
  My Atmosphere Mod/
    atmosphere/contents/010069401ADB8000/romfs/
      Script/UcBattle.asb
  Melisandre Bundle/
    emulator/contents/010069401ADB8000/my_patch/
      romfs/UnicornPatch.CPK
      exefs/main.pchtxt
```

When you start the game, the port automatically:
- Merges `UnicornPatch.CPK`, `Unicorn.CPK`, and loose folders (`Script/`, `OTM/`, `DbReg/`, `GUI/`, `Chara/`, `CharaImg/`, `Sound/`, etc.) in load order.
- Converts Switch `.ftx` textures (NVT) to PS4 `.ftx` (GNF) and caches them in `out/switch_textures/`.
- Caches the merged `UnicornPatch.CPK` in `out/mod_cache/` so subsequent launches are instant.
- Auto-translates supported Switch `exefs` patches (such as *Imperfect Battle Preview*) to native PS4 hooks.

### Switch Mod Compatibility Matrix

| Switch mod content | Status | Notes |
|---|---|---|
| `UnicornPatch.CPK` / `Unicorn.CPK` (partial or full) | **Supported** | Merged cleanly in load order; multiple mods stack |
| `Unicorn_US/FR/DE/IT/ES.CPK` (text / translations) | **Supported** | Merged into language archives & Western language slots |
| Loose `Script/*.asb`, `OTM/*.otm`, `DbReg/*`, `GUI/*.mbs`, `NodeNetworkData/*.nnd`, `Sound/*` | **Supported** | Binary formats are identical between Switch and PS4 |
| Switch `.ftx` textures (NVT `.texI` / `.texM`) | **Auto-converted** | Converted to PS4 GNF when a PS4 template exists; otherwise safely skipped |
| `melisand.re` *Imperfect Battle Preview*, *Hide Battle Forecast*, *Battle Timer Freeze* | **Built-in & Auto-translated** | Also toggleable live in the in-game menu (**Insert / R3+L2**) |
| Other `exefs/*.ips` / `.pchtxt` and `cheats/*.txt` | **Not runnable directly** | Target Switch ARM64 instructions; detected and logged while any `romfs/` files in the same mod still apply |

---

## Part 2: Creating Your First Mod (Step-by-Step)

All mod-creation commands live in `scripts/mod_tools.py` (or `"Unicorn Overlord.exe" --mod-tools <command> ...` in packaged builds, no Python install needed).

### Walkthrough A — Your First Text Mod (5 Minutes)

Want to fix a typo, rename a skill, or rewrite dialogue?

**1. Create a starter mod folder:**
```sh
python3 scripts/mod_tools.py new "My First Text Mod" --mods-dir data/mods --author "YourName" --template text
```

**2. Export the game's text to readable JSON files:**
```sh
python3 scripts/mod_tools.py export-text path/to/CUSA36381 "data/mods/My First Text Mod"
```
This fills `data/mods/My First Text Mod/MsgSheet/` with UTF-8 JSON files (e.g. `UcSysMsg.json`, `UcOption.json`, `UcScriptMsgConv.json`).

**3. Edit only the lines you want to change:**
Open a file like `MsgSheet/UcSysMsg.json` in any text editor. Each line maps an ID number to its text:
```json
{
  "0": "New Game",
  "1": "Continue"
}
```
> **Tip:** Delete the entries you didn't change so your JSON only contains your edits! That keeps your mod tiny and lets it stack cleanly with other text mods. Keep control codes like `\n`, `#(2)`, and `%.0f` intact.

**4. Validate and play:**
```sh
python3 scripts/mod_tools.py validate "data/mods/My First Text Mod" --game path/to/CUSA36381
```
Launch the game — your edited text appears immediately!

---

### Walkthrough B — Your First Texture / Portrait / UI Mod (10 Minutes)

Want to edit a character portrait, HUD icon, or font? Unicorn Overlord stores textures in PS4 `.ftx` (GNF tile mode 13) format. Our tools convert `.ftx` to standard `.dds` (lossless, no quality loss) so you can edit it in **GIMP**, **Paint.NET**, **Photoshop** (Intel Texture Works / NVIDIA plugin), or **Krita**.

**1. Find the texture inside the game's archives:**
```sh
python3 scripts/mod_tools.py list path/to/CUSA36381 --filter "CharaImg/*.ftx" --limit 30
```

**2. Extract the vanilla `.ftx` file:**
```sh
python3 scripts/mod_tools.py extract path/to/CUSA36381 "CharaImg/CharaImgADL.ftx" vanilla_extract
```

**3. Convert PS4 `.ftx` → `.dds`:**
```sh
python3 scripts/mod_tools.py ftx-to-dds vanilla_extract/CharaImg/CharaImgADL.ftx CharaImgADL.dds
```

**4. Edit `CharaImgADL.dds`** in GIMP / Paint.NET / Photoshop and save it back as a `.dds` (keep the same format shown by `ftx-to-dds`, usually **BC7** for art/UI or **BC4** for fonts).

**5. Convert your edited `.dds` → PS4 `.ftx`** (using the vanilla `.ftx` as template) directly into your mod folder:
```sh
python3 scripts/mod_tools.py dds-to-ftx CharaImgADL.dds vanilla_extract/CharaImg/CharaImgADL.ftx "data/mods/My Portrait Mod/CharaImg/CharaImgADL.ftx"
```

Launch the game — your custom texture loads automatically!

---

### Walkthrough C — Your First Gameplay / Balance Mod

**1. Scaffold a data mod:**
```sh
python3 scripts/mod_tools.py new "My Balance Mod" --mods-dir data/mods --author "YourName" --template data
```

**2. Browse and extract the files you want to edit** (CRILAYLA compression is automatically decompressed):
```sh
python3 scripts/mod_tools.py list path/to/CUSA36381 --filter "OTM/*.otm" --limit 50
python3 scripts/mod_tools.py extract path/to/CUSA36381 "Script/UcBattle*.asb" "data/mods/My Balance Mod"
```

**3. Edit the extracted files in place.** You do **not** need to repack them into a `.CPK` — leaving them as loose files (`Script/...`, `OTM/...`, `DbReg/...`) makes your mod tiny and compatible with other mods.

**4. Review your changes and validate:**
```sh
python3 scripts/mod_tools.py diff "data/mods/My Balance Mod" path/to/CUSA36381
python3 scripts/mod_tools.py validate "data/mods/My Balance Mod" --game path/to/CUSA36381
```

---

### Walkthrough D — Built-In Gameplay Hooks & Code Patches (Advanced)

#### Using Built-In Native Gameplay Hooks in `mod.json`
Your mod can automatically enable built-in PS4 gameplay hooks without writing assembly. Run:
```sh
python3 scripts/mod_tools.py hooks
```
Then add a `native_env` block to your mod's `mod.json`:
```json
{
  "name": "Hardcore Blind Run",
  "version": "1.0.0",
  "author": "YourName",
  "native_env": {
    "VW_BATTLE_PREVIEW": "2",
    "VW_UNLOCK_TRUE_ZENOIRAN": "1"
  }
}
```
Available built-in hooks:
- `VW_UNLOCK_TRUE_ZENOIRAN=1` — Unlock True Zenoiran at New Game without a cleared save.
- `VW_BATTLE_PREVIEW=1` — Imperfect Battle Preview (5-run RNG average).
- `VW_BATTLE_PREVIEW=2` — Hide Battle Forecast (blind mode).
- `VW_BATTLE_TIMER_FREEZE=1` — Freeze the in-stage battle countdown clock.

#### Writing Custom PS4 Code Patches (`data/patches/*.xml`)
Scaffold a ready-to-edit shadPS4/GoldHEN XML patch for PS4 `eboot.bin` (`CUSA36381 v01.04`):
```sh
python3 scripts/mod_tools.py new-patch "My Code Mod" --patches-dir data/patches --author "YourName"
```
Addresses are PS4 virtual addresses (`0x400000` base + file/vaddr offset). Supported `<Line Type="...">` values: `bytes`, `bytes16`, `bytes32`, `bytes64`, `float32`, `float64`, `utf8`, `utf16`.

---

## Part 3: Packaging & Sharing Your Mod

Package your mod into a clean `.zip` (automatically skipping `.git`, `__pycache__`, `.DS_Store`, etc.):

```sh
# For Unicorn Overlord PC players (extract to data/mods/ or import in Mod Manager):
python3 scripts/mod_tools.py pack "data/mods/My Balance Mod" dist/MyBalanceMod-PC.zip --format pc

# Cross-platform Switch Atmosphere layout (for data/text mods shared with Switch players):
python3 scripts/mod_tools.py pack "data/mods/My Balance Mod" dist/MyBalanceMod-Switch.zip --format switch
```

---

## Internal Game Archive Reference

| Folder inside CPK | File types | What's inside |
|---|---|---|
| `Script/` | `.asb` | Compiled game scripts, events, and battle logic |
| `OTM/` | `.otm` | Object, map, stage, fort, and shop data tables |
| `DbReg/` | `.drg` | Core database registries |
| `NodeNetworkData/` | `.nnd` | Overworld and stage node graphs |
| `MsgSheet/` | `.fms` (or `.json` in mods) | All dialogue, menus, skills, item names, and UI strings |
| `GUI/` | `.mbs`, `.ftx` | UI layout definitions and interface textures |
| `Chara/`, `CharaNpc/`, `CharaOp/` | `.mbs`, `.ftx` | Character animations and sprite sheets |
| `CharaImg/`, `CharaFace/` | `.ftx`, `.mbs` | Character portraits and dialogue faces |
| `BattleBG/`, `FieldBG/` | `.bbs`, `.ftx`, `.mpd` | Battle and overworld backgrounds |
| `Font_4K/` | `.ftx` | Game fonts |
| `Help/` | `.ftx` | Tutorial and help images |
| `Sound/` | `.acb`, `.awb`, `.acf` | CRI ADX2 audio banks |

---

## Troubleshooting

- **Check `data/last_run.log`** after launching the game:
  - `Mods: <Name>: N files` confirms your mod was loaded.
  - `Mods: UnicornPatch.CPK: N files merged from ...` confirms CPK/loose files were merged (or `using cached merged archive` on later starts).
  - `Mods: <Name>: translated Switch exefs patch ...` confirms a Switch `exefs` mod was auto-translated to a PS4 native hook.
- **Launch once without any mods:** set `VW_MODS_ENABLED=0` (or uncheck mods in the Mod Manager).
- **See also:** [MODS.md](MODS.md) (technical reference) and [LANGUAGE_MODS.md](LANGUAGE_MODS.md) (Switch language packs & translations).
