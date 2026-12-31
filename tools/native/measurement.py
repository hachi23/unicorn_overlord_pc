# SPDX-License-Identifier: GPL-2.0-or-later
"""Steady paused-map observations from the existing five-second frame log."""
import re
import time

WINDOWS = 12
FRAME = re.compile(r'^Frame stats: (\d+\.\d+) FPS, worst frame (\d+\.\d+) ms '
                   r'\(vblank (\d+) Hz\)\n', re.M)
RESOURCE = re.compile(
    r'^Native: renderer drew .*?\d+ targets \(([\d.]+) MiB\), '
    r'\d+ textures \(([\d.]+) MiB, .*?rings [\d.]+ MiB \(peak [\d.]+, (\d+) overflow\)',
    re.M)


def summarize(log):
    # The first summary can straddle a screenshot. Ignore any polling overshoot.
    frames = list(FRAME.finditer(log))[:WINDOWS + 1]
    windows = [dict(fps=float(m[1]), worst_ms=float(m[2]), vblank_hz=int(m[3]))
               for m in frames[1:]]
    bounded = log[frames[0].end():frames[-1].start()] if windows else ''
    if re.search(r'^(Frame dump:|Native: .* image written to )', bounded, re.M):
        raise ValueError('Unexpected capture during map measurement')
    samples = RESOURCE.findall(bounded)
    result = dict(windows=windows, resource_samples=len(samples),
                  resource_evidence=len(samples) >= 3)
    if samples:
        for key, values in zip(('target_mib', 'texture_mib', 'overflow_chunks'), zip(*samples)):
            numbers = list(map(int if key == 'overflow_chunks' else float, values))
            result[key] = dict(first=numbers[0], last=numbers[-1], maximum=max(numbers),
                               delta=round(numbers[-1] - numbers[0], 1))
    return result


def collect(session, result, persist=None):
    offset = len(session.log())
    while True:
        session.remaining()
        previous = len(result.get('windows', []))
        result.update(summarize(session.log()[offset:]))
        if persist and len(result['windows']) > previous:
            persist()
        if len(result['windows']) == WINDOWS:
            return
        time.sleep(min(.5, session.remaining()))


def resources(log):
    """Allocation samples and cumulative high-water marks, independent of physical residency."""
    pattern = (r'^Native resources: frame (\d+) targets (\d+) textures (\d+) '
               r'peak_targets (\d+) peak_textures (\d+) overflow (\d+)$')
    return [dict(frame=int(frame), targets_mib=int(targets)/1048576, textures_mib=int(textures)/1048576,
                 peak_targets_mib=int(pt)/1048576, peak_textures_mib=int(px)/1048576, overflow=int(n))
            for frame, targets, textures, pt, px, n in re.findall(pattern, log, re.M)]


def combat_stats(path, start, end, seconds):
    from tools.native.timings import TIMING, window_stats

    with path.open('rb') as log:
        log.seek(start)
        data = log.read(end - start)
    lines = data.decode(errors='replace').splitlines(keepends=True)
    if lines and not lines[-1].endswith('\n'):
        lines.pop()
    result = window_stats(lines)
    elapsed = sum(float(m[2]) for line in lines if (m := TIMING.match(line)) and m[1] == 'Flip') / 1000
    # A partial stream could look smooth while omitting a long stall at either end.
    if abs(elapsed - seconds) > .25:
        raise ValueError(f'Flip duration {elapsed:.3f}s disagrees with wall time {seconds:.3f}s')
    result.update(start_byte=start, end_byte=end, seconds=seconds, flip_seconds=elapsed)
    return result


def resident_mib(entries):
    """Linux DRM client totals. Multiple handles can refer to one client."""
    clients = {}
    for entry in entries:
        fields = dict(re.findall(r'^(drm-[\w-]+):[ \t]*(.*)$', entry, re.M))
        if 'drm-client-id' not in fields or 'drm-pdev' not in fields:
            continue
        key = fields['drm-pdev'], fields['drm-client-id']
        values = {}
        for pool in ('vram', 'gtt'):
            value = fields.get('drm-resident-' + pool, '')
            if value == '0':
                values[pool] = 0
            elif re.fullmatch(r'\d+ KiB', value):
                values[pool] = int(value.split()[0]) / 1024
        if len(values) == 2:
            clients[key] = values
    if clients:
        return {pool: sum(v[pool] for v in clients.values()) for pool in ('vram', 'gtt')}
    return None


