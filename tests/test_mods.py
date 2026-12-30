from paths import ROOT
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

spec = importlib.util.spec_from_file_location('bbmods', ROOT / 'scripts/mods.py')
mods = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mods)


class ModTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.game = self.root / 'CUSA36381'
        self.assets = self.game / 'game_data' / 'data'
        self.assets.mkdir(parents=True)
        (self.game / 'eboot.bin').write_bytes(b'original executable')
        (self.assets / 'a.wad').write_bytes(b'original')
        (self.assets / 'b.wad').write_bytes(b'untouched')
        self.moddir = self.root / 'mods'

    def mod(self, name, contents=b'mod', file='a.wad'):
        root = self.moddir / name
        folder = root / 'game_data' / 'data'
        folder.mkdir(parents=True, exist_ok=True)
        (folder / file).write_bytes(contents)
        return root

    def test_merge_replacement_new_file_and_directory_listing(self):
        a = self.mod('A')
        self.mod('A', b'new', 'new.wad')
        result = mods.build_overlay(self.game, self.root / 'out', [('A', a)])
        folder = result / 'game_data' / 'data'
        self.assertEqual((folder / 'a.wad').read_bytes(), b'mod')
        self.assertEqual((folder / 'b.wad').read_bytes(), b'untouched')
        self.assertEqual((folder / 'new.wad').read_bytes(), b'new')
        self.assertEqual({p.name for p in folder.iterdir()}, {'a.wad', 'b.wad', 'new.wad'})
        self.assertEqual((self.assets / 'a.wad').read_bytes(), b'original')
        self.assertFalse((self.assets / 'new.wad').exists())
        self.assertEqual((result / 'eboot.bin').read_bytes(), b'original executable')

    def test_last_mod_wins_and_reordering_changes_winner(self):
        a, b = self.mod('A', b'A'), self.mod('B', b'B')
        for layers, winner in [([('A', a), ('B', b)], b'B'), ([('B', b), ('A', a)], b'A')]:
            result = mods.build_overlay(self.game, self.root / 'out', layers)
            self.assertEqual((result / 'game_data/data/a.wad').read_bytes(), winner)

    def test_selection_disable_and_new_mod(self):
        for name in ['C', 'B', 'A']:
            self.mod(name)
        config = self.root / 'mods.json'
        config.write_text(json.dumps({'order': ['B', 'A', 'deleted'], 'disabled': ['A']}))
        self.assertEqual(mods.selected(self.moddir, config, mods.game_names(self.game)), ['B', 'C'])

    def test_no_mod_returns_original_game(self):
        self.assertEqual(mods.build_overlay(self.game, self.root / 'out', []), self.game)
        self.assertFalse((self.root / 'out').exists())

    def test_directory_conflict_does_not_modify_base(self):
        a = self.mod('A')
        (a / 'game_data/data/a.wad').unlink()
        nested = a / 'game_data/data/b.wad'
        nested.mkdir()
        (nested / 'child').write_bytes(b'bad')
        with self.assertRaises(ValueError):
            mods.build_overlay(self.game, self.root / 'out', [('A', a)])
        self.assertEqual((self.assets / 'b.wad').read_bytes(), b'untouched')
        self.assertEqual(list((self.root / 'out').iterdir()), [])

    def test_mod_symlinks_rejected(self):
        a = self.mod('A')
        try:
            (a / 'game_data/escape').symlink_to(self.assets, target_is_directory=True)
        except OSError:  # Windows without Developer Mode or admin
            self.skipTest('symlinks unavailable')
        with self.assertRaises(ValueError):
            mods.build_overlay(self.game, self.root / 'out', [('A', a)])

    def archive(self, path, files):
        """A CPK of `files` (name -> bytes), stored uncompressed."""
        source = mods.cpk.Memory()
        for name, data in files.items():
            source.add(name, data)
        mods.cpk.write(path, {name: (source, name) for name in files})

    def test_android_pack_reuses_unchanged_records_and_refuses_executables(self):
        import android_mod_pack
        import hashlib
        import io
        import struct
        overlay = self.root / 'overlay'
        overlay.mkdir()
        name = 'UnicornPatch.CPK'
        old = {'OTM/a.otm': b'old', 'Sound/test.awb': b'X' * 2000000}
        self.archive(self.game / name, old)
        self.archive(overlay / name, {**old, 'OTM/a.otm': b'longer change'})
        pack = self.root / 'test.uomod'
        android_mod_pack.export(self.game, overlay, pack)
        self.assertLess(pack.stat().st_size, 65536)
        stream = io.BytesIO(pack.read_bytes())
        self.assertEqual(stream.read(6), b'UOM1\x01\x00')
        length, = struct.unpack('>Q', stream.read(8))
        result = bytearray()
        original = (self.game / name).read_bytes()
        while len(result) < length:
            offset, size = struct.unpack('>qI', stream.read(12))
            result.extend(stream.read(size) if offset == -1 else original[offset:offset + size])
        self.assertEqual(result, (overlay / name).read_bytes())
        self.assertEqual(stream.read(), hashlib.sha256(result).digest())
        (overlay / 'eboot.bin').write_bytes(b'invalid')
        with self.assertRaises(ValueError):
            android_mod_pack.export(self.game, overlay, self.root / 'bad.uomod')

    def test_switch_text_archive_merged_into_language_archives(self):
        merge = {'archives': ('Unicorn_US.CPK',), 'into': ('Unicorn_TW.CPK', 'Unicorn_CN.CPK'), 'skip': ('.ftx',)}
        for name in ('Unicorn_TW.CPK', 'Unicorn_CN.cpk'):
            self.archive(self.game / name, {'GUI/Interface.mbs': b'ps4 ui', 'MsgSheet/UcSysMsg.fms': b'old text'})
        for name, text in (('A', b'switch text'), ('B', b'later text')):
            (self.moddir / name).mkdir(parents=True)
            self.archive(self.moddir / name / 'Unicorn_US.CPK',
                         {'MsgSheet/UcSysMsg.fms': text, 'MsgSheet/UcNew.fms': b'new', 'Help/Help.ftx': b'nvt'})
        with mock.patch.object(mods, 'archive_merge', return_value=merge):
            names = mods.game_names(self.game)
            self.assertEqual(mods.discover(self.moddir, names), ['A', 'B'])
            result = mods.build_overlay(self.game, self.root / 'out', [('A', self.moddir / 'A'), ('B', self.moddir / 'B')])
        for name in ('Unicorn_TW.CPK', 'Unicorn_CN.cpk'):
            archive = mods.cpk.Archive(result / name)
            self.assertEqual(set(archive.files), {'GUI/Interface.mbs', 'MsgSheet/UcSysMsg.fms', 'MsgSheet/UcNew.fms'})
            self.assertEqual(archive.read('MsgSheet/UcSysMsg.fms'), b'later text')
            self.assertEqual(archive.read('GUI/Interface.mbs'), b'ps4 ui')
            self.assertEqual(mods.cpk.Archive(self.game / name).read('MsgSheet/UcSysMsg.fms'), b'old text')
        self.assertFalse((result / 'Unicorn_US.CPK').exists())

    def test_switch_language_archives_become_the_games_western_archives(self):
        merge = {'archives': ('Unicorn_US.CPK', 'Unicorn_FR.CPK'), 'into': ('Unicorn_TW.CPK',),
                 'slots': {'english': 'Unicorn_US.CPK', 'french': 'Unicorn_FR.CPK', 'german': 'Unicorn_DE.CPK'}, 'skip': ('.ftx',)}
        self.archive(self.game / 'Unicorn_TW.CPK', {'MsgSheet/UcSysMsg.fms': b'chinese'})
        languages = self.root / 'languages'
        (languages / 'romfs').mkdir(parents=True)
        self.archive(languages / 'Unicorn_FR.CPK',
                     {'MsgSheet/UcSysMsg.fms': b'francais', 'GUI/Interface.mbs': b'ui fr', 'Help/Help.ftx': b'nvt'})
        self.archive(languages / 'romfs' / 'unicorn_de.cpk', {'MsgSheet/UcSysMsg.fms': b'deutsch'})
        (languages / 'Unicorn.CPK').write_bytes(b'not a language archive')
        (self.moddir / 'Fix').mkdir(parents=True)
        self.archive(self.moddir / 'Fix' / 'Unicorn_FR.CPK', {'MsgSheet/UcSysMsg.fms': b'francais corrige'})
        with mock.patch.object(mods, 'archive_merge', return_value=merge):
            result = mods.build_overlay(self.game, self.root / 'out', [], languages, 'french')
            german = mods.build_overlay(self.game, self.root / 'out', [], languages, 'german')
            fixed = mods.build_overlay(self.game, self.root / 'out', [('Fix', self.moddir / 'Fix')], languages, 'french')
            none = mods.build_overlay(self.game, self.root / 'out', [], self.root / 'missing', 'french')
            chinese = mods.build_overlay(self.game, self.root / 'out', [], languages, 'traditional_chinese')
        french = mods.cpk.Archive(result / 'Unicorn_FR.CPK')
        self.assertEqual(set(french.files), {'MsgSheet/UcSysMsg.fms', 'GUI/Interface.mbs'})
        self.assertEqual(french.read('MsgSheet/UcSysMsg.fms'), b'francais')
        self.assertFalse((result / 'Unicorn_DE.CPK').exists())  # only the chosen language's archive
        self.assertEqual(mods.cpk.Archive(german / 'Unicorn_DE.CPK').read('MsgSheet/UcSysMsg.fms'), b'deutsch')
        self.assertFalse((result / 'Unicorn_US.CPK').exists())
        self.assertEqual(mods.cpk.Archive(result / 'Unicorn_TW.CPK').read('MsgSheet/UcSysMsg.fms'), b'chinese')
        # A mod's archive goes over the Switch one, and still into the Chinese archive as before.
        self.assertEqual(mods.cpk.Archive(fixed / 'Unicorn_FR.CPK').read('MsgSheet/UcSysMsg.fms'), b'francais corrige')
        self.assertEqual(mods.cpk.Archive(fixed / 'Unicorn_FR.CPK').read('GUI/Interface.mbs'), b'ui fr')
        self.assertEqual(mods.cpk.Archive(fixed / 'Unicorn_TW.CPK').read('MsgSheet/UcSysMsg.fms'), b'francais corrige')
        self.assertEqual(none, self.game.resolve())
        self.assertEqual(chinese, self.game.resolve())  # no view, so no new preparation at start

    def test_converted_textures_are_kept_for_the_next_start(self):
        cache = self.root / 'switch_textures'
        calls = []
        with mock.patch.object(mods.Pictures, '_convert', staticmethod(
                lambda stored, template: calls.append(stored) or stored.upper())):
            first = mods.Pictures(self.game, {}, cache)
            self.assertEqual(first._cached(b'font', b'template'), b'FONT')
            self.assertEqual(first._cached(b'old', None), b'OLD')
            again = mods.Pictures(self.game, {}, cache)  # the next start: only the font
            self.assertEqual(again._cached(b'font', b'template'), b'FONT')
            again.prune()
        self.assertEqual(calls, [b'font', b'old'])
        self.assertEqual(len(list(cache.iterdir())), 1)

    def test_older_switch_sheets_get_the_games_entry_numbers(self):
        import fms
        def sheet(strings):
            header = (b'FMSB' + bytes(4) + (0x20).to_bytes(4, 'little') + bytes(8)
                      + len(strings).to_bytes(4, 'little') + (1).to_bytes(4, 'little') + bytes(4))
            return fms.build(strings, fms.build([''] * len(strings), header))
        merge = {'slots': {'french': 'Unicorn_FR.CPK'}, 'english_from': ('Unicorn_TW.CPK',), 'skip': ('.ftx',)}
        self.archive(self.game / 'Unicorn_TW.CPK', {
            'MsgSheet/UcOption.fms': sheet(['選項'] * 4),
            'MsgSheet/UcSysMsg.fms': sheet(['請稍候'] * 3),
            'MsgSheet/UcHelpList.fms': sheet(['說明'] * 2)})
        languages = self.root / 'languages'
        languages.mkdir()
        # Switch 1.0.0: the update added an entry in the middle of UcOption and one at the end of
        # UcSysMsg; UcHelpList is unchanged.
        self.archive(languages / 'Unicorn_FR.CPK', {
            'MsgSheet/UcOption.fms': sheet(['Options', 'Son', 'Langue']),
            'MsgSheet/UcSysMsg.fms': sheet(['Oui', 'Non']),
            'MsgSheet/UcHelpList.fms': sheet(['Aide', 'Carte']),
            'GUI/Interface.mbs': b'1.0.0 layout', 'Help/Help_00.ftx': b'nvt'})
        table = self.root / 'switch_text_100.json'
        table.write_text(json.dumps({'MsgSheet/UcOption.fms': {'from': 3, 'to': 4, 'runs': [[0, 0, 1], [2, 1, 2]]}}))
        with mock.patch.object(mods, 'archive_merge', return_value=merge), mock.patch.object(mods, 'SWITCH_100', table):
            result = mods.build_overlay(self.game, self.root / 'out', [], languages, 'french')
        french = mods.cpk.Archive(result / 'Unicorn_FR.CPK')
        def strings(name):
            return fms.parse(mods.cpk.crilayla(french.read(name)))
        # An entry the update added keeps the game's own text.
        self.assertEqual(strings('MsgSheet/UcOption.fms'), ['Options', '\u9078\u9805', 'Son', 'Langue'])
        self.assertEqual(strings('MsgSheet/UcSysMsg.fms'), ['Oui', 'Non', '\u8acb\u7a0d\u5019'])  # no map: filled at the end
        self.assertEqual(strings('MsgSheet/UcHelpList.fms'), ['Aide', 'Carte'])
        # Only the text of a 1.0.0 archive: its UI layout lacks the rows added later.
        self.assertEqual(set(french.files), {'MsgSheet/UcOption.fms', 'MsgSheet/UcSysMsg.fms', 'MsgSheet/UcHelpList.fms'})

    def test_english_patch_archive_becomes_the_english_archive_when_english_is_chosen(self):
        import fms
        merge = {'slots': {'english': 'Unicorn_US.CPK'}, 'english_from': ('Unicorn_TW.CPK', 'Unicorn_CN.CPK'), 'skip': ('.ftx',)}
        template = fms.build([''], b'FMSB' + bytes(4) + (0x20).to_bytes(4, 'little') + bytes(8)
                             + (1).to_bytes(4, 'little') + (1).to_bytes(4, 'little') + bytes(4))
        chinese = fms.build(['\u8acb\u7a0d\u5019\u3002\u8acb\u7a0d\u5019\u3002'], template)
        english = fms.build(['Please wait. Saving the game in progress.'], template)
        self.archive(self.game / 'Unicorn_TW.CPK', {'MsgSheet/UcSysMsg.fms': chinese})
        self.archive(self.game / 'Unicorn_CN.CPK', {'MsgSheet/UcSysMsg.fms': english, 'GUI/Interface.mbs': b'ui',
                                                   'Help/Help_00.ftx': b'ps4 picture',
                                                   'MsgSheet/UcScriptMsgConv.fms': b'one\ntwo',
                                                   'MsgSheet/UcScriptMsgConv_original.fms': b'one two'})
        with mock.patch.object(mods, 'archive_merge', return_value=merge):
            result = mods.build_overlay(self.game, self.root / 'out', [], None, 'english')
            other = mods.build_overlay(self.game, self.root / 'out', [], None, 'traditional_chinese')
            self.assertEqual(mods.TEXT_LANGUAGE, 'traditional_chinese')
            default = mods.build_overlay(self.game, self.root / 'out', [], None, 'auto')
            self.assertEqual(mods.TEXT_LANGUAGE, 'english')  # Game Default is English with the patch
        us = mods.cpk.Archive(result / 'Unicorn_US.CPK')
        self.assertEqual(us.read('MsgSheet/UcSysMsg.fms'), english)
        self.assertEqual(us.read('GUI/Interface.mbs'), b'ui')
        self.assertEqual(us.read('Help/Help_00.ftx'), b'ps4 picture')  # the patch's pictures are PS4 ones
        self.assertEqual(us.read('MsgSheet/UcScriptMsgConv.fms'), b'one two')  # the game breaks the lines
        self.assertEqual(other, self.game.resolve())  # no view otherwise
        self.assertEqual(mods.cpk.Archive(default / 'Unicorn_US.CPK').read('MsgSheet/UcSysMsg.fms'), english)
        # A translation mod is read in Chinese mode: Game Default stays there.
        (self.moddir / 'Portuguese').mkdir(parents=True)
        self.archive(self.moddir / 'Portuguese' / 'Unicorn_US.CPK', {'MsgSheet/UcSysMsg.fms': english})
        with mock.patch.object(mods, 'archive_merge', return_value={**merge, 'archives': ('Unicorn_US.CPK',), 'into': ('Unicorn_TW.CPK',)}):
            translated = mods.build_overlay(self.game, self.root / 'out', [('Portuguese', self.moddir / 'Portuguese')], None, 'auto')
        self.assertEqual(mods.TEXT_LANGUAGE, 'auto')
        self.assertFalse((translated / 'Unicorn_US.CPK').exists())
        # The patch installed as a mod over the official (Chinese) dump.
        (self.moddir / 'Patch').mkdir()
        newer = fms.build(['Please wait. The game is being saved.'], template)
        self.archive(self.moddir / 'Patch' / 'Unicorn_TW.CPK', {'MsgSheet/UcSysMsg.fms': newer})
        with mock.patch.object(mods, 'archive_merge', return_value=merge):
            patched = mods.build_overlay(self.game, self.root / 'out', [('Patch', self.moddir / 'Patch')], None, 'auto')
        self.assertEqual(mods.TEXT_LANGUAGE, 'english')
        self.assertEqual(mods.cpk.Archive(patched / 'Unicorn_US.CPK').read('MsgSheet/UcSysMsg.fms'), newer)  # the mod wins
        self.assertTrue(mods.english_text(self.game / 'Unicorn_CN.CPK'))
        self.assertFalse(mods.english_text(self.game / 'Unicorn_TW.CPK'))

    def test_template_export_preserves_existing_work_and_discards_partial_results(self):
        import fms
        game_text = self.game / 'Unicorn_TW.CPK'
        template = b'FMSB' + bytes(4) + (32).to_bytes(4, 'little') + bytes(8) + bytes([1]) + bytes(11)
        sheet = fms.build(['Original'], template)
        self.archive(game_text, {'MsgSheet/Menu.fms': sheet})
        dest = self.root / 'template'
        self.assertEqual(fms.export(self.game, dest), 1)
        menu = dest / 'MsgSheet/Menu.json'
        menu.write_text('edited')
        with self.assertRaises(FileExistsError):
            fms.export(self.game, dest)
        self.assertEqual(menu.read_text(), 'edited')
        self.archive(game_text, {'MsgSheet/Menu.fms': sheet, 'MsgSheet/Z.fms': b'bad'})
        with self.assertRaises(ValueError):
            fms.export(self.game, self.root / 'another')
        self.assertFalse((self.root / 'another/MsgSheet').exists())

    def test_translation_sheets_merged_into_language_archives(self):
        import fms
        merge = {'archives': (), 'into': ('Unicorn_TW.CPK', 'Unicorn_CN.CPK'), 'folders': ('MsgSheet',)}
        template = fms.build(['', '', ''], b'FMSB' + bytes(4) + (0x20).to_bytes(4, 'little') + bytes(8)
                             + (3).to_bytes(4, 'little') + (3).to_bytes(4, 'little') + bytes(4))
        sheet = fms.build(['Options', 'Music Volume', 'Off'], template)
        for name in ('Unicorn_TW.CPK', 'Unicorn_CN.cpk'):
            self.archive(self.game / name, {'MsgSheet/UcOption.fms': sheet, 'GUI/Interface.mbs': b'ui'})
        a, b = self.moddir / 'A' / 'MsgSheet', self.moddir / 'B' / 'MsgSheet'
        a.mkdir(parents=True)
        b.mkdir(parents=True)
        (a / 'UcOption.json').write_text('{"0": "Opciones", "2": "No"}', encoding='utf-8')
        (a / 'README.txt').write_text('ignored')
        (b / 'ucoption.json').write_text('{"1": "Volumen de la música"}', encoding='utf-8')
        with mock.patch.object(mods, 'archive_merge', return_value=merge):
            names = mods.game_names(self.game)
            self.assertEqual(mods.discover(self.moddir, names), ['A', 'B'])
            result = mods.build_overlay(self.game, self.root / 'out', [('A', self.moddir / 'A'), ('B', self.moddir / 'B')])
        for name in ('Unicorn_TW.CPK', 'Unicorn_CN.cpk'):
            archive = mods.cpk.Archive(result / name)
            self.assertEqual(set(archive.files), {'MsgSheet/UcOption.fms', 'GUI/Interface.mbs'})
            self.assertEqual(fms.parse(archive.read('MsgSheet/UcOption.fms')), ['Opciones', 'Volumen de la música', 'No'])
            self.assertEqual(fms.parse(mods.cpk.Archive(self.game / name).read('MsgSheet/UcOption.fms')),
                             ['Options', 'Music Volume', 'Off'])

    def test_switch_story_lines_rewrapped_for_ps4_boxes(self):
        import fms
        merge = {'archives': ('Unicorn_US.CPK',), 'into': ('Unicorn_TW.CPK',),
                 'rewrap': ('MsgSheet/UcScriptMsgConv.fms',)}
        template = fms.build(['', '', ''], b'FMSB' + bytes(4) + (0x20).to_bytes(4, 'little') + bytes(8)
                             + (3).to_bytes(4, 'little') + (3).to_bytes(4, 'little') + bytes(4))
        ps4 = ['I beg you, my queen. Take leave of this place\nwhile you\'re still able.', 'Wait.',
               'A help page the game wraps by itself, ' * 3]
        switch = ['Eu lhe imploro, minha rainha. #w(30)Deixe este lugar enquanto ainda pode.',
                  'Espere.', 'Uma página de ajuda que o jogo quebra sozinho, ' * 3]
        self.archive(self.game / 'Unicorn_TW.CPK', {'MsgSheet/UcScriptMsgConv.fms': fms.build(ps4, template)})
        (self.moddir / 'A').mkdir(parents=True)
        self.archive(self.moddir / 'A' / 'Unicorn_US.CPK', {'MsgSheet/UcScriptMsgConv.fms': fms.build(switch, template)})
        with mock.patch.object(mods, 'archive_merge', return_value=merge):
            result = mods.build_overlay(self.game, self.root / 'out', [('A', self.moddir / 'A')])
        text = fms.parse(mods.cpk.Archive(result / 'Unicorn_TW.CPK').read('MsgSheet/UcScriptMsgConv.fms'))
        self.assertEqual(text, ['Eu lhe imploro, minha rainha. #w(30)Deixe este lugar\nenquanto ainda pode.',
                                'Espere.', switch[2]])

    def test_translation_entry_out_of_range_rejected(self):
        import fms
        merge = {'archives': (), 'into': ('Unicorn_TW.CPK',), 'folders': ('MsgSheet',)}
        template = b'FMSB' + bytes(4) + (0x20).to_bytes(4, 'little') + bytes(8) + (1).to_bytes(4, 'little') + bytes(8)
        self.archive(self.game / 'Unicorn_TW.CPK', {'MsgSheet/UcOption.fms': fms.build(['Options'], template)})
        folder = self.moddir / 'A' / 'MsgSheet'
        folder.mkdir(parents=True)
        (folder / 'UcOption.json').write_text('{"5": "x"}', encoding='utf-8')
        with mock.patch.object(mods, 'archive_merge', return_value=merge), self.assertRaises(ValueError):
            mods.build_overlay(self.game, self.root / 'out', [('A', self.moddir / 'A')])

    def test_executable_replacement_rejected(self):
        a = self.mod('A')
        (a / 'eboot.bin').write_bytes(b'unsupported')
        with self.assertRaises(ValueError):
            mods.build_overlay(self.game, self.root / 'out', [('A', a)])

    def test_shadps4_sibling_folder_and_global_disable(self):
        legacy = Path(str(self.game) + '-mods')
        folder = legacy / 'game_data/data'
        folder.mkdir(parents=True)
        (folder / 'a.wad').write_bytes(b'legacy')
        for enabled, expected in [('1', b'legacy'), ('0', b'original')]:
            result = subprocess.run([sys.executable, str(ROOT / 'scripts/mods.py'), str(self.game),
                '--out', str(self.root / 'out'), '--mods-dir', str(self.moddir), '--enabled', enabled],
                capture_output=True, text=True, check=True)
            self.assertEqual((Path(result.stdout.splitlines()[0]) / 'game_data/data/a.wad').read_bytes(), expected)

    def test_direct_switch_exefs_directory_is_reported(self):
        directory = self.moddir / 'exefs'
        directory.mkdir(parents=True)
        (directory / 'main.pchtxt').write_text('@enabled\n00000010 12345678\n')
        result = subprocess.run([sys.executable, str(ROOT / 'scripts/mods.py'), str(self.game),
            '--out', str(self.root / 'out'), '--mods-dir', str(self.moddir)],
            capture_output=True, text=True, check=True)
        self.assertIn('main.pchtxt', result.stderr)
        self.assertIn('cannot run directly', result.stderr)

    def test_app0_wrapped_mod_discovered(self):
        self.moddir.mkdir()
        (self.moddir / 'Wrapped/app0/game_data').mkdir(parents=True)
        self.assertEqual(mods.discover(self.moddir, mods.game_names(self.game)), ['Wrapped'])

    def test_other_case_replaces_the_game_file(self):
        root = self.moddir / 'Upper'
        (root / 'GAME_DATA/Data').mkdir(parents=True)
        (root / 'GAME_DATA/Data/A.WAD').write_bytes(b'upper')
        result = mods.build_overlay(self.game, self.root / 'out', [('Upper', root)])
        folder = result / 'game_data/data'
        self.assertEqual((folder / 'a.wad').read_bytes(), b'upper')
        self.assertEqual({p.name for p in folder.iterdir()}, {'a.wad', 'b.wad'})
        self.assertEqual({p.name for p in result.iterdir()}, {'game_data', 'eboot.bin'})

    def test_wrapped_layouts(self):
        layouts = {'Archive': 'Archive v1.2/game_data/data', 'Nested': 'Nested/app0/game_data/data'}
        for name, path in layouts.items():
            folder = self.moddir / name / path
            folder.mkdir(parents=True)
            (folder / 'a.wad').write_bytes(name.encode())
        (self.moddir / 'Archive/readme.txt').write_text('notes')
        (self.moddir / 'Junk/stuff').mkdir(parents=True)
        self.assertEqual(mods.discover(self.moddir, mods.game_names(self.game)), ['Archive', 'Nested'])
        for name in layouts:
            with self.subTest(name=name):
                result = mods.build_overlay(self.game, self.root / 'out',
                                            [(name, self.moddir / name)])
                self.assertEqual((result / 'game_data/data/a.wad').read_bytes(), name.encode())

    def test_top_level_archive_replaced_and_system_files_refused(self):
        (self.game / 'Data.CPK').write_bytes(b'original archive')
        root = self.moddir / 'Archive'
        root.mkdir(parents=True)
        (root / 'data.cpk').write_bytes(b'mod archive')
        (root / 'readme.txt').write_text('notes')
        result = mods.build_overlay(self.game, self.root / 'out', [('Archive', root)])
        self.assertEqual((result / 'Data.CPK').read_bytes(), b'mod archive')
        self.assertFalse((result / 'readme.txt').exists())
        (root / 'eboot.bin').write_bytes(b'patched')
        with self.assertRaises(ValueError):
            mods.build_overlay(self.game, self.root / 'out', [('Archive', root)])

    def test_invalid_profile_fails(self):
        self.mod('A')
        config = self.root / 'mods.json'
        config.write_text('{"disabled":"A"}')
        with self.assertRaises(ValueError):
            mods.selected(self.moddir, config, mods.game_names(self.game))

    def test_run_uses_overlay_propagates_exit_and_cleans_view(self):
        self.mod('A')
        probe = self.root / 'probe'
        probe.write_text('import json,sys,os\nfrom pathlib import Path\n'
            'game=Path(sys.argv[sys.argv.index("--app0")+1])\n'
            'Path(os.environ["VW_DATA_DIR"],"mounted.json").write_text(json.dumps({\n'
            '"path":str(game),"content":(game/"game_data/data/a.wad").read_text()}))\n'
            'sys.exit(7)\n')
        env = dict(VW_PROBE=str(probe), VW_DATA_DIR=str(self.root), VW_GAME_DIR=str(self.game),
            VW_MODS_DIR=str(self.moddir), VW_MODS_ENABLED='1', VW_MODS_CONFIG=str(self.root/'mods.json'))
        spec = importlib.util.spec_from_file_location('vwrun', ROOT / 'run.py')
        run = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(run)
        real_script = run.run_script
        # The fake game has no eboot to prepare: only the mods step runs.
        run.run_script = lambda name, *args, **kw: real_script(name, *args, **kw) if name == 'mods.py' else None
        cwd = os.getcwd()
        self.addCleanup(os.chdir, cwd)
        real_run = run.LOG.run
        def launch(command, **kwargs):
            # The fake probe is Python, not a native executable. Windows cannot
            # execute a shebang script directly; retain a real child process on both OSes.
            if command[0] == str(probe):
                command = [sys.executable, *command]
            return real_run(command, **kwargs)
        with mock.patch.dict(os.environ, env), mock.patch.object(sys, 'argv', ['run.py']), \
             mock.patch.object(run.LOG, 'run', side_effect=launch):
            self.assertEqual(run.entrypoint(), 7)
        mounted = json.loads((self.root / 'mounted.json').read_text())
        self.assertEqual(mounted['content'], 'mod')
        self.assertFalse(Path(mounted['path']).exists())
        self.assertEqual((self.assets/'a.wad').read_bytes(), b'original')

    def test_windows_non_ntfs_junction_and_hardlink_fallback(self):
        # Simulates Windows without Developer Mode on a non-NTFS drive (exFAT/FAT32, #121):
        # symlink_to fails, _winapi.CreateJunction creates the destination directory and then
        # raises WinError 1 ("Incorrect function"), and os.link also fails.
        merge = {'archives': ('Unicorn_US.CPK',), 'into': ('Unicorn_TW.CPK',), 'skip': ()}
        self.archive(self.game / 'Unicorn_TW.CPK', {'MsgSheet/UcSysMsg.fms': b'base'})
        mod_root = self.moddir / 'Mixed'
        (mod_root / 'GAME_DATA/Data').mkdir(parents=True)
        (mod_root / 'GAME_DATA/Data/A.WAD').write_bytes(b'mixed-case mod')
        self.archive(mod_root / 'Unicorn_US.CPK', {'MsgSheet/UcSysMsg.fms': b'merged'})

        fake_winapi = mock.MagicMock()

        def failing_junction(target, link):
            # Matches CPython Modules/_winapi.c: CreateDirectoryW succeeds before
            # FSCTL_SET_REPARSE_POINT fails, leaving an empty directory behind.
            os.mkdir(link)
            raise OSError(1, 'Incorrect function')

        fake_winapi.CreateJunction.side_effect = failing_junction

        with mock.patch.object(mods, 'archive_merge', return_value=merge), \
             mock.patch.object(mods, 'WINDOWS', True), \
             mock.patch.object(Path, 'symlink_to', side_effect=OSError(1314, 'privilege not held')), \
             mock.patch.object(mods.os, 'link', side_effect=OSError(1, 'Incorrect function')), \
             mock.patch.dict(sys.modules, {'_winapi': fake_winapi}):
            result = mods.build_overlay(self.game, self.root / 'out', [('Mixed', mod_root)])

        self.assertEqual(result.parent, (self.root / 'out').resolve())
        self.assertEqual((result / 'game_data/data/a.wad').read_bytes(), b'mixed-case mod')
        self.assertEqual((result / 'game_data/data/b.wad').read_bytes(), b'untouched')
        self.assertEqual(mods.cpk.Archive(result / 'Unicorn_TW.CPK').read('MsgSheet/UcSysMsg.fms'), b'merged')
        self.assertEqual((self.assets / 'a.wad').read_bytes(), b'original')
        self.assertEqual(mods.cpk.Archive(self.game / 'Unicorn_TW.CPK').read('MsgSheet/UcSysMsg.fms'), b'base')

        # A mod file colliding with a game directory must still fail with a conflict error.
        conflict = self.moddir / 'Conflict'
        (conflict / 'game_data').mkdir(parents=True)
        (conflict / 'game_data/data').write_bytes(b'file over dir')
        with mock.patch.object(mods, 'WINDOWS', True), \
             mock.patch.object(Path, 'symlink_to', side_effect=OSError(1314, 'privilege not held')), \
             mock.patch.object(mods.os, 'link', side_effect=OSError(1, 'Incorrect function')), \
             mock.patch.dict(sys.modules, {'_winapi': fake_winapi}), \
             self.assertRaises(ValueError):
            mods.build_overlay(self.game, self.root / 'out2', [('Conflict', conflict)])

    def test_build_overlay_cleanup_error_preserves_original_error(self):
        a = self.mod('A')
        real_rmtree = mods.shutil.rmtree

        def fail_overlay_cleanup(path, *args, **kwargs):
            if 'mod-game-' in str(path):
                raise PermissionError('locked')
            return real_rmtree(path, *args, **kwargs)

        with mock.patch.object(mods, 'make_link', side_effect=OSError(28, 'No space left on device')), \
             mock.patch.object(mods.shutil, 'rmtree', side_effect=fail_overlay_cleanup):
            with self.assertRaises(OSError) as ctx:
                mods.build_overlay(self.game, self.root / 'out', [('A', a)])
        self.assertEqual(ctx.exception.errno, 28)

    def test_windows_overlay_uses_sibling_only_when_hardlinks_work_there(self):
        a = self.mod('A')
        out = self.root / 'out'
        # Sibling works, out does not -> overlay goes beside game, cache stays under out.
        with mock.patch.object(mods, 'WINDOWS', True), \
             mock.patch.object(mods, 'symlinks_work', return_value=False), \
             mock.patch.object(mods, '_hardlinks_work', side_effect=[False, True]):
            result = mods.build_overlay(self.game, out, [('A', a)])
        self.assertEqual(result.parent, self.game.parent.resolve())
        mods.shutil.rmtree(result)

        # Neither out nor sibling supports hardlinks -> overlay stays in out.
        with mock.patch.object(mods, 'WINDOWS', True), \
             mock.patch.object(mods, 'symlinks_work', return_value=False), \
             mock.patch.object(mods, '_hardlinks_work', side_effect=[False, False]):
            result = mods.build_overlay(self.game, out, [('A', a)])
        self.assertEqual(result.parent, out.resolve())

    def test_windows_non_ntfs_multi_mod_overwrite_and_nested_new_dir(self):
        # Two mods touching the same file plus a nested new directory on exFAT/FAT32 (#121).
        mod_a = self.moddir / 'A'
        (mod_a / 'game_data/data/extra').mkdir(parents=True)
        (mod_a / 'game_data/data/a.wad').write_bytes(b'from-a')
        (mod_a / 'game_data/data/extra/new.wad').write_bytes(b'added-a')
        mod_b = self.moddir / 'B'
        (mod_b / 'game_data/data/extra').mkdir(parents=True)
        (mod_b / 'game_data/data/a.wad').write_bytes(b'from-b')
        (mod_b / 'game_data/data/extra/new.wad').write_bytes(b'added-b')
        fake_winapi = mock.MagicMock()

        def failing_junction(target, link):
            os.mkdir(link)
            raise OSError(1, 'Incorrect function')

        fake_winapi.CreateJunction.side_effect = failing_junction

        with mock.patch.object(mods, 'WINDOWS', True), \
             mock.patch.object(Path, 'symlink_to', side_effect=OSError(1314, 'privilege not held')), \
             mock.patch.object(mods.os, 'link', side_effect=OSError(1, 'Incorrect function')), \
             mock.patch.dict(sys.modules, {'_winapi': fake_winapi}):
            result = mods.build_overlay(self.game, self.root / 'out-multi', [('A', mod_a), ('B', mod_b)])

        self.assertEqual((result / 'game_data/data/a.wad').read_bytes(), b'from-b')
        self.assertEqual((result / 'game_data/data/b.wad').read_bytes(), b'untouched')
        self.assertEqual((result / 'game_data/data/extra/new.wad').read_bytes(), b'added-b')
        self.assertEqual((self.assets / 'a.wad').read_bytes(), b'original')

    def test_windows_non_ntfs_rejects_non_empty_leftover_and_cycles(self):
        fake_winapi = mock.MagicMock()

        def dirty_failing_junction(target, link):
            os.mkdir(link)
            (Path(link) / 'unexpected').write_bytes(b'x')
            raise OSError(1, 'Incorrect function')

        fake_winapi.CreateJunction.side_effect = dirty_failing_junction
        dst = self.root / 'dirty-dst'
        with mock.patch.object(mods, 'WINDOWS', True), \
             mock.patch.object(Path, 'symlink_to', side_effect=OSError(1314, 'privilege not held')), \
             mock.patch.dict(sys.modules, {'_winapi': fake_winapi}), \
             self.assertRaises(OSError):
            mods.make_link(dst, self.assets)

        # Directory cycle during recursive fallback must raise ValueError instead of infinite recursion.
        loop_dir = self.root / 'loop'
        loop_dir.mkdir()
        (loop_dir / 'self').symlink_to(loop_dir, target_is_directory=True)
        fake_winapi.CreateJunction.side_effect = OSError(1, 'Incorrect function')
        with mock.patch.object(mods, 'WINDOWS', True), \
             mock.patch.object(Path, 'symlink_to', side_effect=OSError(1314, 'privilege not held')), \
             mock.patch.dict(sys.modules, {'_winapi': fake_winapi}), \
             self.assertRaises(ValueError):
            mods.make_link(self.root / 'loop-out', loop_dir)
