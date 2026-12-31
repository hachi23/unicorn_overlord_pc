# SPDX-License-Identifier: GPL-2.0-or-later
"""Aggregate independently collected RC gate reports for one candidate.

aggregate takes a mapping keyed by gate name. PASS rows must carry status,
git_sha, clean_tree and artifacts (relative path -> lowercase SHA-256).
The caller supplies the candidate's full git SHA and clean-tree observation.
Missing evidence blocks release. Artifact bytes are verified under artifact_root.
"""
import hashlib
import os
from pathlib import Path
import re
import stat

CAMPAIGN = tuple(f'C{i:02d}' for i in range(1, 13))
HARDWARE = ('Linux AMD', 'Windows NVIDIA', 'Windows Intel', 'Steam Deck OLED', 'Android pre32')
MANDATORY = CAMPAIGN + HARDWARE


def _linked(path):
    if path.is_symlink() or (hasattr(path, 'is_junction') and path.is_junction()):
        return True
    if os.name == 'nt':
        try:
            return bool(os.lstat(path).st_file_attributes & getattr(stat, 'FILE_ATTRIBUTE_REPARSE_POINT', 0))
        except OSError:
            return False
    return False


def _sha256(path):
    digest = hashlib.sha256()
    with path.open('rb') as stream:
        while chunk := stream.read(1 << 20):
            digest.update(chunk)
    return digest.hexdigest()


def _verify(root, artifacts):
    if not isinstance(artifacts, dict) or not artifacts:
        return 'BLOCKED', 'Missing artifact hashes'
    resolved_root = root.resolve()
    for name, expected in artifacts.items():
        if (not isinstance(name, str) or not name or '\\' in name or ':' in name
                or any(part in ('', '.', '..') for part in name.split('/'))):
            return 'FAIL', 'Unsafe artifact path'
        path = root
        for part in name.split('/'):
            path /= part
            if _linked(path):
                return 'FAIL', 'Linked artifact'
        try:
            if not path.is_file():
                return 'BLOCKED', 'Missing artifact'
            if not path.resolve().is_relative_to(resolved_root):
                return 'FAIL', 'Linked artifact'
            digest = _sha256(path)
        except OSError:
            return 'BLOCKED', 'Unreadable artifact'
        if digest != expected:
            return 'FAIL', 'Artifact hash mismatch'
    return 'PASS', ''


def aggregate(evidence, *, git_sha, clean_tree, artifact_root, campaign_blockers, optional=()):
    """Return a JSON-ready summary. campaign_blockers lists all unresolved issues."""
    if (not isinstance(git_sha, str) or not re.fullmatch(r'[0-9a-f]{40}(?:[0-9a-f]{24})?', git_sha)
            or type(clean_tree) is not bool or not isinstance(campaign_blockers, (list, tuple))
            or not isinstance(evidence, dict)):
        raise ValueError('Invalid release candidate')
    gates = MANDATORY + tuple(optional)
    if len(set(gates)) != len(gates) or set(evidence).difference(gates):
        raise ValueError('Unknown or duplicate gate')
    checks = {}
    for gate in gates:
        required = gate in MANDATORY
        row = evidence.get(gate, {'status': 'BLOCKED' if required else 'SKIP',
                                  'reason': 'No evidence supplied'})
        if not isinstance(row, dict) or row.get('status') not in ('PASS', 'FAIL', 'BLOCKED', 'SKIP'):
            raise ValueError(f'Invalid status for {gate}')
        status, reason = row['status'], row.get('reason', '')
        if status == 'SKIP' and required:
            status, reason = 'BLOCKED', 'Mandatory gate cannot be skipped'
        if status == 'PASS':
            if not clean_tree or row.get('clean_tree') is not True or row.get('git_sha') != git_sha:
                status, reason = 'BLOCKED', 'Requires matching clean revision'
            else:
                status, reason = _verify(Path(artifact_root), row.get('artifacts'))
        checks[gate] = dict(row, status=status, reason=reason, mandatory=required)
    eligible = clean_tree and not campaign_blockers and all(
        checks[gate]['status'] == 'PASS' for gate in MANDATORY)
    return dict(git_sha=git_sha, clean_tree=clean_tree, checks=checks,
                campaign_blockers=list(campaign_blockers), release_eligible=eligible)
