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
from tools.native.measurement import RESOURCE, collect, combat_audio, combat_stats, game_residency, resources, startup_audio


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


# Reviewed separately from the shared one-battle fixtures.
PROGRESSION_REGIONS = {
    'unit-2': ((207, 151, 255, 170), (315, 124, 348, 162)),
    'move-2': (REGIONS['move'], (315, 124, 348, 162)),
    'target-2': ((279, 113, 319, 137), (0, 210, 63, 262)),
    'attack-2': ((206, 144, 306, 179), (0, 210, 63, 262)),
    'ordered-2': (REGIONS['paused'], (300, 123, 353, 158)),
    'preview-2': (REGIONS['preview'], (0, 210, 63, 262)),
    'return-2': (REGIONS['paused'], (270, 94, 363, 160), (328, 268, 344, 279)),
}


def matches_scene(name, frame, reference, paused=None):
    if name in PROGRESSION_REGIONS:
        return all(matches(frame, reference, box) for box in PROGRESSION_REGIONS[name])
    if name == 'selection-paused':
        # The banner pulses. Map commands disappear on selection and the enemy
        # landmark changes once an order has been issued.
        return (matches(frame, reference, (14, 51, 116, 96))
                and matches(frame, reference, (325, 126, 385, 156)))
    if name == 'combat-after-profile':
        # Both flags ripple while the scenery moves underneath them.
        def flag(image, box):
            return (image.resize((512, 288), Image.Resampling.BILINEAR).crop(box)
                    .resize((18, 17), Image.Resampling.BILINEAR))
        return all(crop_matches(flag(frame, box), flag(reference, box))
                   for box in ((14, 16, 51, 50), (462, 16, 498, 50)))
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


def checkpoint(game, artifacts, name, reference, timeout, label=None, paused=None, retain=True):
    label = label or name
    end = time.monotonic() + min(timeout, game.remaining())
    consecutive = 0
    skip_at = time.monotonic() + 4
    frame = None
    try:
        while time.monotonic() < end:
            frame = game.frame(timeout=end - time.monotonic())
            if getattr(game, "safe_wide", False) and frame.size != render_size("720p", "21:9"):
                raise ValueError(f"Incorrect 32:9 Safe presenter size {frame.size}")
            box = center_box(*frame.size)
            view = frame if box == (0, 0, *frame.size) else frame.crop(box)
            if matches_scene(name, view, reference, paused):
                consecutive += 1
                if consecutive == 2 and time.monotonic() < end:
                    if retain:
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


def load_references(fixtures, aspect='16:9', overrides=None, progression=False):
    refs = {}
    seen = set()
    names = list(REGIONS)
    if progression:
        names.extend(PROGRESSION_REGIONS)
    for name in names:
        directory = fixtures / 'references'
        if name in PROGRESSION_REGIONS:
            directory /= 'progression'
        with Image.open(directory / f'{name}.png') as source:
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
    if progression:
        for name in PROGRESSION_REGIONS:
            for other, image in refs.items():
                if name != other and matches_scene(name, image, refs[name]):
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


def selection_cycles(count, press, observe, remaining):
    # Hold each state until the next five-second boundary. Keep evidence bounded.
    for cycle in range(1, count + 1):
        keep = cycle in (1, 2, count) or cycle % 30 == 0
        for key, name in [('cross', 'unit'), ('circle', 'paused')]:
            start = time.monotonic()
            press(key)
            observe(name, cycle, keep)
            time.sleep(min(max(0, start + 5 - time.monotonic()), remaining()))


