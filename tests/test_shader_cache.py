# SPDX-License-Identifier: GPL-2.0-or-later
from paths import ROOT
import hashlib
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
