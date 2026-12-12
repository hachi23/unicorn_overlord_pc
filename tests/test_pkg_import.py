# SPDX-License-Identifier: GPL-2.0-or-later
"""Run with UO_PKG_CLI pointing to the host build of gpu/pkg."""
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest


def fixture(category='gd', version='01.01', app='01.00'):
    fields = {'TITLE_ID': 'CUSA36381', 'CATEGORY': category, 'APP_VER': app, 'VERSION': version}
    keys, values, entries = bytearray(), bytearray(), bytearray()
    for name, value in fields.items():
        size = len(value) + 1
        entries.extend(struct.pack('<HHIII', len(keys), 0x204, size, size, len(values)))
        keys.extend(name.encode() + b'\0')
        values.extend(value.encode() + b'\0')
    start = 20 + len(entries)
    sfo = struct.pack('<5I', 0x46535000, 0x101, start, start + len(keys), len(fields))
    sfo += entries + keys + values
    data = bytearray(8192)
    data[:4] = b'\x7fCNT'
    data[64:100] = b'HP0177-CUSA36381_00-UNICORNOVERLORD0'
    struct.pack_into('>3I', data, 16, 1, 0, 4096)
    struct.pack_into('>I', data, 0x74, 0x1a)
    struct.pack_into('>Q', data, 0x430, len(data))
    struct.pack_into('>6I', data, 4096, 4096, 0, 0, 0, 4128, len(sfo))
    data[4128:4128 + len(sfo)] = sfo
    return data


@unittest.skipUnless(os.environ.get('UO_PKG_CLI'), 'requires the native package reader')
class PackageValidation(unittest.TestCase):
    def reject(self, reason, *packages):
        with tempfile.TemporaryDirectory() as temp:
            target = Path(temp) / 'CUSA36381'
            args = [os.environ['UO_PKG_CLI'], target]
            for index, package in enumerate(packages):
                path = Path(temp) / f'{index}.pkg'
                path.write_bytes(package)
                args.append(path)
            result = subprocess.run(args, capture_output=True, text=True, timeout=5)
            self.assertEqual(result.returncode, 1)
            self.assertIn(reason, result.stderr)
            self.assertFalse(target.exists())

    def test_wrong_slot(self):
        self.reject('base game', fixture('gp'), fixture())
        self.reject('second slot', fixture(), fixture())

    def test_versions(self):
        self.reject('needs the separate', fixture())
        self.reject('Expected update', fixture(), fixture('gp', app='01.03'))

    def test_truncated_and_wrong_game(self):
        self.reject('invalid PKG', fixture()[:-1])
        foreign = fixture()
        foreign[71] = ord('X')
        self.reject('CUSA36381', fixture(), foreign)
        self.reject('readable PS4 PKG', b'invalid')

    def test_invalid_entry(self):
        data = fixture()
        struct.pack_into('>I', data, 4096 + 20, 0xffffffff)
        self.reject('invalid PKG', data)


if __name__ == '__main__':
    unittest.main()