def battle(game, fixtures, artifacts, timeout, resolution='720p', aspect='16:9', measure=False, combat_profile=False,
           safe_wide=False, selection_cycles_count=0, audio_check=False, fast_forward=False, timed_control=False,
           progression=False):
    if progression and aspect != '16:9':
        raise ValueError('Progression requires 16:9 reference framing')
    if timed_control and (fast_forward or audio_check or combat_profile):
        raise ValueError("Timed control requires uninterrupted combat")
    if fast_forward and (audio_check or combat_profile):
        raise ValueError('fast-forward is too short for normal combat sampling')
    if not math.isfinite(timeout) or timeout <= 0:
        raise ValueError('Timeout must be finite and positive')
    if selection_cycles_count < 0 or selection_cycles_count * 10 >= timeout:
        raise ValueError('Selection cycles require a nonnegative count and at least 10 seconds each plus the route')
    overrides = []
    refs = load_references(fixtures, aspect, overrides, progression)
    metadata = sfo((game / 'sce_sys/param.sfo').read_bytes())
    if (metadata.get('TITLE_ID'), metadata.get('APP_VER')) != ('CUSA36381', '01.04'):
        raise ValueError('This route requires CUSA36381 v01.04')
    started = time.monotonic()
    if aspect not in ASPECT_RATIOS:
        raise ValueError(f'Unsupported aspect ratio {aspect}')
    expected = render_size(resolution, aspect)
    with Game(game, fixtures, artifacts, timeout, resolution=resolution, aspect=aspect,
              measure=measure, combat_profile=combat_profile or selection_cycles_count > 0, safe_wide=safe_wide,
              audio_check=audio_check or fast_forward or timed_control) as session:
        report = {'completed': False, 'checkpoints': {}, 'resolution': resolution,
                  'reference_overrides': overrides, 'presenter_sizes': {},
                  'aspect': aspect, 'safe_wide': safe_wide, 'expected_size': expected, 'native_captures': {}}

        def record():
            report['duration_seconds'] = round(time.monotonic() - started, 2)
            write_report(artifacts / 'report.json', report)

        resource_offset = 0

        def observe_resources(label):
            nonlocal resource_offset
            with (artifacts / 'game.log').open('rb') as stream:
                stream.seek(resource_offset)
                block = stream.read()
                complete = block.rfind(b'\n') + 1
                resource_offset += complete
            samples = resources(block[:complete].decode(errors='replace'))
            if samples:
                report.setdefault('resource_checkpoints', {})[label] = samples[-1]
            report.setdefault('drm_resident_mib', {})[label] = game_residency(session.process.pid)

        def expect(name, seconds=12, label=None):
            label = label or name
            report['waiting_for'] = label
            record()
            scene = 'combat-after-profile' if label == 'combat-2' else name
            report['presenter_sizes'][label] = checkpoint(
                session, artifacts, scene, refs[name], seconds, label, refs['paused'])
            report['checkpoints'][label] = round(time.monotonic() - started, 2)

            if combat_profile:
                observe_resources(label)
            if label in ('paused', 'stage-after-win', 'stage-after-win-2'):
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
            if selection_cycles_count:
                report['selection_cycles'] = dict(requested=selection_cycles_count, completed=0)
                with Image.open(artifacts / 'paused.png') as initial:
                    paused = initial.crop(center_box(*initial.size)).convert('RGB')

                def selection(name, cycle, keep):
                    label = f'selection-{cycle}-{name}'
                    report['waiting_for'] = label
                    reference = paused if name == 'paused' else refs[name]
                    scene = 'selection-paused' if name == 'paused' else name
                    checkpoint(session, artifacts, scene, reference, 12, label, retain=keep)
                    observe_resources(label)
                    if name == 'paused':
                        report['selection_cycles']['completed'] = cycle
                        record()

                selection_cycles(selection_cycles_count, press, selection, session.remaining)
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
            if audio_check:
                report['waiting_for'] = 'combat-audio'
                record()
                setup = session.log()
                audio_start = time.monotonic()
                report['startup_audio'] = startup_audio(setup)
                if not report['startup_audio']['healthy']:
                    print('Warning: empty startup audio queue', report['startup_audio'], flush=True)
                record()
            if combat_profile:
                report['waiting_for'] = 'combat-profile'
                record()
                log = artifacts / 'game.log'
                time.sleep(min(1, session.remaining()))
                start = log.stat().st_size
                begin = time.monotonic()
                time.sleep(min(8, session.remaining()))
                end = log.stat().st_size
                duration = time.monotonic() - begin
                session.remaining()
                profile = report['combat_profile'] = combat_stats(log, start, end, duration)
                report['waiting_for'] = 'combat-after-profile'
                record()
            if audio_check:
                time.sleep(min(max(0, audio_start + 10.5 - time.monotonic()), session.remaining()))
                report['combat_audio'] = combat_audio(setup, session.log()[len(setup):])
            if combat_profile or audio_check:
                checkpoint(session, artifacts, 'combat-after-profile', refs['combat'], 4)
            if combat_profile:
                observe_resources('combat-after-profile')
                profile['scene_confirmed'] = True
            if fast_forward:
                offset = len(session.log())
                with session.hold('r2'):
                    expect('win', 90)
                if 'Runtime: pad file: buttons 0x200 ' not in session.log()[offset:]:
                    raise RuntimeError('R2 input was not observed during combat')
                report['fast_forward'] = True
            else:
                expect('win', 90)
            press('cross')
            expect('return', 25)
            press('options')
            expect('stage', label='stage-after-win')
            if progression:
                press('circle')
                press('cross')
                expect('unit-2')
                press('cross')
                expect('move-2')
                press('lx=255', .23)
                expect('target-2')
                press('cross')
                expect('attack-2')
                press('cross')
                expect('ordered-2')
                press('circle')
                expect('preview-2', 25)
                press('cross')
                expect('combat', 20, 'combat-2')
                expect('win', 90, 'win-2')
                press('cross')
                expect('return-2', 25)
                press('options')
                expect('stage', label='stage-after-win-2')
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
    parser.add_argument('--progression', action='store_true',
                        help='Continue into the second encounter with the Zenoiran Spearbearer.')
    parser.add_argument('--resolution', choices=RESOLUTIONS, default='720p',
                        help='Render preset. Use native for 1920x1080.')
    parser.add_argument('--aspect', choices=ASPECT_RATIOS, default='16:9')
    parser.add_argument('--selection-cycles', type=int, default=0, dest='selection_cycles_count',
                        help='Repeat unit selection and cancellation at 60 Hz. Allow ten seconds per cycle.')
    parser.add_argument('--safe-wide', action='store_true',
                        help='Test borderless 21:9 Fit on a 32:9 desktop. Requires --aspect 21:9.')
    parser.add_argument('--timed-control', action='store_true',
                        help='Run uninterrupted combat with the same audio settings as --fast-forward.')
    parser.add_argument('--fast-forward', action='store_true',
                        help='Hold R2 from combat to victory with the same dummy audio setup as --audio-check.')
    parser.add_argument('--audio-check', action='store_true',
                        help='Check a full combat audio interval with the dummy stereo device and mono enabled.')
    parser.add_argument('--combat-profile', action='store_true',
                        help='Collect eight seconds of combat timings with the 60 Hz game clock.')
    parser.add_argument('--measure', action='store_true',
                        help='Use the 60 Hz game clock and sample the paused map for one minute.')
    parser.add_argument('--timeout', type=float, default=240)
    args = parser.parse_args()
    battle(**vars(args))
