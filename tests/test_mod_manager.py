from paths import ROOT
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, str(ROOT / 'scripts'))
import mod_manager
import mods


class ModManagerModelTests(unittest.TestCase):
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
