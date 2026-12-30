# SPDX-License-Identifier: GPL-2.0-or-later
"""Opt-in Linux Tk/SDL smoke. Run with a new absolute results directory."""

import argparse
import ctypes as ct
import os
from pathlib import Path
import select
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def exercise(root, panel, shim, current, target, *, first=False, cancel=False):
    win = panel.window
    pad = panel.pad
    require(pad, 'Panel failed to initialize SDL')
    device = shim.attach_pad()
    require(device, 'SDL virtual attach failed')
    timer = None
    failures = []

    def failed(kind, error, traceback):
        failures.append(error.with_traceback(traceback))
        root.quit()

    root.report_callback_exception = failed

    def wait(label, ready, button=None):
        nonlocal timer
        deadline = time.monotonic() + 4

        def check():
            nonlocal timer
            timer = None
            if ready():
                if button is not None:
                    require(shim.set_button(button, False), 'Release failed')
                root.quit()
            elif time.monotonic() >= deadline:
                raise TimeoutError(f'{label}: page={panel.page} focus={panel.focus} '
                                   f'pads={list(pad.pads)} held={pad.last} message={panel.message}')
            else:
                timer = root.after(8, check)

        def begin():
            nonlocal timer
            timer = None
            if button is not None:
                require(focused(), 'Lost focus or virtual pad')
                require(shim.set_button(button, True), 'Press failed')
            check()

        timer = root.after(0, begin)
        root.mainloop()
        if failures:
            raise failures[0]
        print(label, flush=True)

    def focused():
        require(set(pad.pads) <= {device}, 'Unexpected controller')
        return (device in pad.pads and win.winfo_ismapped()
                and win.focus_displayof() is not None and not win.grab_current())

    def press(button, label, ready, closing=False):
        wait(label, ready, button)
        if not closing:
            wait('released', lambda: not pad.last and focused())
            require(ready(), f'Unexpected repeat after {label}')

    try:
        wait('mapped, focused and connected', focused)
        require(panel.page == 0 and panel.focus == -1, 'Unexpected opening selection')
        expected = ('0' if first else '1', current)
        require((panel.values['mono_audio'], panel.values['text_language']) == expected,
                f'Expected {expected} on open')
        for page in [1, 0, *range(1, panel.tabs.index('Access') + 1)]:
            press(9 if page == 0 else 10, panel.tabs[page], lambda page=page: panel.page == page)
            if first and panel.tabs[page] == 'Tools':
                press(12, 'Down Switch saves', lambda: panel.focus == 1)
                press(12, 'Down Diagnostics', lambda: panel.focus == 2 and 'Log size: 5 B' in panel.message)
                require('System summary: Available' in panel.message, 'Missing diagnostics summary')
                press(1, 'B leave Diagnostics', lambda: panel.focus == -1 and not panel.message)
                press(11, 'Up to update checks', lambda: panel.focus >= 0 and panel.pages[page][panel.focus][0] == 'check_updates')
                require(panel.values['check_updates'] == '1', 'Update checks should default on')
                press(13, 'Disable updates', lambda: panel.values['check_updates'] == '0')
                press(11, 'Up to translation export', lambda: panel.focus >= 0 and panel.pages[page][panel.focus][0] == 'export_text')
        if first:
            press(14, 'Right mono', lambda: panel.values['mono_audio'] == '1')
        press(12, 'Down language', lambda: panel.focus == 1)
        press(14, f'Right {target}', lambda: panel.values['text_language'] == target)
        if cancel:
            press(1, 'B back', lambda: panel.focus == -1)
            press(1, 'B cancel', lambda: not win.winfo_exists(), closing=True)
            require(panel.result is False, 'Cancel accepted')
            return
        press(6, 'Menu Play', lambda: not win.winfo_exists(), closing=True)
        require(panel.result is True, 'Play failed')
    finally:
        if timer is not None:
            root.after_cancel(timer)
        if panel.poll_id is not None:
            root.after_cancel(panel.poll_id)
        detached = shim.detach_pad()
        pad.close()
        require(detached, 'Virtual detach failed')


