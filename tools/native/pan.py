# SPDX-License-Identifier: GPL-2.0-or-later
"""Capture camera motion separately from performance measurements."""
import argparse
from pathlib import Path
import time

from tools.native.gameplay import checkpoint, load_references, verify_output
from tools.native.headless import Game


def capture(game, fixtures, artifacts, blur):
    refs = load_references(fixtures)
    with Game(game, fixtures, artifacts, 120, measure=True, blur=blur) as session:
        for name in ('start', 'continue', 'paused'):
            checkpoint(session, artifacts, name, refs[name], 55)
            if name != 'paused':
                session.press('cross')
                time.sleep(.35)
        log = session.log()
        if 'Game: CUSA36381 v01.04 ' not in log or ('Native: 17-tap fast blur' in log) != (blur == 'fast'):
            raise ValueError('Unexpected game version or blur mode')

        def shot():
            image = session.native_frame(timeout=8)
            verify_output(session.log(), image, (1280, 720))
            return image

        base = shot()
        session._set_pad('lx=255')
        try:
            time.sleep(.36)
            moving = shot()
        finally:
            session._set_pad('')
        released = shot()
        time.sleep(.7)
        settled = shot()
        if 'fast blur unavailable' in session.log():
            raise RuntimeError('The requested fast shader was unavailable')
        for name, image in [('base', base), ('motion', moving), ('release', released), ('settled', settled)]:
            image.save(artifacts / f'{name}.png')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('game', 'fixtures', 'artifacts'):
        parser.add_argument(name, type=Path)
    parser.add_argument('--blur', choices=('original', 'fast'), required=True)
    capture(**vars(parser.parse_args()))
