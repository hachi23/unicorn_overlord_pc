#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Backups of the game's saves: <user>/savedata copied to <user>/savedata_backups/<time>.

run.py makes one before every start; the launcher lists them and restores one. A restore
first backs up the current saves, so it can always be undone.
"""
import datetime
import filecmp
from pathlib import Path
import re
import shutil
import tempfile

KEEP = 10
STAMP = '%Y%m%d-%H%M%S'


def backups_dir(user_dir):
    return Path(user_dir) / 'savedata_backups'


def list_backups(user_dir):
    """Backup names, newest first."""
    root = backups_dir(user_dir)
    if root.is_symlink():
        raise ValueError('Unsafe backup directory.')
    if not root.is_dir():
        return []
    snapshots = []
    for path in root.iterdir():
        match = re.fullmatch(r'([0-9]{8}-[0-9]{6})(?:-([0-9]+))?', path.name)
        if match and not path.is_symlink() and path.is_dir():
            snapshots.append((match[1], int(match[2] or 1), path.name))
    return [name for _, _, name in sorted(snapshots, reverse=True)]


def check_tree(root):
    if root.is_symlink() or any(p.is_symlink() for p in root.rglob('*')):
        raise ValueError('Save folders cannot contain symbolic links.')


def _has_saves(savedata):
    check_tree(savedata)
    if (savedata / '1/.CUSA36381-import').exists():
        raise ValueError('Recover the interrupted save import first.')
    return any(p.is_file() and p.stat().st_size > 0
               for pattern in ('*/CUSA36381/GLOBALDATA/UCGLOBALDATA.DAT',
                               '*/CUSA36381/SAVEDATA*/UCSAVEFILE.DATA')
               for p in savedata.glob(pattern))


def _stage(source, incoming):
    shutil.copytree(source, incoming, symlinks=True)
    check_tree(incoming)


def _prune(user_dir, keep=KEEP):
    for name in list_backups(user_dir)[keep:]:
        shutil.rmtree(backups_dir(user_dir) / name, ignore_errors=True)


def _copy(user_dir, now):
    savedata = Path(user_dir) / 'savedata'
    if not _has_saves(savedata):
        return None
    root = backups_dir(user_dir)
    root.mkdir(parents=True, exist_ok=True)
    base = (now or datetime.datetime.now()).strftime(STAMP)
    # The retention order must survive clock corrections, including during restore.
    newest = next(iter(list_backups(user_dir)), '')
    n = 1
    if newest[:15] >= base:
        base = newest[:15]
        n = int(newest[16:] or 1) + 1
    target = root / (base if n == 1 else f'{base}-{n}')
    while target.exists() or target.is_symlink():
        n += 1
        target = root / f'{base}-{n}'
    with tempfile.TemporaryDirectory(prefix='.backup-', dir=root) as staging:
        incoming = Path(staging) / 'incoming'
        _stage(savedata, incoming)
        incoming.replace(target)
    return target


def _same_files(a, b):
    check_tree(a)
    check_tree(b)
    files = sorted(p.relative_to(a) for p in a.rglob('*') if p.is_file())
    return files == sorted(p.relative_to(b) for p in b.rglob('*') if p.is_file()) and \
        all(filecmp.cmp(a / f, b / f, shallow=False) for f in files)


def backup(user_dir, now=None, keep=KEEP):
    """Copies savedata; returns the new folder, or None when there is nothing to save or the
    saves equal the newest backup (restarts must not push the older backups out)."""
    newest = list_backups(user_dir)[:1]
    if newest and _same_files(Path(user_dir) / 'savedata', backups_dir(user_dir) / newest[0]):
        return None
    made = _copy(user_dir, now)
    if made:
        _prune(user_dir, keep)
    return made


def restore(user_dir, name, now=None):
    """Replaces savedata with backup `name`; returns the backup of the saves it replaced."""
    if not name or name not in list_backups(user_dir):
        raise ValueError(f'No save backup named {name!r}')
    source = backups_dir(user_dir) / name
    savedata = Path(user_dir) / 'savedata'
    # Pruning waits until the copy is done: the restored backup may be the oldest one.
    if not _has_saves(source):
        raise ValueError('Empty backup. Current saves have been preserved.')
    safety = _copy(user_dir, now)
    staging = Path(tempfile.mkdtemp(prefix='restore-', dir=user_dir))
    previous = staging / 'previous'
    installed = False
    try:
        _stage(source, staging / 'incoming')
        if savedata.exists():
            savedata.rename(previous)
        try:
            (staging / 'incoming').rename(savedata)
            installed = True
        except OSError:
            if previous.exists():
                previous.rename(savedata)
            raise
    finally:
        if installed or not previous.exists():
            shutil.rmtree(staging, ignore_errors=True)
    _prune(user_dir)
    return safety

