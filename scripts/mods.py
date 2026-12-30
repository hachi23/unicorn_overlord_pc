#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Merge loose-file mods through links, preserving the original game and mod files."""
import argparse
import errno
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import sys
import tempfile

import cpk
import ftx
import switch_mods


def child(folder, name):
    """`name` inside `folder`, matching an existing entry case-insensitively (mods made on
    Windows often differ from the game's lower-case names)."""
    folder = Path(folder)
    for entry in (folder.iterdir() if folder.is_dir() else ()):
        if entry.name.casefold() == name.casefold():
            return entry
    return folder / name


# The game's own executable and system folders: mods may not replace them.
SYSTEM = ('eboot.bin', 'sce_module', 'sce_sys')


def archive_merge(game):
    """The game's mod_archive_merge (game_profiles.py), or None."""
    from game_profiles import profile
    from patches import game_title_id
    return profile(game_title_id(game)).get('mod_archive_merge')


def game_names(game):
    """Case-folded names of the game folder's top-level content (CPK archives, data folders,
    ...), the archives a mod may bring to be merged into the game's (archive_merge) and the
    folders of loose files merged the same way: the paths a mod may replace or add under."""
    merge = archive_merge(game) or {}
    return ({e.name.casefold() for e in Path(game).iterdir()} - set(SYSTEM) |
            {name.casefold() for name in (*merge.get('archives', ()), *merge.get('folders', ()),
                                          *merge.get('data_archives', ()),
                                          *merge.get('data_folders', ()))})


def content_roots(folder, names):
    """All content root directories inside `folder` (usually 1, or multiple when a Switch
    emulator bundle ships multiple `<TitleID>/<mod>/romfs/` sub-mods)."""
    folder = Path(folder)
    if not folder.is_dir():
        return []
    for base in (folder, child(folder, 'app0')):
        if base.is_dir() and any(e.name.casefold() in names for e in base.iterdir()):
            return [base]
    layout = switch_mods.find_switch_layout(folder)
    matched = [r for r in layout.romfs_dirs
               if r.is_dir() and any(e.name.casefold() in names for e in r.iterdir())]
    if matched:
        return matched
    entries = [e for e in folder.iterdir() if not e.name.startswith('.')]
    folders = [e for e in entries if e.is_dir()]
    if len(folders) == 1 and not [e for e in entries if e.is_file() and
                                  e.suffix.casefold() not in ('.txt', '.md', '.jpg', '.jpeg', '.png',
                                                              '.ini', '.json', '.url', '.pdf')]:
        return content_roots(folders[0], names)
    return []


def content_root(folder, names):
    """Where a mod's files are: the folder (or its app0/, or a Switch romfs/ /
    atmosphere/contents/<TitleID>/romfs/ layout) when it holds some of the game's top-level
    `names`, else the same inside its only subfolder (an archive extracted into a folder of its
    name); None when there is no such layout."""
    roots = content_roots(folder, names)
    return roots[0] if roots else None


NATIVE_VALUES = {
    'VW_BATTLE_PREVIEW': ('0', '1', '2'),
    'VW_UNLOCK_TRUE_ZENOIRAN': ('0', '1'),
    'VW_BATTLE_TIMER_FREEZE': ('0', '1'),
}


def read_manifest(folder, *, strict=False):
    """Allow broken mods to be listed and disabled. Report errors during explicit review."""
    path = Path(folder) / 'mod.json'
    if not path.is_file():
        return {}
    try:
        meta = json.loads(path.read_text(encoding='utf-8'))
        if not isinstance(meta, dict):
            raise ValueError('expected a JSON object')
        return meta
    except (OSError, ValueError) as error:
        if strict:
            raise ValueError(f'{path.parent.name}/mod.json: {error}') from error
        return {}


def manifest_hooks(meta, name):
    hooks = meta.get('native_env', {})
    if not isinstance(hooks, dict):
        return {}
    for key, value in hooks.items():
        if value not in NATIVE_VALUES.get(key, ()):
            raise ValueError(f'{name}: unsupported native hook or value for {key}')
    return hooks


def _has_native_env_manifest(folder):
    hooks = read_manifest(folder).get('native_env')
    return isinstance(hooks, dict) and bool(hooks)


def is_mod_folder(folder, names):
    """True if `folder` has game files, Switch exefs patches, or a `mod.json` with `native_env`."""
    if (Path(folder) / 'gameplay.json').is_file() or content_roots(folder, names):
        return True
    if switch_mods.find_switch_layout(folder).exefs_dirs:
        return True
    return _has_native_env_manifest(folder)


def discover(root, names):
    """Named mods: folders of `root` with an accepted layout (content_root, Switch exefs, or
    `mod.json` with `native_env`)."""
    root = Path(root)
    if not root.is_dir():
        return []
    return sorted((p.name for p in root.iterdir() if p.is_dir()
                   and not p.name.startswith(('.import-', '.previous-')) and is_mod_folder(p, names)),
                  key=lambda name: (name.casefold(), name))


def selected(root, config, names):
    available = discover(root, names)
    if not config or not Path(config).is_file():
        return available
    settings = json.loads(Path(config).read_text())
    disabled_names = settings.get('disabled', [])
    if not isinstance(disabled_names, list) or not all(isinstance(n, str) for n in disabled_names):
        raise ValueError('Disabled mods must be a list of folder names')
    disabled = set(disabled_names)
    order = settings.get('order', [])
    if not isinstance(order, list) or not all(isinstance(n, str) for n in order):
        raise ValueError('Mod order must be a list of folder names')
    # New folders are enabled automatically and appended in alphabetical order.
    return list(dict.fromkeys(n for n in [*order, *available]
                             if n in available and n not in disabled))


