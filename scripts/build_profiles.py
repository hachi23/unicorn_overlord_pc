# SPDX-License-Identifier: GPL-2.0-or-later
"""Authoritative executable identity and capability registry for Unicorn Overlord builds."""
import hashlib
from pathlib import Path

CAPABILITIES = (
    'native_renderer',
    'battle_cursor',
    'button_icons',
    'battle_timer_freeze',
    'battle_preview',
    'true_zenoiran',
    'gameplay_patches',
    'ultrawide',
)

_FULL_CAPS = {cap: True for cap in CAPABILITIES}
_HK_CAPS = {
    'native_renderer': True,
    'battle_cursor': True,
    'button_icons': True,
    'battle_timer_freeze': False,
    'battle_preview': False,
    'true_zenoiran': True,
    'gameplay_patches': False,
    'ultrawide': True,
}

# Order matches patches.SUPPORTED_EBOOTS tuple order:
# (01.04 backport, HK 1.05, 01.04 retail).
PROFILES = (
    {
        'id': 'CUSA36381-01.04-backport',
        'title_id': 'CUSA36381',
        'label': 'Asia 01.04 (backport)',
        'app_ver': '01.04',
        'master_ver': '01.04',
        'sha256': 'de8e4970ae6ab39278bd61cd7818d7844adf934e1909e1356476a28d239414c4',
        'capabilities': dict(_FULL_CAPS),
    },
    {
        'id': 'CUSA36381-01.05-hk',
        'title_id': 'CUSA36381',
        'label': 'Hong Kong 01.00 (master 01.05)',
        'app_ver': '01.00',
        'master_ver': '01.05',
        'sha256': 'fff894f5f889c19ba09b4af1cd7b8b403649a85540ff45137728218edc7c8eaf',
        'capabilities': dict(_HK_CAPS),
    },
    {
        'id': 'CUSA36381-01.04-retail',
        'title_id': 'CUSA36381',
        'label': 'Asia 01.04 (retail)',
        'app_ver': '01.04',
        'master_ver': '01.04',
        'sha256': '67c1d56190a242720fa73d5061f5c9f49bfea1763091305da1049c95f207db5e',
        'capabilities': dict(_FULL_CAPS),
    },
)

BY_TITLE = {}
BY_KEY = {}
for _profile in PROFILES:
    BY_TITLE.setdefault(_profile['title_id'], []).append(_profile['sha256'])
    BY_KEY[(_profile['title_id'], _profile['sha256'])] = _profile

SUPPORTED_EBOOTS = {title: tuple(hashes) for title, hashes in BY_TITLE.items()}


def _sha256_file(path):
    digest = hashlib.sha256()
    with Path(path).open('rb') as stream:
        while chunk := stream.read(1 << 20):
            digest.update(chunk)
    return digest.hexdigest()


def identify_build(game, *, title_id=None):
    """Return a sanitized capability report for a game folder without leaking paths or full hashes."""
    if title_id is None:
        if __package__:
            from .patches import game_title_id
        else:
            from patches import game_title_id
        title_id = game_title_id(game)
    eboot = Path(game) / 'eboot.bin'
    try:
        digest = _sha256_file(eboot)
    except OSError:
        return {
            'id': 'unknown',
            'title_id': title_id or 'unknown',
            'recognized': False,
            'capabilities': {cap: None for cap in CAPABILITIES},
        }
    profile = BY_KEY.get((title_id, digest))
    if not profile:
        return {
            'id': 'unrecognized',
            'title_id': title_id or 'unknown',
            'recognized': False,
            'eboot_prefix': digest[:12],
            'capabilities': {cap: False for cap in CAPABILITIES},
        }
    return {
        'id': profile['id'],
        'title_id': profile['title_id'],
        'label': profile['label'],
        'app_ver': profile['app_ver'],
        'master_ver': profile['master_ver'],
        'recognized': True,
        'eboot_prefix': digest[:12],
        'capabilities': dict(profile['capabilities']),
    }
