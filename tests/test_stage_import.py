"""Check the launcher protects existing slots when importing battle saves (#143)."""
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

import paths
import switch_save
from test_switch_save import global_data, switch_save as make_save

sys.path.insert(0, str(paths.ROOT / 'launcher'))
import vw_launcher


class StageImport(unittest.TestCase):
    def test_import_choices(self):
        for choice, expected in [(True, [7]), (False, [7, 8]), (None, [])]:
            with self.subTest(choice=choice), tempfile.TemporaryDirectory() as tmp:
                data = Path(tmp)
                source = data / 'switch'
                source.mkdir()
                user = data / 'user'
                title = switch_save.title_dir(user)
                (title / 'GLOBALDATA').mkdir(parents=True)
                index = title / 'GLOBALDATA' / 'UCGLOBALDATA.DAT'
                index.write_bytes(global_data())
                (source / 'UCSAVEFILE07.DAT').write_bytes(make_save(7))
                stage = bytearray(make_save(8))
                stage[0x2c] = 3
                (source / 'UCSAVEFILE08.DAT').write_bytes(stage)
                previous = switch_save.import_save(user, 8, switch_save.convert(make_save(8)))
                before = index.read_bytes()
                with patch.dict(os.environ, VW_USER_DIR=str(user)), patch.object(vw_launcher, 'tk_root'), \
                        patch('tkinter.messagebox.askyesnocancel', return_value=choice), \
                        patch('tkinter.messagebox.askokcancel', return_value=True), \
                        patch('tkinter.messagebox.showinfo'):
                    self.assertEqual(vw_launcher.import_switch_saves(data, source), 0)
                self.assertEqual((title / 'SAVEDATA7').exists(), 7 in expected)
                self.assertEqual(previous.read_bytes()[0x2c] == 3, 8 in expected)
                if 8 not in expected:
                    offset = switch_save.TABLE + 8 * switch_save.RECORD
                    self.assertEqual(index.read_bytes()[offset:], before[offset:])
                if choice is None:
                    self.assertEqual(index.read_bytes(), before)
                    self.assertFalse((user / 'savedata_backups').exists())

    def test_hint_needs_a_slot_load_and_matching_fault(self):
        mount = "Runtime: save data 'SAVEDATA8' mounted at /savedata0 (existing, read-only)\n"
        for offset in ('4435d0', '4436eb', '444200'):
            fault = f'Guest fault (signal 11) at guest offset 0x{offset}'
            self.assertIn('#143', vw_launcher.failure_hint(mount + fault))
            self.assertEqual(vw_launcher.failure_hint(fault), '')
        self.assertEqual(vw_launcher.failure_hint(mount + 'guest offset 0x123'), '')
