# SPDX-License-Identifier: GPL-2.0-or-later
"""Pre-launch graphics selection shared by the packaged launcher and the Deck shortcut."""

import ctypes as ct
import os
import subprocess
import sys
import time
from pathlib import Path

if __name__ == '__main__':
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
import diagnostics
from game_profiles import PROFILES
import graphics_options as graphics
import steam_library

OFF_ON = {'0': 'Off', '1': 'On'}
RES = {
    '0.6': 'Eco',
    '720p': '720p',
    '900p': '900p',
    'native': '1080p',
    '1440p': '1440p',
    '1800p': '1800p',
    '4K': '4K',
}
SAFE_ASPECT = {'aspect_ratio': '21:9', 'screen_fit': 'fit', 'display_mode': 'borderless'}
ASPECT_LABELS = {k: k for k in graphics.ASPECT_RATIOS}
ASPECT_LABELS['32:9'] = '32:9 Experimental'
DISPLAY = [
    ('render_resolution', 'Render resolution', RES),
    ('aspect_ratio', 'Aspect ratio', ASPECT_LABELS),
    (
        'display_mode',
        'Display mode',
        {'windowed': 'Windowed', 'borderless': 'Borderless', 'fullscreen': 'Fullscreen'},
    ),
    (
        'window_size',
        'Window size',
        {'auto': 'Fit screen', **{k: k for k in ('720p', '900p', '1080p', '1440p', '4K')}},
    ),
    ('screen_fit', 'Screen fit', {'fit': 'Fit', 'stretch': 'Stretch'}),
    (
        'fps_limit',
        'Frame rate',
        {'0': 'Default (60)', '50': '50 FPS', '45': '45 FPS', '40': '40 FPS', '30': '30 FPS'},
    ),
    ('vsync', 'VSync', OFF_ON),
]
PRESETS = {
    'Quality': ('native', '0', '0', '0', '1'),
    'Performance': ('720p', '0', '0', '0', '0'),
    'Balanced 40': ('720p', '40', '0', '0', '0'),
    'Balanced 45': ('720p', '45', '0', '0', '0'),
    'Battery': ('0.6', '30', '0', '0', '0'),
}
PRESET_KEYS = ('render_resolution', 'fps_limit', 'anime4k', 'fsr1', 'rcas')
IMAGE = [
    ('anime4k', 'Anime4K', {'0': 'Off', '1': 'Fast', '2': 'Quality'}),
    ('fsr1', 'FSR 1 upscaling', OFF_ON),
    ('rcas', 'Sharpening', OFF_ON),
    ('rcas_strength', 'Strength', {str(n): f'{n}%' for n in range(101)}),
    ('show_fps', 'Performance overlay', OFF_ON),
]
LANGUAGES = {
    'auto': 'Game default',
    'japanese': 'Japanese',
    'traditional_chinese': 'Traditional Chinese',
    'simplified_chinese': 'Simplified Chinese',
    'korean': 'Korean',
    'english': 'English',
    'french': 'Français',
    'spanish': 'Español',
    'german': 'Deutsch',
    'italian': 'Italiano',
}
ACCESS = [('mono_audio', 'Mono audio', OFF_ON), ('text_language', 'Text language', LANGUAGES)]
ACCESS_OPTIONS = {key: choices for key, _, choices in ACCESS}
SLOTS = PROFILES['CUSA36381']['mod_archive_merge']['slots']


def language_hint(language):
    if language == 'auto':
        return 'Game default uses English with the English patch. Other languages may require additional files.'
    if language == 'korean':
        return 'Requires Unicorn_KO.CPK from the Korean PS4 release.'
    if language in SLOTS:
        fallback = ' or the English patch' if language == 'english' else ''
        return f'Requires {SLOTS[language]}{fallback}.'
    if language == 'japanese':
        return 'Japanese text is included.'
    return 'Chinese text is included. The English patch may replace it with English.'


RENDERER = ('renderer', 'Renderer', {'native': 'Native', 'shadps4': 'shadPS4'})
HINT = {
    'mono_audio': 'Mix left and right channels so you hear both through either ear on stereo output.',
    'export_text': 'Choose a parent folder for a new Translation template. Existing sheets are never overwritten.',
    'mods': 'Manage installed mods and profiles.',
    'switch': 'Choose the original Switch save folder to start an import.',
    'check_updates': 'Press Play to save for future launches. Off skips the online update check.',
    'skip_launcher': 'Press Play to save. On launches straight into the game next time (use --launcher to reopen).',
    'diagnostics': 'Review the latest log before exporting a diagnostics archive.',
    'folder': 'Open the active desktop save folder.',
    'cache': 'Review generated shaders and Vulkan pipelines. Clearing them forces a rebuild.',
    'render_resolution': 'Higher settings sharpen edges and use more GPU power.',
    'aspect_ratio': '32:9 Safe centers 21:9 with side bars (Fit, Borderless). Experimental may show edge gaps. Restart required.',
    'display_mode': 'Borderless fills the desktop. Windowed allows resizing.',
    'window_size': 'Choose Windowed to set the size of the game window.',
    'screen_fit': 'Fit preserves proportions. Stretch fills the screen.',
    'vsync': 'Reduces tearing and can add input delay.',
    'fps_limit': 'Lower limits can save battery. Match your display refresh rate.',
    'anime4k': 'Redraws fine lines. Quality uses more GPU time.',
    'rcas': 'Sharpening while upscaling requires FSR 1.',
    'rcas_strength': 'Adjust sharpening from 0% to 100%.',
    'fsr1': 'Enlarges a lower resolution image to fit the screen.',
    'show_fps': 'Show performance counters in the game.',
    'renderer': 'Choose which renderer to start.',
    'preset': 'Apply a quality or power preset. Choose 40 at 120 Hz, 45 at 90 Hz, or Battery at 60 Hz.',
    'safe': 'Launch once at 720p without mods, external patches or enhancements. Keeps your normal settings.',
}


