#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Switch saves on the PS4 port (issue #71): converts a Switch UCSAVEFILE*.DAT to the PS4
UCSAVEFILE.DATA and puts it in a save slot.

Both files are the game's save struct as it is in memory, with the same "UCSD" header and
layout version (0x1C50D5). The Switch build lays out a few arrays differently; apart from name hashes (#132), the rest
is the same bytes, moved. Found by comparing the two builds' save init code (PS4 v01.04
0x24cf59, Switch 1.05 0x2c8854) and checked on a real Switch save (docs/dev/SWITCH_SAVES.md):

- 350 town records (save+0x20AEA4 on the PS4): 0xD8 bytes on the PS4, 0xF0 on the Switch.
  Each holds a 0x40-byte name and two state objects of 0x4C (PS4) / 0x58 (Switch) bytes:
  0x40 bytes, then a byte, a 16-bit value and a byte that the Switch aligns to 8 bytes.
- Two tables of 512 and 256 entries near the end are u32 on the PS4 and u64 on the Switch
  (only the low 20 and 8 bits are used).
- The Switch pads its arrays more: the rest of the file is 0x20E0-0x2CF0 bytes later there.
- Gathering spots have a 0x20-byte prefix on Switch and 0x10 bytes on desktop.

usage: switch_save.py --repair <user folder> <slot>
       switch_save.py --salvage <user folder> <slot>  (omit damaged gathering spots)
       switch_save.py <Switch save folder or file> <user folder (data/user)> [slot]
