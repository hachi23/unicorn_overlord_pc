# SPDX-License-Identifier: GPL-2.0-or-later
import json
import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from paths import ROOT

if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.native import pan_analysis as pan

np = pan.np


@unittest.skipIf(np is None, 'requires NumPy')
class PanAnalysis(unittest.TestCase):
    def setUp(self):
        self.a = np.random.default_rng(42).integers(0, 128, (720, 1280), dtype='uint8')

    @unittest.skipUnless(importlib.util.find_spec("PIL"), "requires Pillow")
    def test_cli(self):
        from PIL import Image

        motion = np.roll(self.a, (-12, -192), (0, 1))
        with tempfile.TemporaryDirectory() as tmp:
            dirs = [Path(tmp) / name for name in ('a', 'b')]
            for i, directory in enumerate(dirs):
                directory.mkdir()
                Image.fromarray(self.a).save(directory / 'base.png')
                frame = np.roll(motion, (3*i, 10*i), (0, 1)) * (1+i)
                Image.fromarray(frame).save(directory / 'motion.png')
            data = json.loads(subprocess.check_output(
                [sys.executable, '-m', 'tools.native.pan_analysis', *dirs], cwd=ROOT))
            for directory in dirs:
                Image.fromarray(self.a).save(directory / 'motion.png')
            stationary = pan.analyze(*dirs)
            self.assertFalse(stationary['comparable'])
            self.assertIsNone(stationary['moving']['median_ratio_b_over_a'])
        self.assertTrue(data['comparable'])
        self.assertEqual(data['stationary']['accepted'], 3)
        self.assertEqual(data['moving']['median_ratio_b_over_a'], 2)
        for key, dx, dy in [('moving', 10, 3), ('pan_a', -192, -12), ('pan_b', -182, -9)]:
            self.assertEqual((data[key]['dx'], data[key]['dy']), (dx, dy))
        self.assertTrue(data['pan_a']['confirmed'])

    def test_outlier_and_search_limit(self):
        b = np.roll(self.a, 50, axis=1)
        x, y = pan.MOTION[-1]
        pan.patch(b, x + 50, y)[:] = 0
        pan.patch(b, x + 50, y + 8)[:] = pan.patch(self.a, x, y)
        result = pan.compare(self.a, b, 'moving')
        self.assertEqual(result['accepted'], 2)
        self.assertEqual(result['patches'][-1]['reason'], 'inconsistent')
        self.assertEqual(pan.compare(self.a, b, 'stationary')['accepted'], 0)

    def test_repeated_and_flat(self):
        for width in (1, 10):
            a = np.tile(self.a[:1, :width], (720, 1280 // width))
            result = pan.compare(a, a, 'moving')
            self.assertIsNone(result['median_ratio_b_over_a'])
            json.dumps(result, allow_nan=False)
        self.assertEqual(result['patches'][0]['reason'], 'ambiguous')
        self.assertFalse(pan.compare(self.a, self.a, 'pan')['confirmed'])

    def test_derivatives(self):
        p = np.tile(np.arange(40, dtype=float)**2, (40, 1))
        self.assertEqual(pan.sharpness(p), dict(horizontal=2, vertical=0, laplacian=2))


@unittest.skipUnless(importlib.util.find_spec("PIL"), "requires Pillow")
class PanCapture(unittest.TestCase):
    def test_independent_display_and_render(self):
        from unittest.mock import patch
        from tools.native import pan as capture
        refs = dict.fromkeys(('start', 'continue', 'paused'))
        with (patch.object(capture, 'Game') as game, patch.object(capture, 'checkpoint', return_value=(1920, 1080)),
              patch.object(capture, 'load_references', return_value=refs),
              patch.object(capture.time, 'sleep'), patch.object(capture, 'verify_output') as verify):
            session = game.return_value.__enter__.return_value
            session.log.return_value = 'Game: CUSA36381 v01.04 '
            capture.capture(None, None, Path('.'), 'original', '1440p', (1920, 1080))
            self.assertEqual(game.call_args.kwargs['resolution'], '1440p')
            self.assertEqual(verify.call_count, 4)
            self.assertEqual(verify.call_args.args[-1], (2560, 1440))
            with self.assertRaisesRegex(ValueError, 'presenter'):
                capture.capture(None, None, Path('.'), 'original', '720p', (2560, 1440))

    def test_virtual_display_command(self):
        from tools.native import pan as capture
        from unittest.mock import patch
        with patch.object(capture.subprocess, 'Popen') as launch:
            adapter = capture._DisplayLaunch((2560, 1440))
            adapter.Popen(['kwin_wayland', '--width', '1280', '--height', '720'])
            self.assertEqual(launch.call_args.args[0][1:], ['--width', '2560', '--height', '1440'])