def game_residency(group, proc=None):
    import os
    from pathlib import Path

    if proc is None:
        proc = Path('/proc')
    try:
        # Bubblewrap and the launcher sit between the session leader and vwport.
        pending = [str(group)]
        games = []
        while pending:
            pid = pending.pop()
            try:
                if os.getpgid(int(pid)) != group:
                    continue
                if (proc / pid / 'comm').read_text().strip() == 'vwport':
                    games.append(proc / pid)
                else:
                    pending.extend((proc / f'{pid}/task/{pid}/children').read_text().split())
            except (FileNotFoundError, ProcessLookupError):
                continue
        if len(games) == 1:
            data = {}
            try:
                status = (games[0] / 'status').read_text(errors='replace')
                rss = re.search(r'^VmRSS:\s+(\d+) kB', status, re.M)
                if rss:
                    data['process_rss'] = int(rss[1]) / 1024
            except OSError:
                pass

            drm_incomplete = False

            def entries():
                nonlocal drm_incomplete
                try:
                    for path in (games[0] / 'fdinfo').iterdir():
                        try:
                            yield path.read_text(errors='replace')
                        except (FileNotFoundError, ProcessLookupError):
                            continue
                        except OSError:
                            drm_incomplete = True
                            return
                except OSError:
                    drm_incomplete = True
                    return

            drm = resident_mib(entries())
            if drm and not drm_incomplete:
                data.update(drm)
            return data or None
    except OSError:
        pass
    return None


AUDIO_STATS = re.compile(
    r'^Audio stats port 0: (\d+) buffers/5s \(expected (\d+)\), max gap ([\d.]+) ms, '
    r'min queued (-?\d+) bytes, starved (\d+)$', re.M)


def startup_audio(log):
    """Report the first main-port interval, which may contain only silence."""
    line = next((row for row in log.splitlines() if row.startswith('Audio stats port 0:')), '')
    match = AUDIO_STATS.fullmatch(line)
    if not match:
        raise ValueError('Missing or malformed startup audio window')
    buffers, expected, gap, queued, starved = match.groups()
    buffers, expected, queued, starved = map(int, (buffers, expected, queued, starved))
    if (buffers < 2 or expected != 5 * 48000 // 256 or not 0 <= queued < 1 << 30
            or starved >= buffers or (queued == 0) != (starved > 0)):
        raise ValueError(f'Invalid startup audio counters: {line}')
    return dict(buffers=buffers, expected=expected, max_gap_ms=float(gap),
                min_queue_bytes=queued, starved=starved, healthy=starved == 0)


def combat_audio(setup, window):
    """Use a complete, non-silent main-port interval inside confirmed combat."""
    if ('Runtime: audio backend dummy\n' not in setup or 'Runtime: audio device 2 ch,' not in setup
            or 'Runtime: audio port 0 mono enabled\n' not in setup
            or not re.search(r'^Runtime: audio port 0 opened \(type 0, 8 ch, .*mixed to stereo\)', setup, re.M)):
        raise ValueError('Expected mono on the dummy stereo device and an eight-channel main port')
    stats = AUDIO_STATS.findall(window)
    levels = re.findall(r'^Audio levels port 0: input rms ([\d.]+) peak ([\d.]+), '
                        r'output rms ([\d.]+) peak ([\d.]+), downmix clipped (\d+)$', window, re.M)
    # The first logged interval may have begun during the transition.
    if len(levels) < 2 or len(stats) != len(levels):
        raise ValueError('Missing complete combat audio window')
    buffers, expected, gap, queued, starved = stats[-1]
    source, peak, output, out_peak, clips = levels[-1]
    # This fixture uses 256-frame blocks at 48 kHz. Allow 10% cadence drift
    # and a maximum inter-buffer gap of eight periods, rounded to log precision.
    if (int(expected) != 5 * 48000 // 256 or abs(int(buffers) - int(expected)) > int(expected) / 10
            or float(gap) > round(8 * 256 * 1000 / 48000, 2)
            or not 0 < int(queued) < 1 << 30 or int(starved) or int(clips)):
        raise ValueError(f'Unhealthy combat audio: {stats[-1]}, clipped {clips}')
    if not (0 < float(source) <= float(peak) and 0 < float(output) <= float(out_peak) <= 1):
        raise ValueError('Missing or invalid combat signal')
    return dict(input_rms=float(source), input_peak=float(peak), output_rms=float(output),
                output_peak=float(out_peak), clipped=int(clips), buffers=int(buffers),
                expected=int(expected), max_gap_ms=float(gap), min_queue_bytes=int(queued), starved=int(starved))
