# SPDX-License-Identifier: GPL-2.0-or-later
import struct
import tempfile
import unittest
from pathlib import Path

import paths  # noqa: F401
import switch_names as names
import switch_save as ss
from test_switch_save import switch_save


class NameTest(unittest.TestCase):
    def test_legacy_libcpp(self):
        # Reference values from libc++ with _LIBCPP_ABI_FIX_CITYHASH_IMPLEMENTATION off.
        for n, expected in [(4, 0xdb00692a8951c57d), (8, 0x87ec281d65a2a133),
                            (17, 0x4a46bd36f6995084), (32, 0x4e14c1710ddf6ad4),
                            (33, 0x193960ec26449860), (64, 0x8a5d1a40af23f43c)]:
            self.assertEqual(names.switch_key(b'X' * n), expected)

    def test_issue_132(self):
        source = bytearray(switch_save())
        expected = bytearray(ss.convert(source))
        for src, dst, old, new in [(0x254258, 0x252178, 0x144acd3633a99d67, 0xe6c2eea8179c6f33),
                                   (0x242688, 0x2405a8, 0xf8361cb365e9c000, 0xb5808e5a8f5a8b74)]:
            struct.pack_into('<Q', source, src, old)
            struct.pack_into('<Q', expected, dst, new)
        self.assertEqual(ss.convert(source), expected)

    def test_repair_preserves_other_bytes_and_backs_up_once(self):
        with tempfile.TemporaryDirectory() as root:
            user = Path(root) / 'user'
            target = ss.title_dir(user) / 'SAVEDATA1' / 'UCSAVEFILE.DATA'
            target.parent.mkdir(parents=True)
            elf = Path(root) / 'out' / 'eboot.elf'
            elf.parent.mkdir()
            elf.write_bytes(b'\0FL_New_1\0')
            before = bytearray(ss.convert(switch_save()))
            before[0x300:0x30a] = b'\0Map_Test\0'
            struct.pack_into('<Q', before, 0x20, names.switch_key(b'Map_Test'))
            struct.pack_into('<Q', before, 0x181, names.switch_key(b'Map_Test'))
            expected = before.copy()
            for offset, name in [(0x100, b'FL_New_1'), (0x120, b'Map_Test')]:
                struct.pack_into('<Q', before, offset, names.switch_key(name))
                struct.pack_into('<Q', expected, offset, names.ps4_key(name))
            target.write_bytes(before)
            self.assertEqual(ss.repair(user, 1), 2)
            self.assertEqual(ss.repair(user, 1), 0)
            self.assertEqual(target.read_bytes(), expected)
            backups = list((user / 'savedata_backups').rglob(target.name))
            self.assertEqual([p.read_bytes() for p in backups], [before])
            target.write_bytes(b'invalid')
            with self.assertRaises(ValueError):
                ss.repair(user, 1)
            self.assertEqual(target.read_bytes(), b'invalid')
