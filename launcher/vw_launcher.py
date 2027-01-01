#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The ports' start program (Windows and Linux): a one-time setup, then straight into the game.

First launch asks for the folder, detects the installed text and offers a correction,
checks that it is the supported game and version, installs it into data/game (hard
links when the dump is on the same drive, otherwise a copy with a progress window; resumable)
and remembers it in data/launcher.json; every start then prepares the game image (run.py,
skipped while nothing changed) and runs it. All settings
are in the in-game menu (Insert / R3+L2), which can also choose another game folder. Each game
has a two-line entry script (unicorn_launcher.py) that calls main(<key>).

Packaged (PyInstaller one-folder build, packaging/package.py) the program carries run.py and
scripts/ and also runs them (`--run`, `--script <file>`), so a packaged port needs no Python
installation:

    <Game>(.exe)        this program
    _internal/          its Python runtime, runtime/run.py, runtime/scripts/, runtime/bin/vwport
    LICENSE, licenses/
    data/               vw.ini, launcher.json, game/ (the installed dump), user/ (saves, caches),
                        out/ (generated), logs/

Arguments: --skip-update-check bypasses the network check for this launch only.
--play uses saved settings without opening launch options; --launcher opens launch options even
when skip_launcher=1 is saved in vw.ini. --choose-game asks for the game folder again; --after PID first waits for that
process to end (the in-game "Change game folder" restart); --export-diagnostics only saves a
diagnostics ZIP of the newest run (works while the game is still running); --export-text
[FOLDER] writes the game's text as a translation mod to edit (docs/MODS.md); --mods opens the GUI
Mod Manager; --convert-switch-mod [SOURCE [DEST]] converts a Switch mod folder or .zip into
data/mods/; --mod-tools <cmd> ... runs the mod authoring CLI (scripts/mod_tools.py); --finish-update
FOLDER (with --after) is the second half of a Windows update (scripts/updates.py).

Packaged, each start first looks for a newer release (unless check_updates=0 in vw.ini) and
offers it; see scripts/updates.py.
"""
import json
import re
import os
from pathlib import Path
import runpy
import shlex
import subprocess
import sys

FROZEN = getattr(sys, 'frozen', False)
HERE = Path(sys.executable).resolve().parent if FROZEN else Path(__file__).resolve().parent
# Packaged: run.py, scripts/ and bin/vwport are in _internal/runtime (PyInstaller's bundle
# folder). From the source tree: the repository.
RUNTIME = Path(sys._MEIPASS) / 'runtime' if FROZEN else HERE.parent  # noqa: SLF001
WINDOWS = os.name == 'nt'

# Per game: the dump it accepts and its texts; the colors are the packaged program's icon.
GAMES = {
    'unicorn': {
        'title_id': 'CUSA36381', 'app_version': '01.04',
        'version_hint': 'the base game with the 1.04 update applied, or the Hong Kong 1.05 package',
        'name': 'Unicorn Overlord', 'title': 'Unicorn Overlord', 'run_dir': 'run_uo',
        'colors': {'bg': '#0a1222', 'gold': '#c8a254', 'gold_hi': '#f0d48a'},
        # Both have the same eboot.bin; the fan English patch replaces the Chinese text files
        # (docs/KNOWN_ISSUES.md, english_text). text_language: vw.ini.
        'dumps': {
            'english': {
                'label': 'Asia version with the fan English patch',
                'caveats': (
                    'English text (a fan translation). Voices: Japanese or English, in the game\'s '
                    'Voice Language option.',
                    'Leave Text Language in the game\'s options on Game Default. Japanese there shows '
                    'the Japanese text. The port runs the patch\'s text in the game\'s own English '
                    'mode (Western fonts, the game\'s line breaks, chapter titles); Traditional '
                    'Chinese in the in-game menu (Insert) > Text language brings back the old look.',
                    'With the patch\'s first release a few tutorial pictures show Japanese text; the '
                    'second release translates them.',
                ),
                'languages': (('auto', 'English'),),
            },
            'asia': {
                'label': 'Asia version (official, no English patch)',
                'caveats': (
                    'No English text. Pick the text language below; it can be changed later in '
                    'the in-game menu (Insert, or R3+L2) > Text language, applied at the next start.',
                    'The Asia version itself never shows its Japanese text; the port switches it on. '
                    'Tested in the menus so far.',
                    'Korean is not included in this version. Voices: Japanese or English, in the '
                    'game\'s Voice Language option.',
                ),
                'languages': (('traditional_chinese', 'Traditional Chinese (the game\'s default)'),
                              ('simplified_chinese', 'Simplified Chinese'), ('japanese', 'Japanese')),
            },
        },
    },
}


def data_dir(game):
    """data/ beside a packaged program (or its .AppImage: the AppImage itself is read-only); in the
    source tree the game's run directory."""
    if not FROZEN:
        return Path(os.environ.get('VW_DATA_DIR', RUNTIME / game['run_dir']))
    return packaged_root() / os.environ.get('VW_DATA_DIR', 'data')


def run_role(argv, *, report=None):
    """--run [args]: run.py; --script <file> [args]: a preparation script."""
    # As `python script.py`: the script's folder comes first on the import path.
    script = argv[1] if argv[0] == '--script' else str(RUNTIME / 'run.py')
    sys.argv = [script, *argv[2 if argv[0] == '--script' else 1:]]
    sys.path.insert(0, str(Path(script).resolve().parent))
    runpy.run_path(script, run_name='__main__', init_globals={'_launcher_report': report})
    return 0


sys.path.insert(0, str(RUNTIME / 'scripts'))
from patches import eboot_supported, game_app_version, game_title_id  # noqa: E402
from portable_paths import program_root  # noqa: E402
import save_transaction  # noqa: E402
from game_install import dump_files, install_files, install_plan, recover  # noqa: E402


def packaged_root():
    return program_root(HERE, os.environ.get('APPIMAGE'))


PATH_SETTINGS = ('source_dir', 'game_dir')  # folders launcher.json keeps


def stored_path(path):
    """A folder as launcher.json keeps it: relative to the program's folder (the one holding
    data/), with forward slashes, when it is inside it, so the whole folder can be moved or copied
    (a USB drive, another PC) and still finds its game. Any other folder stays absolute. From the
    source tree (run directory inside the repository) paths are kept as they are."""
    if not FROZEN or not isinstance(path, str) or not path or not Path(path).is_absolute():
        return path
    try:
        return Path(path).resolve().relative_to(packaged_root().resolve()).as_posix()
    except (OSError, ValueError):
        return path


def resolved_path(path):
    """The inverse of stored_path: a relative folder in launcher.json is from the program's folder,
    not from the current directory (a shortcut, a launcher or a terminal can start it anywhere)."""
    if not FROZEN or not isinstance(path, str) or not path or Path(path).is_absolute():
        return path
    return str(packaged_root() / path)


