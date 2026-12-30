# SPDX-License-Identifier: GPL-2.0-or-later
import json
from pathlib import Path
import tempfile
import unittest
import zipfile
from paths import ROOT
import diagnostics


class DiagnosticsTests(unittest.TestCase):
    def test_latest_metadata_uses_filename_order_without_reading(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as temp:
            data = Path(temp)
            logs = data / 'logs'
            self.assertEqual(diagnostics.run_summary(data), 'No run logs available')
            self.assertFalse(logs.exists())
            logs.mkdir()
            log = logs / 'run-2.log'
            log.write_bytes(b'x' * 1536)
            (logs / 'run-1.log').touch()
            (logs / 'run-9.log').mkdir()
            (logs / 'run-z.bad.log').touch()
            self.assertEqual(diagnostics.latest_run(data), log)
            with patch.object(Path, 'open', side_effect=AssertionError):
                summary = diagnostics.run_summary(data)
            self.assertIn('Log size: 1.5 KiB', summary)
            self.assertIn('System summary: Unavailable', summary)
            log.with_suffix('.json').write_text('private')
            with patch.object(Path, 'open', side_effect=AssertionError):
                self.assertIn('System summary: Available', diagnostics.run_summary(data))
            with patch.object(Path, 'iterdir', side_effect=PermissionError(temp)):
                self.assertEqual(diagnostics.run_summary(data), 'No run logs available')

    def test_latest_metadata_skips_links(self):
        with tempfile.TemporaryDirectory() as temp:
            data = Path(temp)
            logs = data / 'logs'
            logs.mkdir()
            log = logs / 'run-1.log'
            log.touch()
            try:
                (logs / 'run-2.log').symlink_to(log)
                log.with_suffix('.json').symlink_to(log)
                (data / 'other').mkdir()
                (data / 'other/logs').symlink_to(logs, target_is_directory=True)
            except OSError:
                self.skipTest('Symlinks unavailable')
            self.assertEqual(diagnostics.latest_run(data), log)
            self.assertIn('Unavailable', diagnostics.run_summary(data))
            self.assertIsNone(diagnostics.latest_run(data / 'other'))

    def test_export_only_selected_run_redacts_paths_and_preserves_fault(self):
        with tempfile.TemporaryDirectory() as temp:
            data = Path(temp)
            logs = data / 'logs'
            logs.mkdir()
            log = logs / 'run-20261018-040000-unique.log'
            log.write_text(f'Game: {data}/game\nFault C:\\Users\\Alice\\game at guest+0x123\n')
            log.with_suffix('.log.1').write_text('/home/Bob/old\n')
            diagnostics.write_summary(log, {'port_version': 'abc123', 'graphics': {'render_resolution': 'native'}})
            (data / 'secret.key').write_text('do not include')
            files = diagnostics.support_files(log, data)
            destination = data / 'support.zip'
            diagnostics.export_archive(destination, files)
            with zipfile.ZipFile(destination) as archive:
                self.assertEqual(set(archive.namelist()), {'run.log', 'previous.log', 'system.json'})
                text = '\n'.join(archive.read(n).decode() for n in archive.namelist())
            for private in ('Alice', 'Bob', str(data), 'do not include'):
                self.assertNotIn(private, text)
            self.assertIn('guest+0x123', text)
            self.assertIn('abc123', text)

    def test_local_exports_are_unique_and_failed_exports_leave_no_zip(self):
        with tempfile.TemporaryDirectory() as temp:
            data = Path(temp)
            first = diagnostics.export_local(data, {'run.log': 'first'})
            second = diagnostics.export_local(data, {'run.log': 'second'})
            self.assertEqual(first.parent, data / 'diagnostics')
            self.assertNotEqual(first, second)
            with zipfile.ZipFile(first) as archive:
                self.assertEqual(archive.read('run.log'), b'first')
            with self.assertRaises(ValueError):
                diagnostics.export_local(data, {'secret': 'ignored'})
            self.assertEqual(set(first.parent.iterdir()), {first, second})

    def test_rejects_files_outside_logs_and_symlinks(self):
        with tempfile.TemporaryDirectory() as temp:
            data = Path(temp)
            (data / 'logs').mkdir()
            outside = data / 'run-secret.log'
            outside.write_text('secret')
            with self.assertRaises(ValueError):
                diagnostics.support_files(outside, data)
            link = data / 'logs' / 'run-link.log'
            try:
                link.symlink_to(outside)
            except OSError:
                return  # Windows without symlink privilege
            with self.assertRaises(ValueError):
                diagnostics.support_files(link, data)

    def test_launch_context_in_export(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as temp:
            data = Path(temp)
            (data / 'logs').mkdir()
            log = data / 'logs/run-1.log'
            log.touch()
            summary = {'renderer': 'native', 'graphics': {'render_resolution': '720p'},
                       'settings': {'fast_forward_toggle': '0', 'vsync': '1'},
                       'launch_options': {'VW_FAST_FORWARD_TOGGLE': '1', 'VW_VSYNC': '0',
                                          'VW_MONO_AUDIO': '1', 'RADV_DEBUG': 'nohiz', 'VW_RENDER_SCALE': '0.6'}}
            env = {'VW_SAFE_UNDO': 'secret rollback data', 'VW_DERIVED': 'VW_MONO_AUDIO',
                   'VW_GAME_DIR': '/private/assets', 'VW_USER_DIR': '/private/saves'}
            with patch.dict(diagnostics.os.environ, env, clear=True):
                diagnostics.write_summary(log, summary)
            exported = diagnostics.support_files(log, data)['system.json']
            context = json.loads(exported)['runtime_context']
            self.assertEqual(context['mode'], 'safe')
            self.assertEqual(context['effective_settings'],
                             dict(renderer='native', render_resolution='0.6', vsync='0',
                                  mono_audio='1', fast_forward_toggle='1', radv_debug='nohiz'))
            self.assertEqual(context['launch_overrides'],
                             dict(VW_FAST_FORWARD_TOGGLE='1', VW_VSYNC='0', RADV_DEBUG='nohiz', VW_RENDER_SCALE='0.6'))
            for value in (env['VW_SAFE_UNDO'], env['VW_GAME_DIR'], env['VW_USER_DIR']):
                self.assertNotIn(value, exported)

    def test_context_rejects_paths_and_unlisted_keys(self):
        context = diagnostics.runtime_context({
            'settings': {'key_map': 'secret', 'renderer': '/home/Alice/game'},
            'graphics': {'save': 'secret'},
            'launch_options': {'VW_GAME_DIR': 'secret', 'VW_PATCHES': 'secret',
                               'RADV_DEBUG': r'C:\Users\Alice\save'}}, {})
        self.assertEqual(context['mode'], 'normal')
        self.assertEqual(context['effective_settings']['fast_forward_toggle'], '0')
        self.assertEqual(context['effective_settings']['renderer'], '<redacted>')
        self.assertNotIn('secret', json.dumps(context))
        self.assertNotIn('Alice', json.dumps(context))

    def test_system_info_is_allowlisted(self):
        info = diagnostics.system_info()
        self.assertEqual(set(info), {'os', 'cpu', 'cpu_threads', 'ram_gib'})
        json.dumps(info)
