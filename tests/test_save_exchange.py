# SPDX-License-Identifier: GPL-2.0-or-later
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from paths import ROOT
import save_exchange as exchange


class Exchange(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        self.pc, self.deck, self.folder = root / 'pc', root / 'deck', root / 'cloud'
        self.slot = Path('savedata/1/CUSA36381/SAVEDATA0/UCSAVEFILE.DATA')
        self.progress = Path('savedata/1/CUSA36381/GLOBALDATA/UCGLOBALDATA.DAT')
        for path in (self.slot, self.progress):
            (self.pc / path).parent.mkdir(parents=True)
            (self.pc / path).write_bytes(b'original')
        (self.pc / 'shader_cache').write_bytes(b'private')
        self.snapshot = self.export()

    def export(self):
        return exchange.export_snapshot(self.pc, self.folder, device='PC', label='chapter')

    def test_roundtrip_and_immutable_publication(self):
        self.assertEqual(self.snapshot.suffix, '.uosnap')
        second = self.export()
        self.assertNotEqual(second, self.snapshot)
        manifest = exchange.inspect_snapshot(self.snapshot)
        self.assertEqual(manifest['slots'], ['1/CUSA36381/SAVEDATA0'])
        self.assertTrue(manifest['global_progress_hash'])
        self.assertNotIn(b'private', self.snapshot.read_bytes())
        self.assertEqual(exchange.import_snapshot(self.deck, self.snapshot), manifest)
        self.assertEqual((self.deck / self.slot).read_bytes(), b'original')
        (self.pc / self.slot).write_bytes(b'new')
        exchange.import_snapshot(self.deck, self.export())
        self.assertEqual((self.deck / self.slot).read_bytes(), b'new')
        backup, = (self.deck / 'savedata_backups').iterdir()
        self.assertEqual((backup / self.slot.relative_to('savedata')).read_bytes(), b'original')

    def test_conflict_and_overwrite(self):
        exchange.import_snapshot(self.deck, self.snapshot)
        (self.deck / self.progress).write_bytes(b'local')
        with self.assertRaises(exchange.ConflictError):
            exchange.import_snapshot(self.deck, self.snapshot)
        self.assertEqual((self.deck / self.progress).read_bytes(), b'local')
        exchange.import_snapshot(self.deck, self.snapshot, overwrite=True)
        self.assertEqual((self.deck / self.progress).read_bytes(), b'original')

    def test_file_directory_collisions(self):
        for names in (['A/x', 'a'], ['a/b', 'a/b/c']):
            with self.subTest(names=names):
                files = [dict(path=name, size=1, sha256='0' * 64) for name in names]
                with self.assertRaisesRegex(ValueError, 'Invalid save inventory'):
                    exchange._validate(files)

    def test_overwrite_without_real_saves(self):
        for path, data in ((Path('savedata/stray'), b'junk'), (self.slot, b'')):
            with self.subTest(path=path):
                user = self.deck / path.name
                (user / path).parent.mkdir(parents=True)
                (user / path).write_bytes(data)
                exchange.import_snapshot(user, self.snapshot, overwrite=True)
                self.assertEqual((user / self.slot).read_bytes(), b'original')

    def test_unsafe_paths(self):
        link = self.folder.parent / 'linked'
        link.symlink_to(self.folder)
        for folder in (self.pc, self.pc.parent, self.pc / 'savedata', self.pc / 'savedata_backups',
                       self.pc / '.exchange-import-x', link / 'child'):
            with self.assertRaises(ValueError):
                exchange.export_snapshot(self.pc, folder, device='PC')
        (self.pc / 'savedata/link').symlink_to(self.pc / 'shader_cache')
        with self.assertRaises(ValueError):
            self.export()
        with self.assertRaises(ValueError):
            exchange.import_snapshot(self.deck, link / self.snapshot.name)

    def test_corruption_and_bounds(self):
        raw = self.snapshot.read_bytes()
        end = 4 + int.from_bytes(raw[:4], 'big')
        for bad in (raw[:-1], raw + b'x', raw[:-1] + b'!', b'\xff'*4):
            self.snapshot.write_bytes(bad)
            with self.assertRaises(ValueError):
                exchange.import_snapshot(self.pc, self.snapshot, overwrite=True)
        for change in (dict(path='../escape'), dict(path='C:\\evil'), dict(size=exchange.MAX_FILE+1)):
            header = json.loads(raw[4:end])
            header['files'][0].update(change)
            encoded = json.dumps(header).encode()
            self.snapshot.write_bytes(len(encoded).to_bytes(4, 'big') + encoded + raw[end:])
            with self.assertRaises(ValueError):
                exchange.import_snapshot(self.pc, self.snapshot, overwrite=True)
        self.assertEqual((self.pc / self.slot).read_bytes(), b'original')

    def test_failed_backup_or_marker_rolls_back(self):
        (self.pc / self.slot).write_bytes(b'local')
        replace = Path.replace

        def fail_marker(path, target):
            if path.name == 'base':
                raise OSError('disk full')
            return replace(path, target)

        for failure in (patch.object(exchange.save_backup, 'backup', side_effect=OSError),
                        patch.object(Path, 'replace', fail_marker)):
            with failure, self.assertRaises(OSError):
                exchange.import_snapshot(self.pc, self.snapshot, overwrite=True)
            self.assertEqual((self.pc / self.slot).read_bytes(), b'local')

    def test_failed_publication(self):
        with patch.object(Path, 'replace', side_effect=OSError), self.assertRaises(OSError):
            self.export()
        self.assertEqual(list(self.folder.iterdir()), [self.snapshot])

    def test_local_deletion_is_a_change(self):
        exchange.import_snapshot(self.deck, self.snapshot)
        (self.deck / self.slot).unlink()
        (self.deck / self.progress).unlink()
        with self.assertRaises(exchange.ConflictError):
            exchange.import_snapshot(self.deck, self.snapshot)

    def test_shared_progress_excludes_slot_table(self):
        import hashlib
        data = bytes(4) + b'UCSG' + bytes(8) + b'p'*4096 + b'slot table'
        (self.pc / self.progress).write_bytes(data)
        manifest = exchange.inspect_snapshot(self.export())
        self.assertEqual(manifest['global_progress_hash'], hashlib.sha256(b'p'*4096).hexdigest())

    def test_interrupted_snapshot_import_recovers_previous_saves(self):
        import shutil
        work = self.pc / '.exchange-import-interrupted'
        (work / 'previous' / '1/CUSA36381/SAVEDATA0').mkdir(parents=True)
        (work / 'previous' / '1/CUSA36381/SAVEDATA0/UCSAVEFILE.DATA').write_bytes(b'preserved')
        (work / exchange.TX_MARKER).write_bytes(exchange.TX_TOKEN)
        shutil.rmtree(self.pc / 'savedata')
        self.assertTrue(exchange.recover(self.pc))
        self.assertEqual((self.pc / self.slot).read_bytes(), b'preserved')
        self.assertFalse(work.exists())

    def test_unmarked_exchange_import_dir_is_preserved(self):
        work = self.pc / '.exchange-import-user'
        (work / 'previous').mkdir(parents=True)
        (work / 'previous' / 'note.txt').write_bytes(b'keep')
        with self.assertRaises(exchange.save_transaction.RecoveryError):
            exchange.recover(self.pc)
        self.assertEqual((work / 'previous' / 'note.txt').read_bytes(), b'keep')

    def test_expected_digest_rejects_swapped_snapshot(self):
        info = exchange.inspect_snapshot(self.snapshot)
        digest = exchange.manifest_digest(info)
        (self.pc / self.slot).write_bytes(b'other')
        other = self.export()
        with self.assertRaisesRegex(ValueError, 'changed after inspection'):
            exchange.import_snapshot(self.deck, other, overwrite=True, expected_digest=digest)

    def test_rejects_case_variant_reserved_path_and_mixed_dir_case(self):
        with self.assertRaises(ValueError):
            exchange._name('1/.cusa36381-IMPORT/incoming/a')
        with self.assertRaises(ValueError):
            exchange._name('.EXCHANGE-IMPORT-abc/previous/a')
        with self.assertRaises(ValueError):
            exchange._validate([
                dict(path='1/CUSA36381/a.bin', size=1, sha256='0' * 64),
                dict(path='1/cusa36381/b.bin', size=1, sha256='0' * 64),
            ])

    def test_overwrite_backs_up_nonstandard_local_files(self):
        extra = self.deck / 'savedata/1/OTHER/file.bin'
        extra.parent.mkdir(parents=True)
        extra.write_bytes(b'keepme')
        exchange.import_snapshot(self.deck, self.snapshot, overwrite=True)
        backups = exchange.save_backup.list_backups(self.deck)
        self.assertTrue(backups)
        saved = exchange.save_backup.backups_dir(self.deck) / backups[0] / '1/OTHER/file.bin'
        self.assertEqual(saved.read_bytes(), b'keepme')
