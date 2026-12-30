# Switch saves on the PS4 port (issue #71)

Status (2026-11-14): **works**. `scripts/switch_save.py` converts a Switch save, and the launcher
imports a folder of them (`--import-switch-save`, or the folder dropped on the program). Tested
with a real Switch 1.05 save of 70 hours: the four saves (Auto, 01-03, one of them Clear Data)
list with the right chapter, level and play time, load, and keep their units, gold, honors,
renown, world map, towns and stationed guards.

Limits:

- A save made during a battle (the autosave usually is) shows "Load failed because the game
  version has changed. Restarting stage." The battle snapshot is not converted. The game attempts to restart the stage. The battle save in #143 can remain on a black screen after this prompt.
- The test save's final stage ("Unicorn Overlord") hangs when it starts, on the native renderer
  and on the v1.5.x shadPS4 build alike. Present waits for GPU work that never finishes. It looks
  like a port problem on that stage, not the conversion: everything else in the same save works.
  It is not settled until a PS4 save at that stage has been tried.
- From `UCGLOBALDATA.DAT` the importer copies only the record kept across playthroughs
  (0x10..0x1010: the clear flag and the Library) and writes the Load list entries of the slots
  it fills. Settings are not copied.

## Import and recovery

Reach the title screen once to initialize desktop saves, then close the game.
Keep launches and save operations serialized. `scripts/switch_save.py` validates
unique destinations (0–99) and converts the whole selection before writing.
A slot override requires one source. `scripts/save_transaction.py` backs up
the current saves and stages a copy of the title directory. For each destination
it rewrites `data[0x10] = slot` before copying the first 0x48 bytes into the
Load list. It checks that the live index is unchanged before swapping directories.

Make progression an explicit opt-in in calling code. Pass
`import_all(source, user_dir, import_progress=False)` for slots only.
Pass `import_progress=True` only when the user wants the matching Switch
global record to replace desktop clear and Library data (bytes `[0x10:0x1010]`).
**Omitting the argument currently defaults to True.** This choice does not
suppress the required Load list updates.

After interruption, keep the game closed and call
`from scripts import save_transaction` then `save_transaction.recover(user_dir)`
before launch. A new commit also runs recovery. If the live title is missing,
recovery restores the validated `previous` directory. Otherwise it keeps the
live title and clears recognized staging debris. On `RecoveryError`, preserve
the live tree and sibling `.CUSA36381-import` for inspection.

## Portable desktop saves

Use a `.uosave` archive for one slot. For the entire desktop savedata tree,
use `scripts/save_exchange.py` with the game closed. Transfer the `.uosnap`
returned by `export_snapshot(user_dir, exchange_dir, device="desktop")`.
Validate it with `inspect_snapshot(snapshot)` before calling
`import_snapshot(user_dir, snapshot)`. Hashes detect damage but cannot
authenticate the sender. Import replaces the tree with a verified safety
backup for existing saves. There is no merge. On `ConflictError`, compare
local progress and confirm replacement before retrying with `overwrite=True`.
Do not automatically retry other errors.

## The files

Both are the game's save struct as it is in memory: no compression, no wrapper.

| | PS4 | Switch |
|---|---|---|
| File | `savedata/1/CUSA36381/SAVEDATA<n>/UCSAVEFILE.DATA` | `UCSAVEFILE00_AUTOSAVE.DAT`, `UCSAVEFILE01.DAT` ... |
| Size | 0x4DF720 | 0x4E2410 |
| Header | 0, `UCSD`, 0x1C50D5, size | the same, with the Switch size |
| Global | `GLOBALDATA/UCGLOBALDATA.DAT`, 1,671,256 bytes | `UCGLOBALDATA.DAT`, 200,888 bytes |

The version 0x1C50D5 is the same on both although the layout is not, so the game would read a
Switch file without complaint and get the wrong data: never load one unconverted.

The Load list comes from the global file: 100 records of 0x48 bytes at 0x1818, one per slot. A
used record is the first 0x48 bytes of that slot's save. Slot 0 is Auto.

The global file is laid out the same on both builds up to the Load list (the Switch file is
smaller after it). The PS4 game keeps it in a static buffer (0x1661f10, pointer at game+0x100;
init 0x510e80 clears 0x10..0x1010 in one memset). In that block:

| Offset | Content |
|---|---|
| 0x3C | Cleared once. New Game's difficulty list (`UcUI_DifficultyChoice`, 0x5adecf) gets a fifth entry, True Zenoiran, when it is set (issue #110) |
| 0x4C0.. | Library entries (2 = seen) |
| 0x1010 | Last save slot used (0xFF none): outside the copied block |

Checked in game: after importing the #71 Switch save, the difficulty prompt (after the first
battle, Palevia Harbor) lists True Zenoiran.

## The layout

Found by comparing the save init functions of the two executables (PS4 v01.04 `eboot.elf` from
the preparation at 0x24cf59; Switch 1.05 update `main` at 0x2c8854, extracted with
`tools/re/nso_extract.py`). Each places its sub-structs and clears them, so the offsets of the
sub-inits line up block by block. The Switch build is AArch64 and pads some fields to 8 bytes.

