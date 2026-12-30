# SPDX-License-Identifier: GPL-2.0-or-later
"""Prepare desktop shaders and manage generated shader and pipeline files."""
import errno
import hashlib
import os
from contextlib import ExitStack, contextmanager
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


_PINNED = (hasattr(os, 'O_NOFOLLOW') and hasattr(os, 'O_DIRECTORY')
           and {os.open, os.stat, os.unlink, os.rmdir} <= os.supports_dir_fd
           and os.listdir in os.supports_fd and os.stat in os.supports_follow_symlinks)
_CHANGED = 'Cache changed. Close the game and review the cache again.'


def _entry(path, kind, parent=None):
    try:
        info = os.stat(path if parent is None else path.name, dir_fd=parent, follow_symlinks=False)
    except FileNotFoundError:
        return None
    if kind(info.st_mode) and not getattr(info, 'st_file_attributes', 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
        return info


def can_clear():
    return _PINNED


def _below(root, path):
    # Keep every component below the first matching ancestor unresolved.
    for ancestor in reversed(path.parents):
        if ancestor.resolve() == root:
            return root / path.relative_to(ancestor)


def _scan(data, user, stack):
    if '..' in data.parts or '..' in user.parts:
        raise ValueError('Unsafe cache path.')
    # A user directory inside data is still below the trust boundary.
    if user.is_relative_to(data):
        relative = user.relative_to(data)
        data = data.resolve()
        user = data / relative
    elif data.is_relative_to(user):
        relative = data.relative_to(user)
        user = user.resolve()
        data = user / relative
    else:
        resolved_data = data.resolve()
        nested_user = _below(resolved_data, user)
        if nested_user is not None:
            data, user = resolved_data, nested_user
        else:
            user = user.resolve()
            data = _below(user, data) or resolved_data
    files, dirs = {}, {}
    listed_dirs = set()

    def directory(path, *, listed=False):
        if path in dirs:
            if _PINNED and listed and path not in listed_dirs:
                old = dirs[path]
                fd = os.open(path.name, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW,
                             dir_fd=dirs[path.parent])
                try:
                    if not os.path.samestat(os.fstat(old), os.fstat(fd)):
                        raise ValueError(_CHANGED)
                except BaseException:
                    os.close(fd)
                    raise
                dirs[path] = fd
                os.close(old)
                listed_dirs.add(path)
            return True
        if '..' in path.parts:
            raise ValueError('Unsafe cache path.')
        if path.parent != path and not directory(path.parent):
            return False
        parent = dirs.get(path.parent)
        info = _entry(path, stat.S_ISDIR, parent)
        if not info:
            return False
        if _PINNED:
            access = os.O_RDONLY if listed else getattr(os, 'O_PATH', os.O_RDONLY)
            fd = os.open(path if parent is None else path.name,
                         access | os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=parent)
            dirs[path] = fd
            stack.callback(lambda: os.close(dirs[path]))
            if listed:
                listed_dirs.add(path)
            if not os.path.samestat(info, os.fstat(fd)):
                raise ValueError(_CHANGED)
        else:
            dirs[path] = None
        return True

    def names(path):
        return os.listdir(path if dirs[path] is None else dirs[path])

    out = data / 'out'
    folders = [(user / 'native_shaders', 'stamp')]
    if directory(out, listed=True):
        folders.extend((out / name, 'ready') for name in names(out) if _GENERATION.fullmatch(name))
    for folder, marker in folders:
        if not directory(folder, listed=True):
            continue
        fd = dirs[folder]
        if marker == 'ready' and not _entry(folder / marker, stat.S_ISREG, fd):
            continue
        for name in names(folder):
            if name == marker or _GENERATED.fullmatch(name):
                path = folder / name
                info = _entry(path, stat.S_ISREG, fd)
                if info:
                    files[path] = _signature(info)
    return files, dirs


def _signature(info):
    return info.st_size, info.st_mtime_ns, info.st_dev, info.st_ino


@contextmanager
def _review():
    try:
        with ExitStack() as stack:
            yield stack
    except OSError as error:
        if (isinstance(error, (FileNotFoundError, NotADirectoryError, IsADirectoryError))
                or error.errno in (errno.ELOOP, errno.ENOTEMPTY, errno.EEXIST)):
            raise ValueError(_CHANGED) from error
        raise


def inventory(data, user):
    """Snapshot managed files only, without following symlinks or Windows junctions."""
    with _review() as stack:
        return _scan(data, user, stack)[0]


def clear(data, user, snapshot):
    if not can_clear():
        raise ValueError('Review only. Safe cache clearing is unavailable on this system.')
    with _review() as stack:
        files, dirs = _scan(data, user, stack)
        if files != snapshot:
            raise ValueError(_CHANGED)
        # Removing a shader breaks complete(). Keep ready for retries until last.
        def order(path):
            return (path.name == 'ready', path.name != 'stamp', path.suffix != '.spv')

        for path in sorted(files, key=order):
            fd = dirs[path.parent]
            info = _entry(path, stat.S_ISREG, fd)
            if not info or _signature(info) != files[path]:
                raise ValueError(_CHANGED)
            os.unlink(path.name, dir_fd=fd)
        for folder in (p.parent for p in files if p.name == 'ready'):
            fd = dirs[folder]
            parent = dirs[folder.parent]
            if os.listdir(fd):
                continue
            current = _entry(folder, stat.S_ISDIR, parent)
            if not current or not os.path.samestat(current, os.fstat(fd)):
                raise ValueError(_CHANGED)
            os.rmdir(folder.name, dir_fd=parent)
