import importlib.util
import json
import sys
import tempfile
import unittest
from unittest.mock import patch
from pathlib import Path

from paths import ROOT

spec = importlib.util.spec_from_file_location('run', ROOT / 'run.py')
run = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run)


class RunLogTest(unittest.TestCase):
    def test_safe_game_handoff_disables_restart_and_restores_normal_environment(self):
        import graphics_options
        from unittest.mock import MagicMock
        with tempfile.TemporaryDirectory() as tmp:
            data = Path(tmp)
            (data / 'eboot.bin').touch()
            ini, state = data / 'vw.ini', data / 'out/graphics_state.json'
            state.parent.mkdir()
            state.write_bytes(b'{"attempt": true}')
            ini.write_bytes(b'restart_unconfirmed=1\r\n')
            normal = dict(VW_DATA_DIR=tmp, VW_GAME_DIR=tmp, VW_CONFIG=str(ini),
                          VW_PROBE=sys.executable, VW_START_COMMAND='launcher', VW_MODS_ENABLED='1',
                          VW_RESTART_COMMAND='stale', VW_VARIABLE_FPS='1', VW_PATCHES='custom')
            log = MagicMock()
            log.path = data / 'run.log'
            def handoff(*args, **kwargs):
                child = dict(run.os.environ)
                self.assertNotIn('VW_RESTART_COMMAND', child)
                self.assertNotIn('VW_SAFE_MODE', child)
                self.assertNotIn('VW_VARIABLE_FPS', child)
                self.assertIn('--choose-game --after', child['VW_CHOOSE_GAME_COMMAND'])
                self.assertEqual(child['VW_MODS_ENABLED'], '0')
                self.assertEqual(child['VW_SAFE_RUNTIME'], '1')
                for key in ('VW_UNLOCK_TRUE_ZENOIRAN', 'VW_BATTLE_PREVIEW', 'VW_BATTLE_TIMER_FREEZE',
                            'VW_FAST_FORWARD_TOGGLE', 'VW_SDR_DITHER'):
                    self.assertEqual(child[key], '0')
                graphics_options.restore_safe_launch(child)
                self.assertEqual(child, normal)
                return 0
            log.run.side_effect = handoff
            with patch.dict(run.os.environ, dict(normal, VW_SAFE_MODE='1'), clear=True), \
                    patch.object(sys, 'argv', ['run.py']), patch.object(sys, 'path', sys.path.copy()), \
                    patch.object(run.os, 'chdir'), patch.object(run, 'LOG', log), \
                    patch.object(run, 'run_script', return_value=tmp + '\nauto'), \
                    patch.object(run, 'port_version', return_value='test'), \
                    patch('diagnostics.system_info', return_value={}), patch('diagnostics.write_summary'), \
                    patch('prepare_cache.cached_device_name', return_value='test'), patch('prepare_cache.key'), \
                    patch('prepare_cache.valid', return_value=True), patch('patches.eboot_supported', return_value=True), \
                    patch('save_backup.backup', return_value=None):
                self.assertEqual(run.main(), 0)
                self.assertEqual(dict(run.os.environ), normal)
            log.run.assert_called_once()
            self.assertEqual(ini.read_bytes(), b'restart_unconfirmed=1\r\n')
            self.assertEqual(state.read_bytes(), b'{"attempt": true}')

    def test_rotated_logs_replace_invalid_unicode(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = run.RunLog()
            log.open(Path(tmp))
            try:
                log.size = run.LOG_BYTES
                log.write('bad\udcff', console=False)
                for path in (log.path, log.last):
                    self.assertIn('bad?', path.read_text())
            finally:
                log.close(0)

    def test_mono_preference_respects_overrides_and_restarts(self):
        for saved, override, expected in [('1', None, '1'), ('0', None, None), ('1', '0', '0'),
                                           ('0', '1', '1'), ('1', 'invalid', '1')]:
            with self.subTest(saved=saved, override=override):
                env = {} if override is None else {'VW_MONO_AUDIO': override}
                derived = []
                run.apply_audio_settings(env, {'mono_audio': saved}, derived)
                self.assertEqual(env.get('VW_MONO_AUDIO'), expected)
                self.assertEqual(derived, ['VW_MONO_AUDIO'] if expected != override else [])


    def test_launcher_receives_unique_path_before_any_preparation(self):
        with tempfile.TemporaryDirectory() as temp:
            data = Path(temp)
            report = {}
            log = run.RunLog()
            with patch.object(run, '_launcher_report', report, create=True), patch.object(run, 'LOG', log), \
                    patch.object(run, 'port_version', side_effect=RuntimeError('stop before preparation')), \
                    patch.object(sys, 'argv', ['run.py']), patch.object(sys, 'path', sys.path.copy()), \
                    patch.object(run.os, 'chdir'), patch.dict(run.os.environ, VW_DATA_DIR=temp):
                try:
                    with self.assertRaisesRegex(RuntimeError, 'stop before preparation'):
                        run.main()
                finally:
                    log.close(1)
            self.assertEqual(report['log'], log.path)
            self.assertEqual(log.path.parent, data / 'logs')

    def test_gpu_driver_header_survives_log_rotation(self):
        with tempfile.TemporaryDirectory() as temp:
            log = run.RunLog()
            log.open(Path(temp))
            log.support = {'port_version': 'abc123'}
            log.write('GPU selected: Test GPU; driver: 1.2.3; Vulkan: 1.3', console=False)
            log.write('Mods: Test mod: 4 files', console=False)
            log.write('Patches: extra.xml/Test patch (1 writes)', console=False)
            with patch.object(run, 'LOG_BYTES', 1024):
                for _ in range(40):
                    log.write('x' * 100, console=False)
            log.close(0)
            info = json.loads(log.path.with_suffix('.json').read_text())
            self.assertIn('driver: 1.2.3', info['gpu_driver_api'])
            self.assertEqual(info['mods'], ['Test mod'])
            self.assertEqual(info['patches'], ['extra.xml/Test patch (1 writes)'])

    def test_rapid_restarts_live_log_and_bounded_rotation(self):
        with tempfile.TemporaryDirectory() as temp:
            data = Path(temp)
            paths = []
            for _ in range(2):
                log = run.RunLog()
                log.open(data)
                paths.append(log.path)
                with patch.object(run, 'LOG_BYTES', 1024):
                    for i in range(40):
                        log.write(f'{i}: ' + 'x' * 100, console=False)
                    self.assertIn('39:', (data / 'last_run.log').read_text())
                    self.assertLessEqual(log.path.stat().st_size, 1024)
                    self.assertLessEqual(log.path.with_suffix('.log.1').stat().st_size, 1024)
                log.close(0)
            self.assertNotEqual(*paths)

    def test_capture_preserves_protocol_and_logs_stderr(self):
        with tempfile.TemporaryDirectory() as temp:
            log = run.RunLog()
            log.open(Path(temp))
            code, output = log.run([sys.executable, '-c',
                'import sys; print("/path/result"); print("preparation failed", file=sys.stderr); sys.exit(3)'],
                capture=True)
            log.close(code)
            self.assertEqual((code, output.strip()), (3, '/path/result'))
            self.assertIn('preparation failed', log.path.read_text())
            self.assertNotIn('/path/result', log.path.read_text())

    def test_python_exception_is_in_saved_log(self):
        with tempfile.TemporaryDirectory() as temp:
            log = run.RunLog()
            log.open(Path(temp))
            with patch.object(run, 'LOG', log), patch.object(run, 'main', side_effect=RuntimeError('test failure')):
                self.assertEqual(run.entrypoint(), 1)
            self.assertIn('RuntimeError: test failure', log.path.read_text())

    def test_keeps_newest_logs_and_copies_last_run(self):
        with tempfile.TemporaryDirectory() as temp:
            data = Path(temp)
            logs = data / 'logs'
            logs.mkdir()
            for day in range(1, run.LOG_KEEP + 3):
                (logs / f'run-200001{day:02d}-000000.log').write_text('old\n')
            log = run.RunLog()
            log.open(data)
            code = log.run([sys.executable, '-c', 'import sys; print("out"); print("err", file=sys.stderr); sys.exit(3)'])
            log.close(code)
            self.assertEqual(code, 3)
            kept = sorted(logs.glob('run-*.log'))
            self.assertEqual(len(kept), run.LOG_KEEP)
            self.assertEqual(kept[-1], log.path)
            text = (data / 'last_run.log').read_text()
            self.assertIn('] out\n', text)
            self.assertIn('] err\n', text)
            self.assertIn('Exit code 3', text)


if __name__ == '__main__':
    unittest.main()
