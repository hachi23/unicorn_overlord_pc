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
