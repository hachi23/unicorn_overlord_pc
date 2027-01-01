#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Startup graphics options of vw.ini (gpu/platform/vw_graphics.h) for run.py.

The in-game menu and the launcher write them; the probe reads them at every start, so "Apply
and restart" uses the new values. After a
restart the game confirms them (restart_unconfirmed=0) once it shows frames; when a launch
never did, the next start goes back to the last confirmed values. A launch started by "Apply and
restart" confirms the one before it: that one reached the game, its menu asked for the restart.
"""
import json
import os
import tempfile
from pathlib import Path

RESOLUTION_HEIGHTS = {
    'native': 1080,
    '720p': 720,
    '900p': 900,
    '1800p': 1800,
    '4K': 2160,
    '1440p': 1440,
    '0.6': 648,
}
RESOLUTIONS = tuple(RESOLUTION_HEIGHTS)
ASPECT_RATIOS = ('16:9', '21:9', '32:9', '16:10')
# native: the port's own renderer (bin/vwport); shadps4: the shadPS4 edition's game executable,
# packaged beside it in bin/shadps4/ (run.py picks the one to start).
RENDERERS = ('native', 'shadps4')
DEFAULTS = {'render_resolution': 'native', 'aspect_ratio': '16:9', 'renderer': 'native'}


def render_size(key, aspect):
    """Internal (width, height) matching src/probe.c unicorn_render_size()."""
    height = RESOLUTION_HEIGHTS[key]
    w, h = (64, 27) if aspect == '21:9' else map(int, aspect.split(':'))
    if w * 9 < h * 16:
        width = round(height * 16 / 9) & ~1
        return width, round(width * h / w) & ~1
    return round(height * w / h) & ~1, height & ~1


def is_deck(env):
    return env.get('VW_DECK', env.get('SteamDeck')) == '1'


def apply_launch_defaults(env):
    """The packaged launcher, --play and the local wrapper share Deck defaults."""
    if is_deck(env):
        env.setdefault('VW_DECK', '1')
        env.setdefault('VW_NATIVE_PREALLOC_UPLOAD', '1')
        env.setdefault('VW_WHOLE_TILES', '1')


def _replace(path, text):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as tmp:
        temp = Path(tmp.name)
    try:
        temp.write_text(text, encoding='utf-8')
        os.replace(temp, path)
    finally:
        temp.unlink(missing_ok=True)


def read_ini(path):
    values = {}
    try:
        lines = Path(path).read_text(encoding='utf-8').splitlines()
    except (OSError, UnicodeDecodeError):
        return values
    for line in lines:
        if '=' in line and not line.lstrip().startswith('#'):
            key, value = line.split('=', 1)
            values[key.strip()] = value.strip()
    return values


def write_keys(path, updates):
    """Rewrites `updates` in place and appends missing keys, keeping other lines. None removes a key."""
    path = Path(path)
    try:
        lines = path.read_text(encoding='utf-8').splitlines()
    except OSError:
        lines = ['# vw settings (in-game menu: Insert / R3+L2)']
    done, out = set(), []
    for line in lines:
        key = line.split('=', 1)[0].strip() if '=' in line and not line.lstrip().startswith('#') else None
        if key in updates:
            if updates[key] is not None:
                out.append(f'{key}={updates[key]}')
            done.add(key)
        else:
            out.append(line)
    out += [f'{k}={v}' for k, v in updates.items() if k not in done and v is not None]
    _replace(path, '\n'.join(out) + '\n')


def startup_options(ini):
    """The startup options, normalized; unknown values fall back to the defaults."""
    options = {key: ini.get(key, value) for key, value in DEFAULTS.items()}
    if 'deck_eco' in ini:
        # Old Deck builds stored the actual scale separately from a placeholder native value.
        if ini['deck_eco'] == '1':
            options['render_resolution'] = '0.6'
        elif options['render_resolution'] == 'native':
            options['render_resolution'] = '720p'
    if options['render_resolution'] not in RESOLUTIONS:
        options['render_resolution'] = 'native'
    if options['aspect_ratio'] not in ASPECT_RATIOS:
        options['aspect_ratio'] = '16:9'
    if options['renderer'] not in RENDERERS:
        options['renderer'] = 'native'
    return options


def _state(path):
    try:
        state = json.loads(Path(path).read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return {}
    if not isinstance(state, dict):
        return {}
    for key in ('last_good', 'attempt_options'):
        if not isinstance(state.get(key), dict):
            state.pop(key, None)
    return state


def panel_settings(config):
    """Preview recovery without changing any file when the player cancels."""
    ini = read_ini(config)
    state = _state(Path(config).parent / 'out' / 'graphics_state.json')
    if ini.get('restart_unconfirmed') == '1' and state.get('attempt') and state.get('last_good'):
        ini.pop('deck_eco', None)
        ini.update(startup_options(state['last_good']))
        return ini, True
    return ini, False


def save_launch(config, previous, changes):
    """Arm recovery before handing an explicit selection to the next process."""
    state_path = Path(config).parent / 'out' / 'graphics_state.json'
    ini, recovered = panel_settings(config)
    baseline = startup_options(ini if recovered else previous)
    selected = startup_options({**baseline, **changes})
    if recovered or baseline != selected:
        changes = {**changes, **selected, 'deck_eco': None,
                   'restart_unconfirmed': '1' if baseline != selected else '0'}
        _replace(state_path, json.dumps({'last_good': baseline, 'attempt': False}, indent=2))
    if changes:
        write_keys(config, changes)


def prepare(config, state_path, restarted=False, *, deck=False):
    """(options, reverted): the startup options of this launch, restoring the last confirmed
    ones when the previous launch after a restart never confirmed its own. restarted: this
    launch comes from the in-game "Apply and restart" (run.py --after)."""
    ini = read_ini(config)
    # Seed missing keys once. The probe and both menus then read the same vw.ini.
    updates = {}
    if deck:
        updates = {k: v for k, v in (('render_resolution', '720p'), ('aspect_ratio', '16:10')) if k not in ini}
    if 'deck_eco' in ini:
        updates.update(render_resolution=startup_options(ini)['render_resolution'], deck_eco=None)
    if updates:
        write_keys(config, updates)
        ini = read_ini(config)
    state = _state(state_path)
    options = startup_options(ini)
    reverted = False
    if ini.get('restart_unconfirmed') == '1':
        if restarted and state.get('attempt') and state.get('attempt_options'):
            # The previous attempt asked for this restart from its menu: it reached the game,
            # even when that was sooner than its own confirmation (or Apply overwrote it).
            state['last_good'] = state['attempt_options']
        if not restarted and state.get('attempt') and state.get('last_good'):
            options = startup_options(state['last_good'])
            write_keys(config, {**options, 'restart_unconfirmed': '0'})
            state = {'last_good': options, 'attempt': False}
            reverted = True
        else:
            state['attempt'] = True
            state['attempt_options'] = options
    else:
        state = {'last_good': options, 'attempt': False}
    _replace(state_path, json.dumps(state, indent=2))
    return options, reverted



def safe_launch(env, out):
    """Keep the player's settings and graphics rollback state out of a recovery run."""
    from mods import NATIVE_VALUES
    config = out / 'safe-mode.ini'
    _replace(config, 'renderer=native\nrender_resolution=720p\naspect_ratio=16:9\n'
             'display_mode=windowed\nvsync=0\nfps_limit=30\nanime4k=0\nfsr1=0\nrcas=0\n')
    env.pop('VW_SAFE_MODE', None)
    before = env.copy()
    for key in (*NATIVE_VALUES, 'VW_VARIABLE_FPS', 'VW_RESTART_COMMAND', 'VW_GAMEPLAY_FILES',
                'VW_RENDER_SCALE', 'VW_HIGH_REFRESH', 'VW_VBLANK_HZ', 'UO_ECO', 'VW_ASPECT_RATIO',
                'VW_FPS_LIMIT', 'VW_VSYNC', 'VW_ANIME4K', 'VW_FSR1', 'VW_RCAS', 'VW_FULLSCREEN', 'VW_SCREEN_FIT'):
        env.pop(key, None)
    env.update(VW_CONFIG=str(config), VW_RENDERER='native', VW_MODS_ENABLED='0',
               VW_PATCHES='', VW_PATCHES_ONLY='1', VW_PATCHES_DIR=str(out / 'safe-no-patches'),
               VW_PATCHES_CONFIG=str(out / 'safe-no-patches.json'))

    remember_safe_changes(env, before)


def remember_safe_changes(env, before):
    """Carry only changed launch options through the game's inherited environment."""
    undo = {k: before.get(k) for k in before.keys() | env.keys()
            if k.startswith(('VW_', 'UO_')) and k not in ('VW_SAFE_MODE', 'VW_SAFE_UNDO')
            and before.get(k) != env.get(k)}
    env['VW_SAFE_UNDO'] = json.dumps(undo)


def restore_safe_launch(env):
    raw = env.pop('VW_SAFE_UNDO', None)
    if raw is None:
        return
    env.pop('VW_SAFE_MODE', None)
    try:
        data = json.loads(raw)
    except ValueError:
        return
    if not isinstance(data, dict):
        return
    for key, value in data.items():
        if not key.startswith(('VW_', 'UO_')) or key in ('VW_SAFE_MODE', 'VW_SAFE_UNDO'):
            continue
        if value is None:
            env.pop(key, None)
        elif isinstance(value, str):
            env[key] = value
