# Unicorn Overlord PC modding guide

This guide covers the PC modding release candidate and its source tree. The published v1.7.0 tools lack the gameplay translator, gameplay JSON and the XML fix described here. The tests used Linux x86-64, CUSA36381 01.04 and the English patch. Back up your saves before changing progression or party data. The loader builds an overlay and applies patches at launch. Disabling a mod leaves changes already saved in your campaign.

## Part 1 — Installing mods

Use the `mods/` folder under your active data directory. The examples use `data/mods/`. For a source checkout, set `VW_DATA_DIR` to the absolute path of that `data` folder before running `run.py`, or use `mods/` and `mods.json` in the checkout instead. Replace `path/to/CUSA36381` with your merged game folder. Extract RAR or 7z archives first.

### Option A — Use the GUI Mod Manager (Recommended)

Open the built-in Mod Manager:
- **Windows:** Run `"Unicorn Overlord.exe" --mods` (or create a shortcut with `--mods` at the end of Target).
- **Linux (AppImage):** Run `./Unicorn-Overlord-x86_64.AppImage --mods`.
- **From source:** Run `python3 scripts/mod_manager.py --mods-dir data/mods --config data/mods.json`.

Inside the Mod Manager:
1. Click **Import Mod (.zip)…** (or **Import Mod Folder…**) and select a PC or Switch mod (from GameBanana, GitHub, or `melisand.re`).
2. Toggle mods on or off with **Enable / Disable** (or double-click a mod).
3. Use **Move Up / Move Down** to order file replacements. Later files win within a layer. Conflicting gameplay values stop launch.
4. Click **Validate** to check for any warnings, then click **Launch Game** if available. A standalone manager saves your selections for the next launch.

Use **Check conflicts** to review dependencies and overlapping files without changing files, load order or enabled states. A mod author can add an optional `minimum_versions` object to the mod's `mod.json`.

```json
{
  "requires": ["Base", "Extra"],
  "minimum_versions": {"Base": "1.2.0"}
}
```

Both folders must be enabled and load earlier. Only `Base` needs a version of at least `1.2.0`. Each key must match a literal folder name in `requires`. Each minimum must be a string of three dot-separated groups of 1–20 ASCII digits each. The review rejects malformed minimums and undeclared keys.

The manager compares components numerically, so `1.10.0` exceeds `1.2.0`. It warns if an earlier dependency's `version` is too low, missing or unreadable as a numeric triple. Missing, disabled or later dependencies get only the load-order warning. Disabled mods' own requirements are skipped. These warnings do not block launch.

#### Reading a conflict report

The desktop preview scans enabled mods in the background. Scroll the results to see every finding. Cancel stops the review at the next checkpoint. A file being read or decompressed can take a moment to finish. Close the review to change the mod list.

- **[CONFLICT] Gameplay** means two enabled components write different values to at least one shared byte. Disable one component or reconcile the edits before launch. Reordering alone cannot resolve this. The check uses the same supported gameplay translations as launch, including PC `gameplay.json` files and recognized Switch gameplay components.
- **[CONFLICT] Gameplay/XML** blocks launch. Disable either the gameplay edit or the external XML patch. Even one shared byte with the same value triggers this rule.
- **[CONFLICT] XML** means two selected external patches write different bytes at the same address. The later XML write wins. **[IDENTICAL] XML** means their shared bytes match. The review respects the installed version, patch defaults and selections in `patches.json`. **[SKIPPED]** identifies a patch or file the loader cannot use.
- **[OVERRIDE]** shows a native setting changing in load order. Within each mod, `mod.json` takes precedence over translated hooks. Later mods take precedence over earlier mods. An explicit environment setting wins last. **[IDENTICAL]** marks repeated values.
- **[DIFFERENT]** means the compared files have different contents. On a recognized CUSA36381 installation, the review groups `Unicorn.CPK`, `UnicornPatch.CPK` and loose data files by their merged destination. Within a mod, loose files take precedence over the patch archive, which takes precedence over the base archive. A loose-only overlap lists the path and load order.
- **[IDENTICAL]** means matching extracted contents or equal values in the overlapping part of two gameplay sources. Other edits in those sources can still differ.
- For loose translation JSON, **[CONFLICT]** marks different text written to the same numbered entry. **[IDENTICAL]** marks equal text and **[DISJOINT]** means the files share no entry numbers. The report compares successive writers in load order and lists up to eight example numbers per group. Keys such as `01` and `1` address the same entry. An unchanged line in a full export still replaces earlier edits. Use Validate to check compatibility with the installed game.
- **[SHARED SHEET]** marks a potential overlap when translation archives or loose JSON and FMS files target the same text sheet. The mods may edit different strings.
- **[UNVERIFIED]** means the review could not compare an archive or entry. The comparison limits stored and decompressed data to 16 MiB per archive entry. Loose JSON review allows 16 MiB per file and 32 MiB combined per sheet. Invalid or oversized inputs remain unverified.