def mod_files(folder, names):
    """(game path, source) of every file a mod replaces or adds under the game's top-level
    `names`."""
    roots = content_roots(folder, names)
    if not roots:
        raise ValueError(f'{folder}: expected some of the game folder\'s files or folders inside the mod')
    for root in roots:
        root = root.resolve()
        for directory, folders, files in os.walk(root, followlinks=False):
            directory = Path(directory)
            for name in [*folders, *files]:
                if (directory / name).is_symlink():
                    raise ValueError(f'Mod symlinks are unsupported: {directory / name}')
            for name in sorted(files):
                source = directory / name
                relative = source.relative_to(root)
                # Readme/metadata stay outside the mounted game. Executable patches use the patch
                # compiler (patches.py), with address validation.
                top = relative.parts[0].casefold()
                if top in SYSTEM:
                    raise ValueError(f'Executable/system replacement is unsupported: {source}')
                if top == 'msgsheet' and (len(relative.parts) != 2 or relative.suffix.casefold() not in ('.json', '.fms')):
                    continue
                if top not in names:
                    continue
                if not source.is_file():
                    raise ValueError(f'Not a regular mod file: {source}')
                yield relative, source


# Windows without the symlink privilege (Developer Mode off): directories become junctions
# (or real directories when the filesystem rejects junctions, e.g. exFAT/FAT32), and files
# hard links (exclusive copies when hard links are unavailable). Those are not symlinks, so
# the overlay remembers what it linked and where to.
WINDOWS = os.name == 'nt'
LINKED = {}


def _entry_exists(path):
    """Whether `path` exists as any entry (including broken symlinks or junctions)."""
    try:
        os.lstat(path)
        return True
    except FileNotFoundError:
        return False


def _is_ordinary_empty_dir(path):
    """Whether `path` is an ordinary (non-symlink, non-reparse-point) empty directory."""
    try:
        st = os.lstat(path)
    except FileNotFoundError:
        return False
    if not stat.S_ISDIR(st.st_mode):
        return False
    if path.is_symlink() or (hasattr(path, 'is_junction') and path.is_junction()):
        return False
    if getattr(st, 'st_file_attributes', 0) & getattr(stat, 'FILE_ATTRIBUTE_REPARSE_POINT', 0x400):
        return False
    return next(path.iterdir(), None) is None


def _copy_file(target, link):
    """Exclusive byte copy: avoids CopyFile2 quirks (WinError 1), never overwrites an existing
    hard link, and does not copy read-only attributes that break Windows cleanup."""
    with open(target, 'rb') as src, open(link, 'xb') as dst:
        shutil.copyfileobj(src, dst, 1024 * 1024)


def make_link(link, target, seen=None):
    if _entry_exists(link):
        raise FileExistsError(errno.EEXIST, 'Overlay target already exists', str(link))
    try:
        link.symlink_to(target, target_is_directory=target.is_dir())
        return
    except OSError:
        if not WINDOWS:
            raise
    if target.is_dir():
        import _winapi
        try:
            _winapi.CreateJunction(str(target), str(link))
        except OSError:
            # CPython's CreateJunction calls CreateDirectoryW before FSCTL_SET_REPARSE_POINT
            # and leaves the empty directory behind when the volume rejects reparse points
            # (e.g. exFAT/FAT32 returning WinError 1 "Incorrect function", #121).
            if _entry_exists(link):
                if not _is_ordinary_empty_dir(link):
                    raise
            else:
                link.mkdir()
            resolved = target.resolve(strict=True)
            seen = set() if seen is None else seen
            if resolved in seen:
                raise ValueError(f'Directory cycle while building overlay: {target}')
            next_seen = seen | {resolved}
            for entry in target.iterdir():
                make_link(link / entry.name, entry, next_seen)
            return
    else:
        try:
            os.link(target, link)
        except OSError:
            _copy_file(target, link)
    LINKED[str(link)] = target


def symlinks_work(directory):
    try:
        probe = Path(tempfile.mkdtemp(prefix='link-test-', dir=directory))
    except OSError:
        return False
    try:
        (probe / 'link').symlink_to(probe, target_is_directory=True)
        return True
    except OSError:
        return False
    finally:
        shutil.rmtree(probe, ignore_errors=True)


def _hardlinks_work(directory, sample_file):
    """Whether `directory` can host a hard link to `sample_file`."""
    try:
        probe = Path(tempfile.mkdtemp(prefix='link-test-', dir=directory))
    except OSError:
        return False
    try:
        os.link(sample_file, probe / 'link')
        return True
    except OSError:
        return False
    finally:
        shutil.rmtree(probe, ignore_errors=True)


def is_link(path):
    return path.is_symlink() or str(path) in LINKED or (hasattr(path, 'is_junction') and path.is_junction())


def link_target(path):
    return LINKED.get(str(path)) or path.resolve(strict=True)


def remove_link(path):
    if hasattr(path, 'is_junction') and path.is_junction():
        os.rmdir(path)
    else:
        path.unlink()
    LINKED.pop(str(path), None)


def expand(directory):
    """Materialize one directory level; never write through a directory link."""
    if is_link(directory):
        target = link_target(directory)
        if not target.is_dir():
            raise ValueError(f'File/directory conflict at {directory.name}')
        remove_link(directory)
        directory.mkdir()
        for entry in target.iterdir():
            make_link(directory / entry.name, entry)
    elif directory.exists() and not directory.is_dir():
        raise ValueError(f'File/directory conflict at {directory.name}')
    else:
        directory.mkdir(exist_ok=True)


def child_name(archive, name):
    """`name` as `archive` spells it."""
    return next(n for n in archive.files if n.casefold() == name.casefold())


