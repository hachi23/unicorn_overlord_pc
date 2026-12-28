# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise an early battle using an isolated copy of an existing autosave."""
import argparse
import json
import math
from pathlib import Path
import signal
import time

from PIL import Image, ImageChops, ImageStat

from scripts.prepare import sfo
from tools.native.headless import Game


def matches(frame, reference, region, tolerance=14):
    """Compare a UI landmark in 512x288 coordinates, ignoring the surrounding animation."""
    def sample(image):
        return image.resize((512, 288), Image.Resampling.BILINEAR).crop(region)
    expected = sample(reference)
    actual = sample(frame)
    if any(max(ImageStat.Stat(crop).stddev) < 15 for crop in (expected, actual)):
        return False
    return max(ImageStat.Stat(ImageChops.difference(actual, expected)).mean) <= tolerance


# Use the menu or HUD in each scene. The map and combat camera animate independently.
REGIONS = {
    'start': (220, 221, 292, 241),
    'continue': (207, 178, 305, 193),
    'paused': (209, 10, 303, 34),
    'stage': (5, 74, 111, 160),
    'unit': (203, 151, 300, 181),
    'move': (277, 111, 340, 152),
    'ordered': (208, 10, 303, 34),
    'preview': (194, 215, 308, 258),
    'combat': (3, 6, 58, 70),
    'win': (215, 208, 292, 240),
    'return': (208, 10, 303, 34),
    'system': (8, 76, 111, 161),
    'exit': (13, 150, 110, 167),
    'confirm': (160, 194, 347, 246),
}


def matches_scene(name, frame, reference):
    if not matches(frame, reference, REGIONS[name]):
        return False
    # The three paused screens share a banner. Also check the movement target
    # before combat and the changed formation on return.
    if name in ('paused', 'ordered'):
        return matches(frame, reference, (325, 126, 385, 156))
    if name == 'return':
        return matches(frame, reference, (208, 97, 336, 162))
    return True


def checkpoint(game, artifacts, name, reference, timeout, label=None):
    label = label or name
    end = time.monotonic() + min(timeout, game.remaining())
    consecutive = 0
    skip_at = time.monotonic() + 4
    frame = None
    try:
        while time.monotonic() < end:
            frame = game.frame(timeout=end - time.monotonic())
            if matches_scene(name, frame, reference):
                consecutive += 1
                if consecutive == 2 and time.monotonic() < end:
                    frame.save(artifacts / f'{label}.png')
                    print(f'Passed {label}', flush=True)
                    return
            else:
                consecutive = 0
                # Stop skipping once the logo appears, even while the prompt blinks.
                if name == 'start' and time.monotonic() >= skip_at:
                    if not matches(frame, reference, (108, 26, 400, 105), 25):
                        game.press('cross')
                    skip_at = time.monotonic() + 3
            time.sleep(min(.25, game.remaining(), max(0, end - time.monotonic())))
    except TimeoutError as exc:
        raise TimeoutError(f'Timed out at {name}') from exc
    finally:
        if frame is not None and time.monotonic() >= end:
            frame.save(artifacts / f'failed-{label}.png')
    raise TimeoutError(f'Did not reach {name}')


def load_references(fixtures):
    refs = {}
    seen = set()
    for name in REGIONS:
        with Image.open(fixtures / 'references' / f'{name}.png') as source:
            image = source.convert('RGB').resize((512, 288), Image.Resampling.BILINEAR)
        signature = image.tobytes()
        if signature in seen:
            raise ValueError(f'Duplicate reference frame at {name}')
        if not matches_scene(name, image, image):
            raise ValueError(f'Insufficient contrast at {name}')
        seen.add(signature)
        refs[name] = image
    for name in ('paused', 'ordered', 'return'):
        for other in ('paused', 'ordered', 'return'):
            if name != other and matches_scene(name, refs[other], refs[name]):
                raise ValueError(f'Indistinguishable references for {name} and {other}')
    return refs


def battle(game, fixtures, artifacts, timeout):
    if not math.isfinite(timeout) or timeout <= 0:
        raise ValueError('Timeout must be finite and positive')
    refs = load_references(fixtures)
    metadata = sfo((game / 'sce_sys/param.sfo').read_bytes())
    if (metadata.get('TITLE_ID'), metadata.get('APP_VER')) != ('CUSA36381', '01.04'):
        raise ValueError('This route requires CUSA36381 v01.04')
    started = time.monotonic()
    with Game(game, fixtures, artifacts, timeout) as session:
        report = {'completed': False, 'checkpoints': {}}

        def record():
            report['duration_seconds'] = round(time.monotonic() - started, 2)
            (artifacts / 'report.json').write_text(json.dumps(report, indent=2) + '\n')

        def expect(name, seconds=12, label=None):
            label = label or name
            report['waiting_for'] = label
            record()
            checkpoint(session, artifacts, name, refs[name], seconds, label)
            report['checkpoints'][label] = round(time.monotonic() - started, 2)

        def press(keys, duration=.15):
            session.press(keys, duration)
            time.sleep(min(.35, session.remaining()))

        expect('start', 100)
        log = session.log()
        renderer = next((line for line in log.splitlines() if line.startswith('Native: renderer on ')), '')
        if not renderer or 'Game: CUSA36381 v01.04 ' not in log:
            raise RuntimeError('Expected the native renderer and CUSA36381 v01.04')
        report['renderer'] = renderer
        press('cross')
        expect('continue')
        press('cross')
        expect('paused', 40)
        if "save data 'SAVEDATA0' mounted at /savedata0 (existing, read-only)" not in session.log():
            raise RuntimeError('The expected battle autosave was not loaded')
        press('options')
        expect('stage')
        press('circle')
        press('cross')
        expect('unit')
        press('cross')
        expect('move')
        press('lx=255', .16)
        press('lx=255', .16)
        press('cross')
        expect('ordered')
        press('circle')
        expect('preview', 25)
        press('cross')
        expect('combat', 20)
        expect('win', 90)
        press('cross')
        expect('return', 25)
        press('options')
        expect('stage', label='stage-after-win')
        for _ in range(4):
            press('down')
        press('cross')
        expect('system')
        press('up')
        expect('exit')
        press('cross')
        expect('confirm')
        press('left')
        press('cross')
        report['waiting_for'] = 'shutdown'
        record()
        session.wait_exit()
        report.pop('waiting_for')
        report['completed'] = True
        record()
        print('Battle completed and game exited normally.')


if __name__ == '__main__':
    # Give the context manager a chance to stop both process groups on CI cancellation.
    signal.signal(signal.SIGTERM, signal.default_int_handler)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('game', type=Path)
    parser.add_argument('fixtures', type=Path)
    parser.add_argument('artifacts', type=Path)
    parser.add_argument('--timeout', type=float, default=240)
    args = parser.parse_args()
    battle(**vars(args))