Arrows show load order. The check compares source content before texture conversion and language selection. A native hook can affect code touched by XML. The report marks this combination **[UNVERIFIED]** because it cannot predict runtime behavior.

The XML review allows 256 files and 4 MiB combined, including the selection file, plus 16,384 decoded lines and 256 KiB of writes. If a limit is reached, the report marks the scan **[UNVERIFIED]**. These limits apply only to the review. Checking conflicts leaves your files and selections unchanged.

### Gameplay compatibility and ZIP import

Even without XML, **Check conflicts** checks enabled gameplay edits against
the game folder, executable and version. Resolve **[CONFLICT] Gameplay** by
selecting a supported installation or disabling incompatible edits. Invalid
`VW_GAMEPLAY_FILES` also triggers a conflict.

**[CONFLICT] Gameplay/XML** identifies each gameplay writer sharing a byte
with each selected XML patch, even when the values agree. Disable all
remaining overlaps and rerun the check. Repeated XML labels get scan ordinals
such as `(#2)` in the report. Keep the original keys in `patches.json`.

Recognized Switch `exefs` gameplay translations apply once across enabled
mods and native translations once per mod. Duplicate copies do not stack.
Unrecognized ARM64 patches cannot run directly.

ZIP extraction allows 65,536 entries, 1 GiB per entry and 4 GiB total
uncompressed. Each path allows 4,096 characters and 128 components.
The cumulative budget counts every path prefix against 16,777,216 characters.
Remove symlinks, traversal paths, duplicate entries and case or Unicode
normalization collisions before repacking.

### Option B — Manual Drag-and-Drop

Extract one mod per folder under `data/mods/<Mod Name>/` (or `mods/<Mod Name>/` when running from source). Examples include

```text
data/mods/
  Example data mod/
    romfs/
      UnicornPatch.CPK
  My Atmosphere Mod/
    atmosphere/contents/010069401ADB8000/romfs/
      Script/Tu_MockBattle.asb
  Melisandre Bundle/
    emulator/contents/010069401ADB8000/my_patch/
      romfs/UnicornPatch.CPK
      exefs/main.pchtxt
```

### Which Switch mods work?

Compatible game data needs no ARM conversion. The loader merges files from CPK archives and loose folders. It converts Switch NVT textures when a compatible PS4 GNF template is available and logs skipped textures. A file with the right path can still contain incompatible data.

For executable patches, the loader recognizes selected Switch US 1.05 exports (build `C841FFE2717FF03A13990480C51DA73F091C04FA`). It maps known fields to verified CUSA36381 01.04 executables or enables a native gameplay hook. HK 1.05 has a different executable layout. Unknown ARM64 logic needs a separate PC implementation.

