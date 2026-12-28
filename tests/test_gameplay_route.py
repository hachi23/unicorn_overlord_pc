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
        ordered.paste('white', (350, 128, 370, 153))
        self.assertFalse(matches_scene('ordered', paused, ordered))
        self.assertFalse(matches_scene('paused', ordered, paused))
        self.assertTrue(matches_scene('ordered', ordered, ordered))