def review_smoke(root):
    """Drive the Tk review while a deliberately slow scan waits for the UI."""
    from threading import Event
    from types import SimpleNamespace
    from mod_manager import show_review

    root.deiconify()
    root.update()
    release = Event()
    rows = [f'Finding {i}' for i in range(25)]

    def scan(*, cancelled):
        require(release.wait(3), 'Review blocked the Tk event loop')
        return rows

    def wait(ready):
        end = time.monotonic() + 5
        while not ready():
            require(time.monotonic() < end, 'Review did not finish')
            root.update()
            time.sleep(.01)

    model = SimpleNamespace(check_order=scan)
    root.after(75, release.set)
    text = show_review(root, model)
    wait(lambda: text.get('1.0', 'end-1c') == '\n'.join(rows))
    require(text['state'] == 'disabled', 'Review should be read-only')
    text.winfo_toplevel().destroy()
    root.update()

    def inventory(name, *, cancelled):
        return [f'{name}: Menu.json']

    text = show_review(root, SimpleNamespace(inventory=inventory), inventory='Example')
    wait(lambda: text.get('1.0', 'end-1c') == 'Example: Menu.json')
    text.winfo_toplevel().destroy()
    root.update()

    def slow_scan(*, cancelled):
        while not cancelled():
            time.sleep(.01)
        release.set()
        return []

    release.clear()
    text = show_review(root, SimpleNamespace(check_order=slow_scan))
    dialog = text.winfo_toplevel()
    wait(dialog.winfo_ismapped)
    dialog.event_generate('<Escape>')
    wait(lambda: not dialog.winfo_exists())
    require(release.is_set() and not root.grab_current(), 'Cancel left the manager busy')

    def bad_scan(*, cancelled):
        raise ValueError('Test invalid manifest')

    text = show_review(root, SimpleNamespace(check_order=bad_scan))
    wait(lambda: 'Test invalid manifest' in text.get('1.0', 'end-1c'))
    text.winfo_toplevel().destroy()
    root.update()
    print('Responsive load order review, 25 findings, cancellation and error handling', flush=True)


def export_smoke(root, data, shim):
    import tkinter as tk
    import zipfile
    from tkinter import ttk
    from launch_panel import Pad
    from vw_launcher import export_diagnostics

    owner = Pad()
    require(shim.attach_pad(), 'Cannot attach diagnostics controller')
    folder = data / 'diagnostics'
    errors = []

    def scenario():
        window = next(w for w in root.winfo_children() if isinstance(w, tk.Toplevel))
        window.focus_force()
        tabs = next(w for w in window.winfo_children() if isinstance(w, ttk.Notebook))
        require(len(tabs.tabs()) == 2, 'Summary has no preview')
        log, summary = tabs.winfo_children()
        require(summary.get('1.0', 'end-1c') == '{}', 'Unexpected summary')
        log.insert('end', ' edited')
        yield 250
        for step, button in enumerate((10, 0, 1, 0, 0, 1)):
            require(len(list(folder.glob('*.zip'))) == int(step == 5), 'Unexpected ZIP count')
            if step == 2:
                require(tabs.index('current') == 1, 'Shoulder did not switch file')
            require(shim.set_button(button, True), 'Press failed')
            yield 120
            require(shim.set_button(button, False), 'Release failed')
            yield 120

    def drive():
        nonlocal timer
        try:
            timer = root.after(next(steps), drive)
        except StopIteration:
            errors.append(RuntimeError('B did not close diagnostics'))
        except Exception as exc:
            errors.append(exc)
        if errors:
            for window in root.winfo_children():
                if isinstance(window, tk.Toplevel):
                    window.destroy()

    try:
        steps = scenario()
        timer = root.after(150, drive)
        export_diagnostics(root, data, data / 'game')
        root.after_cancel(timer)
        if errors:
            raise errors[0]
        archives = list(folder.glob('*.zip'))
        require(len(archives) == 1, 'Expected exactly one confirmed local ZIP')
        with zipfile.ZipFile(archives[0]) as archive:
            require(archive.read('run.log') == b'smoke edited', 'Preview edits lost')
            require(archive.read('system.json') == b'{}', 'Missing system summary')
        print('Controller diagnostics review and local ZIP passed', flush=True)
    finally:
        shim.detach_pad()
        owner.close()


