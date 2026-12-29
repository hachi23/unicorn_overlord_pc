from paths import ROOT
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(ROOT / 'scripts'))
import mod_manager
import mods


class ModManagerModelTests(unittest.TestCase):
    def test_profile_and_conflicts(self):
        self._add_dummy_mod('Alpha')
        self._add_dummy_mod('Beta')
        self.config.write_text('{"custom": true}')
        meta = self.mods_dir / 'Alpha' / 'mod.json'
        meta.write_text('{"requires":["Beta"],"conflicts":["Beta"]}')
        report = self.model.check_order()
        self.assertEqual(len(report), 3)
        self.assertIn('Alpha → Beta', report[-1])
        self.model.move('Beta', -1)
        self.model.toggle('Alpha')
        path = self.root / 'one.uomods'
        self.model.save_profile(path)
        self.model.toggle('Alpha')
        self._add_dummy_mod('Gamma')
        self.model.load_profile(path)
        self.assertEqual([(r['name'], r['enabled']) for r in self.model.list_mods()],
                         [('Beta', True), ('Alpha', False), ('Gamma', False)])
        previous = self.config.read_bytes()
        self.assertTrue(json.loads(previous)['custom'])
        for order in (['missing'], ['Alpha', 'Alpha'], None):
            path.write_text(json.dumps(dict(format='uomods-1', order=order, disabled=[])))
            with self.assertRaises(ValueError):
                self.model.load_profile(path)
            self.assertEqual(self.config.read_bytes(), previous)

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.mods_dir = self.root / 'mods'
        self.config = self.root / 'mods.json'
        self.model = mod_manager.ModManagerModel(self.mods_dir, self.config)

    def _add_dummy_mod(self, name, script_bytes=b'test'):
        d = self.mods_dir / name / 'Script'
        d.mkdir(parents=True)
        (d / 'UcBattle.asb').write_bytes(script_bytes)
        (self.mods_dir / name / 'mod.json').write_text(
            json.dumps({'name': name, 'version': '1.0.0', 'author': 'Tester'}),
            encoding='utf-8',
        )

    def test_minimum_versions(self):
        self._add_dummy_mod('Base')
        self._add_dummy_mod('Patch')
        base = self.mods_dir / 'Base' / 'mod.json'
        patch_manifest = self.mods_dir / 'Patch' / 'mod.json'
        patch_manifest.write_text('{"requires":["Base"],"minimum_versions":{"Base":"1.10.0"}}')
        overlap = 'script/ucbattle.asb — Base → Patch'
        for version in ('1.10.0', '1.10.1', '2.0.0'):
            base.write_text(json.dumps(dict(version=version)))
            self.assertEqual(self.model.check_order(), [overlap])
        base.write_text('{"version":"1.9.99"}')
        self.assertEqual(self.model.check_order(), [
            'Patch requires Base >= 1.10.0 (installed 1.9.99).', overlap])
        for metadata in ({}, dict(version='dev'), dict(version=1), dict(version='1.2.' + '9' * 5000)):
            base.write_text(json.dumps(metadata))
            self.assertEqual(self.model.check_order(), [
                'Patch requires Base >= 1.10.0 (installed version unknown).', overlap])
        self.assertFalse(self.config.exists())
        self.model.move('Patch', -1)
        order_warning = 'Patch requires Base earlier in the load order.'
        self.assertEqual(self.model.check_order(), [order_warning, 'script/ucbattle.asb — Patch → Base'])
        self.model.toggle('Base')
        before = self.config.read_bytes()
        self.assertEqual(self.model.check_order(), [order_warning])
        self.assertEqual(self.config.read_bytes(), before)
        base.write_text('{"minimum_versions":null}')
        patch_manifest.write_text('{"requires":["Base >= 1.0.0"]}')
        self.assertEqual(self.model.check_order(), ['Patch requires Base >= 1.0.0 earlier in the load order.'])

    def test_invalid_minimum_versions(self):
        self._add_dummy_mod('Patch')
        manifest = self.mods_dir / 'Patch' / 'mod.json'
        bad = [None, [], '1.0.0', {'Other': '1.0.0'}]
        bad.extend({'Base': v} for v in (None, 1, '1.2', '1.2.3.4', 'v1.2.3', '1.2.3-rc',
                                          '1.2.3+build', ' 1.2.3', '1.2.3\n', '１.2.3'))
        for value in bad:
            manifest.write_text(json.dumps(dict(requires=['Base'], minimum_versions=value)))
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, 'Patch.*minimum_versions'):
                self.model.check_order()

    def test_list_toggle_move_inspect_validate_and_remove(self):
        self._add_dummy_mod('Alpha')
        self._add_dummy_mod('Beta')
        self._add_dummy_mod('Gamma')

        rows = self.model.list_mods()
        self.assertEqual([r['name'] for r in rows], ['Alpha', 'Beta', 'Gamma'])
        self.assertTrue(all(r['enabled'] for r in rows))

        # Toggle Beta off, then back on
        self.assertFalse(self.model.toggle('Beta'))
        rows = self.model.list_mods()
        self.assertFalse(next(r for r in rows if r['name'] == 'Beta')['enabled'])
        self.assertTrue(self.model.toggle('Beta'))

        # Reorder: move Gamma up twice -> Gamma, Alpha, Beta
        self.model.move('Gamma', -1)
        self.model.move('Gamma', -1)
        self.assertEqual([r['name'] for r in self.model.list_mods()], ['Gamma', 'Alpha', 'Beta'])

        # Inspect & validate
        info = self.model.inspect_mod('Alpha')
        self.assertEqual(info['manifest']['author'], 'Tester')
        val = self.model.validate_mod('Alpha')
        self.assertTrue(val['ok'])

        # Remove Alpha
        self.model.remove_mod('Alpha')
        self.assertEqual([r['name'] for r in self.model.list_mods()], ['Gamma', 'Beta'])
        self.assertFalse((self.mods_dir / 'Alpha').exists())

    def test_untranslated_patch_alone_has_no_runnable_content(self):
        patch = self.mods_dir / 'Unknown' / 'exefs' / 'main.pchtxt'
        patch.parent.mkdir(parents=True)
        patch.write_text('@nsobid-C841FFE2717FF03A13990480C51DA73F091C04FA\n'
                         '@enabled\n00000008 AABBCCDD\n@stop\n')
        result = self.model.validate_mod('Unknown')
        self.assertEqual(result['stats']['exefs_patches'], 1)
        self.assertFalse(result['ok'])
        self.assertIn('untranslated', result['errors'][0])

    def test_failed_mod_replacement_restores_existing_install(self):
        self._add_dummy_mod('Existing')
        self._add_dummy_mod('Replacement', b'new')
        dest = self.mods_dir / 'Existing'
        rename = Path.rename

        def fail_install(path, target):
            if target == dest and path.parent.name.startswith('.import-'):
                raise OSError('simulated storage failure')
            return rename(path, target)

        with patch.object(Path, 'rename', fail_install):
            with self.assertRaisesRegex(OSError, 'storage failure'):
                self.model.import_mod(self.mods_dir / 'Replacement', name='Existing', overwrite=True)
        self.assertEqual((dest / 'Script' / 'UcBattle.asb').read_bytes(), b'test')
        self.assertEqual(sorted(p.name for p in self.mods_dir.iterdir()), ['Existing', 'Replacement'])

    def test_unsupported_patch_does_not_replace_working_mod(self):
        self._add_dummy_mod('Existing')
        source = self.root / 'Existing.zip'
        with zipfile.ZipFile(source, 'w') as zf:
            zf.writestr('exefs/main.pchtxt',
                        '@nsobid-C841FFE2717FF03A13990480C51DA73F091C04FA\n'
                        '@enabled\n00000008 AABBCCDD\n@stop\n')
            zf.writestr('mission_editor_edits.json', '{}')
        with self.assertRaisesRegex(ValueError, 'untranslated'):
            self.model.import_mod(source, overwrite=True)
        target = self.mods_dir / 'Existing' / 'Script' / 'UcBattle.asb'
        self.assertEqual(target.read_bytes(), b'test')
        with zipfile.ZipFile(source, 'a') as zf:
            zf.writestr('romfs/Script/UcBattle.asb', b'mixed')
        result = self.model.import_mod(source, overwrite=True)
        self.assertFalse(result['exefs_patches'][0]['translated'])
        self.assertEqual(target.read_bytes(), b'mixed')

    def test_import_switch_exefs_zip_into_manager(self):
        zip_path = self.root / 'ImperfectPreview.zip'
        with zipfile.ZipFile(zip_path, 'w') as zf:
            zf.writestr(
                'emulator/contents/010069401ADB8000/imperfect/exefs/main.pchtxt',
                '@nsobid-C841FFE2717FF03A13990480C51DA73F091C04FA\n'
                '@flag offset_shift 0x100\n'
                '@enabled\n'
                '000F2FB8 7F000714\n'
                '000F08D4 4D55FC17\n'
                '@stop\n',
            )
        res = self.model.import_mod(zip_path)
        self.assertEqual(res['native_env'], {'VW_BATTLE_PREVIEW': '1'})
        rows = self.model.list_mods()
        self.assertEqual([r['name'] for r in rows], ['ImperfectPreview'])
        val = self.model.validate_mod('ImperfectPreview')
        self.assertTrue(val['ok'])


if __name__ == '__main__':
    unittest.main()
