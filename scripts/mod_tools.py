#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Mod authoring, Switch mod import, validation, diffing, packaging, and load-order CLI.

Commands:
  new          Scaffold a new mod folder with mod.json and starter directories
  list         List files inside the game's CPK archives (glob filterable)
  extract      Extract vanilla files from game CPKs into a mod folder (CRILAYLA-decompressed)
  export-text  Export the game's text sheets as editable UTF-8 JSON into MsgSheet/
  ftx-info     Inspect a .ftx texture (Switch NVT vs PS4 GNF, dimensions, format)
  ftx-to-dds   Detile a PS4 GNF .ftx texture to a lossless DX10 .dds for editing
  dds-to-ftx   Retile an edited .dds texture back to PS4 GNF .ftx using a template
  new-patch    Scaffold a shadPS4/GoldHEN XML code patch for PS4 eboot.bin
  hooks        List built-in PS4 native gameplay hooks usable via mod.json native_env
  inspect      Inspect a Switch or PC mod folder or .zip archive
  import       Import and convert a Switch or PC mod (folder or .zip) into mods/
  validate     Lint a mod folder (layout, JSON sheets, CPKs, Switch .ftx, exefs)
  diff         Compare a mod against the vanilla game files
  pack         Package a mod folder into a distributable .zip (PC or Switch layout)
  status       List installed mods, enabled state, and load order
  enable       Enable a mod in mods.json
  disable      Disable a mod in mods.json
  order        Set mod load order in mods.json
