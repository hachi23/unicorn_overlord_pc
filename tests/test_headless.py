# SPDX-License-Identifier: GPL-2.0-or-later
from contextlib import ExitStack
import importlib.util
import os
import signal
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

from scripts.graphics_options import ASPECT_RATIOS
from tools.native import headless


@unittest.skipUnless(sys.platform == 'linux', 'Linux process groups and Wayland')
class HeadlessTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.artifacts = self.root / 'logs'
        self.user = self.root / 'user'
        (self.user / 'savedata').mkdir(parents=True)
        (self.user / 'savedata/slot').write_text('original')
        (self.user / 'private').touch()
        self.children = []
        self.program = 'import time; time.sleep(30)'
        popen = subprocess.Popen

        def launch(command, **kwargs):
            env = kwargs['env']
            self.assertNotIn('DISPLAY', env)
            self.assertNotIn('VK_ICD_FILENAMES', env)
            if command[0] == 'dbus-run-session':
                self.assertIn('kwin_wayland', command)
                self.display_width = int(command[command.index('--width') + 1])
                program = """import os, time
from pathlib import Path
(Path(os.environ["XDG_RUNTIME_DIR"]) / "uo-display").touch()
time.sleep(30)"""
            else:
                self.assertEqual(command[0], 'bwrap')
                self.assertIn('--dev', command)
                self.assertNotIn('/dev/input', command)
                self.assertEqual(Path(env['VW_PROBE']), Path(__file__).resolve().parents[1] / 'out/vwport')
                command = command[command.index(sys.executable):]
                self.assertEqual(command[0], sys.executable)
                self.assertEqual(Path(command[1]), Path(__file__).resolve().parents[1] / 'run.py')
                self.env = env
                if self.program is None:
                    raise OSError("launch failed")
                program = self.program
            child = popen([sys.executable, '-uc', program], **kwargs)
            self.children.append(child)
            return child

        stack = ExitStack()
        self.addCleanup(stack.close)
        stack.enter_context(patch.dict(os.environ, DISPLAY=':1', VK_ICD_FILENAMES='fake'))
        # Sandboxed test hosts may prohibit binding Unix sockets.
        stack.enter_context(patch.object(Path, 'is_socket', Path.is_file))
        stack.enter_context(patch('subprocess.Popen', side_effect=launch))

    def test_frame_limit_config(self):
        for options, limit in [({}, 30), ({'measure': True}, 0)]:
            with self.subTest(options=options), headless.Game(
                    self.root, self.user, self.artifacts / str(limit), 3, **options):
                config = Path(self.env['VW_DATA_DIR']) / 'vw.ini'
                self.assertIn(f'fps_limit={limit}', config.read_text().splitlines())

    def runner(self, timeout=3):
        return headless.Game(self.root, self.user, self.artifacts, timeout)

    @unittest.skipUnless(importlib.util.find_spec('PIL'), 'Frame decoding requires Pillow')
    def test_isolated_run_and_presented_frames(self):
        self.program = """import os, time
from pathlib import Path
dump = Path(os.environ['VW_DUMP_DIR'])
trigger = Path(os.environ['VW_FRAME_DUMP_TRIGGER'])
pad = Path(os.environ['VW_PAD_FILE'])
(dump / 'output_000_1x1.raw').write_bytes(bytes(4))
print('ready')
for i in (1, 2):
    while not trigger.exists():
        if pad.exists() and pad.read_text().strip() == 'l2 r3':
            print('combo')
        time.sleep(.005)
    trigger.unlink()
    (dump / 'guest_001_1x1.raw').write_bytes(bytes(4))
    with (dump / f'output_{i:03}_1x1.raw').open('wb') as f:
        f.write(bytes([i, 2]))
        f.flush()
        time.sleep(.05)
        f.write(bytes([3, 0]))
print('Window closed by user')"""
        with self.runner() as g:
            env = self.env
            user = Path(env['VW_USER_DIR'])
            self.assertEqual(list(user.iterdir()), [user / 'savedata'])
            slot = user / 'savedata/slot'
            self.assertEqual(slot.read_text(), 'original')
            slot.write_text('changed')
            self.assertEqual(env['WAYLAND_DISPLAY'], 'uo-display')
            self.assertEqual(env['SDL_VIDEO_DRIVER'], 'wayland')
            while 'ready' not in g.log():
                time.sleep(min(.01, g.remaining()))
            g.press('l2 r3')
            self.assertFalse(Path(env['VW_PAD_FILE']).read_text().strip())
            for i in (1, 2):
                image = g.frame()
                self.assertFalse((g.dumps / f'output_{i:03}_1x1.raw').exists())
                self.assertEqual(image.mode, 'RGB')
                self.assertEqual(image.getpixel((0, 0)), (3, 2, i))
            g.wait_exit()
        self.assertFalse(user.exists())
        self.assertEqual((self.user / 'savedata/slot').read_text(), 'original')
        self.assertIn('combo', (self.artifacts / 'game.log').read_text())
        self.assertTrue((self.artifacts / 'kwin.log').exists())
        self.assertTrue(all(p.poll() is not None for p in self.children))

    def test_aspect_ratios(self):
        for aspect in ASPECT_RATIOS:
            options = {} if aspect == '16:9' else dict(aspect=aspect)
            with self.subTest(aspect=aspect), headless.Game(
                    self.root, None, self.root / aspect, 3, 'native', **options):
                lines = (Path(self.env['VW_DATA_DIR']) / 'vw.ini').read_text().splitlines()
                self.assertIn(f'aspect_ratio={aspect}', lines)
                self.assertEqual(self.display_width, {'21:9': 1706, '32:9': 2560}.get(aspect, 1280))
                self.assertIn('render_resolution=native', lines)
        with self.assertRaises(ValueError):
            headless.Game(self.root, None, self.artifacts, 3, aspect='4:3')

    def test_render_resolutions(self):
        self.assertEqual(headless.RESOLUTIONS, {
            '720p': (1280, 720), 'native': (1920, 1080), '1440p': (2560, 1440)})
        for resolution in headless.RESOLUTIONS:
            options = {} if resolution == '720p' else dict(resolution=resolution)
            with self.subTest(resolution=resolution), headless.Game(
                    self.root, None, self.root / resolution, 3, **options):
                ini = Path(self.env['VW_DATA_DIR']) / 'vw.ini'
                self.assertIn(f'render_resolution={resolution}', ini.read_text().splitlines())
        with self.assertRaises(ValueError):
            headless.Game(self.root, None, self.artifacts, 3, resolution='1080p')

    @unittest.skipUnless(importlib.util.find_spec('PIL'), 'Frame decoding requires Pillow')
    def test_native_frames_ignore_stale_and_incomplete_pngs(self):
        self.program = """import os, time
from pathlib import Path
from PIL import Image
dump = Path(os.environ['VW_NATIVE_DUMP_DIR'])
trigger = Path(os.environ['VW_NATIVE_SHOT_TRIGGER'])
stale = dump / 'native_shot_000000_ab.png'
Image.new('RGBA', (3, 2)).save(stale)
print('ready')
for i in (1, 2):
    while not trigger.exists():
        time.sleep(.005)
    trigger.unlink()
    path = dump / f'native_shot_{i:06}_ab.png'
    path.write_bytes(stale.read_bytes()[:-4])
    time.sleep(.08)
    corrupt = bytearray(stale.read_bytes())
    corrupt[-13] ^= 1  # Break the IDAT checksum while preserving IEND.
    path.write_bytes(corrupt)
    time.sleep(.08)
    Image.new('RGBA', (3, 2), (i, 5, 6, 0)).save(path)
print('Window closed by user')"""
        with self.runner() as g:
            while 'ready' not in g.log():
                time.sleep(min(.01, g.remaining()))
            for i in (1, 2):
                image = g.native_frame(timeout=1)
                self.assertEqual((image.mode, image.size), ('RGB', (3, 2)))
                self.assertEqual(image.tobytes(), bytes([i, 5, 6]) * 6)
            g.wait_exit()

    @unittest.skipUnless(importlib.util.find_spec('PIL'), 'Frame decoding requires Pillow')
    def test_native_frame_deadlines(self):
        from PIL import Image

        with self.runner() as g:
            with self.assertRaisesRegex(TimeoutError, 'frame'):
                g.native_frame(timeout=.03)
            self.assertGreater(g.remaining(), 1)
            path = Path(self.env['VW_NATIVE_DUMP_DIR']) / 'native_shot_000001_ab.png'
            def capture(trigger):
                trigger.unlink(missing_ok=True)
                Image.new('RGB', (2, 2)).save(path)

            convert = Image.Image.convert
            def slow_convert(image, *args, **kwargs):
                time.sleep(.08)
                return convert(image, *args, **kwargs)

            with patch.object(Path, 'touch', capture), patch.object(
                    Image.Image, 'convert', slow_convert), self.assertRaises(TimeoutError):
                g.native_frame(timeout=.05)

    def test_exit_requires_marker_and_success(self):
        for code, message in [(0, 'quit'), (1, 'Window closed by user')]:
            with self.subTest(code=code):
                self.artifacts = self.root / str(code)
                self.program = f'print({message!r}); exit({code})'
                with self.runner() as g:
                    with self.assertRaises(RuntimeError):
                        g.wait_exit()

    def test_deadline_releases_pad_and_cleans_up(self):
        with self.assertRaises(TimeoutError):
            with self.runner(.5) as g:
                try:
                    g.press('cross', seconds=10)
                finally:
                    self.assertFalse(Path(self.env['VW_PAD_FILE']).read_text().strip())
                    with self.assertRaises(TimeoutError):
                        g.remaining()
        self.assertEqual(len(self.children), 2)
        self.assertTrue(all(p.poll() is not None for p in self.children))

    def test_rejects_linked_save_before_launch(self):
        (self.user / 'savedata/link').symlink_to(self.user / 'private')
        with self.assertRaises(ValueError):
            with self.runner():
                self.fail()
        self.assertFalse(self.children)

    def test_failed_game_launch_stops_compositor_and_removes_data(self):
        self.program = None
        with self.assertRaisesRegex(OSError, 'launch failed'):
            with headless.Game(self.root, None, self.artifacts, 3):
                self.fail()
        self.assertEqual(len(self.children), 1)
        self.assertIsNotNone(self.children[0].poll())
        self.assertFalse(Path(self.env['HOME']).exists())
        self.assertTrue((self.artifacts / 'kwin.log').exists())

    def test_missing_savedata(self):
        with self.assertRaisesRegex(ValueError, 'savedata'):
            with headless.Game(self.root, self.root, self.artifacts, 3):
                self.fail()
        self.assertFalse(self.children)

    def test_fast_forward_released_on_failed_checkpoint(self):
        with self.runner() as game:
            with self.assertRaises(TimeoutError), game.hold('r2'):
                self.assertEqual(game.pad.read_text(), 'r2')
                raise TimeoutError('no victory')
            self.assertEqual(game.pad.read_text(), '')

    def test_atomic_press_and_interrupted_release(self):
        with self.runner() as g, g.pad.open() as before:
            def interrupt(seconds):
                self.pressed = g.pad.open()
                self.addCleanup(self.pressed.close)
                raise KeyboardInterrupt

            with patch('time.sleep', interrupt), self.assertRaises(KeyboardInterrupt):
                g.press('cross')
            self.assertEqual(before.read(), '')
            self.assertEqual(self.pressed.read(), 'cross')
            self.assertEqual(g.pad.read_text(), '')

    @unittest.skipUnless(importlib.util.find_spec('PIL'), 'Frame decoding requires Pillow')
    def test_frame_timeout_with_live_game(self):
        with self.runner() as g:
            with self.assertRaisesRegex(TimeoutError, 'frame'):
                g.frame(timeout=.03)
            self.assertIsNone(g.process.poll())
            self.assertGreater(g.remaining(), 1)

    @unittest.skipUnless(importlib.util.find_spec('PIL'), 'Frame decoding requires Pillow')
    def test_frame_read_crosses_deadline(self):
        with self.runner() as g:
            path = g.dumps / 'output_001_1x1.raw'
            def read():
                time.sleep(.06)
                return bytes(4)

            with patch.object(Path, 'touch', lambda _: path.write_bytes(bytes(4))), \
                    patch.object(Path, 'read_bytes', side_effect=read), \
                    self.assertRaisesRegex(TimeoutError, 'frame'):
                g.frame(timeout=.04)
            self.assertFalse(path.exists())

    def test_interrupt_after_launcher_exit_stops_child(self):
        self.program = """import os, signal, time
if os.fork() == 0:
    signal.signal(signal.SIGTERM, signal.SIG_IGN)
    print(os.getpid())
    time.sleep(30)"""
        with self.assertRaises(KeyboardInterrupt):
            with self.runner() as g:
                g.process.wait(timeout=g.remaining())
                while not g.log().strip():
                    time.sleep(min(.01, g.remaining()))
                stat = Path(f'/proc/{int(g.log())}/stat')
                raise KeyboardInterrupt
        self.assertFalse(g.pad.parent.exists())
        self.assertIsNotNone(g.kwin.poll())
        end = time.monotonic() + 1
        while stat.exists():
            try:
                if stat.read_text().split()[2] == 'Z':
                    break
            except FileNotFoundError:
                break
            self.assertLess(time.monotonic(), end)
            time.sleep(.01)

    def test_interrupted_stop_still_kills_group_and_reaps_launcher(self):
        with self.runner() as g:
            with patch.object(g.process, 'wait', side_effect=[KeyboardInterrupt, 0]) as wait, \
                    patch('os.killpg') as kill, self.assertRaises(KeyboardInterrupt):
                headless._stop(g.process)
            kill.assert_called_with(g.process.pid, signal.SIGKILL)
            self.assertEqual(wait.call_count, 2)

    def test_diagnostic_modes(self):
        with headless.Game(self.root, None, self.root / 'pan', 3, blur='original'):
            self.assertEqual(self.env['VW_NATIVE_FAST_BLUR'], '0')
            self.assertNotIn('VW_NATIVE_TIMINGS', self.env)
        with headless.Game(self.root, None, self.root / 'safe', 3, aspect='21:9', safe_wide=True):
            self.assertEqual(self.display_width, 2560)
            config = (Path(self.env['VW_DATA_DIR']) / 'vw.ini').read_text().splitlines()
            for line in ('display_mode=borderless', 'aspect_ratio=21:9', 'screen_fit=fit'):
                self.assertIn(line, config)
        with self.assertRaises(ValueError):
            headless.Game(self.root, None, self.root, 3, safe_wide=True)

    def test_audio_check_requires_config_and_no_dumps(self):
        with headless.Game(self.root, None, self.artifacts, 3, audio_check=True):
            self.assertEqual(self.env['SDL_AUDIO_DRIVER'], 'dummy')
            self.assertEqual(self.env['VW_AUDIO'], 'dummy-stereo')
            self.assertEqual(self.env['VW_AUDIO_STATS'], '1')
            self.assertNotIn('VW_MONO_AUDIO', self.env)
            self.assertNotIn('VW_AUDIO_DUMP', self.env)
            self.assertIn('mono_audio=1', (Path(self.env['VW_DATA_DIR']) / 'vw.ini').read_text())
