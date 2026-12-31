# SPDX-License-Identifier: GPL-2.0-or-later
"""Desktop slot library. Transfers never replace existing slots or global progress."""
import hashlib
import json
from pathlib import Path
import shutil
import struct
import tempfile
import zipfile

import save_backup
import switch_save as ss
from save_transaction import GLOBAL_SIZE, validate

SAVE = 'UCSAVEFILE.DATA'
GLOBAL = 'UCGLOBALDATA.DAT'
FORMAT = 'uosave-1'
MAX_ARCHIVE_BYTES = 2 * ss.PS4_SIZE


def _read_entry(archive, name, limit):
    info = archive.getinfo(name)
    if info.flag_bits & 1 or info.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
        raise ValueError('Encrypted or unsupported save archive.')
    if info.compress_type == zipfile.ZIP_STORED and info.compress_size != info.file_size:
        raise ValueError('Mismatched stored save entry size.')
    if info.file_size > limit:
        raise ValueError('Oversized save entry.')
    with archive.open(info) as stream:
        data = stream.read(limit + 1)
    if len(data) != info.file_size or len(data) > limit:
        raise ValueError('Unexpected save data size.')
    return data


def slot_file(user, slot):
    if type(slot) is not int or not 0 <= slot < ss.SLOTS:
        raise ValueError('Invalid source slot.')
    return ss.title_dir(user) / f'SAVEDATA{slot}' / SAVE


def slots(user):
    result = {}
    for i in range(ss.SLOTS):
        path = slot_file(user, i)
        if path.is_file():
            with path.open('rb') as f:
                header = f.read(ss.RECORD)
            kind = 'Unknown'
            if len(header) == ss.RECORD and header[4:8] == ss.MAGIC:
                kind = {1: 'Map', 3: 'Battle', 5: 'Clear'}.get(header[44], 'Save')
            result[str(i)] = f'{i:02}  {kind}'
    return result


def export_slot(user, slot, path):
    data = slot_file(user, slot).read_bytes()
    validate(data)
    index = (ss.title_dir(user) / 'GLOBALDATA' / GLOBAL).read_bytes()
    if len(index) != GLOBAL_SIZE or index[4:8] != b'UCSG':
        raise ValueError('Unexpected save index.')
    # Export the shared progression block only. Never export the other slot entries.
    entries = {SAVE: data, 'progress.bin': index[16:0x1010]}
    meta = dict(format=FORMAT, title='CUSA36381', slot=slot,
                sha256={k: hashlib.sha256(v).hexdigest() for k, v in entries.items()})
    path = Path(path)
    if path.suffix.lower() != ".uosave":
        raise ValueError("Choose a .uosave file.")
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as tmp:
        staged = Path(tmp.name)
    try:
        with zipfile.ZipFile(staged, 'w', compression=zipfile.ZIP_DEFLATED) as archive:
            archive.writestr('manifest.json', json.dumps(meta))
            for name, content in entries.items():
                archive.writestr(name, content)
        staged.replace(path)
    finally:
        staged.unlink(missing_ok=True)


def read_archive(path):
    sizes = {SAVE: ss.PS4_SIZE, 'progress.bin': 4096}
    if Path(path).stat().st_size > MAX_ARCHIVE_BYTES:
        raise ValueError('Oversized save archive.')
    with zipfile.ZipFile(path) as archive:
        if sorted(archive.namelist()) != sorted([*sizes, 'manifest.json']):
            raise ValueError('Unexpected save archive contents.')
        if archive.getinfo('manifest.json').file_size > 4096:
            raise ValueError('Invalid save manifest.')
        meta = json.loads(_read_entry(archive, 'manifest.json', 4096))
        if (not isinstance(meta, dict) or meta.get('format') != FORMAT or meta.get('title') != 'CUSA36381'
                or not isinstance(meta.get('sha256'), dict)):
            raise ValueError('Incompatible save archive.')
        entries = {}
        for name, size in sizes.items():
            if archive.getinfo(name).file_size != size:
                raise ValueError('Unexpected save data size.')
            content = _read_entry(archive, name, size)
            if hashlib.sha256(content).hexdigest() != meta['sha256'].get(name):
                raise ValueError('Save checksum mismatch.')
            entries[name] = content
    validate(entries[SAVE])
    return entries[SAVE], entries['progress.bin']


