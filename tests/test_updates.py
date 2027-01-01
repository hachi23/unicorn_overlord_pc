import hashlib
import os
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

import paths  # noqa: F401
import updates

ZIP = updates.ASSETS['windows']


def release(tag, assets=(ZIP, updates.SUMS), draft=False, body=''):
    return {'tag_name': tag, 'draft': draft, 'body': body,
            'assets': [{'name': name, 'browser_download_url': f'https://example.invalid/{tag}/{name}', 'size': 7}
                       for name in assets]}


class VersionTest(unittest.TestCase):
    def test_versions(self):
        self.assertEqual(updates.parse_version('v0.1.0'), (0, 1, 0, 0))
        self.assertEqual(updates.parse_version('v1.12.3-4-gabc1234'), (1, 12, 3, 4))
        self.assertEqual(updates.parse_version('v1.2.3-4-gabc1234-dirty'), (1, 2, 3, 4))
        for text in ('latest', 'f4cc431', '', 'unknown', '1.2.3', 'v1.2'):
            self.assertIsNone(updates.parse_version(text), text)

    def test_newer(self):
        self.assertTrue(updates.is_newer('v0.2.0', 'v0.1.0'))
        self.assertTrue(updates.is_newer('v0.1.1', 'v0.1.0-12-gabcdef0'))
        self.assertFalse(updates.is_newer('v0.1.0', 'v0.1.0-12-gabcdef0'))  # a later build of it
        self.assertFalse(updates.is_newer('v0.1.0', 'v0.1.0'))
        self.assertFalse(updates.is_newer('v0.9.9', 'v1.0.0'))
        self.assertTrue(updates.is_newer('v0.1.0', 'f4cc431'))  # a test build: every release is newer
        self.assertFalse(updates.is_newer('latest', 'v0.1.0'))

    def test_pick_release(self):
        releases = [release('latest'), release('v0.3.0', draft=True), release('v0.2.0', body='notes'),
                    release('v0.2.5', assets=(ZIP,)), release('v0.1.5')]
        best = updates.pick_release(releases, 'v0.1.0', asset=ZIP)
        self.assertEqual((best['tag'], best['notes']), ('v0.2.0', 'notes'))
        self.assertEqual(best['url'], f'https://example.invalid/v0.2.0/{ZIP}')
        self.assertTrue(best['sums_url'].endswith('/SHA256SUMS'))
        self.assertIsNone(updates.pick_release(releases, 'v0.1.0', skipped='v0.2.0', asset=ZIP))
        self.assertIsNone(updates.pick_release(releases, 'v0.2.0', asset=ZIP))
        self.assertIsNone(updates.pick_release(releases, 'v0.1.0', asset='other.AppImage'))

    def test_sums(self):
        digest = 'a' * 64
        text = f'{"b" * 64}  other.zip\n{digest}  {ZIP}\nnot a line\n'
        self.assertEqual(updates.expected_sha256(text, ZIP), digest)
        self.assertEqual(updates.expected_sha256(f'{digest} *{ZIP}\n', ZIP), digest)
        self.assertIsNone(updates.expected_sha256(text, 'missing.zip'))


class FilesTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)

    def tearDown(self):
        self.temp.cleanup()

    def test_appimage_locked_commit_rename_retries_without_rollback(self):
        app, new = self.root / 'game', self.root / 'new'
        app.write_text('old')
        new.write_text('new')
        work = updates.appimage_workspace(app)
        with mock.patch.object(Path, 'rename', side_effect=PermissionError('locked')):
            updates.replace_appimage(new, app)
        self.assertEqual(app.read_text(), 'new')
        self.assertTrue((work / 'COMMITTED').is_file())
        self.assertTrue(updates.workspace_available(work))
        self.assertEqual(list(self.root.glob('.*update-old*')), [])

    def test_partial_commit_marker_never_authorizes_cleanup(self):
        work = self.root / '.update-old'
        work.mkdir()
        (work / 'COMMITTED').write_bytes(b'conf')
        self.assertFalse(updates.workspace_available(work))
        self.assertTrue(work.exists())

    def test_missing_plan_is_not_a_commit(self):
        work = self.root / '.update-old'
        work.mkdir()
        (work / 'original').touch()
        self.assertFalse(updates.workspace_available(work))
        self.assertTrue((work / 'original').exists())

    def test_unmarked_committed_dir_is_never_deleted(self):
        work = self.root / '.update-old'
        cleanup = self.root / '.update-old.committed'
        cleanup.mkdir()
        (cleanup / 'original').write_text('keep')
        self.assertFalse(updates.workspace_available(work))
        self.assertEqual((cleanup / 'original').read_text(), 'keep')

    def test_empty_committed_dir_is_cleaned_up(self):
        work = self.root / '.update-old'
        cleanup = self.root / '.update-old.committed'
        cleanup.mkdir()
        self.assertTrue(updates.workspace_available(work))
        self.assertFalse(cleanup.exists())

    def test_confirmed_cleanup_retries_after_partial_deletion(self):
        target, new = self.root / 'install', self.root / 'new'
        self.program(target, 'old')
        self.program(new, 'new')
        def locked(path, **kwargs):
            (path / 'plan.json').unlink(missing_ok=True)
            raise PermissionError('locked')
        with mock.patch.object(updates.shutil, 'rmtree', locked):
            updates.install(new, target)
        self.assertTrue(updates.workspace_available(target / '.update-old'))
        updates.install(new, target)
        self.assertEqual((target / 'Unicorn Overlord.exe').read_text(), 'new')

    def test_download_checks_the_hash(self):
        source = self.root / 'source.bin'
        source.write_bytes(b'x' * 3_000_000)
        good = hashlib.sha256(source.read_bytes()).hexdigest()
        seen = []
        target = self.root / 'out.bin'
        self.assertTrue(updates.download(source.as_uri(), target, good, lambda d, t: seen.append(d)))
        self.assertEqual(target.read_bytes(), source.read_bytes())
        self.assertEqual(seen[-1], 3_000_000)
        target.unlink()
        with self.assertRaises(ValueError):
            updates.download(source.as_uri(), target, '0' * 64)
        self.assertEqual(list(self.root.iterdir()), [source])  # nothing kept: no file, no .part
        self.assertFalse(updates.download(source.as_uri(), target, good, cancelled=lambda: True))
        self.assertFalse(target.exists())

    def test_download_truncated_content_length_raises_oserror(self):
        class TruncatedResponse:
            headers = {'Content-Length': '1000'}

            def __init__(self):
                self._chunks = [b'short', b'']

            def read(self, _size):
                return self._chunks.pop(0) if self._chunks else b''

            def __enter__(self):
                return self

            def __exit__(self, *args):
                return False

        target = self.root / 'truncated.bin'
        with mock.patch.object(updates, '_open', return_value=TruncatedResponse()):
            with self.assertRaises(OSError):
                updates.download('https://example.invalid/truncated.bin', target, '0' * 64)
        self.assertFalse(target.exists())
        self.assertFalse(target.with_name(target.name + '.part').exists())

    def test_unpack(self):
        archive = self.root / ZIP
        with zipfile.ZipFile(archive, 'w') as z:
            z.writestr('Unicorn Overlord PC/Unicorn Overlord.exe', 'new exe')
            z.writestr('Unicorn Overlord PC/_internal/runtime/VERSION', 'v0.2.0\n')
        program = updates.unpack(archive, self.root / 'update' / 'v0.2.0')
        self.assertEqual(program.name, 'Unicorn Overlord PC')
        self.assertEqual((program / 'Unicorn Overlord.exe').read_text(), 'new exe')
        evil = self.root / 'evil.zip'
        with zipfile.ZipFile(evil, 'w') as z:
            z.writestr('../outside.txt', 'no')
        with self.assertRaises(ValueError):
            updates.unpack(evil, self.root / 'update' / 'evil')
        self.assertFalse((self.root / 'update' / 'outside.txt').exists())

    def program(self, folder, text):
        (folder / '_internal' / 'runtime').mkdir(parents=True)
        (folder / 'Unicorn Overlord.exe').write_text(text)
        (folder / '_internal' / 'runtime' / 'VERSION').write_text(text)
        (folder / 'LICENSE').write_text('license')

    def test_install_keeps_data(self):
        target, new = self.root / 'install', self.root / 'new'
        self.program(target, 'old')
        (target / '_internal' / 'stale.dll').write_text('stale')
        (target / 'data' / 'user').mkdir(parents=True)
        (target / 'data' / 'vw.ini').write_text('vsync=0\n')
        self.program(new, 'new')
        updates.install(new, target)
        self.assertEqual((target / 'Unicorn Overlord.exe').read_text(), 'new')
        self.assertEqual((target / '_internal' / 'runtime' / 'VERSION').read_text(), 'new')
        self.assertFalse((target / '_internal' / 'stale.dll').exists())
        self.assertEqual((target / 'data' / 'vw.ini').read_text(), 'vsync=0\n')
        self.assertFalse((target / '.update-old').exists())

    def test_install_rolls_back(self):
        target, new = self.root / 'install', self.root / 'new'
        self.program(target, 'old')
        (target / 'data').mkdir()
        self.program(new, 'new')
        copy = updates.shutil.copy2
        calls = []

        def failing_copy(source, destination, **kwargs):
            calls.append(source)
            if len(calls) == 2:
                raise OSError('disk full')
            return copy(source, destination, **kwargs)
        with mock.patch.object(updates.shutil, 'copy2', failing_copy), self.assertRaises(OSError):
            updates.install(new, target)
        self.assertEqual((target / 'Unicorn Overlord.exe').read_text(), 'old')
        self.assertEqual((target / '_internal' / 'runtime' / 'VERSION').read_text(), 'old')
        self.assertTrue((target / 'data').is_dir())
        self.assertFalse((target / '.update-old').exists())

    def test_failed_program_move_preserves_every_original(self):
        for fail_at in range(1, 8):
            with self.subTest(move=fail_at):
                target, new = self.root / f'install{fail_at}', self.root / f'new{fail_at}'
                self.program(target, 'old')
                self.program(new, 'new')
                (new / 'extra.dll').write_text('added')
                (target / 'notes').write_text('mine')
                (target / 'data').mkdir()
                (target / 'data/save').write_text('progress')

                def snapshot():
                    return {p.relative_to(target): p.read_bytes() for p in target.rglob('*') if p.is_file()}

                before = snapshot()
                rename = os.rename
                count = 0

                def locked(src, dst, *args, **kwargs):
                    nonlocal count
                    count += 1
                    if count == fail_at:
                        raise PermissionError('locked')
                    return rename(src, dst, *args, **kwargs)

                with mock.patch.object(os, 'rename', locked), self.assertRaises(PermissionError):
                    updates.install(new, target)
                self.assertEqual(snapshot(), before)

    def test_protect_data_and_update_workspace(self):
        target, new = self.root / 'install', self.root / 'new'
        self.program(target, 'old')
        self.program(new, 'new')
        (new / 'DATA').mkdir()
        (new / 'DATA/save').write_text('incoming')
        (target / 'data').mkdir()
        (target / 'data/save').write_text('mine')
        private = target / '_internal' / 'personal'
        private.mkdir()
        (private / 'save').write_text('mine')
        with self.assertRaises(ValueError):
            updates.install(new, target, data=private)
        self.assertEqual((private / 'save').read_text(), 'mine')
        (new / '.UPDATE-OLD').mkdir()
        with self.assertRaises(ValueError):
            updates.install(new, target)
        (new / '.UPDATE-OLD').rmdir()
        updates.install(new, target)
        self.assertEqual((target / 'data/save').read_text(), 'mine')

    def test_failed_relaunch_restores_or_preserves_unresolved_backup(self):
        target, new = self.root / 'install', self.root / 'new'
        self.program(target, 'old')
        self.program(new, 'new')
        exe = 'Unicorn Overlord.exe'

        def fail():
            self.assertEqual((target / exe).read_text(), 'new')
            raise OSError('cannot start')

        with self.assertRaisesRegex(OSError, 'cannot start'):
            updates.install(new, target, launch=fail)
        self.assertEqual((target / exe).read_text(), 'old')
        rename = os.rename

        def locked(src, dst):
            if Path(src) == target / '.update-old/original' / exe:
                raise PermissionError('locked')
            rename(src, dst)

        with mock.patch.object(os, 'rename', locked), self.assertRaises(updates.RecoveryRequired):
            updates.install(new, target, launch=fail)
        with self.assertRaises(updates.RecoveryRequired):
            updates.install(new, target)
        self.assertEqual((target / '.update-old/original' / exe).read_text(), 'old')
        self.assertEqual((target / '_internal/runtime/VERSION').read_text(), 'old')

    def test_appimage_relaunch_failure_and_retry(self):
        running, new = self.root / 'Game.AppImage', self.root / 'download'
        running.write_text('old')
        running.chmod(0o755)
        new.write_text('new')

        def fail():
            self.assertEqual(running.read_text(), 'new')
            raise OSError('invalid executable')

        with self.assertRaisesRegex(OSError, 'invalid executable'):
            updates.replace_appimage(new, running, launch=fail)
        self.assertEqual(running.read_text(), 'old')
        self.assertEqual(set(self.root.iterdir()), {running, new})
        with mock.patch.object(os, 'link', side_effect=OSError('unsupported')):
            updates.replace_appimage(new, running, launch=lambda: self.assertEqual(running.read_text(), 'new'))
        self.assertEqual(running.read_text(), 'new')
        self.assertEqual(set(self.root.iterdir()), {running, new})

    def test_interrupted_installs_retain_originals_and_block_retries(self):
        import subprocess
        import sys
        for step in range(1, 7):
            with self.subTest(step=step):
                target, new = self.root / f'game{step}', self.root / f'new{step}'
                self.program(target, 'old')
                self.program(new, 'new')
                (target / 'data').mkdir()
                (target / 'data/save').write_text('progress')
                child = """
import os, sys, updates
rename = os.rename
remaining = int(sys.argv[3])
def interrupt(src, dst):
    global remaining
    rename(src, dst)
    remaining -= 1
    if not remaining:
        os._exit(17)
os.rename = interrupt
updates.install(sys.argv[1], sys.argv[2])
"""
                result = subprocess.run([sys.executable, '-c', child, new, target, str(step)],
                                        cwd=paths.ROOT / 'scripts', timeout=15)
                self.assertEqual(result.returncode, 17)
                with self.assertRaises(updates.RecoveryRequired):
                    updates.install(new, target)
                work = target / '.update-old'
                self.assertTrue((work / 'plan.json').is_file())
                for name in ('Unicorn Overlord.exe', '_internal/runtime/VERSION'):
                    original = work / 'original' / name
                    self.assertEqual((original if original.exists() else target / name).read_text(), 'old')
                self.assertEqual((target / 'data/save').read_text(), 'progress')

    @unittest.skipUnless(os.name == 'posix', 'AppImage process handoff')
    def test_real_appimage_handoff(self):
        import subprocess
        running, new = self.root / 'Game.AppImage', self.root / 'download'
        running.write_text('#!/bin/sh\nexit 12\n')
        running.chmod(0o755)
        new.write_bytes(b'invalid executable')
        with self.assertRaises(OSError):
            updates.replace_appimage(new, running, launch=lambda: subprocess.Popen([running]))
        self.assertEqual(subprocess.run([running], timeout=5).returncode, 12)
        new.write_text('#!/bin/sh\nexit 13\n')
        child = updates.replace_appimage(new, running, launch=lambda: subprocess.Popen([running]))
        self.assertEqual(child.wait(timeout=5), 13)

    def test_appimage_preserves_backup_when_restoration_fails(self):
        running, new = self.root / 'Game.AppImage', self.root / 'download'
        running.write_text('old')
        new.write_text('new')
        replace = os.replace

        def locked(source, dest):
            if Path(source).name == 'original':
                raise PermissionError('locked')
            replace(source, dest)

        with mock.patch.object(os, 'replace', locked), self.assertRaises(updates.RecoveryRequired):
            updates.replace_appimage(new, running, launch=mock.Mock(side_effect=OSError('failed launch')))
        with self.assertRaises(updates.RecoveryRequired):
            updates.replace_appimage(new, running)
        self.assertEqual((self.root / '.Game.AppImage.update-old/original').read_text(), 'old')

    def test_live_replacement_preserves_both_installations_on_timeout(self):
        target, new = self.root / 'install', self.root / 'new'
        self.program(target, 'old')
        self.program(new, 'new')
        running = mock.Mock(poll=lambda: None)
        work = target / '.update-old'
        with mock.patch('subprocess.Popen', return_value=running), self.assertRaises(updates.StartupPending) as result:
            updates.install(new, target, launch=lambda: updates.launch_checked(['test'], work, timeout=0))
        self.assertIs(result.exception.process, running)
        self.assertEqual((target / 'Unicorn Overlord.exe').read_text(), 'new')
        self.assertEqual((work / 'original/Unicorn Overlord.exe').read_text(), 'old')
        with self.assertRaises(updates.RecoveryRequired):
            updates.install(new, target)

    def test_unknown_appimage_process_state_never_restores_over_live_image(self):
        image, new = self.root / 'Game.AppImage', self.root / 'download'
        image.write_text('old')
        new.write_text('new')
        work = self.root / '.Game.AppImage.update-old'
        child = mock.Mock()
        child.poll.side_effect = PermissionError('cannot read status')
        with mock.patch('subprocess.Popen', return_value=child), self.assertRaises(updates.StartupPending):
            updates.replace_appimage(new, image, launch=lambda: updates.launch_checked(['test'], work))
        self.assertEqual((work / 'original').read_text(), 'old')
        self.assertEqual(image.read_text(), 'new')

    def test_clean_exit_without_acknowledgement_is_not_ready(self):
        import sys
        with self.assertRaisesRegex(OSError, 'code 0'):
            updates.launch_checked([sys.executable, '-c', 'pass'], self.root)

    def test_startup_commit_handles_cancellation_and_immediate_acknowledgement(self):
        import sys
        for code in (0, 17):
            script = ('import os, pathlib, sys; pathlib.Path(os.environ["VW_UPDATE_READY"]).touch(); '
                      f'sys.exit({code})')
            child = updates.launch_checked([sys.executable, '-c', script], self.root)
            self.assertEqual(child.wait(timeout=10), code)

    def test_appimage(self):
        running, new = self.root / 'Game.AppImage', self.root / 'Game.AppImage.new'
        running.write_text('old')
        new.write_text('new')
        updates.replace_appimage(new, running)
        self.assertEqual(running.read_text(), 'new')
        self.assertTrue(os.access(running, os.X_OK) or os.name == 'nt')

    def test_setting(self):
        ini = self.root / 'vw.ini'
        with mock.patch.dict(os.environ, {'VW_UPDATES': '1'}):
            self.assertTrue(updates.setting_enabled(ini))  # no file: on
            ini.write_text('show_fps=0\ncheck_updates=0\n')
            self.assertFalse(updates.setting_enabled(ini))
            ini.write_text('check_updates=1\n  check_updates = 0\n')
            self.assertFalse(updates.setting_enabled(ini))
            ini.write_text('check_updates=1\n')
            self.assertTrue(updates.setting_enabled(ini))
        with mock.patch.dict(os.environ, {'VW_UPDATES': '0'}):
            self.assertFalse(updates.setting_enabled(ini))


if __name__ == '__main__':
    unittest.main()
