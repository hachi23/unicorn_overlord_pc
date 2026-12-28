# SPDX-License-Identifier: GPL-2.0-or-later
"""Prepare desktop shaders and manage generated shader and pipeline files."""
import hashlib
import re
import shutil
import stat
import tempfile
from pathlib import Path


def complete(folder):
    files = {p.name: p for p in folder.glob('*.spv')}
    return (len(files) == 1728 and {'546af9ea.spv', 'e041714c.spv'} <= files.keys()
            and all(p.is_file() and p.stat().st_size >= 20 for p in files.values()))


def prepare(helper, game, out, convert):
    from patches import SUPPORTED_EBOOTS
    eboot = game / 'eboot.bin'
    digest = hashlib.sha256(eboot.read_bytes()).hexdigest()
    base, _, retail = SUPPORTED_EBOOTS['CUSA36381']
    if digest not in (base, retail):
        return None
    key = digest[:16] + '-' + hashlib.sha256(helper.read_bytes()).hexdigest()[:16]
    # Each generation publishes its own marker last, even on concurrent launches.
    prefix = 'shaders-' + key + '-'
    for folder in out.glob(prefix + '*'):
        if (folder / 'ready').is_file() and complete(folder):
            return folder
    folder = Path(tempfile.mkdtemp(prefix=prefix, dir=out))
    try:
        if convert([str(helper), str(eboot), str(folder)]) or not complete(folder):
            raise OSError('incomplete shader conversion')
        (folder / 'ready').touch()
        return folder
    except Exception:
        shutil.rmtree(folder, ignore_errors=True)
        raise


_GENERATION = re.compile(r'shaders-[0-9a-f]{16}-[0-9a-f]{16}-[a-z0-9_]{8}')
_GENERATED = re.compile(
    r'[0-9a-f]{8}\.spv|pipelines\.(?:bin|txt)|'
    r'pipelines-v1-(?:[0-9a-f]{8}-){3}[0-9a-f]{32}-c[0-9]+-b[01]\.bin'
)


def _entry(path, kind):
    try:
        info = path.lstat()
    except FileNotFoundError:
        return None
    if kind(info.st_mode) and not getattr(info, 'st_file_attributes', 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
        return info


def inventory(data, user):
    """Snapshot managed files only, without following symlinks or Windows junctions."""
    files = {}
    out = data / 'out'
    folders = [(user / 'native_shaders', 'stamp')] if _entry(user, stat.S_ISDIR) else []
    if _entry(out, stat.S_ISDIR):
        folders.extend((p, 'ready') for p in out.iterdir() if _GENERATION.fullmatch(p.name))
    for folder, marker in folders:
        if not _entry(folder, stat.S_ISDIR):
            continue
        if marker == 'ready' and not _entry(folder / marker, stat.S_ISREG):
            continue
        for path in folder.iterdir():
            if path.name == marker or _GENERATED.fullmatch(path.name):
                info = _entry(path, stat.S_ISREG)
                if info:
                    files[path] = (info.st_size, info.st_mtime_ns, info.st_dev, info.st_ino)
    return files


def clear(data, user, snapshot):
    files = inventory(data, user)
    if files != snapshot:
        raise ValueError('Cache changed. Close the game and review the cache again.')
    # Invalidate the generation before removing shaders, even if interrupted.
    for path in sorted(files, key=lambda p: p.name not in ('ready', 'stamp')):
        path.unlink()
    for folder in {path.parent for path in files}:
        if folder.parent == data / 'out' and not any(folder.iterdir()):
            folder.rmdir()
