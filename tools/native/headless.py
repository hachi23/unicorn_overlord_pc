# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the port on a private KWin Wayland display with disposable saves."""
from contextlib import ExitStack, contextmanager, suppress
from io import BytesIO
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

from scripts.graphics_options import ASPECT_RATIOS, render_size


RESOLUTIONS = {
    '720p': (1280, 720),
    'native': (1920, 1080),
    '1440p': (2560, 1440),
}


def _stop(process, grace=1):
    # A launcher can exit before its children. Signal the group even then.
    try:
        with suppress(ProcessLookupError):
            os.killpg(process.pid, signal.SIGTERM)
        with suppress(subprocess.TimeoutExpired):
            process.wait(timeout=grace)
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
    def __init__(self, game: Path, user: Path | None, artifacts: Path, timeout: float,
                 resolution: str = '720p', aspect: str = '16:9', measure: bool = False,
                 combat_profile: bool = False, safe_wide: bool = False, blur: str | None = None,
                 audio_check: bool = False, imports_only: bool = False):
        if resolution not in RESOLUTIONS:
            raise ValueError(f'Unknown render resolution: {resolution}')
        if aspect not in ASPECT_RATIOS:
            raise ValueError(f'Unknown aspect ratio: {aspect}')
        if safe_wide and aspect != '21:9':
            raise ValueError('32:9 Safe requires 21:9 rendering')
        if blur not in (None, 'original', 'fast'):
            raise ValueError('Unknown blur mode')
        self.safe_wide = safe_wide
        self.audio_check = audio_check
        self.imports_only = imports_only
        self.blur = blur
        self.aspect = aspect
        self.resolution = resolution
        self.game = game.resolve()
        self.user = user
        self.artifacts = artifacts.resolve()
        self.timeout = timeout
        self.combat_profile = combat_profile
        self.fps_limit = 0 if measure or combat_profile else 30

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
            mode = 'borderless' if self.safe_wide else 'windowed'
            (data / 'vw.ini').write_text(
                f'display_mode={mode}\nscreen_fit=fit\nrender_resolution={self.resolution}\n'
                f'aspect_ratio={self.aspect}\nmono_audio={int(self.audio_check)}\nvsync=0\nfps_limit={self.fps_limit}\n')
            self.pad = root / 'pad'
            self.pad.touch()
            self.trigger = root / 'trigger'
            self.native_trigger = root / 'native-trigger'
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
            width, _ = render_size('720p', '32:9' if self.safe_wide else self.aspect)
            self.kwin = launch([
                'dbus-run-session', '--', 'kwin_wayland', '--virtual', '--no-lockscreen',
                '--width', str(width), '--height', '720', '--socket', display,
            ], base, 'kwin.log')
            while not (runtime / display).is_socket():
                self._check_kwin()
                time.sleep(min(.02, self.remaining()))
            self._check_kwin()
            env = dict(base, WAYLAND_DISPLAY=display, SDL_VIDEO_DRIVER='wayland',
                       SDL_AUDIO_DRIVER='dummy', VW_AUDIO='none', VW_FRAME_STATS='1',
                       VW_DATA_DIR=str(data), VW_GAME_DIR=str(self.game), VW_USER_DIR=str(user),
                       VW_PAD_FILE=str(self.pad), VW_FRAME_DUMP_TRIGGER=str(self.trigger),
                       VW_NATIVE_SHOT_TRIGGER=str(self.native_trigger),
                       VW_NATIVE_DUMP_DIR=str(self.dumps), VW_DUMP_DIR=str(self.dumps),
                       VW_MODS_ENABLED='0', VW_UPDATES='0')
            if self.audio_check:
                env.update(VW_AUDIO='dummy-stereo', VW_AUDIO_STATS='1')
            if self.blur:
                env['VW_NATIVE_FAST_BLUR'] = '1' if self.blur == 'fast' else '0'
            if self.combat_profile:
                env['VW_NATIVE_TIMINGS'] = '1'
            script = Path(__file__).resolve().parents[2] / 'run.py'
            env['VW_PROBE'] = str(script.parent / 'out/vwport')
            # A private display alone does not prevent input or rumble on host devices.
            command = ['bwrap', '--die-with-parent', '--ro-bind', '/', '/', '--dev', '/dev',
                       '--dev-bind', '/dev/dri', '/dev/dri', '--unshare-pid', '--proc', '/proc',
                       '--bind', str(root), str(root), sys.executable, str(script)]
            if self.imports_only:
                command.append('--check-imports')
            self.process = launch(command, env, 'game.log')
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

    @contextmanager
    def hold(self, buttons: str):
        self.remaining()
        try:
            self._set_pad(buttons)
            yield
        finally:
            self._set_pad('')
        self.remaining()

    def press(self, buttons: str, seconds: float = .15):
        with self.hold(buttons):
            time.sleep(min(seconds, self.remaining()))

    def _frame_timer(self, timeout):
        deadline = self.deadline
        if timeout is not None:
            deadline = min(deadline, time.monotonic() + timeout)

        def remaining():
            left = deadline - time.monotonic()
            if left <= 0:
                raise TimeoutError(f'Timed out waiting for frame. See {self.artifacts}')
            return left

        return remaining

    def _wait_for_frame(self, remaining):
        remaining()
        if self.process.poll() is not None:
            raise RuntimeError(f'Game exited before frame. See {self.artifacts / "game.log"}')
        self._check_kwin()
        time.sleep(min(.02, remaining()))

    def native_frame(self, timeout: float | None = None):
        """Capture the full native display within both frame and gameplay deadlines."""
        remaining = self._frame_timer(timeout)
        from PIL import Image

        pattern = 'native_shot_*.png'
        remaining()
        previous = set(self.dumps.glob(pattern))
        remaining()
        self.native_trigger.touch()
        while True:
            remaining()
            if not self.native_trigger.exists():
                for path in self.dumps.glob(pattern):
                    remaining()
                    if path in previous:
                        continue
                    try:
                        data = path.read_bytes()
                        remaining()
                        # Pillow can load all pixels before the final IEND CRC arrives.
                        if not data.endswith(bytes.fromhex('00000000 49454e44 ae426082')):
                            continue
                        with Image.open(BytesIO(data), formats=['PNG']) as png:
                            png.verify()
                        remaining()
                        with Image.open(BytesIO(data), formats=['PNG']) as png:
                            image = png.convert('RGB')
                    except TimeoutError:
                        raise
                    except (OSError, SyntaxError, ValueError):
                        continue
                    path.unlink()
                    remaining()
                    return image
            self._wait_for_frame(remaining)

    def frame(self, timeout: float | None = None):
        """Wait up to timeout seconds, bounded by the gameplay deadline."""
        remaining = self._frame_timer(timeout)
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
            self._wait_for_frame(remaining)

    def wait_exit(self):
        try:
            code = self.process.wait(timeout=self.remaining())
        except subprocess.TimeoutExpired as error:
            raise TimeoutError('Timed out waiting for game exit') from error
        if code != 0 or 'Window closed by user' not in self.log():
            raise RuntimeError(f'Unclean game exit ({code}). See {self.artifacts / "game.log"}')
