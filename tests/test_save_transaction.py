# SPDX-License-Identifier: GPL-2.0-or-later
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import paths
import save_transaction as tx
import switch_save as ss
from test_switch_save import global_data, switch_global, switch_save


class SaveTransaction(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.user = Path(tmp.name)
        self.title = tx.title_dir(self.user)
        self.index = self.title / tx.GLOBAL
        self.index.parent.mkdir(parents=True)
        self.index.write_bytes(global_data())
        self.source = self.user / 'UCSAVEFILE03.DAT'
        self.source.write_bytes(switch_save(3))
        self.data = ss.convert(self.source.read_bytes())

    def test_preflight_never_backs_up_or_stages_invalid_batch(self):
        with patch.object(tx.save_backup, 'backup') as backup:
            for slot in (True, False, -1, 100, 1.0, '1'):
                with self.assertRaises(ValueError):
                    ss.import_all(self.source, self.user, slot=slot)
            for override in (None, 5):
                with self.assertRaises(ValueError):
                    ss.import_all(self.source, self.user, override, selected=[(3, self.source)] * 2)
            for bad in (self.data[:-1], bytes(tx.PS4_SIZE)):
                with self.assertRaises(ValueError):
                    tx.commit(self.user, [(1, self.data), (2, bad)])
            for bad in (global_data()[:-1], global_data() + b'x', bytes(tx.GLOBAL_SIZE)):
                self.index.write_bytes(bad)
                with self.assertRaises(ValueError):
                    ss.import_all(self.source, self.user)
                self.assertEqual(self.index.read_bytes(), bad)
            backup.assert_not_called()
        self.assertEqual(list(self.title.iterdir()), [self.index.parent])
        self.assertEqual(list(self.title.parent.iterdir()), [self.title])

    def test_override_and_progress_choice(self):
        (self.user / 'UCGLOBALDATA.DAT').write_bytes(switch_global())
        for consent in (False, True):
            ss.import_all(self.source, self.user, 99, import_progress=consent)
            data = (self.title / 'SAVEDATA99' / tx.SAVE).read_bytes()
            index = self.index.read_bytes()
            self.assertEqual(index[0x3c], int(consent))
            self.assertEqual(data[16], 99)
            at = tx.TABLE + 99 * tx.RECORD
            self.assertEqual(index[at:at + tx.RECORD], data[:tx.RECORD])

    def test_failed_staging_preserves_original(self):
        with patch.object(Path, 'write_bytes', side_effect=OSError('full')), self.assertRaises(OSError):
            tx.commit(self.user, [(1, self.data)])
        self.assertEqual(self.index.read_bytes(), global_data())
        self.assertFalse(tx.recover(self.user))

    def test_rollback_and_restart(self):
        old = ss.import_save(self.user, 3, self.data)
        before = self.index.read_bytes()
        replace = Path.replace
        for error in (OSError, KeyboardInterrupt):
            def fail(path, destination):
                if path.name == 'incoming' and destination == self.title:
                    raise error()
                return replace(path, destination)

            with patch.object(Path, 'replace', fail), self.assertRaises(error):
                tx.commit(self.user, [(0, self.data), (3, self.data)], bytes([1]) * 4096)
            self.assertEqual(tx.recover(self.user), error is KeyboardInterrupt)
            self.assertFalse(tx.recover(self.user))
            self.assertEqual(old.read_bytes(), self.data)
            self.assertEqual(self.index.read_bytes(), before)
            self.assertFalse((self.title / 'SAVEDATA0').exists())

    def test_post_commit_interruption_preserves_new_set(self):
        replace = Path.replace

        def interrupt(path, destination):
            replace(path, destination)
            if path.name == 'incoming' and destination == self.title:
                raise KeyboardInterrupt()

        with patch.object(Path, 'replace', interrupt), self.assertRaises(KeyboardInterrupt):
            tx.commit(self.user, [(0, self.data)], bytes([1]) * 4096)
        self.assertTrue(tx.recover(self.user))
        self.assertEqual(self.index.read_bytes()[0x3c], 1)
        self.assertEqual((self.title / 'SAVEDATA0' / tx.SAVE).read_bytes()[16], 0)

    def test_rollback_failure_retains_recoverable_previous(self):
        replace = Path.replace

        def fail(path, destination):
            if destination == self.title:
                raise OSError('locked')
            return replace(path, destination)

        with patch.object(Path, 'replace', fail), self.assertRaises(tx.RecoveryError):
            tx.commit(self.user, [(2, self.data)])
        self.assertTrue(tx.recover(self.user))
        self.assertEqual(self.index.read_bytes(), global_data())
        self.assertFalse((self.title / 'SAVEDATA2').exists())

    def test_unknown_recovery_state_is_preserved(self):
        work = self.title.with_name('.CUSA36381-import')
        work.mkdir()
        note = work / 'unrelated'
        note.write_bytes(b'keep')
        with self.assertRaises(tx.RecoveryError):
            tx.recover(self.user)
        self.assertEqual(note.read_bytes(), b'keep')

    def test_concurrent_user_lock_blocks_recovery_and_commit(self):
        with tx.user_lock(self.user):
            with self.assertRaisesRegex(tx.RecoveryError, 'already in progress'):
                tx.recover(self.user)
            with self.assertRaisesRegex(tx.RecoveryError, 'already in progress'):
                tx.commit(self.user, [(0, self.data)])
