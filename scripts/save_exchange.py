# SPDX-License-Identifier: GPL-2.0-or-later
"""Closed-game save exchange v1. The caller must serialize operations and game launches.

export_snapshot(user_dir, exchange_dir, *, device, label='') -> published Path
inspect_snapshot(snapshot) -> validated manifest dict (no writes)
import_snapshot(user_dir, snapshot, *, overwrite=False) -> validated manifest dict

Pass the selected .uosnap path directly. On ConflictError ask before retrying with
overwrite=True. Other ValueError/OSError failures must not be auto-retried.
Each successful export/import sets a local base for that exchange directory.
Without a base, different nonempty local saves require confirmation. No merging.
Wire format: 4-byte big-endian JSON byte count, UTF-8 manifest, then raw files
in manifest order, relative to savedata. Hashes detect damage, not authorship.
"""
import datetime
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import shutil
import tempfile
import uuid

if __package__:
    from . import save_backup, save_transaction
else:
    import save_backup
    import save_transaction

MAX_HEADER = 1024 * 1024
MAX_FILE = 32 * 1024 * 1024
MAX_TOTAL = 1024 * 1024 * 1024
MAX_FILES = 4096


class ConflictError(ValueError):
    """Local files differ from both the incoming snapshot and the exchange base."""


def _safe(path):
    path = Path(path).absolute()
    if '..' in path.parts or any(save_backup.is_link(p) for p in (path, *path.parents)):
        raise ValueError('Unsafe exchange path')
    return path.resolve()


def _paths(user_dir, exchange_dir):
    user, folder = _safe(user_dir), _safe(exchange_dir)
    if user.is_relative_to(folder) or folder.is_relative_to(user):
        raise ValueError('Exchange and user directories overlap')
    for name in ('savedata', 'savedata_backups'):
        _safe(user / name)
    key = hashlib.sha256(str(folder).encode()).hexdigest()
    return user, folder, _safe(user / ('.exchange-' + key))


def _name(name):
    if not isinstance(name, str) or len(name) > 512:
        raise ValueError('Invalid save path')
    for part in name.split('/'):
        folded = part.casefold()
        if (not re.fullmatch(r'[a-zA-Z0-9_. -]{1,128}', part) or part.endswith(('.', ' '))
                or folded == '.cusa36381-import' or folded.startswith('.exchange-import-')
                or re.fullmatch(r'CON|PRN|AUX|NUL|COM[0-9]|LPT[0-9]', part.split('.')[0], re.I)):
            raise ValueError('Unsafe save path')
    return name


def _progress(name, data):
    if re.fullmatch(r'[^/]+/CUSA36381/GLOBALDATA/UCGLOBALDATA.DAT', name) and data:
        # Desktop UCSG stores the shared progression block separately from slot records.
        block = data[16:0x1010] if data[4:8] == b'UCSG' and len(data) >= 0x1010 else data
        return hashlib.sha256(block).hexdigest()


def _metadata(device, label, timestamp, files, progress):
    if not all(isinstance(x, str) and len(x) <= 128 for x in (device, label)) or not device.strip():
        raise ValueError('Invalid device or label')
    if not isinstance(timestamp, str) or datetime.datetime.fromisoformat(timestamp).tzinfo is None:
        raise ValueError('Invalid timestamp')
    slots = [f['path'].rsplit('/', 1)[0] for f in files
             if f['size'] and re.fullmatch(r'[^/]+/CUSA36381/SAVEDATA[0-9]+/UCSAVEFILE.DATA', f['path'])]
    if not slots and not progress:
        raise ValueError('No game saves')
    return dict(version=1, device=device, label=label, timestamp=timestamp, files=files,
                slots=slots, global_progress_hash=(next(iter(progress.values())) if len(progress) == 1
                                      else _digest(progress) if progress else None))


def _digest(files):
    return hashlib.sha256(json.dumps(files, sort_keys=True).encode()).hexdigest()


def _read(stream, size):
    data = stream.read(size)
    if len(data) != size:
        raise ValueError('Incomplete snapshot')
    return data


def _inventory(root, progress=None):
    files = []
    total = 0
    if root.exists() and not root.is_dir():
        raise ValueError('Invalid savedata directory')
    def visit(directory):
        nonlocal total
        for path in sorted(directory.iterdir()):
            name = _name(path.relative_to(root).as_posix())
            if save_backup.is_link(path):
                raise ValueError('Linked save')
            if path.is_dir():
                visit(path)
                continue
            if not path.is_file():
                raise ValueError('Invalid save file')
            size = path.stat().st_size
            total += size
            if len(files) >= MAX_FILES or size > MAX_FILE or total > MAX_TOTAL:
                raise ValueError('Save limits exceeded')
            with path.open('rb') as stream:
                data = _read(stream, size)
                digest = hashlib.sha256(data).hexdigest()
                if progress is not None and (value := _progress(name, data)):
                    progress[name] = value
            files.append(dict(path=name, size=size, sha256=digest))
    if root.exists():
        visit(root)
    return sorted(files, key=lambda f: f['path'])


