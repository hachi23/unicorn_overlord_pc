# SPDX-License-Identifier: GPL-2.0-or-later
"""Capture camera motion separately from performance measurements."""
import argparse
from contextlib import ExitStack
import subprocess
from pathlib import Path
import time

from tools.native.gameplay import checkpoint, load_references, verify_output
from tools.native import headless
from tools.native.headless import Game, RESOLUTIONS


class _DisplayLaunch:
    """Adapt the fixed KWin command only during this standalone runner's startup."""

    def __init__(self, display):
        self.display = display

    def __getattr__(self, name):
        return getattr(subprocess, name)

    def Popen(self, command, **kwargs):
        if 'kwin_wayland' in command:
            command = command.copy()
            for option, value in zip(('--width', '--height'), self.display):
                command[command.index(option) + 1] = str(value)
        elif command[0] == 'bwrap':
            ini = Path(kwargs['env']['VW_DATA_DIR']) / 'vw.ini'
            ini.write_text(ini.read_text().replace('display_mode=windowed', 'display_mode=borderless'))
        return subprocess.Popen(command, **kwargs)


def capture(game, fixtures, artifacts, blur, resolution='720p', display=None):
    """Capture native targets. Optional display=(width, height) requests borderless presentation."""
    expected = RESOLUTIONS[resolution]
    if display is not None:
        display = tuple(display)
        if len(display) != 2 or any(type(n) is not int or n <= 0 for n in display):
            raise ValueError('Expected positive display dimensions')
    refs = load_references(fixtures)
    with ExitStack() as stack:
        original = headless.subprocess
        try:
            if display:
                headless.subprocess = _DisplayLaunch(display)
            session = stack.enter_context(Game(game, fixtures, artifacts, 120, measure=True,
                                               resolution=resolution, blur=blur))
        finally:
            headless.subprocess = original
        for name in ('start', 'continue', 'paused'):
            size = checkpoint(session, artifacts, name, refs[name], 55)
            if display and size != display:
                raise ValueError(f'Expected presenter {display}, got {size}')
            if name != 'paused':
                session.press('cross')
                time.sleep(.35)
        log = session.log()
        if 'Game: CUSA36381 v01.04 ' not in log or ('Native: 17-tap fast blur' in log) != (blur == 'fast'):
            raise ValueError('Unexpected game version or blur mode')

        def shot():
            image = session.native_frame(timeout=8)
            verify_output(session.log(), image, expected)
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
    parser.add_argument('--resolution', choices=RESOLUTIONS, default='720p')
    parser.add_argument('--display', type=int, nargs=2, metavar=('WIDTH', 'HEIGHT'))
    capture(**vars(parser.parse_args()))
