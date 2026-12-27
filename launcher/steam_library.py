# SPDX-License-Identifier: GPL-2.0-or-later
"""Linux Steam library integration. Preserve existing shortcut records byte for byte."""

import os
import shlex
import shutil
import struct
import subprocess
import tempfile
import time
import zlib
from pathlib import Path

SLOTS = {'cover': 'p', 'wide': '', 'hero': '_hero', 'logo': '_logo', 'icon': '_icon'}


def accounts():
    home = Path.home()
    roots = [
        home / root
        for root in ('.steam/steam', '.local/share/Steam', '.var/app/com.valvesoftware.Steam/.local/share/Steam')
    ]
    return sorted(
        {
            p.resolve()
            for root in roots
            for p in root.glob('userdata/*/config')
            if p.parent.name.isdigit() and p.parent.name != '0' and p.is_dir()
        }
    )


def shortcuts(raw):
    """Read binary KeyValues, keeping the insertion offset before the root terminator."""
    if not raw.startswith(b'\0shortcuts\0'):
        raise ValueError('Unexpected Steam shortcut format. No changes made.')
    pos = len(b'\0shortcuts\0')

    def string():
        nonlocal pos
        end = raw.index(b'\0', pos)
        value = raw[pos:end].decode('utf-8', 'surrogateescape')
        pos = end + 1
        return value

    def read(depth):
        nonlocal pos
        entries = {}
        while pos < len(raw) and depth < 10:
            kind = raw[pos]
            pos += 1
            if kind == 8:
                return entries
            key = string().lower()
            if key in entries:
                raise ValueError('Duplicate Steam shortcut field.')
            if kind == 0:
                value = read(depth + 1)
            elif kind == 1:
                value = string()
            elif kind == 2 and pos + 4 <= len(raw):
                value = int.from_bytes(raw[pos : pos + 4], 'little')
                pos += 4
            else:
                raise ValueError('Unsupported Steam shortcut field. No changes made.')
            entries[key] = value
        raise ValueError('Incomplete Steam shortcut file.')

    records = read(0)
    if raw[pos:].strip(b'\x08') or any(not k.isdecimal() or not isinstance(v, dict) for k, v in records.items()):
        raise ValueError('Unexpected Steam shortcut data.')
    return records, pos - 1


def shortcut(raw, title, command, icon):
    records, offset = shortcuts(raw)
    exe = '"' + str(command[0]) + '"'
    args = shlex.join([str(x) for x in command[1:]])
    for record in records.values():
        if (
            record.get('exe', '').strip('"') == str(command[0])
            and (not args or record.get('launchoptions', '') == args)
            and record.get('appid')
        ):
            return record['appid'], raw
    appid = zlib.crc32((exe + title).encode()) | 0x80000000
    if any(r.get('appid') == appid or r.get('appname') == title for r in records.values()):
        raise ValueError('A different shortcut already uses this name. Check its target in Steam.')
    fields = {
        'appid': appid,
        'AppName': title,
        'Exe': exe,
        'StartDir': '"' + str(Path(command[0]).parent) + '"',
        'icon': str(icon),
        'ShortcutPath': '',
        'LaunchOptions': args,
        'IsHidden': 0,
        'AllowDesktopConfig': 1,
        'AllowOverlay': 1,
        'OpenVR': 0,
        'Devkit': 0,
        'DevkitGameID': '',
        'DevkitOverrideAppID': 0,
        'LastPlayTime': 0,
        'FlatpakAppID': '',
        'sortas': '',
    }

    def cstr(s):
        return s.encode('utf-8') + b'\0'

    record = b'\0' + cstr(str(max(map(int, records), default=-1) + 1))
    for key, value in fields.items():
        if isinstance(value, int):
            record += b'\x02' + cstr(key) + struct.pack('<I', value)
        else:
            record += b'\x01' + cstr(key) + cstr(value)
    record += b'\0tags\0\x08\x08'
    return appid, raw[:offset] + record + raw[offset:]


def atomic_write(path, content):
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as temp:
        tmp = Path(temp.name)
        try:
            temp.write(content)
            temp.flush()
            os.fsync(temp.fileno())
            os.replace(tmp, path)
        finally:
            tmp.unlink(missing_ok=True)


def running():
    for comm in Path('/proc').glob('[0-9]*/comm'):
        try:
            if comm.owner() == Path.home().owner() and comm.read_text().strip() == 'steam':
                return True
        except (OSError, KeyError):
            continue
    return False