def _validate(files):
    if not isinstance(files, list) or len(files) > MAX_FILES:
        raise ValueError('Invalid inventory')
    total = 0
    seen = set()
    dirs = {}
    last = ''
    for entry in files:
        if not isinstance(entry, dict) or set(entry) != {'path', 'size', 'sha256'}:
            raise ValueError('Invalid file record')
        name = _name(entry['path'])
        size = entry['size']
        parents = [p.as_posix() for p in PurePosixPath(name).parents
                   if p != PurePosixPath('.')]
        if (name <= last or name.lower() in seen or name.lower() in dirs
                or any(p.lower() in seen for p in parents)
                or any(dirs.get(p.lower(), p) != p for p in parents)
                or type(size) is not int or not 0 <= size <= MAX_FILE):
            raise ValueError('Invalid save inventory')
        last = name
        seen.add(name.lower())
        for p in parents:
            dirs[p.lower()] = p
        total += size
    if total > MAX_TOTAL:
        raise ValueError('Snapshot too large')


def _unique(pairs):
    result = dict(pairs)
    if len(result) != len(pairs):
        raise ValueError('Duplicate manifest field')
    return result


def _load(snapshot, destination=None):
    path = _safe(snapshot)
    if not path.is_file():
        raise ValueError('Expected snapshot file')
    with path.open('rb') as stream:
        size = int.from_bytes(_read(stream, 4), 'big')
        if size > MAX_HEADER:
            raise ValueError('Oversized manifest')
        manifest = json.loads(_read(stream, size).decode(), object_pairs_hook=_unique)
        if not isinstance(manifest, dict) or type(manifest.get('version')) is not int:
            raise ValueError('Invalid manifest')
        files = manifest.get('files')
        _validate(files)
        progress = {}
        for entry in files:
            data = _read(stream, entry['size'])
            if hashlib.sha256(data).hexdigest() != entry['sha256']:
                raise ValueError('Checksum mismatch')
            if value := _progress(entry['path'], data):
                progress[entry['path']] = value
            if destination:
                target = destination / entry['path']
                target.parent.mkdir(parents=True, exist_ok=True)
                with target.open('xb') as output:
                    output.write(data)
        if manifest != _metadata(manifest.get('device'), manifest.get('label'),
                                 manifest.get('timestamp'), files, progress):
            raise ValueError('Inconsistent manifest')
        if stream.read(1):
            raise ValueError('Trailing snapshot data')
    return manifest


def inspect_snapshot(snapshot):
    return _load(snapshot)


def manifest_digest(manifest):
    return _digest(manifest['files'])


TX_MARKER = '.transaction'
TX_TOKEN = b'uosnap-import-v1'


def _recover_unlocked(user):
    """Recover interrupted .exchange-import-* snapshot transactions."""
    user = Path(user)
    if not user.is_dir():
        return False
    root = user / 'savedata'
    works = sorted(p for p in user.iterdir() if p.name.casefold().startswith('.exchange-import-'))
    if not works:
        return False
    try:
        if save_backup.is_link(root):
            raise save_transaction.RecoveryError('Unsafe savedata path.')
        with_previous = []
        for work in works:
            if save_backup.is_link(work) or not work.is_dir():
                raise save_transaction.RecoveryError(f'Unsafe snapshot transaction path: {work}')
            marker = work / TX_MARKER
            if save_backup.is_link(marker) or not marker.is_file() or marker.read_bytes() != TX_TOKEN:
                raise save_transaction.RecoveryError(f'Unrecognized snapshot directory {work}. Preserving all files.')
            previous, incoming, base = work / 'previous', work / 'incoming', work / 'base'
            for child in work.iterdir():
                if child not in (marker, previous, incoming, base) or save_backup.is_link(child):
                    raise save_transaction.RecoveryError(f'Unknown snapshot transaction contents in {work}')
            if previous.exists():
                if not previous.is_dir():
                    raise save_transaction.RecoveryError(f'Invalid previous directory in {work}')
                with_previous.append(work)
        if len(with_previous) > 1:
            raise save_transaction.RecoveryError('Multiple interrupted snapshot imports found. Preserving all files.')
        if with_previous:
            work = with_previous[0]
            previous, incoming = work / 'previous', work / 'incoming'
            if root.exists():
                if not root.is_dir() or incoming.exists():
                    raise save_transaction.RecoveryError(f'Ambiguous snapshot import state in {work}. Preserving all files.')
            else:
                save_backup.check_tree(previous)
                previous.rename(root)
        for work in works:
            shutil.rmtree(work)
        return True
    except save_transaction.RecoveryError:
        raise
    except (OSError, ValueError) as error:
        raise save_transaction.RecoveryError(f'Keep the game closed. Could not recover snapshot import: {error}') from error