# Where the entries of the Switch 1.0.0 text sheets go in the PS4 v01.04 (= Switch 1.05) ones:
# {sheet: {'from': 1.0.0 count, 'to': count, 'runs': [[index, 1.0.0 index, length], ...]}}
# (tools/re/switch_text_map.py).
SWITCH_100 = Path(__file__).with_name('switch_text_100.json')
SWITCH_FONTS = 'switch_fonts'  # in the overlay: the fonts write_slots converted


def fit_sheets(files, reference, memory):
    """Gives each text sheet in `files` (casefolded name -> (name, archive, name there)) the
    number of entries of the sheet of that name in `reference` (the game's own language archive):
    the game reads entries by number, and a short sheet crashed it at start (#83, #85: the
    Switch 1.0.0 archives). A Switch 1.0.0 sheet is laid out again with SWITCH_100; an entry
    1.05 added keeps the reference's text (English with the fan patch). Any other short sheet is
    filled up at its end from the reference. Returns the names of the sheets changed."""
    import fms
    table = json.loads(SWITCH_100.read_text())
    changed = []
    for key, (spelling, archive, original) in list(files.items()):
        if not key.endswith('.fms') or archive is reference:
            continue
        try:
            template = cpk.crilayla(reference.read(child_name(reference, spelling)))
            ours = fms.parse(template)
            theirs = fms.parse(memory.read(original) if archive is memory else cpk.crilayla(archive.read(original)))
        except (StopIteration, KeyError, ValueError):
            continue  # not a sheet the game has, or not a text sheet
        if len(theirs) == len(ours):
            continue
        layout = next((t for n, t in table.items() if n.casefold() == key), None)
        strings = list(ours)
        if layout and (layout['from'], layout['to']) == (len(theirs), len(ours)):
            for start, source, length in layout['runs']:
                strings[start:start + length] = theirs[source:source + length]
        elif len(theirs) < len(ours):
            strings[:len(theirs)] = theirs
        else:
            continue  # longer: the game never reads past its own count
        memory.add(spelling, fms.build(strings, template))
        files[key] = (spelling, memory, spelling)
        changed.append(spelling)
    return changed


class Pictures:
    """Switch textures (.ftx, NVT) of a mod or language archive as PS4 ones (ftx.convert), with
    the game's file of the same name (merge['pictures_from'] in `overlay`, the first that has
    it) as the template: a translation's fonts (#84). Each is converted once per start, and kept
    in `cache` (a folder) for the next starts: converting takes seconds a texture."""

    def __init__(self, overlay, merge, cache=None):
        self.templates = [cpk.Archive(child(overlay, name)) for name in merge.get('pictures_from', ())
                          if child(overlay, name).exists()]
        self.done = {}
        self.cache, self.used = (Path(cache) if cache else None), set()

    def _find_template(self, name):
        key = name.casefold()
        for t in self.templates:
            if name in t.files:
                return t.read(name)
            match = next((n for n in t.files if n.casefold() == key), None)
            if match is not None:
                return t.read(match)
        return None

    def __call__(self, archive, name):
        """The PS4 file for `name` in `archive`, or None (not a Switch texture, no template, or a
        layout ftx.convert does not handle)."""
        key = (str(archive.path), name)
        if key not in self.done:
            self.done[key] = self._cached(archive.read(name), self._find_template(name))
        return self.done[key]

    def convert_loose(self, name, stored):
        """The PS4 file for loose Switch texture bytes `stored` at internal path `name`, or None."""
        return self._cached(stored, self._find_template(name))

    def _cached(self, stored, template):
        import hashlib
        digest = hashlib.sha256(stored + b'\0' + (template or b'')).hexdigest()
        path = self.cache / f'{digest}.ftx' if self.cache else None
        if path:
            self.used.add(path.name)
            try:
                data = path.read_bytes()
                return data or None  # empty: not convertible
            except OSError:
                pass
        data = self._convert(stored, template)
        if path:
            try:
                self.cache.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data or b'')
            except OSError:
                pass
        return data

    @staticmethod
    def _convert(stored, template):
        import ftx
        try:
            data = cpk.crilayla(stored)
            if template and ftx.is_switch(data):
                return ftx.convert(data, cpk.crilayla(template))
        except ValueError:  # e.g. the 1.05 French Help_St_Break1.ftx, whose stream is damaged
            pass
        return None

    def prune(self):
        """Removes the cached textures this start did not use."""
        if self.cache and self.cache.is_dir():
            for path in self.cache.glob('*.ftx'):
                if path.name not in self.used:
                    try:
                        path.unlink()
                    except OSError:
                        pass


def older_switch(archive):
    """Whether `archive` is a Switch 1.0.0 language archive (a sheet has the 1.0.0 entry count of
    SWITCH_100). Only its text sheets (and textures) are used: its GUI/Interface.mbs is the 1.0.0
    layout, without the rows later updates added, and broke the Options screen."""
    import fms
    for sheet, layout in json.loads(SWITCH_100.read_text()).items():
        try:
            return len(fms.parse(cpk.crilayla(archive.read(child_name(archive, sheet))))) == layout['from']
        except (StopIteration, KeyError, ValueError):
            continue
    return False