def worker():
    import tkinter as tk

    sys.path[:0] = [str(REPO / 'scripts'), str(REPO / 'launcher')]
    from launch_panel import Panel, show

    home = Path.home()
    shim = ct.CDLL(str(home / 'pad.so'))
    shim.attach_pad.restype = ct.c_uint32
    shim.set_button.argtypes = [ct.c_int, ct.c_bool]
    shim.set_button.restype = shim.detach_pad.restype = ct.c_bool
    data = home / 'data'
    logs = data / 'logs'
    logs.mkdir()
    (logs / 'run-1.log').write_bytes(b'smoke')
    (logs / 'run-1.json').write_text('{}')
    ini = data / 'vw.ini'
    ini.write_text('mono_audio=0\ntext_language=auto\nsmoke_keep=42\n')
    root = tk.Tk()
    root.withdraw()
    ready = []

    def acknowledge():
        windows = [w for w in root.winfo_children() if isinstance(w, tk.Toplevel)]
        require(len(windows) == 1, 'Startup acknowledged before panel creation')
        ready.append(True)
        root.after(100, windows[0].destroy)

    show(root, 'Update startup', home / 'game', data, [], ready=acknowledge)
    require(ready == [True], 'Expected a single launcher startup acknowledgement')
    review_smoke(root)
    export_smoke(root, data, shim)
    root.withdraw()

    languages = ('auto', 'japanese', 'traditional_chinese', 'simplified_chinese', 'korean',
                 'english', 'french', 'spanish', 'german', 'italian', 'auto')
    try:
        for i, target in enumerate(languages[1:]):
            panel = Panel(root, 'Smoke', home / 'game', data, [])
            exercise(root, panel, shim, languages[i], target, first=i == 0)
            saved = ini.read_bytes()
            values = dict(line.split('=', 1) for line in saved.decode().splitlines()
                          if '=' in line and not line.startswith('#'))
            require(dict(mono_audio='1', text_language=target, smoke_keep='42', check_updates='0').items()
                    <= values.items(), f'Expected {target}, got {values}')
        panel = Panel(root, 'Smoke', home / 'game', data, [])
        exercise(root, panel, shim, languages[-1], languages[1], cancel=True)
        require(ini.read_bytes() == saved, 'Cancel changed vw.ini')
    finally:
        root.destroy()


