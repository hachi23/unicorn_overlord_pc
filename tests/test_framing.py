# SPDX-License-Identifier: GPL-2.0-or-later
import importlib.util
import json
import unittest

from tools.native.framing import center_box, extension_evidence


class CenterTests(unittest.TestCase):
    def test_native_crops(self):
        self.assertEqual(center_box(1280, 800), (0, 40, 1280, 760))
        self.assertEqual(center_box(1706, 720), (213, 0, 1493, 720))
        self.assertEqual(center_box(2560, 720), (640, 0, 1920, 720))
        self.assertEqual(center_box(1707, 720), (213, 0, 1493, 720))

    def test_odd_width_rounding(self):
        self.assertEqual(center_box(161, 100), (0, 4, 161, 95))
        self.assertEqual(center_box(163, 90), (1, 0, 161, 90))

    def test_rounding(self):
        for w, h in [(1280, 720), (1282, 720), (1280, 722)]:
            self.assertEqual(center_box(w, h), (0, 0, w, h))


@unittest.skipUnless(importlib.util.find_spec('PIL'), 'Image analysis requires Pillow')
class ExtensionTests(unittest.TestCase):
    def test_no_extension(self):
        from PIL import Image

        self.assertEqual(extension_evidence(Image.new('RGB', (160, 90))), {})

    def test_exact_stripe_periods(self):
        from PIL import Image

        for size, axis, sides in [((201, 90), 0, ('left', 'right')),
                                  ((160, 131), 1, ('top', 'bottom'))]:
            w, h = size
            for period in (2, 3, 4, 5, 9):
                with self.subTest(size=size, period=period):
                    image = Image.frombytes('L', size, bytes(
                        5 + 4 * ((x, y)[axis] % period == 0)
                        for y in range(h) for x in range(w))).convert('RGB')
                    evidence = extension_evidence(image)
                    for side in sides:
                        self.assertIs(evidence[side]['detailed'], period > 4)
                    image.putpixel((0, 0), (9, 9, 8))
                    evidence = extension_evidence(image)
                    self.assertTrue(evidence[sides[0]]['detailed'])
                    self.assertIs(evidence[sides[1]]['detailed'], period > 4)

    def test_sides_independently(self):
        from PIL import Image

        for size, side, opposite, box in [
                ((200, 90), 'left', 'right', (0, 0, 20, 90)),
                ((160, 110), 'top', 'bottom', (0, 0, 160, 10))]:
            w, h = size
            image = Image.frombytes('L', size, bytes(
                5 + (x * 2 + y * 5) % 9 for y in range(h) for x in range(w))).convert('RGB')
            for smear in (False, True):
                with self.subTest(side=side, smear=smear):
                    if smear:
                        edge = (20, 0, 21, h) if side == 'left' else (0, 10, w, 11)
                        image.paste(image.crop(edge).resize(box[2:]), box)
                    else:
                        image.paste((0, 0, 0), box)
                    evidence = extension_evidence(image)
                    json.dumps(evidence, allow_nan=False)
                    self.assertEqual(set(evidence), {side, opposite})
                    self.assertIs(evidence[side]['detailed'], False)
                    self.assertIs(evidence[opposite]['detailed'], True)


@unittest.skipUnless(importlib.util.find_spec('PIL'), 'Image analysis requires Pillow')
class SafeDesktopTests(unittest.TestCase):
    def test_centered_scene_required(self):
        from PIL import Image
        from tools.native.framing import check_desktop

        frame = Image.new('RGB', (2560, 720))
        active = Image.new('RGB', (1706, 720), 'navy')
        active.paste('gold', (100, 100, 1500, 550))
        for image in (frame, active, active.resize(frame.size)):
            with self.assertRaises(ValueError):
                check_desktop(image)
        frame.paste(active, (426, 0))
        with self.assertRaises(ValueError):
            check_desktop(frame)
        frame.paste('black', (0, 0, 2560, 720))
        frame.paste(active, (427, 0))
        self.assertEqual(check_desktop(frame), (427, 0, 2133, 720))
