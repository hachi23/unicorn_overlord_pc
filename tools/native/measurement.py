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
