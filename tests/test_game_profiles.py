# SPDX-License-Identifier: GPL-2.0-or-later
import unittest

from paths import ROOT
import game_profiles


class RadvPolicyTests(unittest.TestCase):
    def test_older_radv_devices(self):
        for chip in ('TONGA', 'FIJI', 'POLARIS10', 'VEGA20', 'RAVEN', 'RENOIR'):
            with self.subTest(chip=chip):
                env = {}
                self.assertTrue(game_profiles.radv_nohiz(env, f'AMD Radeon (RADV {chip})'))
                self.assertEqual(env, {'RADV_DEBUG': 'nohiz'})

    def test_new_unknown_or_other_driver(self):
        for device in ('AMD (RADV VANGOGH)', 'AMD (RADV NAVI21)', 'AMD (RADV NAVI31)',
                       'AMD (RADV UNKNOWN)', 'Radeon RX Vega (AMDVLK)', '', None):
            with self.subTest(device=device):
                env = {}
                self.assertFalse(game_profiles.radv_nohiz(env, device))
                self.assertEqual(env, {})

    def test_explicit_policy_wins(self):
        for policy in ({'RADV_DEBUG': 'nodcc'}, {'RADV_DEBUG': ''}, {'VW_AUTO_NOHIZ': '0'}):
            with self.subTest(policy=policy):
                env = policy.copy()
                self.assertFalse(game_profiles.radv_nohiz(env, 'AMD (RADV POLARIS11)'))
                self.assertEqual(env, policy)
