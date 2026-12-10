from paths import ROOT
import json
from pathlib import Path
import stat
import struct
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, str(ROOT / 'scripts'))
import cpk
import ftx
import mod_tools
import mods
import switch_mods
from test_switch_mods import _make_cpk, _make_ps4_ftx, _make_sfo, _make_switch_ftx


class ModToolsTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.game = self.root / 'CUSA36381'
        (self.game / 'sce_sys').mkdir(parents=True)
        (self.game / 'sce_sys' / 'param.sfo').write_bytes(_make_sfo())
        (self.game / 'eboot.bin').write_bytes(b'ps4 eboot')
        self.ps4_ftx = _make_ps4_ftx(32, 32, data_format=38)
        _make_cpk(self.game / 'Unicorn.CPK', {
            'Script/UcBattle.asb': b'base battle',
            'Script/BaseOnly.asb': b'base only file',
            'OTM/Fort.otm': b'base fort',
            'CharaImg/Hero.ftx': self.ps4_ftx,
        })
        _make_cpk(self.game / 'UnicornPatch.CPK', {
            'Script/UcBattle.asb': b'patch battle v104',
            'CharaImg/Hero.ftx': self.ps4_ftx,
        })
        _make_cpk(self.game / 'Unicorn_TW.CPK', {
            'MsgSheet/UcSysMsg.fms': b'dummy',
        })
        self.mods_dir = self.root / 'mods'
        self.config = self.root / 'mods.json'

    def test_new_list_extract_diff_validate_and_pack_roundtrip(self):
        # 1. Scaffold
        mod_dir = mod_tools.cmd_new('BalanceMod', self.mods_dir, author='Alice',
                                    description='Tweak battle script', template='data')
        self.assertTrue((mod_dir / 'mod.json').is_file())
        self.assertTrue((mod_dir / 'Script').is_dir())
        with self.assertRaises(ValueError):
            mod_tools.cmd_new('BalanceMod', self.mods_dir)

        # 2. List prefers UnicornPatch.CPK over Unicorn.CPK
        rows = mod_tools.cmd_list(self.game, 'Script/*.asb')
        by_name = {r[0]: r[1] for r in rows}
        self.assertEqual(by_name['Script/UcBattle.asb'], 'UnicornPatch.CPK')
        self.assertEqual(by_name['Script/BaseOnly.asb'], 'Unicorn.CPK')

        # 3. Extract vanilla file into mod
        extracted = mod_tools.cmd_extract(self.game, 'Script/UcBattle.asb', mod_dir)
        self.assertEqual(len(extracted), 1)
        self.assertEqual((mod_dir / 'Script' / 'UcBattle.asb').read_bytes(), b'patch battle v104')

        # Edit extracted file and add a new OTM file
        (mod_dir / 'Script' / 'UcBattle.asb').write_bytes(b'rebalanced battle script!')
        (mod_dir / 'OTM' / 'Custom.otm').write_bytes(b'new otm data')

        # 4. Diff
        changes = mod_tools.cmd_diff(mod_dir, self.game)
        kinds = {path: kind for kind, path, _, _ in changes}
        self.assertEqual(kinds['Script/UcBattle.asb'], 'modified')
        self.assertEqual(kinds['OTM/Custom.otm'], 'added')

        # 5. Validate
        val = mod_tools.cmd_validate(mod_dir, self.game)
        self.assertTrue(val['ok'], val)
        self.assertEqual(val['layout'], 'pc')
        self.assertEqual(val['stats']['files'], 2)

        # 6. Pack as Switch Atmosphere zip, then import it back cleanly!
        (mod_dir / '__pycache__').mkdir()
        (mod_dir / '__pycache__' / 'junk.pyc').write_bytes(b'ignore')
        out_zip = self.root / 'dist' / 'BalanceMod-switch.zip'
        _, count = mod_tools.cmd_pack(mod_dir, out_zip, fmt='switch')
        self.assertGreaterEqual(count, 4)
        with zipfile.ZipFile(out_zip) as zf:
            names = zf.namelist()
            self.assertFalse(any('__pycache__' in n for n in names))
            self.assertIn('BalanceMod/atmosphere/contents/010069401ADB8000/romfs/Script/UcBattle.asb', names)

        imported = mod_tools.cmd_import(out_zip, self.mods_dir, name='ImportedFromSwitch', game_dir=self.game)
        self.assertEqual(imported['kind'], 'switch')
        self.assertEqual(
            (self.mods_dir / 'ImportedFromSwitch' / 'Script' / 'UcBattle.asb').read_bytes(),
            b'rebalanced battle script!',
        )

    def test_status_enable_disable_and_order(self):
        mod_tools.cmd_new('Alpha', self.mods_dir, template='data')
        (self.mods_dir / 'Alpha' / 'Script' / 'a.asb').write_bytes(b'a')
        mod_tools.cmd_new('Beta', self.mods_dir, template='data')
        (self.mods_dir / 'Beta' / 'Script' / 'b.asb').write_bytes(b'b')

        mod_tools.cmd_set_order(self.config, ['Beta', 'Alpha'])
        mod_tools.cmd_set_enabled(self.config, 'Alpha', False)
        rows = mod_tools.cmd_status(self.mods_dir, self.config, self.game)
        self.assertEqual([(r['name'], r['enabled']) for r in rows], [('Beta', True), ('Alpha', False)])

        mod_tools.cmd_set_enabled(self.config, 'Alpha', True)
        rows = mod_tools.cmd_status(self.mods_dir, self.config, self.game)
        self.assertEqual([(r['name'], r['enabled']) for r in rows], [('Beta', True), ('Alpha', True)])

    def test_validate_catches_bad_manifest_and_broken_cpk(self):
        bad = self.mods_dir / 'BadMod'
        bad.mkdir(parents=True)
        (bad / 'mod.json').write_text('{not json', encoding='utf-8')
        (bad / 'UnicornPatch.CPK').write_bytes(b'not a cpk')
        res = mod_tools.cmd_validate(bad, self.game)
        self.assertFalse(res['ok'])
        self.assertTrue(any('mod.json' in e for e in res['errors']))
        self.assertTrue(any('invalid CPK' in e for e in res['errors']))

    def test_safe_extract_zip_blocks_zip_slip_and_symlinks(self):
        slip_zip = self.root / 'slip.zip'
        with zipfile.ZipFile(slip_zip, 'w') as zf:
            zf.writestr('../escape.txt', 'pwned')
        with self.assertRaises(ValueError):
            switch_mods.safe_extract_zip(slip_zip, self.root / 'extract1')

        link_zip = self.root / 'link.zip'
        with zipfile.ZipFile(link_zip, 'w') as zf:
            info = zipfile.ZipInfo('romfs/bad_link')
            info.external_attr = (stat.S_IFLNK | 0o777) << 16
            zf.writestr(info, '/etc/passwd')
        with self.assertRaises(ValueError):
            switch_mods.safe_extract_zip(link_zip, self.root / 'extract2')

    def test_ftx_info_reports_switch_and_ps4(self):
        sw_info = ftx.info(_make_switch_ftx(64, 32, bpe=8))
        self.assertEqual(sw_info['platform'], 'switch')
        self.assertEqual((sw_info['width'], sw_info['height']), (64, 32))

        ps4_info = ftx.info(self.ps4_ftx)
        self.assertEqual(ps4_info['platform'], 'ps4')
        self.assertEqual((ps4_info['width'], ps4_info['height']), (32, 32))
        self.assertEqual(ps4_info['format_name'], 'BC4')
        self.assertEqual(ps4_info['tile_mode'], 13)

    def test_same_mod_patch_cpk_overrides_base_cpk_and_cache_preserves_textures(self):
        m = self.mods_dir / 'BothCpks'
        _make_cpk(m / 'romfs' / 'Unicorn.CPK', {'Script/UcBattle.asb': b'from base cpk'})
        _make_cpk(m / 'romfs' / 'UnicornPatch.CPK', {
            'Script/UcBattle.asb': b'from patch cpk',
            'CharaImg/Hero.ftx': _make_switch_ftx(32, 32, bpe=8),
        })
        out = self.root / 'out'
        o1 = mods.build_overlay(self.game, out, [('BothCpks', m)])
        self.assertEqual(cpk.Archive(o1 / 'UnicornPatch.CPK').read('Script/UcBattle.asb'), b'from patch cpk')
        tex_before = sorted((out / 'switch_textures').glob('*.ftx'))
        self.assertEqual(len(tex_before), 1)

        # Second build hits data CPK cache and must NOT prune cached switch_textures!
        o2 = mods.build_overlay(self.game, out, [('BothCpks', m)])
        self.assertEqual(cpk.Archive(o2 / 'UnicornPatch.CPK').read('Script/UcBattle.asb'), b'from patch cpk')
        tex_after = sorted((out / 'switch_textures').glob('*.ftx'))
        self.assertEqual(tex_after, tex_before)

    def test_ps4_ftx_dds_roundtrip_bc4_and_bc7(self):
        for fmt, w, h in ((38, 32, 32), (41, 64, 32)):
            orig = _make_ps4_ftx(w, h, data_format=fmt)
            src_ftx = self.root / f'orig_{fmt}.ftx'
            out_dds = self.root / f'out_{fmt}.dds'
            out_ftx = self.root / f'rebuilt_{fmt}.ftx'
            src_ftx.write_bytes(orig)

            _, inf = mod_tools.cmd_ftx_to_dds(src_ftx, out_dds)
            self.assertEqual((inf['width'], inf['height']), (w, h))
            self.assertEqual(out_dds.read_bytes()[:4], b'DDS ')
            self.assertEqual(out_dds.read_bytes()[84:88], b'DX10')

            _, inf2 = mod_tools.cmd_dds_to_ftx(out_dds, src_ftx, out_ftx)
            self.assertEqual((inf2['width'], inf2['height']), (w, h))
            self.assertEqual(out_ftx.read_bytes(), orig)

    def test_new_patch_and_validate_native_env(self):
        import xml.etree.ElementTree as ET
        patches_dir = self.root / 'patches'
        xml_path = mod_tools.cmd_new_patch('My Code Mod', patches_dir, author='Tester')
        self.assertTrue(xml_path.is_file())
        tree = ET.parse(xml_path)
        meta = tree.find('.//Metadata')
        self.assertIsNotNone(meta)
        self.assertEqual(meta.attrib['Name'], 'My Code Mod')
        self.assertEqual(meta.attrib['AppElf'], 'eboot.bin')

        # native_env-only mod validates cleanly
        env_mod = self.mods_dir / 'TimerFreezeMod'
        env_mod.mkdir(parents=True)
        (env_mod / 'mod.json').write_text(
            json.dumps({'name': 'TimerFreezeMod', 'native_env': {'VW_BATTLE_TIMER_FREEZE': '1'}}),
            encoding='utf-8',
        )
        res = mod_tools.cmd_validate(env_mod, self.game)
        self.assertTrue(res['ok'])
        self.assertEqual(res['layout'], 'pc')


if __name__ == '__main__':
    unittest.main()
