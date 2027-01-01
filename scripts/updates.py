#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Updates of the packaged port from the repository's GitHub releases.

A release is a `vMAJOR.MINOR.PATCH` tag with the Windows ZIP, the Linux AppImage and SHA256SUMS
(.github/workflows/build.yml). The start program (launcher/vw_launcher.py) asks for the newest one
at start, at most every few seconds of network time; nothing is downloaded without the player's
yes, and every download is checked against SHA256SUMS before it replaces anything.

Applying an update:
  Windows: the ZIP is unpacked into data/update/<tag>/ and its program is started with
           --finish-update <install folder> --after <pid>. It stages the program on the target volume,
           backs up replaced entries and reverses completed moves on failure.
  Linux:   a staged AppImage replaces the running image by rename, keeping the old file until
           the new launcher confirms startup. Both platforms retain unresolved backups for recovery.
Builds that are not a release (the rolling "latest" build, a source tree) report their version as
`git describe` gives it; `vX.Y.Z-N-g<hash>` is newer than vX.Y.Z, anything else is older than
every release.
"""
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import subprocess
import time
import ssl
import urllib.request
import zipfile

REPOSITORY = 'hachi23/unicorn_overlord_pc'
RELEASES_URL = f'https://api.github.com/repos/{REPOSITORY}/releases?per_page=30'
ASSETS = {'windows': 'Unicorn-Overlord-PC-windows.zip', 'linux': 'Unicorn-Overlord-x86_64.AppImage'}
SUMS = 'SHA256SUMS'
PROGRAM_FILES_KEPT = ('data',)  # beside the program: never replaced by an update
VERSION = re.compile(r'^v(\d+)\.(\d+)\.(\d+)(?:-(\d+)-g[0-9a-f]+)?(?:-dirty)?$')


def parse_version(text):
    """(major, minor, patch, commits after the tag), or None for a build that is not a release."""
    match = VERSION.match((text or '').strip())
    return tuple(int(part or 0) for part in match.groups()) if match else None


def is_newer(tag, current):
    """Whether release `tag` is newer than the running build's version text."""
    release, running = parse_version(tag), parse_version(current)
    if not release or release[3]:
        return False
    return running is None or release[:3] > running[:3]


def platform_asset():
    return ASSETS['windows' if os.name == 'nt' else 'linux']


def pick_release(releases, current, skipped='', asset=None):
    """The newest release newer than `current` that has the asset and SHA256SUMS:
    {'tag', 'notes', 'url', 'sums_url', 'size'}; None when there is none or it is `skipped`."""
    asset = asset or platform_asset()
    best = None
    for release in releases:
        tag = release.get('tag_name', '')
        if release.get('draft') or not is_newer(tag, current):
            continue
        files = {a.get('name'): a for a in release.get('assets', [])}
        if asset not in files or SUMS not in files:
            continue
        if best is None or parse_version(tag) > parse_version(best['tag']):
            best = {'tag': tag, 'notes': release.get('body') or '', 'url': files[asset]['browser_download_url'],
                    'sums_url': files[SUMS]['browser_download_url'], 'size': files[asset].get('size', 0)}
    if best and best['tag'] == skipped:
        return None
    return best


# A frozen Python's OpenSSL looks for certificates where its build machine kept them; other
# Linux distributions keep them elsewhere.
CA_FILES = ('/etc/ssl/certs/ca-certificates.crt', '/etc/pki/tls/certs/ca-bundle.crt', '/etc/ssl/cert.pem',
            '/etc/ssl/ca-bundle.pem')


def _context():
    context = ssl.create_default_context()
    if os.name != 'nt' and not context.get_ca_certs():
        for path in CA_FILES:
            if os.path.isfile(path):
                context.load_verify_locations(cafile=path)
                break
    return context


def _open(url, timeout):
    return urllib.request.urlopen(_request(url), timeout=timeout, context=_context())  # noqa: S310 (https only)


def _request(url):
    return urllib.request.Request(url, headers={'User-Agent': 'unicorn-overlord-pc-updater',
                                                'Accept': 'application/vnd.github+json'})


def fetch_releases(timeout=4.0):
    with _open(RELEASES_URL, timeout) as response:
        return json.loads(response.read().decode('utf-8'))


def fetch_text(url, timeout=10.0):
    with _open(url, timeout) as response:
        return response.read().decode('utf-8')


def expected_sha256(sums, name):
    """The hash of `name` in a SHA256SUMS text (`<hash>  <name>` lines), or None."""
    for line in sums.splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[1].lstrip('*') == name and re.fullmatch(r'[0-9a-f]{64}', parts[0]):
            return parts[0]
    return None


