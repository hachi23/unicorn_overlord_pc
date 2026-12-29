# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise an early battle using an isolated copy of an existing autosave."""
import argparse
from contextlib import contextmanager
import json
import math
import re
from pathlib import Path
import signal
import time

from PIL import Image, ImageChops, ImageStat

from scripts.prepare import sfo
from scripts.graphics_options import ASPECT_RATIOS, render_size
from tools.native.framing import center_box, extension_evidence
from tools.native.headless import Game, RESOLUTIONS
from tools.native.measurement import RESOURCE, collect


def capture_diagnostics(log):
    """Resource counters sampled every 600 frames. Captures stall the GPU."""
    samples = RESOURCE.findall(log)
    result = {'resource_samples': len(samples),
              'frame_windows': len(re.findall(r'^Frame stats:', log, re.M))}
    if samples:
        targets, textures, chunks = zip(*samples)
        result.update(max_observed_target_mib=max(map(float, targets)),
                      max_observed_texture_mib=max(map(float, textures)),
                      max_observed_overflow_chunks=max(map(int, chunks)))
    return result


def verify_output(log, image, expected):
    """Check the registered display and decoded native target independently."""
    registrations = re.findall(r'^VideoOut: [1-9]\d* display buffers (\d+)x(\d+),', log, re.M)
    if not registrations or tuple(map(int, registrations[-1])) != expected:
        raise ValueError(f'Expected VideoOut {expected}, got {registrations[-1:]}')
    if image.size != expected:
        raise ValueError(f'Expected native capture {expected}, got {image.size}')


def matches(frame, reference, region, tolerance=14):
    """Compare a UI landmark in 512x288 coordinates, ignoring the surrounding animation."""
    def sample(image):
        return image.resize((512, 288), Image.Resampling.BILINEAR).crop(region)
    return crop_matches(sample(frame), sample(reference), tolerance)


def crop_matches(actual, expected, tolerance=14):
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
    'win': (223, 214, 287, 235),
    'return': (208, 10, 303, 34),
    'system': (8, 76, 111, 161),
    'exit': (13, 150, 110, 167),
    'confirm': (160, 194, 347, 246),
}


def matches_scene(name, frame, reference, paused=None):
    if not matches(frame, reference, REGIONS[name]) and not (
            name == 'ordered' and paused is not None and matches(frame, paused, REGIONS[name])):
        return False
    # The three paused screens share a banner. Also check the movement target
    # before combat and the changed formation on return.
    if name == 'paused':
        return matches(frame, reference, (325, 126, 385, 156))
    if name == 'ordered':
        # Two timed analog presses can land a few frames apart. Only the
        # destination beacon can move horizontally, never the entire scene.
        scaled = frame.resize((512, 288), Image.Resampling.BILINEAR)
        expected = reference.resize((512, 288), Image.Resampling.BILINEAR).crop((360, 132, 366, 150))
        return any(crop_matches(scaled.crop((360 + dx, 132, 366 + dx, 150)), expected)
                   for dx in range(-12, 13))
    if name == 'return':
        return matches(frame, reference, (208, 97, 336, 162))
    return True


def checkpoint(game, artifacts, name, reference, timeout, label=None, paused=None):
    label = label or name
    end = time.monotonic() + min(timeout, game.remaining())
    consecutive = 0
    skip_at = time.monotonic() + 4
    frame = None
    try:
        while time.monotonic() < end:
            frame = game.frame(timeout=end - time.monotonic())
            box = center_box(*frame.size)
            view = frame if box == (0, 0, *frame.size) else frame.crop(box)
            if matches_scene(name, view, reference, paused):
                consecutive += 1
                if consecutive == 2 and time.monotonic() < end:
                    frame.save(artifacts / f'{label}.png')
                    print(f'Passed {label}', flush=True)
                    return frame.size
            else:
                consecutive = 0
                # Stop skipping once the logo appears, even while the prompt blinks.
                if name == 'start' and time.monotonic() >= skip_at:
                    if not matches(view, reference, (108, 26, 400, 105), 25):
                        game.press('cross')
                    skip_at = time.monotonic() + 3
            time.sleep(min(.25, game.remaining(), max(0, end - time.monotonic())))
    except TimeoutError as exc:
        raise TimeoutError(f'Timed out at {name}') from exc
    finally:
        if frame is not None and time.monotonic() >= end:
            frame.save(artifacts / f'failed-{label}.png')
    raise TimeoutError(f'Did not reach {name}')


