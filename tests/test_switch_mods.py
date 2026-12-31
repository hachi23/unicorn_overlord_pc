from paths import ROOT
import importlib.util
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, str(ROOT / 'scripts'))
import cpk
import fms
import ftx
import mods
import switch_mods


def _make_sfo(title_id='CUSA36381', app_ver='01.04'):
    entries = [('APP_VER', app_ver), ('TITLE_ID', title_id)]
    keys = b''.join(k.encode() + b'\0' for k, _ in entries)
    vals = b''.join(v.encode() + b'\0' for _, v in entries)
    key_off = 20 + 16 * len(entries)
    val_off = key_off + len(keys)
    header = struct.pack('<4sIIII', b'\x00PSF', 0x0101, key_off, val_off, len(entries))
    table = bytearray()
    ko = vo = 0
    for k, v in entries:
        vb = v.encode() + b'\0'
        table += struct.pack('<HHIII', ko, 0x0204, len(vb), len(vb), vo)
        ko += len(k) + 1
        vo += len(vb)
    return header + bytes(table) + keys + vals


def _make_cpk(path, files):
    mem = cpk.Memory()
    for name, data in files.items():
        mem.add(name, data)
    path.parent.mkdir(parents=True, exist_ok=True)
    cpk.write(path, {name: (mem, name) for name in files})
    return path