def merge_archives(overlay, merge, archives, loose=(), pictures=None):
    """Writes each of the game's merge['into'] archives in `overlay` again with the files of
    `archives` ((mod, path) in mod order: a later mod's file wins) in place of or beside its own;
    names ending in merge['skip'] (Switch textures) are converted (Pictures) or left out. Then the `loose` files ((mod, path in the
    archive, source) in mod order): a .fms sheet replaces the archive's, a .json one replaces
    the entries it lists (fms.apply). The merge['rewrap'] sheets an archive brings get line
    breaks where the PS4 boxes need them (fms.rewrap)."""
    import fms
    sources = [(mod, cpk.Archive(path)) for mod, path in archives]
    rewrapped = {}  # the same sheet for each target archive
    mods = list(dict.fromkeys([m for m, _ in archives] + [m for m, _, _ in loose]))
    pictures = pictures or Pictures(overlay, merge)
    for target in merge['into']:
        destination = child(overlay, target)
        if not is_link(destination):
            continue
        base = cpk.Archive(link_target(destination))
        files = {name.casefold(): (name, base, name) for name in base.files}
        taken, skipped, converted = set(), 0, 0
        memory = cpk.Memory()
        for mod, archive in sources:
            text_only = older_switch(archive)
            for name in archive.files:
                spelling = files.get(name.casefold(), (name,))[0]
                if name.casefold().endswith(tuple(merge.get('skip', ()))):
                    try:
                        is_ps4_tex = ftx.is_ps4(cpk.crilayla(archive.read(name)))
                    except ValueError:
                        is_ps4_tex = False
                    if is_ps4_tex:
                        files[name.casefold()] = (spelling, archive, name)
                        taken.add(name.casefold())
                        continue
                    data = pictures(archive, name)
                    if data is None:
                        skipped += 1
                        continue
                    memory.add(spelling, data)
                    files[name.casefold()] = (spelling, memory, spelling)
                    taken.add(name.casefold())
                    converted += 1
                    continue
                if text_only and not name.casefold().endswith('.fms'):
                    continue
                files[name.casefold()] = (spelling, archive, name)
                taken.add(name.casefold())
        fitted = fit_sheets(files, base, memory)
        for sheet in merge.get('rewrap', ()):
            spelling, archive, original = files.get(sheet.casefold(), (None, base, None))
            if archive is base:
                continue
            key = (id(archive), original)
            if key not in rewrapped:
                ours = fms.parse(cpk.crilayla(base.read(child_name(base, sheet))))
                theirs = cpk.crilayla(archive.read(original))
                rewrapped[key] = fms.build(fms.rewrap(fms.parse(theirs), ours), theirs)
            memory.add(spelling, rewrapped[key])
            files[sheet.casefold()] = (spelling, memory, spelling)
        for mod, name, source in loose:
            sheet = name.rsplit('.', 1)[0] + '.fms'
            if sheet.casefold() not in files:
                raise ValueError(f'{mod}: {name}: {destination.name} has no {sheet}')
            spelling, archive, original = files[sheet.casefold()]
            if name.casefold().endswith('.json'):
                try:
                    overrides = json.loads(source.read_text(encoding='utf-8-sig'))
                except json.JSONDecodeError as error:
                    raise ValueError(f'{mod}: {name}: {error}') from None
                current = memory.read(original) if archive is memory else cpk.crilayla(archive.read(original))
                data = fms.apply(current, overrides, f'{mod}: {name}')
            else:
                data = source.read_bytes()
                fms.parse(data)
            memory.add(spelling, data)
            files[sheet.casefold()] = (spelling, memory, spelling)
            taken.add(sheet.casefold())
        remove_link(destination)
        cpk.write(destination, {name: (archive, original) for name, archive, original in files.values()})
        print(f'Mods (experimental): {destination.name}: {len(taken)} files from {", ".join(mods)}'
              f'{f", {converted} Switch textures converted" if converted else ""}'
              f'{f", {skipped} left out (another platform)" if skipped else ""}', file=sys.stderr)
        print_fitted(destination.name, fitted)


def print_fitted(archive, sheets):
    if sheets:
        print(f'Languages: {archive}: {len(sheets)} text sheets fitted to this version\'s entries '
              f'(an older Switch archive: only its text is used): {", ".join(sheets)}', file=sys.stderr)


def language_files(folder, slots):
    """(label, path, slot) of the language archives (`slots`, matched without case) in
    `folder` or one folder level below it (a dump's romfs folder copied as it is), sorted by
    path; each fills the slot of its own name."""
    folder = Path(folder) if folder else None
    if not folder or not folder.is_dir():
        return []
    wanted = {name.casefold() for name in slots}
    found = [p for p in folder.iterdir() if p.is_file() and p.name.casefold() in wanted]
    found += [p for d in folder.iterdir() if d.is_dir() for p in d.iterdir()
              if p.is_file() and p.name.casefold() in wanted]
    return [(folder.name, p, p.name) for p in sorted(found)]


# The text language the game starts with (build_overlay: 'auto' becomes 'english' with the fan
# English patch); main() prints it after the folder for run.py.
TEXT_LANGUAGE = 'auto'
# Native runtime env overrides translated from known Switch exefs mods (written to out/mod_env.json).
TRANSLATED_ENV = {}

ENGLISH_PATCH = 'the English patch'  # the label of its archive among the language sources

def english_text(path, *, strict=False):
    """Whether a language archive's text is mostly Latin letters (the fan English patch's
    Unicorn_TW/CN.CPK) rather than CJK, judged from MsgSheet/UcSysMsg.fms."""
    try:
        text = cpk.Archive(path).extract('MsgSheet/UcSysMsg.fms')
    except (OSError, ValueError, KeyError):
        if strict:
            raise
        return False
    if strict and not text.startswith(b'FMSB'):
        raise ValueError('Unrecognized text archive')
    latin = sum(text.count(c) for c in b'etaoinsrhl')
    return latin > sum(1 for b in text if 0xe0 <= b <= 0xef)


