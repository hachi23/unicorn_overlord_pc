# SPDX-License-Identifier: GPL-2.0-or-later
import hashlib
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import paths  # noqa: F401
import build_profiles
import patches


class BuildProfilesTest(unittest.TestCase):
    def test_supported_eboots_order_preserved(self):
        expected = tuple(p['sha256'] for p in build_profiles.PROFILES if p['title_id'] == 'CUSA36381')
        self.assertEqual(patches.SUPPORTED_EBOOTS['CUSA36381'], expected)
        self.assertEqual(len(expected), 3)
        self.assertTrue(expected[0].startswith('de8e4970'))
        self.assertTrue(expected[1].startswith('fff894f5'))
        self.assertTrue(expected[2].startswith('67c1d561'))

    def test_identify_known_and_hk_capabilities(self):
        with tempfile.TemporaryDirectory() as tmp:
            game = Path(tmp) / 'CUSA36381'
            game.mkdir()
            (game / 'eboot.bin').write_bytes(b'dummy')
            for profile in build_profiles.PROFILES:
                with patch.object(build_profiles, '_sha256_file', return_value=profile['sha256']):
                    info = build_profiles.identify_build(game, title_id='CUSA36381')
                self.assertTrue(info['recognized'])
                self.assertEqual(info['id'], profile['id'])
                self.assertEqual(len(info['eboot_prefix']), 12)
                self.assertNotIn('sha256', info)
                if profile['id'] == 'CUSA36381-01.05-hk':
                    self.assertFalse(info['capabilities']['battle_timer_freeze'])
                    self.assertFalse(info['capabilities']['battle_preview'])
                    self.assertFalse(info['capabilities']['gameplay_patches'])
                    self.assertTrue(info['capabilities']['native_renderer'])
                else:
                    self.assertTrue(all(info['capabilities'].values()))

    def test_unrecognized_and_missing_eboot(self):
        with tempfile.TemporaryDirectory() as tmp:
            game = Path(tmp) / 'CUSA36381'
            game.mkdir()
            missing = build_profiles.identify_build(game, title_id='CUSA36381')
            self.assertFalse(missing['recognized'])
            self.assertTrue(all(v is None for v in missing['capabilities'].values()))
            (game / 'eboot.bin').write_bytes(b'other-region')
            unknown = build_profiles.identify_build(game, title_id='CUSA36381')
            self.assertFalse(unknown['recognized'])
            self.assertEqual(unknown['eboot_prefix'], hashlib.sha256(b'other-region').hexdigest()[:12])
            self.assertTrue(all(v is False for v in unknown['capabilities'].values()))


if __name__ == '__main__':
    unittest.main()