A folder imports UCSAVEFILE00_AUTOSAVE.DAT to slot 0 (Auto) and UCSAVEFILE0n.DAT to slot n;
a single file goes to the slot given. A UCGLOBALDATA.DAT next to the saves brings the clear
record (True Zenoiran at New Game, issue #110) and the Library. Close the game first. The saves are backed up first
(data/user/savedata_backups, the same backups the launcher makes before every start).
"""
import os
import re
import struct
import sys
import tempfile
from pathlib import Path

import switch_names

PS4_SIZE, SWITCH_SIZE = 0x4DF720, 0x4E2410
MAGIC, VERSION = b'UCSD', 0x1C50D5
SUB = 0x1FB880              # the sub-struct holding the town records (same place on both)
TOWNS = 350
# (PS4 offset, Switch offset, bytes) copied as they are; the arrays between are converted.
SAME = (
    (0, 0, SUB + 0xAE20 + 0x4801),                                   # up to the town records
    (SUB + 0x21D74, SUB + 0x23E48, 0x419),                          # after the records
    (SUB + 0x22190, SUB + 0x24270, 0xCFE00),                        # the next block
    (SUB + 0xF3210, SUB + 0xF5300, 0x4D35F8 - (SUB + 0xF3210)),     # to the 512-entry table
    (0x4D35F8, 0x4D56E8, 0x40),                                     # its flags
    (0x4D3E38, 0x4D6728, 0x4D5538 - 0x4D3E38),                      # to the 256-entry table
    (0x4D5538, 0x4D7E28, 0x20),                                     # its flags
    (0x4D5958, 0x4D8648, PS4_SIZE - 0x4D5958),                      # to the end
)
PS4_TOWNS, SWITCH_TOWNS = SUB + 0xAE20 + 0x4804, SUB + 0xAE20 + 0x4808
# (PS4, Switch) offsets of the tables, entry count, Switch value mask.
TABLES = ((0x4D35F8 + 0x40, 0x4D56E8 + 0x40, 512, 0xFFFFF), (0x4D5538 + 0x20, 0x4D7E28 + 0x20, 256, 0xFF))


def is_switch_save(data):
    return len(data) == SWITCH_SIZE and data[4:8] == MAGIC and struct.unpack_from('<I', data, 8)[0] == VERSION


# The overworld symbol stream follows 24 counts and occupies a fixed 512 KiB.
# Gathering spots (type 22) have a 0x70-byte common symbol after their item,
# quantity, timer and state. Switch aligns the state and symbol to 16 bytes.
SYMBOL_COUNTS = 0x21DA10
SYMBOL_START = SYMBOL_COUNTS + 0x60
SYMBOL_END = SYMBOL_START + 0x80000
SPOT_COUNT = SYMBOL_COUNTS + 22 * 4


class DamagedSpots(ValueError):
    """A previous save has overwritten part of the original Switch array."""


def convert_spots(data, *, repair=False, allow_partial=False):
    """Repack Switch gathering spots in a desktop-sized buffer (#143)."""
    def word(pos):
        return struct.unpack_from('<I', data, pos)[0]

    count = word(SPOT_COUNT)
    if not count:
        return 0
    if count > (SYMBOL_END - SYMBOL_START) // 0x90 or word(SPOT_COUNT + 4):
        raise ValueError('Unexpected overworld symbol counts')

    def spot(pos):
        return word(pos) == 22 and word(pos - 16) in (4, 12)

    # Earlier groups vary in size. Identify the run by its repeated type and
    # flags, then verify the entire run before modifying any bytes.
    previous = next((t for t in range(21, -1, -1) if word(SYMBOL_COUNTS + 4*t)), None)
    candidates = [p for p in range(SYMBOL_START + 0x30, SYMBOL_END - count * 0x90 + 0x31, 16)
                  if spot(p) and (count == 1 or spot(p + 0x90))
                  and (p == SYMBOL_START + 0x30 if previous is None else
                       p >= SYMBOL_START + 0x90 and word(p - 0x90) == previous)]
    if not candidates and repair:
        return 0
    if len(candidates) != 1:
        raise ValueError('Cannot uniquely locate Switch gathering spots')
    start = candidates[0] - 0x30
    end = start + count * 0x90
    rows = [i for i in range(start, end, 0x90) if spot(i + 0x30)]
    lost = count - len(rows)
    if lost:
        # Older imports saved again by the game can have a truncated tail.
        # Never discard records on import or during ordinary repair.
        # A desktop re-save writes only count * 0x80 bytes. Every eighth
        # Switch row overlaps the desktop field that rewrites type 22 to 20.
        used = (count * 0x80 + 0x8f) // 0x90
        if (not repair or count < 9 or any(data[start + count * 0x80:SYMBOL_END])
                or any(word(start + i * 0x90 + 0x30) != (20 if i % 8 == 4 else 22)
                       for i in range(used))
                or len(rows) != used - (used + 3) // 8):
            raise ValueError('Unexpected Switch gathering spot layout')
        if not allow_partial:
            raise DamagedSpots(f'{lost} of {count} gathering spots are damaged. Reimport the original '
                             'Switch save or use --salvage to omit damaged spots.')
    packed = b''.join(data[i:i+12] + data[i+16:i+20] + data[i+32:i+144] for i in rows)
    data[start:end] = packed.ljust(end - start, b'\0')
    struct.pack_into('<I', data, SPOT_COUNT, len(rows))
    return len(rows)


def convert(switch, keys=None):
    """The PS4 save for a Switch save (bytes)."""
    return _convert_with_count(switch, keys)[0]


def _convert_with_count(switch, keys):
    if not is_switch_save(switch):
        raise ValueError('not a Switch Unicorn Overlord save (expected %d bytes with a UCSD header)' % SWITCH_SIZE)
    ps4 = bytearray(PS4_SIZE)
    for to, frm, size in SAME:
        ps4[to:to + size] = switch[frm:frm + size]
    struct.pack_into('<I', ps4, 0xC, PS4_SIZE)
    for i in range(TOWNS):
        p, s = PS4_TOWNS + i * 0xD8, SWITCH_TOWNS + i * 0xF0
        ps4[p:p + 0x40] = switch[s:s + 0x40]
        for po, so in ((0x40, 0x40), (0x8C, 0x98)):
            a, b = p + po, s + so
            ps4[a:a + 0x41] = switch[b:b + 0x41]                       # 0x40 bytes and a byte
            struct.pack_into('<I', ps4, a + 0x44, struct.unpack_from('<H', switch, b + 0x48)[0])
            ps4[a + 0x48] = switch[b + 0x50]
    for p, s, count, mask in TABLES:
        values = struct.unpack_from('<%dQ' % count, switch, s)
        if any(v & ~mask for v in values):
            raise ValueError('table at 0x%X has values the PS4 save cannot hold' % s)
        struct.pack_into('<%dI' % count, ps4, p, *values)
    convert_spots(ps4)
    translated = switch_names.translate(ps4, switch_names.dictionary() if keys is None else keys, switch)
    return bytes(ps4), translated


# The Load list comes from GLOBALDATA/UCGLOBALDATA.DAT: 100 records of 0x48 bytes at 0x1818, one
# per slot; a used one is the first 0x48 bytes of the slot's save (folder SAVEDATA<n>).
TABLE, RECORD, SLOTS = 0x1818, 0x48, 100


def title_dir(user_dir):
    return Path(user_dir) / 'savedata' / '1' / 'CUSA36381'


# UCGLOBALDATA.DAT starts the same on both builds, up to the Load list. Its first block
# (0x10..0x1010, one memset in the PS4 init at 0x510e80) is the record kept across playthroughs:
# +0x3C is "cleared once", which makes New Game offer the fifth difficulty (UcUI_DifficultyChoice
# item count = 4 + cleared, 0x5adecf), and the Library's seen flags follow it. Settings sit near
# the end of the file, at other offsets on each build; they are not copied.
SWITCH_GLOBAL_SIZE = 200888
RECORDS = (0x10, 0x1010)


def is_switch_global(data):
    return (len(data) == SWITCH_GLOBAL_SIZE and data[4:8] == b'UCSG'
            and struct.unpack_from('<I', data, 8)[0] == VERSION)


def _dat_files(folder):
    """Find JKSV exports up to two folders down, including mixed-case filenames on Linux."""
    for prefix in ('', '*/', '*/*/'):
        for path in sorted(folder.glob(prefix + '*.[Dd][Aa][Tt]')):
            if path.is_file():
                yield path


def switch_global(source, *, selected=None):
    """Only import shared progress beside the selected slots."""
    files = switch_files(source) if selected is None else selected
    if not files:
        return None
    folder = files[0][1].parent
    if any(path.parent != folder for _, path in files):
        raise ValueError('Choose one backup folder at a time.')
    found = None
    for path in folder.iterdir():
        if (path.name.casefold() == 'ucglobaldata.dat' and path.is_file()
                and path.stat().st_size == SWITCH_GLOBAL_SIZE and is_switch_global(path.read_bytes())):
            if found is not None:
                raise ValueError('Multiple UCGLOBALDATA.DAT files in this backup.')
            found = path
    return found


def import_records(user_dir, switch_global_data):
    """Copies the Switch clear record and Library (RECORDS) into the port's UCGLOBALDATA.DAT."""
    if not is_switch_global(switch_global_data):
        raise ValueError('not a Switch UCGLOBALDATA.DAT (expected %d bytes with a UCSG header)' % SWITCH_GLOBAL_SIZE)
    glob = title_dir(user_dir) / 'GLOBALDATA' / 'UCGLOBALDATA.DAT'
    g = bytearray(glob.read_bytes())
    if g[4:8] != b'UCSG':
        raise ValueError('%s: no UCSG header' % glob)
    a, b = RECORDS
    g[a:b] = switch_global_data[a:b]
    glob.write_bytes(bytes(g))


class NoGlobalData(ValueError):
    """The game has not made its save data yet."""


def import_save(user_dir, slot, ps4_save):
    """Writes a PS4 save (bytes) to slot n and lists it in the Load screen."""
    if not 0 <= slot < SLOTS:
        raise ValueError('slot must be 0..%d' % (SLOTS - 1))
    glob = title_dir(user_dir) / 'GLOBALDATA' / 'UCGLOBALDATA.DAT'
    if not glob.is_file():
        raise NoGlobalData('Start the game once and reach the title screen first: '
                           'the port has no save data yet.')
    g = bytearray(glob.read_bytes())
    if g[4:8] != b'UCSG':
        raise ValueError('%s: no UCSG header' % glob)
    folder = title_dir(user_dir) / ('SAVEDATA%d' % slot)
    folder.mkdir(exist_ok=True)
    target = folder / 'UCSAVEFILE.DATA'
    target.write_bytes(ps4_save)
    g[TABLE + slot * RECORD:TABLE + (slot + 1) * RECORD] = ps4_save[:RECORD]
    glob.write_bytes(bytes(g))
    return target


SAVE_NAME = re.compile(r'UCSAVEFILE(\d\d)(?:_AUTOSAVE)?\.DAT', re.I)


def switch_files(source):
    """[(slot, file)] of the Switch saves in a folder (searched two levels down, as JKSV and
    other tools nest it), or of one file (slot from its name, else None)."""
    source = Path(source)
    if source.is_file():
        m = SAVE_NAME.fullmatch(source.name)
        return [(int(m.group(1)) if m else None, source)]
    found = {}
    for path in _dat_files(source):
        m = SAVE_NAME.fullmatch(path.name)
        if m and path.stat().st_size == SWITCH_SIZE and is_switch_save(path.read_bytes()):
            slot = int(m.group(1))
            if found and next(iter(found.values())).parent != path.parent:
                raise ValueError('Choose one backup folder at a time.')
            if slot in found:
                raise ValueError(f'Multiple saves for slot {slot}. Choose a single file.')
            found[slot] = path
    return sorted(found.items())


def is_stage_save(path):
    """The shared Load Game header stores the slot type at 0x2c (3 = Stage)."""
    with path.open('rb') as stream:
        header = stream.read(RECORD)
    return header[4:8] == MAGIC and header[0x2c:0x30] == b'\x03\0\0\0'


def import_all(source, user_dir, slot=None, eboot=None, *, selected=None, game_dir=None, report=None):
    """Converts and imports the Switch saves at `source`; returns [(slot, Switch file)]."""
    files = switch_files(source) if selected is None else selected
    if not files:
        raise ValueError('%s: no Switch save (UCSAVEFILE*.DAT) found' % source)
    if len(files) == 1 and slot is not None:
        files = [(slot, files[0][1])]
    if any(s is None for s, _ in files):
        raise ValueError('give the slot for %s' % files[0][1].name)
    keys = switch_names.dictionary(eboot or Path(user_dir).resolve().parent / 'out' / 'eboot.elf', game_dir)
    # Convert all slots before writing any of them.
    converted = [(s, path, *_convert_with_count(path.read_bytes(), keys)) for s, path in files]
    records = switch_global(source, selected=files)
    if not title_dir(user_dir).joinpath('GLOBALDATA', 'UCGLOBALDATA.DAT').is_file():
        raise NoGlobalData('Start the game once and reach the title screen first: '
                           'the port has no save data yet.')
    from save_backup import backup
    backup(user_dir)
    if records:
        import_records(user_dir, records.read_bytes())
    for s, path, data, _ in converted:
        import_save(user_dir, s, data)
    if report is not None:
        report.update(known_names=sum(v is not None for v in keys.values()),
                      translated={s: count for s, _, _, count in converted})
    return [(s, path) for s, path, _, _ in converted]


def repair(user_dir, slot, eboot=None, *, game_dir=None, allow_partial=False):
    """Repair a previously imported slot without resetting subsequent progress."""
    from save_backup import backup
    if not 0 <= slot < SLOTS:
        raise ValueError('slot must be 0..99')
    path = title_dir(user_dir) / f'SAVEDATA{slot}' / 'UCSAVEFILE.DATA'
    data = bytearray(path.read_bytes())
    if len(data) != PS4_SIZE or struct.unpack_from('<4sII', data, 4) != (MAGIC, VERSION, PS4_SIZE):
        raise ValueError(f'{path}: unexpected PS4 save header or size')
    eboot_path = Path(eboot) if eboot else Path(user_dir).resolve().parent / 'out' / 'eboot.elf'
    if not eboot_path.is_file():
        print(f'Warning: {eboot_path} not found; using reduced built-in name dictionary', file=sys.stderr)
    keys = switch_names.dictionary(eboot_path, game_dir)
    count = convert_spots(data, repair=True, allow_partial=allow_partial)
    count += switch_names.translate(data, keys)
    if count:
        backup(user_dir)
        f = tempfile.NamedTemporaryFile(dir=path.parent, delete=False)
        temp = Path(f.name)
        try:
            with f:
                f.write(data)
            temp.replace(path)
        finally:
            temp.unlink(missing_ok=True)
    return count


def recover_stage(user_dir, slot, destination, eboot=None, *, game_dir=None):
    """Create a separate overworld slot for a Switch battle that cannot resume."""
    from save_backup import backup
    if not 0 <= slot < SLOTS or not 1 <= destination < SLOTS or slot == destination:
        raise ValueError('Choose a different empty manual slot from 1 to 99.')
    title = title_dir(user_dir)
    source = title / f'SAVEDATA{slot}' / 'UCSAVEFILE.DATA'
    data = bytearray(source.read_bytes())
    if (len(data) != PS4_SIZE or struct.unpack_from('<4sII', data, 4) != (MAGIC, VERSION, PS4_SIZE)
            or struct.unpack_from('<II', data, 0x2c) != (3, 1)
            or not data.startswith(b'Script/ST_OW_', 0x2eea90)
            or not struct.unpack_from('<I', data, SPOT_COUNT)[0]):
        raise ValueError('This slot is not a supported overworld battle save.')
    index = title / 'GLOBALDATA' / 'UCGLOBALDATA.DAT'
    original = index.read_bytes()
    offset = TABLE + destination * RECORD
    record = original[offset:offset + RECORD]
    if (original[4:8] != b'UCSG' or len(record) != RECORD
            or (any(record) and record[4:8] != b'FNSD')):
        raise ValueError('The destination is occupied or the save index is invalid.')
    folder = title / f'SAVEDATA{destination}'
    if folder.exists():
        raise ValueError('The destination already has save files.')
    convert_spots(data, repair=True)
    keys = switch_names.dictionary(eboot or Path(user_dir).resolve().parent / 'out' / 'eboot.elf', game_dir)
    switch_names.translate(data, keys)
    data[0x10] = destination
    struct.pack_into('<II', data, 0x2c, 1, 0)
    backup(user_dir)
    folder.mkdir()
    target = folder / 'UCSAVEFILE.DATA'
    staged = None
    try:
        target.write_bytes(data)
        with tempfile.NamedTemporaryFile(dir=index.parent, delete=False) as temp:
            staged = Path(temp.name)
            temp.write(original[:offset] + data[:RECORD] + original[offset + RECORD:])
        if index.read_bytes() != original:
            raise ValueError('The save list changed. Close the game and try again.')
        staged.replace(index)
    except Exception:
        target.unlink(missing_ok=True)
        folder.rmdir()
        raise
    finally:
        if staged is not None:
            staged.unlink(missing_ok=True)
    return target


def main(argv):
    if len(argv) not in (3, 4):
        raise SystemExit(__doc__)
    game_dir = os.environ.get('VW_GAME_DIR')
    try:
        if argv[1] in ('--repair', '--salvage'):
            if len(argv) != 4:
                raise SystemExit(__doc__)
            print('Records updated:', repair(argv[2], int(argv[3]), game_dir=game_dir,
                                             allow_partial=argv[1] == '--salvage'))
            return
        report = {}
        done = import_all(argv[1], argv[2], int(argv[3]) if len(argv) == 4 else None,
                          game_dir=game_dir, report=report)
    except (ValueError, OSError) as error:
        raise SystemExit(str(error))
    print('Known names before scanning saves:', report['known_names'])
    for slot, path in done:
        print('slot %d%s: %s (%d name keys translated)' %
              (slot, ' (Auto)' if slot == 0 else '', path, report['translated'][slot]))
    records = switch_global(argv[1], selected=done)
    if records:
        print('clear record and Library: %s' % records)


if __name__ == '__main__':
    main(sys.argv)
