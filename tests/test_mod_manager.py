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

    def _gear(self, name, value):
        folder = self.mods_dir / name
        folder.mkdir(parents=True, exist_ok=True)
        edit = dict(table='gear', id=7, slot=1, value=value)
        path = folder / 'gameplay.json'
        path.write_text(json.dumps(dict(version=1, edits=[edit])))
        return path

    def _hook(self, name, value):
        folder = self.mods_dir / name
        folder.mkdir(parents=True, exist_ok=True)
        (folder / 'mod.json').write_text(json.dumps({'native_env': {'VW_BATTLE_TIMER_FREEZE': value}}))

    def test_native_hook_order_matches_launch_without_mutating_environment(self):
        self._hook('A', '0')
        self._hook('B', '1')
        self._hook('C', '1')
        exefs = self.mods_dir / 'A/exefs'
        exefs.mkdir()
        for name in ('a', 'b'):
            (exefs / f'{name}.pchtxt').write_text(
                '@nsobid-C841FFE2717FF03A13990480C51DA73F091C04FA\n'
                '@flag offset_shift 0x100\n@enabled\n00269740 1F2003D5\n')
        with patch.dict(mods.TRANSLATED_ENV, {'sentinel': 'keep'}, clear=True), patch.dict(mods.os.environ, clear=True):
            expected = [
                '[OVERRIDE] VW_BATTLE_TIMER_FREEZE — A/exefs/a.pchtxt (1) → A/mod.json (0)',
                '[OVERRIDE] VW_BATTLE_TIMER_FREEZE — A/mod.json (0) → B/mod.json (1)',
                '[IDENTICAL] VW_BATTLE_TIMER_FREEZE — B/mod.json (1) → C/mod.json (1)']
            self.assertEqual(self.model.check_order(), expected)
            self.assertEqual(self.model.check_order(), expected)
            self.assertEqual(mods.TRANSLATED_ENV, {'sentinel': 'keep'})
            self.model.toggle('C')
            mods.os.environ['VW_BATTLE_TIMER_FREEZE'] = '0'
            self.assertEqual(self.model.check_order()[-1],
                             '[OVERRIDE] VW_BATTLE_TIMER_FREEZE — B/mod.json (1) → environment (0)')
            game = self.root / 'game'
            game.mkdir()
            with patch.object(mods, 'TEXT_LANGUAGE', 'auto'):
                mods.build_overlay(game, self.root / 'out', [(n, self.mods_dir / n) for n in ('A', 'B')])
            self.assertEqual(mods.TRANSLATED_ENV['VW_BATTLE_TIMER_FREEZE'], '1')

    def test_xml_review_honors_selection_and_rejects_even_identical_gameplay_overlap(self):
        import gameplay
        import patches
        game = self.root / 'game'
        game.mkdir()
        self.model.game_dir = game
        edit = self._gear('Balance', 671)
        at, data = gameplay.read_json(edit)[0]
        xml = self.root / 'patches'
        xml.mkdir()
        def write(name, byte, *, version='01.04', title='CUSA36381', extra=''):
            (xml / f'{name}.xml').write_text(
                f'<Patch><ID>{title}</ID><Metadata Name="Test" AppVer="{version}" isEnabled="true">'
                f'<Line Address="{hex(at + patches.EBOOT_BASE + 1)}" Type="bytes" Value="{byte}"/>'
                f'{extra}</Metadata></Patch>')
        write('A', data[1:].hex())
        write('B', 'FF')
        write('C', 'FF')
        write('D', '00', extra='<Line Type="bytes" Value="00" Address="0"/>')
        write('Disabled', '00')
        write('Wrong', '00', title='OTHER')
        write('Version', '00', version='01.00')
        (self.root / 'patches.json').write_text('{"disabled":["Disabled.xml/Test"]}')
        with patch.dict(mods.os.environ, clear=True), patch.object(patches, 'game_title_id', return_value='CUSA36381'), \
                patch.object(patches, 'game_app_version', return_value='01.04'), \
                patch.object(patches, 'eboot_supported', return_value=True), \
                patch.object(patches, 'game_segments', return_value=[(0, at + 2)]):
            report = self.model.check_order()
            self.assertCountEqual(report, [
                *[f'[CONFLICT] Gameplay/XML — Balance/gameplay.json → {name}.xml/Test' for name in 'ABC'],
                '[CONFLICT] XML — A.xml/Test → B.xml/Test',
                '[IDENTICAL] XML — B.xml/Test → C.xml/Test',
                '[SKIPPED] D.xml/Test — address 0 is outside the eboot'])
            self.assertEqual(report, self.model.check_order())
            self.assertFalse((self.root / 'out').exists())

    def test_xml_only_and_native_review_respect_custom_paths_and_safe_mode(self):
        import patches
        self._hook('Clock', '1')
        self.model.game_dir = self.root / 'game'
        self.model.game_dir.mkdir()
        xml = self.root / 'custom'
        xml.mkdir()
        meta = ('<Metadata Name="Edit" AppVer="01.04">'
                '<Line Address="0x400010" Type="bytes" Value="01"/></Metadata>')
        (xml / 'One.xml').write_text('<Patch>' + meta + '</Patch>')
        config = self.root / 'other.json'
        config.write_text('{"enabled":["One.xml/Edit"]}')
        with patch.dict(mods.os.environ, VW_PATCHES_DIR=str(xml), VW_PATCHES_CONFIG=str(config), clear=True), \
                patch.object(patches, 'game_title_id', return_value='CUSA36381'), \
                patch.object(patches, 'game_app_version', return_value='01.04'), \
                patch.object(patches, 'eboot_supported', return_value=True) as support, \
                patch.object(patches, 'game_segments', return_value=[(0, 32)]):
            self.assertEqual(self.model.check_order(), [
                '[UNVERIFIED] XML and native hook interactions — VW_BATTLE_TIMER_FREEZE'])
            support.return_value = False
            self.assertIn('[UNVERIFIED] XML', self.model.check_order()[0])
            support.return_value = True
            mods.os.environ['VW_SAFE_MODE'] = '1'
            self.assertEqual(self.model.check_order(), ['[SKIPPED] Safe launch disables mods and external patches'])
            del mods.os.environ['VW_SAFE_MODE']
            mods.os.environ['VW_MODS_ENABLED'] = '0'
            self.assertEqual(self.model.check_order(), ['[SKIPPED] Mods disabled by VW_MODS_ENABLED'])
            (xml / 'One.xml').write_text('<Patch>' + meta + meta.replace('01"', '02"') + '</Patch>')
            self.assertTrue(any('[CONFLICT] XML' in row for row in self.model.check_order()))

    def test_xml_review_caps_and_unknown_hook_values_are_not_silent(self):
        import patches
        self.model.game_dir = self.root / 'game'
        self.model.game_dir.mkdir()
        xml = self.root / 'patches'
        xml.mkdir()
        path = xml / 'One.xml'
        line = '<Line Address="0x400000" Type="bytes" Value="FF"/>'
        meta = '<Metadata Name="Large" AppVer="01.04" isEnabled="true">{}</Metadata>'
        with patch.dict(mods.os.environ, VW_BATTLE_PREVIEW='private-invalid-value', clear=True), \
                patch.object(patches, 'game_title_id', return_value='CUSA36381'), \
                patch.object(patches, 'game_app_version', return_value='01.04'), \
                patch.object(patches, 'eboot_supported', return_value=True), \
                patch.object(patches, 'game_segments', return_value=[(0, 4096)]):
            path.write_text(meta.format(line))
            report = self.model.check_order()
            self.assertNotIn('private-invalid-value', str(report))
            self.assertTrue(any('unsupported environment value' in row for row in report))
            self.assertTrue(any('native hook interactions' in row for row in report))
            for body in (' ' * (4 * 1024 * 1024), line * 16385, line.replace('FF', 'FF' * 4096) * 65):
                path.write_text(meta.format(body))
                self.assertTrue(any('[UNVERIFIED] XML — review limit' in row for row in self.model.check_order()))
            path.write_text('<Patch>' + meta.format(line) * 2 + meta.format(line * 16385) + '</Patch>')
            report = self.model.check_order()
            self.assertTrue(any('[IDENTICAL] XML' in row for row in report))
            self.assertTrue(any('review limit' in row for row in report))
            path.write_text(meta.format(line))
            config = self.root / 'patches.json'
            for bad in ('[]', '{"enabled":"One.xml/Large"}', '{"disabled":[1]}'):
                config.write_text(bad)
                self.assertTrue(any('[UNVERIFIED] XML' in row and 'patches.json' in row
                                    for row in self.model.check_order()))
            config.unlink()
            path.write_text('<broken>')
            self.assertTrue(any('[SKIPPED] One.xml' in row for row in self.model.check_order()))

    def test_build_and_config_without_xml(self):
        import patches
        self.model.game_dir = self.root
        (self.root / 'patches.json').write_text('[]')
        for _ in range(2):
            self.assertIn('patches.json', str(self.model.check_order()))
            (self.root / 'patches').mkdir(exist_ok=True)
        self._gear('Edit', 670)
        with patch.object(patches, 'game_title_id', return_value='CUSA36381'), \
                patch.object(patches, 'game_app_version', return_value='01.04') as version, \
                patch.object(patches, 'eboot_supported') as supported:
            for value in (None, False):
                supported.return_value = value
                self.assertIn('[CONFLICT] Gameplay', self.model.check_order()[0])
                supported.assert_called_with(self.root, gameplay=True)
            supported.return_value = True
            self.assertIn('patches.json', str(self.model.check_order()))
            for value in (None, '01.03'):
                version.return_value = value
                self.assertIn('01.04', self.model.check_order()[0])

    def test_gameplay_review_limit_and_override(self):
        import patches
        self._gear('Edit', 670)
        with patch.object(patches.ReviewBudget, 'charge', side_effect=patches.ReviewLimit('test')):
            self.assertIn('Gameplay — review limit', str(self.model.check_order()))
        with patch.dict(mods.os.environ, VW_GAMEPLAY_FILES='["custom"]', clear=True):
            self.assertIn('[CONFLICT] Gameplay', str(self.model.check_order()))

    def test_duplicate_xml_reports_every_writer(self):
        import gameplay
        import patches
        self.model.game_dir = self.root
        at, raw = gameplay.read_json(self._gear('A', 671))[0]
        self._gear('B', 671)
        folder = self.root / 'patches'
        folder.mkdir()
        meta = ('<Metadata Name="X" AppVer="01.04">'
                f'<Line Address="{at + patches.EBOOT_BASE}" Type="bytes" Value="{raw.hex()}"/></Metadata>')
        (folder / 'one.xml').write_text('<Patch>' + meta * 2 + '</Patch>')
        (self.root / 'patches.json').write_text('{"enabled":["one.xml/X"]}')
        with patch.object(patches, 'game_title_id', return_value='CUSA36381'), \
                patch.object(patches, 'eligible_version', return_value='01.04'), \
                patch.object(patches, 'game_segments', return_value=[(0, at + len(raw))]):
            rows = self.model.check_order()
        self.assertCountEqual([row for row in rows if 'Gameplay/XML' in row], [
            f'[CONFLICT] Gameplay/XML — {name}/gameplay.json → one.xml/X (#{i})'
            for name in 'AB' for i in (1, 2)])

    def test_gameplay_review_matches_launch_and_is_read_only(self):
        import gameplay
        first = self._gear('Base', 671)
        second = self._gear('Balance', 670)
        # Explicit order also checks that the owner names are shown in load order.
        self.config.write_text('{"order":["Base","Balance"]}')
        before = self.config.read_bytes()
        with self.assertRaisesRegex(ValueError, 'Conflicting gameplay'):
            gameplay.compile_files([first, second], [(0, 0x2000000)])
        missing = '[CONFLICT] Gameplay — choose a supported Unicorn Overlord folder'
        self.assertEqual(self.model.check_order(),
                         ['[CONFLICT] Gameplay — Base/gameplay.json → Balance/gameplay.json', missing])
        self.assertEqual(before, self.config.read_bytes())
        self._gear('Balance', 671)
        self.assertEqual(self.model.check_order(),
                         [missing, '[IDENTICAL] Gameplay overlap — Base/gameplay.json → Balance/gameplay.json'])
        self.model.toggle('Base')
        self.assertEqual(self.model.check_order(), [missing])

    def test_switch_gameplay_review_skips_duplicate_and_disabled_components(self):
        import gameplay
        self._gear('Base', 671)
        exefs = self.mods_dir / 'Switch' / 'exefs'
        exefs.mkdir(parents=True)
        offset = 0x276DD68 + 7 * 72 + 58
        header = f'@nsobid-{gameplay.BUILD}\n@flag offset_shift 0x100\n'
        for name, state, value in [('a', 'enabled', '9E02'), ('b', 'enabled', '9E02'),
                                   ('c', 'disabled', '9F02'), ('d', 'enabled', '9F02')]:
            (exefs / (name + '.pchtxt')).write_text(f'{header}@{state}\n{offset:X} {value}\n')
        self.assertEqual(self.model.check_order(), [
            '[CONFLICT] Gameplay — Base/gameplay.json → Switch/exefs/a.pchtxt',
            '[CONFLICT] Gameplay — Switch/exefs/a.pchtxt → Switch/exefs/d.pchtxt',
            '[CONFLICT] Gameplay — choose a supported Unicorn Overlord folder'])
        duplicate = self.mods_dir / 'ZDuplicate/exefs'
        duplicate.mkdir(parents=True)
        (duplicate / 'a.pchtxt').write_bytes((exefs / 'a.pchtxt').read_bytes())
        self.assertFalse(any('ZDuplicate' in line for line in self.model.check_order()))
        self.assertFalse(self.config.exists())

        game = self.root / 'game'
        game.mkdir()
        enabled = [('Base', self.mods_dir / 'Base'), ('Switch', self.mods_dir / 'Switch')]
        with patch.dict(mods.TRANSLATED_ENV, clear=True), patch.object(mods, 'TEXT_LANGUAGE', 'auto'):
            mods.build_overlay(game, self.root / 'out', enabled)
            sources = [Path(p) for p in json.loads(mods.TRANSLATED_ENV['VW_GAMEPLAY_FILES'])]
            self.assertEqual(sources, [self.mods_dir / 'Base/gameplay.json', exefs / 'a.pchtxt',
                                       exefs / 'd.pchtxt'])

    def _archive(self, owner, name, entries, extracted=None):
        folder = self.mods_dir / owner
        folder.mkdir(parents=True, exist_ok=True)
        source = mods.cpk.Memory()
        for key, value in entries.items():
            source.add(key, value)
            if value.startswith(b'CRILAYLA'):
                source.files[key] = (0, len(value), extracted if extracted is not None else 256)
        (folder / name).parent.mkdir(parents=True, exist_ok=True)
        mods.cpk.write(folder / name, {key: (source, key) for key in entries})

    def test_inventory_distinguishes_matching_paths_from_new_files(self):
        key = 'Script/Test.asb'
        self._archive('base', 'Unicorn.CPK', {key: b'unchanged'})
        self.model.game_dir = self.mods_dir / 'base'
        self._archive('Mod', 'Unicorn.CPK', {key: b'unchanged', 'Script/A.asb': b'new'})
        with patch('patches.game_title_id', return_value='CUSA36381'):
            self.assertEqual(self.model.inventory('Mod'), [
                '[Outside base/patch] Unicorn.CPK:Script/A.asb (3 bytes)',
                '[Existing path] Unicorn.CPK:Script/Test.asb (9 → 9 bytes)'])
            self.assertEqual(self.model.inventory('Mod', cancelled=lambda: True), [])

    def test_inventory_counts_effective_translation_entries(self):
        self._archive('base', 'Unicorn.CPK', {'Script/Test.asb': b'data'})
        self.model.game_dir = self.mods_dir / 'base'
        sheet = self.mods_dir / 'Mod/MsgSheet/Menu.json'
        sheet.parent.mkdir(parents=True)
        sheet.write_text('{"01":"first","1":"last"}')
        with patch('patches.game_title_id', return_value='CUSA36381'):
            self.assertEqual(self.model.inventory('Mod'), ['[Translation] MsgSheet/Menu.json (1 entry)'])
            sheet.write_text('["invalid"]')
            with self.assertRaisesRegex(ValueError, 'expected an object'):
                self.model.inventory('Mod')

    def test_archive_review_compares_extracted_entries_and_keeps_owner_order(self):
        raw = b'a' * 256
        packed = b'CRILAYLA' + bytes(8) + raw
        self._archive('Alpha', 'Unicorn.CPK', {'Script/A': raw, 'Script/B': b'one'})
        self._archive('Beta', 'Unicorn.CPK', {'script/a': packed, 'script/b': b'two'})
        # The TOC records the uncompressed size separately from the stored bytes.
        self.assertEqual(self.model.check_order(), [
            '[DIFFERENT] unicorn.cpk/script/b — Alpha → Beta',
            '[IDENTICAL] unicorn.cpk/script/a — Alpha → Beta'])
        self._archive('Gamma', 'Unicorn.CPK', {'script/a': b'b' * 256})
        self.assertIn('[DIFFERENT] unicorn.cpk/script/a — Alpha → Beta → Gamma',
                      self.model.check_order())
        self.assertFalse(self.config.exists())

    def test_whole_archive_replacement_collides_even_for_disjoint_entries(self):
        self.model.game_dir = self.root / 'game'
        self.model.game_dir.mkdir()
        (self.model.game_dir / 'Extra.CPK').touch()
        for name in ('First', 'Second'):
            self._archive(name, 'Extra.CPK', {name: b'data'})
            self._archive(name, 'Script/Nested.CPK', {name: b'other'})
        with patch('patches.game_title_id', return_value='CUSA36381'):
            self.assertCountEqual(self.model.check_order(), [
                'extra.cpk — First → Second', 'script/nested.cpk — First → Second'])

    def test_mismatched_extraction_size_is_unverified(self):
        for owner in ('A', 'B'):
            self._archive(owner, 'Unicorn.CPK', {'item': b'CRILAYLA' + bytes(8 + 256)}, extracted=272)
        self.assertEqual(self.model.check_order(), ['[UNVERIFIED] unicorn.cpk/item — A → B'])

    def test_data_archive_routing_uses_effective_source_per_mod(self):
        game = self.root / 'game'
        game.mkdir()
        (game / 'Script').mkdir()
        for name in ('Unicorn.CPK', 'UnicornPatch.CPK'):
            (game / name).touch()
        self.model.game_dir = game
        key = 'Script/Test.asb'
        self._archive('A', 'Unicorn.CPK', {key: b'base'})
        self._archive('A', 'UnicornPatch.CPK', {key: b'patch'})
        loose = self.mods_dir / 'B' / key
        loose.parent.mkdir(parents=True)
        loose.write_bytes(b'patch')
        with patch('patches.game_title_id', return_value='CUSA36381'):
            self.assertEqual(self.model.check_order(),
                             ['[IDENTICAL] unicornpatch.cpk/script/test.asb — A → B'])
            self._archive('C', 'Unicorn.CPK', {key: b'patch'})
            self.assertEqual(self.model.check_order(),
                             ['[IDENTICAL] unicornpatch.cpk/script/test.asb — A → B → C'])
            override = self.mods_dir / 'A' / key
            override.parent.mkdir()
            override.write_bytes(b'override')
            self.assertEqual(self.model.check_order(),
                             ['[DIFFERENT] unicornpatch.cpk/script/test.asb — A → B → C'])
            self.model.toggle('C')
            self.assertEqual(self.model.check_order(), ['script/test.asb — A → B'])
        self.assertEqual(self.model.check_order(), ['script/test.asb — A → B'])

    def test_unreadable_archive_does_not_hide_other_findings(self):
        for name in ('A', 'B'):
            self._archive(name, 'Unicorn.CPK', {'item': b'abc'})
        (self.mods_dir / 'A' / 'UnicornPatch.CPK').write_bytes(b'CPK ')
        self.assertEqual(self.model.check_order(), [
            '[UNVERIFIED] A/UnicornPatch.CPK — unreadable archive',
            '[IDENTICAL] unicorn.cpk/item — A → B'])

    def test_archive_review_bounds_untrusted_sizes(self):
        forged = b'CRILAYLA' + struct.pack('<II', 2**32 - 1, 0) + bytes(256)
        entries = {'bad': forged, 'large': bytes(513), 'limit': bytes(512)}
        for owner in ('A', 'B'):
            self._archive(owner, 'Unicorn.CPK', entries)
        with patch.object(mod_manager, 'REVIEW_LIMIT', 512):
            self.assertEqual(self.model.check_order(), [
                '[UNVERIFIED] unicorn.cpk/bad — A → B',
                '[UNVERIFIED] unicorn.cpk/large — A → B',
                '[IDENTICAL] unicorn.cpk/limit — A → B'])

    def test_invalid_manifest_is_listable_but_explained_for_enabled_mods(self):
        self._add_dummy_mod('Bad')
        manifest = self.mods_dir / 'Bad' / 'mod.json'
        for invalid in (b'null', b'[]', b'{', bytes([255])):
            with self.subTest(value=invalid):
                manifest.write_bytes(invalid)
                self.assertEqual(self.model.list_mods()[0]['version'], '')
                self.assertEqual(self.model.inspect_mod('Bad')['manifest'], {})
                with self.assertRaisesRegex(ValueError, 'Bad.*mod.json'):
                    self.model.check_order()
                self.model.toggle('Bad')
                self.assertEqual(self.model.check_order(), [])
                self.model.toggle('Bad')
                self.assertEqual(manifest.read_bytes(), invalid)

    def test_loose_translation_review_tracks_numbers_in_load_order(self):
        self.model.game_dir = self.root / 'game'
        self.model.game_dir.mkdir()
        for name, entries in [('A', {'02': 'old', '1': 'same'}), ('B', {'3': 'other'}),
                              ('C', {'2': 'new', '1': 'same'})]:
            path = self.mods_dir / name / 'MsgSheet/Menu.json'
            path.parent.mkdir(parents=True)
            path.write_text(json.dumps(entries), encoding='utf-8-sig')
        with patch('patches.game_title_id', return_value='CUSA36381'):
            self.assertEqual(self.model.check_order(), [
                '[CONFLICT] msgsheet/menu.json — A → C (1 entry: 2)',
                '[IDENTICAL] msgsheet/menu.json — A → C (1 entry: 1)'])
            self.model.toggle('C')
            self.assertEqual(self.model.check_order(), [
                '[DISJOINT] msgsheet/menu.json — A → B'])
            (self.mods_dir / 'B/MsgSheet/Menu.json').write_text('{"1":null}')
            self.assertEqual(self.model.check_order(), [
                '[UNVERIFIED] msgsheet/menu.json — A → B'])

    def test_translation_review_limits_entry_samples_and_bytes(self):
        self.model.game_dir = self.root / 'game'
        self.model.game_dir.mkdir()
        for name in ('A', 'B'):
            path = self.mods_dir / name / 'MsgSheet/Menu.json'
            path.parent.mkdir(parents=True)
            path.write_text(json.dumps({str(n): name for n in reversed(range(12))}))
        with patch('patches.game_title_id', return_value='CUSA36381'):
            self.assertEqual(self.model.check_order(), [
                '[CONFLICT] msgsheet/menu.json — A → B (12 entries: 0, 1, 2, 3, 4, 5, 6, 7, …)'])
            with patch('mod_tools.SHEET_REVIEW_LIMIT', 16):
                self.assertEqual(self.model.check_order(), [
                    '[UNVERIFIED] msgsheet/menu.json — A → B'])

    def test_shared_language_sheets_are_not_treated_as_disjoint_paths(self):
        self.model.game_dir = self.root / 'game'
        self.model.game_dir.mkdir()
        for name, language in [('A', 'US'), ('B', 'FR')]:
            self._archive(name, f'Unicorn_{language}.CPK', {'MsgSheet/Menu.fms': b'data'})
        loose = self.mods_dir / 'C/MsgSheet/Menu.json'
        loose.parent.mkdir(parents=True)
        loose.write_text('{}')
        with patch('patches.game_title_id', return_value='CUSA36381'):
            self.assertEqual(self.model.check_order(), [
                '[SHARED SHEET] msgsheet/menu.fms — A → B → C'])
            self.model.toggle('B')
            self.assertEqual(self.model.check_order(), [
                '[SHARED SHEET] msgsheet/menu.fms — A → C'])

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
        self.assertIn('Unknown has no PC files to compare.', self.model.check_order())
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