def _data_cache_key(base_path, data_archives, data_loose, mod_order=None):
    """Cache key for a merged UnicornPatch.CPK: base archive + all mod inputs in order."""
    h = hashlib.sha256(b'vw-data-merge-v2\0')
    def add_file(tag, path):
        st = Path(path).stat()
        h.update(f'{tag}\0{Path(path).resolve()}\0{st.st_size}\0{st.st_mtime_ns}\0'.encode())
    add_file('base', base_path)
    if mod_order:
        h.update(('order\0' + '\0'.join(mod_order) + '\0').encode())
    for mod, path in data_archives:
        add_file(f'arc:{mod}', path)
    for mod, rel, path in data_loose:
        add_file(f'loose:{mod}:{rel}', path)
    return h.hexdigest()[:16]


def merge_data_archive(overlay, merge, data_archives, data_loose, pictures=None, cache_dir=None, mod_order=None):
    """Merges Switch/PC data archives (UnicornPatch.CPK, Unicorn.CPK) and loose internal CPK
    files (Script/*.asb, OTM/*.otm, Chara/*, ...) into the overlay's merge['data_into'] archive
    (UnicornPatch.CPK, which the game mounts above Unicorn.CPK).

    Applies mods strictly in `mod_order` (within a single mod: Unicorn.CPK, then UnicornPatch.CPK,
    then loose files), so a later mod always overrides an earlier mod regardless of packaging.
    Switch NVT .ftx textures are automatically converted to PS4 GNF .ftx using `pictures`
    (unconvertible ones are skipped so the PS4 textures stay intact); PS4 GNF .ftx textures pass
    through unchanged. The merged archive is cached in `cache_dir` when provided."""
    target = merge.get('data_into')
    if not target:
        return False
    destination = child(overlay, target)
    if not is_link(destination):
        return False
    base_path = link_target(destination)
    if mod_order is not None:
        active = {m for m, _ in data_archives} | {m for m, _, _ in data_loose}
        mods = [m for m in dict.fromkeys(mod_order) if m in active]
        for m in list(dict.fromkeys([m for m, _ in data_archives] + [m for m, _, _ in data_loose])):
            if m not in mods:
                mods.append(m)
    else:
        mods = list(dict.fromkeys([m for m, _ in data_archives] + [m for m, _, _ in data_loose]))

    # Within the same mod, merge Unicorn.CPK before UnicornPatch.CPK so patch always wins.
    archives_by_mod = {m: [] for m in mods}
    for mod_name, path in data_archives:
        archives_by_mod.setdefault(mod_name, []).append(path)
    for mod_name in archives_by_mod:
        archives_by_mod[mod_name].sort(
            key=lambda p: (1 if p.name.casefold() == target.casefold() else 0))
    loose_by_mod = {m: [] for m in mods}
    for mod_name, rel, source in data_loose:
        loose_by_mod.setdefault(mod_name, []).append((rel, source))
    ordered_archives = [(m, p) for m in mods for p in archives_by_mod.get(m, ())]
    ordered_loose = [(m, rel, src) for m in mods for rel, src in loose_by_mod.get(m, ())]

    cached_path = None
    if cache_dir is not None:
        cache_dir = Path(cache_dir)
        key = _data_cache_key(base_path, ordered_archives, ordered_loose, mods)
        cached_path = cache_dir / f'data-{key}.cpk'
        if cached_path.is_file():
            remove_link(destination)
            make_link(destination, cached_path)
            print(f'Mods: {destination.name}: using cached merged archive ({", ".join(mods)})',
                  file=sys.stderr)
            return True

    base = cpk.Archive(base_path)
    files = {name.casefold(): (name, base, name) for name in base.files}
    skip_exts = tuple(merge.get('skip', ()))
    pictures = pictures or Pictures(overlay, merge)
    memory = cpk.Memory()
    taken, converted, skipped = set(), 0, 0

    for mod in mods:
        for path in archives_by_mod.get(mod, ()):
            archive = cpk.Archive(path)
            for name in archive.files:
                key = name.casefold()
                spelling = files.get(key, (name,))[0]
                if key.endswith(skip_exts):
                    raw_stored = archive.read(name)
                    try:
                        is_sw = ftx.is_switch(cpk.crilayla(raw_stored))
                    except ValueError:
                        is_sw = False
                    if is_sw:
                        data = pictures(archive, name)
                        if data is None:
                            skipped += 1
                            continue
                        memory.add(spelling, data)
                        files[key] = (spelling, memory, spelling)
                        taken.add(key)
                        converted += 1
                        continue
                files[key] = (spelling, archive, name)
                taken.add(key)

        for rel, source in loose_by_mod.get(mod, ()):
            key = rel.casefold()
            spelling = files.get(key, (rel,))[0]
            raw_bytes = source.read_bytes()
            if key.endswith(skip_exts):
                try:
                    is_sw = ftx.is_switch(cpk.crilayla(raw_bytes))
                except ValueError:
                    is_sw = False
                if is_sw:
                    data = pictures.convert_loose(spelling, raw_bytes)
                    if data is None:
                        skipped += 1
                        continue
                    raw_bytes = data
                    converted += 1
            memory.add(spelling, raw_bytes)
            files[key] = (spelling, memory, spelling)
            taken.add(key)

    remove_link(destination)
    entries = {name: (archive, original) for name, archive, original in files.values()}
    if cached_path is not None:
        cache_dir.mkdir(parents=True, exist_ok=True)
        for old in cache_dir.glob('data-*.cpk'):
            try:
                old.unlink()
            except OSError:
                pass
        tmp_path = cache_dir / f'.tmp-{cached_path.name}-{os.getpid()}'
        try:
            cpk.write(tmp_path, entries)
            tmp_path.replace(cached_path)
        except BaseException:
            tmp_path.unlink(missing_ok=True)
            raise
        make_link(destination, cached_path)
    else:
        cpk.write(destination, entries)

    print(f'Mods: {destination.name}: {len(taken)} files merged from {", ".join(mods)}'
          f'{f", {converted} Switch textures converted" if converted else ""}'
          f'{f", {skipped} Switch textures skipped" if skipped else ""}', file=sys.stderr)
    return False


