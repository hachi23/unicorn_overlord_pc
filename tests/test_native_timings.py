# SPDX-License-Identifier: GPL-2.0-or-later
from contextlib import redirect_stdout
from io import StringIO
import unittest

from tools.native.timings import summarize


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