| PS4 offset | Switch offset | Size (PS4) | Content |
|---|---|---|---|
| 0x0 | 0x0 | 0x20AEA1 | Header, money, items, characters, units, bonds... the same |
| 0x20AEA4 | 0x20AEA8 | 350 x 0xD8 | Town records: 0xF0 each on the Switch |
| 0x21D5F4 | 0x21F6C8 | 0x419 | The same |
| 0x21DA10 | 0x21FAF0 | 0xCFE00 | Overworld data, including the gathering spots described below (shift 0x20E0) |
| 0x2ED810 | 0x2EF8F0 | 0x1280 | Zero in every save seen; not copied (a 0x10 shift inside is not located) |
| 0x2EEA90 | 0x2F0B80 | to 0x4D35F8 | The same (shift 0x20F0), including block B (0x425DA0, 0xAD858 bytes) |
| 0x4D35F8 | 0x4D56E8 | 0x40 | Flags of a 512-entry table |
| 0x4D3638 | 0x4D5728 | 512 x 4 | Table entries: u64 on the Switch, only the low 20 bits used |
| 0x4D3E38 | 0x4D6728 | 0x1700 | The same |
| 0x4D5538 | 0x4D7E28 | 0x20 | Flags of a 256-entry table |
| 0x4D5558 | 0x4D7E48 | 256 x 4 | Table entries: u64 on the Switch, only the low 8 bits used |
| 0x4D5958 | 0x4D8648 | to the end | The same (shift 0x2CF0) |

A town record (init Switch 0x2bcdd0) is a 0x40-byte name (`Town_C18_1`...) and two state
objects:

| | PS4 | Switch |
|---|---|---|
| Record | 0xD8; objects at +0x40 and +0x8C | 0xF0; objects at +0x40 and +0x98 |
| Object | 0x4C: 0x40 bytes, u8 at +0x40, u32 at +0x44, u8 at +0x48 | 0x58: 0x40 bytes, u8 at +0x40, 16 bits at +0x48, u8 at +0x50 |

The Switch init clears only the low 16 bits of the value at +0x48; the rest of each object is
padding. The test save has 337 records in use on both, in the same order, and the last byte
holds 1 or 2 in some of them.

## Checking a change

`python3 -m unittest tests.test_switch_save` checks the moves on a synthetic save. With a real
one, import it into a test user folder (`python3 scripts/switch_save.py <folder> run_uo/user`)
and load each slot: the Load list, Unit Formation, the Overworld menu's gold and renown, the
world map, and a town's Station a Guard list exercise most blocks.

## Name keys and prior imports (#132)

Switch uses legacy libc++ CityHash while PS4 uses FNV-1a for name lookups.
A copied key can cause an IsFacilityRegisteredToWM warning before a stage.
Import translates matching aligned 64-bit keys after the 0x48-byte header.
It uses the reported examples and NUL-terminated UTF-8 identifiers (4–64 bytes)
from the save and prepared data/out/eboot.elf. Without that file coverage is
reduced. The launcher also checks the local overworld script in UnicornPatch.CPK
or Unicorn.CPK for map identifiers. Set VW_GAME_DIR to your game folder to use
this lookup with the source command. Unknown or ambiguous keys stay unchanged. This scan matches values, not a complete schema.

For a previously imported slot, close the game and run from the source tree
(replace data/user with your actual user directory and 1 with the imported slot).

    python3 scripts/switch_save.py --repair data/user 1

Use the user directory next to the prepared out folder. This backs up savedata
before replacing a changed slot, preserves later progress and prints a count.
Zero changes means no known matches. It does not guarantee full conversion.
Test in game by loading a previously affected stage and checking the prompt,
then saving and reloading. The regression tests use synthetic files.

## Gathering spots and old imports (#143)

An older import can crash when leaving the overworld, even when reloading the
same slot. The gathering spot table in the overworld data has a different
layout on Switch. The symbol counts start at desktop offset 0x21DA10.
Type 22 is the last populated group in the affected saves. Its first record
moves with the earlier variable-length groups.

Each Switch record takes 0x90 bytes. Copy the first 12 bytes, the four bytes
at +0x10, and the common 0x70-byte symbol at +0x20. This produces a 0x80-byte
desktop record. Without the conversion, map teardown can use an item ID as
the type index when removing a symbol.

Close the game and keep a separate copy of your saves. Prefer importing the
original Switch files again if you have no newer progress. To repair an older
import in place, launch with `--repair-switch-save 7` for slot 7. The source
command above also repairs intact arrays.

Saving again after a bad import can overwrite gathering spots. If the known
damage pattern is present, the launcher offers a separate recovery choice.
Declining leaves the file untouched. Accepting omits damaged spots, which can
leave resources missing from the map. From source, use
`python3 scripts/switch_save.py --salvage data/user 7` only if you accept this loss.
The original is backed up before replacement. The game rotates backups, so
keep your separate copy.

In the reported test pair, slot 7 retained 417 of 535 spots through recovery.
Slot 8 converted all 535. Loading slot 7 twice returned to the overworld.
Loading slot 8 after slot 7 reached the separate battle version warning.

### Restart a battle from a separate overworld copy

If a previously imported manual battle save stalls at the version warning,
close the game and launch with `--recover-switch-stage 8 9`. Replace 8 with
the imported slot and 9 with an empty manual slot. The launcher checks for an
overworld stage script and map records, repairs the copy and updates the load
list. It refuses occupied slots. The source stays unchanged.

Load the new slot and enter the stage from the map. This restarts the battle
and loses the current turn in the copy. The original battle snapshot remains
in the source slot. Tested on the auxiliary battle in issue 143. Other stages,
including scripted story battles and autosaves, may not support recovery.
