"""Check frame timing with overlapping SurfaceFlinger history snapshots."""
import unittest
from unittest.mock import patch

from tools.android import frame_times


def history(*timestamps):
    return "16666667\n" + "".join(f"0 {stamp} 0\n" for stamp in timestamps)


class FrameTimesTest(unittest.TestCase):
    def test_histogram_upper_bounds_are_inclusive(self):
        times = [16.66, 16.8, 16.81, 33.4, 33.41, 50.1, 66.67]
        self.assertEqual(frame_times.frame_histogram(times), [2, 2, 2, 1])
        self.assertEqual(frame_times.frame_histogram([]), [0, 0, 0, 0])

    def test_limits_and_unavailable_counters(self):
        samples = ["cpu policy7 1900800 2841600\ngpu 0 0\nfocused",
                   "cpu policy7 2150400 2841600\ngpu 640 1000\ntemperature: 405\nThermal Status: 0"]
        self.assertEqual(list(frame_times.summarize_stats(samples)), [
            "policy7 CPU cap 1900.8–2150.4 MHz of 2841.6 MHz",
            "GPU busy median 64.0% (1 samples)", "Battery 40.5–40.5 °C", "Maximum thermal status 0"])

    def test_interrupted_run(self):
        with self.assertRaisesRegex(SystemExit, "lost focus"):
            list(frame_times.summarize_stats(["focused", "unfocused", "focused"]))

    def test_ignore_empty_pending_and_stale_frames(self):
        sample = history(0, 100, 100, 50, 16_000_100, 2**63 - 1)
        self.assertEqual(frame_times.intervals(sample), [16.0])

    @patch.object(frame_times.time, "sleep")
    @patch.object(frame_times.time, "monotonic", side_effect=[0, 0, 0.5, 1])
    @patch.object(frame_times, "history")
    def test_overlapping_samples(self, read, clock, sleep):
        read.side_effect = [
            history(1, 2),
            history(1, 2, 16_000_002),
            history(2, 16_000_002, 49_000_002),
        ]
        self.assertEqual(frame_times.capture(1), [16.0, 33.0])

    @patch.object(frame_times.time, "sleep")
    @patch.object(frame_times, "history", side_effect=[history(1, 2), history(3, 4)])
    def test_missing_history(self, read, sleep):
        with self.assertRaisesRegex(SystemExit, "Lost presentation history"):
            frame_times.capture(1)

    def test_per_minute_report(self):
        samples = ["USB powered: false\nlevel: 90\nrss_kib 200", "USB powered: false\nlevel: 89\nrss_kib 400"]
        result = frame_times.report([20] * 3000 + [40] * 1500, samples)
        self.assertEqual([w["fps"] for w in result["windows"]], [50, 25])
        self.assertEqual(result["low_1pct_fps"], 25)
        self.assertEqual(result["p99_ms"], 40)
        self.assertEqual(result["peak_rss_kib"], 400)
        self.assertEqual(result["battery_drop_points"], 1)
        samples.append("USB powered: true\nlevel: 91")
        self.assertNotIn("battery_drop_points", frame_times.report([20], samples))

    def test_worst_one_percent(self):
        result = frame_times.performance([10] * 198 + [30, 50])
        self.assertEqual(result["low_1pct_fps"], 25)
        self.assertEqual(result["p99_ms"], 10)
        self.assertEqual(result["worst_ms"], 50)