def load_settings(data, game_info=None):
    """launcher.json with its folders made absolute, so the rest of the launcher (and run.py, which
    changes directory) never sees a relative one."""
    try:
        settings = json.loads((data / 'launcher.json').read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return {}
    if not isinstance(settings, dict):
        return {}
    if game_info is not None:
        migrate_portable_settings(data, settings, game_info)
    for key in PATH_SETTINGS:
        if key in settings:
            settings[key] = resolved_path(settings[key])
    return settings


def save_settings(data, settings):
    data.mkdir(parents=True, exist_ok=True)
    stored = {key: stored_path(value) if key in PATH_SETTINGS else value
              for key, value in settings.items()}
    temp = data / 'launcher.json.tmp'  # renamed over it: an interrupted write keeps the old file
    temp.write_text(json.dumps(stored, indent=2), encoding='utf-8')
    os.replace(temp, data / 'launcher.json')


def migrate_portable_settings(data, settings, game_info):
    if not FROZEN or os.environ.get('VW_INSTALL') == '0':
        return
    saved = settings.get('game_dir')
    if not isinstance(saved, str) or not Path(saved).is_absolute():
        return
    root = packaged_root().resolve()
    old = Path(saved)
    local = data.resolve() / 'game'
    if not local.is_relative_to(root):
        return
    # Rebase an installed copy only when the old path has the same layout and the local dump works.
    suffix = local.relative_to(root)
    depth = len(suffix.parts)
    if depth < 2 or Path(*old.parts[-depth:]) != suffix or not check_game(game_info, local)[0]:
        return
    old_root = old.parents[depth - 1]
    source = settings.get('source_dir')
    if isinstance(source, str) and Path(source).is_absolute() and Path(source).is_relative_to(old_root):
        relocated = root / Path(source).relative_to(old_root)
        if relocated == local or check_game(game_info, relocated)[0]:
            settings['source_dir'] = str(relocated)
    settings['game_dir'] = str(local)
    save_settings(data, settings)


def check_game(game_info, folder):
    """(ok, message) for a game folder."""
    name, title_id, app_version = game_info['name'], game_info['title_id'], game_info['app_version']
    if not folder:
        return False, f'Choose the folder of your {name} dump.'
    game = Path(folder)
    if not (game / 'eboot.bin').is_file():
        return False, ('There is no eboot.bin in this folder. Choose the folder that contains eboot.bin, '
                       'sce_module and sce_sys.')
    title, version = game_title_id(game), game_app_version(game)
    if title != title_id:
        return False, f'This is {title or "an unknown game"}, not {name} ({title_id}).'
    supported = eboot_supported(game)
    if version != app_version and not supported:
        return False, f'This dump is version {version}. The port needs {app_version}: {game_info["version_hint"]}.'
    if supported is False:
        return False, OTHER_BUILD.format(version=app_version)
    build = f'v{version}' if version == app_version else f'v{version} (Hong Kong 1.05 package)'
    return True, f'{name}  ·  {title_id}  ·  {build}'


def english_text(folder):
    """The Chinese text archives ('cn', 'tw') of a dump that hold English text: the fan English
    patch puts its text there (version 1: the same file in both; later versions need not).
    Judged by mods.english_text; names are matched without case, as the game does (dump_files)."""
    from mods import english_text as latin
    try:
        files = {name: source for name, (source, _) in dump_files(folder).items()}
    except OSError:
        return set()
    return {key for key in ('cn', 'tw')
            if (path := files.get(f'unicorn_{key}.cpk'.casefold())) and latin(path)}


def detect_dump(folder):
    """'english' when the fan English patch is in the dump (english_text), else 'asia'."""
    return 'english' if english_text(folder) else 'asia'


def inspect_edition(folder):
    """Only identify the unpatched release if both original archives were readable."""
    from mods import english_text as latin
    try:
        files = dump_files(folder)
    except OSError:
        return None
    readable = 0
    for name in ('unicorn_cn.cpk', 'unicorn_tw.cpk'):
        if name not in files:
            continue
        try:
            if latin(files[name][0], strict=True):
                return 'english'
        except (OSError, ValueError, KeyError):
            continue
        readable += 1
    return 'asia' if readable == 2 else None


def choose_dump(game_info, root, detected, language=None, folder='', version=''):
    """Confirm detected text, with manual selection for unknown or misidentified files."""
    import tkinter as tk
    from tkinter import messagebox
    dumps = game_info['dumps']
    window = tk.Toplevel(root)
    window.title(game_info['name'] + ' setup')
    window.attributes('-topmost', True)
    ink, gold, light, muted = '#1d1a17', '#eed396', '#fff9ea', '#d2c8b6'
    window.configure(bg=ink)
    body = tk.Frame(window, bg=ink, padx=30, pady=22)
    body.pack(fill='both', expand=True)
    title = ('Noto Serif', -26, 'bold')
    face = ('Noto Sans', -17)
    result = {}
    kind = tk.StringVar(window, detected or '')
    choice = tk.StringVar(window)
    language_keys = {}

    def line(text, color=light, font=face, gap=4):
        item = tk.Label(body, text=text, fg=color, bg=ink, font=font, anchor='w',
                        wraplength=654, justify='left', highlightthickness=0)
        item.pack(fill='x', pady=gap)
        return item

    def button(parent, text, action, primary=False):
        return tk.Button(parent, text=text, command=action, font=face, padx=14, pady=7,
                         relief='flat', bd=0, bg=gold if primary else '#373129',
                         fg=ink if primary else light, activebackground='#fff0c4',
                         activeforeground=ink, highlightbackground=ink, highlightcolor='#ffd86e',
                         highlightthickness=2, cursor='hand2')

    def done(value):
        result['value'] = value
        window.destroy()

    def confirm():
        if kind.get() and choice.get() in language_keys:
            done((kind.get(),language_keys[choice.get()]))

    line('Confirm game files',gold,title)
    line(version or game_info['name'])
    line(str(folder),muted,('Noto Sans',-14))
    tk.Frame(body,height=1,bg='#877559',width=654).pack(fill='x',pady=12)
    line({'english':'English patch detected', 'asia':'Original Asian release detected'}.get(
        detected, 'Could not verify the text archives. Check the folder or select the edition manually.'),gold)
    editions = {'english':'English patch', 'asia':'Original Asian release'}
    row = tk.Frame(body,bg=ink)
    row.pack(fill='x',pady=4)
    edition = tk.OptionMenu(row,kind,'')
    language_menu = tk.OptionMenu(row,choice,'')
    for widget in (edition,language_menu):
        widget.configure(font=face,bg='#373129',fg=light,activebackground='#544733',
                         activeforeground=light,bd=0,highlightcolor=gold,highlightthickness=2,
                         highlightbackground=ink,disabledforeground=muted,padx=10,pady=5,
                         anchor='w',relief='flat',takefocus=True)
        widget['menu'].configure(font=face,bg=ink,fg=light,activebackground=gold,activeforeground=ink)
    edition_name = tk.StringVar(window)
    edition.configure(textvariable=edition_name)
    edition.pack(side='left')
    language_menu.pack(side='right')
    hint = line('',muted,gap=12)
    actions = tk.Frame(body,bg=ink)
    actions.pack(fill='x',pady=(8,0))
    start = button(actions,'Continue',confirm,True)
    start.pack(side='right')
    button(actions,'Change folder',lambda:done('folder')).pack(side='left')
    notes = button(actions,'Edition notes',lambda:messagebox.showinfo(
        'Edition notes','\n\n'.join(dumps[kind.get()]['caveats']),parent=window))
    notes.pack(side='left',padx=5)
    button(actions,'Cancel',lambda:done(None)).pack(side='right',padx=5)

    def select(key):
        kind.set(key)
        edition_name.set(editions.get(key,'Select edition'))
        language_keys.clear()
        language_menu['menu'].delete(0,'end')
        for code,name in dumps.get(key,{}).get('languages',()):
            name = name.replace(" (the game's default)",'')
            language_keys[name] = code
            language_menu['menu'].add_command(label=name,command=lambda n=name:choice.set(n))
        choice.set(next((n for n,c in language_keys.items() if c==language),next(iter(language_keys),'Text language')))
        language_menu.configure(state='normal' if len(language_keys)>1 else 'disabled')
        for ctl in (notes,start):
            ctl.configure(state='normal' if key else 'disabled')
        hint.configure(text={'english':'The patch replaces Chinese text. Leave Text Language on Game Default for English. Choose voices separately in Sound.',
                             'asia':'Select the text language above. This edition includes Chinese and Japanese text. Voice language is set separately in Sound.'}.get(key,'Select the edition that matches your files to continue.'))

    edition['menu'].delete(0,'end')
    for key,label in editions.items():
        edition['menu'].add_command(label=label,command=lambda k=key:select(k))
    select(kind.get())
    window.bind('<Escape>',lambda event:done(None))
    window.bind('<Return>',lambda event:event.widget.invoke() if isinstance(event.widget,tk.Button) else None)
    window.protocol('WM_DELETE_WINDOW',lambda:done(None))
    window.update_idletasks()
    window.geometry('+%d+%d' % (max(0,(window.winfo_screenwidth()-window.winfo_reqwidth())//2),
                                max(0,(window.winfo_screenheight()-window.winfo_reqheight())//2)))
    (start if detected else edition).focus_set()
    window.wait_window()
    return result.get('value')


OTHER_BUILD = ('This eboot.bin is a different build of version {version} than the one the PC port '
               'was made for (another region or update package), so the port cannot run it: its code '
               'changes would land in the wrong places. Use the Asia version CUSA36381 with the 1.04 '
               'update merged in (official or with the fan English patch), or the Hong Kong 1.05 '
               'package (issue #14).')


def tk_root():
    """A hidden Tk root for the dialogs (no launcher window)."""
    import tkinter as tk
    root = tk.Tk()
    root.withdraw()
    root.attributes('-topmost', True)
    return root


def choose_game(game_info, start, dump=None, language=None, *, ready=None):
    """Asks for the dump folder until a supported one is chosen: (folder, dump kind, text
    language), the kind and language None for a game without `dumps`; None when cancelled."""
    from tkinter import filedialog, messagebox
    root = tk_root()
    try:
        if ready:
            ready()
        folder = start
        while True:
            folder = filedialog.askdirectory(parent=root, title=f"Choose {game_info['name']} folder containing eboot.bin",
                                             initialdir=folder if folder and Path(folder).is_dir() else str(Path.home()),
                                             mustexist=True)
            if not folder:
                return None
            ok, message = check_game(game_info, folder)
            if not ok:
                if not messagebox.askretrycancel('Check game folder', message, parent=root):
                    return None
                continue
            if not game_info.get('dumps'):
                return folder, None, None
            detected = inspect_edition(folder)
            chosen = choose_dump(game_info, root, detected, language if detected == dump else None, folder, message)
            if chosen == 'folder':
                continue
            if not chosen:
                return None
            return folder, *chosen
    finally:
        root.destroy()


def install_game(game_info, source, data):
    """The install with a progress window; the installed folder, or None when cancelled."""
    import shutil
    import threading
    import tkinter as tk
    from tkinter import messagebox, ttk
    target = data / 'game'
    plan = install_plan(source)
    need = sum(size for _, _, size in plan)
    data.mkdir(parents=True, exist_ok=True)
    same_drive = os.stat(source).st_dev == os.stat(data).st_dev
    root = tk_root()
    try:
        free = shutil.disk_usage(data).free
        if not same_drive and free < need + (256 << 20):
            messagebox.showerror(f"{game_info['name']}: setup",
                                 f'The game needs {need / 2**30:.1f} GB in {data}, but only '
                                 f'{free / 2**30:.1f} GB are free. Free some space, or move the port '
                                 'to the drive that holds the dump (then nothing is copied).', parent=root)
            return None
        window = tk.Toplevel(root)
        window.title(f"{game_info['name']}: installing")
        window.resizable(False, False)
        window.attributes('-topmost', True)
        text = tk.StringVar(value=f'Installing the game into {target} …')
        ttk.Label(window, textvariable=text, padding=(16, 12, 16, 4), wraplength=420).pack(fill='x')
        bar = ttk.Progressbar(window, length=420, maximum=1000)
        bar.pack(padx=16, pady=8)
        state = {'done': 0, 'total': need or 1, 'linked': same_drive, 'result': None, 'error': None}
        stop = threading.Event()

        def work():
            def progress(done, total, linked):
                state.update(done=done, total=total, linked=linked)
            try:
                state['result'] = install_files(source, target, progress, stop.is_set,
                                                validate=lambda path: check_game(game_info, path))
            except OSError as error:
                state['error'] = error
        ttk.Button(window, text='Cancel', command=stop.set).pack(pady=(0, 12))
        window.protocol('WM_DELETE_WINDOW', stop.set)
        worker = threading.Thread(target=work, daemon=True)
        worker.start()

        def poll():
            bar['value'] = 1000 * state['done'] / max(state['total'], 1)
            how = 'linking (same drive, no extra space)' if state['linked'] else 'copying'
            text.set(f"Installing the game into {target}: {how}, "
                     f"{state['done'] / 2**30:.1f} of {state['total'] / 2**30:.1f} GB")
            if worker.is_alive():
                window.after(200, poll)
            else:
                window.destroy()
        poll()
        window.wait_window()
        worker.join()
        if state['error']:
            messagebox.showerror(f"{game_info['name']}: setup", f"Installing failed: {state['error']}\n\n"
                                 'Start the program again to continue where it stopped.', parent=root)
            return None
        return str(target) if state['result'] else None
    finally:
        root.destroy()


def export_diagnostics(root, data, game_dir, *, log=None):
    """A support ZIP of the selected or newest run: the log (paths redacted) and the system summary, shown
    in an editable preview first; nothing else from data/ or the game folder."""
    import diagnostics
    from tkinter import filedialog, messagebox
    import tkinter as tk
    log = log or diagnostics.latest_run(data)
    if log is None:
        messagebox.showerror('Diagnostics', f'No run log in {data / "logs"}.', parent=root)
        return
    try:
        files = diagnostics.support_files(log, data, (game_dir, RUNTIME, HERE))
    except (OSError, ValueError) as error:
        messagebox.showerror('Diagnostics', str(error), parent=root)
        return
    preview = tk.Toplevel(root)
    preview.title('Diagnostics: review before sharing')
    preview.geometry('900x600')
    preview.attributes('-topmost', True)
    from tkinter import ttk
    from launch_panel import Pad

    status = tk.StringVar()
    guide = 'LB/RB switch files   D-pad scroll   A save locally   B close'
    tk.Label(preview, text='Known paths are redacted. Check every tab for personal details before sharing.').pack()
    tk.Label(preview, textvariable=status, wraplength=800).pack(side='bottom', pady=5)
    tabs = ttk.Notebook(preview)
    editors = {}
    for name, content in files.items():
        editor = tk.Text(tabs, wrap='char', undo=True)
        editor.insert('1.0', content)
        tabs.add(editor, text=name)
        editors[name] = editor

    def contents():
        return {name: editor.get('1.0', 'end-1c') for name, editor in editors.items()}

    pending = None

    def reset(event=None):
        nonlocal pending
        pending = None
        status.set(guide)

    def save():
        reset()
        destination = filedialog.asksaveasfilename(parent=preview, title='Save the diagnostics ZIP',
                                                   defaultextension='.zip', initialfile='vwport-diagnostics.zip',
                                                   filetypes=[('ZIP archive', '*.zip')])
        if not destination:
            return
        try:
            diagnostics.export_archive(destination, contents())
        except (OSError, ValueError) as error:
            messagebox.showerror('Diagnostics', str(error), parent=preview)
            return
        preview.destroy()
        messagebox.showinfo('Diagnostics', 'Saved. Attach the ZIP to your GitHub issue.', parent=root)

    tk.Button(preview, text='Save diagnostics ZIP…', command=save).pack(side='bottom', pady=6)
    tabs.pack(fill='both', expand=True)
    for event in ('<FocusOut>', '<KeyPress>', '<ButtonPress>', '<MouseWheel>'):
        preview.bind(event, reset)

    def handle(key):
        nonlocal pending
        if key == 'Return':
            chosen = contents()
            if chosen != pending:
                pending = chosen
                status.set('Save all tabs to data/diagnostics? A confirm   B cancel. Nothing is uploaded.')
                return
            pending = None
            try:
                path = diagnostics.export_local(data, chosen)
                status.set(f'Saved data/diagnostics/{path.name}   B close')
            except (OSError, ValueError, RuntimeError):
                status.set('Could not save ZIP. Check folder permissions and free space. A retry   B close')
        elif key == 'Escape' and pending is None:
            preview.destroy()
        else:
            reset()
            if key in ('Prior', 'Next'):
                tabs.select((tabs.index('current') + (1 if key == 'Next' else -1)) % len(editors))
            elif key in ('Up', 'Down', 'Left', 'Right'):
                editor = tabs.nametowidget(tabs.select())
                editor.yview_scroll(1 if key in ('Down', 'Right') else -1,
                                    'pages' if key in ('Left', 'Right') else 'units')

    try:
        pad = Pad()
    except (OSError, AttributeError):
        pad = None
    ready = False

    def poll():
        nonlocal ready
        key = pad.poll()
        if not pad.pads or preview.focus_displayof() is None or preview.grab_current():
            ready = False
            if pending is not None:
                reset()
        elif not pad.last:
            ready = True
        elif ready and key:
            handle(key)
        if preview.winfo_exists():
            preview.after(25, poll)

    try:
        if pad:
            reset()
            preview.after(25, poll)
        preview.after_idle(preview.focus_force)
        preview.wait_window()
    finally:
        if pad:
            pad.close()


MEMORY_HINT = ('Windows could not give the game the memory it needs (about 6 GB of RAM and page file).\n'
               'Close other programs, and in Task Manager end any vwport.exe still running (a game closed '
               'with Alt+F4 can stay). If it keeps happening, let Windows manage the page file size.\n\n')


GPU_HINT = ('The graphics card or its driver lacks a Vulkan feature the game needs (the log names it: '
            '"Required Vulkan ... unavailable"). Update the graphics driver. If it still fails, this '
            'graphics card cannot run the port.\n\n')


def failure_hint(log_text):
    """An explanation for a failure the log shows, or ''."""
    if re.search(r"save data 'SAVEDATA\d+' mounted [^\n]*read-only", log_text) and re.search(
            r'guest offset 0x(?:4435d0|4436eb|444200)\b', log_text, re.IGNORECASE):
        return ('An older Switch import may have misaligned map records. Reimport the original '
                'Switch files or run --repair-switch-save SLOT. You can restore backups from '
                'data/user/savedata_backups. See issue #143.\n\n')
    if 'GPU crash: the graphics device was lost (' in log_text:
        return ('Vulkan lost the graphics device. Try Safe launch, then native resolution. '
                'If this repeats, include the scene, driver version and graphics settings '
                'with the diagnostics.\n\n')
    if 'Display connection lost (X11)' in log_text:
        return 'The game lost its connection to the display server. Restart the game once the display is available.\n\n'
    if 'of guest memory (error' in log_text:
        return MEMORY_HINT
    return GPU_HINT if 'Required Vulkan ' in log_text and ' unavailable' in log_text else ''


def parse_tasklist(output):
    """Process ids from `tasklist /FO CSV /NH` lines ("vwport.exe","1234",...)."""
    pids = []
    for line in output.splitlines():
        fields = [field.strip('"') for field in line.strip().split('","')]
        if len(fields) > 1 and fields[0].lower() == 'vwport.exe' and fields[1].isdigit():
            pids.append(int(fields[1]))
    return pids


def end_leftover_game(game_info, ready=lambda: None):
    """Windows: a game process still running (closed with Alt+F4 but not gone) keeps its 6 GB, and
    the next start then fails for memory (issue #35). Offers to end it."""
    if not WINDOWS:
        return
    try:
        listing = subprocess.run(['tasklist', '/FI', 'IMAGENAME eq vwport.exe', '/FO', 'CSV', '/NH'],
                                 capture_output=True, text=True, errors='replace', timeout=10,
                                 creationflags=0x08000000).stdout  # CREATE_NO_WINDOW
    except (OSError, subprocess.SubprocessError):
        return
    pids = parse_tasklist(listing)
    if not pids:
        return
    from tkinter import messagebox
    root = tk_root()
    try:
        ready()
        end = messagebox.askyesno(
            game_info['name'], 'The game from an earlier start is still running in the background '
            f'(vwport.exe, process {", ".join(map(str, pids))}). It holds the memory the game needs, '
            'so a new start would fail.\n\nEnd it now? Progress since the last save in it is lost.',
            icon='warning', parent=root)
    finally:
        root.destroy()
    if end:
        for pid in pids:
            subprocess.run(['taskkill', '/F', '/PID', str(pid)], capture_output=True, creationflags=0x08000000)
            wait_for(pid)


def report_failure(game_info, data, code, game_dir='', *, log=None):
    """The game stopped with an error: offer a diagnostics ZIP for an issue, or the log itself."""
    import diagnostics
    try:
        hint = failure_hint(diagnostics.failure_log(data, log))
    except (OSError, ValueError):
        log = None
    try:
        from tkinter import messagebox
        root = tk_root()
        try:
            if log is None:
                messagebox.showerror(game_info['name'], f'The game stopped with an error (code {code}). '
                                     'No log is available for this run.', parent=root)
                return
            answer = messagebox.askyesnocancel(
                game_info['name'], f'The game stopped with an error (code {code}).\n\n{hint}'
                'Yes: save a diagnostics ZIP to attach to a GitHub issue (you review it first).\n'
                f'No: open the log of this run ({log}).\n\n'
                'docs/TROUBLESHOOTING.md in the repository explains what to look for.',
                icon='error', parent=root)
            if answer:
                export_diagnostics(root, data, game_dir, log=log)
            elif answer is False:
                if WINDOWS:
                    os.startfile(log)  # noqa: S606
                else:
                    subprocess.Popen(['xdg-open', str(log)])
        finally:
            root.destroy()
    except Exception as error:  # noqa: BLE001  (no display: the log is still written)
        print(f'The game stopped (code {code}); log: {log} ({error})', file=sys.stderr)


def wait_for(pid):
    """Waits (at most 30 s) for the previous game process to end."""
    import time
    if WINDOWS:
        import ctypes
        from ctypes import wintypes
        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        kernel.OpenProcess.restype = wintypes.HANDLE
        kernel.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
        kernel.WaitForSingleObject.argtypes = (wintypes.HANDLE, wintypes.DWORD)
        kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
        if pid <= 0:
            return False
        handle = kernel.OpenProcess(0x00100000, False, pid)  # SYNCHRONIZE
        if not handle:
            return ctypes.get_last_error() == 87  # No such PID. Access denied is inconclusive.
        try:
            return kernel.WaitForSingleObject(handle, 30000) == 0
        finally:
            kernel.CloseHandle(handle)
    # An in-game Linux restart may exec the launcher in the same process.
    if pid in (os.getpid(), os.getppid()):
        return False
    for _ in range(300):
        try:
            os.kill(pid, 0)
        except ProcessLookupError:
            return True
        except OSError:
            return False
        time.sleep(0.1)
    return False


def current_version():
    try:
        return (RUNTIME / 'VERSION').read_text(encoding='utf-8').strip()
    except OSError:
        return ''


def ask_update(game_info, release, version):
    """'update', 'later' or 'skip'."""
    import tkinter as tk
    from tkinter import ttk
    root = tk_root()
    choice = {'value': 'later'}
    try:
        window = tk.Toplevel(root)
        window.title(f"{game_info['name']}: update")
        window.resizable(False, False)
        window.attributes('-topmost', True)
        notes = release['notes'].strip()
        if len(notes) > 900:
            notes = notes[:900].rsplit('\n', 1)[0] + '\n…'
        ttk.Label(window, padding=(16, 12, 16, 4), wraplength=460,
                  text=f"Version {release['tag']} is available (this is {version or 'a test build'}).\n\n"
                       f"{notes}\n\nYour settings, saves and the installed game are kept.").pack(fill='x')
        buttons = ttk.Frame(window, padding=(16, 4, 16, 12))
        buttons.pack(fill='x')

        def pick(value):
            choice['value'] = value
            window.destroy()
        ttk.Button(buttons, text='Update now', command=lambda: pick('update')).pack(side='left')
        ttk.Button(buttons, text='Later', command=lambda: pick('later')).pack(side='left', padx=8)
        ttk.Button(buttons, text='Skip this version', command=lambda: pick('skip')).pack(side='right')
        window.protocol('WM_DELETE_WINDOW', lambda: pick('later'))
        window.wait_window()
    finally:
        root.destroy()
    return choice['value']


def update_relaunch_args(argv):
    """Launch-mode arguments to preserve across an in-place update restart."""
    arguments = [a for a in argv if a not in ('--mods', '--choose-game')]
    if '--after' in arguments:
        index = arguments.index('--after')
        del arguments[index:index + 2]
        if '--play' not in arguments and '--launcher' not in arguments:
            arguments.append('--play')
    return arguments


def download_update(game_info, release, destination):
    """The download with a progress window; True when it finished and its SHA-256 matched."""
    import http.client
    import threading
    import tkinter as tk
    from tkinter import messagebox, ttk
    import updates
    destination = Path(destination)
    root = tk_root()
    try:
        window = tk.Toplevel(root)
        window.title(f"{game_info['name']}: downloading {release['tag']}")
        window.resizable(False, False)
        window.attributes('-topmost', True)
        text = tk.StringVar(value='Downloading …')
        ttk.Label(window, textvariable=text, padding=(16, 12, 16, 4)).pack(fill='x')
        bar = ttk.Progressbar(window, length=420, maximum=1000)
        bar.pack(padx=16, pady=8)
        state = {'done': 0, 'total': release['size'], 'result': False, 'error': None, 'finished': False}
        stop = threading.Event()
        stage_lock = threading.Lock()
        staged = destination.with_name(f'{destination.name}.{os.getpid()}.{id(stop)}.staged')

        def work():
            try:
                if stop.is_set():
                    return
                name = release['url'].rsplit('/', 1)[1]
                sha = updates.expected_sha256(updates.fetch_text(release['sums_url']), name)
                if stop.is_set():
                    return
                if not sha:
                    raise ValueError(f'{name} is not in {updates.SUMS}')
                state['result'] = updates.download(release['url'], staged, sha,
                                                   lambda d, t: state.update(done=d, total=t or state['total']),
                                                   stop.is_set)
            except (OSError, ValueError, http.client.HTTPException) as error:
                state['error'] = error
            finally:
                with stage_lock:
                    state['finished'] = True
                    if stop.is_set():
                        staged.unlink(missing_ok=True)

        def cancel():
            with stage_lock:
                stop.set()
                if state['finished']:
                    staged.unlink(missing_ok=True)
            try:
                window.destroy()
            except tk.TclError:
                pass

        ttk.Button(window, text='Skip update', command=cancel).pack(pady=(0, 12))
        window.protocol('WM_DELETE_WINDOW', cancel)
        worker = threading.Thread(target=work, daemon=True)
        worker.start()

        def poll():
            if stop.is_set():
                return
            total = max(state['total'], 1)
            bar['value'] = 1000 * state['done'] / total
            text.set(f"Downloading {release['tag']}: {state['done'] / 2**20:.0f} of {total / 2**20:.0f} MB")
            if worker.is_alive():
                window.after(200, poll)
            else:
                try:
                    window.destroy()
                except tk.TclError:
                    pass
        window.after(0, poll)
        window.wait_window()
        if stop.is_set():
            with stage_lock:
                if state['finished']:
                    staged.unlink(missing_ok=True)
            return False
        worker.join()
        if state['error']:
            print(f"Update download skipped: {state['error']}", file=sys.stderr)
            if isinstance(state['error'], ValueError):
                messagebox.showwarning(
                    f"{game_info['name']}: update",
                    f"The update could not be verified: {state['error']}\n\n"
                    "The game starts with the current version.",
                    parent=root,
                )
            return False
        if not state['result']:
            staged.unlink(missing_ok=True)
            return False
        try:
            os.replace(staged, destination)
        except OSError as error:
            staged.unlink(missing_ok=True)
            print(f'Update download skipped: {error}', file=sys.stderr)
            return False
        return True
    finally:
        root.destroy()


def check_for_update(game_info, data, settings):
    """Packaged builds: offers a newer release and applies it. Returns only when the game should
    start as it is (no update, declined, offline, failed)."""
    import http.client
    import updates
    if not FROZEN or not updates.setting_enabled(data / 'vw.ini'):
        return
    appimage = os.environ.get('APPIMAGE')
    if not WINDOWS and not appimage:
        return
    workspace = HERE / '.update-old' if WINDOWS else updates.appimage_workspace(appimage)
    if not updates.workspace_available(workspace, data=data):
        return
    shutil_rmtree_quiet(data / 'update')
    version = current_version()
    try:
        release = updates.pick_release(updates.fetch_releases(), version, settings.get('skipped_update', ''))
    except (OSError, ValueError, http.client.HTTPException) as error:  # offline, rate limited: try next time
        print(f'Update check: {error}', file=sys.stderr)
        return
    if not release:
        return
    choice = ask_update(game_info, release, version)
    if choice == 'skip':
        settings['skipped_update'] = release['tag']
        save_settings(data, settings)
    if choice != 'update':
        return
    folder = data / 'update'
    try:
        folder.mkdir(parents=True, exist_ok=True)
    except OSError as error:
        print(f'Update staging: {error}', file=sys.stderr)
        return
    download = folder / release['url'].rsplit('/', 1)[1]
    if not download_update(game_info, release, download):
        return
    try:
        if WINDOWS:
            program = updates.unpack(download, folder / release['tag'])
            exe = program / Path(sys.executable).name
            extra = [a for a in update_relaunch_args(sys.argv[1:]) if a in ('--launcher', '--play', '--safe-mode')]
            subprocess.Popen([str(exe), '--finish-update', str(HERE), '--after', str(os.getpid()), *extra],
                             cwd=str(program))
            sys.exit(0)

        def launch():
            return updates.launch_checked([appimage, *update_relaunch_args(sys.argv[1:])], workspace)

        process = updates.replace_appimage(download, appimage, launch=launch)
    except updates.StartupPending as pending:
        print(pending, file=sys.stderr)
        sys.exit(pending.process.wait())
    except (OSError, ValueError) as error:
        from tkinter import messagebox
        root = tk_root()
        try:
            hint = ('Keep the backup and inspect the update folder before retrying.'
                    if isinstance(error, updates.RecoveryRequired) else 'The current version will continue.')
            messagebox.showerror(f"{game_info['name']}: update", f'{error}\n\n{hint}', parent=root)
        finally:
            root.destroy()
        return
    # Keep Steam tracking the original launch until the replacement exits.
    sys.exit(process.wait())


def finish_update(game_info, target, extra_args=()):
    """Windows, run from the unpacked update: copies it over the program in `target`, then
    starts it there."""
    import updates
    target = Path(target)
    data = target / os.environ.get('VW_DATA_DIR', 'data')

    command = [str(target / Path(sys.executable).name), *extra_args]

    def launch():
        return updates.launch_checked(command, target / '.update-old', cwd=str(target))

    try:
        updates.install(HERE, target, data=data, launch=launch)
    except updates.StartupPending as pending:
        print(pending, file=sys.stderr)
        return pending.process.wait()
    except (OSError, ValueError) as error:
        from tkinter import messagebox
        recovery = isinstance(error, updates.RecoveryRequired)
        hint = ('Keep the update files and inspect .update-old before relaunching.' if recovery else
                'The previous program files are in place. Close the game and try again.')
        root = tk_root()
        try:
            messagebox.showerror(f"{game_info['name']}: update", f'{error}\n\n{hint}', parent=root)
        finally:
            root.destroy()
        if recovery:
            return 1
        try:
            subprocess.Popen([*command, '--skip-update-check'], cwd=str(target),
                             env={**os.environ, 'PYINSTALLER_RESET_ENVIRONMENT': '1'})
        except OSError:
            return 1
    return 0


def shutil_rmtree_quiet(path):
    import shutil
    shutil.rmtree(path, ignore_errors=True)


def start_command():
    """This program's own command line (the in-game "Change game folder" runs it again)."""
    if FROZEN:
        return [sys.executable]
    return [sys.executable, str(Path(sys.argv[0]).resolve())]


def restore_library_path():
    """Linux packaged: the library path the program was started with. PyInstaller puts its own
    libraries first and every child inherited them: vwport took the bundled Vulkan loader, whose
    vkCreateWaylandSurfaceKHR is null (a crash on Wayland: Steam Deck game mode, Plasma). This
    process keeps the libraries it loaded at start; children and an updated AppImage get the
    original path."""
    if not FROZEN or WINDOWS:
        return
    original = os.environ.pop('LD_LIBRARY_PATH_ORIG', None)
    if original is None:
        os.environ.pop('LD_LIBRARY_PATH', None)
    else:
        os.environ['LD_LIBRARY_PATH'] = original


def convert_switch_mod_cli(game_info, data, rest):
    """--convert-switch-mod <SOURCE> [DEST]: convert a Switch mod folder or .zip into a
    PS4-ready mod in data/mods/<name> (or DEST), pre-converting Switch .ftx textures when the
    PS4 game folder is configured."""
    import switch_mods
    from tkinter import filedialog, messagebox
    settings = load_settings(data, game_info)
    root = tk_root()
    try:
        source = Path(rest[0]) if rest else None
        if not source:
            picked = filedialog.askopenfilename(
                title='Choose a Switch mod (.zip) or cancel to pick a folder',
                filetypes=[('ZIP archives', '*.zip'), ('All files', '*.*')],
                parent=root,
            ) or filedialog.askdirectory(title='Choose a Switch mod folder', parent=root)
            if not picked:
                return 0
            source = Path(picked)
        dest = Path(rest[1]) if len(rest) >= 2 else data / 'mods' / source.stem
        res = switch_mods.convert_mod(source, dest, game_dir=settings.get('game_dir') or None)
        lines = [
            f'Converted Switch mod to:\n{res["dest"]}',
            f'Files copied: {res["files_copied"]}, CPKs converted: {res["cpks_converted"]}, '
            f'Switch textures converted: {res["ftx_converted"]}'
            + (f', skipped: {res["ftx_skipped"]}' if res['ftx_skipped'] else ''),
        ]
        if res['exefs_patches']:
            names = ', '.join(p['file'] for p in res['exefs_patches'])
            lines.append(
                f'Note: Switch ARM64 exefs patch(es) found ({names}) cannot run directly on '
                'the PS4 x86-64 executable; romfs files were still converted.'
            )
        messagebox.showinfo(game_info['name'], '\n\n'.join(lines), parent=root)
        return 0
    except (OSError, ValueError) as error:
        messagebox.showerror(game_info['name'], f'Could not convert Switch mod:\n\n{error}', parent=root)
        return 1
    finally:
        root.destroy()


def export_text(game_info, data, out):
    """--export-text [FOLDER]: the game's text as JSON sheets in a new translation mod
    (scripts/fms.py; default data/mods/My translation), from the archive the text language binds."""
    import fms
    import graphics_options
    from tkinter import messagebox
    settings = load_settings(data, game_info)
    folder = Path(out[0]) if out else data / 'mods' / 'My translation'
    language = (os.environ.get('VW_TEXT_LANGUAGE') or graphics_options.read_ini(data / 'vw.ini').get('text_language')
                or settings.get('text_language'))
    archive = 'Unicorn_CN.CPK' if language == 'simplified_chinese' else 'Unicorn_TW.CPK'
    root = tk_root()
    try:
        count = fms.export(settings.get('game_dir', ''), folder, archive)
        messagebox.showinfo(game_info['name'], f'{count} text sheets from {archive} written to\n'
                            f'{folder / "MsgSheet"}\n\nKeep only the entries you edit. Install the folder '
                            'under data/mods to use it. See docs/MODDING_GUIDE.md.',
                            parent=root)
        return 0
    except (OSError, ValueError, KeyError) as error:
        messagebox.showerror(game_info['name'], f'Could not export the text: {error}', parent=root)
        return 1
    finally:
        root.destroy()


def normalize_user_dir(data, env=None):
    env = os.environ if env is None else env
    raw = env.get('VW_USER_DIR')
    if raw:
        path = Path(raw)
        if not path.is_absolute():
            base = packaged_root() if FROZEN else RUNTIME
            path = (base / path).resolve()
        env['VW_USER_DIR'] = str(path)
        return path
    return Path(data) / 'user'


def recover_saves(data):
    import save_exchange
    try:
        user = normalize_user_dir(data)
        save_exchange.recover(user)
        save_transaction.recover(user)
    except save_transaction.RecoveryError as error:
        from tkinter import messagebox
        root = tk_root()
        try:
            messagebox.showerror('Save recovery', str(error), parent=root)
        finally:
            root.destroy()
        sys.exit(1)


def import_switch_saves(data, source=None):
    """--import-switch-save [folder or file]: converts Switch saves into the port's save slots
    (also when the folder is dropped on the program). Asks for the folder when none is given."""
    import switch_save
    from tkinter import filedialog, messagebox
    root = tk_root()
    title = 'Import Switch saves'
    try:
        if not source:
            source = filedialog.askdirectory(parent=root, title='The folder with the Switch saves '
                                             '(UCSAVEFILE00_AUTOSAVE.DAT, UCSAVEFILE01.DAT, ...)')
            if not source:
                return 0
        try:
            user = Path(os.environ.get('VW_USER_DIR', data / 'user'))
            save_transaction.recover(user)
            files = switch_save.switch_files(source)
            records = switch_save.switch_global(source, selected=files)
            import_progress = bool(records)
            index = save_transaction.title_dir(user) / save_transaction.GLOBAL
            if records and index.is_file():
                start, end = switch_save.RECORDS
                with index.open('rb') as stream:
                    desktop = stream.read(end)[start:]
                if any(desktop) and desktop != records.read_bytes()[start:end]:
                    import_progress = messagebox.askyesnocancel(
                        title, 'Replace the desktop clear record (True Zenoiran) and Library with Switch progress?\n'
                        'Choose No to import slots only, or Cancel to stop.',
                        default=messagebox.NO, icon='warning', parent=root)
                    if import_progress is None:
                        return 0
        except (OSError, ValueError) as error:
            messagebox.showerror(title, str(error), parent=root)
            return 1
        if not files or any(slot is None for slot, _ in files):
            messagebox.showerror(title, f'No Switch save (UCSAVEFILE00_AUTOSAVE.DAT, '
                                 f'UCSAVEFILE01.DAT, ...) was found in\n{source}', parent=root)
            return 1
        try:
            stages = [path for _, path in files if switch_save.is_stage_save(path)]
        except OSError as error:
            messagebox.showerror(title, str(error), parent=root)
            return 1
        if stages:
            skip = messagebox.askyesnocancel(
                title, 'These saves were made during a battle. Loading them can restart the stage, '
                'freeze the game or cause a crash.\n\n' + '\n'.join(path.name for path in stages) +
                '\n\nSkip these saves and keep the corresponding PC slots?\n'
                'Choose No to include them, or Cancel to stop the import.',
                default=messagebox.YES, icon='warning', parent=root)
            if skip is None:
                return 0
            if skip:
                files = [(slot, path) for slot, path in files if path not in stages]
                if not files:
                    messagebox.showinfo(title, 'All slots skipped. No saves were changed.', parent=root)
                    return 0
        names = '\n'.join(f'{path.name}  →  {"Auto" if slot == 0 else f"slot {slot:02d}"}'
                          for slot, path in files)
        if import_progress:
            names += '\nUCGLOBALDATA.DAT  →  clear record (True Zenoiran) and Library'
        if not messagebox.askokcancel(title, f'{names}\n\nThese slots are replaced; close the game first. Your current '
                                      'saves are backed up first (data/user/savedata_backups).',
                                      parent=root):
            return 0
        try:
            report = {}
            switch_save.import_all(source, user, report=report, eboot=data / 'out' / 'eboot.elf', selected=files,
                                   import_progress=bool(import_progress),
                                   game_dir=load_settings(data).get('game_dir'))
        except (ValueError, OSError) as error:
            messagebox.showerror(title, str(error), parent=root)
            return 1
        translated = sum(report['translated'].values())
        messagebox.showinfo(title, f'Imported {len(files)} saves into Load Game.\n'
                            f'Known names before scanning saves: {report["known_names"]}\n'
                            f'Name keys translated: {translated}', parent=root)
        return 0
    finally:
        root.destroy()


def has_shadps4():
    """This build carries the shadPS4 renderer's game executable (bin/shadps4/, see run.py)."""
    name = 'vwport.exe' if WINDOWS else 'vwport'
    return any((folder / 'shadps4' / name).is_file() for folder in (RUNTIME / 'bin', RUNTIME / 'out'))


def main(key):
    """Runs the setup and the game for GAMES[key], or one of the packaged roles (--run, --script)."""
    restore_library_path()
    marker = os.environ.pop('VW_UPDATE_READY', None)

    def ready():
        nonlocal marker
        if marker and FROZEN and re.fullmatch(r'ready-[a-f0-9]{32}', Path(marker).name):
            Path(marker).touch(exist_ok=False)
            marker = None

    args = sys.argv[1:]
    if args and args[0] in ('--run', '--script'):
        if args[0] == '--run':
            base = packaged_root() if FROZEN else RUNTIME
            recover_saves(base / os.environ.get('VW_DATA_DIR', RUNTIME))
        sys.exit(run_role(args))
    import graphics_options
    graphics_options.restore_safe_launch(os.environ)
    game_info = GAMES[key]
    if '--after' in args:
        stopped = wait_for(int(args[args.index('--after') + 1]))
        if '--finish-update' in args and not stopped:
            from tkinter import messagebox
            root = tk_root()
            try:
                messagebox.showerror(game_info['name'], 'Could not confirm the previous launcher closed. '
                                     'No files were replaced. Close the launcher and retry.', parent=root)
            finally:
                root.destroy()
            sys.exit(1)
    if '--finish-update' in args:
        idx = args.index('--finish-update')
        extra = [a for a in args if a in ('--launcher', '--play', '--safe-mode')]
        sys.exit(finish_update(game_info, args[idx + 1], extra))
    data = data_dir(game_info)
    if '--export-diagnostics' in args:  # also while the game hangs: run a second copy with it
        root = tk_root()
        try:
            export_diagnostics(root, data, load_settings(data, game_info).get('game_dir', ''))
        finally:
            root.destroy()
        sys.exit(0)
    if '--recover-switch-stage' in args:
        from tkinter import messagebox
        import switch_save
        root = tk_root()
        title = 'Recover a Switch battle save'
        try:
            after = args[args.index('--recover-switch-stage') + 1:]
            if len(after) != 2 or not all(n.isdecimal() for n in after):
                raise ValueError('Give the source and empty destination slots, e.g. --recover-switch-stage 8 9')
            slot, destination = map(int, after)
            if messagebox.askyesno(title, f'Close the game first. Make an overworld copy of slot '
                                    f'{slot} in empty slot {destination}? The original stays intact. '
                                    'You will need to restart the battle from the map.',
                                    default=messagebox.NO, parent=root):
                user = Path(os.environ.get('VW_USER_DIR', data / 'user'))
                save_transaction.recover(user)
                switch_save.recover_stage(user, slot, destination, data / 'out' / 'eboot.elf',
                                          game_dir=load_settings(data).get('game_dir'))
                messagebox.showinfo(title, f'Load slot {destination} and enter the stage from the map.', parent=root)
        except (ValueError, OSError) as error:
            messagebox.showerror(title, str(error), parent=root)
            sys.exit(1)
        finally:
            root.destroy()
        sys.exit(0)
    if '--repair-switch-save' in args:
        from tkinter import messagebox
        import switch_save
        root = tk_root()
        title = 'Repair a Switch import'
        user = Path(os.environ.get('VW_USER_DIR', data / 'user'))
        try:
            after = args[args.index('--repair-switch-save') + 1:]
            if not after or not after[0].isdecimal():
                raise ValueError('Specify the slot number after --repair-switch-save.')
            slot = int(after[0])
            if not messagebox.askyesno(title, f'Close the game first. Back up saves and repair '
                                       f'previously imported Switch slot {slot}?', parent=root):
                sys.exit(0)
            game_dir = load_settings(data).get('game_dir')
            save_transaction.recover(user)
            try:
                changed = switch_save.repair(user, slot, data / 'out' / 'eboot.elf', game_dir=game_dir)
            except switch_save.DamagedSpots as error:
                if not messagebox.askyesno(title, f'{error}\n\nOmit those gathering spots? '
                                           'They may disappear from the map. Choose No to leave '
                                           'the slot untouched.', default=messagebox.NO, parent=root):
                    sys.exit(0)
                changed = switch_save.repair(user, slot, data / 'out' / 'eboot.elf',
                                             game_dir=game_dir, allow_partial=True)
            messagebox.showinfo(title, f'Updated {changed} records in slot {slot}.' if changed
                                else 'No repairable records found.', parent=root)
        except (ValueError, OSError) as error:
            messagebox.showerror(title, str(error), parent=root)
            sys.exit(1)
        finally:
            root.destroy()
        sys.exit(0)
    if '--import-switch-save' in args:
        after = args[args.index('--import-switch-save') + 1:]
        sys.exit(import_switch_saves(data, after[0] if after else None))
    if len(args) == 1 and Path(args[0]).exists():  # a folder or file dropped on the program
        sys.exit(import_switch_saves(data, args[0]))
    if '--export-text' in args:
        sys.exit(export_text(game_info, data, args[args.index('--export-text') + 1:][:1]))
    if '--mods' in args:
        import mod_manager
        settings = load_settings(data, game_info)
        game_dir = settings.get('game_dir')
        mods_dir = Path(os.environ.get('VW_MODS_DIR', data / 'mods'))
        config_path = Path(os.environ.get('VW_MODS_CONFIG', data / 'mods.json'))
        launched = mod_manager.run_gui(
            mods_dir, config_path, game_dir=game_dir, data_dir=data,
            title=f'{game_info["name"]} — Mod Manager',
            on_launch=None if '--manage-only' in args else lambda: None,
        )
        if not launched:
            sys.exit(0)
    if '--convert-switch-mod' in args:
        sys.exit(convert_switch_mod_cli(game_info, data, args[args.index('--convert-switch-mod') + 1:][:2]))
    if '--mod-tools' in args:
        idx = args.index('--mod-tools')
        sys.argv = ['mod_tools.py', *args[idx + 1:]]
        runpy.run_path(str(RUNTIME / 'scripts' / 'mod_tools.py'), run_name='__main__')
        sys.exit(0)
    try:
        recover(data / 'game')
    except OSError as error:
        from tkinter import messagebox
        root = tk_root()
        try:
            messagebox.showerror(f"{game_info['name']}: installation recovery", str(error), parent=root)
        finally:
            root.destroy()
        sys.exit(1)
    settings = load_settings(data, game_info)
    folder = settings.get('game_dir')
    if '--choose-game' in args or not check_game(game_info, folder)[0]:
        chosen = choose_game(game_info, settings.get('source_dir', folder), settings.get('dump'),
                             settings.get('text_language'), ready=ready)
        if not chosen:
            sys.exit(0)
        folder, dump, language = chosen
        settings['source_dir'] = folder
        if os.environ.get('VW_INSTALL', '1') != '0' and Path(folder).resolve() != (data / 'game').resolve():
            installed = install_game(game_info, folder, data)
            if not installed:
                sys.exit(0)
            folder = installed
        if dump:
            settings.update(dump=dump, text_language=language)
            data.mkdir(parents=True, exist_ok=True)
            graphics_options.write_keys(data / 'vw.ini', {'text_language': language})
        settings['game_dir'] = folder
        save_settings(data, settings)

    if not settings.get('english_mode'):  # once, from the versions before Game Default was English
        if settings.get('dump') == 'english' and settings.get('text_language') == 'simplified_chinese' \
                and english_text(folder) == {'cn'}:
            # Setup chose Simplified Chinese for a patch with its English in Unicorn_CN.CPK only,
            # to show it at all; Game Default now runs it in the game's English mode (#49).
            graphics_options.write_keys(data / 'vw.ini', {'text_language': 'auto'})
            settings.update(text_language='auto')
        settings['english_mode'] = 1
        save_settings(data, settings)
    if '--skip-update-check' not in args:
        check_for_update(game_info, data, settings)
    # The panel writes the same settings that run.py reads before starting the game.
    safe = '--safe-mode' in args
    failure_count = data / 'out' / 'failed-launches'
    try:
        failures = int(failure_count.read_text())
    except (ValueError, OSError):
        failures = 0
    if failures >= 2 and not safe and '--after' not in args:
        from tkinter import messagebox
        root = tk_root()
        try:
            ready()
            safe = messagebox.askyesno('Launch recovery', 'Two launches failed. Try safe mode once? '
                                        'This uses 720p without mods or external patches and keeps your settings.',
                                        parent=root)
        finally:
            root.destroy()
    if not safe and '--after' not in args and (
        '--launcher' in args or (
            '--play' not in args
            and graphics_options.read_ini(data / 'vw.ini').get('skip_launcher') != '1'
        )
    ):
        import launch_panel
        recover_saves(data)
        root = tk_root()
        try:
            command = [os.environ['APPIMAGE']] if FROZEN and os.environ.get('APPIMAGE') else start_command()
            choice = launch_panel.show(root, game_info['name'], folder, data, command, ready=ready,
                                     renderer=has_shadps4() and not os.environ.get('VW_RENDERER'),
                                     deck=graphics_options.is_deck(os.environ))
            safe = choice == 'safe'
            if not choice:
                sys.exit(0)
        finally:
            root.destroy()
    os.environ.update(VW_GAME_DIR=folder, VW_DATA_DIR=str(data), VW_CONFIG=str(data / 'vw.ini'))
    if safe:
        os.environ['VW_SAFE_MODE'] = '1'
    if FROZEN:
        # run.py uses the vwport of this bundle (bin/); one placed beside the program replaces it
        # (testing a build).
        beside = HERE / ('vwport.exe' if WINDOWS else 'vwport')
        if beside.is_file():
            os.environ['VW_PROBE'] = str(beside)
    # run.py turns it into VW_CHOOSE_GAME_COMMAND for the in-game menu.
    os.environ['VW_START_COMMAND'] = (subprocess.list2cmdline if WINDOWS else shlex.join)(start_command())
    data.mkdir(parents=True, exist_ok=True)
    end_leftover_game(game_info, ready=ready)
    recover_saves(data)
    ready()
    report = {}
    try:
        code = run_role(['--run'], report=report)
    except SystemExit as stop:
        code = stop.code
    try:
        if code in (0, None):
            failure_count.unlink(missing_ok=True)
        elif code != 130:
            failure_count.parent.mkdir(parents=True, exist_ok=True)
            failure_count.write_text(str(failures + 1))
    except OSError:
        pass
    if code not in (0, None):
        report_failure(game_info, data, code, folder, log=report.get("log"))
    sys.exit(code)
