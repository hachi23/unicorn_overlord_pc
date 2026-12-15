# SPDX-License-Identifier: GPL-2.0-or-later
"""Supply v5 shaders to the packaged v1.7 desktop renderers on known 01.04 builds."""
import hashlib
import shutil
import tempfile
from pathlib import Path


def complete(folder):
    files = {p.name: p for p in folder.glob('*.spv')}
    return (len(files) == 1728 and {'546af9ea.spv', 'e041714c.spv'} <= files.keys()
            and all(p.is_file() and p.stat().st_size >= 20 for p in files.values()))


def prepare(helper, game, out, convert):
    from patches import SUPPORTED_EBOOTS
    eboot = game / 'eboot.bin'
    digest = hashlib.sha256(eboot.read_bytes()).hexdigest()
    base, _, retail = SUPPORTED_EBOOTS['CUSA36381']
    if digest not in (base, retail):
        return None
    key = digest[:16] + '-' + hashlib.sha256(helper.read_bytes()).hexdigest()[:16]
    # Each generation publishes its own marker last, even on concurrent launches.
    prefix = 'shaders-' + key + '-'
    for folder in out.glob(prefix + '*'):
        if (folder / 'ready').is_file() and complete(folder):
            return folder
    folder = Path(tempfile.mkdtemp(prefix=prefix, dir=out))
    try:
        if convert([str(helper), str(eboot), str(folder)]) or not complete(folder):
            raise OSError('incomplete shader conversion')
        (folder / 'ready').touch()
        return folder
    except Exception:
        shutil.rmtree(folder, ignore_errors=True)
        raise