def _make_ps4_ftx(width=32, height=32, data_format=38, payload=None):
    """Minimal valid PS4 GNF FTEX (tile mode 13, BC4=38 / 8 bpe or BC7=41 / 16 bpe)."""
    bpe = ftx.BLOCK_BYTES[data_format]
    bw, bh = width // 4, height // 4
    size = bw * bh * bpe
    if payload is None:
        payload = bytes(range(256)) * (size // 256 + 1)
        payload = payload[:size]
    ftex_hdr = bytearray(ftx.FTEX_HEADER)
    ftex_hdr[:4] = b'FTEX'
    struct.pack_into('<I', ftex_hdr, 0x04, size + 0x200)
    struct.pack_into('<I', ftex_hdr, 0x44, size + 0x180)
    struct.pack_into('<I', ftex_hdr, 0x84, size + 0x140)
    gnf = bytearray(ftx.GNF_HEADER)
    gnf[:4] = b'GNF '
    struct.pack_into('<I', gnf, 0x0C, size + 0x100)
    words = [0] * 8
    words[1] = data_format << 20
    words[2] = (width - 1) | ((height - 1) << 14)
    words[3] = 13 << 20  # tile mode 13
    words[4] = (width - 1) << 13
    words[7] = size
    struct.pack_into('<8I', gnf, 0x10, *words)
    return bytes(ftex_hdr) + bytes(gnf) + payload


def _make_switch_ftx(width=32, height=32, bpe=8, payload=None):
    """Minimal valid Switch NVT '.texI' FTEX."""
    bw, bh = width // 4, height // 4
    size = bw * bh * bpe
    if payload is None:
        payload = bytes((i * 7 + 3) & 0xff for i in range(size))
    ftex_hdr = bytearray(ftx.FTEX_HEADER)
    ftex_hdr[:4] = b'FTEX'
    tex_hdr = bytearray(0x100)
    tex_hdr[:5] = b'.texI'
    struct.pack_into('<II', tex_hdr, 0x0C, width, height)
    struct.pack_into('<II', tex_hdr, 0x1C, 0x100, size)
    return bytes(ftex_hdr) + bytes(tex_hdr) + payload


class SwitchModTests(unittest.TestCase):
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
            'Script/UcBattle.asb': b'base battle script',
            'OTM/Fort.otm': b'base fort data',
            'CharaImg/Hero.ftx': self.ps4_ftx,
        })
        _make_cpk(self.game / 'UnicornPatch.CPK', {
            'Script/UcBattle.asb': b'patch battle script',
            'Script/Untouched.asb': b'ps4 untouched script',
            'CharaImg/Hero.ftx': self.ps4_ftx,
        })
        _make_cpk(self.game / 'Unicorn_TW.CPK', {
            'MsgSheet/UcSysMsg.fms': b'dummy',
        })
        self.moddir = self.root / 'mods'
        self.out = self.root / 'out'

    def test_switch_emulator_layouts_discovered(self):
        names = mods.game_names(self.game)
        # 1. Ryujinx/Yuzu romfs/
        m1 = self.moddir / 'RyujinxMod'
        _make_cpk(m1 / 'romfs' / 'UnicornPatch.CPK', {'Script/UcBattle.asb': b'mod1'})
        # 2. Atmosphere atmosphere/contents/<TitleID>/romfs/
        m2 = self.moddir / 'AtmoMod'
        _make_cpk(m2 / 'atmosphere' / 'contents' / '010069401ADB8000' / 'romfs' / 'UnicornPatch.CPK',
                  {'OTM/Fort.otm': b'mod2'})
        # 3. Direct <TitleID>/romfs/ inside a zip wrapper folder
        m3 = self.moddir / 'WrappedSwitchMod'
        (m3 / 'WrappedSwitchMod v1.0' / '010054B01AD92000' / 'romfs' / 'Script').mkdir(parents=True)
        (m3 / 'WrappedSwitchMod v1.0' / '010054B01AD92000' / 'romfs' / 'Script' / 'UcBattle.asb').write_bytes(b'mod3')

        found = mods.discover(self.moddir, names)
        self.assertEqual(found, ['AtmoMod', 'RyujinxMod', 'WrappedSwitchMod'])

    def test_switch_cpk_and_loose_files_merge_in_order(self):
        # Mod 1: Atmosphere partial UnicornPatch.CPK
        m1 = self.moddir / 'Mod1'
        _make_cpk(m1 / 'atmosphere' / 'contents' / '010069401ADB8000' / 'romfs' / 'UnicornPatch.CPK', {
            'Script/UcBattle.asb': b'from mod1 cpk',
            'OTM/Fort.otm': b'fort from mod1',
        })
        # Mod 2: Loose romfs/Script/UcBattle.asb overriding Mod 1 + Switch .ftx texture
        m2 = self.moddir / 'Mod2'
        (m2 / 'romfs' / 'Script').mkdir(parents=True)
        (m2 / 'romfs' / 'Script' / 'UcBattle.asb').write_bytes(b'from mod2 loose')
        (m2 / 'romfs' / 'CharaImg').mkdir(parents=True)
        (m2 / 'romfs' / 'CharaImg' / 'Hero.ftx').write_bytes(_make_switch_ftx(32, 32, bpe=8))
        # Unconvertible Switch texture (no PS4 template) should be skipped cleanly
        (m2 / 'romfs' / 'CharaImg' / 'Unknown.ftx').write_bytes(_make_switch_ftx(32, 32, bpe=8))

        overlay = mods.build_overlay(self.game, self.out, [('Mod1', m1), ('Mod2', m2)])
        merged = cpk.Archive(overlay / 'UnicornPatch.CPK')
        self.assertEqual(merged.read('Script/UcBattle.asb'), b'from mod2 loose')
        self.assertEqual(merged.read('OTM/Fort.otm'), b'fort from mod1')
        self.assertEqual(merged.read('Script/Untouched.asb'), b'ps4 untouched script')
        # Hero.ftx was converted from Switch NVT to PS4 GNF!
        hero_ftx = merged.read('CharaImg/Hero.ftx')
        self.assertFalse(ftx.is_switch(hero_ftx))
        self.assertIn(b'GNF ', hero_ftx[:0x200])
        self.assertNotIn('CharaImg/Unknown.ftx', merged.files)

    def test_merged_data_cpk_cached_and_invalidated_on_edit(self):
        m1 = self.moddir / 'Mod1'
        (m1 / 'romfs' / 'Script').mkdir(parents=True)
        target = m1 / 'romfs' / 'Script' / 'UcBattle.asb'
        target.write_bytes(b'version 1')

        o1 = mods.build_overlay(self.game, self.out, [('Mod1', m1)])
        cached_files = list((self.out / 'mod_cache').glob('data-*.cpk'))
        self.assertEqual(len(cached_files), 1)
        self.assertEqual(cpk.Archive(o1 / 'UnicornPatch.CPK').read('Script/UcBattle.asb'), b'version 1')

        # Second launch reuses cache
        o2 = mods.build_overlay(self.game, self.out, [('Mod1', m1)])
        self.assertEqual(cpk.Archive(o2 / 'UnicornPatch.CPK').read('Script/UcBattle.asb'), b'version 1')

        # Modify mod file -> cache invalidates and rebuilds
        target.write_bytes(b'version 2 updated')
        o3 = mods.build_overlay(self.game, self.out, [('Mod1', m1)])
        self.assertEqual(cpk.Archive(o3 / 'UnicornPatch.CPK').read('Script/UcBattle.asb'), b'version 2 updated')

    def test_exefs_ips32_and_pchtxt_parsing(self):
        # IPS32: 1 literal write + 1 RLE write
        ips_bytes = (
            b'IPS32'
            + struct.pack('>IH', 0x00123456, 4) + b'\x1f\x20\x03\xd5'
            + struct.pack('>IHHB', 0x00200000, 0, 8, 0x00)
            + b'EEOF'
        )
        p_ips = switch_mods.parse_ips(ips_bytes, Path('ABCD1234EF567890.ips'))
        self.assertEqual(p_ips.fmt, 'ips32')
        self.assertEqual(p_ips.build_id, 'ABCD1234EF567890')
        self.assertEqual(len(p_ips.entries), 2)
        self.assertEqual(p_ips.entries[0], (0x00123456, b'\x1f\x20\x03\xd5'))
        self.assertEqual(p_ips.entries[1], (0x00200000, b'\x00' * 8))

        pchtxt = (
            '// Imperfect Battle Preview\n'
            '@nsobid-DEADBEEF01234567\n'
            '@flag offset_shift 0x100\n'
            '@enabled\n'
            '00401000 1F2003D5\n'
            '@stop\n'
            '00402000 00000000\n'
        )
        p_txt = switch_mods.parse_pchtxt(pchtxt, Path('imperfect_preview.pchtxt'))
        self.assertEqual(p_txt.fmt, 'pchtxt')
        self.assertEqual(p_txt.build_id, 'DEADBEEF01234567')
        self.assertEqual(p_txt.offset_shift, 0x100)
        self.assertEqual(p_txt.entries, [(0x00401100, b'\x1f\x20\x03\xd5')])
        self.assertIn('Imperfect Battle Preview', p_txt.description)

    def test_standalone_converter_from_zip_with_game_templates(self):
        # Create a Switch mod ZIP with Atmosphere romfs + Switch .ftx + exefs .ips
        src_dir = self.root / 'raw_switch_mod'
        cpk_path = src_dir / 'atmosphere' / 'contents' / '010069401ADB8000' / 'romfs' / 'UnicornPatch.CPK'
        _make_cpk(cpk_path, {
            'Script/UcBattle.asb': b'converted script',
            'CharaImg/Hero.ftx': _make_switch_ftx(32, 32, bpe=8),
        })
        exefs_dir = src_dir / 'atmosphere' / 'contents' / '010069401ADB8000' / 'exefs'
        exefs_dir.mkdir(parents=True)
        (exefs_dir / '1234567890ABCDEF.ips').write_bytes(
            b'IPS32' + struct.pack('>IH', 0x100, 4) + b'\x1f\x20\x03\xd5' + b'EEOF'
        )

        zip_path = self.root / 'my_switch_mod.zip'
        with zipfile.ZipFile(zip_path, 'w') as zf:
            for p in src_dir.rglob('*'):
                if p.is_file():
                    zf.write(p, p.relative_to(src_dir))

        info = switch_mods.inspect_mod(zip_path)
        self.assertTrue(info['is_switch_layout'])
        self.assertEqual(info['title_ids'], ['010069401ADB8000'])
        self.assertEqual(len(info['cpks']), 1)
        self.assertEqual(len(info['exefs_patches']), 1)

        dest = self.root / 'converted_mod'
        res = switch_mods.convert_mod(zip_path, dest, game_dir=self.game)
        self.assertEqual(res['cpks_converted'], 1)
        self.assertEqual(res['ftx_converted'], 1)
        self.assertEqual(len(res['exefs_patches']), 1)

        out_cpk = cpk.Archive(dest / 'UnicornPatch.CPK')
        self.assertEqual(out_cpk.read('Script/UcBattle.asb'), b'converted script')
        self.assertFalse(ftx.is_switch(out_cpk.read('CharaImg/Hero.ftx')))
        self.assertIn(b'GNF ', out_cpk.read('CharaImg/Hero.ftx')[:0x200])

    def test_melisandre_dual_platform_emulator_and_modded_switch_layout(self):
        bundle = self.root / 'melisandre_bundle'
        emu_exefs = bundle / 'emulator' / 'contents' / '010069401adb8000' / 'imperfect_preview' / 'exefs'
        emu_exefs.mkdir(parents=True)
        (emu_exefs / 'main.pchtxt').write_text(
            '@nsobid-C841FFE2717FF03A13990480C51DA73F091C04FA\n'
            '@flag offset_shift 0x100\n'
            '@enabled\n'
            '000F2FB8 7F000714\n'
            '000F08D4 4D55FC17\n'
            '@stop\n',
            encoding='utf-8',
        )
        atmo_exefs = bundle / 'modded-switch' / 'atmosphere' / 'exefs_patches' / 'imperfect_preview'
        atmo_exefs.mkdir(parents=True)
        (atmo_exefs / 'C841FFE2717FF03A13990480C51DA73F091C04FA.ips').write_bytes(
            b'IPS32'
            + struct.pack('>IH', 0x000F30B8, 4) + b'\x7f\x00\x07\x14'
            + struct.pack('>IH', 0x000F09D4, 4) + b'\x4d\x55\xfc\x17'
            + b'EEOF'
        )
        info = switch_mods.inspect_mod(bundle)
        self.assertTrue(info['is_switch_layout'])
        self.assertEqual(info['title_ids'], ['010069401ADB8000'])
        self.assertEqual(info['loose_files'], [])
        self.assertEqual(len(info['exefs_patches']), 2)
        self.assertEqual({p['format'] for p in info['exefs_patches']}, {'pchtxt', 'ips32'})
        for p in info['exefs_patches']:
            self.assertIsNotNone(p['translated'])
            self.assertEqual(p['translated']['id'], 'imperfect_battle_preview')
            self.assertEqual(p['translated']['env'], {'VW_BATTLE_PREVIEW': '1'})

        # Converting writes mod.json with native_env so the imported mod auto-enables the PS4 hook.
        dest = self.root / 'converted_imperfect'
        res = switch_mods.convert_mod(bundle, dest)
        self.assertEqual(res['native_env'], {'VW_BATTLE_PREVIEW': '1'})
        manifest = json.loads((dest / 'mod.json').read_text(encoding='utf-8'))
        self.assertEqual(manifest['native_env'], {'VW_BATTLE_PREVIEW': '1'})

    def test_custom_mission_import_preserves_patch_and_clears_on_disable(self):
        import gameplay
        source = self.root / 'mission' / 'exefs' / 'main.pchtxt'
        source.parent.mkdir(parents=True)
        data = f'@nsobid-{gameplay.BUILD}\n@flag offset_shift 0x100\n@enabled\n02774C70 6801\n'.encode()
        source.write_bytes(data)
        dest = self.root / 'imported'
        switch_mods.convert_mod(source.parent.parent, dest)
        installed, = (dest / 'exefs').rglob('*.pchtxt')
        self.assertEqual(installed.read_bytes(), data)
        out = self.root / 'mission_out'
        mods.build_overlay(self.game, out, [('First', dest)])
        self.assertEqual(json.loads(mods.TRANSLATED_ENV['VW_GAMEPLAY_FILES']), [str(installed.resolve())])
        mods.build_overlay(self.game, out, [])
        self.assertNotIn('VW_GAMEPLAY_FILES', mods.TRANSLATED_ENV)

    def test_exefs_only_and_native_env_mods_discovered_and_applied(self):
        game = self.game
        names = mods.game_names(game)
        mods_root = self.root / 'mods'

        # 1. Exefs-only Switch mod (no romfs)
        exefs_mod = mods_root / 'ImperfectPreview'
        exefs_dir = exefs_mod / 'exefs'
        exefs_dir.mkdir(parents=True)
        (exefs_dir / 'main.pchtxt').write_text(
            '@nsobid-C841FFE2717FF03A13990480C51DA73F091C04FA\n'
            '@flag offset_shift 0x100\n'
            '@enabled\n'
            '000F2FB8 7F000714\n'
            '000F08D4 4D55FC17\n'
            '@stop\n',
            encoding='utf-8',
        )
        # 2. Converted native_env-only mod (only mod.json)
        env_mod = mods_root / 'ConvertedEnvMod'
        env_mod.mkdir(parents=True)
        (env_mod / 'mod.json').write_text(
            json.dumps({'name': 'ConvertedEnvMod', 'native_env': {'VW_BATTLE_PREVIEW': '1'}}),
            encoding='utf-8',
        )

        found = mods.discover(mods_root, names)
        self.assertEqual(found, ['ConvertedEnvMod', 'ImperfectPreview'])

        out = self.root / 'out_exefs'
        mods.build_overlay(game, out, [('ImperfectPreview', exefs_mod)])
        self.assertEqual(mods.TRANSLATED_ENV.get('VW_BATTLE_PREVIEW'), '1')

        # Subsequent build_overlay with no exefs mods clears stale TRANSLATED_ENV.
        mods.build_overlay(game, out, [])
        self.assertEqual(mods.TRANSLATED_ENV, {})

    def test_sdmc_cheats_multi_submod_and_cpk_overrides_earlier_loose(self):
        game = self.game
        names = mods.game_names(game)

        # sdmc/atmosphere/contents/<TID>/cheats/<bid>.txt + romfs
        sdmc_mod = self.root / 'SdmcMod'
        (sdmc_mod / 'sdmc' / 'atmosphere' / 'contents' / '010069401ADB8000' / 'cheats').mkdir(parents=True)
        (sdmc_mod / 'sdmc' / 'atmosphere' / 'contents' / '010069401ADB8000' / 'cheats' / 'C841FFE2717FF03A.txt').write_text(
            '[Max Gold]\n04000000 00000000 000F423F\n', encoding='utf-8')
        info = switch_mods.inspect_mod(sdmc_mod)
        self.assertTrue(info['is_switch_layout'])
        self.assertEqual(info['cheat_files'], ['C841FFE2717FF03A.txt'])

        # Multi-submod emulator bundle (two sub-mods under contents/<TID>/)
        multi = self.root / 'MultiSubmod'
        (multi / 'contents' / '010069401ADB8000' / 'SubA' / 'romfs' / 'Script').mkdir(parents=True)
        (multi / 'contents' / '010069401ADB8000' / 'SubA' / 'romfs' / 'Script' / 'A.asb').write_bytes(b'sub-a')
        (multi / 'contents' / '010069401ADB8000' / 'SubB' / 'romfs' / 'Script').mkdir(parents=True)
        (multi / 'contents' / '010069401ADB8000' / 'SubB' / 'romfs' / 'Script' / 'B.asb').write_bytes(b'sub-b')
        files_found = {rel.as_posix() for rel, _ in mods.mod_files(multi, names)}
        self.assertEqual(files_found, {'Script/A.asb', 'Script/B.asb'})

        # Load order: Mod1 has loose Script/UcBattle.asb, Mod2 (later!) has UnicornPatch.CPK with Script/UcBattle.asb.
        # Mod2 MUST win!
        mod1 = self.root / 'Mod1Loose'
        (mod1 / 'romfs' / 'Script').mkdir(parents=True)
        (mod1 / 'romfs' / 'Script' / 'UcBattle.asb').write_bytes(b'from mod1 loose')

        mod2 = self.root / 'Mod2Cpk'
        (mod2 / 'romfs').mkdir(parents=True)
        _make_cpk(mod2 / 'romfs' / 'UnicornPatch.CPK', {'Script/UcBattle.asb': b'from mod2 cpk'})

        out = self.root / 'out_order'
        overlay = mods.build_overlay(game, out, [('Mod1Loose', mod1), ('Mod2Cpk', mod2)])
        merged = cpk.Archive(overlay / 'UnicornPatch.CPK')
        self.assertEqual(merged.read('Script/UcBattle.asb'), b'from mod2 cpk')


