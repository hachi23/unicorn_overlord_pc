# SPDX-License-Identifier: GPL-2.0-or-later
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch
import zipfile

import paths
import graphics_options
import shader_cache
import save_backup
import save_library as lib
import switch_save as ss

sys.path.insert(0, str(paths.ROOT / 'launcher'))
import launch_panel


class SaveLibrary(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.user = Path(tmp.name) / 'user'
        self.index = ss.title_dir(self.user) / 'GLOBALDATA' / lib.GLOBAL
        self.index.parent.mkdir(parents=True)
        g = bytearray(lib.GLOBAL_SIZE)
        g[4:8] = b'UCSG'
        g[0x3c] = 1
        self.index.write_bytes(g)
        self.save = bytearray(ss.PS4_SIZE)
        struct.pack_into('<4sII', self.save, 4, ss.MAGIC, ss.VERSION, ss.PS4_SIZE)
        self.save[16] = 7
        self.save[44] = 1
        self.source = ss.import_save(self.user, 7, self.save)
        self.path = self.user / 'save.uosave'

    def test_archive_limits_and_methods(self):
        import warnings
        lib.export_slot(self.user, 7, self.path)
        with patch.object(lib, 'MAX_ARCHIVE_BYTES', 1), self.assertRaises(ValueError):
            lib.read_archive(self.path)
        with patch.object(zipfile.ZipFile, 'read', side_effect=AssertionError):
            lib.read_archive(self.path)
        with patch.object(zipfile.ZipFile, 'getinfo', autospec=True) as info:
            info.return_value.flag_bits = 1
            info.return_value.file_size = 1
            with self.assertRaisesRegex(ValueError, 'Encrypted'):
                lib.read_archive(self.path)
        with warnings.catch_warnings(), zipfile.ZipFile(self.path, 'a') as z:
            warnings.simplefilter('ignore', UserWarning)
            z.writestr('manifest.json', '{}')
        with self.assertRaises(ValueError):
            lib.read_archive(self.path)
        with zipfile.ZipFile(self.path, 'w', compression=zipfile.ZIP_BZIP2) as z:
            for name in ('manifest.json', lib.SAVE, 'progress.bin'):
                z.writestr(name, b'{}')
        with self.assertRaisesRegex(ValueError, 'unsupported'):
            lib.read_archive(self.path)

    def test_refuse_mismatched_and_full_index(self):
        index = bytearray(self.index.read_bytes())
        for slot in range(ss.SLOTS):
            at = ss.TABLE + slot * ss.RECORD
            index[at:at + ss.RECORD] = self.save[:ss.RECORD]
            index[at + 16] = slot
        for message in ('No empty record', 'disagree'):
            self.index.write_bytes(index)
            with self.assertRaisesRegex(ValueError, message):
                lib.remove_slot(self.user, 7)
            self.assertEqual(self.source.read_bytes(), self.save)
            self.assertEqual(self.index.read_bytes(), index)
            index[ss.TABLE + 7 * ss.RECORD + 44] ^= 1
        self.assertEqual(save_backup.list_backups(self.user), [])

    def test_archive_round_trip(self):
        self.assertEqual(lib.slots(self.user), {'7': '07  Map'})
        lib.export_slot(self.user, 7, self.path)
        data, progress = lib.read_archive(self.path)
        self.assertEqual(progress[0x3c-16], 1)
        dest = lib.copy_to_empty(self.user, 9, data, progress)
        self.assertEqual(dest.read_bytes()[16], 9)
        self.assertEqual(self.source.read_bytes(), self.save)
        self.assertEqual(len(save_backup.list_backups(self.user)), 1)
        for i in (0, 7, 9, 100):
            with self.assertRaises(ValueError):
                lib.copy_to_empty(self.user, i, data)
        with self.assertRaises(ValueError):
            lib.copy_to_empty(self.user, 1, data, bytes(4096))

    def test_corrupt_transfer(self):
        lib.export_slot(self.user, 7, self.path)
        with zipfile.ZipFile(self.path) as z:
            manifest = z.read('manifest.json')
        with zipfile.ZipFile(self.path, 'w') as z:
            z.writestr('manifest.json', manifest)
            z.writestr(lib.SAVE, self.save)
            z.writestr('progress.bin', bytes(4096))
        with self.assertRaisesRegex(ValueError, 'checksum'):
            lib.read_archive(self.path)
        with zipfile.ZipFile(self.path, 'a') as z:
            z.writestr('../extra', b'')
        with self.assertRaisesRegex(ValueError, 'contents'):
            lib.read_archive(self.path)

    def test_copy_rollback(self):
        before = self.index.read_bytes()
        with patch.object(Path, 'replace', side_effect=OSError('full')):
            with self.assertRaises(OSError):
                lib.copy_to_empty(self.user, 8, self.save)
        self.assertEqual(self.index.read_bytes(), before)
        self.assertFalse(lib.slot_file(self.user, 8).parent.exists())

    def test_restore_rolls_back(self):
        backup = save_backup.backup(self.user)
        self.source.write_bytes(b'changed')
        rename = Path.rename
        def fail(src, dst):
            if src.name == 'incoming':
                raise OSError('busy')
            return rename(src, dst)
        with patch.object(Path, 'rename', fail), self.assertRaises(OSError):
            save_backup.restore(self.user, backup.name)
        self.assertEqual(self.source.read_bytes(), b'changed')

    def test_controller_confirmation(self):
        panel = launch_panel.Panel.__new__(launch_panel.Panel)
        panel.data = self.user.parent
        panel.tabs, panel.pages, panel.values = ['Saves'], [[]], {}
        panel.page, panel.focus = 0, 4
        panel.draw = lambda: None
        panel.locked = {}
        with patch.dict(os.environ, VW_USER_DIR=str(self.user)):
            panel.refresh_saves()
            panel.values.update(operation='copy', destination='9')
            panel.key('Return')
            self.assertTrue(panel.confirming)
            panel.key('Escape')
            self.assertFalse(panel.confirming)
            self.assertFalse(lib.slot_file(self.user, 9).exists())
            panel.focus = 4
            panel.key('Return')
            panel.key('Return')
            self.assertTrue(lib.slot_file(self.user, 9).is_file())

    def cache_panel(self):
        panel = launch_panel.Panel.__new__(launch_panel.Panel)
        panel.data, panel.user = self.user.parent, self.user
        panel.tabs, panel.pages = ['Tools'], [[('cache', 'Shader cache', {'0': 'Review / clear'})]]
        panel.page = panel.focus = 0
        panel.confirming = False
        panel.draw = lambda: None
        panel.locked = {}
        cache = self.user / 'native_shaders' / 'pipelines.bin'
        cache.parent.mkdir()
        cache.write_bytes(b'original')
        return panel, cache

    @patch.object(shader_cache, '_PINNED', False)
    def test_cache_review_only(self):
        panel, cache = self.cache_panel()
        with patch.object(shader_cache, 'clear') as clear:
            for _ in range(2):
                panel.key('Return')
                self.assertFalse(panel.confirming)
                self.assertIn('Review only', panel.message)
                self.assertIn('MiB', panel.message)
            clear.assert_not_called()
        self.assertTrue(cache.exists())

    def test_focus_loss_cancels_confirmation_and_resets_held_keys(self):
        panel, cache = self.cache_panel()
        bindings = {}
        panel.bind_keyboard(Mock(bind=bindings.__setitem__))
        press = bindings['<KeyPress>']
        with patch.object(shader_cache, '_PINNED', True), patch.object(
                shader_cache, 'inventory', return_value={cache: (8,)}), patch.object(shader_cache, 'clear') as clear:
            press(Mock(keysym='Return', time=100))
            self.assertTrue(panel.confirming)
            bindings['<FocusOut>'](Mock())
            self.assertFalse(panel.confirming)
            self.assertIsNone(panel.cache_snapshot)
            self.assertEqual(panel.message, '')
            # The release went to another window.
            press(Mock(keysym='Return', time=500))
            self.assertTrue(panel.confirming)
            clear.assert_not_called()

    @unittest.skipUnless(shader_cache._PINNED, 'requires pinned directories')
    def test_cache_review_cancel_change_and_clear(self):
        panel, cache = self.cache_panel()
        window = Mock()
        bindings = {}
        window.bind.side_effect = bindings.__setitem__
        panel.bind_keyboard(window)
        enter = Mock(keysym='Return', time=100)
        press, release = bindings['<KeyPress>'], bindings['<KeyRelease>']
        press(enter)
        enter.time = 500
        press(enter)  # Repeated press without a release.
        self.assertTrue(cache.exists())
        release(enter)
        press(enter)  # X11 auto-repeat sends a release/press pair.
        self.assertTrue(cache.exists())
        self.assertTrue(panel.confirming)
        self.assertIn('MiB', panel.message)
        panel.key('Escape')
        self.assertFalse(panel.confirming)
        self.assertEqual(cache.read_bytes(), b'original')
        panel.focus = 0
        panel.key('Return')
        cache.write_bytes(b'new')
        panel.key('Return')
        self.assertIn('changed', panel.message)
        self.assertTrue(cache.exists())
        space = Mock(keysym='space', time=800)
        press(space)
        release(space)
        space.time += 100
        press(space)
        self.assertFalse(cache.exists())
        self.assertTrue(self.index.exists())
        panel.key('Return')
        self.assertIn('No managed', panel.message)

    def test_safe_launch_keeps_preferences(self):
        path = self.user / 'vw.ini'
        path.write_text('render_resolution=4K')
        env = dict(VW_RENDER_SCALE='2', VW_CONFIG=str(path), VW_MODS_ENABLED='1')
        import mods
        env.update({key: '1' for key in mods.NATIVE_VALUES})
        env.update(VW_GAMEPLAY_FILES='malformed', VW_UPDATES='0')
        graphics_options.safe_launch(env, self.user)
        self.assertTrue(set(mods.NATIVE_VALUES).isdisjoint(env))
        self.assertNotIn('VW_GAMEPLAY_FILES', env)
        self.assertEqual(env['VW_UPDATES'], '0')
        self.assertEqual(path.read_text(), 'render_resolution=4K')
        self.assertEqual(env['VW_MODS_ENABLED'], '0')
        self.assertNotIn('VW_RENDER_SCALE', env)
        self.assertEqual(graphics_options.read_ini(env['VW_CONFIG'])['render_resolution'], '720p')
        self.assertEqual(graphics_options.read_ini(env['VW_CONFIG'])['vsync'], '0')

    def test_backup_failure_never_publishes_partial_snapshot(self):
        with patch('save_backup.shutil.copytree', side_effect=OSError('disk full')), self.assertRaises(OSError):
            save_backup.backup(self.user)
        self.assertEqual(save_backup.list_backups(self.user), [])
        self.assertEqual(self.source.read_bytes(), self.save)

    def test_manual_delete_and_restore(self):
        g = bytearray(self.index.read_bytes())
        g[ss.TABLE+4:ss.TABLE+8] = b'FNSD'
        g[ss.TABLE+16] = 255
        self.index.write_bytes(g)
        with self.assertRaises(ValueError):
            lib.remove_slot(self.user, 0)
        replace = Path.replace
        def fail(src, dst):
            if dst == self.index:
                raise OSError('busy')
            return replace(src, dst)
        with patch.object(Path, 'replace', fail), self.assertRaises(OSError):
            lib.remove_slot(self.user, 7)
        self.assertEqual(self.source.read_bytes(), self.save)
        self.assertEqual(self.index.read_bytes(), g)
        lib.remove_slot(self.user, 7)
        self.assertFalse(self.source.parent.exists())
        save_backup.restore(self.user, save_backup.list_backups(self.user)[0])
        self.assertEqual(self.source.read_bytes(), self.save)
        self.assertEqual(self.index.read_bytes(), g)

    def test_controller_test_and_tools(self):
        from unittest.mock import Mock
        panel = launch_panel.Panel.__new__(launch_panel.Panel)
        panel.command = ['launcher']
        panel.values = dict(feedback='0')
        panel.pad = Mock()
        panel.tool_action('test_pad')
        panel.pad.rumble.assert_called_once_with(25, 180)
        panel.refresh_saves = Mock()
        with patch('launch_panel.subprocess.run') as run:
            run.return_value.returncode = 0
            panel.tool_action('mods')
            self.assertEqual(run.call_args.args[0], ['launcher', '--mods', '--manage-only'])
            panel.refresh_saves.assert_called_once()