def recover(user_dir):
    """Recover interrupted snapshot imports before launching or modifying saves."""
    user = Path(user_dir)
    if not user.is_dir():
        return False
    try:
        if not any(p.name.casefold().startswith('.exchange-import-') for p in user.iterdir()):
            return False
    except OSError as error:
        raise save_transaction.RecoveryError(f'Keep the game closed. Could not inspect {user}: {error}') from error
    with save_transaction.user_lock(user):
        return _recover_unlocked(user)


def export_snapshot(user_dir, exchange_dir, *, device, label=''):
    user, folder, base = _paths(user_dir, exchange_dir)
    with save_transaction.user_lock(user):
        _recover_unlocked(user)
        save_transaction._recover_unlocked(user)
        root = user / 'savedata'
        progress = {}
        files = _inventory(root, progress)
        _validate(files)
        now = datetime.datetime.now(datetime.timezone.utc)
        header = json.dumps(_metadata(device, label, now.isoformat(), files, progress)).encode()
        if len(header) > MAX_HEADER:
            raise ValueError('Oversized manifest')
        folder.mkdir(parents=True, exist_ok=True)
        target = folder / (now.strftime('%Y%m%dT%H%M%SZ-') + uuid.uuid4().hex + '.uosnap')
        with tempfile.TemporaryDirectory(dir=folder, prefix='.publish-') as tmp:
            partial = Path(tmp) / 'partial'
            with partial.open('xb') as output:
                output.write(len(header).to_bytes(4, 'big'))
                output.write(header)
                for entry in files:
                    with (root / entry['path']).open('rb') as source:
                        data = _read(source, entry['size'])
                        if source.read(1) or hashlib.sha256(data).hexdigest() != entry['sha256']:
                            raise ValueError('Save changed during export')
                        output.write(data)
            if target.exists() or save_backup.is_link(target):
                raise ValueError('Snapshot already exists')
            partial.replace(target)
        with tempfile.TemporaryDirectory(dir=user) as tmp:
            marker = Path(tmp) / 'base'
            marker.write_text(_digest(files))
            marker.replace(base)
        return target


def import_snapshot(user_dir, snapshot, *, overwrite=False, expected_digest=None):
    snapshot = _safe(snapshot)
    user, _, base = _paths(user_dir, snapshot.parent)
    user.mkdir(parents=True, exist_ok=True)
    with save_transaction.user_lock(user):
        _recover_unlocked(user)
        save_transaction._recover_unlocked(user)
        root = user / 'savedata'
        work = Path(tempfile.mkdtemp(dir=user, prefix='.exchange-import-'))
        (work / TX_MARKER).write_bytes(TX_TOKEN)
        previous = work / 'previous'
        committed = False
        try:
            incoming = work / 'incoming'
            incoming.mkdir()
            manifest = _load(snapshot, incoming)
            digest = _digest(manifest['files'])
            if expected_digest is not None and digest != expected_digest:
                raise ValueError('Snapshot changed after inspection')
            if _inventory(incoming) != manifest['files']:
                raise ValueError('Staged snapshot inventory mismatch')
            local = _inventory(root)
            if (local or base.exists()) and local != manifest['files'] and overwrite is not True:
                if not base.is_file() or base.stat().st_size != 64 or base.read_bytes() != _digest(local).encode():
                    raise ConflictError('Confirm replacement of diverged local saves')
            marker = work / 'base'
            marker.write_text(digest)
            if save_backup._has_any_files(root):
                safety = save_backup.backup(user, require_game_saves=False)
                if safety is None:
                    names = save_backup.list_backups(user)
                    safety = save_backup.backups_dir(user) / names[0] if names else None
                if not safety or _inventory(safety) != local or _inventory(root) != local:
                    raise ValueError('Could not verify safety backup')
            if root.exists():
                root.rename(previous)
            try:
                incoming.rename(root)
                marker.replace(base)
                committed = True
            except BaseException:
                if root.exists():
                    root.rename(incoming)
                if previous.exists():
                    previous.rename(root)
                raise
            return manifest
        finally:
            if committed or not previous.exists():
                shutil.rmtree(work, ignore_errors=True)
