import json
import re
import sys
import tempfile
import unittest
from pathlib import Path

import paths  # noqa: F401  (puts scripts/ on sys.path)
import graphics_options as g

sys.path.insert(0, str(paths.ROOT / 'launcher'))
import launch_panel as panel


class GraphicsOptionsTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.ini = Path(self.temp.name) / 'vw.ini'
        self.state = Path(self.temp.name) / 'state.json'

    def tearDown(self):
        self.temp.cleanup()

    def test_restore_ignores_invalid_safe_launch_data(self):
        for raw in ('{', '[]', 'null', '{"VW_CONFIG": 42, "UO_ECO": false}'):
            with self.subTest(raw=raw):
                env = {'VW_SAFE_UNDO': raw, 'VW_SAFE_MODE': '1', 'VW_CONFIG': 'keep'}
                g.restore_safe_launch(env)
                self.assertEqual(env, {'VW_CONFIG': 'keep'})

    def test_safe_launch_is_temporary(self):
        self.ini.write_bytes(b'fps_limit=60\r\n')
        self.state.write_bytes(b'{"pending": true}')
        env = dict(VW_CONFIG=str(self.ini), VW_VARIABLE_FPS='1', VW_MODS_ENABLED='1',
                   VW_PATCHES='custom', VW_RENDERER='shadps4', UO_ECO='1')
        before = env.copy()
        env['VW_SAFE_MODE'] = '1'
        g.safe_launch(env, self.ini.parent)
        self.assertNotIn('VW_VARIABLE_FPS', env)
        self.assertEqual(env['VW_MODS_ENABLED'], '0')
        g.prepare(env['VW_CONFIG'], self.ini.parent / 'safe-state.json', False)
        g.restore_safe_launch(env)
        self.assertEqual(env, before)
        self.assertEqual(self.ini.read_bytes(), b'fps_limit=60\r\n')
        self.assertEqual(self.state.read_bytes(), b'{"pending": true}')

    def test_deck_defaults_do_not_override_saved_linux_choices(self):
        options, _ = g.prepare(self.ini, self.state, deck=True)
        self.assertEqual((options['render_resolution'], options['aspect_ratio']), ('720p', '16:10'))
        for scale in g.RESOLUTIONS:
            g.write_keys(self.ini, {'render_resolution': scale, 'aspect_ratio': '16:9'})
            for deck in (True, False):
                actual, _ = g.prepare(self.ini, self.state, deck=deck)
                self.assertEqual((actual['render_resolution'], actual['aspect_ratio']), (scale, '16:9'))

    def test_migrate_old_deck_profiles_once(self):
        for old, scale in [('0', '720p'), ('1', '0.6')]:
            self.ini.write_text(f'deck_eco={old}\nrender_resolution=native\nvsync=0\n')
            options, _ = g.prepare(self.ini, self.state, deck=True)
            self.assertEqual(options['render_resolution'], scale)
            self.assertNotIn('deck_eco', g.read_ini(self.ini))
            self.assertEqual(g.read_ini(self.ini)['vsync'], '0')
            g.write_keys(self.ini, {'render_resolution': 'native'})
            self.assertEqual(g.prepare(self.ini, self.state, deck=True)[0]['render_resolution'], 'native')

    def test_deck_failed_restart_restores_eco(self):
        g.write_keys(self.ini, {'deck_eco': '1'})
        g.prepare(self.ini, self.state, deck=True)
        g.write_keys(self.ini, {'render_resolution': '4K', 'restart_unconfirmed': '1'})
        g.prepare(self.ini, self.state, restarted=True, deck=True)
        options, reverted = g.prepare(self.ini, self.state, deck=True)
        self.assertTrue(reverted)
        self.assertEqual(options['render_resolution'], '0.6')

    def test_defaults_and_invalid_values(self):
        self.ini.write_text('render_resolution=8K\naspect_ratio=5:4\nrenderer=opengl\n', encoding='utf-8')
        options, reverted = g.prepare(self.ini, self.state)
        self.assertFalse(reverted)
        self.assertEqual(options, {'render_resolution': 'native', 'aspect_ratio': '16:9', 'renderer': 'native'})

    def test_renderer_switch_reverts_when_it_never_reaches_the_game(self):
        self.ini.write_text('renderer=native\n', encoding='utf-8')
        g.prepare(self.ini, self.state)
        g.write_keys(self.ini, {'renderer': 'shadps4', 'restart_unconfirmed': '1'})
        tried, _ = g.prepare(self.ini, self.state, restarted=True)
        self.assertEqual(tried['renderer'], 'shadps4')
        back, reverted = g.prepare(self.ini, self.state)
        self.assertTrue(reverted)
        self.assertEqual(back['renderer'], 'native')
        self.assertEqual(g.read_ini(self.ini)['renderer'], 'native')

    def test_write_keys_keeps_other_lines(self):
        self.ini.write_text('# comment\nshow_fps=1\nrcas=1\n', encoding='utf-8')
        g.write_keys(self.ini, {'rcas': '0', 'vsync': '0'})
        self.assertEqual(self.ini.read_text(encoding='utf-8'), '# comment\nshow_fps=1\nrcas=0\nvsync=0\n')

    def test_unconfirmed_restart_is_tried_once_then_reverted(self):
        self.ini.write_text('render_resolution=1800p\naspect_ratio=16:9\n', encoding='utf-8')
        good, _ = g.prepare(self.ini, self.state)  # a normal, confirmed launch
        g.write_keys(self.ini, {'render_resolution': '4K', 'aspect_ratio': '21:9', 'restart_unconfirmed': '1'})
        tried, reverted = g.prepare(self.ini, self.state)  # the launch of "Apply and restart"
        self.assertFalse(reverted)
        self.assertEqual((tried['render_resolution'], tried['aspect_ratio']), ('4K', '21:9'))
        back, reverted = g.prepare(self.ini, self.state)  # it never confirmed: back to the good ones
        self.assertTrue(reverted)
        self.assertEqual(back, good)
        ini = g.read_ini(self.ini)
        self.assertEqual((ini['render_resolution'], ini['restart_unconfirmed']), ('1800p', '0'))

    def test_restart_from_an_attempt_confirms_it(self):
        self.ini.write_text('render_resolution=native\n', encoding='utf-8')
        g.prepare(self.ini, self.state)
        g.write_keys(self.ini, {'render_resolution': '720p', 'restart_unconfirmed': '1'})
        g.prepare(self.ini, self.state, restarted=True)  # 720p, unconfirmed
        # Its menu asks for another restart before (or after) its own confirmation.
        g.write_keys(self.ini, {'render_resolution': '900p', 'restart_unconfirmed': '1'})
        tried, reverted = g.prepare(self.ini, self.state, restarted=True)
        self.assertFalse(reverted)
        self.assertEqual(tried['render_resolution'], '900p')
        self.assertEqual(json.loads(self.state.read_text())['last_good']['render_resolution'], '720p')
        # 900p never reaches the game: a manual start goes back to 720p, not native.
        back, reverted = g.prepare(self.ini, self.state)
        self.assertTrue(reverted)
        self.assertEqual(back['render_resolution'], '720p')

    def test_confirmed_restart_becomes_the_last_good(self):
        g.prepare(self.ini, self.state)
        g.write_keys(self.ini, {'render_resolution': '1800p', 'restart_unconfirmed': '1'})
        g.prepare(self.ini, self.state)
        g.write_keys(self.ini, {'restart_unconfirmed': '0'})  # the game confirmed
        g.prepare(self.ini, self.state)
        self.assertEqual(json.loads(self.state.read_text())['last_good']['render_resolution'], '1800p')

    def test_preset_sizes_agree_across_all_four_consumers(self):
        # 1. C++ header (gpu/platform/vw_graphics.h)
        header = (paths.ROOT / 'gpu/platform/vw_graphics.h').read_text(encoding='utf-8')
        cpp_res = tuple(re.findall(r'"([^"]+)"', re.search(r'Resolutions\s*=\s*\{(.*?)\};', header, re.S).group(1)))
        cpp_heights = tuple(
            int(v) for v in re.findall(r'\d+', re.search(r'ResolutionHeights\s*=\s*\{(.*?)\};', header, re.S).group(1))
        )
        cpp_names_1610 = tuple(
            re.findall(r'"([^"]+)"', re.search(r'ResolutionNames1610\s*=\s*std::to_array<const char\*>\(\{(.*?)\}\);', header, re.S).group(1))
        )
        cpp_aspects = tuple(re.findall(r'"([^"]+)"', re.search(r'AspectRatios\s*=\s*\{(.*?)\};', header, re.S).group(1)))
        self.assertEqual(cpp_res, g.RESOLUTIONS)
        self.assertEqual(cpp_heights, tuple(g.RESOLUTION_HEIGHTS[k] for k in g.RESOLUTIONS))
        self.assertEqual(cpp_aspects, g.ASPECT_RATIOS)
        for key, label in zip(cpp_res, cpp_names_1610):
            w, h = g.render_size(key, '16:10')
            self.assertIn(f'{w} x {h}', label, key)

        # 2. C probe (src/probe.c): parse render_scale_value() factors and mirror unicorn_render_size()
        probe = (paths.ROOT / 'src/probe.c').read_text(encoding='utf-8')
        scale_fn = re.search(r'static float render_scale_value\(const char \*text\)\s*\{(.*?)\n\}', probe, re.S).group(1)
        probe_scales = {}
        for line in scale_fn.splitlines():
            m = re.search(r'return\s+([^;]+);', line)
            if not m or 'strtof' in m.group(1):
                continue
            val = eval(m.group(1).replace('f', ''))
            for token in re.findall(r'render_scale_prefix\(text,\s*"([^"]+)"\)', line):
                probe_scales[token] = val

        for key in g.RESOLUTIONS:
            low = key.lower()
            scale = probe_scales[low] if low in probe_scales else float(key)
            self.assertEqual(int(1080.0 * scale + 0.5) & ~1, g.RESOLUTION_HEIGHTS[key], key)
            for aspect in g.ASPECT_RATIOS:
                ratio = 64.0 / 27.0 if aspect == '21:9' else (
                    int(aspect.split(':')[0]) / int(aspect.split(':')[1])
                )
                if ratio < 16.0 / 9.0 - 0.001:
                    pw = int(1920.0 * scale + 0.5) & ~1
                    ph = int(pw / ratio + 0.5) & ~1
                else:
                    ph = int(1080.0 * scale + 0.5) & ~1
                    pw = int(ph * ratio + 0.5) & ~1
                # 3. Python settings (scripts/graphics_options.py)
                self.assertEqual(g.render_size(key, aspect), (pw, ph), (key, aspect))
                # 4. Launch panel (launcher/launch_panel.py)
                self.assertEqual(panel.resolution(key, aspect), f'{pw} × {ph}', (key, aspect))


if __name__ == '__main__':
    unittest.main()