| Download or export | Result on this PC source tree |
|---|---|
| [True Overlord 1.1.2](https://gamebanana.com/mods/725798) | Extract the RAR and import the folder. The launcher applied 1,856 writes including six accessory placement changes. Josef's shield record was checked. |
| [Smart Enemies 2, 261103](https://gamebanana.com/mods/718970) | ZIP import. The launcher applied 6,894 writes. It preserves PC name pointers where the editor emitted 30 padding words. |
| [Unicorn Overlord + Lite Overhaul 1.1](https://gamebanana.com/mods/750091) | US archive and Imperfect Preview plus 74 class, 52 skill, seven shop and two fort writes. The class edits include base stamina 9 for Hoplite and Legionnaire. Check fresh units for the effect. |
| [TextFixes 2.10](https://github.com/ChthonVII/UnicornOverlordTextFixes/releases/tag/uo1.05_mod2.10) and [2.11 source](https://github.com/ChthonVII/UnicornOverlordTextFixes/tree/uo1.05_mod2.11) | Import the release CPK ZIP or use Import for the two loose Uc*.fms sheets in the source ZIP. For manual setup put those sheets in `MsgSheet/`. |
| [melisand.re](https://melisand.re/) Imperfect Preview, Hide Forecast and Timer Freeze | Recognized exports activate the PC hooks. Choose a single preview mode. |
| Custom editor exports | Supported fields include gear, unit members, tactics, classes and selected skill and price fields. Coverage for stock, forts and mines is limited to five Handmirror stock locations, two fort slots and the Cornia Corsite Stone record. |
| [Enemy Scaling](https://gamebanana.com/mods/712410), [Unit Limit Increase](https://gamebanana.com/mods/713033), [Unlimited Battle Start](https://gamebanana.com/mods/713055), [21:9](https://gamebanana.com/mods/501880), six-member units, infinite battle stamina | Tested Switch patches unsupported. Atmosphere cheat codes, save-editor files and editor project JSON also need separate tools or a PC implementation. |

**Read the import warnings and launch log.** An unsupported-only import fails before replacing a working mod. A mixed download can still install usable components. Unsupported fields normally reject the whole patch component. The recognized Lite stamina helper maps to PC base stamina. Normal game modifiers still apply. The loader deduplicates matching IPS32 and PCHTXT exports. Test large overhauls individually on a separate save. Write counts show what reached the PC image. Campaign outcomes, AI decisions and battle effects still need playtesting.

## Part 2: Creating Your First Mod (Step-by-Step)

In the examples, replace `python3 scripts/mod_tools.py` with `"Unicorn Overlord.exe" --mod-tools` on Windows or `./Unicorn-Overlord-x86_64.AppImage --mod-tools` on Linux. The packages include Python.

### Walkthrough A — Your First Text Mod (5 Minutes)

Want to fix a typo, rename a skill, or rewrite dialogue?

**1. Create a starter mod folder:**
```sh
python3 scripts/mod_tools.py new "My First Text Mod" --mods-dir data/mods --author "YourName" --template text
```

**2. Export the game's text to readable JSON files:**
```sh
python3 scripts/mod_tools.py export-text path/to/CUSA36381 vanilla_text
```
You can also select **Tools → Translation template → Export JSON** in the desktop launcher. Choose a parent folder outside `data/mods`. It creates `Translation template/MsgSheet`. Both methods require a fresh sheet folder to protect earlier edits.

The command fills `vanilla_text/MsgSheet/` with UTF-8 JSON files (e.g. `UcSysMsg.json`, `UcOption.json`, `UcScriptMsgConv.json`).

**3. Edit only the lines you want to change:**
Find New Game in the exported `UcSysMsg.json`. Confirm its ID on your version. On the tested dump New Game was 1312 and Continue was 1311. Create `data/mods/My First Text Mod/MsgSheet/UcSysMsg.json` with just the edited entry.
```json
{
  "1312": "Start Adventure"
}
```
> **Tip:** Delete the entries you didn't change so your JSON only contains your edits! That keeps your mod tiny and lets it stack cleanly with other text mods. Keep control codes like `\n`, `#(2)`, and `%.0f` intact.

**4. Validate and play:**
```sh
python3 scripts/mod_tools.py validate "data/mods/My First Text Mod" --game path/to/CUSA36381
```
Check the title screen in the active language. JSON merges by entry. A loose FMS or a sheet inside a CPK replaces a whole sheet. Loose sheets load after archive edits.

---

### Walkthrough B — Your First Texture / Portrait / UI Mod (10 Minutes)

Want to edit a character portrait, HUD icon, or font? Unicorn Overlord stores textures in PS4 `.ftx` (GNF tile mode 13) format. Our tools convert `.ftx` to standard `.dds` for supported formats so you can edit it in **GIMP**, **Paint.NET**, **Photoshop** (Intel Texture Works / NVIDIA plugin), or **Krita**.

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

Check the portrait in game. Keep the original dimensions and compression format. Recompressing changed pixels can lose detail.

---

### Walkthrough C — Your First Gameplay / Balance Mod

#### Edit gameplay fields with JSON

Run these commands from the checkout to create and check a working example.

```sh
python3 scripts/mod_tools.py new Josef --mods-dir data/mods --template gameplay
python3 scripts/mod_tools.py validate data/mods/Josef --game path/to/CUSA36381
```

The starter writes `data/mods/Josef/gameplay.json`. This edits the shield slot in Josef's starting record. Check a fresh unit initialization because an existing save can retain its own equipment.

```json
{"version":1,"edits":[{"table":"gear","id":7,"slot":1,"value":671}]}
```

Use integer row IDs from a matching editor export. Slots are zero-based. These are bounds for the loader. Check that a referenced item, skill or character actually belongs in the selected slot.

| Table | Row IDs | Slots | Value |
|---|---|---|---|
| `gear` | 2–1387 | 0–3 | Item ID 0–982 |
| `default_gear` | 0–55 | 0–2 | Item ID 0–982 |
| `character`, `tactics` | 1–2099 | 0–5 | Character ID 0–1387 or preset ID 0–202 respectively |
| `skill`, `level` | 0–73 | 0–7 | Class skill ID 0–468 or unlock level 0–50 respectively |
| `stat` | 1–73 | 0–9 | Integer 0–999, stored as a float |
| `stamina` | 1–73 | 0 | Class base stamina 1–9 |
| `condition` | 0–467 | 0–1 | Condition ID 0–202 |
| `price` | 1–982 | 0–1 | Integer 0–65535 |

Stat slots in order are HP, physical attack, physical defense, magic attack, magic defense, accuracy, evasion, critical rate, guard rate and initiative. Use 1–32,768 edits with no duplicate fields. Optional top-level `"fixed_accessories": true` enables indexed accessory placement globally. Omit it for normal placement. Conflicting gameplay values across files or an XML write overlapping gameplay data stop launch. Look for `Gameplay:` and `Patches:` in the log.

#### Edit loose binary files

**1. Scaffold a data mod:**
```sh
python3 scripts/mod_tools.py new "My Balance Mod" --mods-dir data/mods --author "YourName" --template data
```

**2. Browse and extract the files you want to edit** (CRILAYLA compression is automatically decompressed):
```sh
python3 scripts/mod_tools.py list path/to/CUSA36381 --filter "OTM/*.otm" --limit 50
python3 scripts/mod_tools.py extract path/to/CUSA36381 "Script/Tu_MockBattle.asb" "data/mods/My Balance Mod"
```

**3. Check the extraction count.** ASB scripts are compiled binaries and require a compatible editor or knowledge of their format. You do **not** need to repack them into a `.CPK` — leaving them as loose files (`Script/...`, `OTM/...`, `DbReg/...`) keeps the download small. Two replacements of the same script still conflict.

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
Use trusted patches only. The template contains a commented example. Set the address to `0x400000` plus the PS4 virtual offset. Each line must fit a mapped segment and write 1–4096 bytes. See [XML selection](MODS.md#third-party-patches-shadps4-xml). Supported `<Line Type="...">` values: `bytes`, `bytes16`, `bytes32`, `bytes64`, `float32`, `float64`, `utf8`, `utf16`.

---

## Part 3: Packaging & Sharing Your Mod

Package your mod into a clean `.zip` (automatically skipping `.git`, `__pycache__`, `.DS_Store`, etc.):

```sh
# For Unicorn Overlord PC players (extract to data/mods/ or import in Mod Manager):
python3 scripts/mod_tools.py pack "data/mods/My Balance Mod" dist/MyBalanceMod-PC.zip --format pc

# Only for files already in Switch format. This arranges folders only.
python3 scripts/mod_tools.py pack "data/mods/My Balance Mod" dist/MyBalanceMod-Switch.zip --format switch
```

---

Switch packing does not compile JSON sheets, convert GNF textures to NVT or port PC hooks. Use PC packaging for gameplay JSON and native hooks. Inspect ZIP contents and test a clean import before sharing.

## Internal Game Archive Reference

| Folder inside CPK | File types | What's inside |
|---|---|---|
| `Script/` | `.asb` | Compiled game scripts, events, and battle logic |
| `OTM/` | `.otm` | Object and map data. Some fort and shop fields live in the executable |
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
