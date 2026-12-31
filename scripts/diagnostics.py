# SPDX-License-Identifier: GPL-2.0-or-later
"""Explicit, local-only support export. Never walk the user's data/game directories."""
import ctypes
from datetime import datetime
import json
import os
from pathlib import Path
import platform
import re
import stat
import zipfile

LAUNCH_KEYS = ('VW_PATCHES', 'VW_PATCHES_ONLY', 'VW_RENDER_SCALE', 'VW_ASPECT_RATIO', 'VW_NEO_MODE',
               'VW_VBLANK_HZ', 'VW_HIGH_REFRESH', 'VW_VARIABLE_FPS', 'VW_DMEM_MB', 'VW_HANG_DUMP', 'VW_MODS_ENABLED',
               'VW_FSR1', 'VW_ANIME4K', 'VW_RCAS', 'VW_VSYNC', 'VW_FPS_LIMIT', 'VW_TEXT_LANGUAGE', 'VW_MONO_AUDIO',
               'VW_FAST_FORWARD_TOGGLE', 'VW_UNLOCK_TRUE_ZENOIRAN', 'VW_BATTLE_PREVIEW', 'VW_BATTLE_TIMER_FREEZE',
               'VW_SDR_DITHER', 'VW_SAFE_RUNTIME', 'VW_DECK', 'VW_RENDERER', 'VW_AUTO_NOHIZ', 'RADV_DEBUG',
               'VW_STICK_DEAD_ZONE', 'VW_SCREEN_FIT')
SETTING_KEYS = ('render_resolution', 'aspect_ratio', 'display_mode', 'vsync', 'fsr1', 'anime4k', 'rcas', 'rcas_strength',
                'sdr_dither', 'stick_dead_zone', 'right_stick_dead_zone', 'left_stick_curve', 'right_stick_curve',
                'trigger_threshold', 'map_mouse_speed', 'show_fps', 'overlay_fps', 'overlay_frametime', 'overlay_scale',
                'text_language', 'button_icons', 'renderer', 'mono_audio', 'fast_forward_toggle', 'fps_limit', 'screen_fit')


def system_info():
    cpu = platform.processor() or platform.machine()
    ram = None
    if os.name == 'nt':
        class Memory(ctypes.Structure):
            _fields_ = [('length', ctypes.c_ulong), ('load', ctypes.c_ulong),
                        *[(name, ctypes.c_ulonglong) for name in
                          ('total', 'available', 'page_total', 'page_available', 'virtual',
                           'virtual_available', 'extended')]]
        state = Memory()
        state.length = ctypes.sizeof(state)
        if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(state)):
            ram = state.total
    else:
        try:
            for line in Path('/proc/cpuinfo').read_text().splitlines():
                if line.startswith('model name'):
                    cpu = line.split(':', 1)[1].strip()
                    break
            ram = os.sysconf('SC_PHYS_PAGES') * os.sysconf('SC_PAGE_SIZE')
        except (OSError, ValueError, AttributeError):
            pass
    return {'os': platform.platform(), 'cpu': cpu, 'cpu_threads': os.cpu_count(),
            'ram_gib': round(ram / 2**30, 1) if ram else None}


def runtime_context(summary, env):
    """Resolve launch-time settings using only the selected run's allowlisted values."""
    def scalar(value):
        text = str(value)
        if len(text) > 128 or not re.fullmatch(r'[a-zA-Z0-9.,:+_ -]*', text):
            return '<redacted>'
        return text

    effective = {'fast_forward_toggle': '0', 'mono_audio': '0'}
    for section in ('settings', 'graphics'):
        effective.update({key: scalar(value) for key, value in summary.get(section, {}).items()
                          if key in SETTING_KEYS})
    derived = set(env.get('VW_DERIVED', '').split(','))
    overrides = {}
    for key, value in summary.get('launch_options', {}).items():
        if key not in LAUNCH_KEYS or key == 'VW_PATCHES' or value == '':
            continue
        name = 'render_resolution' if key == 'VW_RENDER_SCALE' else key.removeprefix('VW_').lower()
        effective[name] = scalar(value)
        if key not in derived:
            overrides[key] = effective[name]
    if summary.get('renderer'):
        effective['renderer'] = scalar(summary['renderer'])
    # Safe launch consumes VW_SAFE_MODE and keeps private rollback data in VW_SAFE_UNDO.
    safe = env.get('VW_SAFE_MODE') == '1' or 'VW_SAFE_UNDO' in env
    return {'mode': 'safe' if safe else 'normal', 'effective_settings': effective,
            'launch_overrides': overrides}


def write_summary(log, summary):
    if 'launch_options' in summary:
        summary = {**summary, 'runtime_context': runtime_context(summary, os.environ)}
    path = Path(log).with_suffix('.json')
    temp = path.with_suffix('.json.tmp')
    temp.write_text(json.dumps(summary, indent=2) + '\n', encoding='utf-8')
    temp.replace(path)