def map_reference(base, directory, aspect, name):
    """Only replace the map landmark with a reviewed aspect-specific crop."""
    regions = {'move': REGIONS['move'], 'paused': (325, 126, 385, 156), 'return': (208, 97, 336, 162)}
    if aspect == '16:9' or name not in regions:
        return base
    path = directory / aspect.replace(':', 'x') / f'{name}.png'
    if not path.exists():
        return base
    w, h = render_size('720p', aspect)
    with Image.open(path) as source:
        if abs(source.width - source.height * w / h) > 3:
            raise ValueError(f'Incorrect reference aspect for {path}')
        center = source.crop(center_box(*source.size)).convert('RGB')
    scaled = center.resize(base.size, Image.Resampling.BILINEAR)
    result = base.copy()
    box = regions[name]
    result.paste(scaled.crop(box), box)
    return result


def load_references(fixtures, aspect='16:9', overrides=None):
    refs = {}
    seen = set()
    for name in REGIONS:
        with Image.open(fixtures / 'references' / f'{name}.png') as source:
            image = source.convert('RGB').resize((512, 288), Image.Resampling.BILINEAR)
        base = image
        image = map_reference(base, fixtures / 'references', aspect, name)
        if overrides is not None and image is not base:
            overrides.append(name)
        signature = image.tobytes()
        if signature in seen:
            raise ValueError(f'Duplicate reference frame at {name}')
        if not matches_scene(name, image, image):
            raise ValueError(f'Insufficient contrast at {name}')
        seen.add(signature)
        refs[name] = image
    for name in ('paused', 'ordered', 'return'):
        for other in ('paused', 'ordered', 'return'):
            if name != other and matches_scene(name, refs[other], refs[name], refs['paused']):
                raise ValueError(f'Indistinguishable references for {name} and {other}')
    return refs


def native_checkpoint(session, artifacts, name, label, reference, expected, attempts):
    """Retry animated HUD differences only. Keep every frame for diagnosis."""
    start = time.monotonic()
    deadline = start + min(session.remaining(), 10)
    for number in range(1, 5):
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError(f'Native frame deadline at {label}')
        image = session.native_frame(timeout=remaining)
        entry = {'file': f'native-{label}-{number}.png', 'size': image.size,
                 'elapsed_seconds': round(time.monotonic() - start, 3)}
        attempts.append(entry)
        image.save(artifacts / entry['file'])
        try:
            verify_output(session.log(), image, expected)
        except ValueError as exc:
            entry['result'] = str(exc)
            raise
        entry['center_box'] = center_box(*image.size)
        scaled = image.crop(entry['center_box']).resize((512, 288), Image.Resampling.BILINEAR)
        diff = ImageChops.difference(scaled, reference)
        entry['mean_rgb_error'] = [round(x, 2) for x in ImageStat.Stat(diff).mean]
        entry['landmark_error'] = [round(x, 2) for x in ImageStat.Stat(diff.crop(REGIONS[name])).mean]
        if name == 'paused':
            entry['target_error'] = [round(x, 2) for x in ImageStat.Stat(diff.crop((325, 126, 385, 156))).mean]
        matched = matches_scene(name, scaled, reference)
        if matched and name == 'paused':
            entry['extensions'] = extension_evidence(image)
            for side, metrics in entry['extensions'].items():
                if not metrics['detailed']:
                    entry['result'] = f'Undetailed {side} extension'
                    raise ValueError(entry['result'])
        if time.monotonic() >= deadline:
            entry['result'] = 'deadline'
            raise TimeoutError(f'Native frame deadline at {label}')
        if matched:
            entry['result'] = 'matched'
            return image.size
        entry['result'] = 'landmark mismatch'
    raise ValueError(f'Native capture missed the {label} landmark')


