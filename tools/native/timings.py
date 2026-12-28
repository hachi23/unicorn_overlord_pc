#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Summarize a steady scene logged with VW_FRAME_STATS=1 VW_NATIVE_TIMINGS=1."""
import argparse
import math
import re
from collections import deque

TIMING = re.compile(r'^(Native|Present|Flip) timing: (?:frame \d+ )?(?:gpu_ms|interval_ms) (\d+\.\d+)$')


HOST = re.compile(r'^Native host: frame (\d+) record_ms ([\d.]+) wait_ms ([\d.]+) replay_ms ([\d.]+) total_ms ([\d.]+)$')


def summarize(lines, count, through_frame=None, target_fps=None):
    threshold = 25
    if target_fps is not None:
        if not math.isfinite(target_fps) or target_fps <= 0:
            raise ValueError('--target-fps must be finite and positive')
        threshold = 1500 / target_fps
        if not math.isfinite(threshold) or threshold <= 0:
            raise ValueError('--target-fps must yield a finite positive delay')
        if threshold.is_integer():
            threshold = int(threshold)

    samples = {name: deque(maxlen=count) for name in ('Native', 'Present', 'Flip')}
    reached = through_frame is None
    for line in lines:
        if through_frame is not None and line.startswith('Native timing: frame '):
            frame = int(line.split()[3])
            if frame > through_frame:
                break
            reached = frame == through_frame
        host = HOST.match(line)
        if host and (through_frame is None or int(host[1]) <= through_frame):
            for name, value in zip(('Record', 'Wait', 'Replay', 'Host'), host.groups()[1:]):
                if name not in samples:
                    samples[name] = deque(maxlen=count)
                samples[name].append(float(value))
        match = TIMING.match(line)
        if match:
            samples[match[1]].append(float(match[2]))
    if not reached:
        raise ValueError(f'no native timing for frame {through_frame}')
    for name, times in samples.items():
        if len(times) < count:
            raise ValueError(f'{name} has {len(times)} samples, need {count}')
    # Native submissions, presentations and flips may have different queue depths.
    # Report each distribution independently, without pretending they are frame-aligned.
    for name, times in samples.items():
        ordered = sorted(times)
        median, p99 = (ordered[math.ceil(count * p) - 1] for p in (.5, .99))
        print(f'{name:7} {count} samples  p50 {median:.3f}  p99 {p99:.3f}  max {ordered[-1]:.3f} ms')
    flips = samples['Flip']
    if sum(flips):
        late = sum(x > threshold for x in flips)
        print(f'{1000 * count / sum(flips):.3f} FPS, {late} interval{"" if late == 1 else "s"} over {threshold} ms')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=argparse.FileType('r', errors='replace'))
    parser.add_argument('--last', type=int, default=3600, help='sample count per stream (default 3600)')
    parser.add_argument('--through-frame', type=int, help='stop at this native frame in a longer log')
    parser.add_argument('--target-fps', type=float,
                        help='warn for flip intervals over 1.5 target frames (default 25 ms)')
    args = parser.parse_args()
    if args.last <= 0:
        parser.error('--last must be positive')
    try:
        summarize(args.log, args.last, args.through_frame, target_fps=args.target_fps)
    except ValueError as error:
        parser.error(str(error))
