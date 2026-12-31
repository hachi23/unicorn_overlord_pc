# SPDX-License-Identifier: GPL-2.0-or-later
"""Resume a dump copy and publish it by same-volume directory renames."""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import shutil
import stat

from patches import game_title_id


def dump_files(folder):
    """The dump's top-level entries: {case-folded name: (path, name to install it as)}. The game
    opens its archives by the names in its profile (game_profiles.py, 'archives'), and the
    official packages spell them so. A fan repack may not (the English patch V2 ships
    UnicornPatch.cpk and Unicorn_TW.cpk): copied over the base on a case-sensitive drive, both
    spellings stay, and the game would open the base's. Then the other spelling, the later
    package's file, wins (#58). Either way the archive is installed under the game's spelling."""
    from game_profiles import profile
    folder = Path(folder)
    spelling = {name.casefold(): name for name in profile(game_title_id(folder)).get('archives', ())}
    entries = {}
    for entry in sorted(folder.iterdir(), key=lambda e: e.name):
        key = entry.name.casefold()
        if key in entries and entry.name == spelling.get(key):
            continue
        entries[key] = (entry, spelling.get(key, entry.name))
    return entries


def install_plan(source):
    """(path in the dump, path to install it as, size) of every file of the dump, largest last
    (dump_files picks between names that differ only in case)."""
    source = Path(source)
    files = []
    for top, name in dump_files(source).values():
        for path in ([top] if top.is_file() else sorted(top.rglob('*'))):
            if path.is_file():
                relative = path.relative_to(source)
                files.append((relative, Path(name, *relative.parts[1:]), path.stat().st_size))
    return sorted(files, key=lambda item: item[2])


def _linked(path):
    if path.is_symlink() or (hasattr(path, 'is_junction') and path.is_junction()):
        return True
    if os.name == 'nt':
        try:
            return bool(os.lstat(path).st_file_attributes & getattr(stat, 'FILE_ATTRIBUTE_REPARSE_POINT', 0))
        except OSError:
            return False
    return False


@contextmanager
def _install_lock(target):
    target = Path(target)
    target.parent.mkdir(parents=True, exist_ok=True)
    lock_path = target.with_name(target.name + '.install.lock')
    if _linked(lock_path):
        raise OSError(f'Linked installation lock: {lock_path}')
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
        raise OSError(f'Another installation is already in progress for {target}') from error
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


def _directory(path):
    if _linked(path):
        raise OSError(f'Linked installation path: {path}')
    if not os.path.lexists(path):
        return False
    if not path.is_dir():
        raise NotADirectoryError(path)
    return True


def _cleanup(work):
    # Keep the manifest until cleanup finishes, even if Windows locks an old file.
    try:
        if _directory(work / 'previous'):
            shutil.rmtree(work / 'previous')
        (work / 'manifest.json').unlink(missing_ok=True)
        work.rmdir()
    except OSError:
        pass


def _recover_unlocked(target):
    """The second rename commits. Before it, always put the previous game back."""
    target = Path(target)
    work = target.with_name(target.name + '.install')
    if not _directory(work):
        return
    previous = work / 'previous'
    if not _directory(previous):
        return
    if not _directory(target):
        previous.rename(target)
        return
    record = work / 'manifest.json'
    if _directory(work / 'game.partial') or _linked(record) or not record.is_file():
        raise OSError(f'Ambiguous installation. Keep both folders and inspect {work}')
    try:
        _, entries = json.loads(record.read_bytes())
        if not entries or any((target / name).stat().st_size != size for _, name, size, *_ in entries):
            raise ValueError
    except (ValueError, TypeError, OSError) as error:
        raise OSError(f'Cannot verify the replacement. Backup retained at {previous}') from error
    _cleanup(work)


def recover(target):
    """The second rename commits. Before it, always put the previous game back."""
    with _install_lock(target):
        _recover_unlocked(target)


def _manifest(source, plan):
    entries = []
    for relative, installed, size in plan:
        info = (source / relative).stat()
        entries.append([str(relative), str(installed), size, info.st_dev, info.st_ino, info.st_mtime_ns])
    return json.dumps([str(source.resolve()), entries])


