# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the port on a private KWin Wayland display with disposable saves."""
from contextlib import ExitStack, suppress
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time


def _stop(process):
    # A launcher can exit before its children. Signal the group even then.
    try:
        with suppress(ProcessLookupError):
            os.killpg(process.pid, signal.SIGTERM)
        with suppress(subprocess.TimeoutExpired):
            process.wait(timeout=1)
    finally:
        with suppress(ProcessLookupError):
            os.killpg(process.pid, signal.SIGKILL)
        process.wait()


def _copy_saves(user, destination):
    destination.mkdir()
    if user is None:
        return
    saves = user / 'savedata'
    if user.is_symlink() or saves.is_symlink():
        raise ValueError(f'Linked save directory: {saves}')
    if not saves.is_dir():
        raise ValueError(f'Missing save directory: {saves}')

    def reject_links(directory, names):
        for name in names:
            path = Path(directory) / name
            if path.is_symlink():
                raise ValueError(f'Linked save entry: {path}')
        return []

    shutil.copytree(saves, destination / 'savedata', ignore=reject_links)


class Game:
    def __init__(self, game: Path, user: Path | None, artifacts: Path, timeout: float):
        self.game = game.resolve()
        self.user = user
        self.artifacts = artifacts.resolve()
        self.timeout = timeout

    def remaining(self) -> float:
        left = self.deadline - time.monotonic()
        if left <= 0:
            raise TimeoutError(f'Gameplay deadline reached. See {self.artifacts}')
        return left

    def __enter__(self):
        self.deadline = time.monotonic() + self.timeout
        self.artifacts.mkdir(parents=True)
        with ExitStack() as stack:
            root = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix='uo-')))
            runtime = root / 'runtime'
            runtime.mkdir(mode=0o700)
            data = root / 'data'
            data.mkdir()
            user = data / 'user'
            _copy_saves(self.user, user)
            (data / 'vw.ini').write_text(
                'display_mode=windowed\nrender_resolution=720p\nvsync=0\nfps_limit=30\n')
            self.pad = root / 'pad'
            self.pad.touch()
            self.trigger = root / 'trigger'
            self.dumps = root / 'dumps'
            self.dumps.mkdir()
            base = dict(PATH='/usr/bin:/bin', HOME=str(root), XDG_RUNTIME_DIR=str(runtime))

            def launch(command, env, log):
                self.remaining()
                with (self.artifacts / log).open('xb') as output:
                    process = subprocess.Popen(
                        command, env=env, stdin=subprocess.DEVNULL, stdout=output,
                        stderr=subprocess.STDOUT, start_new_session=True)
                    stack.callback(_stop, process)
                return process

            display = 'uo-display'
            self.kwin = launch([
                'dbus-run-session', '--', 'kwin_wayland', '--virtual', '--no-lockscreen',
                '--width', '1280', '--height', '720', '--socket', display,
            ], base, 'kwin.log')
            while not (runtime / display).is_socket():
                self._check_kwin()
                time.sleep(min(.02, self.remaining()))
            self._check_kwin()
            env = dict(base, WAYLAND_DISPLAY=display, SDL_VIDEO_DRIVER='wayland',
                       SDL_AUDIO_DRIVER='dummy', VW_AUDIO='none', VW_FRAME_STATS='1',
                       VW_DATA_DIR=str(data), VW_GAME_DIR=str(self.game), VW_USER_DIR=str(user),
                       VW_PAD_FILE=str(self.pad), VW_FRAME_DUMP_TRIGGER=str(self.trigger),
                       VW_DUMP_DIR=str(self.dumps), VW_MODS_ENABLED='0', VW_UPDATES='0')
            script = Path(__file__).resolve().parents[2] / 'run.py'
            self.process = launch([sys.executable, str(script)], env, 'game.log')
            self.cleanup = stack.pop_all()
        return self

    def __exit__(self, *exc):
        self.cleanup.close()

    def _check_kwin(self):
        if self.kwin.poll() is not None:
            raise RuntimeError(f'KWin exited. See {self.artifacts / "kwin.log"}')

    def log(self) -> str:
        return (self.artifacts / 'game.log').read_text(encoding='utf-8', errors='replace')

    def _set_pad(self, buttons):
        temp = self.pad.with_suffix('.tmp')
        temp.write_text(buttons)
        temp.replace(self.pad)

    def press(self, buttons: str, seconds: float = .15):
        self.remaining()
        try:
            self._set_pad(buttons)
            time.sleep(min(seconds, self.remaining()))
        finally:
            self._set_pad('')
        self.remaining()

    def frame(self, timeout: float | None = None):
        """Wait up to timeout seconds, bounded by the gameplay deadline."""
        deadline = self.deadline
        if timeout is not None:
            deadline = min(deadline, time.monotonic() + timeout)

        def remaining():
            left = deadline - time.monotonic()
            if left <= 0:
                raise TimeoutError(f'Timed out waiting for frame. See {self.artifacts}')
            return left

        from PIL import Image

        remaining()
        previous = set(self.dumps.glob('output_*.raw'))
        remaining()
        self.trigger.touch()
        while True:
            remaining()
            for path in self.dumps.glob('output_*.raw'):
                if path in previous:
                    continue
                match = re.fullmatch(r'output_\d{3,}_([1-9]\d*)x([1-9]\d*)\.raw', path.name)
                if match:
                    width, height = map(int, match.groups())
                    if path.stat().st_size == width * height * 4:
                        remaining()
                        pixels = path.read_bytes()
                        path.unlink()
                        remaining()
                        image = Image.frombytes('RGB', (width, height), pixels, 'raw', 'BGRX')
                        remaining()
                        return image
            remaining()
            if self.process.poll() is not None:
                raise RuntimeError(f'Game exited before frame. See {self.artifacts / "game.log"}')
            self._check_kwin()
            time.sleep(min(.02, remaining()))

    def wait_exit(self):
        try:
            code = self.process.wait(timeout=self.remaining())
        except subprocess.TimeoutExpired as error:
            raise TimeoutError('Timed out waiting for game exit') from error
        if code != 0 or 'Window closed by user' not in self.log():
            raise RuntimeError(f'Unclean game exit ({code}). See {self.artifacts / "game.log"}')
