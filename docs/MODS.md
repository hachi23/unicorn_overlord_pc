# File mods and third-party patches

The launcher applies file mods and compatible patches at startup. The game folder is never
changed. For a step-by-step walkthrough of importing Switch mods and creating new mods with
`scripts/mod_tools.py`, see [MODDING_GUIDE.md](MODDING_GUIDE.md).

## File mods

Put each mod in its own folder under `mods/` in the data directory (`VW_DATA_DIR`, by default
the port folder):

```text
mods/
  Mod name/
    <files laid out as in the game folder, e.g. dvdroot_ps4/... or data/...>
```

These layouts are also accepted:

- `Mod name/app0/...`
- Switch emulator / Atmosphere layouts: `Mod name/romfs/...`,
  `Mod name/atmosphere/contents/<TitleID>/romfs/...`, and `Mod name/<TitleID>/romfs/...`
- One extra folder level, as left by extracting an archive into a folder of its own name:
  `Mod name/Mod name v1.2/...`. Readme files and images beside it are ignored.

Name case does not matter: a mod file replaces the game file with the same name in any case.
The log reports what each start used, for example `Mods: 12 game files replaced, 0 added`. If a
mod that should replace files reports `0 game files replaced`, check its paths. Extract ZIP/7z
archives first.

When two mods replace the same file, the later one in the order wins the whole file, and the log
names the winner. A `<game folder>-mods/` folder beside the game folder (the shadPS4 convention)
loads before the listed mods.

Each start builds a tree of links in `out/mod-game-*` and removes it when the game ends. `/app0`
is read-only; saves stay where they are. Mods that replace `eboot.bin`, `sce_module` or
`sce_sys`, DLL injectors and script plugins are not supported, and symbolic links inside a mod
are refused.

The order and the disabled mods are kept in `mods.json` in the data directory. New folders are
enabled and go to the end of the list, in alphabetical order.

```json
{"order": ["First", "Second"], "disabled": ["First"]}
```

| Variable | Effect |
|---|---|
| `VW_MODS_DIR` | Another mods folder. |
| `VW_LANGUAGES_DIR` | Another folder for the Switch language archives (default `data/languages`, [LANGUAGE_MODS.md](LANGUAGE_MODS.md)). |
| `VW_MODS_ENABLED=0` | Starts without any mod. |
| `VW_MODS_CONFIG` | Another `mods.json`. |

## Unicorn Overlord: Switch mods (emulator-style `romfs/` & converter)

Switch mods packaged for Ryujinx, Yuzu, Eden, or Atmosphere (for example from GameBanana or
`melisand.re`) can be extracted straight into `mods/`:

```text
mods/
  My Switch Mod/
    romfs/
      UnicornPatch.CPK          (or Unicorn.CPK, Unicorn_US.CPK, or loose Script/, OTM/, ...)
  Another Switch Mod/
    atmosphere/contents/010069401ADB8000/romfs/
      UnicornPatch.CPK
```

- **Data archives (`UnicornPatch.CPK`, `Unicorn.CPK`) and loose internal files** (`Script/*.asb`,
  `OTM/*.otm`, `DbReg/*`, `GUI/*`, `Chara/*`, `CharaImg/*`, `NodeNetworkData/*`, `Sound/*`, etc.)
  are merged in mod load order into the overlay's `UnicornPatch.CPK` (which the game mounts above
  `Unicorn.CPK`). Untouched PS4 files stay intact, and multiple mods stack cleanly.
- **Switch textures (`.ftx`, NVT)** inside a merged data archive or loose folder are automatically
  converted to PS4 GNF `.ftx` (using the PS4 game's file of the same name as template, cached in
  `out/switch_textures/`). Unconvertible Switch textures are skipped so the PS4 textures stay
  intact.
- **Merged archive caching:** the merged `UnicornPatch.CPK` is cached in `out/mod_cache/` and
  reused on subsequent starts until a mod file or load order changes.