class ZipBudgets(unittest.TestCase):
    def test_backslash_directories(self):
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp) / 'mod.zip'
            dest = Path(tmp) / 'out'
            with zipfile.ZipFile(archive, 'w') as z:
                z.writestr('dir\\', b'')
                z.writestr('dir\\file.txt', b'contents')
                z.writestr('empty\\', b'')
            switch_mods.safe_extract_zip(archive, dest)
            self.assertTrue((dest / 'dir').is_dir())
            self.assertEqual((dest / 'dir' / 'file.txt').read_bytes(), b'contents')
            self.assertTrue((dest / 'empty').is_dir())

    def test_preflight(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp) / 'mod.zip'
            dest = Path(tmp) / 'out'
            for names in [('a/b', 'A/B'), ('a/b', 'a\\b'), ('a', 'a/b'),
                          ('a/b', 'a'), ('é', 'e\u0301'), ('a/b', 'a/./b'), ('a', 'b')]:
                with zipfile.ZipFile(archive, 'w') as z:
                    for name in names:
                        z.writestr(name, b'xx')
                if names != ('a', 'b'):
                    with self.assertRaises(ValueError):
                        switch_mods.safe_extract_zip(archive, dest)
                    self.assertFalse(dest.exists())
            for key, value in [('MAX_ZIP_ENTRIES', 1), ('MAX_ZIP_ENTRY_BYTES', 1),
                               ('MAX_ZIP_TOTAL_BYTES', 3), ('MAX_ZIP_PATH_CHARS', 1)]:
                with patch.object(switch_mods, key, value), self.assertRaises(ValueError):
                    switch_mods.safe_extract_zip(archive, dest)
                self.assertFalse(dest.exists())

    def test_rejects_unsupported_compression_and_mismatched_stored_size(self):
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp) / 'bzip.zip'
            dest = Path(tmp) / 'out'
            with zipfile.ZipFile(archive, 'w', compression=zipfile.ZIP_BZIP2) as z:
                z.writestr('a.txt', b'hello')
            with self.assertRaisesRegex(ValueError, 'compression'):
                switch_mods.safe_extract_zip(archive, dest)
            self.assertFalse(dest.exists())


if __name__ == '__main__':
    unittest.main()