"""
import argparse
import fnmatch
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import zipfile

import cpk
import fms
import ftx
import mods
import switch_mods

# Default Unicorn Overlord top-level names when --game is not supplied.
DEFAULT_UO_NAMES = frozenset({
    'unicorn.cpk', 'unicornpatch.cpk', 'unicorn_us.cpk', 'unicorn_fr.cpk',
    'unicorn_de.cpk', 'unicorn_it.cpk', 'unicorn_es.cpk', 'unicorn_tw.cpk',
    'unicorn_cn.cpk', 'unicorn_ko.cpk', 'msgsheet',
    'battlebg', 'chara', 'charaface', 'charaimg', 'charanpc', 'charaop',
    'coatofarms', 'dbreg', 'debug', 'effect', 'fieldbg', 'font_4k',
    'gradientmap', 'gui', 'help', 'nodenetworkdata', 'otm', 'other',
    'script', 'sound',
})

_PACK_SKIP_NAMES = frozenset({'.git', '__pycache__', '.DS_Store', 'Thumbs.db', 'desktop.ini'})


def _names_for(game_dir):
    if game_dir and Path(game_dir).is_dir():
        return mods.game_names(Path(game_dir))
    return set(DEFAULT_UO_NAMES)


def _open_game_archives(game_dir, archive_name=None, *, cancelled=None):
    """Return [(archive_filename, cpk.Archive)] in priority order (highest priority first)."""
    game_dir = Path(game_dir)
    if archive_name:
        p = cpk.child_file(game_dir, archive_name)
        return [(p.name, cpk.Archive(p))]
    ordered = []
    for candidate in ('UnicornPatch.CPK', 'Unicorn.CPK'):
        try:
            p = cpk.child_file(game_dir, candidate)
        except OSError:
            continue
        ordered.append((p.name, cpk.Archive(p, cancelled=cancelled)))
    if not ordered:
        raise ValueError(f'No UnicornPatch.CPK or Unicorn.CPK found in {game_dir}')
    return ordered


# Built-in PS4 native gameplay hooks that mods can activate via `mod.json` `native_env`.
NATIVE_HOOKS = (
    {
        'env': 'VW_UNLOCK_TRUE_ZENOIRAN',
        'values': '1',
        'name': 'Unlock True Zenoiran difficulty',
        'description': 'Offer True Zenoiran at the New Game difficulty prompt without a cleared save.',
    },
    {
        'env': 'VW_BATTLE_PREVIEW',
        'values': '1 (Imperfect 5-run avg) | 2 (Hidden / blind)',
        'name': 'Battle Preview mode (melisand.re port)',
        'description': '1 = average 5 preview simulations with different RNG seeds; 2 = hide battle forecast.',
    },
    {
        'env': 'VW_BATTLE_TIMER_FREEZE',
        'values': '1',
        'name': 'Battle Timer Freeze (melisand.re port)',
        'description': 'Freeze the in-stage battle countdown clock while keeping other game timers intact.',
    },
)


def cmd_new_patch(name, patches_dir, author='', app_ver='01.04', title_id='CUSA36381'):
    """Scaffold a shadPS4/GoldHEN XML code patch template in `patches_dir`."""
    if not name or '/' in name or '\\' in name or name in ('.', '..'):
        raise ValueError(f'Invalid patch name: {name!r}')
    patches_dir = Path(patches_dir)
    patches_dir.mkdir(parents=True, exist_ok=True)
    slug = ''.join(c if c.isalnum() or c in ('-', '_') else '_' for c in name).strip('_') or 'patch'
    dest = patches_dir / f'{slug}.xml'
    if dest.exists():
        raise ValueError(f'Patch file already exists: {dest}')
    xml = (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<Patch>\n'
        f'  <TitleID><ID>{title_id}</ID></TitleID>\n'
        f'  <Metadata Title="Unicorn Overlord" Name="{name}" Author="{author or "YourName"}"\n'
        f'            AppVer="{app_ver}" AppElf="eboot.bin" isEnabled="true">\n'
        '    <!-- Addresses are PS4 virtual addresses (eboot base 0x400000 + virtual offset).\n'
        '         Supported Line Type values: bytes, bytes16, bytes32, bytes64, float32, float64, utf8, utf16. -->\n'
        '    <PatchList>\n'
        '      <!-- Example: <Line Type="bytes" Address="0x009ADEDF" Value="05"/> -->\n'
        '    </PatchList>\n'
        '  </Metadata>\n'
        '</Patch>\n'
    )
    dest.write_text(xml, encoding='utf-8')
    return dest


def cmd_ftx_to_dds(src_ftx, out_dds):
    """Detile a PS4 GNF .ftx (raw or CRILAYLA-compressed) to a lossless DX10 .dds file."""
    raw = cpk.crilayla(Path(src_ftx).read_bytes())
    dds = ftx.ps4_to_dds(raw)
    out_dds = Path(out_dds)
    out_dds.parent.mkdir(parents=True, exist_ok=True)
    out_dds.write_bytes(dds)
    return out_dds, ftx.info(raw)


def cmd_dds_to_ftx(src_dds, template_ftx, out_ftx):
    """Retile a linear BC1-BC7 .dds file into a PS4 GNF .ftx using `template_ftx`."""
    dds = Path(src_dds).read_bytes()
    tpl = cpk.crilayla(Path(template_ftx).read_bytes())
    ps4 = ftx.dds_to_ps4(dds, tpl)
    out_ftx = Path(out_ftx)
    out_ftx.parent.mkdir(parents=True, exist_ok=True)
    out_ftx.write_bytes(ps4)
    return out_ftx, ftx.info(ps4)


def cmd_new(name, mods_dir, author='', description='', version='0.1.0', template='basic'):
    """Scaffold a new mod folder with mod.json, README.md, and starter directories."""
    if not name or '/' in name or '\\' in name or name in ('.', '..'):
        raise ValueError(f'Invalid mod name: {name!r}')
    dest = Path(mods_dir) / name
    if dest.exists():
        raise ValueError(f'Mod folder already exists: {dest}')
    dest.mkdir(parents=True)

    dirs_by_template = {
        'gameplay': (),
        'basic': ('Script', 'MsgSheet'),
        'text': ('MsgSheet',),
        'data': ('Script', 'OTM', 'DbReg'),
        'full': ('Script', 'OTM', 'DbReg', 'GUI', 'MsgSheet', 'CharaImg'),
    }
    if template == 'gameplay':
        example = {'version': 1, 'edits': [{'table': 'gear', 'id': 7, 'slot': 1, 'value': 671}]}
        (dest / 'gameplay.json').write_text(json.dumps(example, indent=2) + '\n', encoding='utf-8')
    for sub in dirs_by_template[template]:
        (dest / sub).mkdir(exist_ok=True)

    manifest = {
        'name': name,
        'version': version,
        'author': author or 'Your Name',
        'description': description or 'Custom mod for Unicorn Overlord PC.',
        'game': 'CUSA36381',
        'format': 'vwport-mod-v1',
    }
    (dest / 'mod.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    (dest / 'README.md').write_text(
        f'# {name}\n\n'
        f'{manifest["description"]}\n\n'
        '## Install\n\n'
        'Copy this folder into your Unicorn Overlord PC `data/mods/` folder and launch the game.\n',
        encoding='utf-8',
    )
    return dest


def cmd_list(game_dir, pattern='*', archive_name=None):
    """Return sorted [(internal_path, archive_name, stored_size, extract_size)] matching `pattern`."""
    archives = _open_game_archives(game_dir, archive_name)
    seen = {}
    pat_cf = pattern.casefold()
    for arc_name, arc in archives:
        for rel, (_, stored, extracted) in arc.files.items():
            key = rel.casefold()
            if key in seen:
                continue
            if fnmatch.fnmatchcase(key, pat_cf):
                seen[key] = (rel, arc_name, stored, extracted)
    return sorted(seen.values(), key=lambda row: row[0].casefold())


def cmd_extract(game_dir, pattern, dest, archive_name=None, raw=False):
    """Extract files matching `pattern` from game CPKs into `dest/<internal_path>`.
    Decompresses CRILAYLA by default unless `raw=True`."""
    archives = _open_game_archives(game_dir, archive_name)
    dest = Path(dest)
    pat_cf = pattern.casefold()
    extracted = []
    seen = set()
    for arc_name, arc in archives:
        for rel in sorted(arc.files):
            key = rel.casefold()
            if key in seen or not fnmatch.fnmatchcase(key, pat_cf):
                continue
            seen.add(key)
            data = arc.read(rel) if raw else arc.extract(rel)
            out_path = dest / rel
            out_path.parent.mkdir(parents=True, exist_ok=True)
            out_path.write_bytes(data)
            extracted.append((rel, arc_name, len(data)))
    return extracted


def cmd_import(source, mods_dir, name=None, game_dir=None, overwrite=False):
    """Import a Switch or PC mod (folder or .zip) into `<mods_dir>/<name>/`.
    Switch mods are unwrapped and have Switch .ftx textures pre-converted when `game_dir` is given."""
    source = Path(source)
    if not source.exists():
        raise ValueError(f'Mod source not found: {source}')
    mod_name = name or (source.stem if source.is_file() else source.name)
    if not mod_name or mod_name.startswith(('.import-', '.previous-')) or '/' in mod_name or '\\' in mod_name or mod_name in ('.', '..'):
        raise ValueError(f'Invalid mod name: {mod_name!r}')
    dest = Path(mods_dir) / mod_name
    if dest.exists() and not overwrite:
        raise ValueError(f'Destination already exists (use --overwrite): {dest}')
    if dest.is_symlink() or (dest.exists() and not dest.is_dir()):
        raise ValueError(f'Expected a mod directory: {dest}')
    dest.parent.mkdir(parents=True, exist_ok=True)
    if source.is_dir() and source.resolve() in (dest.parent.resolve(), *dest.parent.resolve().parents):
        raise ValueError('The source cannot contain the mods directory.')
    with tempfile.TemporaryDirectory(dir=dest.parent, prefix='.import-') as tmp:
        staged = Path(tmp) / mod_name
        res = _stage_mod(source, staged, game_dir)
        report = cmd_validate(staged, game_dir)
        if not report['ok']:
            raise ValueError('; '.join(report['errors']))
        res['warnings'] = report['warnings']
        _publish_mod(staged, dest)
        res['dest'] = str(dest)
        return res


def _publish_mod(staged, dest):
    if not dest.exists():
        staged.rename(dest)
        return
    # Keep the backup outside the staging cleanup in case rollback fails.
    backup = Path(tempfile.mkdtemp(dir=dest.parent, prefix='.previous-'))
    previous = backup / dest.name
    try:
        dest.rename(previous)
        try:
            staged.rename(dest)
        except OSError:
            previous.rename(dest)
            raise
        shutil.rmtree(previous, ignore_errors=True)
    finally:
        if not previous.exists():
            try:
                backup.rmdir()
            except OSError:
                pass


def _stage_mod(source, dest, game_dir):
    if source.is_file() and source.suffix.casefold() == '.zip':
        with tempfile.TemporaryDirectory(prefix='pc-mod-import-') as tmp:
            switch_mods.safe_extract_zip(source, tmp)
            return _stage_mod(Path(tmp), dest, game_dir)
    if not source.is_dir():
        raise ValueError(f'Expected a mod folder or .zip archive: {source}')

    names = _names_for(game_dir)
    children = list(source.iterdir())
    wrapper = children[0] if len(children) == 1 and children[0].is_dir() else source
    # A PC pack may already include translated exefs beside loose archives
    # and native settings. Reconverting just exefs would discard those files.
    layout = switch_mods.find_switch_layout(source)
    pc_root = not layout.romfs_dirs and (
        (wrapper / 'gameplay.json').is_file() or (wrapper / 'mod.json').is_file()
        or mods.content_root(wrapper, names) == wrapper)
    if layout.is_switch_layout and not pc_root:
        res = switch_mods.convert_mod(source, dest, game_dir=game_dir)
        # Conversion skips untranslated executable patches. Check the output
        # before replacing an existing mod with an empty directory.
        if res['exefs_patches'] and not res['native_env'] and not mods.is_mod_folder(dest, _names_for(game_dir)):
            raise ValueError('Only untranslated Switch executable patches were found. '
                             'No compatible game data or native hooks to install.')
        res['kind'] = 'switch'
        return res

    root = wrapper if pc_root else (mods.content_root(source, names) or source)
    shutil.copytree(root, dest)

    # TextFixes source archives have loose, top-level FMS sheets.
    if not mods.is_mod_folder(dest, _names_for(game_dir)):
        sheets = list(dest.rglob('*.fms'))
        if sheets and len({p.parent for p in sheets}) == 1 and all(p.name.startswith('Uc') for p in sheets):
            import fms
            folder = dest / 'MsgSheet'
            folder.mkdir(exist_ok=True)
            for sheet in sheets:
                fms.parse(sheet.read_bytes())
                sheet.rename(folder / sheet.name)
    file_count = sum(1 for p in dest.rglob('*') if p.is_file())
    return {
        'kind': 'pc',
        'dest': str(dest),
        'files_copied': file_count,
        'cpks_converted': 0,
        'ftx_converted': 0,
        'ftx_skipped': 0,
        'exefs_patches': [],
    }


def cmd_validate(mod_dir, game_dir=None):
    """Validate a mod folder. Returns dict with 'ok', 'layout', 'errors', 'warnings', 'stats'."""
    mod_dir = Path(mod_dir)
    errors = []
    warnings = []
    stats = {'files': 0, 'cpks': 0, 'json_sheets': 0, 'fms_sheets': 0,
             'switch_ftx': 0, 'switch_ftx_convertible': 0, 'exefs_patches': 0}

    if not mod_dir.is_dir():
        return {'ok': False, 'layout': 'missing', 'errors': [f'Not a directory: {mod_dir}'],
                'warnings': [], 'stats': stats}

    # Check manifest if present
    has_native_env = False
    manifest_path = mod_dir / 'mod.json'
    if manifest_path.is_file():
        try:
            meta = json.loads(manifest_path.read_text(encoding='utf-8'))
            if not isinstance(meta, dict):
                errors.append('mod.json must be a JSON object')
            if isinstance(meta, dict):
                skipped = meta.get('skipped_switch_patches', [])
                if not isinstance(skipped, list) or not all(isinstance(name, str) for name in skipped):
                    errors.append('mod.json: skipped_switch_patches must be a list of strings')
                else:
                    warnings.extend(f'Skipped Switch component: {name}' for name in skipped)
            if isinstance(meta, dict) and 'native_env' in meta:
                if not isinstance(meta['native_env'], dict) or not all(
                    isinstance(k, str) and isinstance(v, str) for k, v in meta['native_env'].items()
                ):
                    errors.append('mod.json: native_env must map string env vars to string values')
                elif any(v not in mods.NATIVE_VALUES.get(k, ()) for k, v in meta['native_env'].items()):
                    errors.append('mod.json: unsupported native hook or value. See mod_tools.py hooks.')
                elif meta['native_env']:
                    has_native_env = True
        except json.JSONDecodeError as exc:
            errors.append(f'mod.json: invalid JSON ({exc})')

    custom = mod_dir / 'gameplay.json'
    if custom.is_file():
        import gameplay
        try:
            stats['gameplay_writes'] = len(gameplay.read_json(custom))
        except (ValueError, OSError) as exc:
            errors.append(str(exc))
    sw_layout = switch_mods.find_switch_layout(mod_dir)
    for cf in sw_layout.cheat_files:
        warnings.append(f'Switch Atmosphere cheat file {cf.name} (ARM64 memory codes — not supported on PS4)')
    exefs = switch_mods.discover_exefs_patches(mod_dir)
    stats['exefs_patches'] = len(exefs)
    translated = False
    has_gameplay = custom.is_file()
    for patch in exefs:
        tr = switch_mods.match_known_exefs(patch)
        translated |= bool(tr)
        if tr and tr.get('gameplay'):
            has_gameplay = True
        if tr and tr.get('warning'):
            warnings.append(f'{switch_mods.component_name(patch)}: {tr["warning"]}')
        if not tr:
            warnings.append(
                f'Switch ARM64 exefs patch {patch.path.name} ({patch.fmt}, Build ID {patch.build_id}, '
                f'{len(patch.entries)} writes) cannot run directly on PS4 x86-64'
            )

    if game_dir and has_gameplay:
        import patches
        if patches.game_app_version(game_dir) != '01.04' or not patches.eboot_supported(game_dir, gameplay=True):
            errors.append('Gameplay edits require a verified CUSA36381 01.04 game folder')
    names = _names_for(game_dir)
    root = mods.content_root(mod_dir, names)
    layout_kind = 'switch' if sw_layout.is_switch_layout else ('pc' if (root or has_native_env or custom.is_file()) else 'unknown')
    if not root:
        if has_native_env or custom.is_file():
            return {'ok': not errors, 'layout': layout_kind, 'errors': errors,
                    'warnings': warnings, 'stats': stats}
        if exefs:
            if not translated:
                errors.append('Mod has only untranslated Switch exefs patches and no romfs/ data files')
        else:
            errors.append('No recognized game files, CPK archives, or romfs/ folders found')
        return {'ok': not errors, 'layout': layout_kind, 'errors': errors,
                'warnings': warnings, 'stats': stats}

    # Open game references if game_dir provided
    templates = switch_mods._open_templates(game_dir) if game_dir else []
    lang_ref = None
    if game_dir:
        for cand in ('Unicorn_TW.CPK', 'Unicorn_CN.CPK', 'Unicorn_US.CPK'):
            try:
                lang_ref = cpk.Archive(cpk.child_file(game_dir, cand))
                break
            except (OSError, ValueError):
                continue

    try:
        entries = list(mods.mod_files(mod_dir, names))
    except ValueError as exc:
        errors.append(str(exc))
        return {'ok': False, 'layout': layout_kind, 'errors': errors,
                'warnings': warnings, 'stats': stats}

    stats['files'] = len(entries)
    for rel, src in entries:
        suf = src.suffix.casefold()
        if suf == '.cpk':
            stats['cpks'] += 1
            try:
                arc = cpk.Archive(src)
                for internal in arc.files:
                    if internal.casefold().endswith('.ftx'):
                        try:
                            raw = cpk.crilayla(arc.read(internal))
                            if ftx.is_switch(raw):
                                stats['switch_ftx'] += 1
                                if templates:
                                    st, _ = switch_mods.convert_ftx_for_name(raw, internal, templates)
                                    if st == 'converted':
                                        stats['switch_ftx_convertible'] += 1
                                    else:
                                        warnings.append(f'{rel.as_posix()}:{internal}: Switch .ftx has no convertible PS4 template')
                        except ValueError as exc:
                            warnings.append(f'{rel.as_posix()}:{internal}: {exc}')
            except (OSError, ValueError) as exc:
                errors.append(f'{rel.as_posix()}: invalid CPK ({exc})')
        elif rel.parts[0].casefold() == 'msgsheet' and suf == '.json':
            stats['json_sheets'] += 1
            try:
                overrides = json.loads(src.read_text(encoding='utf-8-sig'))
                if not isinstance(overrides, dict):
                    errors.append(f'{rel.as_posix()}: JSON sheet must map entry numbers to strings')
                elif lang_ref is not None:
                    sheet_name = rel.as_posix().rsplit('.', 1)[0] + '.fms'
                    match = next((n for n in lang_ref.files if n.casefold() == sheet_name.casefold()), None)
                    if match is None:
                        errors.append(f'{rel.as_posix()}: game has no {sheet_name}')
                    else:
                        fms.apply(lang_ref.extract(match), overrides, rel.as_posix())
            except (json.JSONDecodeError, ValueError) as exc:
                errors.append(f'{rel.as_posix()}: {exc}')
        elif rel.parts[0].casefold() == 'msgsheet' and suf == '.fms':
            stats['fms_sheets'] += 1
            try:
                fms.parse(cpk.crilayla(src.read_bytes()))
            except ValueError as exc:
                errors.append(f'{rel.as_posix()}: invalid FMS ({exc})')
        elif suf == '.ftx':
            try:
                raw = cpk.crilayla(src.read_bytes())
                if ftx.is_switch(raw):
                    stats['switch_ftx'] += 1
                    if templates:
                        st, _ = switch_mods.convert_ftx_for_name(raw, rel.as_posix(), templates)
                        if st == 'converted':
                            stats['switch_ftx_convertible'] += 1
                        else:
                            warnings.append(f'{rel.as_posix()}: Switch .ftx has no convertible PS4 template')
            except ValueError as exc:
                warnings.append(f'{rel.as_posix()}: {exc}')

    if not stats['files'] and not has_native_env and not custom.is_file() and not translated:
        errors.append('No game files to load. Check the extraction pattern.')
    return {'ok': not errors, 'layout': layout_kind, 'errors': errors,
            'warnings': warnings, 'stats': stats}


SHEET_REVIEW_LIMIT = 16 * 1024 * 1024


def review_sheet(path, *, cancelled, limit=SHEET_REVIEW_LIMIT):
    """Read a bounded set of effective JSON writes, preserving last-writer semantics."""
    with path.open('rb') as stream:
        raw = stream.read(limit + 1)
    if len(raw) > limit:
        raise ValueError(f'{path.name}: translation review size limit')
    changes = json.loads(raw.decode('utf-8-sig'))
    current = {}
    for number, text in fms.entries(changes, path.name):
        if cancelled():
            return {}, 0
        current[number] = text
    return current, len(raw)


def cmd_diff(mod_dir, game_dir, *, cancelled=lambda: False):
    """Compare a mod folder against vanilla files in `game_dir`."""
    mod_dir = Path(mod_dir)
    game_dir = Path(game_dir)
    names = mods.game_names(game_dir)
    archives = _open_game_archives(game_dir, cancelled=cancelled)
    vanilla = {}
    for _, arc in archives:
        for rel, (_, _, ext_size) in arc.files.items():
            if cancelled():
                return []
            vanilla.setdefault(rel.casefold(), (rel, arc, ext_size))

    changes = []
    for rel, src in mods.mod_files(mod_dir, names):
        if cancelled():
            return []
        suf = src.suffix.casefold()
        if suf == '.cpk':
            arc = cpk.Archive(src, cancelled=cancelled)
            for internal, (_, _, ext_size) in sorted(arc.files.items()):
                if cancelled():
                    return []
                k = internal.casefold()
                if k in vanilla:
                    _, _, base_size = vanilla[k]
                    changes.append(('modified', f'{rel.name}:{internal}', base_size, ext_size))
                else:
                    changes.append(('added', f'{rel.name}:{internal}', 0, ext_size))
        elif rel.parts[0].casefold() == 'msgsheet' and suf == '.json':
            overrides, _ = review_sheet(src, cancelled=cancelled)
            changes.append(('text-json', rel.as_posix(), 0, len(overrides)))
        else:
            k = rel.as_posix().casefold()
            size = src.stat().st_size
            if k in vanilla:
                changes.append(('modified', rel.as_posix(), vanilla[k][2], size))
            else:
                changes.append(('added', rel.as_posix(), 0, size))
    return changes


def cmd_pack(mod_dir, out_zip, fmt='pc', title_id='010069401ADB8000'):
    """Package `mod_dir` into a distributable `.zip` in `pc` or `switch` layout."""
    mod_dir = Path(mod_dir).resolve()
    if not mod_dir.is_dir():
        raise ValueError(f'Not a directory: {mod_dir}')
    if fmt == 'switch' and ((mod_dir / 'gameplay.json').is_file() or mods._has_native_env_manifest(mod_dir)):
        raise ValueError('PC gameplay edits and native hooks require --format pc')
    out_zip = Path(out_zip)
    out_zip.parent.mkdir(parents=True, exist_ok=True)
    mod_name = mod_dir.name
    count = 0
    with zipfile.ZipFile(out_zip, 'w', compression=zipfile.ZIP_DEFLATED) as zf:
        for dirpath, dirnames, filenames in os.walk(mod_dir, followlinks=False):
            dirnames[:] = sorted(d for d in dirnames if d not in _PACK_SKIP_NAMES)
            dirpath = Path(dirpath)
            for fname in sorted(filenames):
                if fname in _PACK_SKIP_NAMES:
                    continue
                src = dirpath / fname
                if src.is_symlink() or not src.is_file():
                    continue
                rel = src.relative_to(mod_dir)
                if fmt == 'switch':
                    # Metadata stays at mod root; game files go into atmosphere/contents/<TID>/romfs/
                    if len(rel.parts) == 1 and rel.suffix.casefold() in ('.md', '.txt', '.json'):
                        arcname = Path(mod_name) / rel
                    else:
                        arcname = Path(mod_name) / 'atmosphere' / 'contents' / title_id.upper() / 'romfs' / rel
                else:
                    arcname = Path(mod_name) / rel
                zf.write(src, arcname.as_posix())
                count += 1
    return out_zip, count


def _load_mods_config(config_path):
    config_path = Path(config_path)
    if config_path.is_file():
        data = json.loads(config_path.read_text(encoding='utf-8'))
        return list(data.get('order', [])), list(data.get('disabled', []))
    return [], []


def write_json(path, data):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    staged = None
    try:
        with tempfile.NamedTemporaryFile(mode='w', dir=path.parent, encoding='utf-8', delete=False) as f:
            staged = Path(f.name)
            json.dump(data, f, indent=2)
            f.write('\n')
        staged.replace(path)
    finally:
        if staged:
            staged.unlink(missing_ok=True)


def _save_mods_config(config_path, order, disabled):
    path = Path(config_path)
    data = json.loads(path.read_text(encoding='utf-8')) if path.is_file() else {}
    data.update(order=order, disabled=disabled)
    write_json(path, data)


def cmd_status(mods_dir, config_path=None, game_dir=None):
    """Return list of dicts describing installed mods in effective load order."""
    mods_dir = Path(mods_dir)
    names = _names_for(game_dir)
    available = mods.discover(mods_dir, names)
    order, disabled = _load_mods_config(config_path) if config_path else ([], [])
    disabled_set = set(disabled)
    ordered = list(dict.fromkeys([*(n for n in order if n in available), *available]))
    rows = []
    for idx, name in enumerate(ordered, 1):
        folder = mods_dir / name
        sw = switch_mods.find_switch_layout(folder)
        meta = mods.read_manifest(folder)
        rows.append({
            'index': idx,
            'name': name,
            'enabled': name not in disabled_set,
            'layout': 'switch' if sw.is_switch_layout else 'pc',
            'version': meta.get('version', ''),
            'author': meta.get('author', ''),
        })
    return rows


def cmd_set_enabled(config_path, mod_name, enabled):
    order, disabled = _load_mods_config(config_path)
    if enabled:
        disabled = [n for n in disabled if n != mod_name]
    elif mod_name not in disabled:
        disabled.append(mod_name)
    _save_mods_config(config_path, order, disabled)


def cmd_set_order(config_path, new_order):
    _, disabled = _load_mods_config(config_path)
    _save_mods_config(config_path, list(dict.fromkeys(new_order)), disabled)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest='command', required=True)

    p = sub.add_parser('new', help='Scaffold a new mod folder')
    p.add_argument('name')
    p.add_argument('--mods-dir', type=Path, default=Path('mods'))
    p.add_argument('--author', default='')
    p.add_argument('--description', default='')
    p.add_argument('--version', default='0.1.0')
    p.add_argument('--template', choices=('basic', 'text', 'data', 'full', 'gameplay'), default='basic')

    p = sub.add_parser('list', help='List internal files in game CPK archives')
    p.add_argument('game', type=Path)
    p.add_argument('--filter', dest='pattern', default='*')
    p.add_argument('--archive', default=None)
    p.add_argument('--limit', type=int, default=100)

    p = sub.add_parser('extract', help='Extract vanilla game files into a mod folder')
    p.add_argument('game', type=Path)
    p.add_argument('pattern')
    p.add_argument('dest', type=Path)
    p.add_argument('--archive', default=None)
    p.add_argument('--raw', action='store_true', help='Keep CRILAYLA compression as stored')

    p = sub.add_parser('export-text', help='Export text sheets as JSON into <dest>/MsgSheet/')
    p.add_argument('game', type=Path)
    p.add_argument('dest', type=Path)
    p.add_argument('--archive', default='Unicorn_TW.CPK')

    p = sub.add_parser('ftx-info', help='Inspect a .ftx texture file')
    p.add_argument('file', type=Path)

    p = sub.add_parser('ftx-to-dds', help='Detile a PS4 GNF .ftx texture to a lossless DX10 .dds')
    p.add_argument('src', type=Path)
    p.add_argument('out', type=Path)

    p = sub.add_parser('dds-to-ftx', help='Retile a .dds texture into a PS4 GNF .ftx using a template')
    p.add_argument('dds', type=Path)
    p.add_argument('template', type=Path)
    p.add_argument('out', type=Path)

    p = sub.add_parser('new-patch', help='Scaffold a shadPS4/GoldHEN XML code patch for eboot.bin')
    p.add_argument('name')
    p.add_argument('--patches-dir', type=Path, default=Path('patches'))
    p.add_argument('--author', default='')
    p.add_argument('--app-ver', default='01.04')
    p.add_argument('--title-id', default='CUSA36381')

    sub.add_parser('hooks', help='List built-in PS4 native gameplay hooks usable via mod.json native_env')

    p = sub.add_parser('inspect', help='Inspect a Switch or PC mod folder or .zip')
    p.add_argument('source', type=Path)

    p = sub.add_parser('import', help='Import a Switch or PC mod (folder or .zip) into mods/')
    p.add_argument('source', type=Path)
    p.add_argument('--mods-dir', type=Path, default=Path('mods'))
    p.add_argument('--name', default=None)
    p.add_argument('--game', type=Path, default=None)
    p.add_argument('--overwrite', action='store_true')

    p = sub.add_parser('validate', help='Validate a mod folder')
    p.add_argument('mod', type=Path)
    p.add_argument('--game', type=Path, default=None)

    p = sub.add_parser('diff', help='Compare a mod against vanilla game files')
    p.add_argument('mod', type=Path)
    p.add_argument('game', type=Path)

    p = sub.add_parser('pack', help='Package a mod folder into a distributable .zip')
    p.add_argument('mod', type=Path)
    p.add_argument('out', type=Path)
    p.add_argument('--format', choices=('pc', 'switch'), default='pc')
    p.add_argument('--title-id', default='010069401ADB8000')

    p = sub.add_parser('status', help='Show installed mods and load order')
    p.add_argument('--mods-dir', type=Path, default=Path('mods'))
    p.add_argument('--config', type=Path, default=Path('mods.json'))
    p.add_argument('--game', type=Path, default=None)

    p = sub.add_parser('enable', help='Enable a mod in mods.json')
    p.add_argument('name')
    p.add_argument('--config', type=Path, default=Path('mods.json'))

    p = sub.add_parser('disable', help='Disable a mod in mods.json')
    p.add_argument('name')
    p.add_argument('--config', type=Path, default=Path('mods.json'))

    p = sub.add_parser('order', help='Set mod load order in mods.json')
    p.add_argument('names', nargs='+')
    p.add_argument('--config', type=Path, default=Path('mods.json'))

    args = parser.parse_args()
    if args.command == 'new':
        dest = cmd_new(args.name, args.mods_dir, args.author, args.description, args.version, args.template)
        print(f'Created mod scaffold at {dest}')
    elif args.command == 'list':
        rows = cmd_list(args.game, args.pattern, args.archive)
        shown = rows if args.limit <= 0 else rows[:args.limit]
        for rel, arc_name, stored, extracted in shown:
            print(f'{rel}\t{arc_name}\t{stored}\t{extracted}')
        if len(rows) > len(shown):
            print(f'... {len(rows) - len(shown)} more (total {len(rows)}; pass --limit 0 to show all)')
    elif args.command == 'extract':
        done = cmd_extract(args.game, args.pattern, args.dest, args.archive, args.raw)
        print(f'Extracted {len(done)} files to {args.dest}')
        for rel, arc_name, size in done[:20]:
            print(f'  {rel} ({arc_name}, {size} bytes)')
        if len(done) > 20:
            print(f'  ... and {len(done) - 20} more')
    elif args.command == 'export-text':
        count = fms.export(args.game, args.dest, args.archive)
        print(f'Exported {count} text sheets to {args.dest / "MsgSheet"}')
    elif args.command == 'ftx-info':
        raw = cpk.crilayla(args.file.read_bytes())
        print(json.dumps(ftx.info(raw), indent=2))
    elif args.command == 'ftx-to-dds':
        out_path, inf = cmd_ftx_to_dds(args.src, args.out)
        print(f'Exported {out_path} ({inf["width"]}x{inf["height"]} {inf["format_name"]})')
    elif args.command == 'dds-to-ftx':
        out_path, inf = cmd_dds_to_ftx(args.dds, args.template, args.out)
        print(f'Imported {out_path} ({inf["width"]}x{inf["height"]} {inf["format_name"]}, tile mode {inf["tile_mode"]})')
    elif args.command == 'new-patch':
        dest = cmd_new_patch(args.name, args.patches_dir, args.author, args.app_ver, args.title_id)
        print(f'Created XML patch template at {dest}')
    elif args.command == 'hooks':
        for h in NATIVE_HOOKS:
            print(f'{h["env"]}={h["values"]}  —  {h["name"]}')
            print(f'    {h["description"]}')
    elif args.command == 'inspect':
        switch_mods._print_inspect(switch_mods.inspect_mod(args.source))
    elif args.command == 'import':
        res = cmd_import(args.source, args.mods_dir, args.name, args.game, args.overwrite)
        print(f'Imported ({res["kind"]}) to {res["dest"]}: {res["files_copied"]} data files, '
              f'{res["cpks_converted"]} CPKs converted, {res["ftx_converted"]} Switch textures converted')
        for warning in res.get('warnings', ()):
            print(f'  Warning: {warning}')
        for patch in res['exefs_patches']:
            tr = patch.get('translated')
            if tr:
                print(f'  Auto-translated: {patch["file"]} -> {tr["name"]}')
            else:
                print(f'  Warning: Switch ARM64 exefs patch {patch["file"]} ({patch["format"]}, '
                      f'Build ID {patch["build_id"]}) cannot run directly on PS4 x86-64')
    elif args.command == 'validate':
        res = cmd_validate(args.mod, args.game)
        status = ('WARNINGS' if res['warnings'] else 'OK') if res['ok'] else 'FAILED'
        print(f'Status: {status} (layout: {res["layout"]})')
        print(f'Stats: {res["stats"]}')
        for w in res['warnings']:
            print(f'  WARNING: {w}')
        for e in res['errors']:
            print(f'  ERROR: {e}')
        if not res['ok']:
            sys.exit(1)
    elif args.command == 'diff':
        changes = cmd_diff(args.mod, args.game)
        for kind, path, old_sz, new_sz in changes:
            if kind == 'text-json':
                print(f'  TEXT   {path} ({new_sz} overridden entries)')
            elif kind == 'modified':
                print(f'  MOD    {path} ({old_sz} -> {new_sz} bytes, {new_sz - old_sz:+d})')
            else:
                print(f'  ADD    {path} ({new_sz} bytes)')
        print(f'Total: {len(changes)} changes')
    elif args.command == 'pack':
        out_zip, count = cmd_pack(args.mod, args.out, args.format, args.title_id)
        print(f'Packed {count} files ({args.format} format) to {out_zip}')
    elif args.command == 'status':
        rows = cmd_status(args.mods_dir, args.config, args.game)
        if not rows:
            print('No mods found.')
        for row in rows:
            state = 'ON ' if row['enabled'] else 'OFF'
            ver = f' v{row["version"]}' if row['version'] else ''
            print(f'{row["index"]:2d}. [{state}] {row["name"]}{ver} ({row["layout"]})')
    elif args.command == 'enable':
        cmd_set_enabled(args.config, args.name, True)
        print(f'Enabled {args.name}')
    elif args.command == 'disable':
        cmd_set_enabled(args.config, args.name, False)
        print(f'Disabled {args.name}')
    elif args.command == 'order':
        cmd_set_order(args.config, args.names)
        print(f'Updated load order: {", ".join(args.names)}')


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, zipfile.BadZipFile) as error:
        print(f'mod_tools: {error}', file=sys.stderr)
        sys.exit(1)
