import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import paths
sys.path.insert(0, str(paths.ROOT / 'scripts'))
import cpk  # noqa: E402


def crilayla(head, codes):
    """A CRILAYLA stream: `codes` in the order the decoder reads them (a byte for a literal, or
    (distance, length) with length 3..5), the output filled from its end."""
    bits = []

    def put(value, width):
        bits.extend((value >> i) & 1 for i in reversed(range(width)))

    size = 0
    for code in codes:
        if isinstance(code, int):
            put(0, 1)
            put(code, 8)
            size += 1
        else:
            back, length = code
            put(1, 1)
            put(back - 3, 13)
            put(length - 3, 2)
            size += length
    bits.extend([0] * (-len(bits) % 8))
    stream = bytes(int(''.join(map(str, bits[i:i + 8])), 2) for i in range(0, len(bits), 8))[::-1]
    return b'CRILAYLA' + struct.pack('<II', size, len(stream)) + stream + head, size


def changed(data, offset, fmt, value):
    data = bytearray(data)
    struct.pack_into(fmt, data, offset, value)
    return bytes(data)


class MetadataTest(unittest.TestCase):
    def test_table_expansion_can_be_cancelled(self):
        from concurrent.futures import CancelledError
        table = cpk.write_table('T', [('x', 4)], [{'x': i} for i in range(3000)])
        with self.assertRaises(CancelledError):
            cpk.read_table(table, cancelled=lambda: True)
        self.assertEqual(len(cpk.read_table(table)), 3000)

    def test_cancel_while_reading_masked_metadata(self):
        from concurrent.futures import CancelledError
        with self.assertRaises(CancelledError):
            cpk.read_table(bytes(131072), cancelled=lambda: True)

    def test_table_bounds(self):
        table = cpk.write_table('T', [('x', 4)], [{'x': 1}])
        for bad in (table[:20], table[:-1], changed(table, 8, '>I', 23),
                    changed(table, 12, '>I', 32), changed(table, 16, '>I', 999),
                    changed(table, 24, '>H', 2), changed(table, 26, '>H', 3),
                    changed(table, 28, '>I', 2), changed(table, 32, 'B', cpk.ROW | 15),
                    changed(table, 32, 'B', cpk.CONSTANT | 4)):
            with self.subTest(table=bad), self.assertRaises(ValueError):
                cpk.read_table(bad)

    def test_variable_values_stay_in_section(self):
        table = cpk.write_table('T', [('x', 6)], [{'x': 999}])
        for kind in (cpk.STRING, cpk.DATA):
            bad = changed(table, 32, 'B', cpk.ROW | kind)
            if kind == cpk.STRING:
                bad = changed(bad, 37, '>I', struct.unpack_from('>I', table, 16)[0]
                              - struct.unpack_from('>I', table, 12)[0])
            with self.subTest(kind=kind), self.assertRaises(ValueError):
                cpk.read_table(bad)

    def test_constant_rows_have_independent_limits(self):
        table = cpk.write_table('T', [('x', 4), ('y', 4)], [])
        table = changed(table, 32, 'B', cpk.ZERO | 4)
        table = changed(table, 37, 'B', cpk.ZERO | 4)
        table = changed(table, 28, '>I', 3)
        self.assertEqual(cpk.read_table(table), [{}, {}, {}])
        for limit, value in [('MAX_ROWS', 2), ('MAX_CELLS', 5), ('MAX_TABLE_BYTES', len(table) - 1)]:
            with mock.patch.object(cpk, limit, value), self.assertRaises(ValueError):
                cpk.read_table(table)

    def test_archive_sections(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'test.cpk'
            files = cpk.Memory()
            files.add('a/b', b'abc')
            cpk.write(path, {'a/b': (files, 'a/b')})
            self.assertEqual(cpk.Archive(path).read('a/b'), b'abc')
            data = path.read_bytes()
            rows = 24 + struct.unpack_from('>I', data, 24)[0]
            masked = bytearray(data)
            for section in (0, cpk.ALIGN):
                length = struct.unpack_from('<Q', data, section + 8)[0]
                mask = cpk.decrypt(bytes(length))
                for i, byte in enumerate(mask):
                    masked[section + 16 + i] ^= byte
            path.write_bytes(masked)
            self.assertEqual(cpk.Archive(path).read('a/b'), b'abc')
            for bad in (data[:2 * cpk.ALIGN + 2], data[:9], changed(data, 8, '<Q', 2**64 - 1),
                        changed(data, rows + 24, '>Q', 2**64 - 1),
                        changed(data, rows + 32, '>Q', len(data)),
                        changed(data, cpk.ALIGN + 8, '<Q', 1),
                        data[:cpk.ALIGN + 32], cpk.chunk(cpk.write_table('T', [], []), b'CPK ')):
                path.write_bytes(bad)
                with self.subTest(size=len(bad)), self.assertRaises(ValueError):
                    cpk.Archive(path)


class CrilaylaTest(unittest.TestCase):
    def test_literals_and_back_reference(self):
        head = bytes(range(256))
        # Read backwards: 'f', 'e', 'd', then three bytes copied from three ahead.
        data, size = crilayla(head, [ord('f'), ord('e'), ord('d'), (3, 3), ord('!')])
        self.assertEqual(size, 7)
        self.assertEqual(cpk.crilayla(data), head + b'!defdef')

    def test_plain_data_unchanged(self):
        self.assertEqual(cpk.crilayla(b'FMSB text'), b'FMSB text')

    def test_bad_reference_rejected(self):
        data, _ = crilayla(bytes(256), [ord('a'), (5, 3)])
        with self.assertRaises(ValueError):
            cpk.crilayla(data)

    def test_cut_short_rejected(self):
        data, _ = crilayla(bytes(256), [ord('a')])
        with self.assertRaises(ValueError):
            cpk.crilayla(data[:-10])


class AllocationBounds(unittest.TestCase):
    def test_truncated_and_oversized_stream(self):
        for size in (8, 15, 271):
            with self.assertRaises(ValueError):
                cpk.crilayla(b'CRILAYLA'.ljust(size, b'\0'))
        data = b'CRILAYLA' + struct.pack('<II', 1, 0) + bytes(256)
        with mock.patch.object(cpk, 'MAX_ENTRY_BYTES', 256), self.assertRaisesRegex(ValueError, 'too large'):
            cpk.crilayla(data)

    def test_read_rejects_size_before_open(self):
        archive = object.__new__(cpk.Archive)
        archive.files = {'test': (0, cpk.MAX_ENTRY_BYTES + 1, 0)}
        with self.assertRaises(ValueError):
            archive.read('test')

    def test_write_preserves_existing_file_on_oversized_entry(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder) / 'existing.cpk'
            out.write_bytes(b'original-cpk')
            archive = object.__new__(cpk.Archive)
            archive.files = {'huge': (0, cpk.MAX_ENTRY_BYTES + 1, cpk.MAX_ENTRY_BYTES + 1)}
            with self.assertRaisesRegex(ValueError, 'too large'):
                cpk.write(out, {'huge': (archive, 'huge')})
            self.assertEqual(out.read_bytes(), b'original-cpk')


if __name__ == '__main__':
    unittest.main()