def smoke(results, home):
    runtime = home / 'runtime'
    for name in ('runtime', 'game', 'data', 'config', 'cache', 'share'):
        (home / name).mkdir(mode=0o700)
    env = dict(PATH='/usr/bin:/bin', HOME=str(home), XDG_RUNTIME_DIR=str(runtime),
               XDG_CONFIG_HOME=str(home / 'config'), XDG_CACHE_HOME=str(home / 'cache'),
               XDG_DATA_HOME=str(home / 'share'), LANG='C.UTF-8', LIBGL_ALWAYS_SOFTWARE='1')
    children = []
    deadline = time.monotonic() + 75

    def remaining():
        left = deadline - time.monotonic()
        if left <= 0:
            raise TimeoutError('Launcher smoke deadline')
        return left

    spawning = False
    pending = None

    def start(name, args, **kwargs):
        nonlocal spawning
        # Defer interruption until the new process group is registered.
        spawning = True
        with (results / name).open('wb') as log:
            proc = subprocess.Popen(args, env=env, cwd=home, start_new_session=True,
                                    stdin=subprocess.DEVNULL, stdout=log, stderr=log, **kwargs)
            children.append((name, proc))
        spawning = False
        if pending:
            raise SystemExit(128 + pending)
        return proc

    def check():
        for name, proc in children:
            require(proc.poll() is None, f'Process exited, see {results / name}')

    def stop(signum, frame):
        nonlocal pending
        if spawning:
            pending = signum
        else:
            raise SystemExit(128 + signum)

    for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
        signal.signal(sig, stop)
    try:
        for tool in ('cc', 'c++', 'pkg-config', 'bwrap', 'dbus-daemon', 'kwin_wayland', 'Xwayland'):
            require(shutil.which(tool, path=env['PATH']), f'Missing {tool}')
        pkg = start('pkg.log', ['pkg-config', '--cflags', '--libs', 'sdl3', 'x11'])
        require(pkg.wait(remaining()) == 0, 'Missing SDL3 or X11 development files')
        flags = shlex.split((results / 'pkg.log').read_text())
        cc = start('build.log', ['cc', '-shared', '-fPIC', '-o', 'pad.so',
                                 HERE / 'launcher_pad.c', *flags])
        require(cc.wait(remaining()) == 0, 'See build.log')
        cpp = start('disconnect-build.log', ['c++', '-std=c++23', '-I', REPO / 'gpu/platform',
                                             REPO / 'tests/test_x11_disconnect.cpp',
                                             '-o', 'disconnect', *flags])
        require(cpp.wait(remaining()) == 0, 'See disconnect-build.log')
        children.clear()
        address = f'unix:path={runtime}/bus'
        env['DBUS_SESSION_BUS_ADDRESS'] = address
        start('bus.log', ['dbus-daemon', '--session', '--nofork', '--address=' + address])
        while not (runtime / 'bus').is_socket():
            check()
            time.sleep(min(.02, remaining()))
        start('kwin.log', ['kwin_wayland', '--virtual', '--no-lockscreen', '--width', '1280',
                           '--height', '720', '--socket', 'smoke'])
        while not (runtime / 'smoke').is_socket():
            check()
            time.sleep(min(.02, remaining()))
        env['WAYLAND_DISPLAY'] = 'smoke'
        read, write = os.pipe()
        with os.fdopen(read, 'rb', buffering=0) as display:
            try:
                start('xwayland.log', ['Xwayland', '-displayfd', str(write), '-nolisten', 'tcp'],
                      pass_fds=(write,))
            finally:
                os.close(write)
            number = b''
            while not number.endswith(b'\n'):
                check()
                if select.select([display], [], [], min(.1, remaining()))[0]:
                    chunk = display.read(16)
                    require(chunk, 'No display, see xwayland.log')
                    number += chunk
            require(number[:-1].isdigit(), 'Invalid display number')
        env.update(DISPLAY=f':{int(number)}', SDL_JOYSTICK_HIDAPI='0')
        # Hide input, hidraw and USB nodes even across hotplug and rumble calls.
        sandbox = ['bwrap', '--die-with-parent', '--ro-bind', '/', '/', '--dev', '/dev',
                   '--unshare-pid', '--proc', '/proc', '--bind', home, home]
        failures = []

        def run(name, args):
            proc = start(name, sandbox + args)
            status = proc.wait(remaining())
            children.remove((name, proc))
            check()
            if status:
                failures.append(str(results / name))

        run('disconnect.log', ['--setenv', 'SDL_VIDEO_DRIVER', 'x11', home / 'disconnect'])
        run('panel.log', [sys.executable, '-IBu', '-c',
                          f'import sys; sys.path.insert(0, {str(HERE)!r}); '
                          'import launcher_smoke; launcher_smoke.worker()'])
        require(not failures, f'See {", ".join(failures)}')
        shutil.copyfile(home / 'data/vw.ini', results / 'vw.ini')
    finally:
        for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
            signal.signal(sig, signal.SIG_IGN)
        for sig in (signal.SIGTERM, signal.SIGKILL):
            for _, proc in reversed(children):
                try:
                    os.killpg(proc.pid, sig)
                except ProcessLookupError:
                    pass
            if children and sig == signal.SIGTERM:
                time.sleep(.4)
        for _, proc in children:
            proc.wait(timeout=2)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('results_directory', type=Path)
    results = parser.parse_args().results_directory
    if not results.is_absolute() or os.path.lexists(results):
        parser.error('provide a new absolute results directory')
    results.mkdir(mode=0o700, parents=True)
    with tempfile.TemporaryDirectory(dir='/tmp', prefix='uo-launcher-') as directory:
        smoke(results, Path(directory))
    print('PASS', results)