def artwork(game, custom):
    """Render library layouts locally. No game imagery travels in the Linux package."""
    import base64

    assets = Path(game) / 'sce_sys'
    icon, scene, world = [assets / name for name in ('icon0.png', 'pic1.png', 'pic0.png')]
    files = {
        slot: path.read_bytes()
        for slot, path in [('icon', icon), ('wide', scene), ('hero', world), ('cover', icon)]
        if path.is_file()
    }
    converter = shutil.which('rsvg-convert')
    if converter:

        def layout(w, h, layers):
            svg = f'<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="{w}" height="{h}">{layers}</svg>'
            return subprocess.run(
                [converter], input=svg.encode(), capture_output=True, check=True, timeout=15
            ).stdout

        def art(key, w, h, y=0, fit='slice'):
            if key not in files:
                return ''
            uri = base64.b64encode(files[key]).decode()
            return f'<image x="0" y="{y}" width="{w}" height="{h}" preserveAspectRatio="xMidYMid {fit}" xlink:href="data:image/png;base64,{uri}"/>'

        lettering = """<defs><linearGradient id="gold" x2="0" y2="1">
          <stop stop-color="#fff9e1"/><stop offset=".48" stop-color="#ffe6a5"/>
          <stop offset="1" stop-color="#c08a43"/></linearGradient></defs>
          <g text-anchor="middle" font-family="Noto Serif,serif" font-weight="bold">
          <path d="M75 67H195L205 62L215 67H235 M565 67H585L595 62L605 67H725"
           fill="none" stroke="#e3bf79" stroke-width="4"/>
          <text x="400" y="88" font-size="62" letter-spacing="6">UNICORN</text>
          <text x="400" y="192" font-size="103" letter-spacing="1">OVERLORD</text>
          <path d="M130 215H370L400 207L430 215H670L430 219L400 230L370 219Z"/></g>"""
        logo = (
            '<g stroke="#241609" stroke-width="12" stroke-linejoin="round">'
            + lettering
            + '</g><g fill="url(#gold)">'
            + lettering
            + '</g>'
        )
        files['logo'] = layout(800, 250, logo)
        if 'hero' in files:
            if 'icon' in files:
                files['cover'] = layout(
                    600,
                    900,
                    art('hero', 600, 900)
                    + '<rect width="600" height="900" fill="#120d09" opacity=".52"/>'
                    + art('icon', 600, 600, 150)
                    + '<path d="M0 150H600M0 750H600" stroke="#c09d60" stroke-width="4"/>',
                )
            if 'wide' in files:
                files['wide'] = layout(920, 430, art('hero', 920, 430) + art('wide', 920, 430, fit='meet'))
            files['hero'] = layout(1920, 620, art('hero', 1920, 620))
    if custom is None:
        return files
    for slot in SLOTS:
        replacement = Path(custom) / (slot + '.png')
        if replacement.is_file():
            data = replacement.read_bytes()
            if not data.startswith(b'\x89PNG\r\n\x1a\n'):
                raise ValueError('Invalid PNG in ' + replacement.name)
            files[slot] = data
    return files


def install(config, title, command, game, custom):
    path = config / 'shortcuts.vdf'
    original = path.read_bytes() if path.exists() else None
    raw = original if original is not None else b'\0shortcuts\0\x08\x08'
    appid, updated = shortcut(raw, title, command, Path(game) / 'sce_sys/icon0.png')
    if raw != updated and running():
        raise ValueError('Exit Steam first, then select Add to Steam again. Your library is still open.')
    art = artwork(game, custom)
    if not art:
        raise ValueError('No artwork found. Choose a folder with PNG artwork.')
    grid = config / 'grid'
    grid.mkdir(exist_ok=True)
    backup = config / 'vw-backups' / str(time.time_ns())
    # Stage on the same filesystem. Publish the shortcut last so Steam never
    # sees a new entry with a partially written set of artwork.
    with tempfile.TemporaryDirectory(dir=config) as staging:
        pending = {}
        prior = {}
        for slot, content in art.items():
            dest = grid / (str(appid) + SLOTS[slot] + '.png')
            if dest.exists() and dest.read_bytes() == content:
                continue
            staged = Path(staging) / dest.name
            atomic_write(staged, content)
            pending[dest] = staged
            for old in grid.glob(dest.stem + '.*'):
                if old.suffix.lower() in ('.png', '.jpg', '.jpeg', '.webp'):
                    backup.mkdir(parents=True, exist_ok=True)
                    prior[old] = backup / old.name
                    shutil.copy2(old, prior[old])
        if raw != updated and original is not None:
            backup.mkdir(parents=True, exist_ok=True)
            atomic_write(backup / path.name, raw)
        published = []
        try:
            for dest, staged in pending.items():
                os.replace(staged, dest)
                published.append(dest)
            for old in prior:
                if old not in pending:
                    old.unlink()
                    published.append(old)
            if raw != updated:
                if running() or (path.read_bytes() if path.exists() else None) != original:
                    raise ValueError('Steam changed its library. Close Steam and try again.')
                atomic_write(path, updated)
        except (OSError, ValueError):
            for dest in reversed(published):
                if dest in prior:
                    os.replace(prior[dest], dest)
                else:
                    dest.unlink(missing_ok=True)
            raise
    return appid, len(art)
