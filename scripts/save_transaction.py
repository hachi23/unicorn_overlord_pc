# SPDX-License-Identifier: GPL-2.0-or-later
"""Closed-game desktop save transactions. Call recover(user) before launching.

Stage a complete title beside the original. The second rename commits. Until then
the previous directory is authoritative, even if the process exits mid-swap.
"""
from contextlib import contextmanager
import os
from pathlib import Path
import shutil
import struct

import save_backup

GLOBAL_SIZE = 1_671_256
GLOBAL = Path('GLOBALDATA/UCGLOBALDATA.DAT')
SAVE = 'UCSAVEFILE.DATA'
TABLE, RECORD, SLOTS = 0x1818, 0x48, 100
PS4_SIZE, MAGIC, VERSION = 0x4DF720, b'UCSD', 0x1C50D5


class RecoveryError(OSError):
    """Keep the game closed and retry recovery before further save operations."""


class NoGlobalData(ValueError):
    """The game has not made its save data yet."""


def title_dir(user):
    return Path(user) / 'savedata' / '1' / 'CUSA36381'


def validate_slots(slots):
    seen = set()
    for slot in slots:
        if type(slot) is not int or not 0 <= slot < SLOTS or slot in seen:
            raise ValueError('Expected unique slot numbers from 0 to 99.')
        seen.add(slot)


def validate(data):
    if len(data) != PS4_SIZE or struct.unpack_from('<4sII', data, 4) != (MAGIC, VERSION, PS4_SIZE):
        raise ValueError('Incompatible or incomplete desktop save.')


@contextmanager
def user_lock(user):
    root = Path(user)
    root.mkdir(parents=True, exist_ok=True)
    lock_path = root / '.save-transaction.lock'
    if save_backup.is_link(lock_path):
        raise RecoveryError('Unsafe save transaction lock path.')
    fd = os.open(lock_path, os.O_CREAT | os.O_RDWR, 0o600)
    try:
        if os.name == 'nt':
            import msvcrt
            os.lseek(fd, 0, os.SEEK_SET)
            msvcrt.locking(fd, msvcrt.LK_NBLCK, 1)
        else:
            import fcntl
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError as error:
        os.close(fd)
        raise RecoveryError(f'Another save operation is already in progress in {root}.') from error
    try:
        yield
    finally:
        try:
            if os.name == 'nt':
                import msvcrt
                os.lseek(fd, 0, os.SEEK_SET)
                msvcrt.locking(fd, msvcrt.LK_UNLCK, 1)
            else:
                import fcntl
                fcntl.flock(fd, fcntl.LOCK_UN)
        finally:
            os.close(fd)


def _recover_unlocked(user):
    """Return True if interrupted staging, rollback or cleanup was completed."""
    title = title_dir(user)
    work = title.with_name('.CUSA36381-import')
    previous = work / 'previous'
    incoming = work / 'incoming'
    try:
        if any(save_backup.is_link(p) for p in (title.parent.parent, title.parent, title, work, previous, incoming)):
            raise RecoveryError('Unsafe save transaction path.')
        if not work.exists():
            return False
        if any(p not in (incoming, previous) or save_backup.is_link(p) or not p.is_dir() for p in work.iterdir()):
            raise RecoveryError('Unknown transaction contents. Preserving all files.')
        if title.exists() and (not title.is_dir() or (previous.exists() and incoming.exists())):
            raise RecoveryError('Ambiguous save directories. Preserving all files.')
        if not title.exists():
            if not previous.is_dir():
                raise RecoveryError('Missing previous save directory.')
            save_backup.check_tree(previous)
            previous.replace(title)
        shutil.rmtree(work)
        return True
    except (OSError, ValueError) as error:
        raise RecoveryError(f'Keep the game closed. Could not recover {work}: {error}') from error


def recover(user):
    """Return True if interrupted staging, rollback or cleanup was completed."""
    if not Path(user).exists():
        return False
    with user_lock(user):
        return _recover_unlocked(user)


def commit(user, replacements, progress=None, *, backup=True):
    """Install validated (slot, desktop bytes) pairs and optional shared records."""
    replacements = list(replacements)
    validate_slots(slot for slot, _ in replacements)
    for _, data in replacements:
        validate(data)
    if progress is not None and len(progress) != 4096:
        raise ValueError('Incomplete global progress.')
    with user_lock(user):
        _recover_unlocked(user)
        title = title_dir(user)
        index = title / GLOBAL
        save_backup.check_tree(title)
        if not index.is_file():
            raise NoGlobalData('Start the game once and reach the title screen first: '
                               'the port has no save data yet.')
        with index.open('rb') as stream:
            original = stream.read(GLOBAL_SIZE + 1)
        if len(original) != GLOBAL_SIZE or original[4:8] != b'UCSG':
            raise ValueError('Invalid desktop UCGLOBALDATA.DAT size or UCSG header.')
        updated = bytearray(original)
        if progress is not None:
            updated[16:0x1010] = progress
        if backup:
            save_backup.backup(user)
        work = title.with_name('.CUSA36381-import')
        incoming = work / 'incoming'
        work.mkdir()
        try:
            shutil.copytree(title, incoming, symlinks=True)
            save_backup.check_tree(incoming)
            for slot, data in replacements:
                data = bytearray(data)
                data[0x10] = slot
                offset = TABLE + slot * RECORD
                updated[offset:offset + RECORD] = data[:RECORD]
                folder = incoming / f'SAVEDATA{slot}'
                folder.mkdir(exist_ok=True)
                (folder / SAVE).write_bytes(data)
            (incoming / GLOBAL).write_bytes(updated)
            if index.read_bytes() != original:
                raise ValueError('The save list changed. Close the game and try again.')
            title.replace(work / 'previous')
            incoming.replace(title)
        except Exception:
            _recover_unlocked(user)
            raise
        _recover_unlocked(user)
