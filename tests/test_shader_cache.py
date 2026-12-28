# SPDX-License-Identifier: GPL-2.0-or-later
from paths import ROOT
import hashlib
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(ROOT / 'scripts'))
import patches
import shader_cache


class ShaderCacheTest(unittest.TestCase):
    def test_publish_only_complete_matching_generation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            helper = root / 'converter'
            helper.write_bytes(b'v5')
            eboot = root / 'eboot.bin'
            eboot.write_bytes(b'test')
            def convert(args):
                folder = Path(args[-1])
                for i in range(1726):
                    (folder / f'{i:08x}.spv').write_bytes(bytes(20))
                for name in ('546af9ea', 'e041714c'):
                    (folder / (name + '.spv')).write_bytes(bytes(20))
                return 0

            self.assertIsNone(shader_cache.prepare(helper, root, root, self.fail))
            known = (hashlib.sha256(b'test').hexdigest(), '', '')
            with patch.dict(patches.SUPPORTED_EBOOTS, CUSA36381=known):
                first = shader_cache.prepare(helper, root, root, convert)
                self.assertEqual(first, shader_cache.prepare(helper, root, root, self.fail))
                (first / '546af9ea.spv').unlink()
                with self.assertRaises(OSError):
                    shader_cache.prepare(helper, root, root, lambda args: 0)
                self.assertEqual([first], list(root.glob('shaders-*')))
                second = shader_cache.prepare(helper, root, root, convert)
                self.assertNotEqual(first, second)
                helper.write_bytes(b'v6')
                with self.assertRaises(OSError):
                    shader_cache.prepare(helper, root, root, lambda args: 1)

    def test_cleanup_preserves_unmanaged_files_and_unfinished_generations(self):
        with tempfile.TemporaryDirectory() as tmp:
            data = Path(tmp)
            native = data / 'custom-user' / 'native_shaders'
            native.mkdir(parents=True)
            prefix = 'shaders-' + 'a' * 16 + '-' + 'b' * 16 + '-'
            ready, busy, other = [data / 'out' / (prefix + suffix)
                                  for suffix in ('ready123', 'busy1234', 'notes')]
            for folder in (ready, busy, other):
                folder.mkdir(parents=True)
                (folder / '546af9ea.spv').touch()
            for folder in (ready, other):
                (folder / 'ready').touch()
            pipeline = 'pipelines-v1-00001002-000067ef-06802005-' + 'a' * 32 + '-c6-b0.bin'
            for name in ('stamp', 'pipelines.bin', 'pipelines.txt', pipeline, 'aa00ff12.spv'):
                (native / name).touch()
            keep = [native / 'notes.spv', native / (pipeline + '.12.tmp'), native / 'pipelines-v1-user.bin',
                    native.parent / 'save.dat']
            for path in keep:
                path.write_bytes(b'keep')
            snapshot = shader_cache.inventory(data, native.parent)
            self.assertEqual(len(snapshot), 7)
            if not shader_cache._PINNED:
                with self.assertRaisesRegex(ValueError, 'Review only'):
                    shader_cache.clear(data, native.parent, snapshot)
                self.assertEqual(snapshot, shader_cache.inventory(data, native.parent))
                return
            shader_cache.clear(data, native.parent, snapshot)
            self.assertFalse(ready.exists())
            for path in keep:
                self.assertEqual(path.read_bytes(), b'keep')
            for folder in (busy, other):
                self.assertTrue((folder / '546af9ea.spv').exists())
            self.assertFalse(shader_cache.inventory(data, native.parent))

    def test_cleanup_ignores_links(self):
        with tempfile.TemporaryDirectory() as tmp:
            data = Path(tmp)
            outside = data / 'other'
            outside.mkdir()
            target = outside / 'pipelines.bin'
            target.write_bytes(b'keep')
            try:
                (data / 'native_shaders').symlink_to(outside, target_is_directory=True)
            except OSError:
                self.skipTest('symlinks unavailable')
            self.assertFalse(shader_cache.inventory(data, data))
            (data / 'native_shaders').unlink()
            (data / 'native_shaders').mkdir()
            (data / 'native_shaders' / 'pipelines.bin').symlink_to(target)
            self.assertFalse(shader_cache.inventory(data, data))
            self.assertEqual(target.read_bytes(), b'keep')

    @unittest.skipUnless(shader_cache._PINNED, 'requires directory descriptors')
    def test_directory_swap_during_clear_cannot_redirect_delete(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            native, outside = root / 'native_shaders', root / 'outside'
            for folder in (native, outside):
                folder.mkdir()
                (folder / 'pipelines.bin').touch()
            snapshot = shader_cache.inventory(root, root)
            unlink = os.unlink

            def swap(path, **kwargs):
                native.rename(root / 'moved')
                native.symlink_to(outside, target_is_directory=True)
                unlink(path, **kwargs)

            with patch('os.unlink', swap):
                shader_cache.clear(root, root, snapshot)
            self.assertTrue((outside / 'pipelines.bin').exists())
            self.assertFalse((root / 'moved' / 'pipelines.bin').exists())

    @unittest.skipUnless(shader_cache._PINNED, "requires pinned directories")
    def test_interrupted_generation_can_be_reviewed_and_cleared_again(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            folder = root / 'out' / ('shaders-' + 'a' * 16 + '-' + 'b' * 16 + '-ready123')
            folder.mkdir(parents=True)
            for name in ('ready', '546af9ea.spv', 'pipelines.bin'):
                (folder / name).touch()
            unlink = os.unlink

            def interrupt(path, **kwargs):
                unlink(path, **kwargs)
                raise OSError('interrupted')

            with patch('os.unlink', interrupt), self.assertRaisesRegex(OSError, 'interrupted'):
                shader_cache.clear(root, root, shader_cache.inventory(root, root))
            remaining = shader_cache.inventory(root, root)
            self.assertTrue(remaining)
            shader_cache.clear(root, root, remaining)
            self.assertFalse(folder.exists())

    @patch.object(shader_cache, '_PINNED', False)
    def test_fallback_rejects_linked_ancestor(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            user = root / 'real' / 'user'
            cache = user / 'native_shaders' / 'pipelines.bin'
            cache.parent.mkdir(parents=True)
            cache.touch()
            snapshot = shader_cache.inventory(root, user)
            try:
                (root / 'linked').symlink_to(user.parent, target_is_directory=True)
            except OSError:
                self.skipTest('symlinks unavailable')
            linked = root / 'linked' / 'user'
            self.assertFalse(shader_cache.inventory(root, linked))
            with self.assertRaises(ValueError):
                shader_cache.clear(root, linked, snapshot)
            self.assertTrue(cache.exists())

    @patch.object(shader_cache, '_PINNED', False)
    def test_fallback_is_review_only(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cache = root / 'native_shaders' / 'pipelines.bin'
            cache.parent.mkdir()
            cache.touch()
            snapshot = shader_cache.inventory(root, root)
            self.assertIn(cache, snapshot)
            with patch('os.unlink') as unlink, patch('os.rmdir') as rmdir:
                with self.assertRaisesRegex(ValueError, 'Review only'):
                    shader_cache.clear(root, root, snapshot)
                unlink.assert_not_called()
                rmdir.assert_not_called()
