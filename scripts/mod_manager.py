#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""GUI Mod Manager for Unicorn Overlord PC (Tkinter, zero external dependencies).

Launch directly:
  python3 scripts/mod_manager.py --mods-dir data/mods --config data/mods.json [--game <ps4_dir>]

Or from the packaged port / launcher:
  "Unicorn Overlord.exe" --mods
  ./Unicorn-Overlord-x86_64.AppImage --mods
"""
import argparse
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

import gameplay
import mod_tools
import mods
import patches
import switch_mods


def _numeric_version(value):
    if isinstance(value, str) and re.fullmatch(r'[0-9]{1,20}[.][0-9]{1,20}[.][0-9]{1,20}', value):
        return tuple(map(int, value.split('.')))
    return None


def _check_requirements(name, refs, minimums, earlier, warnings):
    if not isinstance(minimums, dict):
        raise ValueError(f'{name} needs a minimum_versions object.')
    for ref, value in minimums.items():
        if ref not in refs or _numeric_version(value) is None:
            raise ValueError(f'{name} minimum_versions entry for {ref!r} needs a requires entry and x.y.z version.')
    for ref in refs:
        if ref not in earlier:
            warnings.append(f'{name} requires {ref} earlier in the load order.')
        elif ref in minimums:
            required = minimums[ref]
            installed = _numeric_version(earlier[ref])
            message = f'{name} requires {ref} >= {required}'
            if installed is None:
                warnings.append(f'{message} (installed version unknown).')
            elif installed < _numeric_version(required):
                warnings.append(f'{message} (installed {earlier[ref]}).')


def _components(folder, seen, meta):
    custom = folder / 'gameplay.json'
    if custom.is_file():
        yield custom, gameplay.read_json(custom), {}
    components = switch_mods.discover_exefs_patches(folder)
    for patch, translation in mods.translated_components(components, seen, include_duplicates=True):
        if translation and translation.get('gameplay'):
            yield patch.path, gameplay.translate(patch), {}
        elif translation == {}:  # Recognized gameplay already supplied by another mod.
            yield patch.path, (), {}
        elif translation:
            yield patch.path, (), translation['env']
    hooks = mods.manifest_hooks(meta, folder.name)
    if hooks:
        yield folder / 'mod.json', (), hooks


def _hook_review(assignments, env, warnings, identical):
    for key, allowed in mods.NATIVE_VALUES.items():
        if key in env:
            sources = assignments.setdefault(key, [])
            if env[key] in allowed:
                sources.append(('environment', env[key]))
            else:
                warnings.append(f'[UNVERIFIED] {key} — unsupported environment value')
    for key, sources in assignments.items():
        for (before, old), (after, new) in zip(sources, sources[1:]):
            detail = f'{key} — {before} ({old}) → {after} ({new})'
            if old == new:
                identical.append(f'[IDENTICAL] {detail}')
            else:
                warnings.append(f'[OVERRIDE] {detail}')


REVIEW_LIMIT = 16 * 1024 * 1024


def _digest(source, entry):
    """Bound both the input and the decompressor allocation for one overlapping entry."""
    if entry is None:
        with source.open('rb') as stream:
            raw = stream.read(REVIEW_LIMIT + 1)
        if len(raw) > REVIEW_LIMIT:
            raise ValueError('Large loose file')
    else:
        offset, stored, extracted = source.files[entry]
        if not (0 <= stored <= REVIEW_LIMIT and 0 <= extracted <= REVIEW_LIMIT and offset >= 0):
            raise ValueError('Invalid or large CPK entry')
        raw = source.read(entry)
        if len(raw) != stored:
            raise ValueError('Incomplete CPK entry')
    if raw.startswith(b'CRILAYLA'):
        size, packed = struct.unpack_from('<II', raw, 8)
        if size + 256 > REVIEW_LIMIT or packed + 272 > len(raw):
            raise ValueError('Invalid or large CRILAYLA payload')
        raw = mod_tools.cpk.crilayla(raw)
    if entry is not None and len(raw) != extracted:
        raise ValueError("Unexpected CPK extraction size")
    return hashlib.sha256(raw).digest()


def _review_payloads(owners, cancelled):
    digests = set()
    try:
        for _, source, entry in owners.values():
            if cancelled():
                return None
            digests.add(_digest(source, entry))
    except (ValueError, OSError, struct.error):
        return 'UNVERIFIED'
    return 'IDENTICAL' if len(digests) == 1 else 'DIFFERENT'


def _translation_overlaps(owners, cancelled):
    """Compare consecutive writers of each entry, even across unrelated mods."""
    writers, overlaps = {}, {}
    remaining = 2 * mod_tools.SHEET_REVIEW_LIMIT
    for name, (_, path, _) in owners.items():
        if cancelled():
            return None
        current, size = mod_tools.review_sheet(path, cancelled=cancelled,
                                               limit=min(mod_tools.SHEET_REVIEW_LIMIT, remaining))
        remaining -= size
        for number, text in current.items():
            if cancelled():
                return None
            if number in writers:
                previous, old = writers[number]
                overlaps.setdefault((previous, name, old == text), []).append(number)
            writers[number] = name, text
    return overlaps


def _xml_review(data, game, env, gameplay_writers, hooks, conflicts, warnings, identical, cancelled,
                *, limited=False):
    directory = Path(env.get('VW_PATCHES_DIR', data / 'patches'))
    if cancelled():
        return
    config = Path(env.get('VW_PATCHES_CONFIG', data / 'patches.json'))
    budget = patches.ReviewBudget()
    has_xml = directory.is_dir() and any(directory.glob('*.xml'))
    gameplay_required = limited or bool(gameplay_writers)
    if 'VW_GAMEPLAY_FILES' in env:
        try:
            gameplay_required = bool(json.loads(env['VW_GAMEPLAY_FILES']))
        except (ValueError, RecursionError):
            conflicts.append('[CONFLICT] Gameplay — invalid VW_GAMEPLAY_FILES')
            return
    if not gameplay_required and not has_xml:
        patches.external_selection([], config, budget=budget)
        return
    if not game or patches.game_title_id(game) != 'CUSA36381':
        if gameplay_required:
            conflicts.append('[CONFLICT] Gameplay — choose a supported Unicorn Overlord folder')
        else:
            warnings.append('[UNVERIFIED] XML — choose a supported Unicorn Overlord folder')
        return
    try:
        version = patches.eligible_version(game, gameplay=gameplay_required)
    except (ValueError, OSError, struct.error) as error:
        if not gameplay_required:
            raise
        conflicts.append(f'[CONFLICT] Gameplay — {error}')
        return
    if not version:
        warnings.append('[UNVERIFIED] XML — unsupported or missing executable')
        return

    def skipped(key, error):
        warnings.append(f'[SKIPPED] {key} — {error}')

    found = patches.external_patches(directory, version, None, {'CUSA36381'}, skipped=skipped,
                                     cancelled=cancelled, budget=budget)
    selected = patches.external_selection(found, config, budget=budget)
    if not selected or cancelled():
        return
    segments = patches.game_segments(game)
    counts = Counter(label for label, _, _ in selected)
    owners, mixed, overlaps = {}, {}, {}
    attribution = patches.ReviewBudget()
    try:
        for ordinal, (label, writes) in enumerate(patches.external_writes(
                selected, segments, skipped=skipped, cancelled=cancelled, budget=budget), 1):
            if counts[label] > 1:
                label = f'{label} (#{ordinal})'
            key = (ordinal, label)
            for at, raw in writes:
                if cancelled():
                    return
                for index in range(at, at + len(raw)):
                    for source in gameplay_writers.get(index, ()):
                        attribution.charge(1)
                        mixed[source, key] = None
                for previous, differs in gameplay.track_write(owners, key, at, raw):
                    pair = previous, key
                    overlaps[pair] = differs or overlaps.get(pair, False)
    except patches.ReviewLimit as error:
        warnings.append(f'[UNVERIFIED] XML — review limit reached ({error})')
    for source, (_, key) in mixed:
        conflicts.append(f'[CONFLICT] Gameplay/XML — {source} → {key}')
    for ((_, first), (_, second)), differs in overlaps.items():
        if differs:
            conflicts.append(f'[CONFLICT] XML — {first} → {second}')
        else:
            identical.append(f'[IDENTICAL] XML — {first} → {second}')
    if owners and hooks:
        warnings.append('[UNVERIFIED] XML and native hook interactions — ' + ', '.join(sorted(hooks)))


class ModManagerModel:
    """Headless state & operations for the Mod Manager (fully unit-testable without a display)."""

    def __init__(self, mods_dir, config_path, game_dir=None, *, data_dir=None):
        self.mods_dir = Path(mods_dir)
        self.config_path = Path(config_path)
        self.data_dir = Path(data_dir) if data_dir else self.config_path.parent
        self.game_dir = Path(game_dir) if game_dir else None

    def list_mods(self):
        """Return ordered list of mod row dicts from `mod_tools.cmd_status()`."""
        return mod_tools.cmd_status(self.mods_dir, self.config_path, self.game_dir)

    def save_profile(self, path):
        if Path(path).suffix.lower() != '.uomods':
            raise ValueError('Choose a .uomods file.')
        rows = self.list_mods()
        mod_tools.write_json(path, dict(format='uomods-1', order=[r['name'] for r in rows],
                                        disabled=[r['name'] for r in rows if not r['enabled']]))

    def load_profile(self, path):
        data = json.loads(Path(path).read_text(encoding='utf-8'))
        if not isinstance(data, dict) or data.get('format') != 'uomods-1':
            raise ValueError('Unknown profile format.')
        order, disabled = data.get('order'), data.get('disabled')
        for items in (order, disabled):
            if (not isinstance(items, list) or not all(isinstance(n, str) for n in items)
                    or len(items) != len(set(items))):
                raise ValueError('Invalid mod list.')
        if set(disabled) - set(order):
            raise ValueError('Unknown disabled mod.')
        installed = [row['name'] for row in self.list_mods()]
        missing = set(order) - set(installed)
        if missing:
            raise ValueError('Install missing mods first: ' + ', '.join(sorted(missing)))
        extra = [name for name in installed if name not in order]
        mod_tools._save_mods_config(self.config_path, order + extra, disabled + extra)

    def check_order(self, *, cancelled=lambda: False):
        if cancelled():
            return []
        env = os.environ.copy()
        for key in env.pop('VW_DERIVED', '').split(','):
            env.pop(key, None)
        if env.get('VW_SAFE_MODE') == '1':
            return ['[SKIPPED] Safe launch disables mods and external patches']
        names = mod_tools._names_for(self.game_dir)
        merge = (mods.archive_merge(self.game_dir) or {}) if self.game_dir else {}
        destination = merge.get('data_into', '').casefold()
        archives = {item.casefold() for item in merge.get('data_archives', ())}
        folders = {item.casefold() for item in merge.get('data_folders', ())}
        translations = {item.casefold() for item in merge.get('archives', ())}
        sheet_folders = {item.casefold() for item in merge.get('folders', ())}
        sheets = {}
        merged = archives | translations
        merged.update(item.casefold() for item in merge.get('slots', {}).values())
        targets, warnings, unreadable = {}, [], {}
        writers, overlaps, seen = {}, {}, set()
        all_writers = {}
        budget = patches.ReviewBudget()
        limited = False
        assignments = {}
        if env.get('VW_MODS_ENABLED', '1') == '1':
            enabled = {r['name']: r['version'] for r in self.list_mods() if r['enabled']}
        else:
            enabled = {}
            warnings.append('[SKIPPED] Mods disabled by VW_MODS_ENABLED')
        if 'VW_GAMEPLAY_FILES' in env:
            warnings.append('[UNVERIFIED] VW_GAMEPLAY_FILES overrides managed gameplay edits')
        earlier = {}
        for name, version in enabled.items():
            if cancelled():
                return []
            folder = self.mods_dir / name
            meta = mods.read_manifest(folder, strict=True)
            if meta:
                for field in ('requires', 'conflicts'):
                    refs = meta.get(field, [])
                    if not isinstance(refs, list) or not all(isinstance(r, str) for r in refs):
                        raise ValueError(f'{name} needs a list of folder names for {field}.')
                    if field == 'requires':
                        _check_requirements(name, refs, meta.get('minimum_versions', {}), earlier, warnings)
                    else:
                        for ref in refs:
                            if ref in enabled:
                                warnings.append(f'{name} conflicts with {ref}.')
            earlier[name] = version
            has_components = False
            for path, changes, hooks in _components(folder, seen, meta):
                has_components = True
                source_name = path.relative_to(self.mods_dir).as_posix()
                for key, value in hooks.items():
                    assignments.setdefault(key, []).append((source_name, value))
                if 'VW_GAMEPLAY_FILES' in env:
                    continue
                for at, data in changes:
                    if cancelled():
                        return []
                    if limited:
                        break
                    try:
                        budget.charge(len(data))
                    except patches.ReviewLimit as error:
                        limited = True
                        warnings.append(f'[UNVERIFIED] Gameplay — review limit reached ({error})')
                        break
                    for index in range(at, at + len(data)):
                        all_writers.setdefault(index, {})[source_name] = None
                    for previous, differs in gameplay.track_write(writers, source_name, at, data):
                        pair = previous, source_name
                        overlaps[pair] = differs or overlaps.get(pair, False)
            if not mods.content_roots(folder, names):
                if has_components:
                    continue
                warnings.append(f'{name} has no PC files to compare.')
                continue
            # Within a mod, loose files override the patch archive, then the base archive.
            for relative, source in mods.mod_files(folder, names):
                if cancelled():
                    return []
                path = relative.as_posix().casefold()
                if path in merged or (not self.game_dir and len(relative.parts) == 1 and path.endswith('.cpk')):
                    target = destination if path in archives else path
                    rank = int(path == target)
                    try:
                        archive = mod_tools.cpk.Archive(source, cancelled=cancelled)
                    except (OSError, ValueError, IndexError, KeyError, OverflowError, struct.error):
                        warnings.append(f'[UNVERIFIED] {name}/{relative.as_posix()} — unreadable archive')
                        unreadable[target, name] = max(rank, unreadable.get((target, name), -1))
                        continue
                    for entry in archive.files:
                        if cancelled():
                            return []
                        if path in translations and entry.casefold().endswith('.fms'):
                            sheets.setdefault(entry.casefold(), {})[name] = path
                        owners = targets.setdefault((target, entry.casefold()), {})
                        if name not in owners or owners[name][0] <= rank:
                            owners[name] = (rank, archive, entry)
                else:
                    top = relative.parts[0].casefold()
                    if top in sheet_folders and len(relative.parts) == 2 and path.endswith(('.fms', '.json')):
                        sheet = path.rsplit('.', 1)[0] + '.fms'
                        sheets.setdefault(sheet, {})[name] = path
                    target = destination if top in folders else None
                    targets.setdefault((target, path), {})[name] = (2, source, None)
        conflicts, identical = [], []
        for (first, second), differs in overlaps.items():
            if differs:
                conflicts.append(f'[CONFLICT] Gameplay — {first} → {second}')
            else:
                identical.append(f'[IDENTICAL] Gameplay overlap — {first} → {second}')
        _hook_review(assignments, env, warnings, identical)
        try:
            _xml_review(self.data_dir, self.game_dir, env, all_writers, assignments, conflicts,
                        warnings, identical, cancelled, limited=limited)
        except patches.ReviewLimit as error:
            warnings.append(f'[UNVERIFIED] XML — review limit reached ({error})')
        except (OSError, ValueError, struct.error, RecursionError) as error:
            warnings.append(f'[UNVERIFIED] XML — {error}')
        if cancelled():
            return []
        for sheet, sources in sheets.items():
            if len(set(sources.values())) > 1:
                warnings.append(f"[SHARED SHEET] {sheet} — {' → '.join(sources)}")
        for (archive, key), owners in targets.items():
            if cancelled():
                return []
            if len(owners) < 2:
                continue
            order = ' → '.join(owners)
            if archive is None and key.partition('/')[0] in sheet_folders and key.endswith('.json'):
                try:
                    matches = _translation_overlaps(owners, cancelled)
                except (OSError, ValueError, RecursionError):
                    warnings.append(f'[UNVERIFIED] {key} — {order}')
                    continue
                if matches is None:
                    return []
                if not matches:
                    identical.append(f'[DISJOINT] {key} — {order}')
                for (first, last, same), numbers in matches.items():
                    sample = ', '.join(str(n) for n in sorted(numbers)[:8])
                    if len(numbers) > 8:
                        sample += ', …'
                    count = '1 entry' if len(numbers) == 1 else f'{len(numbers)} entries'
                    status = 'IDENTICAL' if same else 'CONFLICT'
                    group = identical if same else conflicts
                    group.append(f'[{status}] {key} — {first} → {last} ({count}: {sample})')
                continue
            if all(entry is None for _, _, entry in owners.values()):
                warnings.append(f'{key} — {order}')
                continue
            if any(unreadable.get((archive, name), -1) >= value[0] for name, value in owners.items()):
                status = 'UNVERIFIED'
            else:
                status = _review_payloads(owners, cancelled)
                if status is None:
                    return []
            group = identical if status == 'IDENTICAL' else warnings
            group.append(f'[{status}] {archive}/{key} — {order}')
        return conflicts + warnings + identical

    def toggle(self, name):
        """Flip enabled/disabled state for `name`. Returns new enabled bool."""
        rows = self.list_mods()
        row = next((r for r in rows if r['name'] == name), None)
        if row is None:
            raise ValueError(f'Unknown mod: {name}')
        new_state = not row['enabled']
        mod_tools.cmd_set_enabled(self.config_path, name, new_state)
        return new_state

    def move(self, name, delta):
        """Move `name` up (delta < 0) or down (delta > 0) in load order. Returns new order list."""
        rows = self.list_mods()
        order = [r['name'] for r in rows]
        if name not in order:
            raise ValueError(f'Unknown mod: {name}')
        idx = order.index(name)
        new_idx = max(0, min(len(order) - 1, idx + delta))
        if new_idx == idx:
            return order
        order.pop(idx)
        order.insert(new_idx, name)
        mod_tools.cmd_set_order(self.config_path, order)
        return order

    def import_mod(self, source, name=None, overwrite=False):
        """Import a Switch or PC mod (folder or .zip) into `self.mods_dir`."""
        self.mods_dir.mkdir(parents=True, exist_ok=True)
        return mod_tools.cmd_import(
            Path(source), self.mods_dir, name=name, game_dir=self.game_dir, overwrite=overwrite)

    def inventory(self, name, *, cancelled=lambda: False):
        """Compare paths and sizes against the installed base and patch archives."""
        if cancelled():
            return []
        if not self.game_dir:
            raise ValueError('Choose the game folder before reviewing files.')
        changes = mod_tools.cmd_diff(self.mods_dir / name, self.game_dir, cancelled=cancelled)
        rows = []
        for kind, path, before, after in changes:
            if cancelled():
                return []
            if kind == 'modified':
                rows.append(f'[Existing path] {path} ({before} → {after} bytes)')
            elif kind == 'text-json':
                count = '1 entry' if after == 1 else f'{after} entries'
                rows.append(f'[Translation] {path} ({count})')
            else:
                rows.append(f'[Outside base/patch] {path} ({after} bytes)')
        return rows

    def validate_mod(self, name):
        """Validate installed mod `name`."""
        return mod_tools.cmd_validate(self.mods_dir / name, self.game_dir)

    def inspect_mod(self, name):
        """Return inspection summary + manifest for installed mod `name`."""
        mod_path = self.mods_dir / name
        info = switch_mods.inspect_mod(mod_path)
        info['manifest'] = mods.read_manifest(mod_path)
        return info

    def remove_mod(self, name):
        """Delete installed mod folder `name` and prune it from `mods.json`."""
        target = (self.mods_dir / name).resolve()
        root = self.mods_dir.resolve()
        if target == root or not target.is_relative_to(root):
            raise ValueError(f'Refusing to remove path outside mods directory: {name}')
        if not target.exists():
            raise ValueError(f'Mod folder does not exist: {name}')
        shutil.rmtree(target)
        if self.config_path.exists():
            order, disabled = mod_tools._load_mods_config(self.config_path)
            order = [n for n in order if n != name]
            disabled = [n for n in disabled if n != name]
            mod_tools._save_mods_config(self.config_path, order, disabled)


def _open_folder(path):
    path = Path(path)
    path.mkdir(parents=True, exist_ok=True)
    if os.name == 'nt':
        os.startfile(str(path))  # type: ignore[attr-defined]
    elif sys.platform == 'darwin':
        subprocess.Popen(['open', str(path)])
    else:
        subprocess.Popen(['xdg-open', str(path)])


def show_review(root, model, *, inventory=None):
    """Keep the mod list modal while scanning. Only the main thread touches Tk."""
    import tkinter as tk
    from tkinter import ttk
    from tkinter.scrolledtext import ScrolledText
    from threading import Event, Thread

    window = tk.Toplevel(root)
    window.title(f'File inventory — {inventory}' if inventory else 'Load order review')
    window.transient(root)
    window.geometry('720x400')
    text = ScrolledText(window, wrap='word', padx=10, pady=10)
    text.insert('1.0', 'Reading files…' if inventory else 'Checking enabled mods…')
    text.configure(state='disabled')
    text.pack(fill='both', expand=True)
    cancelled = Event()
    result = []

    def scan():
        try:
            if inventory:
                rows = model.inventory(inventory, cancelled=cancelled.is_set)
                result.append('\n'.join(rows) or 'No mounted files found.')
                return
            rows = model.check_order(cancelled=cancelled.is_set)
            result.append('\n'.join(rows) or 'No conflicts or dependency warnings found.')
        except Exception as error:
            result.append(f'Review failed: {error}')

    worker = Thread(target=scan, daemon=True)

    def close():
        if worker.is_alive():
            cancelled.set()
            button.configure(text='Stopping…', state='disabled')
        else:
            window.destroy()

    def poll():
        if worker.is_alive():
            window.after(50, poll)
        elif cancelled.is_set():
            window.destroy()
        else:
            text.configure(state='normal')
            text.delete('1.0', 'end')
            text.insert('1.0', result[0])
            text.configure(state='disabled')
            button.configure(text='Close')

    button = ttk.Button(window, text='Cancel', command=close)
    button.pack(pady=8)
    window.protocol('WM_DELETE_WINDOW', close)
    window.bind('<Escape>', lambda event: close())
    window.bind('<Destroy>', lambda event: cancelled.set() if event.widget == window else None)
    window.grab_set()
    button.focus_set()
    worker.start()
    window.after(50, poll)
    return text


def run_gui(mods_dir, config_path, game_dir=None, title='Unicorn Overlord — Mod Manager',
            on_launch=None, *, data_dir=None):
    """Launch the Tkinter Mod Manager window. Returns True if the user clicked 'Launch Game'."""
    import tkinter as tk
    from tkinter import filedialog, messagebox, ttk

    model = ModManagerModel(mods_dir, config_path, game_dir, data_dir=data_dir)
    launch_requested = {'value': False}

    root = tk.Tk()
    root.title(title)
    root.geometry('820x540')
    root.minsize(700, 440)

    main_frame = ttk.Frame(root, padding=12)
    main_frame.pack(fill='both', expand=True)

    header = ttk.Frame(main_frame)
    header.pack(fill='x', pady=(0, 8))
    ttk.Label(header, text='Installed Mods (later file replacements take priority)',
              font=('TkDefaultFont', 10, 'bold')).pack(side='left')
    game_label = f'Game: {Path(game_dir).name}' if game_dir else 'Game folder: not set'
    ttk.Label(header, text=game_label, foreground='#555').pack(side='right')

    # Main table
    table_frame = ttk.Frame(main_frame)
    table_frame.pack(fill='both', expand=True)
    cols = ('order', 'state', 'name', 'version', 'layout')
    tree = ttk.Treeview(table_frame, columns=cols, show='headings', selectmode='browse')
    tree.heading('order', text='#')
    tree.heading('state', text='Status')
    tree.heading('name', text='Mod Name')
    tree.heading('version', text='Version')
    tree.heading('layout', text='Type')
    tree.column('order', width=40, anchor='center', stretch=False)
    tree.column('state', width=80, anchor='center', stretch=False)
    tree.column('name', width=360, anchor='w')
    tree.column('version', width=90, anchor='center', stretch=False)
    tree.column('layout', width=80, anchor='center', stretch=False)

    vsb = ttk.Scrollbar(table_frame, orient='vertical', command=tree.yview)
    tree.configure(yscrollcommand=vsb.set)
    tree.pack(side='left', fill='both', expand=True)
    vsb.pack(side='right', fill='y')

    # Details panel
    details_var = tk.StringVar(value='Select a mod to inspect its contents, or import a Switch/PC mod.')
    details_box = ttk.LabelFrame(main_frame, text='Details', padding=8)
    details_box.pack(fill='x', pady=(8, 8))
    ttk.Label(details_box, textvariable=details_var, wraplength=760, justify='left').pack(anchor='w')

    def selected_name():
        sel = tree.selection()
        if not sel:
            return None
        return tree.item(sel[0], 'values')[2]

    def update_details(_event=None):
        name = selected_name()
        if not name:
            details_var.set('Select a mod to inspect its contents, or import a Switch/PC mod.')
            return
        try:
            info = model.inspect_mod(name)
        except Exception as exc:
            details_var.set(f'Error inspecting {name}: {exc}')
            return
        parts = []
        manifest = info.get('manifest') or {}
        skipped = manifest.get('skipped_switch_patches')
        for component in skipped if isinstance(skipped, list) else ():
            parts.append(f'Skipped: {component}')
        if manifest.get('description'):
            parts.append(str(manifest['description']))
        if manifest.get('author'):
            parts.append(f'Author: {manifest["author"]}')
        cpk_count = len(info.get('cpks', ()))
        loose_count = len(info.get('loose_files', ()))
        parts.append(f'CPKs: {cpk_count}, Loose files: {loose_count}')
        if isinstance(manifest.get('native_env'), dict) and manifest['native_env']:
            hooks_str = ', '.join(f'{k}={v}' for k, v in manifest['native_env'].items())
            parts.append(f'PS4 native hooks: {hooks_str}')
        for ep in info.get('exefs_patches', ()):
            tr = ep.get('translated')
            if tr:
                parts.append(f'Switch exefs {ep["file"]} -> Auto-translated ({tr["name"]})')
            else:
                parts.append(f'Switch exefs {ep["file"]} (ARM64 — not runnable on PS4)')
        if info.get('cheat_files'):
            parts.append(f'Atmosphere cheats: {", ".join(info["cheat_files"])} (not supported on PS4)')
        details_var.set('  |  '.join(parts))

    def refresh(select_name=None):
        current = select_name or selected_name()
        for item in tree.get_children():
            tree.delete(item)
        for row in model.list_mods():
            state = 'ON' if row['enabled'] else 'OFF'
            iid = tree.insert('', 'end', values=(
                row['index'], state, row['name'], row['version'] or '-', row['layout'].upper()))
            if row['name'] == current:
                tree.selection_set(iid)
                tree.see(iid)
        update_details()

    def do_toggle(_event=None):
        name = selected_name()
        if not name:
            return
        model.toggle(name)
        refresh(name)

    def do_move(delta):
        name = selected_name()
        if not name:
            return
        model.move(name, delta)
        refresh(name)

    def do_import_zip():
        path = filedialog.askopenfilename(
            parent=root, title='Import Switch or PC Mod (.zip)',
            filetypes=[('ZIP archives', '*.zip'), ('All files', '*.*')])
        if not path:
            return
        _run_import(Path(path))

    def do_import_folder():
        path = filedialog.askdirectory(parent=root, title='Import Switch or PC Mod Folder')
        if not path:
            return
        _run_import(Path(path))

    def _run_import(source):
        try:
            res = model.import_mod(source, overwrite=False)
        except ValueError as exc:
            if 'already exists' in str(exc):
                if not messagebox.askyesno('Overwrite Mod?', f'{exc}\n\nReplace existing mod?', parent=root):
                    return
                try:
                    res = model.import_mod(source, overwrite=True)
                except Exception as error:
                    messagebox.showerror('Import Failed', str(error), parent=root)
                    return
            else:
                messagebox.showerror('Import Failed', str(exc), parent=root)
                return
        except Exception as exc:
            messagebox.showerror('Import Failed', str(exc), parent=root)
            return
        lines = [
            f'Imported ({res["kind"]}) to {Path(res["dest"]).name}',
            f'Files copied: {res["files_copied"]}, CPKs converted: {res["cpks_converted"]}, '
            f'Switch textures converted: {res["ftx_converted"]}',
        ]
        for ep in res.get('exefs_patches', ()):
            tr = ep.get('translated')
            if tr:
                lines.append(f'Auto-translated exefs: {ep["file"]} -> {tr["name"]}')
            else:
                lines.append(f'Warning: Switch ARM64 exefs {ep["file"]} cannot run directly on PS4.')
        lines.extend(res.get('warnings', ()))
        if res.get('warnings') or any(not ep.get('translated') or ep['translated'].get('warning') for ep in res.get('exefs_patches', ())):
            messagebox.showwarning('Partial import', '\n'.join(lines), parent=root)
        else:
            messagebox.showinfo('Mod Imported', '\n'.join(lines), parent=root)
        refresh(Path(res['dest']).name)

    def do_validate():
        name = selected_name()
        if not name:
            return
        res = model.validate_mod(name)
        status = ('WARNINGS' if res['warnings'] else 'OK') if res['ok'] else 'FAILED'
        lines = [f'Status: {status} (layout: {res["layout"]})']
        for w in res['warnings']:
            lines.append(f'WARNING: {w}')
        for e in res['errors']:
            lines.append(f'ERROR: {e}')
        if res['ok'] and not res['warnings']:
            lines.append('No issues found.')
        messagebox.showinfo(f'Validate: {name}', '\n'.join(lines), parent=root)

    def do_remove():
        name = selected_name()
        if not name:
            return
        if not messagebox.askyesno('Remove Mod', f'Delete mod "{name}" from {model.mods_dir}?', parent=root):
            return
        try:
            model.remove_mod(name)
        except Exception as exc:
            messagebox.showerror('Remove Failed', str(exc), parent=root)
            return
        refresh()

    def do_launch():
        launch_requested['value'] = True
        root.destroy()

    # Action buttons
    btn_row1 = ttk.Frame(main_frame)
    btn_row1.pack(fill='x', pady=(0, 6))
    ttk.Button(btn_row1, text='Enable / Disable', command=do_toggle).pack(side='left', padx=(0, 6))
    ttk.Button(btn_row1, text='Move Up', command=lambda: do_move(-1)).pack(side='left', padx=(0, 6))
    ttk.Button(btn_row1, text='Move Down', command=lambda: do_move(1)).pack(side='left', padx=(0, 12))
    ttk.Button(btn_row1, text='Validate', command=do_validate).pack(side='left', padx=(0, 6))
    ttk.Button(btn_row1, text='Remove', command=do_remove).pack(side='left')
    ttk.Button(btn_row1, text='Refresh', command=refresh).pack(side='right')

    btn_row2 = ttk.Frame(main_frame)
    btn_row2.pack(fill='x')
    ttk.Button(btn_row2, text='Import Mod (.zip)…', command=do_import_zip).pack(side='left', padx=(0, 6))
    ttk.Button(btn_row2, text='Import Mod Folder…', command=do_import_folder).pack(side='left', padx=(0, 6))
    ttk.Button(btn_row2, text='Open Mods Folder', command=lambda: _open_folder(model.mods_dir)).pack(side='left')
    if on_launch is not None:
        ttk.Button(btn_row2, text='Launch Game', command=do_launch).pack(side='right', padx=(6, 0))
    ttk.Button(btn_row2, text='Close', command=root.destroy).pack(side='right')

    def profile(action):
        try:
            if action == 'inventory':
                name = selected_name()
                if name:
                    show_review(root, model, inventory=name)
                else:
                    messagebox.showinfo('File inventory', 'Select a mod first.', parent=root)
                return
            if action == 'check':
                show_review(root, model)
                return
            choose = filedialog.asksaveasfilename if action == 'save' else filedialog.askopenfilename
            path = choose(parent=root, defaultextension='.uomods', filetypes=[('Mod profile', '*.uomods')])
            if path and action == 'save':
                model.save_profile(path)
            elif path and messagebox.askyesno('Load profile', 'Replace the load order and disable mods absent from this profile?', parent=root):
                model.load_profile(path)
                refresh()
        except (ValueError, OSError, RuntimeError) as exc:
            messagebox.showerror('Mod profile', str(exc), parent=root)

    profiles = ttk.Frame(main_frame)
    profiles.pack(fill='x', pady=(6, 0))
    for action, label in [('save', 'Save profile'), ('load', 'Load profile'), ('check', 'Check conflicts'),
                          ('inventory', 'File inventory')]:
        ttk.Button(profiles, text=label, command=lambda a=action: profile(a)).pack(side='left', padx=(0, 6))

    tree.bind('<<TreeviewSelect>>', update_details)
    tree.bind('<Double-1>', do_toggle)
    tree.bind('<space>', do_toggle)

    refresh()
    root.mainloop()
    if launch_requested['value'] and on_launch is not None:
        on_launch()
    return launch_requested['value']


def main():
    parser = argparse.ArgumentParser(description='Unicorn Overlord PC — GUI Mod Manager')
    parser.add_argument('--mods-dir', type=Path, default=Path('mods'))
    parser.add_argument('--config', type=Path, default=Path('mods.json'))
    parser.add_argument('--game', type=Path, default=None)
    args = parser.parse_args()
    run_gui(args.mods_dir, args.config, args.game)


if __name__ == '__main__':
    main()
