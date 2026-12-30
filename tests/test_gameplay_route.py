# SPDX-License-Identifier: GPL-2.0-or-later
import importlib.util
import unittest


@unittest.skipUnless(importlib.util.find_spec('PIL'), 'Gameplay checks require Pillow')
class GameplayTest(unittest.TestCase):
    def test_fast_forward_cannot_satisfy_normal_combat_sampling(self):
        from tools.native.gameplay import battle
        for setting in ('audio_check', 'combat_profile'):
            with self.assertRaisesRegex(ValueError, 'fast-forward'):
                battle(None, None, None, 240, fast_forward=True, **{setting: True})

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

    def test_second_return_requires_changed_map_and_stamina(self):
        from PIL import Image
        from tools.native.gameplay import matches_scene
        after = Image.new('RGB', (512, 288), 'navy')
        after.paste('gold', (230, 14, 280, 28))
        after.paste('red', (290, 99, 320, 139))
        after.paste('white', (330, 269, 338, 278))
        self.assertTrue(matches_scene('return-2', after, after))
        for box in [(290, 99, 320, 139), (330, 269, 338, 278)]:
            stale = after.copy()
            stale.paste('navy', box)
            self.assertFalse(matches_scene('return-2', stale, after))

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

    def test_wide_stage_preserves_uncropped_capture_and_compares_center(self):
        from pathlib import Path
        import tempfile
        from unittest.mock import Mock
        from PIL import Image
        from tools.native.gameplay import native_checkpoint

        stage = Image.new('RGB', (512, 288), 'navy')
        stage.paste('gold', (14, 80, 90, 100))
        wide = Image.new('RGB', (1024, 288), 'gray')
        wide.paste(stage, (256, 0))
        game = Mock()
        game.remaining.return_value = 30
        game.native_frame.return_value = wide
        game.log.return_value = 'VideoOut: 3 display buffers 1024x288, format 80002200'
        attempts = []
        with tempfile.TemporaryDirectory() as tmp:
            size = native_checkpoint(game, Path(tmp), 'stage', 'stage-after-win', stage, wide.size, attempts)
            self.assertEqual(size, wide.size)
            self.assertEqual(attempts[0]['center_box'], (256, 0, 768, 288))
            with Image.open(Path(tmp) / attempts[0]['file']) as saved:
                self.assertEqual(saved.size, wide.size)

    def test_paused_blank_extension_fails_even_if_center_matches(self):
        from pathlib import Path
        import tempfile
        from unittest.mock import Mock
        from PIL import Image
        from tools.native.gameplay import native_checkpoint

        paused = Image.new('RGB', (512, 288), 'navy')
        paused.paste('gold', (220, 14, 280, 26))
        paused.paste('red', (340, 128, 357, 150))
        tall = Image.new('RGB', (512, 320), 'black')
        tall.paste(paused, (0, 16))
        game = Mock()
        game.remaining.return_value = 30
        game.log.return_value = 'VideoOut: 3 display buffers 512x320, format 80002200'
        game.native_frame.return_value = tall
        attempts = []
        with tempfile.TemporaryDirectory() as tmp, self.assertRaisesRegex(ValueError, 'extension'):
            native_checkpoint(game, Path(tmp), 'paused', 'paused', paused, tall.size, attempts)
        self.assertFalse(attempts[0]['extensions']['top']['detailed'])

    def test_tall_map_reference_changes_unit_only(self):
        from pathlib import Path
        import tempfile
        from PIL import Image
        from tools.native.gameplay import map_reference

        base = Image.new('RGB', (512, 288), 'navy')
        tall = Image.new('RGB', (512, 320), 'black')
        tall.paste('orange', (330, 144, 346, 166))
        with tempfile.TemporaryDirectory() as tmp:
            refs = Path(tmp)
            (refs / '16x10').mkdir()
            tall.save(refs / '16x10' / 'paused.png')
            actual = map_reference(base, refs, '16:10', 'paused')
            tall.paste('white', (290, 140, 300, 150))
            tall.save(refs / '16x10' / 'move.png')
            move = map_reference(base, refs, '16:10', 'move')
            self.assertEqual(move.getpixel((294, 129)), (255, 255, 255))
            self.assertEqual(actual.getpixel((333, 128)), (255, 165, 0))
            self.assertEqual(actual.getpixel((235, 16)), (0, 0, 128))
            self.assertEqual(map_reference(base, refs, '16:9', 'paused'), base)
            self.assertEqual(map_reference(base, refs, '16:10', 'stage'), base)
            base.save(refs / '16x10' / 'paused.png')
            with self.assertRaisesRegex(ValueError, 'aspect'):
                map_reference(base, refs, '16:10', 'paused')

    def test_win_requires_lettering_but_ignores_surrounding_scenery(self):
        from PIL import Image
        from tools.native.gameplay import matches_scene

        reference = Image.new('RGB', (512, 288), 'black')
        frame = Image.new('RGB', reference.size, 'white')
        label = Image.new('RGB', (64, 21), 'black')
        label.paste('gold', (10, 2, 54, 19))
        reference.paste(label, (223, 214))
        self.assertFalse(matches_scene('win', frame, reference))
        frame.paste(label, (223, 214))
        self.assertTrue(matches_scene('win', frame, reference))

    def test_report_survives_failed_replacement(self):
        from pathlib import Path
        import tempfile
        from unittest.mock import patch
        from tools.native.gameplay import write_report

        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'report.json'
            write_report(path, {'completed': False})
            original = path.read_bytes()
            with patch.object(Path, 'replace', side_effect=OSError), self.assertRaises(OSError):
                write_report(path, {'completed': True})
            self.assertEqual(path.read_bytes(), original)

    def test_profile_rechecks_both_combat_flags(self):
        from PIL import Image
        from tools.native.gameplay import matches_scene
        reference = Image.new('RGB', (512, 288))
        reference.paste('red', (14, 16, 32, 50))
        reference.paste('blue', (462, 16, 480, 50))
        frame = reference.copy()
        self.assertTrue(matches_scene('combat-after-profile', frame, reference))
        frame.paste('black', (462, 16, 480, 50))
        self.assertFalse(matches_scene('combat-after-profile', frame, reference))

    def test_selection_cycles_verify_return_and_bound_artifacts(self):
        from unittest.mock import Mock, patch
        from tools.native.gameplay import selection_cycles
        seen = []
        with patch('tools.native.gameplay.time.sleep'):
            selection_cycles(4, Mock(), lambda *args: seen.append(args), lambda: 99)
        self.assertEqual([name for name, _, _ in seen], ['unit', 'paused'] * 4)
        self.assertEqual([keep for _, _, keep in seen[::2]], [True, True, False, True])

    def test_cancelled_selection_requires_instructions_and_enemy(self):
        from PIL import Image
        from tools.native.gameplay import matches_scene
        frame = Image.new('RGB', (512, 288))
        frame.paste('white', (24, 52, 86, 80))
        frame.paste('red', (334, 130, 359, 148))
        self.assertTrue(matches_scene('selection-paused', frame, frame))
        for box in [(14, 51, 116, 96), (325, 126, 385, 156)]:
            other = frame.copy()
            other.paste('black', box)
            self.assertFalse(matches_scene('selection-paused', other, frame))

    def test_safe_desktop_rejects_full_width_presenter(self):
        from PIL import Image
        from unittest.mock import Mock
        from tools.native.gameplay import checkpoint
        game = Mock(safe_wide=True)
        game.remaining.return_value = 10
        game.frame.return_value = Image.new('RGB', (2560, 720))
        with self.assertRaisesRegex(ValueError, 'presenter size'):
            checkpoint(game, None, 'paused', None, 5)
