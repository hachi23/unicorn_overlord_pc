# SPDX-License-Identifier: GPL-2.0-or-later
import re
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import MagicMock, patch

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

    def test_snapshot_exchange_conflict_requires_separate_confirmation(self):
        import save_exchange
        p = panel.Panel.__new__(panel.Panel)
        p.data, p.window, p.values = self.root, MagicMock(), {}
        p.tabs, p.pages = ['Saves'], [[]]
        tk = MagicMock()
        folder = self.root / 'exchange'
        tk.filedialog.askdirectory.return_value = str(folder)
        with patch.dict(sys.modules, tkinter=tk), patch.dict(panel.os.environ, {}, clear=True):
            p.refresh_saves()
            actions = dict((key, choices) for key, _, choices in p.pages[0])['operation']
            slot = p.user / 'savedata/1/CUSA36381/SAVEDATA0/UCSAVEFILE.DATA'
            slot.parent.mkdir(parents=True)
            slot.write_bytes(b'original')
            p.values['operation'] = next(k for k, v in actions.items() if v == 'Export snapshot (.uosnap)')
            p.save_action()
            snapshot, = folder.glob('*.uosnap')
            self.assertEqual(save_exchange.inspect_snapshot(snapshot)['slots'], ['1/CUSA36381/SAVEDATA0'])
            slot.write_bytes(b'local')
            tk.filedialog.askopenfilename.return_value = str(snapshot)
            p.values['operation'] = next(k for k, v in actions.items() if v == 'Import snapshot (.uosnap)')
            tk.messagebox.askyesno.side_effect = [False, True, False, True, True]
            for expected in (b'local', b'local', b'original'):
                p.save_action()
                self.assertEqual(slot.read_bytes(), expected)
            self.assertEqual(tk.messagebox.askyesno.call_count, 5)

    def test_save_recovery_error_blocks_backup(self):
        import save_transaction
        p = panel.Panel.__new__(panel.Panel)
        p.user, p.window = self.root, MagicMock()
        p.values = dict(operation='backup', slot='-', destination='-', snapshot='-')
        tk = MagicMock()
        with patch.dict(sys.modules, tkinter=tk), patch('save_backup.backup') as backup, \
                patch('save_transaction.recover', side_effect=save_transaction.RecoveryError('blocked')):
            p.save_action()
            backup.assert_not_called()
            tk.messagebox.showerror.assert_called_once()

    def display_panel(self):
        p = panel.Panel.__new__(panel.Panel)
        p.tabs, p.pages, p.page = ['Display'], [panel.DISPLAY], 0
        p.locked = {}
        p.draw = lambda: None
        p.original = panel.initial({'aspect_ratio': '21:9', 'screen_fit': 'stretch',
                                    'render_resolution': '4K', 'fps_limit': '45'}, False)
        p.values = p.original.copy()
        return p

    def access_panel(self, env=None, deck=True):
        tk = MagicMock()
        tk.Toplevel.return_value.winfo_screenwidth.return_value = 1280
        tk.Toplevel.return_value.winfo_screenheight.return_value = 800
        with patch.dict(sys.modules, tkinter=tk), patch.dict(panel.os.environ, env or {}, clear=True), \
                patch.object(steam, 'accounts', return_value=[]), patch.object(panel, 'Pad'), \
                patch.object(panel.Panel, 'refresh_saves'):
            p = panel.Panel(MagicMock(), 'Game', self.root, self.root, [], deck=deck)
        p.switch(0)
        p.key('Prior')
        self.assertEqual(p.tabs[p.page], 'Access')
        self.assertEqual(p.pages[p.page][0], ('mono_audio', 'Mono audio', panel.OFF_ON))
        return p

    def rendered(self, p):
        return [call.kwargs['text'] for call in p.canvas.create_text.call_args_list]

    def test_preset_help_is_distinct_from_safe_launch(self):
        p = self.access_panel()
        p.switch(1)
        for key, hint in [('preset', panel.HINT['preset']), ('safe', 'Safe launch uses temporary')]:
            p.focus = next(i for i, row in enumerate(p.pages[p.page]) if row[0] == key)
            p.canvas.reset_mock()
            p.draw()
            self.assertTrue(any(hint in text for text in self.rendered(p)))

    def test_export_template_uses_current_language_and_cancel_does_nothing(self):
        p = self.access_panel()
        p.values['text_language'] = 'simplified_chinese'
        p.key('Prior')
        p.key('Up')
        p.key('Up')
        p.key('Up')
        p.key('Up')
        self.assertEqual(p.pages[p.page][p.focus][0], 'export_text')
        tk = MagicMock()
        tk.filedialog.askdirectory.side_effect = ['', str(self.root)]
        with patch.dict(sys.modules, tkinter=tk), patch.object(panel.subprocess, 'run') as run, \
                patch.object(p, 'refresh_saves'):
            p.key('Return')
            run.assert_not_called()
            run.return_value.returncode = 0
            p.key('Return')
            self.assertEqual(run.call_args.args[0], ['--export-text', str(self.root / 'Translation template')])
            self.assertEqual(run.call_args.kwargs['env']['VW_TEXT_LANGUAGE'], 'simplified_chinese')

    def test_update_toggle_persists_only_on_play(self):
        def tools(env=None):
            p = self.access_panel(env)
            p.key('Prior')
            p.key('Up')
            p.key('Up')
            p.key('Up')
            self.assertEqual(p.pages[p.page][p.focus][0], 'check_updates')
            return p

        p = tools()
        self.assertEqual(p.values['check_updates'], '1')
        p.key('Left')
        p.cancel()
        self.assertFalse(self.ini.exists())
        p = tools()
        p.key('Right')
        p.values['safe'] = '1'
        p.play()
        self.assertFalse(self.ini.exists())
        self.ini.write_text('preserve=42\n')
        p = tools()
        p.key('Return')
        p.play()
        self.assertEqual(graphics.read_ini(self.ini)['preserve'], '42')
        self.assertEqual(tools().values['check_updates'], '0')
        p = tools()
        p.key('Right')
        p.play()
        p = tools({'VW_UPDATES': '0'})
        self.assertEqual(p.locked['check_updates'], ('VW_UPDATES', 'Off'))
        p.key('Left')
        p.play()
        self.assertEqual(graphics.read_ini(self.ini)['check_updates'], '1')

    def test_skip_launcher_toggle_persists_only_on_play(self):
        def tools():
            p = self.access_panel()
            p.key('Prior')
            p.key('Up')
            p.key('Up')
            self.assertEqual(p.pages[p.page][p.focus][0], 'skip_launcher')
            return p

        p = tools()
        self.assertEqual(p.values['skip_launcher'], '0')
        p.key('Right')
        p.cancel()
        self.assertFalse(self.ini.exists())
        p = tools()
        p.key('Right')
        p.values['safe'] = '1'
        p.play()
        self.assertFalse(self.ini.exists())
        self.ini.write_text('preserve=42\n')
        p = tools()
        p.key('Return')
        p.play()
        saved = graphics.read_ini(self.ini)
        self.assertEqual(saved['preserve'], '42')
        self.assertEqual(saved['skip_launcher'], '1')
        p = tools()
        self.assertEqual(p.values['skip_launcher'], '1')
        p.key('Left')
        p.play()
        self.assertEqual(graphics.read_ini(self.ini)['skip_launcher'], '0')

    def test_diagnostics_focus_and_export(self):
        p = self.access_panel()
        p.command = ['launcher']
        p.key('Prior')
        p.key('Down')
        with patch.object(panel.subprocess, 'run') as run, patch.object(p, 'refresh_saves'):
            p.key('Down')
            self.assertIn('No run logs available', self.rendered(p))
            p.key('Return')
            run.assert_not_called()
            self.assertEqual(p.message, 'No run logs available')
            p.key('Escape')
            self.assertEqual(p.focus, -1)
            self.assertFalse(p.message)
            logs = self.root / 'logs'
            logs.mkdir()
            (logs / 'run-private.log').write_bytes(b'secret')
            p.key('Down')
            p.key('Down')
            p.canvas.reset_mock()
            p.key('Down')
            shown = ' '.join(self.rendered(p))
            self.assertIn('Latest run', shown)
            self.assertIn('Log size: 6 B', shown)
            for private in ('private', 'secret', str(self.root)):
                self.assertNotIn(private, shown)
            self.assertFalse(self.ini.exists())
            run.assert_not_called()
            p.key('Return')
            run.assert_called_once_with(['launcher', '--export-diagnostics'],
                                        env={**panel.os.environ, 'PYINSTALLER_RESET_ENVIRONMENT': '1'})

    def test_access_languages_and_controller_navigation(self):
        p = self.access_panel({'VW_LANGUAGES_DIR': str(self.root / 'missing')})
        header = (paths.ROOT / 'gpu/platform/vw_graphics.h').read_text()
        keys = re.findall(r'"([^"]+)"', header.split('TextLanguages = {')[1].split('}')[0])
        key, label, choices = p.pages[p.page][1]
        self.assertEqual((key, label), ('text_language', 'Text language'))
        self.assertEqual(list(choices), keys)
        self.assertEqual(list(choices.values()), [
            'Game default', 'Japanese', 'Traditional Chinese', 'Simplified Chinese', 'Korean',
            'English', 'Français', 'Español', 'Deutsch', 'Italiano'])
        p.key('Down')
        for language in keys[1:]:
            p.key('Right')
            self.assertEqual(p.values[key], language)
        hints = ' '.join(self.rendered(p))
        for requirement in ('Korean PS4', 'Unicorn_KO.CPK', 'Unicorn_US.CPK or the English patch',
                            'Unicorn_IT.CPK', str(self.root / 'missing')):
            self.assertIn(requirement, hints)
        p.play()
        self.assertEqual(graphics.read_ini(self.ini)[key], 'italian')
        p = self.access_panel()
        p.key('Down')
        p.key('Right')
        p.play()
        self.assertEqual(graphics.read_ini(self.ini)[key], 'auto')

    def test_access_defaults_and_preset(self):
        p = self.access_panel()
        p.switch(1)
        p.change(-2, 1)
        p.play()
        self.assertTrue({'mono_audio', 'text_language'}.isdisjoint(graphics.read_ini(self.ini)))
        p = self.access_panel()
        p.key('Right')
        p.play()
        self.assertNotIn('text_language', graphics.read_ini(self.ini))

    def test_custom_access_preferences(self):
        self.ini.write_text('mono_audio=future\ntext_language=unknown\n')
        p = self.access_panel({'VW_MONO_AUDIO': 'invalid', 'VW_TEXT_LANGUAGE': ''})
        p.key('Down')
        self.assertIn('Custom', self.rendered(p))
        for raw in ('future', 'unknown'):
            self.assertIn(raw, ' '.join(self.rendered(p)))
        p.play()
        saved = graphics.read_ini(self.ini)
        self.assertEqual((saved['mono_audio'], saved['text_language']), ('future', 'unknown'))
        p = self.access_panel()
        p.key('Down')
        p.key('Right')
        p.play()
        self.assertEqual(graphics.read_ini(self.ini)['text_language'], 'auto')

    def test_language_overrides(self):
        for raw, label in [('traditional_chinese', 'Traditional Chinese'), ('future', 'Custom')]:
            self.ini.write_text('text_language=korean\n')
            p = self.access_panel({'VW_TEXT_LANGUAGE': raw})
            p.key('Down')
            p.key('Right')
            self.assertIn(label, self.rendered(p))
            self.assertIn('VW_TEXT_LANGUAGE', ' '.join(self.rendered(p)))
            if label == 'Custom':
                self.assertIn(raw, ' '.join(self.rendered(p)))
            self.assertEqual(p.values['text_language'], 'korean')
            p.play()
            self.assertEqual(graphics.read_ini(self.ini)['text_language'], 'korean')

    def test_mono_audio_persists_across_launches(self):
        self.ini.write_text('custom=3\n')
        p = self.access_panel()
        self.assertEqual(p.values['mono_audio'], '0')
        p.key('Right')
        p.play()
        self.assertEqual(graphics.read_ini(self.ini)['mono_audio'], '1')
        p = self.access_panel(deck=False)
        self.assertEqual(p.values['mono_audio'], '1')
        p.values['show_fps'] = '1'
        p.play()
        p = self.access_panel()
        self.assertEqual(p.values['mono_audio'], '1')
        p.key('Left')
        p.play()
        saved = graphics.read_ini(self.ini)
        self.assertEqual(saved['mono_audio'], '0')
        self.assertEqual(saved['custom'], '3')

    def test_mono_audio_override_locks_without_saving(self):
        for value, label, saved in [('0', 'Off', '1'), ('1', 'On', '0')]:
            self.ini.write_text(f'mono_audio={saved}\n')
            p = self.access_panel({'VW_MONO_AUDIO': value})
            self.assertEqual(p.locked['mono_audio'], ('VW_MONO_AUDIO', label))
            p.key('Return')
            self.assertEqual(p.values['mono_audio'], saved)
            p.play()
            self.assertEqual(graphics.read_ini(self.ini)['mono_audio'], saved)

    def test_mono_audio_override_leaves_missing_preference_unset(self):
        p = self.access_panel({'VW_MONO_AUDIO': '1'})
        p.play()
        self.assertNotIn('mono_audio', graphics.read_ini(self.ini))
        self.assertEqual(panel.initial({}, False)['mono_audio'], '0')
        self.assertNotIn('mono_audio', panel.overrides({'VW_MONO_AUDIO': 'invalid'}))

    def test_access_cancel_and_safe_launch(self):
        self.ini.write_text('mono_audio=1\n')
        for safe in (False, True):
            p = self.access_panel()
            p.key('Right')
            p.key('Down')
            p.key('Right')
            if safe:
                p.values['safe'] = '1'
                p.play()
            else:
                p.cancel()
            self.assertEqual(self.ini.read_text(), 'mono_audio=1\n')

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