def download(url, destination, sha256, progress=None, cancelled=lambda: False, timeout=30.0):
    """Downloads to `destination` (through destination.part); True when complete and the SHA-256
    matches. A mismatch or a cancel leaves nothing behind."""
    destination = Path(destination)
    partial = destination.with_name(destination.name + '.part')
    digest = hashlib.sha256()
    done = 0
    try:
        with _open(url, timeout) as response, open(partial, 'wb') as out:
            total = int(response.headers.get('Content-Length') or 0)
            while chunk := response.read(1 << 20):
                if cancelled():
                    raise InterruptedError
                out.write(chunk)
                digest.update(chunk)
                done += len(chunk)
                if progress:
                    progress(done, total)
        if cancelled():
            raise InterruptedError
        if total and done < total:
            raise OSError(f'Incomplete download: {done} of {total} bytes')
        if digest.hexdigest() != sha256:
            raise ValueError(f'the download does not match {SUMS}')
        os.replace(partial, destination)
        return True
    except InterruptedError:
        return False
    finally:
        partial.unlink(missing_ok=True)


def unpack(archive, folder):
    """The release ZIP into `folder`; the program folder inside it (the one with _internal/)."""
    folder = Path(folder)
    if folder.exists():
        shutil.rmtree(folder)
    folder.mkdir(parents=True)
    root = folder.resolve()
    with zipfile.ZipFile(archive) as z:
        for member in z.namelist():  # no entries outside the folder
            if not (folder / member).resolve().is_relative_to(root):
                raise ValueError(f'unsafe path in the update: {member}')
        z.extractall(folder)
    for candidate in [folder, *sorted(p for p in folder.iterdir() if p.is_dir())]:
        if (candidate / '_internal').is_dir():
            return candidate
    raise ValueError('the update has no program folder')


class RecoveryRequired(OSError):
    """An update workspace must be inspected before another installation."""


class StartupPending(RecoveryRequired):
    """The replacement may still be running. Never reverse its installed files."""

    def __init__(self, process, work):
        super().__init__(f'Launcher startup unconfirmed. Backup retained at {work}')
        self.process = process


def launch_checked(command, work, *, cwd=None, timeout=30):
    """Keep the transaction open through launcher initialization, never through gameplay."""
    marker = work.resolve() / ('ready-' + secrets.token_hex(16))
    env = dict(os.environ, PYINSTALLER_RESET_ENVIRONMENT='1', VW_UPDATE_READY=str(marker))
    child = subprocess.Popen([*command, '--skip-update-check'], cwd=cwd, env=env)
    try:
        deadline = time.monotonic() + timeout
        while True:
            # Read the marker after polling so a quick acknowledged exit also commits.
            status = child.poll()
            try:
                marker.stat()
            except FileNotFoundError:
                pass
            else:
                return child
            if status is not None:
                break
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise StartupPending(child, work)
            time.sleep(min(.1, remaining))
    except StartupPending:
        raise
    except Exception as error:
        raise StartupPending(child, work) from error
    raise OSError(f'Replacement launcher exited before startup (code {status})')


def _cleanup_path(work):
    return work.with_name(work.name + '.committed')


def _linked(path):
    return path.is_symlink() or (hasattr(path, 'is_junction') and path.is_junction())


def _sync_directory(path):
    if os.name == 'posix':
        fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)


def _has_commit_marker(directory):
    marker = directory / 'COMMITTED'
    return not _linked(marker) and marker.is_file() and marker.read_bytes() == b'confirmed'


def _remove_committed(cleanup):
    """Delete retired update contents while keeping COMMITTED until everything else is gone."""
    if not cleanup.is_dir():
        return False
    entries = list(cleanup.iterdir())
    if entries and not _has_commit_marker(cleanup):
        return False
    marker = cleanup / 'COMMITTED'
    for entry in entries:
        if entry == marker:
            continue
        if _linked(entry) or not entry.is_dir():
            entry.unlink()
        else:
            shutil.rmtree(entry)
    marker.unlink(missing_ok=True)
    cleanup.rmdir()
    return True


def workspace_available(work, *, data=None):
    """A missing plan proves nothing. Only marked or retired work may be deleted."""
    cleanup = _cleanup_path(work)
    for path in (work, cleanup):
        if _linked(path):
            return False
        if data is not None and Path(data).resolve().is_relative_to(path.resolve()):
            return False
    try:
        if os.path.lexists(cleanup) and not _remove_committed(cleanup):
            return False
        if os.path.lexists(work):
            if not _has_commit_marker(work):
                return False
            # Keep the completion evidence even if deletion stops halfway.
            work.rename(cleanup)
            _sync_directory(work.parent)
            if not _remove_committed(cleanup):
                return False
    except OSError:
        return False
    return True