@contextmanager
def record_outcome(session, report, record):
    try:
        yield
    except BaseException as exc:
        report['failure'] = f'{type(exc).__name__}: {exc}'
        raise
    finally:
        counters = capture_diagnostics(session.log())
        report['capture_diagnostics'] = counters
        report['telemetry_present'] = bool(counters['resource_samples'] and counters['frame_windows'])
        record()


def write_report(path, report):
    temp = path.with_suffix('.json.tmp')
    temp.write_text(json.dumps(report, indent=2) + '\n')
    temp.replace(path)


def battle(game, fixtures, artifacts, timeout, resolution='720p', aspect='16:9', measure=False):
    if not math.isfinite(timeout) or timeout <= 0:
        raise ValueError('Timeout must be finite and positive')
    overrides = []
    refs = load_references(fixtures, aspect, overrides)
    metadata = sfo((game / 'sce_sys/param.sfo').read_bytes())
    if (metadata.get('TITLE_ID'), metadata.get('APP_VER')) != ('CUSA36381', '01.04'):
        raise ValueError('This route requires CUSA36381 v01.04')
    started = time.monotonic()
    if aspect not in ASPECT_RATIOS:
        raise ValueError(f'Unsupported aspect ratio {aspect}')
    expected = render_size(resolution, aspect)
    with Game(game, fixtures, artifacts, timeout, resolution=resolution, aspect=aspect, measure=measure) as session:
        report = {'completed': False, 'checkpoints': {}, 'resolution': resolution,
                  'reference_overrides': overrides, 'presenter_sizes': {},
                  'aspect': aspect, 'expected_size': expected, 'native_captures': {}}

        def record():
            report['duration_seconds'] = round(time.monotonic() - started, 2)
            write_report(artifacts / 'report.json', report)

        def expect(name, seconds=12, label=None):
            label = label or name
            report['waiting_for'] = label
            record()
            report['presenter_sizes'][label] = checkpoint(
                session, artifacts, name, refs[name], seconds, label, refs['paused'])
            report['checkpoints'][label] = round(time.monotonic() - started, 2)

            if label in ('paused', 'stage-after-win'):
                report['waiting_for'] = f'native-{label}'
                record()
                attempts = report.setdefault('native_attempts', {}).setdefault(label, [])
                report['native_captures'][label] = native_checkpoint(
                    session, artifacts, name, label, refs[name], expected, attempts)
                record()

        def press(keys, duration=.15):
            session.press(keys, duration)
            time.sleep(min(.35, session.remaining()))

        with record_outcome(session, report, record):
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
            if measure:
                report['waiting_for'] = 'map-measurement'
                data = report['map_measurement'] = {'scene_confirmed': False}
                record()
                collect(session, data, record)
                report['waiting_for'] = 'paused-after-measurement'
                record()
                # The first presenter frame already passed the independent baseline.
                # Compare the same window geometry across the capture-free interval.
                with Image.open(artifacts / 'paused.png') as initial:
                    before = initial.crop(center_box(*initial.size)).convert('RGB')
                checkpoint(session, artifacts, 'paused', before, 12, 'paused-after-measurement')
                data['scene_confirmed'] = True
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
        print('Battle completed and game exited normally.')


if __name__ == '__main__':
    # Give the context manager a chance to stop both process groups on CI cancellation.
    signal.signal(signal.SIGTERM, signal.default_int_handler)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('game', type=Path)
    parser.add_argument('fixtures', type=Path)
    parser.add_argument('artifacts', type=Path)
    parser.add_argument('--resolution', choices=RESOLUTIONS, default='720p',
                        help='Render preset. Use native for 1920x1080.')
    parser.add_argument('--aspect', choices=ASPECT_RATIOS, default='16:9')
    parser.add_argument('--measure', action='store_true',
                        help='Use the 60 Hz game clock and sample the paused map for one minute.')
    parser.add_argument('--timeout', type=float, default=240)
    args = parser.parse_args()
    battle(**vars(args))
