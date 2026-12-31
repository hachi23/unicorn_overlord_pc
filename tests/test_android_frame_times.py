"""Check frame timing with overlapping SurfaceFlinger history snapshots."""
import json
from pathlib import Path
from tempfile import TemporaryDirectory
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
    @patch.object(frame_times.time, "monotonic", side_effect=[0, 0.5, 0.5, 1, 1])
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


class Clock:
    now = 0

    def monotonic(self):
        return self.now

    def sleep(self, delta):
        self.now += delta


class CaptureTest(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name) / "report.json"
        self.args = ["--report", str(self.path), "--seconds", "20"]
        self.clock = Clock()
        clock = patch.object(frame_times, "time", self.clock)
        clock.start()
        self.addCleanup(clock.stop)
        shell = patch.object(frame_times, "shell")
        self.shell = shell.start()
        self.addCleanup(shell.stop)

    def test_invalid_destinations_never_contact_adb(self):
        self.path.write_text("original")
        for path in (self.path, self.path.parent, self.path.parent / "missing" / "out"):
            with self.assertRaisesRegex(SystemExit, "Cannot reserve"):
                frame_times.main(["--report", str(path)])
        self.shell.assert_not_called()
        self.assertEqual(self.path.read_text(), "original")

    def test_failed_capture_cleans_reservation(self):
        def fail(command):
            self.assertTrue(self.path.exists())
            raise OSError("ADB failed")
        self.shell.side_effect = fail
        with self.assertRaisesRegex(OSError, "ADB failed"):
            frame_times.main(self.args)
        self.assertFalse(self.path.exists())

    def test_replaced_reservation_survives_failure(self):
        def replace(command):
            self.path.unlink()
            self.path.write_text("replacement")
            return ""
        self.shell.side_effect = replace
        with self.assertRaisesRegex(SystemExit, "No initial frame"):
            frame_times.main(self.args)
        self.assertEqual(self.path.read_text(), "replacement")

    def test_incomplete_frame_span(self):
        def frozen_history(command):
            count = min(20, int(self.clock.now * 2))
            return history(*(1 + i * 500_000_000 for i in range(count + 1)))

        self.shell.side_effect = frozen_history
        with self.assertRaisesRegex(SystemExit, "Incomplete capture"):
            frame_times.main(self.args)
        self.assertFalse(self.path.exists())

    @patch("builtins.print")
    def test_stall_skips_missed_ticks_and_keeps_phase(self, output):
        stats, polls = [], []
        last = 1

        def adb(command):
            nonlocal last
            if "thermalservice" in command:
                stats.append(self.clock.now)
                if len(stats) == 2:
                    self.clock.now += 7.25
                return "focused"
            polls.append(self.clock.now)
            stamp = 1 + int(self.clock.now * 1e9)
            result = history(last, stamp)
            last = stamp
            self.clock.now += 0.125
            return result

        self.shell.side_effect = adb
        frame_times.main(self.args + ["--device-stats"])
        self.assertEqual(stats, [0, 5.125, 15.125, 20.125])
        self.assertEqual(polls[9:12], [4.625, 12.375, 12.625])
        report = json.loads(self.path.read_text())
        self.assertEqual(report["requested_seconds"], 20)
        self.assertEqual(report["elapsed_seconds"], 20.125)
        self.assertEqual(report["frame_span_seconds"], 20.125)

    def test_partial_write_cleanup(self):
        self.shell.return_value = history(1, 16_000_001)
        with patch.object(frame_times.json, "dump", side_effect=OSError("disk full")):
            with self.assertRaisesRegex(OSError, "disk full"):
                frame_times.main(self.args[:2])
        self.assertFalse(self.path.exists())

    def test_focus_loss_cleans_report(self):
        self.shell.return_value = "unfocused"
        with self.assertRaisesRegex(SystemExit, "lost focus"):
            frame_times.main(self.args + ["--device-stats"])
        self.assertFalse(self.path.exists())

    def test_stale_initial_timestamp_cannot_validate_incomplete_capture(self):
        calls = 0

        def stale_history(command):
            nonlocal calls
            calls += 1
            if calls == 1:
                return history(1)
            return history(1, 21_000_000_001, 21_490_000_001)

        self.shell.side_effect = stale_history
        with self.assertRaisesRegex(SystemExit, "Incomplete capture"):
            frame_times.main(["--report", str(self.path), "--seconds", "1"])
        self.assertFalse(self.path.exists())

    def test_slow_history_still_runs_final_focus_check(self):
        stats_calls = 0
        last = 1

        def adb(command):
            nonlocal stats_calls, last
            if "thermalservice" in command:
                stats_calls += 1
                return "focused" if stats_calls == 1 else "unfocused"
            self.clock.now += 0.6
            stamp = 1 + int(self.clock.now * 1e9)
            result = history(last, stamp)
            last = stamp
            return result

        self.shell.side_effect = adb
        with self.assertRaisesRegex(SystemExit, "lost focus"):
            frame_times.main(["--report", str(self.path), "--seconds", "1", "--device-stats"])
        self.assertEqual(stats_calls, 2)
        self.assertFalse(self.path.exists())
