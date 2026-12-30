import datetime
import tempfile
import unittest
from pathlib import Path

import paths  # noqa: F401  (puts scripts/ on sys.path)
import save_backup


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding='utf-8')


class SaveBackupTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.user = Path(self.temp.name)
        self.save = self.user / 'savedata' / '1' / 'CUSA36381' / 'SAVEDATA0' / 'UCSAVEFILE.DATA'
        self.clock = datetime.datetime(2026, 10, 9, 18, 0, 0)

    def tearDown(self):
        self.temp.cleanup()

    def tick(self):
        self.clock += datetime.timedelta(minutes=1)
        return self.clock

    def test_reject_debris_and_links_before_safety_copy(self):
        from unittest.mock import patch
        write(self.save, 'current')
        source = save_backup.backups_dir(self.user) / '20261009-180000'
        write(source / 'junk.txt', 'debris')
        with patch.object(save_backup, '_copy') as copy:
            with self.assertRaises(ValueError):
                save_backup.restore(self.user, source.name)
            link = source / self.save.relative_to(self.user / 'savedata')
            link.parent.mkdir(parents=True)
            link.symlink_to(self.save)
            with self.assertRaises(ValueError):
                save_backup.restore(self.user, source.name)
            copy.assert_not_called()
        (self.save.parent / 'link').symlink_to(self.user)
        with self.assertRaises(ValueError):
            save_backup.backup(self.user)
        self.assertEqual(self.save.read_text(), 'current')

    def test_staging_parents(self):
        from unittest.mock import patch
        write(self.save, 'before')
        with patch.object(tempfile, 'mkdtemp', wraps=tempfile.mkdtemp) as stage:
            old = save_backup.backup(self.user)
            write(self.save, 'after')
            save_backup.restore(self.user, old.name)
        self.assertEqual([c.kwargs.get('dir', c.args[-1] if c.args else None) for c in stage.call_args_list],
                         [save_backup.backups_dir(self.user)] * 2 + [self.user])

    def test_copies_savedata(self):
        write(self.save, 'v1')
        made = save_backup.backup(self.user, now=self.tick())
        self.assertEqual(made.name, '20261009-180100')
        self.assertEqual((made / self.save.relative_to(self.user / 'savedata')).read_text(), 'v1')

    def test_no_backup_without_saves(self):
        self.assertIsNone(save_backup.backup(self.user, now=self.tick()))
        (self.user / 'savedata').mkdir()
        self.assertIsNone(save_backup.backup(self.user, now=self.tick()))
        self.assertEqual(save_backup.list_backups(self.user), [])

    def test_same_second_gets_unique_name(self):
        write(self.save, 'v1')
        first = save_backup.backup(self.user, now=self.clock)
        write(self.save, 'v2')
        second = save_backup.backup(self.user, now=self.clock)
        self.assertNotEqual(first, second)
        self.assertEqual(len(save_backup.list_backups(self.user)), 2)

    def test_keeps_newest_ten(self):
        made = []
        for n in range(12):
            write(self.save, f'v{n}')
            made.append(save_backup.backup(self.user, now=self.tick()))
        kept = save_backup.list_backups(self.user)
        self.assertEqual(len(kept), save_backup.KEEP)
        self.assertEqual(kept[0], made[-1].name)  # newest first
        self.assertFalse(made[0].exists())
        self.assertFalse(made[1].exists())

    def test_unchanged_saves_do_not_push_out_older_backups(self):
        write(self.save, 'good')
        good = save_backup.backup(self.user, now=self.tick())
        write(self.save, 'bad')
        for _ in range(12):  # restarts with the same saves
            save_backup.backup(self.user, now=self.tick())
        kept = save_backup.list_backups(self.user)
        self.assertEqual(len(kept), 2)
        self.assertEqual((good / self.save.relative_to(self.user / 'savedata')).read_text(), 'good')

    def test_restore_backs_up_current_first(self):
        write(self.save, 'old')
        old = save_backup.backup(self.user, now=self.tick())
        write(self.save, 'new')
        write(self.save.parent / 'extra.bin', 'x')
        safety = save_backup.restore(self.user, old.name, now=self.tick())
        self.assertEqual(self.save.read_text(), 'old')
        self.assertFalse((self.save.parent / 'extra.bin').exists())
        self.assertEqual((safety / self.save.relative_to(self.user / 'savedata')).read_text(), 'new')

    def test_restore_after_clock_rollback_keeps_the_safety_copy(self):
        earlier = self.clock
        for n in range(save_backup.KEEP):
            write(self.save, f'old-{n}')
            snapshot = save_backup.backup(self.user, now=self.tick())
        write(self.save, 'latest progress')
        safety = save_backup.restore(self.user, snapshot.name, now=earlier)
        self.assertTrue(safety.is_dir())
        self.assertEqual(save_backup.list_backups(self.user)[0], safety.name)
        self.assertEqual(len(save_backup.list_backups(self.user)), save_backup.KEEP)
        save_backup.restore(self.user, safety.name, now=earlier)
        self.assertEqual(self.save.read_text(), 'latest progress')

    def test_restore_oldest_when_full(self):
        write(self.save, 'oldest')
        oldest = save_backup.backup(self.user, now=self.tick())
        for n in range(save_backup.KEEP - 1):
            write(self.save, f'later {n}')
            save_backup.backup(self.user, now=self.tick())
        save_backup.restore(self.user, oldest.name, now=self.tick())
        self.assertEqual(self.save.read_text(), 'oldest')
        self.assertEqual(len(save_backup.list_backups(self.user)), save_backup.KEEP)

    def test_same_second_pruning_preserves_latest_and_unrelated_directories(self):
        note = save_backup.backups_dir(self.user) / 'manual' / 'keep'
        write(note, 'independent data')
        for i in range(14):
            write(self.save, str(i))
            newest = save_backup.backup(self.user, now=self.clock)
            self.assertEqual(save_backup.list_backups(self.user)[0], newest.name)
        self.assertEqual(note.read_text(), 'independent data')
        self.assertEqual(len(save_backup.list_backups(self.user)), save_backup.KEEP)

    def test_restore_rejects_unknown_or_unsafe_names(self):
        write(self.save, 'v')
        for name in ('missing', '..', '../savedata', ''):
            with self.assertRaises(ValueError):
                save_backup.restore(self.user, name, now=self.tick())
        self.assertEqual(self.save.read_text(), 'v')


if __name__ == '__main__':
    unittest.main()