def resolution(key, aspect):
    width, height = graphics.render_size(key, aspect)
    return f'{width} × {height}'


def overrides(env):
    """Surface run.py and probe overrides without storing them as preferences."""
    locked = {}
    for key, var in {
        'render_resolution': 'VW_RENDER_SCALE',
        'aspect_ratio': 'VW_ASPECT_RATIO',
        'screen_fit': 'VW_SCREEN_FIT',
        'fps_limit': 'VW_FPS_LIMIT',
        'vsync': 'VW_VSYNC',
        'anime4k': 'VW_ANIME4K',
        'rcas': 'VW_RCAS',
        'fsr1': 'VW_FSR1',
    }.items():
        value = env.get(var)
        if value:
            options = next(opts for k, _, opts in DISPLAY + IMAGE if k == key)
            locked[key] = (
                var,
                options.get(value, value) if key in ('fsr1', 'rcas', 'vsync', 'anime4k') else value,
            )
    language = env.get('VW_TEXT_LANGUAGE')
    if language:
        locked['text_language'] = ('VW_TEXT_LANGUAGE', LANGUAGES.get(language, 'Custom'))
    mono = env.get('VW_MONO_AUDIO')
    if mono in OFF_ON:
        locked['mono_audio'] = ('VW_MONO_AUDIO', OFF_ON[mono])
    if env.get('VW_UPDATES') == '0':
        locked['check_updates'] = ('VW_UPDATES', 'Off')
    if env.get('UO_ECO') == '1':
        locked.setdefault('render_resolution', ('UO_ECO', '60%'))
    return locked


def initial(ini, deck):
    values = {
        'display_mode': 'borderless' if deck else 'windowed',
        'vsync': '0' if deck else '1',
        'rcas': '1',
        'rcas_strength': '75',
        'render_resolution': '720p' if deck else 'native',
        'aspect_ratio': '16:10' if deck else '16:9',
    }
    values.update(ini)
    values.update(graphics.startup_options(values))
    return {
        k: values[k] if values.get(k) in options else next(iter(options))
        for k, _, options in DISPLAY + IMAGE + [RENDERER]
    } | {
        k: ini.get(k, next(iter(options))) for k, _, options in ACCESS
    }


def save(path, values, original, renderer, access_changes=()):
    # Re-read other settings so progress, input bindings and language are preserved.
    ini = graphics.read_ini(path)
    changes = {k: v for k, v in values.items() if v != original[k] or k not in ini}
    for key, choices in ACCESS_OPTIONS.items():
        if key not in access_changes or values.get(key) not in choices:
            changes.pop(key, None)
    for key in ('check_updates', 'skip_launcher'):
        if values.get(key) == original.get(key):
            changes.pop(key, None)
    if 'deck_eco' in ini:
        changes.update(render_resolution=values['render_resolution'], deck_eco=None)
    if not renderer:
        changes.pop('renderer', None)
    graphics.save_launch(path, original, changes)


class Pad:
    """Poll SDL gamepads without creating a second window or grabbing a device."""

    def __init__(self):
        self.pads = {}
        self.last = set()
        self.scan = self.repeat = 0
        name = 'SDL3.dll' if os.name == 'nt' else 'libSDL3.so.0'
        if getattr(sys, 'frozen', False):
            name = str(Path(sys._MEIPASS) / 'runtime' / 'bin' / name)
        self.lib = ct.CDLL(name)
        ptr, num, flag = ct.c_void_p, ct.c_int, ct.c_bool
        for name, result, args in [
            ('InitSubSystem', flag, [ct.c_uint]),
            ('QuitSubSystem', None, [ct.c_uint]),
            ('GetGamepads', ct.POINTER(ct.c_uint), [ct.POINTER(num)]),
            ('OpenGamepad', ptr, [ct.c_uint]),
            ('CloseGamepad', None, [ptr]),
            ('free', None, [ptr]),
            ('GetGamepadButton', flag, [ptr, num]),
            ('RumbleGamepad', flag, [ptr, ct.c_uint16, ct.c_uint16, ct.c_uint32]),
            ('GetGamepadAxis', ct.c_int16, [ptr, num]),
            ('PumpEvents', None, []),
            ('FlushEvents', None, [ct.c_uint, ct.c_uint]),
        ]:
            fn = getattr(self.lib, 'SDL_' + name)
            fn.restype, fn.argtypes = result, args
        if not self.lib.SDL_InitSubSystem(0x2000):
            raise OSError('SDL gamepad unavailable')

    def poll(self):
        now = time.monotonic()
        s = self.lib
        s.SDL_PumpEvents()
        s.SDL_FlushEvents(0x600, 0x6FF)
        if now >= self.scan:
            self.scan = now + 1
            n = ct.c_int()
            ids = s.SDL_GetGamepads(ct.byref(n))
            active = {ids[i] for i in range(n.value)} if ids else set()
            s.SDL_free(ids)
            for i in self.pads.keys() - active:
                s.SDL_CloseGamepad(self.pads.pop(i))
            for i in active - self.pads.keys():
                if handle := s.SDL_OpenGamepad(i):
                    self.pads[i] = handle
        held = set()
        for pad in self.pads.values():
            for i, key in (
                (0, 'Return'),
                (1, 'Escape'),
                (2, 'x'),
                (6, 'p'),
                (9, 'Prior'),
                (10, 'Next'),
                (11, 'Up'),
                (12, 'Down'),
                (13, 'Left'),
                (14, 'Right'),
            ):
                if s.SDL_GetGamepadButton(pad, i):
                    held.add(key)
            for axis, neg, pos in ((0, 'Left', 'Right'), (1, 'Up', 'Down')):
                value = s.SDL_GetGamepadAxis(pad, axis)
                if abs(value) > 18000:
                    held.add(pos if value > 0 else neg)
        pressed = held - self.last
        self.last = held
        if pressed:
            self.repeat = now + 0.42
            return min(pressed)
        if now >= self.repeat:
            self.repeat = now + 0.12
            return next(iter(held & {'Up', 'Down', 'Left', 'Right'}), None)

    def rumble(self, percent, duration):
        strength = 65535 * percent // 100
        return any(self.lib.SDL_RumbleGamepad(handle, strength, strength, duration)
                   for handle in self.pads.values())

    def close(self):
        for handle in self.pads.values():
            self.lib.SDL_CloseGamepad(handle)
        self.lib.SDL_QuitSubSystem(0x2000)


