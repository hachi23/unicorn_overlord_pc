import os
import struct
import tempfile
import unittest
from pathlib import Path

import paths
import sys
sys.path.insert(0, str(paths.ROOT / 'launcher'))
import vw_launcher  # noqa: E402


def param_sfo(title_id):
    """A param.sfo holding only TITLE_ID."""
    key, value = b'TITLE_ID\0', title_id.encode() + b'\0'
    keys, values = 20 + 16, 20 + 16 + len(key)
    return (struct.pack('<4sIIII', b'\0PSF', 0x101, keys, values, 1) +
            struct.pack('<HHIII', 0, 0x204, len(value), len(value), 0) + key + value)


class InstallTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        root = Path(self.temp.name)
        self.source, self.target = root / 'CUSA36381', root / 'data' / 'game'
        (self.source / 'sce_sys').mkdir(parents=True)
        (self.source / 'eboot.bin').write_bytes(b'e' * 1000)
        (self.source / 'sce_sys' / 'param.sfo').write_bytes(b's' * 10)
        (self.source / 'Unicorn.CPK').write_bytes(b'c' * 20000)

    def tearDown(self):
        self.temp.cleanup()

    def test_dump_cannot_overlap_target_or_work(self):
        for folder in (self.target, self.target.with_name('game.install')):
            dump = folder / 'dump'
            dump.mkdir(parents=True)
            (dump / 'eboot.bin').write_bytes(b'keep')
            with self.subTest(folder=folder), self.assertRaisesRegex(OSError, 'Dump overlaps'):
                vw_launcher.install_files(dump, self.target)
            self.assertEqual((dump / 'eboot.bin').read_bytes(), b'keep')
        with self.assertRaisesRegex(OSError, 'Dump overlaps'):
            vw_launcher.install_files(self.source, self.source / 'game')

    def test_rejects_linked_target(self):
        outside = self.source.parent / 'outside'
        outside.mkdir()
        self.target.parent.mkdir()
        try:
            self.target.symlink_to(outside, target_is_directory=True)
        except OSError:
            self.skipTest('symlinks unavailable')
        with self.assertRaisesRegex(OSError, 'Linked installation path'):
            vw_launcher.install_files(self.source, self.target)
        self.assertTrue(self.target.is_symlink())
        self.assertEqual(list(outside.iterdir()), [])

    def test_rejects_linked_manifest(self):
        manifest = self.target.with_name('game.install') / 'manifest.json'
        manifest.parent.mkdir(parents=True)
        keep = self.source.parent / 'record'
        keep.write_bytes(b'keep')
        try:
            manifest.symlink_to(keep)
        except OSError:
            self.skipTest('symlinks unavailable')
        with self.assertRaisesRegex(OSError, 'Linked installation manifest'):
            vw_launcher.install_files(self.source, self.target)
        self.assertTrue(manifest.is_symlink())
        self.assertEqual(keep.read_bytes(), b'keep')
        self.assertFalse(self.target.exists())

    def test_manifest_sync_failure_prevents_staging(self):
        from unittest.mock import patch
        with patch('os.fsync', side_effect=OSError('sync failed')), self.assertRaisesRegex(OSError, 'sync failed'):
            vw_launcher.install_files(self.source, self.target)
        self.assertFalse((self.target.with_name('game.install') / 'game.partial').exists())
        self.assertFalse(self.target.exists())

    def test_interruption_on_either_side_of_commit(self):
        import game_install
        from unittest.mock import patch
        rename = Path.rename
        for step in ('game', 'game.partial'):
            with self.subTest(step=step):
                target = self.target.parent / step / 'game'
                target.mkdir(parents=True)
                (target / 'old').touch()
                def interrupt(path, dest):
                    rename(path, dest)
                    if path.name == step:
                        raise KeyboardInterrupt
                with patch.object(Path, 'rename', interrupt), self.assertRaises(KeyboardInterrupt):
                    game_install.install_files(self.source, target)
                game_install.recover(target)
                game_install.recover(target)
                self.assertEqual((target / 'old').exists(), step == 'game')
                self.assertEqual((target / 'eboot.bin').exists(), step == 'game.partial')
                self.assertTrue(game_install.install_files(self.source, target))

    def test_resume_rechecks_corrupt_copy_even_with_same_manifest(self):
        from unittest.mock import patch
        calls = iter([False, False, True])
        with patch('os.link', side_effect=OSError('cross-device')):
            self.assertFalse(vw_launcher.install_files(self.source, self.target, cancelled=lambda: next(calls, True)))
            staged = self.target.parent / 'game.install/game.partial/sce_sys/param.sfo'
            staged.write_bytes(b'x' * 10)
            self.assertTrue(vw_launcher.install_files(self.source, self.target))
        self.assertEqual((self.target / 'sce_sys/param.sfo').read_bytes(), b's' * 10)

    def test_rejected_staged_build_never_replaces_game(self):
        self.target.mkdir(parents=True)
        (self.target / 'old').touch()
        def reject(path):
            self.assertTrue((path / 'eboot.bin').exists())
            self.assertNotEqual(path, self.target)
            return False, 'unsupported build'
        with self.assertRaisesRegex(OSError, 'unsupported build'):
            vw_launcher.install_files(self.source, self.target, validate=reject)
        self.assertTrue((self.target / 'old').exists())

    def test_validation_failure_keeps_previous_game(self):
        self.target.mkdir(parents=True)
        (self.target / 'old').touch()
        def change(done, total, linked):
            if done == total:
                (self.source / 'eboot.bin').write_bytes(b'short')
        with self.assertRaises(OSError):
            vw_launcher.install_files(self.source, self.target, progress=change)
        self.assertTrue((self.target / 'old').exists())

    def test_concurrent_install_lock_blocks_second_installer(self):
        import game_install
        with game_install._install_lock(self.target):
            with self.assertRaisesRegex(OSError, 'already in progress'):
                game_install.install_files(self.source, self.target)
            with self.assertRaisesRegex(OSError, 'already in progress'):
                game_install.recover(self.target)

    def test_same_size_other_dump_cannot_resume_old_bytes(self):
        import shutil
        other = self.source.with_name('other')
        shutil.copytree(self.source, other)
        (other / 'sce_sys/param.sfo').write_bytes(b'x' * 10)
        calls = iter([False, True])
        self.assertFalse(vw_launcher.install_files(self.source, self.target, cancelled=lambda: next(calls, True)))
        self.assertTrue(vw_launcher.install_files(other, self.target))
        self.assertEqual((self.target / 'sce_sys/param.sfo').read_bytes(), b'x' * 10)

    def test_failed_promotion_restores_existing_game(self):
        from unittest.mock import patch
        self.target.mkdir(parents=True)
        old = self.target / 'old'
        old.write_text('keep')
        rename = Path.rename
        def fail(path, dest):
            if dest == self.target and path.name == 'game.partial':
                raise PermissionError('locked')
            return rename(path, dest)
        with patch.object(Path, 'rename', fail), self.assertRaises(PermissionError):
            vw_launcher.install_files(self.source, self.target)
        self.assertEqual(old.read_text(), 'keep')

    def test_installs_every_file_and_reports_progress(self):
        seen = []
        self.assertTrue(vw_launcher.install_files(self.source, self.target, lambda d, t, l: seen.append((d, t))))
        self.assertEqual((self.target / 'Unicorn.CPK').read_bytes(), b'c' * 20000)
        self.assertEqual((self.target / 'sce_sys' / 'param.sfo').read_bytes(), b's' * 10)
        self.assertEqual(seen[-1], (21010, 21010))
        self.assertFalse(self.target.with_name('game.partial').exists())

    def test_cancelled_install_leaves_no_game_folder_and_resumes(self):
        calls = iter([False, True])
        self.assertFalse(vw_launcher.install_files(self.source, self.target, cancelled=lambda: next(calls, True)))
        self.assertFalse(self.target.exists())
        self.assertTrue(vw_launcher.install_files(self.source, self.target))
        self.assertEqual(sorted(p.name for p in self.target.rglob('*') if p.is_file()),
                         ['Unicorn.CPK', 'eboot.bin', 'param.sfo'])

    def test_reinstall_replaces_the_previous_game(self):
        self.target.mkdir(parents=True)
        (self.target / 'old.bin').write_bytes(b'old')
        self.assertTrue(vw_launcher.install_files(self.source, self.target))
        self.assertFalse((self.target / 'old.bin').exists())

    def test_repack_spelling_wins_over_the_base(self):
        # #58: the English patch V2 (an update package) spells its archives in lower case.
        # Copied over the base on Linux both stay; the game opens Unicorn_TW.CPK, so the
        # update's file is installed under that name and the base's is left out.
        (self.source / 'sce_sys' / 'param.sfo').write_bytes(param_sfo('CUSA36381'))
        (self.source / 'Unicorn_TW.CPK').write_bytes(b'base')
        if (self.source / 'unicorn_tw.cpk').exists():
            self.skipTest('the filesystem ignores case, so the two spellings cannot both exist')
        (self.source / 'Unicorn_TW.cpk').write_bytes(b'update')
        (self.source / 'UnicornPatch.cpk').write_bytes(b'patch')
        self.assertEqual(vw_launcher.dump_files(self.source)['unicorn_tw.cpk'][0].name, 'Unicorn_TW.cpk')
        self.assertTrue(vw_launcher.install_files(self.source, self.target))
        self.assertEqual(sorted(p.name for p in self.target.iterdir() if p.is_file()),
                         ['Unicorn.CPK', 'UnicornPatch.CPK', 'Unicorn_TW.CPK', 'eboot.bin'])
        self.assertEqual((self.target / 'Unicorn_TW.CPK').read_bytes(), b'update')
        self.assertEqual((self.target / 'UnicornPatch.CPK').read_bytes(), b'patch')


if __name__ == '__main__':
    unittest.main()
