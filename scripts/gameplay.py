# SPDX-License-Identifier: GPL-2.0-or-later
"""Translate named gameplay fields between Switch US 1.05 and CUSA36381 01.04.

Switch file coordinates include the NSO header. Table coordinates below do not.
Unknown writes invalidate the component, never execute them as PC instructions.
"""
from pathlib import Path
import struct
import hashlib

BUILD = 'C841FFE2717FF03A13990480C51DA73F091C04FA'
SLOTS = (0xDD138, 0xDD150, 0xDD198, 0xDD1B0, 0xDD1F8, 0xDD210)
# PC unit initialization branches to the first-free search on either of two
# tests per accessory. Fall through to its existing indexed stores instead.
BRANCHES = (0x2F3F70, 0x2F3F8E, 0x2F3FE8, 0x2F4003, 0x2F405A, 0x2F407A)
STOCK = (0xD480A8, 0xD481C0, 0xD482B0, 0xD483A0, 0xD484B8)


def field(key, raw):
    """Map only verified scalar fields or complete editor records."""
    size = len(raw)
    value = int.from_bytes(raw, 'little')
    row, col = divmod(key - 0x276DD68, 72)
    if 2 <= row < 1388 and col in (56, 58, 60, 62) and size == 2 and value <= 982:
        return 0x146B200 + row * 72 + col
    row, col = divmod(key - 0xD13E30, 12)
    if 0 <= row < 56 and col in (0, 2, 4) and size == 2 and value <= 982:
        return 0xD41610 + row * 12 + col
    row, col = divmod(key - 0x28120B8, 136)
    if 1 <= row < 2100 and 60 <= col <= 128 and not col % 4 and size == 4:
        limit = (1387, 202, 511)[(col - 60) % 12 // 4]
        if value <= limit:
            return 0x150A288 + row * 136 + col
    row, col = divmod(key - 0x270AF48, 72)
    if 0 < row < 203 and not col % 4 and size == 4:
        valid = value <= 468 if col % 8 else max(struct.unpack('<HH', raw)) <= 202
        # The editor zero-fills two trailing words. PC uses these eight
        # bytes for a relocated name pointer, outside the eight tactics.
        if col >= 64 and value == 0:
            return None
        if col < 64 and valid:
            return 0x140C9C0 + row * 72 + col
    row, col = divmod(key - 0xD2DFC8, 88)
    if 1 <= row < 74 and 4 <= col <= 40 and not col % 4 and size == 4:
        if 0 <= struct.unpack('<f', raw)[0] <= 999:
            return 0xD3E740 + row * 80 + col
    row, col = divmod(key - 0xD36D94, 140)
    if 1 <= row < 74 and size == 4 and col in (68, 72, 116, 120):
        if value <= (50 if col in (68, 116) else 3):
            return 0xD62BE0 + row * 140 + col
    if 0 <= row < 74 and (32 <= col < 64 or 80 <= col < 112) and size == 4:
        if not col % 4 and value <= (468 if col % 8 else 50):
            return 0xD62BE0 + row * 140 + col
    row, col = divmod(key - 0x2787F28, 304)
    if 0 <= row < 468:
        valid = (size == 4 and col in (172, 176) and value <= 202
                 or size == 2 and col == 34 and value <= 200
                 or size == 4 and col == 164 and value in (40, 41)
                 or size == 4 and col in (24, 28, 60, 96)
                 and 0 <= struct.unpack('<f', raw)[0] <= 999)
        if valid:
            return 0x148FA60 + row * 296 + col
    row, col = divmod(key - 0x2716168, 184)
    if 1 <= row <= 982 and col in (32, 36) and size == 2:
        return 0x1413330 + row * 176 + col
    if key in STOCK and size == 4 and value <= 999:
        return 0xD73154 + key - STOCK[0]
    row, col = divmod(key - 0xD4D67C, 16)
    if row in (13, 14) and not col and size == 16:
        job, tier, flag, quantity = struct.unpack('<4I', raw)
        if 1 <= job < 74 and (tier, flag, quantity) == (2, 0, 2):
            return 0xD78730 + row * 16
    # Cornia slot zero. Keep the native trailing record metadata intact.
    if key == 0xD523F8 and size == 20:
        item, weight, target, kind, cap = struct.unpack('<5I', raw)
        if item == 95 and weight <= 10000 and 1 <= target <= 999 and kind == 1 and cap <= 999:
            return 0xD7D030
    raise ValueError(f'unsupported gameplay field or value at {key:08X}')


def stamina_edit(row, value):
    # PC 01.04 reads the class base as a dword at +48 in both the unit
    # initializer (0x2f4700) and the UI (0x6a3633), then clamps to nine.
    if not 1 <= row < 74 or not 1 <= value <= 9:
        raise ValueError('Expected class 1..73 and stamina 1..9')
    return 0xD3E740 + row * 80 + 48, value.to_bytes(4, 'little')


def stamina_helper(patch):
    # UO+ includes a separate stamina override that reads a Switch-only
    # member. Recognize the entire helper before mapping its values to the native field.
    code = [(a - 256, v) for a, v in patch.entries if a - 256 < 0xD00000]
    if len(code) != 13 or [len(v) for _, v in code] != [4] + [8]*12:
        return False
    digest = hashlib.sha256(b''.join(struct.pack('<I', a) + v for a, v in code))
    return digest.hexdigest() == '2687cf7e6e065749bc9f2bb37c53bb9c9bfa37292c0396f7e5cf65993cb3316c'


def translate(patch):
    if not patch.enabled or patch.build_id.upper() != BUILD or not patch.entries or len(patch.entries) > 32768:
        raise ValueError('Unsupported Switch build or patch size')
    writes = []
    slots = set()
    has_stamina = stamina_helper(patch)
    for offset, raw in patch.entries:
        key = offset - 0x100
        if has_stamina:
            row, col = divmod(key - 0xD2DFC8, 88)
            if key < 0xD00000:
                continue
            if 1 <= row < 74 and col == 84 and len(raw) == 2:
                writes.append(stamina_edit(row, int.from_bytes(raw, 'little')))
                continue
        if key in SLOTS and raw == bytes.fromhex('1F2003D5'):
            slots.add(key)
        else:
            address = field(key, raw)
            if address is not None:
                writes.append((address, raw))
    if not writes:
        raise ValueError('No gameplay fields to apply')
    if slots:
        if slots != set(SLOTS):
            raise ValueError('Incomplete fixed accessory placement patch')
        writes.extend((address, b'\x90' * 6) for address in BRANCHES)
    return writes


def track_write(owners, source, at, data):
    """Track the last writer of each byte and yield overlaps with other sources."""
    for index, byte in enumerate(data, at):
        old = owners.get(index)
        owners[index] = (source, byte)
        if old and old[0] != source:
            yield old[0], old[1] != byte


def compile_files(paths, segments):
    import switch_mods
    writes = []
    owners = {}
    for filename in paths:
        path = Path(filename)
        changes = read_json(path) if path.name == 'gameplay.json' else translate(switch_mods.read_patch(path))
        for at, data in changes:
            if not any(lo <= at and at + len(data) <= hi for lo, hi in segments):
                raise ValueError(f'{path.name}: field outside the game image')
            for previous, differs in track_write(owners, path, at, data):
                if differs:
                    raise ValueError(f'Conflicting gameplay edits in {previous} and {path}')
        writes.extend(changes)
        print(f'Gameplay: {path.name} applied to patch list ({len(changes)} writes)')
    return writes


def read_json(path):
    """PC authors use table names and row IDs. No raw addresses or machine code."""
    import json
    spec = json.loads(path.read_text(encoding='utf-8-sig'))
    if not isinstance(spec, dict) or set(spec) - {'version', 'edits', 'fixed_accessories'}:
        raise ValueError('Expected version, edits and optional fixed_accessories')
    edits = spec.get('edits')
    if type(spec.get('version')) is not int or spec['version'] != 1 or not isinstance(edits, list) or not 1 <= len(edits) <= 32768:
        raise ValueError('Expected gameplay version 1 and 1 to 32768 edits')
    fixed = spec.get('fixed_accessories', False)
    if type(fixed) is not bool:
        raise ValueError('fixed_accessories must be true or false')
    writes = []
    seen = set()
    for index, edit in enumerate(edits, 1):
        try:
            if not isinstance(edit, dict) or set(edit) != {'table', 'id', 'slot', 'value'}:
                raise ValueError('expected table, id, slot and value')
            table, row, slot, value = (edit[k] for k in ('table', 'id', 'slot', 'value'))
            if any(type(n) is not int or n < 0 for n in (row, slot, value)):
                raise ValueError('id, slot and value must be nonnegative integers')
            if table == 'gear' and 2 <= row < 1388 and slot < 4:
                key, width = 0x276DD68 + row*72 + 56 + slot*2, 2
            elif table == 'default_gear' and row < 56 and slot < 3:
                key, width = 0xD13E30 + row*12 + slot*2, 2
            elif table in ('character', 'tactics') and 1 <= row < 2100 and slot < 6:
                key, width = 0x28120B8 + row*136 + 60 + slot*12 + (4 if table == 'tactics' else 0), 4
            elif table in ('skill', 'level') and row < 74 and slot < 8:
                key = 0xD36D94 + row*140 + (32 if slot < 4 else 80) + (slot % 4)*8
                key, width = key + (4 if table == 'skill' else 0), 4
            elif table == 'stamina' and slot == 0:
                address, raw = stamina_edit(row, value)
            elif table == 'stat' and 1 <= row < 74 and slot < 10:
                key, width = 0xD2DFC8 + row*88 + 4 + slot*4, 4
            elif table == 'condition' and row < 468 and slot < 2:
                key, width = 0x2787F28 + row*304 + 172 + slot*4, 4
            elif table == 'price' and 1 <= row <= 982 and slot < 2:
                key, width = 0x2716168 + row*184 + 32 + slot*4, 2
            else:
                raise ValueError('unknown table, row or slot')
            if table != 'stamina':
                raw = struct.pack('<f', value) if table == 'stat' else value.to_bytes(width, 'little')
                address = field(key, raw)
            if address in seen:
                raise ValueError('duplicate field')
            seen.add(address)
            writes.append((address, raw))
        except (ValueError, OverflowError) as exc:
            raise ValueError(f'{path}: edit {index}: {exc}') from exc
    if fixed:
        writes.extend((address, b'\x90' * 6) for address in BRANCHES)
    return writes
