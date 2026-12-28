# SPDX-License-Identifier: GPL-2.0-or-later
import importlib.util
import unittest


@unittest.skipUnless(importlib.util.find_spec('PIL'), 'Gameplay checks require Pillow')
class GameplayTest(unittest.TestCase):
    def test_region_must_match_even_when_background_is_identical(self):
        from PIL import Image
        from tools.native.gameplay import matches
        current = Image.new('RGB', (512, 288), 'navy')
        expected = current.copy()
        expected.paste('gold', (40, 20, 70, 30))
        region = (20, 15, 80, 35)
        self.assertFalse(matches(current, expected, region))
        self.assertTrue(matches(expected.resize((1024, 576)), expected, region))

    def test_missed_input_does_not_advance_when_menu_is_still_open(self):
        from PIL import Image
        from tools.native.gameplay import checkpoint
        import tempfile
        from pathlib import Path
        class Stuck:
            def frame(self, timeout):
                return Image.new('RGB', (512, 288), 'blue')
            def remaining(self):
                return 1
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            with self.assertRaisesRegex(TimeoutError, 'stage'):
                checkpoint(Stuck(), path, 'stage', Image.new('RGB', (512, 288), 'red'), .05)
            self.assertTrue((path / 'failed-stage.png').is_file())

    def test_blank_references_cannot_certify_a_black_screen(self):
        from PIL import Image
        from tools.native.gameplay import matches
        black = Image.new('RGB', (512, 288))
        self.assertFalse(matches(black, black, (0, 0, 512, 288)))

    def test_same_logo_for_each_checkpoint_is_rejected_before_startup(self):
        from pathlib import Path
        import tempfile
        from PIL import Image
        from tools.native.gameplay import REGIONS, battle
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'references').mkdir()
            logo = Image.new('RGB', (512, 288), 'orange')
            logo.paste('navy', (0, 0, 255, 288))
            for name in REGIONS:
                logo.save(root / 'references' / f'{name}.png')
            with self.assertRaisesRegex(ValueError, 'Duplicate'):
                battle(root, root, root / 'out', 10)
            self.assertFalse((root / 'out').exists())

    def test_paused_banner_without_movement_target_cannot_pass_order(self):
        from PIL import Image
        from tools.native.gameplay import matches_scene
        paused = Image.new('RGB', (512, 288), 'navy')
        paused.paste('gold', (230, 14, 280, 28))
        paused.paste('red', (326, 128, 335, 148))
        ordered = paused.copy()
        ordered.paste('white', (356, 128, 370, 146))
        self.assertFalse(matches_scene('ordered', paused, ordered))
        self.assertFalse(matches_scene('paused', ordered, paused))
        self.assertTrue(matches_scene('ordered', ordered, ordered))

    def test_order_beacon_allows_minor_horizontal_drift_only(self):
        from PIL import Image
        from tools.native.gameplay import matches_scene

        def scene(dx, dy):
            frame = Image.new('RGB', (512, 288), 'navy')
            frame.paste('gold', (230, 14, 280, 28))
            frame.paste('white', (357+dx, 128+dy, 368+dx, 146+dy))
            return frame

        reference = scene(0, 0)
        self.assertTrue(matches_scene('ordered', scene(-12, 0), reference))
        self.assertFalse(matches_scene('ordered', scene(-24, 0), reference))
        self.assertFalse(matches_scene('ordered', scene(0, -9), reference))
        reference.paste('white', (360, 132, 366, 150))
        self.assertFalse(matches_scene('ordered', reference, reference))

    def test_native_capture_requires_both_output_and_registration_to_match(self):
        from PIL import Image
        from tools.native.gameplay import verify_output
        native = Image.new('RGB', (1920, 1080))
        matching = 'VideoOut: 3 display buffers 1920x1080, format 80002200\n'
        fallback = 'VideoOut: 3 display buffers 1280x720, format 80002200\n'
        verify_output(matching, native, (1920, 1080))
        for log in ('', 'Render scale: 1920x1080', matching + fallback):
            with self.subTest(log=log), self.assertRaisesRegex(ValueError, 'VideoOut'):
                verify_output(log, native, (1920, 1080))
        with self.assertRaisesRegex(ValueError, 'capture'):
            verify_output(matching, Image.new('RGB', (1152, 648)), (1920, 1080))

    def test_capture_diagnostics_distinguish_missing_and_zero_counts(self):
        from tools.native.gameplay import capture_diagnostics
        self.assertEqual(capture_diagnostics(''), {'resource_samples': 0, 'frame_windows': 0})
        log = ('Frame stats: 30.0 FPS, worst frame 38.5 ms (vblank 60 Hz)\n'
               'Native: renderer drew 50 and skipped 1 draws per frame (mask 0 1.0, ); '
               '152 targets (148.2 MiB), 221 textures (435.4 MiB, 2 reloaded, 0 replaced), '
               'rings 305.6 MiB (peak 325.7, 0 overflow), 8 pipelines; replay 1.0 ms\n')
        summary = capture_diagnostics(log)
        self.assertEqual(summary['resource_samples'], 1)
        self.assertEqual(summary['frame_windows'], 1)
        self.assertEqual(summary['max_observed_texture_mib'], 435.4)
        self.assertEqual(summary['max_observed_overflow_chunks'], 0)

    def test_rejects_wrong_native_scene_and_keeps_evidence(self):
        import tempfile
        from pathlib import Path
        from unittest.mock import Mock
        from PIL import Image
        from tools.native.gameplay import native_checkpoint

        game = Mock()
        game.remaining.return_value = 30
        game.log.return_value = 'VideoOut: 3 display buffers 512x288, format 80002200'
        game.native_frame.return_value = Image.new('RGB', (512, 288), 'black')
        reference = Image.new('RGB', (512, 288), 'blue')
        reference.paste('white', (30, 90, 70, 150))
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            attempts = []
            with self.assertRaisesRegex(ValueError, 'landmark'):
                native_checkpoint(game, folder, 'stage', 'stage-after-win', reference,
                                  reference.size, attempts)
            self.assertEqual(len(attempts), 4)
            for attempt in attempts:
                self.assertEqual(attempt['result'], 'landmark mismatch')
                self.assertTrue((folder / attempt['file']).is_file())
            game.native_frame.reset_mock()
            with self.assertRaisesRegex(ValueError, 'VideoOut'):
                native_checkpoint(game, folder, 'stage', 'wrong-size', reference, (1280, 720), [])
            game.native_frame.assert_called_once()

    def test_failed_route_records_missing_telemetry_and_checkpoint(self):
        from unittest.mock import Mock
        from tools.native.gameplay import record_outcome
        session = Mock()
        session.log.return_value = 'Frame stats: 30.0 FPS, worst frame 36.0 ms'
        report = {'completed': False, 'waiting_for': 'native-paused'}
        saved = {}
        with self.assertRaisesRegex(ValueError, 'wrong output'):
            with record_outcome(session, report, lambda: saved.update(report)):
                raise ValueError('wrong output')
        self.assertFalse(saved['completed'])
        self.assertFalse(saved['telemetry_present'])
        self.assertEqual(saved['waiting_for'], 'native-paused')
        self.assertIn('wrong output', saved['failure'])
        self.assertEqual(saved['capture_diagnostics']['frame_windows'], 1)

    def test_late_native_match_cannot_pass(self):
        import tempfile
        from pathlib import Path
        from unittest.mock import Mock, patch
        from PIL import Image
        from tools.native.gameplay import native_checkpoint

        game = Mock()
        game.remaining.return_value = 30
        game.log.return_value = 'VideoOut: 3 display buffers 512x288, format 80002200'
        image = Image.new('RGB', (512, 288), 'blue')
        image.paste('white', (30, 90, 70, 150))
        game.native_frame.return_value = image
        with tempfile.TemporaryDirectory() as tmp, patch('tools.native.gameplay.time.monotonic',
                                                          return_value=0) as clock:
            def late_match(*args):
                clock.return_value = 11
                return True
            with patch('tools.native.gameplay.matches_scene', late_match), self.assertRaises(TimeoutError):
                native_checkpoint(game, Path(tmp), 'stage', 'stage-after-win', image, image.size, [])
