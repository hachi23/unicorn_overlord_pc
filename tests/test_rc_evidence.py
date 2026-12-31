# SPDX-License-Identifier: GPL-2.0-or-later
import hashlib
from pathlib import Path
import tempfile
import unittest

from tools.native import rc_evidence as rc


class Evidence(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        (self.root / 'log').write_bytes(b'proof')
        self.options = dict(git_sha='a'*40, clean_tree=True, artifact_root=self.root, campaign_blockers=[])
        self.rows = {gate: dict(status='PASS', git_sha='a'*40, clean_tree=True,
                                artifacts={'log': hashlib.sha256(b'proof').hexdigest()})
                     for gate in rc.MANDATORY}

    def summary(self, **changes):
        return rc.aggregate(self.rows, **(self.options | changes))

    def test_complete_matrix(self):
        self.assertEqual(len(rc.MANDATORY), 17)
        self.assertTrue(self.summary(optional=['extra'])['release_eligible'])
        for changes in [dict(clean_tree=False), dict(campaign_blockers=['unfinished']), dict(git_sha='b'*40)]:
            self.assertFalse(self.summary(**changes)['release_eligible'])

    def test_missing_skipped_and_failed(self):
        del self.rows['C01']
        self.rows['Windows Intel']['status'] = 'SKIP'
        self.rows['Linux AMD']['status'] = 'FAIL'
        result = self.summary()
        self.assertFalse(result['release_eligible'])
        for gate in ('C01', 'Windows Intel'):
            self.assertEqual(result['checks'][gate]['status'], 'BLOCKED')
        self.assertEqual(result['checks']['Linux AMD']['status'], 'FAIL')
        self.rows['C02']['status'] = 'ok'
        with self.assertRaises(ValueError):
            self.summary()

    def test_provenance(self):
        for changes in [dict(git_sha='b'*40), dict(clean_tree=1), dict(artifacts={}),
                        dict(artifacts={'../log': 'x'}), dict(artifacts={'missing': 'x'})]:
            with self.subTest(changes=changes):
                original = self.rows['C12']
                self.rows['C12'] = original | changes
                self.assertFalse(self.summary()['release_eligible'])
                self.rows['C12'] = original
        (self.root / 'log').write_bytes(b'changed')
        self.assertFalse(self.summary()['release_eligible'])

    def test_rejects_escaped_symlink_and_hashes_without_file_digest(self):
        with tempfile.TemporaryDirectory() as other:
            outside = Path(other) / 'outside.log'
            outside.write_bytes(b'proof')
            (self.root / 'link').symlink_to(outside)
            self.rows['C12'] = dict(status='PASS', git_sha='a'*40, clean_tree=True,
                                    artifacts={'link': hashlib.sha256(b'proof').hexdigest()})
            result = self.summary()
            self.assertEqual(result['checks']['C12']['status'], 'FAIL')
            self.assertFalse(result['release_eligible'])
        self.assertEqual(rc._sha256(self.root / 'log'), hashlib.sha256(b'proof').hexdigest())