def redact(text, paths=()):
    # Known roots first (longest wins); then home-directory patterns from either platform.
    roots = {str(p) for p in (*paths, Path.home()) if p and len(str(p)) > 3}
    for root in sorted(roots, key=len, reverse=True):
        for form in {root, root.replace('\\', '/'), root.replace('/', '\\')}:
            text = re.sub(re.escape(form), '<local-path>', text, flags=re.IGNORECASE)
    text = re.sub(r'(?i)[a-z]:[\\/]Users[\\/][^\\/\s"\']+', '<home>', text)
    return re.sub(r'/(?:home|Users)/[^/\s"\']+', '<home>', text)


RUN_NAME = re.compile(r'run-[\w-]+\.log')


def _regular_file(path):
    try:
        info = path.lstat()
        return info if stat.S_ISREG(info.st_mode) else None
    except OSError:
        return None


def latest_run(data):
    """Keep export's timestamped filename order, ignoring links and invalid entries."""
    folder = Path(data) / 'logs'
    try:
        if stat.S_ISDIR(folder.lstat().st_mode):
            for log in sorted(folder.iterdir(), reverse=True):
                if RUN_NAME.fullmatch(log.name) and _regular_file(log):
                    return log
    except OSError:
        pass
    return None


def failure_log(data, log):
    """Read only this run and its previous segment. Keep the fault at the tail."""
    folder = Path(data) / 'logs'
    if (not log or log.parent != folder or not RUN_NAME.fullmatch(log.name)
            or not stat.S_ISDIR(folder.lstat().st_mode) or not _regular_file(log)):
        raise ValueError('No matching run log')
    segments = []
    for path in (log.with_suffix('.log.1'), log):
        info = _regular_file(path)
        if info:
            with path.open('rb') as stream:
                limit = 8 * 1024 * 1024
                stream.seek(max(0, info.st_size - limit))
                segments.append(stream.read(limit).decode('utf-8', errors='replace'))
    return '\n'.join(segments)


def run_summary(data):
    log = latest_run(data)
    info = _regular_file(log) if log else None
    if not info:
        return 'No run logs available'
    try:
        modified = datetime.fromtimestamp(info.st_mtime).strftime('%Y-%m-%d %H:%M')
    except (OSError, OverflowError, ValueError):
        modified = 'Unavailable'
    size = info.st_size
    label = f'{size} B'
    if size >= 1024:
        label = f'{size / 1024:.1f} KiB' if size < 2**20 else f'{size / 2**20:.1f} MiB'
    summary = 'Available' if _regular_file(log.with_suffix('.json')) else 'Unavailable'
    return f'Latest run: {modified}\nLog size: {label}\nSystem summary: {summary}'


def support_files(log, data, paths=()):
    """Only a selected run, its one rotation and its summary; reject symlink escapes."""
    folder = (Path(data) / 'logs').resolve()
    log = Path(log)
    if log.is_symlink() or log.resolve().parent != folder or not RUN_NAME.fullmatch(log.name):
        raise ValueError('Select a timestamped run log in the logs folder.')
    files = {}
    for source, name in ((log.with_suffix('.log.1'), 'previous.log'),
                         (log, 'run.log'), (log.with_suffix('.json'), 'system.json')):
        if source.is_symlink():
            raise ValueError('Symbolic links cannot be exported.')
        if source.is_file():
            with source.open('r', encoding='utf-8', errors='replace') as stream:
                # Generated logs are capped; also bound imported/legacy logs.
                content = stream.read(16 * 1024 * 1024)
                if stream.read(1):
                    content += '\n[Export truncated at 16 MiB]\n'
            files[name] = redact(content, (data, *paths))
    if 'run.log' not in files:
        raise FileNotFoundError(log)
    return files


def export_archive(destination, files):
    # files is exactly the redacted preview the user has just inspected.
    with zipfile.ZipFile(destination, 'w', zipfile.ZIP_DEFLATED) as archive:
        for name, content in files.items():
            if name not in ('run.log', 'previous.log', 'system.json'):
                raise ValueError('Unexpected support file')
            archive.writestr(name, content)


def export_local(data, files):
    """Save a fresh private ZIP without opening a system file picker."""
    from tempfile import NamedTemporaryFile

    folder = Path(data) / 'diagnostics'
    folder.mkdir(mode=0o700, exist_ok=True)
    if not stat.S_ISDIR(folder.lstat().st_mode):
        raise ValueError('Invalid diagnostics folder')
    with NamedTemporaryFile(dir=folder, prefix='vwport-', suffix='.zip', delete=False) as stream:
        path = Path(stream.name)
        try:
            export_archive(stream, files)
            stream.flush()
        except Exception:
            stream.close()
            path.unlink(missing_ok=True)
            raise
    return path