def _commit(work, process):
    # If Windows locks the directory, a later launch can retry its rename.
    try:
        with (work / 'COMMITTED').open('xb') as marker:
            marker.write(b'confirmed')
            marker.flush()
            os.fsync(marker.fileno())
        _sync_directory(work)
    except OSError as error:
        if process is not None:
            raise StartupPending(process, work) from error
        raise RecoveryRequired(f'Could not record update completion at {work}') from error
    workspace_available(work)


def install(new, target, *, data=None, launch=None):
    """Stage a Windows update on the target volume before moving installed files."""
    new, target = Path(new), Path(target)
    work = target / '.update-old'
    stage, backup = work / 'staged', work / 'original'
    names = sorted(p.name for p in new.iterdir() if p.name.casefold() not in PROGRAM_FILES_KEPT)
    protected = {(target / 'data').resolve()}
    if data is not None:
        protected.add(Path(data).resolve())
    if {work.name, _cleanup_path(work).name} & {name.casefold() for name in names}:
        raise ValueError('Update contains a reserved directory')
    for path in [work, _cleanup_path(work), *(target / name for name in names)]:
        if _linked(path):
            raise ValueError(f'Cannot update linked path: {path}')
        resolved = path.resolve()
        if any(folder.is_relative_to(resolved) or resolved.is_relative_to(folder) for folder in protected):
            raise ValueError(f'Update overlaps user data: {path}')
    if not workspace_available(work):
        raise RecoveryRequired(f'Previous update files remain at {work}')
    try:
        work.mkdir()
    except FileExistsError as error:
        raise RecoveryRequired(f'Previous update files remain at {work}') from error
    moves = []
    try:
        stage.mkdir()
        backup.mkdir()
        for name in names:
            source = new / name
            if source.is_dir():
                shutil.copytree(source, stage / name)
            else:
                shutil.copy2(source, stage / name)
        originals = [name for name in names if os.path.lexists(target / name)]
        (work / 'plan.json').write_text(json.dumps({'incoming': names, 'originals': originals}), encoding='utf-8')
        for source, dest, entries in ((target, backup, originals), (stage, target, names)):
            for name in entries:
                os.rename(source / name, dest / name)
                moves.append((dest / name, source / name))
        process = launch() if launch else None
    except StartupPending:
        raise
    except Exception as error:
        failures = []
        for source, dest in reversed(moves):
            try:
                if os.path.lexists(dest):
                    raise FileExistsError(dest)
                os.rename(source, dest)
            except OSError as failure:
                failures.append(str(failure))
        if failures:
            raise RecoveryRequired(f'{error}. Recovery incomplete at {work}: {failures[0]}') from error
        shutil.rmtree(work, ignore_errors=True)
        raise
    _commit(work, process)


def appimage_workspace(appimage):
    image = Path(appimage).resolve()
    return image.with_name(f'.{image.name}.update-old')


def replace_appimage(new, appimage, *, launch=None):
    """Keep the old image until the launch callback confirms startup."""
    image = Path(appimage).resolve(strict=True)
    work = appimage_workspace(image)
    staged, backup = work / 'incoming', work / 'original'
    if not workspace_available(work):
        raise RecoveryRequired(f'Previous update files remain at {work}')
    try:
        work.mkdir(mode=0o700)
    except FileExistsError as error:
        raise RecoveryRequired(f'Previous update files remain at {work}') from error
    try:
        shutil.copyfile(new, staged)
        staged.chmod(0o755)
        try:
            os.link(image, backup)
        except OSError:
            shutil.copy2(image, backup)
        os.replace(staged, image)
        try:
            process = launch() if launch else None
        except StartupPending:
            raise
        except Exception as error:
            try:
                os.replace(backup, image)
            except OSError as failure:
                raise RecoveryRequired(f'{error}. Restore {backup} to {image}: {failure}') from error
            raise
    except RecoveryRequired:
        raise
    except Exception:
        shutil.rmtree(work, ignore_errors=True)
        raise
    _commit(work, process)
    return process


def setting_enabled(vw_ini):
    """check_updates= in vw.ini (default on); VW_UPDATES=0 turns the check off."""
    from graphics_options import read_ini
    return os.environ.get('VW_UPDATES') != '0' and read_ini(vw_ini).get('check_updates') != '0'
