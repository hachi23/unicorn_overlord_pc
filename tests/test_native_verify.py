# SPDX-License-Identifier: GPL-2.0-or-later
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from paths import ROOT


@unittest.skipUnless(os.name == 'posix' and shutil.which('bash'), 'Linux native runner')
class NativeChecks(unittest.TestCase):
    def test_failed_first_cpp_test_cannot_be_hidden_by_later_success(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            scripts = root / 'tools/native'
            scripts.mkdir(parents=True)
            shutil.copy(ROOT / 'tools/native/check.sh', scripts)
            gpu = root / 'out/gpu'
            gpu.mkdir(parents=True)
            for name in ('cmake', 'png-decode-test', 'perf-overlay-test', 'graphics-settings-test',
                         'gpu-platform-test', 'trophy-art-test'):
                exe = gpu / name
                exe.write_text('#!/bin/sh\nexit ' + ('17' if name == 'png-decode-test' else '0'))
                exe.chmod(0o755)
            result = subprocess.run(['bash', scripts / 'check.sh', '--local-cpp'],
                                    env=dict(os.environ, PATH=f"{gpu}:{os.environ['PATH']}"),
                                    capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 17, result.stderr)

    def test_suite_records_failures_and_continues_after_timeout(self):
        from tools.native.verify import Suite
        with tempfile.TemporaryDirectory() as folder:
            suite = Suite(Path(folder) / 'results')
            suite.run('error', ['sh', '-c', 'exit 17'])
            suite.run('timeout', ['sleep', '30'], timeout=.1)
            suite.run('missing', ['/not-installed'])
            suite.run('next', ['true'])
            report = json.loads((suite.root / 'summary.json').read_text())
            self.assertEqual([row['status'] for row in report['checks']],
                             ['FAIL', 'FAIL', 'BLOCKED', 'PASS'])
            self.assertIn('17', report['checks'][0]['reason'])
            self.assertIn('timeout', report['checks'][1]['reason'])
            self.assertFalse(suite.ok)
            with self.assertRaises(FileExistsError):
                Suite(suite.root)

    def test_successful_exit_requires_complete_replay_and_save_evidence(self):
        from tools.native.verify import battle_result
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            for report in ({}, {'completed': True, 'checkpoints': {'win': 2}},
                           {'completed': False, 'checkpoints': {}}):
                (root / 'report.json').write_text(json.dumps(report))
                with self.assertRaises(ValueError):
                    battle_result(root)

    def test_partial_shader_translation_fails_even_when_emitted_files_validate(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / 'eboot.bin').touch()
            cc = root / 'cc'
            cc.write_text("""#!/bin/bash
out=${!#}
cat >"$out" <<'EOF'
#!/bin/bash
mkdir "$3"
touch "$3/ok.spv"
echo 'Native: 1 shaders translated, 1 failed'
EOF
chmod +x "$out"
""")
            cc.chmod(0o755)
            (root / 'spirv-val').symlink_to(shutil.which('true'))
            result = subprocess.run(['bash', ROOT / 'tools/native/check.sh', '--shaders', root / 'eboot.bin'],
                                    env=dict(os.environ, PATH=f"{root}:{os.environ['PATH']}"),
                                    capture_output=True, timeout=10)
            self.assertNotEqual(result.returncode, 0, result.stdout)

    def test_import_check_requires_exactly_one_clean_summary(self):
        from tools.native.verify import validate_imports
        self.assertEqual(validate_imports('Imports: 0 missing\n'), 0)
        for bad in ('', 'Imports: 1 missing', 'Imports: 0 missing\n' * 2,
                    'MISSING: test\nImports: 0 missing'):
            with self.assertRaises(ValueError):
                validate_imports(bad)

    def test_progression_needs_two_encounters_on_one_load_and_final_native_capture(self):
        from tools.native.verify import battle_result
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            mount = "Runtime: save data 'SAVEDATA0' mounted at /savedata0 (existing, read-only)\n"
            log = root / 'game.log'
            log.write_text(mount)
            scenes = ('start continue paused stage unit move ordered preview combat win return stage-after-win '
                      'unit-2 move-2 target-2 attack-2 ordered-2 preview-2 combat-2 win-2 return-2 stage-after-win-2 '
                      'system exit confirm').split()
            frames = dict.fromkeys(['paused', 'stage-after-win', 'stage-after-win-2'], [1920, 1080])
            report = dict(completed=True, native_captures=frames, expected_size=[1920, 1080],
                          checkpoints=dict(zip(scenes, range(25))), aspect='16:9', resolution='native')
            path = root / 'report.json'
            path.write_text(json.dumps(report))
            self.assertEqual(battle_result(root, 'progression')['checkpoints'], 25)
            for extra in (mount, mount.replace(', read-only', ''), mount.replace('SAVEDATA0', 'SAVEDATA1')):
                log.write_text(mount + extra)
                with self.assertRaisesRegex(ValueError, 'load'):
                    battle_result(root, 'progression')
            log.write_text(mount)
            del frames['stage-after-win-2']
            path.write_text(json.dumps(report))
            with self.assertRaisesRegex(ValueError, 'capture'):
                battle_result(root, 'progression')

    def test_replay_requires_requested_mode_and_real_device_isolation(self):
        from tools.native.verify import battle_result
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            log = "Runtime: save data 'SAVEDATA0' mounted at /savedata0 (existing, read-only)\n"
            (root / 'game.log').write_text(log)
            frames = {'paused': [1920, 1080], 'stage-after-win': [1920, 1080]}
            scenes = ('start continue paused stage unit move ordered preview combat win return '
                      'stage-after-win system exit confirm').split()
            report = dict(completed=True, native_captures=frames, expected_size=[1920, 1080],
                          checkpoints=dict(zip(scenes, range(15))), aspect='16:9', resolution='native',
                          fast_forward=True, safe_wide=False)

            def save(**changes):
                (root / 'report.json').write_text(json.dumps(report | changes))

            save()
            self.assertEqual(battle_result(root, 'r2')['combat_seconds'], 1)
            save(checkpoints={scene: i / 1000 for i, scene in enumerate(scenes)})
            self.assertAlmostEqual(battle_result(root, 'r2')['combat_seconds'], .001)
            for mode, fields in [('progression', {}), ('control', {}), ('r2', dict(fast_forward=False)),
                                 ('wide', {}), ('soak', dict(selection_cycles=dict(completed=179))),
                                 ('profile', dict(combat_profile=dict(scene_confirmed=False))),
                                 ('r2', dict(expected_size=[1280, 720])),
                                 ('r2', dict(resolution='720p'))]:
                save(**fields)
                with self.subTest(mode=mode, changes=fields), self.assertRaises(ValueError):
                    battle_result(root, mode)
            save()
            for bad_log in ('', log + 'Runtime: gamepad connected: real controller'):
                (root / 'game.log').write_text(bad_log)
                with self.assertRaises(ValueError):
                    battle_result(root, 'r2')

    def test_supported_game_requires_complete_shader_inventory(self):
        from tools.native.verify import shader_results
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            path = root / 'shaders.log'
            for count in (1, 1728):
                path.write_text(f'Native: {count} shaders translated, 0 failed\n{count} shaders, 0 invalid\n')
                if count == 1:
                    with self.assertRaises(ValueError):
                        shader_results(root / 'shaders')
                else:
                    self.assertEqual(shader_results(root / 'shaders'), {'validated': 1728})

    def test_summary_distinguishes_optional_skip(self):
        from tools.native.verify import Suite
        for status, optional, passed in [('SKIP', False, False), ('SKIP', True, True),
                                          ('BLOCKED', False, False), ('FAIL', True, False)]:
            with tempfile.TemporaryDirectory() as folder:
                suite = Suite(Path(folder) / 'results')
                suite.record('required', 'PASS')
                suite.record('fixture', status, optional=optional)
                suite.save(complete=True)
                self.assertIs(json.loads((suite.root / 'summary.json').read_text())['passed'], passed)

    def test_missing_hardware_and_fixtures_block_checks(self):
        from unittest.mock import patch
        from tools.native.verify import Suite, verify, _fixtures_present
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / 'references').mkdir()
            (root / 'savedata').mkdir()
            self.assertFalse(_fixtures_present(root, False))
            suite = Suite(root / 'results')
            with patch.object(Path, 'glob', return_value=[]), patch.object(suite, 'run', return_value=True):
                verify(suite, 'full', None, root)
            self.assertEqual([r['name'] for r in suite.rows], ['shaders', 'imports', 'battle', 'launcher'])
            self.assertTrue(all(r['status'] == 'BLOCKED' for r in suite.rows))
