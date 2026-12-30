# SPDX-License-Identifier: GPL-2.0-or-later
import struct
import unittest

import paths
import fms


class FmsBounds(unittest.TestCase):
    def test_header_bounds_and_templates(self):
        header = bytearray(fms.HEADER)
        struct.pack_into('<4sII', header, 0, b'FMSB', 0, fms.HEADER)
        sheet = fms.build([], header)
        self.assertEqual(fms.parse(sheet), [])
        for size in (0, fms.HEADER - 1, fms.HEADER + 1, 0xffffffff):
            bad = bytearray(sheet)
            struct.pack_into('<I', bad, 8, size)
            for template in (bad, bad[:fms.HEADER]):
                with self.assertRaises(ValueError):
                    fms.build([], template)
            with self.assertRaises(ValueError):
                fms.parse(bad)
        for template in (b'', bytes(32), sheet[:-1], sheet[:-4] + b'xxxx'):
            with self.assertRaises(ValueError):
                fms.build([], template)
