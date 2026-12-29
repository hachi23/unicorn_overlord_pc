# SPDX-License-Identifier: GPL-2.0-or-later
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import paths

sys.path.insert(0, str(paths.ROOT / 'launcher'))
import graphics_options as graphics
import launch_panel as panel
import steam_library as steam


class LaunchOptionsTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.ini = self.root / 'vw.ini'

    def display_panel(self):
        p = panel.Panel.__new__(panel.Panel)
        p.tabs, p.pages, p.page = ['Display'], [panel.DISPLAY], 0
        p.locked = {}
        p.draw = lambda: None
        p.original = panel.initial({'aspect_ratio': '21:9', 'screen_fit': 'stretch',
                                    'render_resolution': '4K', 'fps_limit': '45'}, False)
        p.values = p.original.copy()
        return p

    def test_safe_aspect_is_explicit_and_saves_only_real_settings(self):
        p = self.display_panel()
        p.change(1, 1)
        expected = dict(p.original, aspect_ratio='21:9', screen_fit='fit', display_mode='borderless')
        self.assertEqual(p.values, expected)
        self.assertEqual(p.aspect_label(), '32:9 Safe')
        panel.save(self.ini, p.values, p.original, False)
        saved = graphics.read_ini(self.ini)
        self.assertEqual(panel.initial(saved, False), expected)
        self.assertNotIn('32:9 Safe', self.ini.read_text())
        for row in (2, 4):
            p = self.display_panel()
            p.change(1, 1)
            p.change(row, 1)
            self.assertEqual(p.aspect_label(), '21:9')

    def test_cycling_past_safe_preserves_preferences(self):
        p = self.display_panel()
        p.change(1, 1)
        p.change(1, 1)
        self.assertEqual(p.values, dict(p.original, aspect_ratio='32:9'))
        self.assertEqual(p.aspect_label(), '32:9 Experimental')
        self.assertEqual(panel.initial(p.values, False)['aspect_ratio'], '32:9')

    def test_safe_aspect_skipped_when_locked(self):
        for key in ('aspect_ratio', 'screen_fit', 'display_mode'):
            with self.subTest(key=key):
                p = self.display_panel()
                p.locked[key] = ('override', p.values[key])
                p.change(1, 1)
                expected = '21:9' if key == 'aspect_ratio' else '32:9'
                self.assertEqual(p.values, dict(p.original, aspect_ratio=expected))

    def test_panel_recovers_before_edit_and_respects_new_choice(self):
        state = self.root / 'out' / 'graphics_state.json'
        state.parent.mkdir()
        graphics.prepare(self.ini, state, deck=True)
        graphics.write_keys(self.ini, {'render_resolution': '4K', 'restart_unconfirmed': '1'})
        graphics.prepare(self.ini, state, restarted=True, deck=True)
        original = panel.initial(graphics.read_ini(self.ini), True)
        panel.save(self.ini, dict(original, render_resolution='900p'), original, False)
        actual, reverted = graphics.prepare(self.ini, state, deck=True)
        self.assertEqual((actual['render_resolution'], reverted), ('900p', False))
        # Failure of the second choice must still restore the last confirmed one.
        self.assertEqual(graphics.prepare(self.ini, state, deck=True)[0]['render_resolution'], '720p')

    def test_first_panel_change_can_be_rolled_back(self):
        original = panel.initial({}, True)
        panel.save(self.ini, dict(original, render_resolution='4K'), original, False)
        state = self.root / 'out' / 'graphics_state.json'
        state.parent.mkdir(exist_ok=True)
        self.assertEqual(graphics.prepare(self.ini, state, deck=True)[0]['render_resolution'], '4K')
        actual, reverted = graphics.prepare(self.ini, state, deck=True)
        self.assertEqual((actual['render_resolution'], reverted), ('720p', True))

    def test_deck_detection_and_opt_out(self):
        env = {'SteamDeck': '1', 'VW_WHOLE_TILES': '0'}
        graphics.apply_launch_defaults(env)
        self.assertEqual(env['VW_DECK'], '1')
        self.assertEqual(env['VW_NATIVE_PREALLOC_UPLOAD'], '1')
        self.assertEqual(env['VW_WHOLE_TILES'], '0')
        env = {'SteamDeck': '1', 'VW_DECK': '0'}
        graphics.apply_launch_defaults(env)
        self.assertNotIn('VW_NATIVE_PREALLOC_UPLOAD', env)
        env = {}
        graphics.apply_launch_defaults(env)
        self.assertEqual(env, {})

    def test_environment_overrides_match_game(self):
        self.assertEqual(panel.overrides({'UO_ECO': '1'})['render_resolution'], ('UO_ECO', '60%'))
        locks = panel.overrides(
            {
                'UO_ECO': '1',
                'VW_RENDER_SCALE': '4K',
                'VW_FPS_LIMIT': '50',
                'VW_VSYNC': '0',
                'VW_ASPECT_RATIO': '16:9',
                'VW_FSR1': '',
            }
        )
        self.assertEqual(locks['render_resolution'], ('VW_RENDER_SCALE', '4K'))
        self.assertEqual(locks['fps_limit'][1], '50')
        self.assertEqual(locks['vsync'][1], 'Off')
        self.assertNotIn('fsr1', locks)

    @patch.object(steam, 'running', return_value=False)
    @patch.object(steam, 'artwork', return_value={'cover': b'new', 'hero': b'new'})
    def test_failed_steam_install_preserves_art_and_library(self, art, running):
        library = self.root / 'shortcuts.vdf'
        old = b'\0shortcuts\0\x08\x08'
        library.write_bytes(old)
        uid, _ = steam.shortcut(old, 'Game', ['/game'], '')
        grid = self.root / 'grid'
        grid.mkdir()
        cover = grid / f'{uid}p.jpg'
        cover.write_bytes(b'original')
        real = steam.atomic_write

        def disk_full(path, data):
            if failing_file == 'artwork' and path.name == f'{uid}_hero.png':
                raise OSError('Full volume')
            if failing_file == 'library' and path == library:
                self.assertTrue((grid / f'{uid}_hero.png').exists())
                raise OSError('Full volume')
            real(path, data)

        for failing_file in ('artwork', 'library'):
            with self.subTest(failing_file=failing_file):
                with patch.object(steam, 'atomic_write', side_effect=disk_full), self.assertRaises(OSError):
                    steam.install(self.root, 'Game', ['/game'], self.root, None)
                self.assertEqual(library.read_bytes(), old)
                self.assertEqual(cover.read_bytes(), b'original')
                self.assertEqual(list(grid.iterdir()), [cover])

    def test_all_port_choices(self):
        self.assertEqual(set(panel.RES), set(graphics.RESOLUTIONS))
        self.assertEqual(panel.resolution('4K', '16:10'), '3840 × 2400')
        self.assertEqual(panel.resolution('0.6', '16:10'), '1152 × 720')
        self.assertEqual(panel.resolution('1440p', '16:10'), '2560 × 1600')
        self.assertEqual(panel.resolution('native', '21:9'), '2560 × 1080')
        self.assertEqual(panel.resolution('native', '32:9'), '3840 × 1080')
        self.assertEqual(panel.initial({}, False)['aspect_ratio'], '16:9')
        self.assertEqual(panel.initial({}, True)['aspect_ratio'], '16:10')

    def test_save_shared_values_and_leave_other_keys(self):
        self.ini.write_text('deck_eco=1\nrender_resolution=native\ntext_language=japanese\ncustom=3\n')
        original = panel.initial(graphics.read_ini(self.ini), True)
        self.assertEqual(original['render_resolution'], '0.6')
        panel.save(self.ini, dict(original, render_resolution='4K', anime4k='2'), original, False)
        values = graphics.read_ini(self.ini)
        self.assertNotIn('deck_eco', values)
        self.assertEqual(values['custom'], '3')
        self.assertEqual(values['text_language'], 'japanese')
        self.assertEqual(values['anime4k'], '2')
        actual, _ = graphics.prepare(self.ini, self.root / 'state.json', deck=True)
        self.assertEqual(actual['render_resolution'], '4K')

    def test_existing_shortcut_preserves_steam_assigned_id(self):
        raw = b'\0shortcuts\0\x08\x08\x08'
        command = ['/path with spaces/uo-deck']
        uid, raw = steam.shortcut(raw, 'Game', command, 'icon')
        steam_id = 4090264204
        raw = raw.replace(uid.to_bytes(4, 'little'), steam_id.to_bytes(4, 'little'))
        self.assertEqual(steam.shortcut(raw, 'Game', command, 'icon'), (steam_id, raw))
        _, more = steam.shortcut(raw, 'New Game', ['/another/game'], '')
        self.assertEqual(steam.shortcuts(more)[0]['0'], steam.shortcuts(raw)[0]['0'])
        self.assertTrue(more.endswith(b'\x08\x08\x08'))

    def test_invalid_vdf_and_collisions_leave_original_untouched(self):
        for raw in (b'', b'\0shortcuts\0\x04invalid', b'\0shortcuts\0\0one\0'):
            with self.assertRaises(ValueError):
                steam.shortcut(raw, 'Game', ['/game'], '')
        _, raw = steam.shortcut(b'\0shortcuts\0\x08\x08', 'Game', ['/first'], '')
        with self.assertRaises(ValueError):
            steam.shortcut(raw, 'Game', ['/second'], '')

    @patch.object(steam, 'artwork', return_value={name: b'picture' for name in steam.SLOTS})
    @patch.object(steam, 'running', return_value=True)
    def test_install_only_when_closed_then_update_art_live(self, running, artwork):
        args = (self.root, 'Game', ['/game'], self.root, self.root)
        file = self.root / 'shortcuts.vdf'
        file.write_bytes(b'\0shortcuts\0\x08\x08')
        with self.assertRaises(ValueError):
            steam.install(*args)
        self.assertFalse(artwork.called)
        running.return_value = False
        uid, count = steam.install(*args)
        self.assertEqual(count, 5)
        self.assertTrue(list(self.root.glob('vw-backups/*/shortcuts.vdf')))
        saved = file.read_bytes()
        running.return_value = True
        hero = self.root / 'grid' / f'{uid}_hero.png'
        hero.write_bytes(b'old')
        self.assertEqual(steam.install(*args), (uid, 5))
        self.assertEqual(file.read_bytes(), saved)
        self.assertEqual(hero.read_bytes(), b'picture')
        self.assertEqual(next(self.root.glob('vw-backups/*/*_hero.png')).read_bytes(), b'old')
        self.assertEqual(len(list((self.root / 'grid').iterdir())), 5)
