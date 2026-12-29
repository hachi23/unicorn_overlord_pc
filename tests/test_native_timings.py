# SPDX-License-Identifier: GPL-2.0-or-later
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
import subprocess
import sys
import unittest

from tools.native.timings import summarize, window_stats


class NativeTimingTests(unittest.TestCase):
    def test_scene_window(self):
        lines = []
        for i, time in enumerate((200, 17, 33, 300), 1):
            lines.extend([f'Native timing: frame {i} gpu_ms 8.000',
                          'Present timing: gpu_ms 0.500',
                          f'Flip timing: interval_ms {time}.000'])
        output = StringIO()
        with redirect_stdout(output):
            summarize(lines, 2, through_frame=3)
        self.assertIn('40.000 FPS, 1 interval over 25 ms', output.getvalue())
        with self.assertRaisesRegex(ValueError, 'no native timing'):
            summarize(lines, 2, through_frame=5)
        with self.assertRaisesRegex(ValueError, 'need 3'):
            summarize(lines, 3, through_frame=2)

    def test_host_samples_stop_at_requested_frame_despite_query_delay(self):
        lines = []
        for i in range(1, 6):
            if i > 2:
                lines.extend([f'Native timing: frame {i - 2} gpu_ms 8.000',
                              'Present timing: gpu_ms 0.500',
                              'Flip timing: interval_ms 16.667'])
            lines.append(f'Native host: frame {i} record_ms 1.000 wait_ms 0.000 '
                         f'replay_ms {i}.000 total_ms {i + 1}.000')
        output = StringIO()
        with redirect_stdout(output):
            summarize(lines, 2, through_frame=2)
        self.assertRegex(output.getvalue(), r'Host +2 samples  p50 2.000  p99 3.000')

    def test_target_fps_counts_only_flips_above_threshold(self):
        lines = []
        for interval in (33.333, 50.000, 50.001):
            lines.extend(['Native timing: gpu_ms 8.000',
                          'Present timing: gpu_ms 0.500',
                          f'Flip timing: interval_ms {interval}'])
        output = StringIO()
        with redirect_stdout(output):
            summarize(lines, 3, target_fps=30)
        self.assertIn('1 interval over 50 ms', output.getvalue())

    def run_cli(self, *args):
        script = Path(__file__).resolve().parents[1] / 'tools/native/timings.py'
        return subprocess.run(
            [sys.executable, str(script), '-', '--last', '1', *args],
            input='Native timing: gpu_ms 8.000\nPresent timing: gpu_ms 0.500\n'
                  'Flip timing: interval_ms 20.000\n',
            capture_output=True, text=True)

    def test_cli_threshold(self):
        for args, expected in [((), '0 intervals over 25 ms'),
                               (('--target-fps', '120'), '1 interval over 12.5 ms')]:
            with self.subTest(args=args):
                result = self.run_cli(*args)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn('50.000 FPS, ' + expected, result.stdout)

    def test_invalid_target_or_overflowing_delay(self):
        for value in ('0', '-1', 'nan', 'inf', '-inf', '1e-308'):
            with self.subTest(value=value):
                with self.assertRaisesRegex(ValueError, 'target-fps'):
                    summarize([], 1, target_fps=float(value))
                result = self.run_cli(f'--target-fps={value}')
                self.assertEqual(result.returncode, 2)
                self.assertIn('--target-fps', result.stderr)
                self.assertNotIn('Traceback', result.stderr)


class WindowStatsTests(unittest.TestCase):
    def test_independent_streams(self):
        result = window_stats(iter([
            'Native timing: frame 9 gpu_ms 8.000\n',
            'Native timing: frame 10 gpu_ms 6.000\n',
            'Present timing: gpu_ms 0.500\n',
            'Native host: frame 12 record_ms 1.000 wait_ms 2.000 replay_ms 3.000 total_ms 7.000\n',
            'Flip timing: interval_ms 25.000\n',
            'Flip timing: interval_ms 35.000\n',
            'Flip timing: interval_ms 15.000\n',
        ]))
        self.assertEqual(result['fps'], 40)
        self.assertEqual(result['over_25_ms'], 1)
        self.assertEqual({name: (stats['count'], stats['p50_ms'])
                          for name, stats in result['streams'].items()},
                         {'Native': (2, 6), 'Present': (1, .5), 'Flip': (3, 25),
                          'Record': (1, 1), 'Wait': (1, 2), 'Replay': (1, 3), 'Host': (1, 7)})

    def test_flip_only_nearest_rank(self):
        result = window_stats(f'Flip timing: interval_ms {i}.000' for i in range(100, 0, -1))
        self.assertEqual(result, {'streams': {'Flip': {'count': 100, 'p50_ms': 50,
                                                       'p95_ms': 95, 'p99_ms': 99, 'max_ms': 100}},
                                  'fps': 1000 / 50.5, 'over_25_ms': 75})

    def test_zero_elapsed_time_has_undefined_fps(self):
        result = window_stats(["Flip timing: interval_ms 0.000"])
        self.assertIsNone(result["fps"])

    def test_requires_flips(self):
        with self.assertRaisesRegex(ValueError, 'Flip|flip'):
            window_stats(['Native timing: gpu_ms 8.000'])

    def test_rejects_captures(self):
        for line in ('Frame dump: foo.raw', 'Native: 1280x720 image written to foo.png'):
            with self.subTest(line=line), self.assertRaisesRegex(ValueError, 'capture'):
                window_stats(['Flip timing: interval_ms 16.000', line])