class Panel:
    # Keep the preset out of persisted values and remember what cycling past it restores.
    before_safe = None

    def aspect_label(self):
        return '32:9 Safe' if self.before_safe else ASPECT_LABELS[self.values['aspect_ratio']]

    def __init__(self, root, title, game, data, command, renderer=False, deck=False):
        import tkinter as tk
        import shader_cache

        self.game, self.data, self.command, self.title = Path(game), Path(data), command, title
        self.renderer = renderer
        self.path = self.data / 'vw.ini'
        ini, recovered = graphics.panel_settings(self.path)
        self.original = initial(ini, deck)
        self.values = self.original.copy()
        self.locked = overrides(os.environ)
        self.access_changes = set()
        self.access_overrides = {
            key: os.environ[self.locked[key][0]] for key in ACCESS_OPTIONS if key in self.locked
        }
        self.languages_dir = Path(os.environ.get('VW_LANGUAGES_DIR', self.data / 'languages'))
        self.result = False
        self.page = 0
        self.focus = -1
        self.message = 'Last launch was unconfirmed. Previous settings restored.' if recovered else ''
        self.tabs = ['Display', 'Image']
        self.pages = [DISPLAY, IMAGE + ([RENDERER] if renderer else []) + [
            ('preset', 'Preset', {name: name for name in ('Custom', *PRESETS)}),
            ('safe', 'Safe launch', OFF_ON),
        ]]
        self.values.update(preset='Custom', safe='0')
        self.accounts = steam_library.accounts() if sys.platform.startswith('linux') else []
        self.custom = self.data / 'artwork'
        if sys.platform.startswith('linux'):
            self.tabs.append('Steam')
            self.pages.append(
                [
                    (
                        'account',
                        'Steam account',
                        {str(i): p.parent.name for i, p in enumerate(self.accounts)} or {'0': 'None found'},
                    ),
                    ('art', 'Library artwork', {'default': 'Game files', 'custom': 'Custom folder'}),
                    ('browse', 'PNG folder', {'0': 'Browse…'}),
                    ('install', 'Steam library', {'0': 'Add to Steam'}),
                ]
            )
        self.values.update(account='0', art='default', browse='0', install='0')
        if len(self.accounts) == 1:
            self.pages[2][0][2]['0'] = 'Local account'
        self.tabs.append('Saves')
        self.pages.append([])
        self.refresh_saves()
        self.tabs.append('Tools')
        tools = [
            ('mods', 'Mod Manager', {'0': 'Open'}),
            ('switch', 'Switch saves', {'0': 'Import folder'}),
            ('diagnostics', 'Diagnostics', {'0': 'Review log'}),
            ('folder', 'Save location', {'0': 'Open folder'}),
            ('feedback', 'Launcher vibration', {'0': 'Off', '10': 'Light', '25': 'Medium', '50': 'Strong'}),
            ('cache', 'Shader cache', {'0': 'Review / clear' if shader_cache.can_clear() else 'Review only'}),
            ('test_pad', 'Controller test', {'0': 'Vibrate'}),
            ('export_text', 'Translation template', {'0': 'Export JSON'}),
            ('check_updates', 'Check for updates', OFF_ON),
            ('skip_launcher', 'Skip launcher on start', OFF_ON),
        ]
        self.pages.append(tools)
        self.tabs.append('Access')
        self.pages.append(ACCESS)
        self.values.update({k: '0' for k, _, _ in tools})
        self.values['check_updates'] = self.original['check_updates'] = '0' if ini.get('check_updates') == '0' else '1'
        self.values['skip_launcher'] = self.original['skip_launcher'] = '1' if ini.get('skip_launcher') == '1' else '0'
        self.feedback_path = self.data / 'launcher-input.ini'
        self.values['feedback'] = graphics.read_ini(self.feedback_path).get('launcher_vibration', '0')
        if self.values['feedback'] not in ('0', '10', '25', '50'):
            self.values['feedback'] = '0'
        self.window = win = tk.Toplevel(root)
        win.title(title + ' — Launch options')
        win.configure(bg='#130f0c')
        win.protocol('WM_DELETE_WINDOW', self.cancel)
        win.resizable(False, False)
        w, h = win.winfo_screenwidth(), win.winfo_screenheight()
        self.scale = min(1, (w - 4) / 960, (h - 40) / 600)
        sw, sh = round(960 * self.scale), round(600 * self.scale)
        win.geometry(f'{sw}x{sh}+{max(0, (w - sw) // 2)}+{max(0, (h - sh) // 2)}')
        self.canvas = tk.Canvas(win, width=sw, height=sh, highlightthickness=0, bg='#201912')
        self.canvas.pack(expand=True)
        self.images = {}
        for key, filename in [('map', 'pic0.png'), ('cover', 'icon0.png')]:
            try:
                im = tk.PhotoImage(master=win, file=str(self.game / 'sce_sys' / filename))
                self.images[key] = im.subsample(2 if self.scale == 1 else 3)
            except tk.TclError:
                pass
        self.targets = []
        self.canvas.bind('<Button-1>', self.click)
        self.bind_keyboard(win)
        win.bind('<MouseWheel>', lambda ev: self.key('Down' if ev.delta < 0 else 'Up'))
        try:
            self.pad = Pad()
        except (OSError, AttributeError):
            self.pad = None
        self.draw()
        self.root = root
        self.poll_id = root.after(80, self.poll)
        win.after_idle(win.focus_force)

    def bind_keyboard(self, win):
        released = {}

        def press(event):
            key = event.keysym
            if key in ('Return', 'space'):
                # X11 can synthesize a release immediately before each repeat.
                last = released.get(key, event.time - 10)
                released[key] = None
                if last is None or (event.time - last) % (1 << 32) < 10:
                    return
            self.key(key)

        def release(event):
            if event.keysym in released:
                released[event.keysym] = event.time

        def focus_out(event):
            released.clear()
            if self.confirming:
                self.confirming = False
                self.cache_snapshot = None
                self.message = ''
                self.draw()

        win.bind('<FocusOut>', focus_out)
        win.bind('<KeyPress>', press)
        win.bind('<KeyRelease>', release)

    def poll(self):
        self.poll_id = None
        if not self.pad:
            return
        connected = bool(self.pad.pads)
        key = self.pad.poll()
        if bool(self.pad.pads) != connected:
            self.draw()
        if key and self.window.focus_displayof() is not None and not self.window.grab_current():
            if key in ('Up', 'Down', 'Left', 'Right', 'Prior', 'Next') and self.values['feedback'] != '0':
                self.pad.rumble(int(self.values['feedback']), 35)
            self.key(key)
        if self.window.winfo_exists():
            self.poll_id = self.root.after(25, self.poll)

    def cancel(self):
        self.window.destroy()

    def play(self):
        if self.values['safe'] == '1':
            self.result = 'safe'
            self.window.destroy()
            return
        try:
            preferences = {k: self.values[k] for k in self.original}
            save(self.path, preferences, self.original, self.renderer, self.access_changes)
        except OSError as exc:
            self.message = str(exc)[:132]
            self.draw()
            return
        self.result = True
        self.window.destroy()

    def switch(self, page):
        self.confirming = False
        self.page = page % len(self.tabs)
        self.focus = 0
        self.message = ''
        self.draw()

    def change_aspect(self, step):
        choices = list(ASPECT_LABELS)
        if self.locked.keys().isdisjoint(SAFE_ASPECT):
            choices.insert(choices.index('32:9'), '32:9 Safe')
        current = '32:9 Safe' if self.before_safe else self.values['aspect_ratio']
        choice = choices[(choices.index(current) + step) % len(choices)]
        if choice == '32:9 Safe':
            self.before_safe = {name: self.values[name] for name in SAFE_ASPECT}
            self.values.update(SAFE_ASPECT)
        else:
            if self.before_safe:
                self.values.update(self.before_safe)
                self.before_safe = None
            self.values['aspect_ratio'] = choice

    def change(self, i, step):
        self.focus = i
        k, _, opts = self.pages[self.page][i]
        self.message = ''
        if k in self.locked:
            self.draw()
            return
        if k not in ('execute', 'cache'):
            self.confirming = False
        if self.tabs[self.page] == 'Tools' and k not in ('feedback', 'check_updates', 'skip_launcher'):
            self.tool_action(k)
        elif k in ACCESS_OPTIONS:
            keys = list(opts)
            current = self.values[k]
            index = keys.index(current) if current in opts else (-1 if step > 0 else 0)
            self.values[k] = keys[(index + step) % len(keys)]
            self.access_changes.add(k)
        elif k == 'execute':
            self.save_action()
        elif k == 'browse':
            from tkinter import filedialog

            selected = filedialog.askdirectory(parent=self.window, title='Choose Steam artwork folder')
            if selected:
                self.custom = Path(selected)
                self.values['art'] = 'custom'
                self.message = self.custom.name[:64]
        elif k == 'install':
            self.install()
        elif k == 'aspect_ratio':
            self.change_aspect(step)
        else:
            keys = list(opts)
            v = self.values
            v[k] = keys[(keys.index(v[k]) + step) % len(keys)]
            if k in SAFE_ASPECT:
                self.before_safe = None
            if k == 'feedback':
                try:
                    graphics.write_keys(self.feedback_path, {'launcher_vibration': v[k]})
                except OSError as exc:
                    self.message = str(exc)[:130]
            elif k == 'preset':
                if v[k] == 'Custom':
                    v.update({name: self.original[name] for name in PRESET_KEYS})
                else:
                    for name, setting in zip(PRESET_KEYS, PRESETS[v[k]]):
                        if name not in self.locked:
                            v[name] = setting
            elif k in PRESET_KEYS:
                v['preset'] = 'Custom'
        self.draw()

    def tool_action(self, key):
        try:
            if key == 'cache':
                import shader_cache
                if self.confirming:
                    self.confirming = False
                    shader_cache.clear(self.data, self.user, self.cache_snapshot)
                    self.cache_snapshot = None
                    self.message = 'Shader cache cleared. The next launch may take longer.'
                else:
                    self.cache_snapshot = shader_cache.inventory(self.data, self.user)
                    if self.cache_snapshot:
                        size = sum(item[0] for item in self.cache_snapshot.values()) / (1024 * 1024)
                        summary = f'{len(self.cache_snapshot)} files ({size:.2f} MiB)'
                        if not shader_cache.can_clear():
                            self.cache_snapshot = None
                            self.message = f'Review only. {summary}. Safe clearing unavailable on this system.'
                            return
                        self.confirming = True
                        self.message = (f'Clear {summary}? '
                                        'Close the game first. Confirm again to clear or Back to cancel.')
                    else:
                        self.message = 'No managed shader cache files found.'
            elif key == 'test_pad':
                if self.pad and self.pad.rumble(int(self.values['feedback']) or 25, 180):
                    self.message = 'Vibration sent.'
                else:
                    self.message = 'No connected controller accepted vibration.'
            elif key == 'folder':
                path = self.user / 'savedata'
                if not path.is_dir():
                    self.message = 'Start the game once to create the save folder.'
                elif os.name == 'nt':
                    os.startfile(path)
                else:
                    subprocess.Popen(['xdg-open', str(path)])
            elif key == 'diagnostics' and diagnostics.latest_run(self.data) is None:
                self.message = 'No run logs available'
            else:
                flags = {'mods': '--mods', 'switch': '--import-switch-save',
                         'diagnostics': '--export-diagnostics', 'export_text': '--export-text'}
                args = [*self.command, flags[key]]
                env = {**os.environ, 'PYINSTALLER_RESET_ENVIRONMENT': '1'}
                if key == 'mods':
                    args.append('--manage-only')
                elif key == 'export_text':
                    from tkinter import filedialog
                    parent = filedialog.askdirectory(parent=self.window, mustexist=True,
                                                     title='Choose where to create Translation template')
                    if not parent:
                        return
                    args.append(str(Path(parent) / 'Translation template'))
                    env['VW_TEXT_LANGUAGE'] = self.access_overrides.get('text_language', self.values['text_language'])
                result = subprocess.run(args, env=env)
                if result.returncode:
                    self.message = 'Tool exited with an error. Check the log.'
                self.refresh_saves()
        except (OSError, ValueError) as exc:
            self.message = str(exc)[:130]

    def refresh_saves(self):
        import save_backup
        import save_library
        self.user = Path(os.environ.get('VW_USER_DIR', self.data / 'user'))
        slots = save_library.slots(self.user) or {'-': 'No saves'}
        backups = {name: name for name in save_backup.list_backups(self.user)} or {'-': 'No backups'}
        free = {str(n): f'{n:02}' for n in range(1, 100)
                if not save_library.slot_file(self.user, n).parent.exists()} or {'-': 'Full'}
        rows = [
            ('slot', 'Source slot', slots),
            ('destination', 'Empty destination', free),
            ('snapshot', 'Backup', backups),
            ('operation', 'Action', {
                'backup': 'Back up all', 'restore': 'Restore all', 'copy': 'Duplicate',
                'export_snapshot': 'Export snapshot (.uosnap)', 'import_snapshot': 'Import snapshot (.uosnap)',
                'export': 'Export slot', 'import': 'Import slot', 'progress': 'Import + progress',
                'repair': 'Repair import', 'salvage': 'Partial recovery', 'recover': 'Recover battle', 'delete': 'Delete manual'}),
            ('execute', 'Selected action', {'0': 'Run'}),
        ]
        self.pages[self.tabs.index('Saves')] = rows
        for key, _, choices in rows:
            if self.values.get(key) not in choices:
                self.values[key] = next(iter(choices))
        self.confirming = False

    def exchange_snapshot(self, op):
        from tkinter import filedialog, messagebox
        import platform
        import save_exchange

        if op == 'export_snapshot':
            folder = filedialog.askdirectory(parent=self.window, title='Export snapshot outside the user folder')
            if folder:
                path = save_exchange.export_snapshot(self.user, folder, device=platform.system() or 'Desktop')
                self.message = f'Exported {path.name}'
            return

        path = filedialog.askopenfilename(parent=self.window, filetypes=[('Save snapshot', '*.uosnap')])
        if not path:
            return
        info = save_exchange.inspect_snapshot(path)
        expected_digest = save_exchange.manifest_digest(info)
        title = 'Import snapshot'
        if not messagebox.askyesno(title, f"{info['device']} · {info['timestamp']} · {len(info['slots'])} slots\n\n"
                                   "Replace all desktop saves and shared progress with this snapshot?",
                                   default=messagebox.NO, parent=self.window):
            return
        try:
            save_exchange.import_snapshot(self.user, path, overwrite=False, expected_digest=expected_digest)
        except save_exchange.ConflictError:
            if not messagebox.askyesno(title, 'Local saves have diverged. Overwrite all local saves anyway?',
                                       default=messagebox.NO, icon='warning', parent=self.window):
                return
            save_exchange.import_snapshot(self.user, path, overwrite=True, expected_digest=expected_digest)
        self.message = 'Snapshot imported.'

    def save_action(self):
        from tkinter import filedialog, messagebox
        import save_exchange
        import save_transaction
        import save_backup
        import save_library as library
        import switch_save
        import zipfile

        try:
            save_exchange.recover(self.user)
            save_transaction.recover(self.user)
        except save_transaction.RecoveryError as exc:
            self.confirming = False
            messagebox.showerror('Save recovery', str(exc), parent=self.window)
            return

        op = self.values['operation']
        source, dest = self.values['slot'], self.values['destination']
        snapshot = self.values['snapshot']
        if op in ('copy', 'export', 'repair', 'salvage', 'recover', 'delete') and source == '-':
            self.message = 'Select an existing save first.'
            return
        if op in ('copy', 'import', 'progress', 'recover') and dest == '-':
            self.message = 'No empty manual slots available.'
            return
        if op == 'restore' and snapshot == '-':
            self.message = 'No backups available.'
            return
        prompts = {
            'restore': f'Replace ALL saves with backup {snapshot}? A safety copy will be kept.',
            'delete': f'Delete manual slot {source}? A full backup will be kept.',
            'salvage': f'Discard damaged gathering spots in slot {source}? A backup will be kept.',
            'repair': f'Repair Switch import {source} in place? A backup will be kept.',
            'recover': f'Copy {source} to {dest} and restart the battle from the map? The original stays intact.',
            'copy': f'Duplicate slot {source} into slot {dest}?',
            'import': f'Import into slot {dest} and keep local progress?',
            'progress': f'Import into slot {dest} with global progress? Existing progress is protected.',
        }
        if op == 'salvage':
            try:
                data = bytearray(library.slot_file(self.user, int(source)).read_bytes())
                library.validate(data)
                switch_save.convert_spots(data, repair=True)
            except switch_save.DamagedSpots as exc:
                prompts[op] = str(exc).split('.')[0] + f'. Discard them in slot {source}?'
            except (ValueError, OSError) as exc:
                self.message = str(exc)[:120]
                return
            else:
                self.message = 'No partial recovery needed. Choose Repair import.'
                return
        if op in prompts and not self.confirming:
            self.confirming = True
            self.message = prompts[op] + ' Confirm again or press Back.'
            return
        self.confirming = False
        try:
            if op in ('export_snapshot', 'import_snapshot'):
                self.exchange_snapshot(op)
            elif op == 'backup':
                made = save_backup.backup(self.user)
                self.message = 'Backup created.' if made else 'No new save changes to back up.'
            elif op == 'delete':
                library.remove_slot(self.user, int(source))
                self.message = f'Slot {source} deleted. Restore the backup to undo.'
            elif op == 'restore':
                save_backup.restore(self.user, snapshot)
                self.message = 'Backup restored.'
            elif op in ('repair', 'salvage'):
                count = switch_save.repair(self.user, int(source), self.data / 'out/eboot.elf',
                                           game_dir=self.game, allow_partial=op == 'salvage')
                self.message = f'Updated {count} records in slot {source}.'
            elif op == 'recover':
                switch_save.recover_stage(self.user, int(source), int(dest), self.data / 'out/eboot.elf',
                                          game_dir=self.game)
                self.message = f'Load slot {dest} and restart the battle from the map.'
            elif op == 'export':
                path = filedialog.asksaveasfilename(parent=self.window, defaultextension='.uosave',
                                                    initialfile=f'Slot-{source}.uosave')
                if path:
                    library.export_slot(self.user, int(source), path)
                    self.message = 'Save exported.'
            else:
                progress = None
                if op == 'copy':
                    content = library.slot_file(self.user, int(source)).read_bytes()
                else:
                    path = filedialog.askopenfilename(parent=self.window, filetypes=[('Save archive', '*.uosave')])
                    if not path:
                        return
                    content, progress = library.read_archive(path)
                library.copy_to_empty(self.user, int(dest), content, progress if op == 'progress' else None)
                self.message = f'Slot {dest} created.'
            self.refresh_saves()
        except save_transaction.RecoveryError as exc:
            messagebox.showerror('Save recovery', str(exc), parent=self.window)
        except switch_save.DamagedSpots as exc:
            self.message = str(exc).split('.')[0] + '. Reimport or choose Partial recovery.'
        except (OSError, ValueError, zipfile.BadZipFile, RuntimeError) as exc:
            self.message = str(exc)[:135]

    def install(self):
        if not self.accounts:
            self.message = 'Sign in to Steam once before adding the game.'
            return
        try:
            folder = self.custom if self.values['art'] == 'custom' else None
            if self.values['art'] == 'custom' and not any(
                (folder / (key + '.png')).is_file() for key in steam_library.SLOTS
            ):
                self.message = 'Choose a folder containing at least one named PNG.'
                return
            _, n = steam_library.install(
                self.accounts[int(self.values['account'])], self.title, self.command, self.game, folder
            )
            self.message = f'Steam shortcut ready with {n} images. Restart Steam to refresh.'
        except (OSError, ValueError, subprocess.SubprocessError) as exc:
            self.message = str(exc)[:132]

    def key(self, key):
        rows = self.pages[self.page]
        i = self.focus
        if key not in ('Return', 'space') and self.confirming:
            self.confirming = False
            self.message = ''
        if key in ('Escape', 'b'):
            if i == -1:
                return self.cancel()
            self.focus = -1
        elif key in ('Next', 'e', 'Tab', 'Prior', 'q'):
            return self.switch(self.page + (-1 if key in ('Prior', 'q') else 1))
        elif key == 'x' and len(self.tabs) > 2:
            return self.switch(2)
        elif key == 'p':
            return self.play()
        elif key in ('Down', 'Up'):
            self.focus = (i + 1 + (1 if key == 'Down' else -1)) % (len(rows) + 1) - 1
        elif key in ('Left', 'Right', 'Return', 'space'):
            if i == -1:
                return (
                    self.play()
                    if key in ('Return', 'space')
                    else self.switch(self.page + (1 if key == 'Right' else -1))
                )
            if len(rows[i][2]) == 1 and key in ('Left', 'Right'):
                return
            return self.change(i, -1 if key == 'Left' else 1)
        else:
            return
        self.message = ''
        if self.focus >= 0 and rows[self.focus][0] == 'diagnostics':
            self.message = diagnostics.run_summary(self.data)
        self.draw()

    def click(self, event):
        x, y = event.x / self.scale, event.y / self.scale
        for x1, y1, x2, y2, action in self.targets:
            if x1 <= x < x2 and y1 <= y < y2:
                action()
                break

    def draw(self):
        c, s = self.canvas, self.scale
        c.delete('all')
        self.targets.clear()
        gold, bright, ivory, muted = '#b39258', '#f5d797', '#fff5dc', '#ccbea4'

        def box(x, y, r, b, fill='', outline='', weight=1):
            c.create_rectangle(x * s, y * s, r * s, b * s, outline=outline, fill=fill, width=weight)

        def text(x, y, label, size=17, color=ivory, anchor='w', family='Noto Sans', weight='normal', width=0):
            c.create_text(
                x * s,
                y * s,
                text=label,
                fill=color,
                font=(family, -round(size * s), weight),
                anchor=anchor,
                width=int(width * s),
            )

        def target(x, y, r, b, fn):
            self.targets.append((x, y, r, b, fn))

        if 'map' in self.images:
            c.create_image(480 * s, 270 * s, image=self.images['map'])
        box(0, 0, 960, 540, outline='#a58449', weight=2)
        box(45, 35, 357, 492, '#19140f', '#6f5430', 2)
        box(50, 40, 352, 487, outline='#bb995c')
        if 'cover' in self.images:
            c.create_image(201 * s, 196 * s, image=self.images['cover'])
            box(72, 67, 330, 325, outline=gold)
        else:
            text(201, 190, self.title, 24, bright, 'center', 'Noto Serif', width=250)
        text(201, 353, self.title, 23, ivory, 'center', 'Noto Serif', 'bold')
        box(94, 381, 308, 382, gold)
        active = self.focus == -1
        box(72, 405, 330, 462, '#eed49b' if active else '#392d20', bright if active else gold, 2)
        text(201, 433, '▶   Play', 22, '#241808' if active else bright, 'center', 'Noto Sans', 'bold')
        target(72, 405, 330, 462, self.play)
        box(381, 35, 919, 492, '#171410', '#74603e', 2)
        box(386, 40, 914, 487, outline='#a78955')
        span = 502 / len(self.tabs)
        for j, name in enumerate(self.tabs):
            x = 399 + j * span
            if j == self.page:
                box(x, 54, x + span, 100, '#473623')
                box(x, 98, x + span, 101, bright)
            text(x + span / 2, 76, name, 20, bright if j == self.page else muted, 'center', 'Noto Serif', 'bold')
            target(x, 51, x + span, 101, lambda j=j: self.switch(j))
        box(399, 101, 901, 102, gold)
        rows = self.pages[self.page]
        vals = self.values
        spacing = min(42, 300 // len(rows))
        half = spacing // 2 - 1
        for i, (k, label, choices) in enumerate(rows):
            y = 128 + i * spacing
            hot = self.focus == i
            box(
                400,
                y - half,
                900,
                y + half,
                '#594324' if hot else ('#211d18' if i % 2 == 0 else '#191612'),
                bright if hot else '',
            )
            value = self.aspect_label() if k == 'aspect_ratio' else choices.get(vals[k], 'Custom')
            if k == 'rcas_strength':
                box(695, y + 13, 847, y + 15, '#756348')
                box(695, y + 13, 695 + 1.52 * int(vals[k]), y + 15, bright)
            if k == 'render_resolution':
                aspect = self.locked.get('aspect_ratio', ('', vals['aspect_ratio']))[1]
                value = resolution(vals[k], aspect) if aspect in graphics.ASPECT_RATIOS else choices[vals[k]]
                if vals[k] == '0.6':
                    value += '  Eco'
            if k in self.locked:
                value = self.locked[k][1] if k in ACCESS_OPTIONS else self.locked[k][1][:18]
                if k == 'aspect_ratio':
                    value = ASPECT_LABELS.get(value, value)
            text(413, y, label, 17, muted if k in self.locked else ivory)
            text(771, y, value, 15 if k == 'operation' else 17, bright, 'center')
            if k in self.locked:
                target(400, y - half, 900, y + half, lambda i=i: self.change(i, 1))
            elif len(choices) > 1:
                text(656, y, '‹', 25, bright, 'center')
                text(882, y, '›', 25, bright, 'center')
                target(400, y - half, 695, y + half, lambda i=i: self.change(i, -1))
                target(695, y - half, 900, y + half, lambda i=i: self.change(i, 1))
            else:
                target(400, y - half, 900, y + half, lambda i=i: self.change(i, 1))
        if self.tabs[self.page] == 'Steam':
            text(415, 310, 'Library artwork', 19, bright, family='Noto Serif', weight='bold')
            text(
                415,
                365,
                'Use the game files or choose a folder with hero.png, logo.png, cover.png, wide.png and icon.png. Missing images use game artwork.',
                16,
                muted,
                width=460,
            )
        elif self.tabs[self.page] == 'Access':
            language = self.access_overrides.get('text_language', vals['text_language'])
            if language in LANGUAGES:
                text(415, 298, language_hint(language), 16, ivory, width=455)
                if language in SLOTS:
                    text(415, 365, f'Language folder: {self.languages_dir}', 15, muted, width=455)
        elif self.tabs[self.page] == 'Saves':
            if vals['slot'] != '-':
                import save_library
                try:
                    details = save_library.describe(self.user, int(vals['slot']))
                except OSError:
                    details = 'Save file unavailable.'
                text(415, 326, details, 15, ivory, width=455)
            text(415, 372, 'Close the game before changing saves. Snapshot imports replace all saves.',
                 15, muted, width=455)
        elif self.page == 1 and len(rows) < 7:
            text(
                415, 392, 'FSR 1 applies when the render size is smaller than the window.', 15, muted, width=455
            )
        help_text = 'Settings apply when you press Play.'
        if self.focus >= 0:
            key = rows[self.focus][0]
            help_text = HINT.get(key, 'Close Steam before adding a new shortcut.')
            if key == 'aspect_ratio' and not self.locked.keys().isdisjoint(SAFE_ASPECT):
                help_text = '32:9 Safe requires unlocked aspect ratio, screen fit and display mode.'
            if key in ('feedback', 'test_pad'):
                help_text = 'Vibration applies to launcher navigation only. Test sends a short pulse even when off.'
            if key == 'safe':
                help_text = 'Safe launch uses temporary 720p settings at 30 FPS without mods or external patches.'
            if self.tabs[self.page] == 'Saves':
                help_text = 'Choose a slot and action, then select Run. Back cancels a pending confirmation.'
            if key in self.locked:
                help_text = f'Set by {self.locked[key][0]}. Remove this launch option to change it here.'
            if key in ACCESS_OPTIONS:
                raw = self.access_overrides.get(key, vals[key])
                if raw not in ACCESS_OPTIONS[key]:
                    source = self.locked[key][0] if key in self.locked else 'vw.ini'
                    help_text = f'Custom value from {source}: {raw}'
                elif key == 'text_language' and key not in self.locked:
                    help_text = 'Changes game text only. Voice and launcher language are unaffected.'
        box(403, 412, 897, 413, '#665239')
        text(413, 448, self.message or help_text, 15, bright if self.message else muted, width=476)
        box(0, 540, 960, 600, '#18130e')
        box(0, 540, 960, 542, gold)
        guide = (
            'LB / RB   Tabs      ↑ ↓   Select      ‹ ›   Change      A   Confirm      Menu   Play'
            if self.pad and self.pad.pads
            else 'Q / E   Tabs      ↑ ↓   Select      ‹ ›   Change      Enter   Confirm      P   Play'
        )
        text(33, 570, guide, 16, ivory)
        back = 'B' if self.pad and self.pad.pads else 'Esc'
        text(916, 570, back + ('   Back' if self.focus != -1 else '   Exit'), 17, bright, 'e')
        target(800, 540, 960, 600, lambda: self.key('Escape'))


def show(root, *args, ready=None, **kwargs):
    panel = Panel(root, *args, **kwargs)
    try:
        if ready:
            ready()
        panel.window.wait_window()
        return panel.result
    finally:
        if panel.poll_id is not None:
            root.after_cancel(panel.poll_id)
        if panel.pad:
            panel.pad.close()


if __name__ == '__main__':
    import tkinter as tk

    root = tk.Tk()
    root.withdraw()
    try:
        accepted = show(
            root,
            'Unicorn Overlord',
            os.environ['VW_GAME_DIR'],
            Path(os.environ['VW_DATA_DIR']),
            [sys.argv[1]],
            deck=True,
        )
    finally:
        root.destroy()
    sys.exit(0 if accepted else 2)