def copy_to_empty(user, destination, data, progress=None):
    validate(data)
    if type(destination) is not int or not 1 <= destination < ss.SLOTS:
        raise ValueError('Choose a manual slot from 1 to 99.')
    target = slot_file(user, destination)
    index = ss.title_dir(user) / 'GLOBALDATA' / GLOBAL
    original = index.read_bytes()
    offset = ss.TABLE + destination * ss.RECORD
    record = original[offset:offset + ss.RECORD]
    if len(original) != GLOBAL_SIZE or original[4:8] != b'UCSG':
        raise ValueError('Start the game once to create its save index.')
    if target.parent.exists() or (any(record) and record[4:8] != b'FNSD'):
        raise ValueError('Choose an empty manual slot.')
    data = bytearray(data)
    data[16] = destination
    updated = bytearray(original)
    updated[offset:offset+ss.RECORD] = data[:ss.RECORD]
    if progress is not None:
        if len(progress) != 4096:
            raise ValueError('Incomplete global progress.')
        if any(original[16:0x1010]) and original[16:0x1010] != progress:
            raise ValueError('Global progress already exists. Import the slot only.')
        updated[16:0x1010] = progress
    save_backup.backup(user)
    target.parent.mkdir()
    staged = None
    try:
        target.write_bytes(data)
        with tempfile.NamedTemporaryFile(dir=index.parent, delete=False) as tmp:
            staged = Path(tmp.name)
            tmp.write(updated)
        if index.read_bytes() != original:
            raise ValueError('The save list changed. Close the game first.')
        staged.replace(index)
    except Exception:
        target.unlink(missing_ok=True)
        target.parent.rmdir()
        raise
    finally:
        if staged:
            staged.unlink(missing_ok=True)
    return target


def remove_slot(user, slot):
    """Remove a manual slot after snapshotting the whole save set."""
    if type(slot) is not int or not 1 <= slot < ss.SLOTS:
        raise ValueError('Only manual slots can be deleted.')
    target = slot_file(user, slot)
    if target.is_symlink() or target.parent.is_symlink() or set(target.parent.iterdir()) != {target}:
        raise ValueError('Unexpected slot contents. No changes made.')
    data = target.read_bytes()
    validate(data)
    index = ss.title_dir(user) / 'GLOBALDATA' / GLOBAL
    original = index.read_bytes()
    offset = ss.TABLE + slot * ss.RECORD
    if (len(original) != GLOBAL_SIZE or original[4:8] != b'UCSG'
            or original[offset:offset + ss.RECORD] != data[:ss.RECORD] or data[16] != slot):
        raise ValueError('Slot and index disagree. No changes made.')
    # Use an empty record from this installation, including its sentinel fields.
    records = (original[i:i + ss.RECORD] for i in range(ss.TABLE, ss.TABLE + ss.SLOTS * ss.RECORD, ss.RECORD))
    empty = next((r for r in records if r[4:8] == b'FNSD' and r[16] == 255), None)
    if empty is None:
        raise ValueError('No empty record to use as a template. No changes made.')
    save_backup.backup(user)
    staging = Path(tempfile.mkdtemp(dir=user, prefix='delete-'))
    staged, previous = staging / GLOBAL, staging / 'previous'
    committed = False
    try:
        staged.write_bytes(original[:offset] + empty + original[offset + ss.RECORD:])
        if index.read_bytes() != original or target.read_bytes() != data:
            raise ValueError('The save list changed. Close the game first.')
        target.parent.rename(previous)
        try:
            staged.replace(index)
            committed = True
        except OSError:
            previous.rename(target.parent)
            raise
    finally:
        if committed or not previous.exists():
            shutil.rmtree(staging, ignore_errors=True)


def describe(user, slot):
    from datetime import datetime
    path = slot_file(user, slot)
    with path.open('rb') as f:
        header = f.read(48)
    if (len(header) < 48 or path.stat().st_size != ss.PS4_SIZE
            or struct.unpack_from('<4sII', header, 4) != (ss.MAGIC, ss.VERSION, ss.PS4_SIZE)):
        return 'Unrecognized header or size. Keep a separate backup.'
    try:
        date = datetime(*struct.unpack_from('<H5B', header, 20)).strftime('%Y-%m-%d %H:%M')
    except ValueError:
        date = 'Date unavailable'
    return f'{date}  ·  Desktop format  ·  {ss.VERSION:06X}'
