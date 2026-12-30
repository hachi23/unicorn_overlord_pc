# SPDX-License-Identifier: GPL-2.0-or-later
from paths import ROOT
import json
import os
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(ROOT / 'scripts'))
import gameplay
import mod_tools
import mods
import patches
import switch_mods


class GameplayTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.mod = self.root / 'Josef'
        mod_tools.cmd_new('Josef', self.root, template='gameplay')
        self.path = self.mod / 'gameplay.json'
        self.address = 0x146B200 + 7 * 72 + 58
        self.segments = [(0, 0x2000000)]

    def parse(self, *lines, enabled=True):
        header = [f'@nsobid-{gameplay.BUILD}', '@flag offset_shift 0x100',
                  '@enabled' if enabled else '@disabled']
        return switch_mods.parse_pchtxt('\n'.join(header + list(lines)))

    def test_pack_import_and_invalid_replacement(self):
        archive, _ = mod_tools.cmd_pack(self.mod, self.root / 'custom.zip')
        result = mod_tools.cmd_import(archive, self.root / 'mods')
        installed = Path(result['dest']) / 'gameplay.json'
        self.assertEqual(gameplay.read_json(installed), [(self.address, b'\x9f\x02')])
        self.path.write_text('{"version":1,"edits":[]}')
        with self.assertRaises(ValueError):
            mod_tools.cmd_import(self.mod, installed.parent.parent, name='custom', overwrite=True)
        self.assertEqual(gameplay.read_json(installed), [(self.address, b'\x9f\x02')])
        with self.assertRaises(ValueError):
            mod_tools.cmd_pack(self.mod, self.root / 'switch.zip', fmt='switch')

    def test_bad_edits(self):
        edit = json.loads(self.path.read_text())['edits'][0]
        for change in ({}, {'id': 1388}, {'slot': 4}, {'value': 983}, {'value': -1},
                       {'value': True}, {'table': 'other'}, {'value': 2**68}):
            with self.subTest(change=change):
                self.path.write_text(json.dumps({'version': 1, 'edits': [edit, dict(edit, **change)]}))
                self.assertFalse(mod_tools.cmd_validate(self.mod)['ok'])

    def test_custom_switch_edit_and_conflict(self):
        other = self.root / 'main.pchtxt'
        offset = 0x276DD68 + 7 * 72 + 58
        other.write_text(f'@nsobid-{gameplay.BUILD}\n@flag offset_shift 0x100\n@enabled\n{offset:X} 9E02')
        self.assertEqual(gameplay.compile_files([other], self.segments), [(self.address, b'\x9e\x02')])
        with self.assertRaisesRegex(ValueError, 'Conflicting'):
            gameplay.compile_files([self.path, other], self.segments)
        with self.assertRaisesRegex(ValueError, 'outside'):
            gameplay.compile_files([self.path], [(0, self.address + 1)])

    def test_tactics_padding_preserves_pc_pointer(self):
        record = 0x270AF48 + 72
        first = f'{record:X} 01000200'
        p = self.parse(first, f'{record+64:X} 00000000', f'{record+68:X} 00000000')
        self.assertEqual(gameplay.translate(p), [(0x140C9C0 + 72, bytes.fromhex('01000200'))])
        for p in (self.parse(first, f'{record+64:X} 01000000'), self.parse(first, enabled=False),
                  self.parse(first, '00000004 FF'), self.parse(first, '000DD138 1F2003D5')):
            self.assertIsNone(switch_mods.match_known_exefs(p))
        with self.assertRaises(ValueError):
            self.parse(first, 'bad line')

    def test_timer_and_preview(self):
        timer = self.parse('00269740 1F2003D5')
        self.assertEqual(switch_mods.match_known_exefs(timer)['env'], {'VW_BATTLE_TIMER_FREEZE': '1'})
        hide = self.parse(*(f'{addr-256:X} 08BD40F9' for addr in
                            (0x52D050, 0x52D214, 0x52D314, 0x52D3B4, 0x52DA84, 0x52DB28, 0x52E2B0, 0x52E30C)))
        self.assertEqual(switch_mods.match_known_exefs(hide)['env'], {'VW_BATTLE_PREVIEW': '2'})
        hide.entries.pop()
        self.assertIsNone(switch_mods.match_known_exefs(hide))

    def test_selected_xml_and_gameplay(self):
        args = SimpleNamespace(game_dir=self.root, out=self.root, patches_dir=self.root, patches_config=None)
        (self.root / 'eboot.elf').touch()
        xml = self.root / 'test.xml'
        template = ('<Patch><ID>CUSA36381</ID><Metadata Name="Test" AppVer="01.04" isEnabled="true">'
                    '<Line Address="{}" Type="bytes" Value="AB"/></Metadata></Patch>')
        xml.write_text(template.format('0x400010'))
        with patch.dict(os.environ, VW_GAMEPLAY_FILES=json.dumps([str(self.path)])), \
                patch.object(patches, 'game_app_version', return_value='01.04') as version, \
                patch.object(patches, 'eboot_supported', return_value=True), \
                patch.object(patches, 'eboot_segments', return_value=self.segments):
            self.assertEqual(patches.compile_unicorn(args, 'CUSA36381'),
                             [(self.address, b'\x9f\x02'), (16, b'\xab')])
            with patch.dict(os.environ, VW_SAFE_MODE='1', VW_GAMEPLAY_FILES='malformed'):
                self.assertEqual(patches.compile_unicorn(args, 'CUSA36381'), [])
            xml.write_text(template.format(hex(self.address + patches.EBOOT_BASE)))
            with self.assertRaisesRegex(ValueError, 'overlaps'):
                patches.compile_unicorn(args, 'CUSA36381')
            version.return_value = '01.00'
            with self.assertRaisesRegex(ValueError, '01.04'):
                patches.compile_unicorn(args, 'CUSA36381')

    def test_mixed_pc_pack_keeps_hooks_and_gameplay(self):
        folder = self.mod / 'exefs'
        folder.mkdir()
        (folder / 'main.pchtxt').write_text(
            f'@nsobid-{gameplay.BUILD}\n@flag offset_shift 0x100\n@enabled\n02774C70 6801')
        manifest = {'native_env': {'VW_BATTLE_PREVIEW': '1'}, 'skipped_switch_patches': ['old patch']}
        (self.mod / 'mod.json').write_text(json.dumps(manifest))
        archive, _ = mod_tools.cmd_pack(self.mod, self.root / 'mixed.zip')
        result = mod_tools.cmd_import(archive, self.root / 'mods')
        dest = Path(result['dest'])
        self.assertEqual(json.loads((dest / 'mod.json').read_text()), manifest)
        self.assertEqual((dest / 'gameplay.json').read_bytes(), self.path.read_bytes())
        self.assertEqual(len(switch_mods.discover_exefs_patches(dest)), 1)
        self.assertIn('Skipped Switch component: old patch', result['warnings'])

    def test_manifest_cannot_override_gameplay_file_list(self):
        (self.mod / 'mod.json').write_text(json.dumps({'native_env': {'VW_GAMEPLAY_FILES': '[]'}}))
        self.assertFalse(mod_tools.cmd_validate(self.mod)['ok'])

    def test_interrupted_imports_are_never_enabled(self):
        for name in ('.import-test', '.previous-test'):
            stage = self.root / name / 'Disabled' / 'Script'
            stage.mkdir(parents=True)
            (stage / 'test.asb').write_bytes(b'test')
        self.assertEqual(mods.discover(self.root, {'script'}), ['Josef'])

    def test_readme_cannot_replace_installed_mod(self):
        source = self.root / 'empty'
        (source / 'MsgSheet').mkdir(parents=True)
        (source / 'MsgSheet/README.txt').write_text('no changes')
        with self.assertRaises(ValueError):
            mod_tools.cmd_import(source, self.root, name='Josef', overwrite=True)
        self.assertTrue(self.path.is_file())

    def test_stamina_targets_native_class_record_and_rejects_overflow(self):
        def set_stamina(value):
            self.path.write_text(json.dumps({'version': 1, 'edits': [
                {'table': 'stamina', 'id': 13, 'slot': 0, 'value': value}]}))
            return gameplay.read_json(self.path)
        self.assertEqual(set_stamina(9), [(0xD3E740 + 13 * 80 + 48, (9).to_bytes(4, 'little'))])
        for value in (0, 10):
            with self.assertRaises(ValueError):
                set_stamina(value)
        self.assertIsNone(switch_mods.match_known_exefs(self.parse('00D2E494 0900')))
