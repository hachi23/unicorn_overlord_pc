#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Switch mod layout detection, exefs patch inspection, and standalone Switch -> PS4 mod converter.

Recognizes standard Nintendo Switch emulator (Ryujinx, Yuzu, Eden, Citron, Suyu) and Atmosphere
mod layouts:
  - <mod>/romfs/...
  - <mod>/atmosphere/contents/<16-hex-TitleID>/romfs/...
  - <mod>/<16-hex-TitleID>/romfs/...
  - <mod>/exefs/<build_id>.ips or *.pchtxt
  - <mod>/atmosphere/contents/<16-hex-TitleID>/exefs/...
  - <mod>/atmosphere/exefs_patches/<name>/<build_id>.ips

CLI:
  python3 scripts/switch_mods.py inspect <mod folder or .zip>
  python3 scripts/switch_mods.py convert <mod folder or .zip> <out folder> [--game <ps4 game dir>]
"""
import argparse
import hashlib
from dataclasses import dataclass, field
import json
import os
from pathlib import Path
import re
import shutil
import stat
import struct
import sys
import tempfile
import unicodedata
import zipfile

import cpk
import gameplay
import ftx

# Known Nintendo Switch Title IDs for Unicorn Overlord (uppercase).
UNICORN_SWITCH_TITLE_IDS = frozenset({
    '010069401ADB8000',  # US / EU / Worldwide
    '010054B01AD92000',  # Asia (HK / TW / KR)
    '0100A3101B632000',  # Japan
})

_TITLE_ID_RE = re.compile(r'^[0-9a-fA-F]{16}$')
_IGNORED_WRAPPER_SUFFIXES = ('.txt', '.md', '.jpg', '.jpeg', '.png', '.ini', '.url', '.pdf', '.json')


MAX_ZIP_ENTRIES = 65_536
MAX_ZIP_ENTRY_BYTES = 1024 ** 3
MAX_ZIP_TOTAL_BYTES = 4 * 1024 ** 3
MAX_ZIP_PATH_CHARS = 16 * 1024 ** 2


def _is_link(path):
    if path.is_symlink() or (hasattr(path, 'is_junction') and path.is_junction()):
        return True
    if os.name == 'nt':
        try:
            return bool(os.lstat(path).st_file_attributes & getattr(stat, 'FILE_ATTRIBUTE_REPARSE_POINT', 0))
        except OSError:
            return False
    return False


def safe_extract_zip(zip_path, dest_dir):
    """Preflight sizes and portable path identities before creating any files."""
    root = Path(dest_dir).resolve()
    with zipfile.ZipFile(zip_path) as archive:
        if len(archive.infolist()) > MAX_ZIP_ENTRIES:
            raise ValueError('Too many mod archive entries')
        total = 0
        paths, explicit, targets = {}, set(), []
        path_budget = MAX_ZIP_PATH_CHARS
        for member in archive.infolist():
            if member.flag_bits & 1 or member.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
                raise ValueError('Encrypted or unsupported mod archive compression')
            if member.compress_type == zipfile.ZIP_STORED and member.compress_size != member.file_size:
                raise ValueError('Mismatched stored mod archive entry size')
            total += member.file_size
            if member.file_size > MAX_ZIP_ENTRY_BYTES or total > MAX_ZIP_TOTAL_BYTES:
                raise ValueError('Mod archive exceeds extraction size limit')
            if stat.S_ISLNK(member.external_attr >> 16):
                raise ValueError('Unsupported archive symlink')
            name = member.orig_filename.replace('\\', '/')
            is_dir = name.endswith('/')
            parts = name.removesuffix('/').split('/')
            if (len(parts) > 128 or len(name) > 4096 or '\x00' in name
                    or any(not part or ':' in part or part.endswith((' ', '.')) for part in parts)):
                raise ValueError(f'unsafe archive path: {name}')
            target = root
            for i, part in enumerate(parts):
                target /= part
                directory = i < len(parts) - 1 or is_dir
                spelling = '/'.join(parts[:i + 1])
                path_budget -= len(spelling)
                if path_budget < 0:
                    raise ValueError('Mod archive exceeds path size limit')
                key = unicodedata.normalize('NFC', spelling).casefold()
                identity = (spelling, directory)
                if _is_link(target) or paths.setdefault(key, identity) != identity:
                    raise ValueError(f'Conflicting archive path: {name}')
            if key in explicit:
                raise ValueError(f'Duplicate archive path: {name}')
            explicit.add(key)
            targets.append((member, target, is_dir))
        for member, target, is_dir in targets:
            if is_dir:
                target.mkdir(parents=True, exist_ok=True)
                continue
            target.parent.mkdir(parents=True, exist_ok=True)
            with archive.open(member) as src, target.open('xb') as dst:
                remaining = member.file_size
                while chunk := src.read(min(1024 * 1024, remaining + 1)):
                    remaining -= len(chunk)
                    if remaining < 0:
                        raise ValueError('Mod entry exceeds declared size')
                    dst.write(chunk)
                if remaining:
                    raise ValueError('Truncated mod entry')


def _child_ci(folder, name):
    folder = Path(folder)
    if not folder.is_dir():
        return None
    target = name.casefold()
    for entry in folder.iterdir():
        if entry.name.casefold() == target:
            return entry
    return None


def is_title_id(name):
    return bool(_TITLE_ID_RE.match(name))


@dataclass
class SwitchCodePatch:
    """A parsed Switch exefs binary/text patch (.ips or .pchtxt)."""
    path: Path
    fmt: str  # 'ips32', 'ips', 'pchtxt'
    build_id: str
    offset_shift: int = 0
    entries: list = field(default_factory=list)  # list of (offset, bytes)
    enabled: bool = True
    description: str = ''


@dataclass
class SwitchModLayout:
    """Detected Switch mod roots inside a mod folder."""
    romfs: Path | None = None
    exefs_dirs: list = field(default_factory=list)
    title_ids: list = field(default_factory=list)
    romfs_dirs: list = field(default_factory=list)
    cheat_files: list = field(default_factory=list)

    def __post_init__(self):
        if self.romfs is not None and not self.romfs_dirs:
            self.romfs_dirs = [self.romfs]
        elif self.romfs is None and self.romfs_dirs:
            self.romfs = self.romfs_dirs[0]

    @property
    def is_switch_layout(self):
        return bool(self.romfs_dirs) or bool(self.exefs_dirs) or bool(self.cheat_files)


def _single_wrapper(folder):
    """If `folder` holds a single non-hidden subfolder (with only optional readme/image files
    beside it), return that subfolder; otherwise None."""
    entries = [e for e in folder.iterdir() if not e.name.startswith('.')]
    folders = [e for e in entries if e.is_dir()]
    if len(folders) != 1:
        return None
    other_files = [e for e in entries if e.is_file()
                   and e.suffix.casefold() not in _IGNORED_WRAPPER_SUFFIXES]
    if other_files:
        return None
    return folders[0]


def _scan_cheats_dir(parent, cheat_files):
    cheats = _child_ci(parent, 'cheats')
    if cheats and cheats.is_dir():
        for entry in sorted(cheats.iterdir(), key=lambda p: p.name.casefold()):
            if entry.is_file() and not entry.is_symlink() and entry.suffix.casefold() == '.txt':
                cheat_files.append(entry)


def _scan_title_id_dir(tid_dir, romfs_list, exefs_dirs, title_ids, cheat_files):
    """Collect romfs/, exefs/, and cheats/ inside `<TitleID>/` or `<TitleID>/<mod_name>/` (Ryujinx/Eden/Yuzu)."""
    tid = tid_dir.name.upper()
    found_any = False
    r = _child_ci(tid_dir, 'romfs')
    e = _child_ci(tid_dir, 'exefs')
    if r and r.is_dir():
        romfs_list.append(r)
        found_any = True
    if e and e.is_dir():
        exefs_dirs.append(e)
        found_any = True
    before_cheats = len(cheat_files)
    _scan_cheats_dir(tid_dir, cheat_files)
    if len(cheat_files) > before_cheats:
        found_any = True
    # Emulator layout: contents/<TitleID>/<mod_name>/{romfs,exefs,cheats}
    for sub in sorted(tid_dir.iterdir(), key=lambda p: p.name.casefold()):
        if not sub.is_dir() or sub.name.casefold() in ('romfs', 'exefs', 'cheats'):
            continue
        sr = _child_ci(sub, 'romfs')
        se = _child_ci(sub, 'exefs')
        if sr and sr.is_dir():
            romfs_list.append(sr)
            found_any = True
        if se and se.is_dir():
            exefs_dirs.append(se)
            found_any = True
        before_sub = len(cheat_files)
        _scan_cheats_dir(sub, cheat_files)
        if len(cheat_files) > before_sub:
            found_any = True
    if found_any and tid not in title_ids:
        title_ids.append(tid)


def _scan_atmosphere_dir(atmo, romfs_list, exefs_dirs, title_ids, cheat_files):
    contents = _child_ci(atmo, 'contents')
    if contents and contents.is_dir():
        for tid_dir in sorted(contents.iterdir(), key=lambda p: p.name.casefold()):
            if tid_dir.is_dir() and is_title_id(tid_dir.name):
                _scan_title_id_dir(tid_dir, romfs_list, exefs_dirs, title_ids, cheat_files)
    patches_root = _child_ci(atmo, 'exefs_patches')
    if patches_root and patches_root.is_dir():
        for sub in sorted(patches_root.iterdir(), key=lambda p: p.name.casefold()):
            if sub.is_dir():
                exefs_dirs.append(sub)
        if any(p.is_file() and p.suffix.casefold() in ('.ips', '.pchtxt')
               for p in patches_root.iterdir()):
            exefs_dirs.append(patches_root)


def find_switch_layout(folder, _depth=0):
    """Locate Switch `romfs/`, `exefs/`, and `cheats/` roots inside `folder` (unwrapping
    Ryujinx/Eden/Yuzu `emulator/contents/<TitleID>/<mod>/`, `contents/<TitleID>/<mod>/`,
    Atmosphere `atmosphere/contents/<TitleID>/`, `sdmc/atmosphere/`, `modded-switch/atmosphere/`,
    `<TitleID>/`, `atmosphere/exefs_patches/`, and single-folder archive wrappers)."""
    folder = Path(folder)
    if not folder.is_dir() or _depth > 4:
        return SwitchModLayout()

    romfs_list = []
    exefs_dirs = []
    title_ids = []
    cheat_files = []

    # 1. Direct romfs/, exefs/, and cheats/
    direct_romfs = _child_ci(folder, 'romfs')
    if direct_romfs and direct_romfs.is_dir():
        romfs_list.append(direct_romfs)
    direct_exefs = _child_ci(folder, 'exefs')
    if direct_exefs and direct_exefs.is_dir():
        exefs_dirs.append(direct_exefs)
    _scan_cheats_dir(folder, cheat_files)

    # 2. Dual-platform bundles (e.g. melisand.re: emulator/contents/<TID>/<mod>/ + modded-switch/atmosphere/)
    # Prefer emulator/ when both exist so romfs/exefs aren't duplicated; fall back to modded-switch/.
    emu = _child_ci(folder, 'emulator')
    emu_found = False
    if emu and emu.is_dir():
        emu_contents = _child_ci(emu, 'contents')
        if emu_contents and emu_contents.is_dir():
            before = (len(romfs_list), len(exefs_dirs), len(cheat_files))
            for tid_dir in sorted(emu_contents.iterdir(), key=lambda p: p.name.casefold()):
                if tid_dir.is_dir() and is_title_id(tid_dir.name):
                    _scan_title_id_dir(tid_dir, romfs_list, exefs_dirs, title_ids, cheat_files)
            emu_found = (len(romfs_list), len(exefs_dirs), len(cheat_files)) != before

    modded_sw = _child_ci(folder, 'modded-switch')
    if modded_sw and modded_sw.is_dir():
        ms_atmo = _child_ci(modded_sw, 'atmosphere')
        if ms_atmo and ms_atmo.is_dir():
            ms_romfs = []
            _scan_atmosphere_dir(ms_atmo, ms_romfs, exefs_dirs, title_ids, cheat_files)
            if not emu_found:
                romfs_list.extend(ms_romfs)

    # 3. atmosphere/contents/<TitleID>/{romfs,exefs,cheats} and sdmc/atmosphere/...
    atmo = _child_ci(folder, 'atmosphere')
    if atmo and atmo.is_dir():
        _scan_atmosphere_dir(atmo, romfs_list, exefs_dirs, title_ids, cheat_files)
    sdmc = _child_ci(folder, 'sdmc')
    if sdmc and sdmc.is_dir():
        sdmc_atmo = _child_ci(sdmc, 'atmosphere')
        if sdmc_atmo and sdmc_atmo.is_dir():
            _scan_atmosphere_dir(sdmc_atmo, romfs_list, exefs_dirs, title_ids, cheat_files)

    # 4. Direct contents/<TitleID>/{romfs,exefs} or contents/<TitleID>/<mod>/{romfs,exefs}
    contents = _child_ci(folder, 'contents')
    if contents and contents.is_dir():
        for tid_dir in sorted(contents.iterdir(), key=lambda p: p.name.casefold()):
            if tid_dir.is_dir() and is_title_id(tid_dir.name):
                _scan_title_id_dir(tid_dir, romfs_list, exefs_dirs, title_ids, cheat_files)

    # 5. Direct <TitleID>/{romfs,exefs} or <TitleID>/<mod>/{romfs,exefs}
    if not romfs_list and not exefs_dirs and not cheat_files:
        for tid_dir in sorted(folder.iterdir(), key=lambda p: p.name.casefold()):
            if tid_dir.is_dir() and is_title_id(tid_dir.name):
                _scan_title_id_dir(tid_dir, romfs_list, exefs_dirs, title_ids, cheat_files)

    if romfs_list or exefs_dirs or cheat_files:
        return SwitchModLayout(romfs=romfs_list[0] if romfs_list else None,
                               exefs_dirs=exefs_dirs, title_ids=title_ids,
                               romfs_dirs=romfs_list, cheat_files=cheat_files)

    # 6. Single wrapper folder (archive extracted into a folder of its own name)
    wrapper = _single_wrapper(folder)
    if wrapper is not None:
        return find_switch_layout(wrapper, _depth + 1)

    return SwitchModLayout()


def parse_ips(data, path=Path('unknown.ips')):
    """Parse a Switch IPS32 (or standard 24-bit IPS) patch."""
    if data[:5] == b'IPS32':
        fmt, addr_size, eof_marker, pos = 'ips32', 4, b'EEOF', 5
    elif data[:5] == b'PATCH':
        fmt, addr_size, eof_marker, pos = 'ips', 3, b'EOF', 5
    else:
        raise ValueError(f'{path.name}: not an IPS/IPS32 patch')

    entries = []
    n = len(data)
    while pos < n:
        if data[pos:pos + len(eof_marker)] == eof_marker:
            break
        if pos + addr_size + 2 > n:
            raise ValueError(f'{path.name}: truncated IPS record at byte {pos}')
        offset = int.from_bytes(data[pos:pos + addr_size], 'big')
        pos += addr_size
        length = struct.unpack_from('>H', data, pos)[0]
        pos += 2
        if length == 0:
            if pos + 3 > n:
                raise ValueError(f'{path.name}: truncated IPS RLE record at byte {pos}')
            rle_len = struct.unpack_from('>H', data, pos)[0]
            fill = data[pos + 2:pos + 3]
            pos += 3
            entries.append((offset, fill * rle_len))
        else:
            if pos + length > n:
                raise ValueError(f'{path.name}: truncated IPS payload at byte {pos}')
            entries.append((offset, data[pos:pos + length]))
            pos += length
    if not data.startswith(eof_marker, pos):
        raise ValueError(f'{path.name}: missing IPS end marker')
    return SwitchCodePatch(
        path=Path(path),
        fmt=fmt,
        build_id=Path(path).stem.upper(),
        offset_shift=0x100 if fmt == 'ips32' else 0,
        entries=entries,
        enabled=True,
    )


def parse_pchtxt(text, path=Path('unknown.pchtxt')):
    """Parse an Atmosphere/IPS Switch .pchtxt patch file."""
    build_id = ''
    offset_shift = 0
    enabled = True
    entries = []
    comments = []
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        if line.startswith('//'):
            comment = line[2:].strip()
            if comment and len(comments) < 3:
                comments.append(comment)
            continue
        if '//' in line:
            line = line.split('//', 1)[0].strip()
        if not line:
            continue
        if line.startswith('@nsobid-'):
            build_id = line[len('@nsobid-'):].strip().upper()
            continue
        if line.startswith('@flag'):
            parts = line.split()
            if len(parts) != 3 or parts[1].lower() != 'offset_shift':
                raise ValueError(f'Unsupported patch flag {line}')
            try:
                offset_shift = int(parts[2], 0)
            except ValueError as exc:
                raise ValueError("Invalid offset shift") from exc
            continue
        if line == '@enabled':
            enabled = True
            continue
        if line == '@disabled':
            enabled = False
            continue
        if line == '@stop':
            break
        if line.startswith('@'):
            raise ValueError(f'Unsupported patch directive {line}')
        if not enabled:
            continue
        parts = line.split()
        if len(parts) >= 2:
            try:
                offset = int(parts[0], 16)
                payload = bytes.fromhex(''.join(parts[1:]))
            except ValueError as exc:
                raise ValueError("Invalid patch entry") from exc
            entries.append((offset + offset_shift, payload))
        else:
            raise ValueError("Incomplete patch entry")
    return SwitchCodePatch(
        path=Path(path),
        fmt='pchtxt',
        build_id=build_id or Path(path).stem.upper(),
        offset_shift=offset_shift,
        entries=entries,
        enabled=enabled or bool(entries),
        description=' — '.join(comments),
    )


# Known Switch ARM64 exefs patches that have native PS4 x86-64 equivalents in this port.
# Matched by Switch NSO Build ID and required (offset, bytes) signature entries.
KNOWN_EXEFS_TRANSLATIONS = (
    {
        'id': 'imperfect_battle_preview',
        'name': 'Imperfect Battle Preview (5-run average)',
        'build_id': 'C841FFE2717FF03A13990480C51DA73F091C04FA',
        'signatures': (
            (0x000F30B8, bytes.fromhex('7F000714')),
            (0x000F09D4, bytes.fromhex('4D55FC17')),
        ),
        'env': {'VW_BATTLE_PREVIEW': '1'},
    },
)


# Friendly names only. Recognition uses the fields and values, including custom edits.
MISSION_MODS = {
    'facf4630d4241af77aa94ee16c7ecaabac71d5cd6ea53e16c91cb7ac5293ad8f':
        ('true_overlord', 'True Overlord 1.1.2'),
    'b919683b453cfa989874f20897489e561a4594633c1729164123b4531c7237a9':
        ('smart_enemies', 'Smart Enemies 2 (261103)'),
}


def match_known_exefs(patch):
    """If `patch` (SwitchCodePatch) matches a known Switch exefs mod with a native PS4 hook,
    return its translation descriptor dict; otherwise None."""
    if not patch.enabled or patch.build_id.upper() != gameplay.BUILD:
        return None
    entry_map = dict(patch.entries)
    if patch.entries == [(0x269840, bytes.fromhex('1F2003D5'))]:
        return dict(id='battle_timer_freeze', name='Battle Timer Freeze', env={'VW_BATTLE_TIMER_FREEZE': '1'})
    hidden = (0x52D050, 0x52D214, 0x52D314, 0x52D3B4, 0x52DA84, 0x52DB28, 0x52E2B0, 0x52E30C)
    if patch.entries == [(key, bytes.fromhex('08BD40F9')) for key in hidden]:
        return dict(id='hide_forecast', name='Hide Battle Forecast', env={'VW_BATTLE_PREVIEW': '2'})
    try:
        writes = gameplay.translate(patch)
    except ValueError:
        pass
    else:
        digest = hashlib.sha256(patch.path.read_bytes()).hexdigest() if patch.path.is_file() else ''
        key, name = MISSION_MODS.get(digest, ('gameplay', 'Custom gameplay'))
        label = f'{name} ({len(writes)} writes)'
        return dict(id=key, name=label, gameplay=True, env={})
    for spec in KNOWN_EXEFS_TRANSLATIONS:
        if patch.build_id.upper() != spec['build_id']:
            continue
        if all(entry_map.get(off, b'').startswith(sig) for off, sig in spec['signatures']):
            return {
                'id': spec['id'],
                'name': spec['name'],
                'env': dict(spec['env']),
            }
    return None


def read_patch(path):
    if path.suffix.casefold() == '.ips':
        return parse_ips(path.read_bytes(), path)
    return parse_pchtxt(path.read_text(encoding='utf-8-sig', errors='replace'), path)


def component_name(patch):
    parent = patch.path.parent
    if parent.name.lower() == 'exefs':
        parent = parent.parent
    return f'{parent.name}/{patch.path.name}'


def discover_exefs_patches(folder):
    """Find and parse all Switch exefs patches (.ips, .pchtxt) inside `folder`."""
    layout = find_switch_layout(folder)
    patches = []
    seen = set()
    for exefs_dir in layout.exefs_dirs:
        if not exefs_dir.is_dir():
            continue
        for entry in sorted(exefs_dir.rglob('*')):
            if not entry.is_file() or entry.is_symlink():
                continue
            resolved = entry.resolve()
            if resolved in seen:
                continue
            seen.add(resolved)
            suffix = entry.suffix.casefold()
            try:
                if suffix in ('.ips', '.pchtxt'):
                    patches.append(read_patch(entry))
            except (OSError, ValueError):
                patches.append(SwitchCodePatch(entry, 'invalid', '', enabled=False))
    return patches


def convert_ftx_for_name(data, rel_path, templates):
    """Convert a Switch FTEX `data` (raw or CRILAYLA) for internal archive path `rel_path`
    using the matching PS4 template in `templates` (list of cpk.Archive).
    Returns:
      ('ps4', data)        if `data` is already PS4 GNF FTEX (or not a Switch FTEX),
      ('converted', bytes) if converted from Switch NVT to PS4 GNF,
      ('skipped', None)    if it is a Switch FTEX that cannot be converted."""
    try:
        raw = cpk.crilayla(data)
    except ValueError:
        return 'ps4', data
    if not ftx.is_switch(raw):
        return 'ps4', data
    key = rel_path.casefold()
    template_bytes = None
    for archive in templates:
        match = next((n for n in archive.files if n.casefold() == key), None)
        if match is not None:
            try:
                template_bytes = cpk.crilayla(archive.read(match))
            except (OSError, ValueError):
                template_bytes = None
            break
    if template_bytes is None:
        return 'skipped', None
    try:
        return 'converted', ftx.convert(raw, template_bytes)
    except ValueError:
        return 'skipped', None


def _open_templates(game_dir):
    if not game_dir:
        return []
    game_dir = Path(game_dir)
    archives = []
    for name in ('UnicornPatch.CPK', 'Unicorn.CPK', 'Unicorn_TW.CPK', 'Unicorn_CN.CPK',
                 'Unicorn_US.CPK', 'Unicorn_KO.CPK'):
        p = _child_ci(game_dir, name)
        if p and p.is_file():
            try:
                archives.append(cpk.Archive(p))
            except (OSError, ValueError):
                pass
    return archives


def inspect_mod(source):
    """Inspect a Switch mod directory or .zip archive and return a structured summary dict."""
    source = Path(source)
    if source.is_file() and source.suffix.casefold() == '.zip':
        with tempfile.TemporaryDirectory(prefix='switch-mod-inspect-') as tmp:
            safe_extract_zip(source, tmp)
            return inspect_mod(Path(tmp))

    layout = find_switch_layout(source)
    roots = layout.romfs_dirs if layout.is_switch_layout else [source]
    cpks = []
    loose_files = []
    switch_ftx_count = 0

    for root in roots:
        if not root or not root.is_dir():
            continue
        for dirpath, _, filenames in os.walk(root, followlinks=False):
            dirpath = Path(dirpath)
            for fname in sorted(filenames):
                p = dirpath / fname
                if p.is_symlink() or not p.is_file():
                    continue
                rel = p.relative_to(root).as_posix()
                if fname.casefold().endswith('.cpk'):
                    try:
                        arc = cpk.Archive(p)
                        ftx_files = [n for n in arc.files if n.casefold().endswith('.ftx')]
                        cpks.append({
                            'path': rel,
                            'file_count': len(arc.files),
                            'ftx_count': len(ftx_files),
                            'sample_files': sorted(arc.files)[:10],
                        })
                    except (OSError, ValueError) as exc:
                        cpks.append({'path': rel, 'error': str(exc)})
                else:
                    loose_files.append(rel)
                    if fname.casefold().endswith('.ftx'):
                        try:
                            if ftx.is_switch(cpk.crilayla(p.read_bytes())):
                                switch_ftx_count += 1
                        except (OSError, ValueError):
                            pass

    exefs_patches = discover_exefs_patches(source)
    return {
        'is_switch_layout': layout.is_switch_layout,
        'title_ids': layout.title_ids,
        'romfs': str(layout.romfs) if layout.romfs else None,
        'romfs_dirs': [str(r) for r in layout.romfs_dirs],
        'cpks': cpks,
        'loose_files': loose_files,
        'loose_switch_ftx': switch_ftx_count,
        'cheat_files': [p.name for p in layout.cheat_files],
        'exefs_patches': [
            {
                'file': component_name(p),
                'format': p.fmt,
                'build_id': p.build_id,
                'entries': len(p.entries),
                'description': p.description,
                'translated': match_known_exefs(p),
            }
            for p in exefs_patches
        ],
    }


def convert_mod(source, dest, game_dir=None):
    """Convert an existing Switch mod (folder or .zip) into a PS4-ready mod folder at `dest`.

    - Unwraps `romfs/` / `atmosphere/contents/<TitleID>/romfs/` to the mod root.
    - Copies language CPKs (`Unicorn_US/FR/DE/IT/ES.CPK`) directly (mods.py merges them).
    - Copies/converts `UnicornPatch.CPK` / `Unicorn.CPK`: if `game_dir` is given, pre-converts
      any Switch `.ftx` textures inside the CPK to PS4 GNF `.ftx` (and skips unconvertible ones
      so PS4 textures stay intact).
    - Copies loose files under `romfs/`, pre-converting any Switch `.ftx` if `game_dir` is given.
    - Reports any `exefs` patches (`.ips` / `.pchtxt`) that could not be auto-translated.

    Returns a summary dict with counts.
    """
    source = Path(source)
    if source.is_file() and source.suffix.casefold() == '.zip':
        with tempfile.TemporaryDirectory(prefix='switch-mod-convert-') as tmp:
            safe_extract_zip(source, tmp)
            return convert_mod(Path(tmp), dest, game_dir=game_dir)

    layout = find_switch_layout(source)
    roots = layout.romfs_dirs if layout.is_switch_layout else [source]
    dest = Path(dest)
    dest.mkdir(parents=True, exist_ok=True)
    templates = _open_templates(game_dir)

    copied = 0
    cpks_converted = 0
    ftx_converted = 0
    ftx_skipped = 0

    for root in roots:
        if not root or not root.is_dir():
            continue
        for dirpath, _, filenames in os.walk(root, followlinks=False):
            dirpath = Path(dirpath)
            for fname in sorted(filenames):
                src_file = dirpath / fname
                if src_file.is_symlink() or not src_file.is_file():
                    continue
                rel = src_file.relative_to(root)
                # Don't copy exefs/, cheats/, or atmosphere/ metadata if root fell back to source
                if rel.parts[0].casefold() in ('exefs', 'atmosphere', 'cheats'):
                    continue
                out_file = dest / rel
                out_file.parent.mkdir(parents=True, exist_ok=True)

                if fname.casefold().endswith('.cpk') and templates:
                    try:
                        arc = cpk.Archive(src_file)
                    except (OSError, ValueError):
                        shutil.copy2(src_file, out_file)
                        copied += 1
                        continue
                    # Pre-convert Switch .ftx entries inside the CPK when game templates exist.
                    mem = cpk.Memory()
                    out_files = {}
                    had_switch_ftx = False
                    for entry_name in arc.files:
                        if entry_name.casefold().endswith('.ftx'):
                            status, converted = convert_ftx_for_name(
                                arc.read(entry_name), entry_name, templates)
                            if status == 'converted':
                                mem.add(entry_name, converted)
                                out_files[entry_name] = (mem, entry_name)
                                ftx_converted += 1
                                had_switch_ftx = True
                            elif status == 'skipped':
                                ftx_skipped += 1
                                had_switch_ftx = True
                            else:
                                out_files[entry_name] = (arc, entry_name)
                        else:
                            out_files[entry_name] = (arc, entry_name)
                    if had_switch_ftx and out_files:
                        cpk.write(out_file, out_files)
                        cpks_converted += 1
                    else:
                        shutil.copy2(src_file, out_file)
                        copied += 1
                elif fname.casefold().endswith('.ftx') and templates:
                    status, converted = convert_ftx_for_name(
                        src_file.read_bytes(), rel.as_posix(), templates)
                    if status == 'converted':
                        out_file.write_bytes(converted)
                        ftx_converted += 1
                    elif status == 'skipped':
                        ftx_skipped += 1
                    else:
                        shutil.copy2(src_file, out_file)
                        copied += 1
                else:
                    shutil.copy2(src_file, out_file)
                    copied += 1

    exefs_patches = discover_exefs_patches(source)
    native_env = {}
    exefs_summary = []
    saved = set()
    for p in exefs_patches:
        tr = match_known_exefs(p)
        if tr and tr.get('gameplay'):
            # Dual-platform bundles supply the same records as both IPS and text.
            signature = tuple(p.entries)
            if signature not in saved:
                target = dest / 'exefs' / f'{len(saved)}-{p.path.parent.parent.name}'
                target.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(p.path, target / p.path.name)
                saved.add(signature)
        if tr:
            native_env.update(tr['env'])
        exefs_summary.append({
            'file': component_name(p),
            'format': p.fmt,
            'build_id': p.build_id,
            'entries': len(p.entries),
            'translated': tr,
        })
    skipped = [ep['file'] for ep in exefs_summary if not ep['translated']]
    # Partial components keep their source patch. Its warning is recomputed
    # during validation and launch, including after a PC pack round trip.
    skipped.extend(path.name for path in layout.cheat_files)
    if native_env or skipped:
        manifest_path = dest / 'mod.json'
        manifest = {}
        if manifest_path.is_file():
            try:
                manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
            except (OSError, json.JSONDecodeError):
                manifest = {}
        if not isinstance(manifest, dict) or not isinstance(manifest.get('native_env', {}), dict):
            raise ValueError('Expected a mod.json object with optional native_env object')
        manifest.setdefault('name', dest.name)
        if native_env:
            manifest['native_env'] = {**manifest.get('native_env', {}), **native_env}
        if skipped:
            manifest['skipped_switch_patches'] = skipped
        manifest_path.write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    return {
        'dest': str(dest),
        'title_ids': layout.title_ids,
        'files_copied': copied,
        'cpks_converted': cpks_converted,
        'ftx_converted': ftx_converted,
        'ftx_skipped': ftx_skipped,
        'exefs_patches': exefs_summary,
        'native_env': native_env,
    }


def _print_inspect(info):
    print(f'Switch layout: {"yes" if info["is_switch_layout"] else "no"}')
    if info['title_ids']:
        print(f'Title IDs: {", ".join(info["title_ids"])}')
    if info['cpks']:
        print('CPK archives:')
        for item in info['cpks']:
            if 'error' in item:
                print(f'  - {item["path"]}: error ({item["error"]})')
            else:
                print(f'  - {item["path"]}: {item["file_count"]} files ({item["ftx_count"]} .ftx)')
    if info['loose_files']:
        print(f'Loose files: {len(info["loose_files"])} ({info["loose_switch_ftx"]} Switch .ftx)')
        for rel in info['loose_files'][:15]:
            print(f'  - {rel}')
        if len(info['loose_files']) > 15:
            print(f'  ... and {len(info["loose_files"]) - 15} more')
    if info.get('cheat_files'):
        print('Switch Atmosphere cheat files (ARM64 memory codes — not supported on PS4):')
        for cf in info['cheat_files']:
            print(f'  - {cf}')
    if info['exefs_patches']:
        print('Switch exefs code patches:')
        for p in info['exefs_patches']:
            desc = f' ({p["description"]})' if p['description'] else ''
            tr = p.get('translated')
            if tr:
                print(f'  - {p["file"]} [{p["format"]}, {p["entries"]} patches] -> AUTO-TRANSLATED to PS4 native hook: {tr["name"]}')
            else:
                print(f'  - {p["file"]} [{p["format"]}, Build ID {p["build_id"]}, {p["entries"]} patches]{desc} (ARM64 — not directly runnable on PS4 x86-64)')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest='command', required=True)

    p_inspect = sub.add_parser('inspect', help='Inspect a Switch mod folder or .zip')
    p_inspect.add_argument('source', type=Path)

    p_convert = sub.add_parser('convert', help='Convert a Switch mod folder or .zip into a PS4-ready mod')
    p_convert.add_argument('source', type=Path)
    p_convert.add_argument('dest', type=Path)
    p_convert.add_argument('--game', type=Path, default=None,
                           help='PS4 game folder (enables pre-converting Switch .ftx textures)')

    args = parser.parse_args()
    if args.command == 'inspect':
        _print_inspect(inspect_mod(args.source))
    elif args.command == 'convert':
        res = convert_mod(args.source, args.dest, game_dir=args.game)
        skipped_msg = f', {res["ftx_skipped"]} textures skipped' if res['ftx_skipped'] else ''
        print(f'Converted to {res["dest"]}: {res["files_copied"]} files copied, '
              f'{res["cpks_converted"]} CPKs converted, {res["ftx_converted"]} Switch textures converted'
              f'{skipped_msg}')
        translated = [p for p in res['exefs_patches'] if p.get('translated')]
        untranslated = [p for p in res['exefs_patches'] if not p.get('translated')]
        if translated:
            print('Auto-translated Switch exefs patches -> PS4 native hooks (saved to mod.json):')
            for p in translated:
                print(f'  - {p["file"]} -> {p["translated"]["name"]}')
        if untranslated:
            print('Note: Switch ARM64 exefs patches were found and cannot be auto-converted:')
            for p in untranslated:
                print(f'  - {p["file"]} ({p["format"]}, Build ID {p["build_id"]}, {p["entries"]} writes)')


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, zipfile.BadZipFile) as error:
        print(f'switch_mods: {error}', file=sys.stderr)
        sys.exit(1)
