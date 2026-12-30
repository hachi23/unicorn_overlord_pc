"""Regression coverage for the map teardown crash in issue #143."""
import struct
import tempfile
import unittest
from pathlib import Path

import paths
import switch_save as ss
from test_switch_save import switch_save


class GatheringSpots(unittest.TestCase):
    start = ss.SYMBOL_START + 0x100

    def sample(self, count=9):
        data = bytearray(ss.PS4_SIZE)
        struct.pack_into('<4sII', data, 4, ss.MAGIC, ss.VERSION, ss.PS4_SIZE)
        struct.pack_into('<II', data, ss.SPOT_COUNT - 4, 1, count)
        struct.pack_into('<I', data, self.start - 0x60, 21)
        for i in range(count):
            offset = self.start + i * 0x90
            struct.pack_into('<IIIII', data, offset, 685, i, 38, 0xcccccccc, 3)
            struct.pack_into('<IIIIII', data, offset + 32, 4, 0, i, 0, 22, 100)
            data[offset + 143] = i % 256
        data[ss.SYMBOL_END] = 99
        return data

    def test_import_realigns_each_symbol_and_leaves_following_block(self):
        data = bytearray(switch_save())
        src = self.sample()
        data[0x21faf0:0x29fb51] = src[ss.SYMBOL_COUNTS:ss.SYMBOL_END+1]
        result = bytearray(ss.convert(data))
        self.assertEqual(len(result), ss.PS4_SIZE)
        for i in range(9):
            pos = self.start + i * 128
            self.assertEqual(struct.unpack_from('<5I', result, pos), (685, i, 38, 3, 4))
            self.assertEqual(result[pos+32], 22)
            self.assertEqual(result[pos+127], i)
        self.assertEqual(result[ss.SYMBOL_END], 99)
        self.assertFalse(any(result[self.start+9*128:ss.SYMBOL_END]))
        self.assertEqual(ss.convert_spots(result, repair=True), 0)

    def test_repair_requires_opt_in_for_truncated_resave(self):
        data = self.sample(535)
        for i in range(4, 476, 8):
            data[self.start + i*144 + 48] = 20
        data[self.start+535*128:ss.SYMBOL_END] = bytes(ss.SYMBOL_END-self.start-535*128)
        with tempfile.TemporaryDirectory() as tmp:
            user = Path(tmp)
            path = ss.title_dir(user) / 'SAVEDATA7' / 'UCSAVEFILE.DATA'
            path.parent.mkdir(parents=True)
            path.write_bytes(data)
            elf = user / 'eboot.elf'
            elf.touch()
            with self.assertRaises(ss.DamagedSpots):
                ss.repair(user, 7, elf)
            self.assertEqual(path.read_bytes(), data)
            self.assertEqual(ss.repair(user, 7, elf, allow_partial=True), 417)
            self.assertEqual(struct.unpack_from('<I', path.read_bytes(), ss.SPOT_COUNT)[0], 417)
            self.assertEqual(ss.repair(user, 7, elf), 0)
            self.assertEqual(next((user / 'savedata_backups').rglob(path.name)).read_bytes(), data)

    def test_unknown_corruption_rejected_even_in_salvage_mode(self):
        data = self.sample()
        data[self.start + 3*144 + 48] = 99
        before = bytes(data)
        with self.assertRaises(ValueError):
            ss.convert_spots(data, repair=True, allow_partial=True)
        self.assertEqual(data, before)

    def test_resolve_gathering_name_from_local_map_script(self):
        import cpk
        import switch_names
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            archive = cpk.Memory()
            script = 'Script/Fl_OW.asb'
            name = '採取地点_TEST'.encode()
            archive.add(script, b'\x01' + name + b'\x02')
            cpk.write(root / 'UnicornPatch.CPK', {script: (archive, script)})
            keys = switch_names.dictionary(game_dir=root)
            self.assertEqual(keys[switch_names.switch_key(name)], switch_names.ps4_key(name))

    def test_length_prefixed_map_keys_next_to_other_script_names(self):
        import cpk
        import switch_names
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            archive = cpk.Memory()
            script = 'Script/Fl_OW.asb'
            name = b'FL_OW_STAGECLEAR_A_2'
            archive.add(script, b'previous' + bytes([len(name) * 2]) + name + b'2SearchPoint')
            cpk.write(root / 'Unicorn.CPK', {script: (archive, script)})
            keys = switch_names.dictionary(game_dir=root)
            self.assertEqual(keys[switch_names.switch_key(name)], switch_names.ps4_key(name))
            self.assertNotIn(switch_names.switch_key(b'SearchPoint'), keys)

    def test_stage_recovery_creates_separate_overworld_slot(self):
        from test_switch_save import global_data
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as tmp:
            user = Path(tmp)
            title = ss.title_dir(user)
            index = title / 'GLOBALDATA' / 'UCGLOBALDATA.DAT'
            index.parent.mkdir(parents=True)
            global_bytes = global_data()
            dest = ss.TABLE + 9 * ss.RECORD
            global_bytes[dest+4:dest+8] = b'FNSD'
            index.write_bytes(global_bytes)
            data = self.sample()
            data[16] = 8
            data[44] = 3
            data[48] = 1
            data[0x2eea90:0x2eea9d] = b'Script/ST_OW_'
            original = ss.import_save(user, 8, data)
            before = index.read_bytes()
            index.write_bytes(before[:-1])
            with self.assertRaises(ValueError):
                ss.recover_stage(user, 8, 9)
            self.assertFalse((user / 'savedata_backups').exists())
            index.write_bytes(before)
            for slot in (False, True, 0, 8, 100):
                with self.assertRaises(ValueError):
                    ss.recover_stage(user, 8, slot)
            with patch.object(Path, 'replace', side_effect=OSError('write failed')):
                with self.assertRaises(OSError):
                    ss.recover_stage(user, 8, 9)
            self.assertEqual(index.read_bytes(), before)
            self.assertFalse((title / 'SAVEDATA9').exists())
            target = ss.recover_stage(user, 8, 9)
            after = target.read_bytes()
            self.assertEqual(original.read_bytes(), data)
            self.assertEqual(after[16], 9)
            self.assertEqual(struct.unpack_from('<II', after, 44), (1, 0))
            self.assertEqual(index.read_bytes(), before[:dest] + after[:72] + before[dest+72:])
            with self.assertRaises(ValueError):
                ss.recover_stage(user, 8, 9)
            with self.assertRaises(ValueError):
                ss.recover_stage(user, 9, 10)
