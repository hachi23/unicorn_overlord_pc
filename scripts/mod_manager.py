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
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

import mod_tools
import mods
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


class ModManagerModel:
    """Headless state & operations for the Mod Manager (fully unit-testable without a display)."""

    def __init__(self, mods_dir, config_path, game_dir=None):
        self.mods_dir = Path(mods_dir)
        self.config_path = Path(config_path)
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

    def check_order(self):
        names = mod_tools._names_for(self.game_dir)
        targets, warnings = {}, []
        enabled = {r['name']: r['version'] for r in self.list_mods() if r['enabled']}
        earlier = {}
        for name, version in enabled.items():
            folder = self.mods_dir / name
            manifest = folder / 'mod.json'
            if manifest.is_file():
                meta = json.loads(manifest.read_text(encoding='utf-8'))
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
            if not mods.content_roots(folder, names):
                warnings.append(f'{name} has no PC files to compare.')
                continue
            for relative, source in mods.mod_files(folder, names):
                path = relative.as_posix().casefold()
                keys = (path,)
                if path.endswith('.cpk'):
                    keys = (path + '/' + entry.casefold() for entry in mod_tools.cpk.Archive(source).files)
                for key in keys:
                    targets.setdefault(key, []).append(name)
        for key, owners in targets.items():
            if len(owners) > 1:
                warnings.append(f"{key} — {' → '.join(owners)}")
        return warnings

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

    def validate_mod(self, name):
        """Validate installed mod `name`."""
        return mod_tools.cmd_validate(self.mods_dir / name, self.game_dir)

    def inspect_mod(self, name):
        """Return inspection summary + manifest for installed mod `name`."""
        mod_path = self.mods_dir / name
        info = switch_mods.inspect_mod(mod_path)
        manifest = {}
        mp = mod_path / 'mod.json'
        if mp.is_file():
            try:
                manifest = json.loads(mp.read_text(encoding='utf-8'))
            except (OSError, json.JSONDecodeError):
                manifest = {}
        info['manifest'] = manifest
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


def run_gui(mods_dir, config_path, game_dir=None, title='Unicorn Overlord — Mod Manager',
            on_launch=None):
    """Launch the Tkinter Mod Manager window. Returns True if the user clicked 'Launch Game'."""
    import tkinter as tk
    from tkinter import filedialog, messagebox, ttk

    model = ModManagerModel(mods_dir, config_path, game_dir)
    launch_requested = {'value': False}

    root = tk.Tk()
    root.title(title)
    root.geometry('820x540')
    root.minsize(700, 440)

    main_frame = ttk.Frame(root, padding=12)
    main_frame.pack(fill='both', expand=True)

    header = ttk.Frame(main_frame)
    header.pack(fill='x', pady=(0, 8))
    ttk.Label(header, text='Installed Mods (later mods in load order win conflicts)',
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
        for component in manifest.get('skipped_switch_patches', []):
            parts.append(f'Skipped: {component}')
        if manifest.get('description'):
            parts.append(manifest['description'])
        if manifest.get('author'):
            parts.append(f'Author: {manifest["author"]}')
        cpk_count = len(info.get('cpks', ()))
        loose_count = len(info.get('loose_files', ()))
        parts.append(f'CPKs: {cpk_count}, Loose files: {loose_count}')
        if manifest.get('native_env'):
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
            if action == 'check':
                warnings = model.check_order()
                report = '\n'.join(warnings[:18]) or 'No overlapping paths or dependency warnings found.'
                if len(warnings) > 18:
                    report += f'\n…and {len(warnings) - 18} more.'
                messagebox.showinfo('Load order review', report, parent=root)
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
    for action, label in [('save', 'Save profile'), ('load', 'Load profile'), ('check', 'Check conflicts')]:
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