- **Switch executable patches** can activate a known PC hook or supply mapped gameplay fields.
  See the [tested mods and PC gameplay JSON format](MODDING_GUIDE.md#which-switch-mods-work).
  Unrecognized instructions are skipped. Review warnings on mixed imports.
- **Standalone converter:** to inspect or pre-convert a Switch mod folder or `.zip` archive into a
  PS4-ready mod folder:
  - From the source: `python3 scripts/switch_mods.py inspect <mod_or_zip>` and
    `python3 scripts/switch_mods.py convert <mod_or_zip> <out_folder> --game <ps4_game_folder>`
  - Packaged port: `"Unicorn Overlord.exe" --convert-switch-mod <mod_or_zip> [out_folder]`

## Unicorn Overlord: Switch text mods (experimental)

For step-by-step instructions see [LANGUAGE_MODS.md](LANGUAGE_MODS.md). This support is
experimental: it was checked on the title menu and the opening dialogue only.

The Switch version keeps its English text in `Unicorn_US.CPK` (`MsgSheet/*.fms`), in the same
format as the PS4 version (the fan English patch is that text). A Switch text mod that ships
`Unicorn_US.CPK` works as is: put the file in its own mod folder,

```text
mods/
  UO Text Fixes/
    Unicorn_US.CPK
```

Its files are merged into the PS4 language archives the game reads, `Unicorn_TW.CPK` and
`Unicorn_CN.CPK`, and replace their text. The rest of those archives stays (the fan patch's
English interface). The log shows, for example,
`Mods (experimental): Unicorn_TW.CPK: 33 files from UO Text Fixes, 14 left out (another platform)`.
`Unicorn_FR/DE/IT/ES.CPK` are merged the same way. When several mods bring the same file, the
later one in the order wins.

- Switch textures (`.ftx`: NVT on the Switch, GNF on the PS4) are converted when a PS4 template
  matches, and otherwise left out so a mod's unconvertible pictures keep the PS4 ones.
- Switch `exefs` code patches (`.ips`, `.pchtxt`) cannot run directly on the PS4 x86-64 executable
  (the loader translates recognized components and reports skipped ones).
- The mod replaces the Traditional and Simplified Chinese text. With the text language
  `japanese` or `korean` neither is read, so the mod has no effect.
- The Switch story text (`UcScriptMsgConv`) mostly has no line breaks, and the PS4 dialogue
  boxes do not add them: lines over 54 characters are broken at spaces when the archive is
  merged, as the PS4 text is. Menus and other sheets are left as they are, so a long translated
  menu text may still run past its box (the start-up warning runs past the screen edges).
- Checked in game with a Brazilian Portuguese Switch translation: title menu and opening
  dialogue, accented letters (ã, ç, é, í) included.

## Unicorn Overlord: translations (experimental)

Step by step: [LANGUAGE_MODS.md](LANGUAGE_MODS.md).

A translation is a mod with the game's text sheets as JSON, one file per sheet:

```text
mods/
  My translation/
    MsgSheet/
      UcOption.json      {"0": "Opciones", "1": "Volumen de la música", ...}
      UcSysMsg.json
      UcScriptMsgConv.json   (the story)
```

To start one, export the text of your copy of the game:

- Packaged port: run `"Unicorn Overlord.exe" --export-text` (Windows) or
  `./Unicorn-Overlord-x86_64.AppImage --export-text` (Linux). It writes every sheet to
  `data/mods/My translation/MsgSheet/`, from the text the game shows now (English with the fan
  patch). `--export-text <folder>` writes somewhere else.
- From the source: `python3 scripts/fms.py export <game folder> <mod folder>`.

Each file maps an entry number to its text. Change the texts and keep the numbers; entries you
delete keep the game's text, so a file may hold only the lines you changed. The files are UTF-8;
`\n` is a line break, and codes such as `#(2)` (a button icon) and `%.0f` (a number) must stay.
A sheet keeps its number of entries: an entry number the sheet does not have stops the start
with an error naming the file. A whole `.fms` sheet in `MsgSheet/` replaces the game's sheet.

At each start the sheets are merged into the language archives the game reads
(`Unicorn_TW.CPK`, `Unicorn_CN.CPK`); the game folder is not changed. The log shows, for example,
`Mods (experimental): Unicorn_TW.CPK: 3 files from My translation`. Several translations combine in the mod
order, entry by entry: a later mod's entry wins. Turn a translation off in `mods.json` like any
mod.

- The fonts are the game's: a character they lack shows as a box. The dialogue and menu fonts
  have the Latin accented letters (checked with Portuguese); other scripts are untested.
- A Switch translation archive that brings its own fonts (`Font_4K/*.ftx`) gets them converted
  to the PS4 format, in the text language's archive (`Unicorn_US.CPK` in `mods/<name>/` for
  English). The Russian Switch translation (#84) draws Cyrillic in the place of the Latin-1
  letters (its text is Windows-1251): when the converted AlbertusNova and Congenial fonts are in
  that order, the start points the game's glyph tables at them (`scripts/glyphs.py`; the log
  shows `Patches: glyph tables for ...`). The first start converts for about 40 seconds; later
  starts use the copies in `out/switch_textures/`. The title menu font is not one of the
  translation's, so its menu stays in the Latin letters it chose, as on the Switch.
- Text longer than the original may run past its box.
- With the text language `japanese` or `korean` neither archive is read, so the translation has
  no effect.

## Gameplay compatibility and ZIP import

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

## Third-party patches (shadPS4 XML)

Put shadPS4/GoldHEN patch XML files in `patches/` in the data directory. Only the `Metadata`
entries for the game's title ID, its version and `eboot.bin` are used. Each patch's default
comes from its `isEnabled` attribute; `patches.json` overrides it:

```json
{"enabled": ["file.xml/Patch name"], "disabled": ["file.xml/Other patch"]}
```

Supported line types are `bytes`, `bytes16/32/64`, `float32/64`, `utf8` and `utf16`. A patch with
`mask` lines or an address outside the eboot is skipped entirely, with a warning in the log.
For Unicorn Overlord the launcher checks the executable and version even without a built-in XML profile. An overlap with a translated gameplay field stops launch.

```sh
VW_PATCHES_DIR=/path VW_PATCHES_CONFIG=/path/patches.json python run.py
```