def write_slots(overlay, merge, sources, pictures=None, loose=()):
    """The game's language archives for Western text (merge['slots'].values(): the game opens
    Unicorn_US/FR/ES/DE/IT.CPK for text languages 1-5, which the Asia dump lacks), each from
    the archives for it in `sources` ((label, path, slot) in order: a later file wins),
    over the game's own archive when it has one. Names ending in merge['skip'] (Switch
    textures) are converted (Pictures) or left out, except from the English patch (PS4 ones):
    the game then shows those of Unicorn.CPK."""
    # The game's own language archive (Traditional Chinese, or the English patch): the number of
    # entries each sheet must have (fit_sheets).
    reference = next((child(overlay, name) for name in merge.get('english_from', ())
                      if child(overlay, name).exists()), None)
    pictures = pictures or Pictures(overlay, merge)
    by_slot = {}
    for label, path, slot in sources:
        by_slot.setdefault(slot.casefold(), []).append((label, path))
    for slot in merge.get('slots', {}).values():
        parts = by_slot.get(slot.casefold())
        if not parts:
            continue
        destination = child(overlay, slot)
        files, skipped, converted, memory, fonts = {}, 0, 0, cpk.Memory(), {}
        if is_link(destination):
            base = cpk.Archive(link_target(destination))
            files = {name.casefold(): (name, base, name) for name in base.files}
            remove_link(destination)
        for label, path in parts:
            archive = cpk.Archive(path)
            text_only = older_switch(archive)
            for name in archive.files:
                spelling = files.get(name.casefold(), (name,))[0]
                # The patch's own pictures (or pre-converted PS4 .ftx) are already PS4 GNF.
                if label != ENGLISH_PATCH and name.casefold().endswith(tuple(merge.get('skip', ()))):
                    try:
                        raw_tex = cpk.crilayla(archive.read(name))
                        is_ps4_tex = ftx.is_ps4(raw_tex)
                    except ValueError:
                        is_ps4_tex = False
                    if is_ps4_tex:
                        files[name.casefold()] = (spelling, archive, name)
                        if name.casefold().startswith('font_4k/'):
                            fonts[Path(name).stem] = raw_tex
                        continue
                    data = pictures(archive, name)
                    if data is None:
                        skipped += 1
                    else:
                        memory.add(spelling, data)
                        files[name.casefold()] = (spelling, memory, spelling)
                        converted += 1
                        if name.casefold().startswith('font_4k/'):
                            fonts[Path(name).stem] = data
                    continue
                if text_only and not name.casefold().endswith('.fms'):
                    continue
                files[name.casefold()] = (spelling, archive, name)
            # The fan English patch keeps its story without the line breaks it added for the
            # Chinese boxes as <sheet>_original.fms. The game breaks Western lines itself, and
            # the added breaks made narration lines overlap there: the slot takes the original.
            for name in archive.files:
                if name.casefold().endswith('_original.fms'):
                    sheet = name[:-len('_original.fms')] + '.fms'
                    files[sheet.casefold()] = (files.get(sheet.casefold(), (sheet,))[0], archive, name)
        fitted = fit_sheets(files, cpk.Archive(reference), memory) if reference else []
        if loose:
            import fms
            for mod, name, source in loose:
                sheet = name.rsplit('.', 1)[0] + '.fms'
                if sheet.casefold() not in files:
                    continue
                spelling, archive, original = files[sheet.casefold()]
                if name.casefold().endswith('.json'):
                    try:
                        overrides = json.loads(source.read_text(encoding='utf-8-sig'))
                    except json.JSONDecodeError as error:
                        raise ValueError(f'{mod}: {name}: {error}') from None
                    current = memory.read(original) if archive is memory else cpk.crilayla(archive.read(original))
                    data = fms.apply(current, overrides, f'{mod}: {name}')
                else:
                    data = source.read_bytes()
                    fms.parse(data)
                memory.add(spelling, data)
                files[sheet.casefold()] = (spelling, memory, spelling)
        # The converted fonts, for their glyph tables (scripts/glyphs.py, from patches.py).
        for stem, data in fonts.items():
            (overlay / SWITCH_FONTS).mkdir(exist_ok=True)
            (overlay / SWITCH_FONTS / f'{stem}.ftx').write_bytes(data)
        cpk.write(destination, {name: (archive, original) for name, archive, original in files.values()})
        print(f'Languages: {destination.name} from {", ".join(dict.fromkeys(l for l, _ in parts))}: '
              f'{len(files)} files{f", {converted} Switch textures converted" if converted else ""}'
              f'{f", {skipped} pictures left out (Switch format)" if skipped else ""}',
              file=sys.stderr)
        print_fitted(destination.name, fitted)


def translated_components(patches, gameplay_seen, *, include_duplicates=False):
    """Gameplay edits deduplicate globally, native translations once per mod."""
    native_seen = set()
    for patch in patches:
        translation = switch_mods.match_known_exefs(patch)
        if translation and translation.get('gameplay'):
            signature = tuple(patch.entries)
            if signature in gameplay_seen:
                if include_duplicates:
                    yield patch, {}
                continue
            gameplay_seen.add(signature)
        elif translation:
            if translation['id'] in native_seen:
                continue
            native_seen.add(translation['id'])
        yield patch, translation