class _Cancelled(Exception):
    pass


def _matches(src, dest, size, cancelled):
    if _linked(dest) or not dest.is_file() or dest.stat().st_size != size:
        return False
    if src.samefile(dest):
        return True
    with src.open('rb') as original, dest.open('rb') as copy:
        while chunk := original.read(8 << 20):
            if cancelled():
                raise _Cancelled
            if chunk != copy.read(len(chunk)):
                return False
        return not copy.read(1)


def _prepare(work, partial, manifest):
    work.mkdir(parents=True, exist_ok=True)
    record = work / 'manifest.json'
    if _linked(record):
        raise OSError(f'Linked installation manifest: {record}')
    if _directory(partial):
        if not record.is_file() or record.read_bytes() != manifest.encode('utf-8'):
            shutil.rmtree(partial)
        else:
            for path in partial.rglob('*'):
                if _linked(path):
                    raise OSError(f'Linked staging path: {path}')
    if not partial.exists():
        record.unlink(missing_ok=True)
        with record.open('x', encoding='utf-8') as stream:
            stream.write(manifest)
            stream.flush()
            os.fsync(stream.fileno())
        partial.mkdir()


def _promote(partial, target):
    previous = partial.parent / 'previous'
    if _directory(target):
        target.rename(previous)
    try:
        partial.rename(target)
    except OSError:
        if previous.exists() and not os.path.lexists(target):
            previous.rename(target)
        raise
    # A locked old file can wait until the next launch.
    _cleanup(partial.parent)


def _stage_file(src, dest, size, cancelled, progress):
    dest.parent.mkdir(parents=True, exist_ok=True)
    if _matches(src, dest, size, cancelled):
        return src.samefile(dest)
    dest.unlink(missing_ok=True)
    try:
        os.link(src.resolve(strict=True), dest)
        return True
    except OSError:
        pass
    copied = 0
    with src.open('rb') as reader, dest.open('xb') as writer:
        while chunk := reader.read(8 << 20):
            if cancelled():
                raise _Cancelled
            writer.write(chunk)
            copied += len(chunk)
            progress(copied)
    return False


def install_files(source, target, progress=None, cancelled=lambda: False, *, validate=None):
    """Verify the staged dump before swapping it in. Return False on cancellation."""
    source, target = Path(source), Path(target)
    work = target.with_name(target.name + '.install')
    partial = work / 'game.partial'
    dump = source.resolve(strict=True)
    for path in (target.resolve(), work.resolve()):
        if dump.is_relative_to(path) or path.is_relative_to(dump):
            raise OSError(f'Dump overlaps installation: {path}')
    with _install_lock(target):
        _recover_unlocked(target)
        if _directory(work / 'previous'):
            raise OSError(f'Previous installation still in use: {work}')
        plan = install_plan(source)
        if not any(dest == Path('eboot.bin') for _, dest, _ in plan):
            raise OSError('Missing eboot.bin in game dump')
        manifest = _manifest(source, plan)
        _prepare(work, partial, manifest)
        total = sum(size for _, _, size in plan) or 1
        done, linked = 0, True

        def copying(copied):
            if progress:
                progress(done + copied, total, False)

        try:
            for relative, installed, size in plan:
                if cancelled():
                    return False
                if not _stage_file(source / relative, partial / installed, size, cancelled, copying):
                    linked = False
                done += size
                if progress:
                    progress(done, total, linked)
            if cancelled():
                return False
            expected = {dest for _, dest, _ in plan}
            actual = {p.relative_to(partial) for p in partial.rglob('*') if p.is_file()}
            if actual != expected or not all(_matches(source / src, partial / dest, size, cancelled)
                                             for src, dest, size in plan):
                raise OSError('Staged game does not match the selected dump')
        except _Cancelled:
            return False
        if manifest != _manifest(source, install_plan(source)):
            raise OSError('Game dump changed during installation')
        if validate:
            ok, message = validate(partial)
            if not ok:
                raise OSError(message)
        if cancelled():
            return False
        _promote(partial, target)
        return True
