# SPDX-License-Identifier: GPL-2.0-or-later
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

import paths
sys.path.insert(0, str(paths.ROOT))
sys.path.insert(0, str(paths.ROOT / 'launcher'))
import vw_launcher  # noqa: E402
import run


class PortableSettings(unittest.TestCase):
    """launcher.json keeps the game folders relative to the program, so a moved copy still works."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.program = Path(self.temp.name).resolve() / 'Program'
        self.data = self.program / 'data'
        frozen = mock.patch.object(vw_launcher, 'FROZEN', True)
        frozen.start()
        self.addCleanup(frozen.stop)
        here = mock.patch.object(vw_launcher, 'HERE', self.program)
        here.start()
        self.addCleanup(here.stop)

    def test_unresolved_save_transaction_blocks_play_and_switch_import(self):
        import save_transaction
        user = self.program / 'custom'
        work = save_transaction.title_dir(user).with_name('.CUSA36381-import')
        work.mkdir(parents=True)
        tk = mock.MagicMock()
        with mock.patch.dict(sys.modules, tkinter=tk), mock.patch.dict(os.environ, VW_USER_DIR=str(user)), \
                mock.patch.object(sys, 'argv', ['launcher', '--play', '--skip-update-check']), \
                mock.patch.object(vw_launcher, 'tk_root'), mock.patch.object(vw_launcher, 'run_role') as run, \
                mock.patch.object(vw_launcher, 'check_game', return_value=(True, '')), \
                mock.patch.object(vw_launcher, 'load_settings', return_value={'game_dir': str(self.program), 'english_mode': 1}), \
                mock.patch('switch_save.switch_files') as scan:
            with self.assertRaises(SystemExit) as result:
                vw_launcher.main('unicorn')
            self.assertEqual(result.exception.code, 1)
            with mock.patch.object(sys, 'argv', ['launcher', '--run']), self.assertRaises(SystemExit) as direct:
                vw_launcher.main('unicorn')
            self.assertEqual(direct.exception.code, 1)
            self.assertEqual(vw_launcher.import_switch_saves(self.data, self.program), 1)
            run.assert_not_called()
            scan.assert_not_called()
            self.assertEqual(tk.messagebox.showerror.call_count, 3)
            self.assertTrue(work.exists())

    def test_switch_progress_replacement_requires_opt_in(self):
        import save_transaction
        from test_switch_save import global_data, switch_global, switch_save

        source = self.program / 'switch'
        source.mkdir(parents=True)
        (source / 'UCSAVEFILE01.DAT').write_bytes(switch_save(1))
        (source / 'UCGLOBALDATA.DAT').write_bytes(switch_global())
        desktop = global_data()
        desktop[0x3C], desktop[0x4C0] = 5, 7
        for answer in (None, False, True):
            user = self.data / str(answer)
            title = save_transaction.title_dir(user)
            index = title / save_transaction.GLOBAL
            index.parent.mkdir(parents=True)
            index.write_bytes(desktop)
            tk = mock.MagicMock()
            tk.messagebox.askyesnocancel.return_value = answer
            tk.messagebox.askokcancel.return_value = True
            with self.subTest(answer=answer), mock.patch.dict(sys.modules, tkinter=tk), \
                    mock.patch.dict(os.environ, VW_USER_DIR=str(user)), mock.patch.object(vw_launcher, 'tk_root'):
                self.assertEqual(vw_launcher.import_switch_saves(self.data, source), 0)
                tk.messagebox.askyesnocancel.assert_called_once()
                self.assertEqual((title / 'SAVEDATA1' / 'UCSAVEFILE.DATA').exists(), answer is not None)
                result = index.read_bytes()
                self.assertEqual((result[0x3C], result[0x4C0]), (1, 2) if answer else (5, 7))

    def test_windows_pending_replacement_is_never_relaunched(self):
        import updates
        target = self.program.parent / 'installed'
        target.mkdir()
        self.program.mkdir()
        (target / 'game.exe').write_text('old')
        (self.program / 'game.exe').write_text('new')
        child = mock.Mock()
        child.wait.return_value = 17
        pending = updates.StartupPending(child, target / '.update-old')
        with mock.patch.object(updates, 'launch_checked', side_effect=pending) as launch, \
                mock.patch.object(vw_launcher.subprocess, 'Popen') as start, \
                mock.patch.object(vw_launcher, 'tk_root') as dialog:
            self.assertEqual(vw_launcher.finish_update(vw_launcher.GAMES['unicorn'], target), 17)
        launch.assert_called_once()
        start.assert_not_called()
        dialog.assert_not_called()
        self.assertEqual((target / 'game.exe').read_text(), 'new')
        self.assertEqual((target / '.update-old/original/game.exe').read_text(), 'old')

    def test_appimage_replacement_skips_completed_actions(self):
        import updates
        self.data.mkdir(parents=True)
        app = self.program / 'game.AppImage'
        app.write_text('old')
        child = mock.Mock()
        child.wait.return_value = 0
        argv = ['launcher', '--mods', '--choose-game', '--after', '42', '--safe-mode']
        with mock.patch.object(sys, 'argv', argv), mock.patch.dict(os.environ, APPIMAGE=str(app), VW_UPDATES='1'), \
                mock.patch.multiple(vw_launcher, WINDOWS=False, ask_update=lambda *a: 'update',
                                    download_update=lambda g, r, path: path.write_text('new')), \
                mock.patch.multiple(updates, fetch_releases=lambda: [], pick_release=lambda *a: {'url': 'x/app'}), \
                mock.patch.object(updates, 'launch_checked', return_value=child) as launch, \
                self.assertRaises(SystemExit):
            vw_launcher.check_for_update(vw_launcher.GAMES['unicorn'], self.data, {})
        self.assertEqual(launch.call_args.args[0], [str(app), '--safe-mode', '--play'])

    def test_choose_game_restores_overrides_before_setup(self):
        import graphics_options
        self.data.mkdir(parents=True)
        normal = dict(VW_MODS_ENABLED='1', VW_PATCHES='mine', VW_CONFIG=str(self.data / 'vw.ini'),
                      VW_VARIABLE_FPS='1', VW_RENDER_SCALE='2')
        with mock.patch.dict(os.environ, normal, clear=True), \
                mock.patch.object(sys, 'argv', ['launcher', '--choose-game', '--after', '42']), \
                mock.patch.object(vw_launcher, 'wait_for', return_value=True), \
                mock.patch.object(vw_launcher, 'choose_game', return_value=None) as choose, \
                self.assertRaises(SystemExit):
            os.environ['VW_SAFE_MODE'] = '1'
            graphics_options.safe_launch(os.environ, self.data / 'out')
            def inspect(*args, **kwargs):
                self.assertEqual(dict(os.environ), normal)
            choose.side_effect = inspect
            vw_launcher.main('unicorn')
        choose.assert_called_once()

    def test_unconfirmed_parent_exit_blocks_windows_installation(self):
        argv = ['launcher', '--finish-update', str(self.program), '--after', '123']
        with mock.patch.object(sys, 'argv', argv), mock.patch.object(vw_launcher, 'WINDOWS', True), \
                mock.patch.object(vw_launcher, 'wait_for', return_value=False), \
                mock.patch.object(vw_launcher, 'finish_update', return_value=0) as finish, \
                mock.patch.dict(sys.modules, tkinter=mock.MagicMock()), \
                mock.patch.object(vw_launcher, 'tk_root'), self.assertRaises(SystemExit) as result:
            vw_launcher.main('unicorn')
        finish.assert_not_called()
        self.assertEqual(result.exception.code, 1)

    def test_failure_uses_this_runs_rotated_log_even_if_another_run_starts(self):
        logs = self.data / 'logs'
        logs.mkdir(parents=True)
        log = logs / 'run-1.log'
        log.write_text('Exit code 23')
        log.with_suffix('.log.1').write_text('GPU crash: the graphics device was lost (vkQueuePresentKHR).')
        (logs / 'run-2.log').write_text('Unrelated')
        (self.data / 'last_run.log').write_text('Unrelated')
        tk = mock.MagicMock()
        with mock.patch.dict(sys.modules, tkinter=tk), mock.patch.object(vw_launcher, 'tk_root'), \
                mock.patch.object(vw_launcher, 'export_diagnostics') as export:
            vw_launcher.report_failure(vw_launcher.GAMES['unicorn'], self.data, 23, log=log)
            self.assertIn('Safe launch', tk.messagebox.askyesnocancel.call_args.args[1])
            self.assertEqual(export.call_args.kwargs['log'], log)
            export.reset_mock()
            vw_launcher.report_failure(vw_launcher.GAMES['unicorn'], self.data, 23, log=None)
            export.assert_not_called()
            self.assertNotIn('Safe launch', tk.messagebox.showerror.call_args.args[1])

    def test_windows_update_cannot_relaunch_unresolved_install(self):
        target = self.program.parent / 'installed'
        backup = target / '.update-old/original'
        backup.mkdir(parents=True)
        (backup / 'game.exe').write_text('old')
        self.program.mkdir()
        (self.program / 'game.exe').write_text('new')
        with mock.patch.object(vw_launcher.subprocess, 'Popen') as start, \
                mock.patch.object(vw_launcher, 'tk_root'), \
                mock.patch.dict(sys.modules, {'tkinter': mock.MagicMock()}):
            self.assertEqual(vw_launcher.finish_update(vw_launcher.GAMES['unicorn'], target), 1)
            start.assert_not_called()
        self.assertEqual((backup / 'game.exe').read_text(), 'old')

    def test_windows_crash_after_spawn_restores_before_retry(self):
        target = self.program.parent / 'installed'
        target.mkdir()
        self.program.mkdir()
        name = Path(sys.executable).name
        (target / name).write_text('old')
        (self.program / name).write_text('new')
        seen = []

        def start(command, **kwargs):
            self.assertIn('--skip-update-check', command)
            seen.append(Path(command[0]).read_text())
            return mock.Mock(poll=lambda: 23)

        with mock.patch.object(vw_launcher.subprocess, 'Popen', start), \
                mock.patch.object(vw_launcher, 'tk_root'), \
                mock.patch.dict(sys.modules, {'tkinter': mock.MagicMock()}):
            self.assertEqual(vw_launcher.finish_update(vw_launcher.GAMES['unicorn'], target), 0)
        self.assertEqual(seen, ['new', 'old'])
        self.assertFalse((target / '.update-old').exists())

    def test_windows_relaunch_failure_retries_only_after_restoration(self):
        target = self.program.parent / 'installed'
        target.mkdir()
        self.program.mkdir()
        name = Path(sys.executable).name
        (target / name).write_text('old')
        (self.program / name).write_text('new')
        seen = []

        def start(command, **kwargs):
            seen.append(Path(command[0]).read_text())
            if len(seen) == 1:
                raise OSError('failed to start')

        with mock.patch.object(vw_launcher.subprocess, 'Popen', start), \
                mock.patch.object(vw_launcher, 'tk_root'), \
                mock.patch.dict(sys.modules, {'tkinter': mock.MagicMock()}):
            self.assertEqual(vw_launcher.finish_update(vw_launcher.GAMES['unicorn'], target), 0)
        self.assertEqual(seen, ['new', 'old'])

    @unittest.skipUnless(sys.platform == 'linux', 'Linux AppImage update')
    def test_appimage_update_transfers_child_status_across_volumes(self):
        import updates
        shared = Path('/dev/shm')
        self.program.mkdir()
        if not os.access(shared, os.W_OK) or shared.stat().st_dev == self.program.stat().st_dev:
            self.skipTest('Needs a second writable filesystem')
        app = self.program / 'Game.AppImage'
        app.write_text('old')

        def download(game, release, target):
            target.write_text('#!/bin/sh\n: > "$VW_UPDATE_READY" || exit 42\nexit 23\n')
            return True

        with tempfile.TemporaryDirectory(dir=shared) as source, \
                mock.patch.dict(os.environ, APPIMAGE=str(app), VW_UPDATES='1'), \
                mock.patch.multiple(vw_launcher, ask_update=lambda *args: 'update', download_update=download), \
                mock.patch.multiple(updates, fetch_releases=lambda: [],
                                    pick_release=lambda *args: {'url': 'local/new.AppImage'}):
            with self.assertRaises(SystemExit) as result:
                vw_launcher.check_for_update(vw_launcher.GAMES['unicorn'], Path(source) / 'data', {})
        self.assertEqual(result.exception.code, 23)
        self.assertEqual(list(self.program.iterdir()), [app])

    @unittest.skipUnless(sys.platform == 'linux', 'Linux AppImage update')
    def test_appimage_early_exit_restores_before_continuing(self):
        import updates
        self.program.mkdir()
        app = self.program / 'Game.AppImage'
        app.write_text('old')
        message = mock.MagicMock()

        def download(game, release, target):
            target.write_text('#!/bin/sh\nexit 23\n')
            return True

        with mock.patch.dict(os.environ, APPIMAGE=str(app), VW_UPDATES='1'), \
                mock.patch.dict(sys.modules, tkinter=message), \
                mock.patch.multiple(vw_launcher, ask_update=lambda *args: 'update', download_update=download,
                                    tk_root=mock.MagicMock()), \
                mock.patch.multiple(updates, fetch_releases=lambda: [],
                                    pick_release=lambda *args: {'url': 'local/new.AppImage'}):
            vw_launcher.check_for_update(vw_launcher.GAMES['unicorn'], self.data, {})
        self.assertEqual(app.read_text(), 'old')
        self.assertFalse((self.program / '.Game.AppImage.update-old').exists())
        self.assertIn('23', message.messagebox.showerror.call_args.args[1])

    @unittest.skipUnless(sys.platform == 'linux', 'Linux AppImage update')
    def test_pending_appimage_workspace_blocks_download_and_cleanup(self):
        import updates
        self.data.mkdir(parents=True)
        app = self.program / 'Game.AppImage'
        (self.program / '.Game.AppImage.update-old').mkdir()
        download = self.data / 'update'
        download.mkdir()
        with mock.patch.dict(os.environ, APPIMAGE=str(app), VW_UPDATES='1'), \
                mock.patch.object(updates, 'fetch_releases', return_value=[]) as fetch:
            vw_launcher.check_for_update(vw_launcher.GAMES['unicorn'], self.data, {})
        fetch.assert_not_called()
        self.assertTrue(download.is_dir())

    def test_explicit_setup_cancel_acknowledges_replacement(self):
        marker = self.program.parent / ('ready-' + 'b' * 32)
        with mock.patch.dict(os.environ, VW_UPDATE_READY=str(marker)), \
                mock.patch.object(sys, 'argv', ['launcher', '--choose-game', '--skip-update-check']), \
                mock.patch.dict(sys.modules, tkinter=mock.MagicMock()), \
                mock.patch.object(vw_launcher, 'tk_root'), \
                self.assertRaises(SystemExit) as result:
            sys.modules['tkinter'].filedialog.askdirectory.return_value = ''
            vw_launcher.main('unicorn')
        self.assertEqual(result.exception.code, 0)
        self.assertTrue(marker.exists())

    def test_direct_start_acknowledges_before_handoff_without_leaking_marker(self):
        self.data.mkdir(parents=True)
        marker = self.data / ('ready-' + 'a' * 32)
        settings = {'english_mode': 1, 'game_dir': str(self.data / 'game')}

        def handoff(args, *, report):
            self.assertTrue(marker.is_file())
            self.assertNotIn('VW_UPDATE_READY', os.environ)
            return 0

        with mock.patch.dict(os.environ, VW_UPDATE_READY=str(marker)), \
                mock.patch.object(sys, 'argv', ['launcher', '--play', '--skip-update-check']), \
                mock.patch.object(vw_launcher, 'load_settings', return_value=settings), \
                mock.patch.object(vw_launcher, 'check_game', return_value=(True, '')), \
                mock.patch.object(vw_launcher, 'end_leftover_game'), \
                mock.patch.object(vw_launcher, 'run_role', side_effect=handoff) as run, \
                self.assertRaises(SystemExit):
            vw_launcher.main('unicorn')
        run.assert_called_once()

    def test_skip_update_check_is_one_launch_only(self):
        import updates
        self.data.mkdir(parents=True)
        settings = {'english_mode': 1, 'game_dir': str(self.data / 'game'), 'skipped_update': 'v1.2.3'}
        ini = self.data / 'vw.ini'
        ini.write_text('check_updates=1\n')
        with mock.patch.dict(os.environ, VW_UPDATES='1', APPIMAGE=str(self.program / 'game.AppImage')), \
                mock.patch.object(vw_launcher, 'data_dir', return_value=self.data), \
                mock.patch.object(vw_launcher, 'load_settings', return_value=settings), \
                mock.patch.object(vw_launcher, 'check_game', return_value=(True, '')), \
                mock.patch.object(vw_launcher, 'end_leftover_game'), \
                mock.patch.object(vw_launcher, 'run_role', return_value=0), \
                mock.patch.object(updates, 'fetch_releases', return_value=[]) as fetch:
            for args, calls in [(['--play', '--skip-update-check'], 0), (['--play'], 1)]:
                with mock.patch.object(sys, 'argv', ['launcher', *args]), self.assertRaises(SystemExit) as result:
                    vw_launcher.main('unicorn')
                self.assertEqual(result.exception.code, 0)
                self.assertEqual(fetch.call_count, calls)
                self.assertNotIn('--skip-update-check', os.environ['VW_START_COMMAND'])
        self.assertEqual(ini.read_text(), 'check_updates=1\n')
        self.assertEqual(settings['skipped_update'], 'v1.2.3')

    def written(self):
        return json.loads((self.data / 'launcher.json').read_text(encoding='utf-8'))

    def test_folders_inside_the_program_are_saved_relative(self):
        vw_launcher.save_settings(self.data, {'game_dir': str(self.data / 'game'),
                                              'source_dir': str(self.data / 'game' / 'CUSA36381'),
                                              'dump': 'english'})
        self.assertEqual(self.written(), {'game_dir': 'data/game', 'source_dir': 'data/game/CUSA36381',
                                          'dump': 'english'})

    def test_other_folders_stay_absolute(self):
        elsewhere = str(Path(self.temp.name).resolve() / 'Dump' / 'CUSA36381')
        vw_launcher.save_settings(self.data, {'source_dir': elsewhere})
        self.assertEqual(self.written(), {'source_dir': elsewhere})

    def test_relative_folders_are_read_from_the_program_folder(self):
        self.data.mkdir(parents=True)
        # Both spellings: what the launcher writes and what a hand edit gives.
        (self.data / 'launcher.json').write_text(
            json.dumps({'game_dir': 'data/game', 'source_dir': './data/game'}), encoding='utf-8')
        settings = vw_launcher.load_settings(self.data)
        self.assertEqual(Path(settings['game_dir']), self.program / 'data' / 'game')
        self.assertEqual(Path(settings['source_dir']), self.program / 'data' / 'game')
        self.assertTrue(Path(settings['game_dir']).is_absolute())

    def test_nested_data_override_paths_are_relative_to_program(self):
        with mock.patch.dict(os.environ, {'VW_DATA_DIR': 'profiles/data', 'APPIMAGE': ''}):
            data = vw_launcher.data_dir(vw_launcher.GAMES['unicorn'])
            folder = data / 'game'
            vw_launcher.save_settings(data, {'game_dir': str(folder)})
            stored = json.loads((data / 'launcher.json').read_text(encoding='utf-8'))
            self.assertEqual(stored, {'game_dir': 'profiles/data/game'})
            self.assertEqual(vw_launcher.load_settings(data)['game_dir'], str(folder))

    def test_nested_data_override_migrates_same_layout(self):
        game_info = vw_launcher.GAMES['unicorn']
        with mock.patch.dict(os.environ, {'VW_DATA_DIR': 'profiles/data', 'APPIMAGE': '', 'VW_INSTALL': '1'}):
            data = vw_launcher.data_dir(game_info)
            suffix = Path('profiles/data/game')
            old = self.program.with_name('Old') / suffix
            local = self.program / suffix
            data.mkdir(parents=True)
            config = data / 'launcher.json'
            config.write_text(json.dumps({'game_dir': str(old), 'source_dir': str(old)}), encoding='utf-8')
            with mock.patch.object(vw_launcher, 'check_game', return_value=(True, '')):
                settings = vw_launcher.load_settings(data, game_info)
            self.assertEqual(Path(settings['game_dir']), local)
            self.assertEqual(json.loads(config.read_text(encoding='utf-8')),
                             {'game_dir': suffix.as_posix(), 'source_dir': suffix.as_posix()})

    def test_round_trip_does_not_change_the_file(self):
        vw_launcher.save_settings(self.data, {'game_dir': str(self.data / 'game')})
        before = self.written()
        vw_launcher.save_settings(self.data, vw_launcher.load_settings(self.data))
        self.assertEqual(self.written(), before)

    def test_existing_absolute_config_migrates_to_valid_local_install(self):
        old = self.program.with_name('Old') / 'data' / 'game'
        local = self.data / 'game'
        dump = str(self.program.with_name('External') / 'CUSA36381')
        self.data.mkdir(parents=True)
        (self.data / 'launcher.json').write_text(
            json.dumps({'game_dir': str(old), 'source_dir': dump, 'english_mode': 1}), encoding='utf-8')
        with mock.patch.dict(os.environ, {'VW_INSTALL': '1'}), \
                mock.patch.object(vw_launcher, 'check_game', return_value=(True, '')) as validate:
            settings = vw_launcher.load_settings(self.data, vw_launcher.GAMES['unicorn'])
            validate.assert_called_once_with(vw_launcher.GAMES['unicorn'], local)
            self.assertEqual(vw_launcher.load_settings(self.data, vw_launcher.GAMES['unicorn']), settings)
            self.assertEqual(validate.call_count, 1)
        self.assertEqual(settings['game_dir'], str(local))
        self.assertEqual(self.written(), {'game_dir': 'data/game', 'source_dir': dump, 'english_mode': 1})

    def test_invalid_local_install_leaves_legacy_config_untouched(self):
        old = self.program.with_name('Old') / 'data' / 'game'
        self.data.mkdir(parents=True)
        config = {'game_dir': str(old)}
        (self.data / 'launcher.json').write_text(json.dumps(config), encoding='utf-8')
        with mock.patch.dict(os.environ, {'VW_INSTALL': '1'}), \
                mock.patch.object(vw_launcher, 'check_game', return_value=(False, '')):
            self.assertEqual(vw_launcher.load_settings(self.data, vw_launcher.GAMES['unicorn']), config)
        self.assertEqual(self.written(), config)

    def test_external_game_path_is_not_redirected_to_portable_copy(self):
        external = str(self.program.with_name('External') / 'CUSA36381')
        vw_launcher.save_settings(self.data, {'game_dir': external})
        with mock.patch.object(vw_launcher, 'check_game') as validate:
            settings = vw_launcher.load_settings(self.data, vw_launcher.GAMES['unicorn'])
        validate.assert_not_called()
        self.assertEqual(settings['game_dir'], external)

    def test_appimage_anchors_relative_paths_outside_the_mount(self):
        class BeforeChdir(Exception):
            pass

        mounted_exe = self.program.with_name('Mount') / 'usr' / 'bin' / 'Unicorn Overlord'
        env = {'APPIMAGE': str(self.program / 'Unicorn.AppImage'),
               'VW_GAME_DIR': 'data/game', 'VW_DATA_DIR': 'data'}
        with mock.patch.dict(os.environ, env), mock.patch.object(sys, 'argv', ['run.py']), \
                mock.patch.object(sys, 'frozen', True, create=True), \
                mock.patch.object(sys, 'executable', str(mounted_exe)), \
                mock.patch.object(run.os, 'chdir', side_effect=BeforeChdir):
            self.assertEqual(vw_launcher.data_dir(vw_launcher.GAMES['unicorn']), self.data)
            with self.assertRaises(BeforeChdir):
                run.main()
            self.assertEqual(Path(os.environ['VW_DATA_DIR']), self.data)
            self.assertEqual(Path(os.environ['VW_GAME_DIR']), self.data / 'game')

    def test_unreadable_file_gives_no_settings(self):
        self.data.mkdir(parents=True)
        (self.data / 'launcher.json').write_text('[1, 2]', encoding='utf-8')
        self.assertEqual(vw_launcher.load_settings(self.data), {})

    def test_source_tree_keeps_paths_as_they_are(self):
        with mock.patch.object(vw_launcher, 'FROZEN', False):
            vw_launcher.save_settings(self.data, {'game_dir': str(self.data / 'game')})
            self.assertEqual(self.written(), {'game_dir': str(self.data / 'game')})

    def test_skip_launcher_setting_and_cli_override(self):
        import launch_panel
        self.data.mkdir(parents=True)
        (self.data / 'vw.ini').write_text('skip_launcher=1\n', encoding='utf-8')
        tk = mock.MagicMock()

        def run_main(argv, panel_choice=True):
            with mock.patch.dict(sys.modules, tkinter=tk), \
                    mock.patch.dict(os.environ, {}, clear=False), \
                    mock.patch.object(sys, 'argv', argv), \
                    mock.patch.object(vw_launcher, 'tk_root'), \
                    mock.patch.object(vw_launcher, 'end_leftover_game'), \
                    mock.patch.object(vw_launcher, 'recover_saves'), \
                    mock.patch.object(vw_launcher, 'check_game', return_value=(True, '')), \
                    mock.patch.object(vw_launcher, 'load_settings',
                                      return_value={'game_dir': str(self.program), 'english_mode': 1}), \
                    mock.patch.object(launch_panel, 'show', return_value=panel_choice) as show, \
                    mock.patch.object(vw_launcher, 'run_role', return_value=0) as run_role:
                with self.assertRaises(SystemExit) as result:
                    vw_launcher.main('unicorn')
                return result.exception.code, show, run_role

        code, show, run_role = run_main(['launcher', '--skip-update-check'])
        self.assertEqual(code, 0)
        show.assert_not_called()
        run_role.assert_called_once()

        code, show, run_role = run_main(['launcher', '--skip-update-check', '--launcher'])
        self.assertEqual(code, 0)
        show.assert_called_once()
        run_role.assert_called_once()

    def test_download_update_skips_network_errors_without_blocking_dialog(self):
        import http.client
        import time
        import updates

        release = {
            'tag': 'v1.9.4',
            'url': 'https://example.invalid/v1.9.4/Unicorn-Overlord-PC-windows.zip',
            'sums_url': 'https://example.invalid/v1.9.4/SHA256SUMS',
            'size': 1024,
        }
        for exc, expect_warning in [
            (OSError('connection timed out'), False),
            (http.client.IncompleteRead(b'part'), False),
            (ValueError('the download does not match SHA256SUMS'), True),
        ]:
            with self.subTest(exc=type(exc).__name__):
                tk = mock.MagicMock()
                tk.TclError = RuntimeError
                win = tk.Toplevel.return_value
                destroyed = {'value': False}
                scheduled = []

                def destroy():
                    destroyed['value'] = True

                def wait_window():
                    if destroyed['value']:
                        raise tk.TclError('bad window path name')
                    while not destroyed['value']:
                        pending = list(scheduled)
                        scheduled.clear()
                        for fn in pending:
                            fn()
                        if not destroyed['value']:
                            time.sleep(0.005)

                win.destroy.side_effect = destroy
                win.after.side_effect = lambda _ms, fn: scheduled.append(fn)
                win.wait_window.side_effect = wait_window
                with mock.patch.dict(sys.modules, tkinter=tk), \
                        mock.patch.object(vw_launcher, 'tk_root', return_value=tk.Tk.return_value), \
                        mock.patch.object(updates, 'fetch_text',
                                          return_value=('a' * 64) + '  Unicorn-Overlord-PC-windows.zip\n'), \
                        mock.patch.object(updates, 'download', side_effect=exc):
                    ok = vw_launcher.download_update(vw_launcher.GAMES['unicorn'], release, self.data / 'out.zip')
                self.assertFalse(ok)
                tk.messagebox.showerror.assert_not_called()
                if expect_warning:
                    tk.messagebox.showwarning.assert_called_once()
                else:
                    tk.messagebox.showwarning.assert_not_called()

    def test_download_update_skip_returns_immediately_while_blocked(self):
        import threading
        import updates

        release = {
            'tag': 'v1.9.4',
            'url': 'https://example.invalid/v1.9.4/Unicorn-Overlord-PC-windows.zip',
            'sums_url': 'https://example.invalid/v1.9.4/SHA256SUMS',
            'size': 1024,
        }
        blocked = threading.Event()
        entered = threading.Event()
        self.addCleanup(blocked.set)

        def slow_fetch(_url):
            entered.set()
            blocked.wait(5.0)
            return ''

        tk = mock.MagicMock()
        tk.TclError = RuntimeError
        win = tk.Toplevel.return_value
        cancel_cmd = {}

        def capture_button(_parent, **kwargs):
            if kwargs.get('text') == 'Skip update':
                cancel_cmd['fn'] = kwargs['command']
            return mock.MagicMock()

        tk.ttk.Button.side_effect = capture_button

        def wait_window():
            self.assertTrue(entered.wait(2.0))
            cancel_cmd['fn']()

        win.wait_window.side_effect = wait_window
        with mock.patch.dict(sys.modules, tkinter=tk), \
                mock.patch.object(vw_launcher, 'tk_root', return_value=tk.Tk.return_value), \
                mock.patch.object(updates, 'fetch_text', side_effect=slow_fetch):
            ok = vw_launcher.download_update(vw_launcher.GAMES['unicorn'], release, self.data / 'out.zip')
        self.assertFalse(ok)
        self.assertFalse(blocked.is_set())
        tk.messagebox.showerror.assert_not_called()
        tk.messagebox.showwarning.assert_not_called()

    def test_direct_launch_and_leftover_prompt_confirm_updater_ready(self):
        self.data.mkdir(parents=True)
        (self.data / 'vw.ini').write_text('skip_launcher=1\n', encoding='utf-8')
        marker = self.data / ('ready-' + 'a' * 32)
        tk = mock.MagicMock()
        seen = {}

        def check_ready_in_run(_args, report=None):
            seen['run'] = marker.is_file()
            return 0

        with mock.patch.dict(sys.modules, tkinter=tk), \
                mock.patch.dict(os.environ, {'VW_UPDATE_READY': str(marker)}, clear=False), \
                mock.patch.object(sys, 'argv', ['launcher', '--skip-update-check']), \
                mock.patch.object(vw_launcher, 'tk_root'), \
                mock.patch.object(vw_launcher, 'end_leftover_game'), \
                mock.patch.object(vw_launcher, 'recover_saves'), \
                mock.patch.object(vw_launcher, 'check_game', return_value=(True, '')), \
                mock.patch.object(vw_launcher, 'load_settings',
                                  return_value={'game_dir': str(self.program), 'english_mode': 1}), \
                mock.patch.object(vw_launcher, 'run_role', side_effect=check_ready_in_run):
            with self.assertRaises(SystemExit) as result:
                vw_launcher.main('unicorn')
        self.assertEqual(result.exception.code, 0)
        self.assertTrue(seen.get('run'))

        ready_called = []
        tk = mock.MagicMock()
        tk.messagebox.askyesno.side_effect = lambda *a, **k: (ready_called.append('prompt'), False)[1]
        with mock.patch.dict(sys.modules, tkinter=tk), \
                mock.patch.object(vw_launcher, 'WINDOWS', True), \
                mock.patch.object(vw_launcher, 'tk_root'), \
                mock.patch.object(vw_launcher.subprocess, 'run') as sub:
            sub.return_value.stdout = '"vwport.exe","1234","Console","1","100 K"\n'
            vw_launcher.end_leftover_game(vw_launcher.GAMES['unicorn'], ready=lambda: ready_called.append('ready'))
        self.assertEqual(ready_called, ['ready', 'prompt'])

    def test_windows_update_preserves_launch_mode_arguments(self):
        import updates
        target = self.program.parent / 'installed'
        target.mkdir()
        self.program.mkdir()
        (target / 'game.exe').write_text('old')
        (self.program / 'game.exe').write_text('new')
        with mock.patch.object(updates, 'install') as install:
            def run_install(_src, _dst, data=None, launch=None):
                launch()
            install.side_effect = run_install
            with mock.patch.object(updates, 'launch_checked') as launch:
                self.assertEqual(vw_launcher.finish_update(vw_launcher.GAMES['unicorn'], target, ['--launcher']), 0)
        self.assertEqual(launch.call_args.args[0][-1], '--launcher')

    def test_safe_mode_ignores_corrupt_vw_ini(self):
        self.data.mkdir(parents=True)
        (self.data / 'vw.ini').write_bytes(b'\xff\xfe\xfd')
        tk = mock.MagicMock()
        with mock.patch.dict(sys.modules, tkinter=tk), \
                mock.patch.dict(os.environ, {}, clear=False), \
                mock.patch.object(sys, 'argv', ['launcher', '--safe-mode', '--skip-update-check']), \
                mock.patch.object(vw_launcher, 'tk_root'), \
                mock.patch.object(vw_launcher, 'end_leftover_game'), \
                mock.patch.object(vw_launcher, 'recover_saves'), \
                mock.patch.object(vw_launcher, 'check_game', return_value=(True, '')), \
                mock.patch.object(vw_launcher, 'load_settings',
                                  return_value={'game_dir': str(self.program), 'english_mode': 1}), \
                mock.patch.object(vw_launcher, 'run_role', return_value=0) as run_role:
            with self.assertRaises(SystemExit) as result:
                vw_launcher.main('unicorn')
        self.assertEqual(result.exception.code, 0)
        run_role.assert_called_once()

    def test_failed_download_does_not_persist_skipped_update(self):
        import updates
        self.data.mkdir(parents=True)
        app = self.program / 'game.AppImage'
        app.write_text('old')
        settings = {}
        release = {'tag': 'v1.9.4', 'url': 'https://example.invalid/v1.9.4/app',
                   'sums_url': 'https://example.invalid/v1.9.4/SHA256SUMS', 'size': 10, 'notes': ''}
        with mock.patch.dict(os.environ, APPIMAGE=str(app), VW_UPDATES='1'), \
                mock.patch.multiple(vw_launcher, WINDOWS=False, ask_update=lambda *a: 'update',
                                    download_update=lambda *a: False), \
                mock.patch.multiple(updates, fetch_releases=lambda: [], pick_release=lambda *a: release), \
                mock.patch.object(vw_launcher, 'save_settings') as save_settings:
            vw_launcher.check_for_update(vw_launcher.GAMES['unicorn'], self.data, settings)
        self.assertNotIn('skipped_update', settings)
        save_settings.assert_not_called()


if __name__ == '__main__':
    unittest.main()