def build_overlay(game, out, mods, languages=None, text_language=None):
    """The game folder as the game sees it: `game` itself, or a view (links) with the mods'
    files and the language archives (`languages`: a folder of Switch Unicorn_XX.CPK files).
    Only the archive of `text_language` (a vw.ini key) is written, since a view makes the start
    prepare the game image again. For 'english' or 'auto' without a Unicorn_US.CPK, the fan
    English patch's archive (merge['english_from'], in a mod or the game) becomes it, and the
    language English (TEXT_LANGUAGE): the game's English mode shows the patch's text with the
    Western fonts (chapter title cards, #49)."""
    game = Path(game).resolve(strict=True)
    names = game_names(game)
    merge = archive_merge(game) or {}
    merged = {name.casefold() for name in merge.get('archives', ())}
    folders = {name.casefold() for name in merge.get('folders', ())}
    data_archive_names = {name.casefold() for name in merge.get('data_archives', ())}
    data_folder_names = {name.casefold() for name in merge.get('data_folders', ())}
    slots = {name.casefold() for name in merge.get('slots', {}).values()}
    replacements = []
    archives = []
    loose = []
    data_archives = []
    data_loose = []
    owners = {}
    slot_sources = language_files(languages, merge.get('slots', {}).values())
    TRANSLATED_ENV.clear()
    gameplay_paths = []
    gameplay_seen = set()
    mod_order = [name for name, _ in mods]
    for name, root in mods:
        count = 0
        layout = switch_mods.find_switch_layout(root)
        for cf in layout.cheat_files:
            print(f'Mods: {name}: Switch Atmosphere cheat file {cf.name} '
                  f'(ARM64 memory codes — not supported on PS4)', file=sys.stderr)
        exefs_patches = switch_mods.discover_exefs_patches(root)
        custom = Path(root) / 'gameplay.json'
        gameplay_data = custom.is_file()
        if gameplay_data:
            import gameplay
            changes = gameplay.read_json(custom)
            gameplay_paths.append(str(custom.resolve()))
            print(f'Mods: {name}: gameplay.json ({len(changes)} writes)', file=sys.stderr)
        for patch, tr in translated_components(exefs_patches, gameplay_seen):
            if tr:
                if tr.get('gameplay'):
                    gameplay_data = True
                    gameplay_paths.append(str(patch.path.resolve()))
                    print(f'Mods: {name}: {switch_mods.component_name(patch)}: {tr["name"]}', file=sys.stderr)
                else:
                    TRANSLATED_ENV.update(tr['env'])
                    print(f'Mods: {name}: translated Switch exefs patch {patch.path.name} -> '
                          f'{tr["name"]} (PS4 native hook)', file=sys.stderr)
            else:
                print(f'Mods: {name}: Switch ARM64 exefs patch {patch.path.name} '
                      f'({patch.fmt}, Build ID {patch.build_id}, {len(patch.entries)} writes) '
                      f'cannot run directly on the PS4 x86-64 executable (romfs files still apply)',
                      file=sys.stderr)
        has_native_env = False
        manifest = Path(root) / 'mod.json'
        if manifest.is_file():
            try:
                meta = json.loads(manifest.read_text(encoding='utf-8'))
                if not isinstance(meta, dict):
                    raise ValueError(f'{name}: expected a mod.json object')
                for component in meta.get('skipped_switch_patches') or []:
                    print(f'Mods: {name}: skipped {component}', file=sys.stderr)
                hooks = manifest_hooks(meta, name)
                TRANSLATED_ENV.update(hooks)
                has_native_env = bool(hooks)
            except (OSError, json.JSONDecodeError):
                pass
        if not content_roots(root, names) and (exefs_patches or has_native_env or gameplay_data):
            if not gameplay_data:
                print(f'Mods: {name}: 0 files', file=sys.stderr)
            continue
        for relative, source in mod_files(root, names):
            top = relative.name.casefold() if len(relative.parts) == 1 else None
            if top in merged:  # also into the Chinese archives, as before the slots
                archives.append((name, source))
            if top in slots:
                slot_sources.append((name, source, relative.name))
            if top in merged | slots:
                count += 1
                continue
            if top in data_archive_names:
                data_archives.append((name, source))
                count += 1
                continue
            if relative.parts[0].casefold() in folders:
                # A translation's sheets; anything else there (a readme) stays out.
                if len(relative.parts) == 2 and relative.suffix.casefold() in ('.json', '.fms'):
                    loose.append((name, relative.as_posix(), source))
                    count += 1
                continue
            if relative.parts[0].casefold() in data_folder_names:
                data_loose.append((name, relative.as_posix(), source))
                count += 1
                continue
            key = relative.as_posix().casefold()
            if key in owners:
                print(f'Mods: {relative}: {owners[key]} -> {name}', file=sys.stderr)
            owners[key] = name
            replacements.append((relative, source))
            count += 1
        print(f'Mods: {name}: {count} files', file=sys.stderr)
    if gameplay_paths:
        TRANSLATED_ENV['VW_GAMEPLAY_FILES'] = json.dumps(gameplay_paths)
    # Only the chosen language's slot: a view makes the start prepare the game image again.
    # 'auto' (the game's default) is English with the fan English patch: Chinese mode would show
    # its text in the Chinese fonts, and chapter title cards as one box (#49).
    global TEXT_LANGUAGE
    TEXT_LANGUAGE = text_language or 'auto'
    wanted = merge.get('slots', {}).get(TEXT_LANGUAGE)
    slot_sources = [source for source in slot_sources if source[2].casefold() == (wanted or '').casefold()]
    # Translation mods (JSON sheets, a Switch archive merged into the Chinese ones) are read in
    # Chinese mode: with one, Game Default stays there.
    translation = bool(archives or loose)
    if (TEXT_LANGUAGE == 'english' or (TEXT_LANGUAGE == 'auto' and not translation)) and not slot_sources:
        english_from = {name.casefold() for name in merge.get('english_from', ())}
        # A mod's Unicorn_TW/CN.CPK (the patch installed as a mod) replaces the game's.
        sources = [source for relative, source in reversed(replacements)
                   if len(relative.parts) == 1 and relative.name.casefold() in english_from]
        sources += [child(game, name) for name in merge.get('english_from', ())]
        for path in sources:
            if path.is_file() and english_text(path):
                slot_sources.append((ENGLISH_PATCH, path, merge['slots']['english']))
                TEXT_LANGUAGE = 'english'
                break
    if not replacements and not archives and not loose and not data_archives and not data_loose and not slot_sources:
        return game
    out = Path(out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    overlay_root = out
    if WINDOWS and not symlinks_work(out):
        sample = next((e for e in game.iterdir() if e.is_file() and not e.is_symlink()), None)
        if (sample is not None and game.parent != game
                and not _hardlinks_work(out, sample)
                and _hardlinks_work(game.parent, sample)):
            # Hard links only reach files on the same volume: put the overlay beside the game
            # when that directory is writable and supports hard links to it.
            overlay_root = game.parent
    overlay = Path(tempfile.mkdtemp(prefix='mod-game-', dir=overlay_root))
    LINKED.clear()
    try:
        for entry in game.iterdir():
            make_link(overlay / entry.name, entry)
        replaced = added = 0
        for relative, source in replacements:
            # Each component takes the game's spelling when it exists in another case.
            parent = overlay
            for part in relative.parts[:-1]:
                parent = child(parent, part)
                expand(parent)
            destination = child(parent, relative.parts[-1])
            if is_link(destination):
                target = link_target(destination)
                if target.is_dir():
                    raise ValueError(f'File/directory conflict: {relative}')
                replaced += target.is_relative_to(game)
                remove_link(destination)
            elif destination.exists():
                raise ValueError(f'File/directory conflict: {relative}')
            else:
                added += 1
            make_link(destination, source)
        print(f'Mods: {replaced} game files replaced, {added} added', file=sys.stderr)
        pictures = Pictures(overlay, merge, out / 'switch_textures')
        data_cache_hit = False
        if data_archives or data_loose:
            data_cache_hit = merge_data_archive(
                overlay, merge, data_archives, data_loose, pictures, out / 'mod_cache', mod_order=mod_order)
        if archives or loose:
            merge_archives(overlay, merge, archives, loose, pictures)
        if slot_sources:
            write_slots(overlay, merge, slot_sources, pictures, loose)
        if not data_cache_hit:
            pictures.prune()
        return overlay
    except BaseException:
        try:
            shutil.rmtree(overlay)
        except OSError as cleanup_error:
            print(f'Mods: cleanup failed for {overlay}: {cleanup_error}', file=sys.stderr)
        raise
    finally:
        LINKED.clear()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('game', type=Path)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--android-pack', type=Path, help='Export the merged CPK changes for Android')
    parser.add_argument('--mods-dir', required=True, type=Path)
    parser.add_argument('--config', type=Path)
    parser.add_argument('--enabled', choices=('0', '1'), default='1')
    parser.add_argument('--text-language', default='', help="vw.ini's text_language")
    parser.add_argument('--languages-dir', type=Path,
                        help='Switch language archives (Unicorn_US/FR/ES/DE/IT.CPK) for the text languages')
    args = parser.parse_args()
    TRANSLATED_ENV.clear()
    layers = []
    if args.enabled == '1':
        disabled = set()
        if args.config and args.config.is_file():
            try:
                disabled = set(json.loads(args.config.read_text()).get('disabled', []))
            except (OSError, ValueError):
                disabled = set()
        # shadPS4's loose overlay convention, beside the original game.
        legacy = Path(str(args.game.resolve()) + '-mods')
        if legacy.is_dir():
            layers.append((legacy.name, legacy))
        # A directly selected loose overlay is also accepted.
        names = game_names(args.game)
        # Accept the extracted mod itself as --mods-dir. Do not unwrap named
        # subfolders here because that would bypass their disabled state.
        if args.mods_dir.is_dir() and any(e.name.casefold() in names or
                (e.name.casefold() in ('romfs', 'exefs') and e.is_dir())
                for e in args.mods_dir.iterdir()):
            layers.append((args.mods_dir.name, args.mods_dir))
        else:
            for name in selected(args.mods_dir, args.config, names):
                layers.append((name, args.mods_dir / name))
    # Android uses the installed language. Leave out the extra Western slot that
    # the desktop launcher generates automatically from the unmodified game.
    language = args.text_language or ('game' if args.android_pack else '')
    result_dir = build_overlay(args.game, args.out, layers, args.languages_dir, language)
    if args.android_pack:
        import android_mod_pack
        try:
            if TRANSLATED_ENV:
                raise ValueError('Disable gameplay hooks and mission patches before exporting data mods')
            android_mod_pack.export(args.game, result_dir, args.android_pack)
            print(args.android_pack)
        finally:
            if not Path(result_dir).samefile(args.game):
                shutil.rmtree(result_dir)
        return
    env_file = Path(args.out) / 'mod_env.json'
    if TRANSLATED_ENV:
        Path(args.out).mkdir(parents=True, exist_ok=True)
        env_file.write_text(json.dumps(TRANSLATED_ENV, indent=2) + '\n', encoding='utf-8')
    elif env_file.is_file():
        env_file.unlink(missing_ok=True)
    print(result_dir)
    print(TEXT_LANGUAGE)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, TypeError) as error:
        print(f'Mods: {error}', file=sys.stderr)
        sys.exit(1)
