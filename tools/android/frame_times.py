#!/usr/bin/env python3
"""Report recent presented frame intervals for the running Android game via adb."""
import argparse
import bisect
import json
import math
from pathlib import Path
import statistics
import subprocess
import time


def shell(command):
    return subprocess.check_output(["adb", "shell", command], text=True)


def presentation_times(output):
    timestamps = []
    for row in output.splitlines():
        columns = row.split()
        if len(columns) != 3 or not columns[1].isdigit():
            continue
        presented = int(columns[1])
        if 0 < presented < 2**63 - 1 and (not timestamps or presented > timestamps[-1]):
            timestamps.append(presented)
    return timestamps


def intervals(output):
    timestamps = presentation_times(output)
    return [(b - a) / 1e6 for a, b in zip(timestamps, timestamps[1:])]


def history():
    # Select the SDL surface. The launcher and system UI have independent frame rates.
    return shell("""layer=$(dumpsys SurfaceFlinger --list |
        grep 'SurfaceView.*com.vwport.unicornoverlord.*UnicornActivity.*BLAST' | head -1)
        if [ -n "$layer" ]; then dumpsys SurfaceFlinger --latency "$layer"; fi""")


def frame_histogram(times):
    """Count presentation intervals near one, two, three or more 60 Hz refreshes."""
    bounds = (16.8, 33.4, 50.1)
    counts = [0] * (len(bounds) + 1)
    for ms in times:
        counts[bisect.bisect_left(bounds, ms)] += 1
    return counts


def device_stats():
    # Read-only snapshots. Some Android kernels hide individual counters.
    return shell("""for p in /sys/devices/system/cpu/cpufreq/policy*; do
            read -r cap 2>/dev/null < "$p/scaling_max_freq" || continue
            read -r max 2>/dev/null < "$p/cpuinfo_max_freq" || continue
            echo cpu ${p##*/} "$cap" "$max"
        done
        read -r busy total 2>/dev/null < /sys/class/kgsl/kgsl-3d0/gpubusy && echo gpu "$busy" "$total"
        dumpsys battery | grep -E 'temperature:|level:|powered:'
        for pid in $(pidof com.vwport.unicornoverlord); do
            awk '/^VmRSS:/ {print "rss_kib", $2}' /proc/$pid/status 2>/dev/null
        done
        dumpsys thermalservice | grep 'Thermal Status'
        focus=$(dumpsys window displays | grep mCurrentFocus)
        if [ -z "$focus" ]; then focus=$(dumpsys window | grep mCurrentFocus); fi
        if echo "$focus" | grep -Fq com.vwport.unicornoverlord.UnicornActivity
        then echo focused; else echo unfocused; fi""")


def summarize_stats(samples):
    caps, busy, battery, thermal = {}, [], [], []
    for sample in samples:
        for line in sample.splitlines():
            fields = line.split()
            if fields == ["unfocused"]:
                raise SystemExit("Game lost focus or focus unavailable during capture")
            if not fields or not fields[-1].isdigit():
                continue
            value = int(fields[-1])
            if fields[0] == "cpu" and len(fields) == 4 and fields[2].isdigit():
                caps.setdefault((fields[1], value), []).append(int(fields[2]))
            elif fields[0] == "gpu" and len(fields) == 3 and fields[1].isdigit() and value:
                if int(fields[1]) <= value:
                    busy.append(100 * int(fields[1]) / value)
            elif fields[0] == "temperature:":
                battery.append(value / 10)
            elif fields[:2] == ["Thermal", "Status:"]:
                thermal.append(value)
    for (policy, maximum), values in sorted(caps.items()):
        yield f"{policy} CPU cap {min(values)/1000:g}–{max(values)/1000:g} MHz of {maximum/1000:g} MHz"
    if busy:
        yield f"GPU busy median {statistics.median(busy):.1f}% ({len(busy)} samples)"
    if battery:
        yield f"Battery {min(battery):.1f}–{max(battery):.1f} °C"
    if thermal:
        yield f"Maximum thermal status {max(thermal)}"


def performance(times):
    ordered = sorted(times)
    if not ordered or ordered[0] <= 0:
        raise ValueError("Expected positive presentation intervals")
    count = len(ordered)
    slow = ordered[-math.ceil(count / 100):]
    return dict(intervals=count, seconds=sum(times) / 1000, fps=1000 / statistics.mean(times),
                low_1pct_fps=1000 / statistics.mean(slow), median_ms=statistics.median(times),
                p95_ms=ordered[math.ceil(0.95 * count) - 1],
                p99_ms=ordered[math.ceil(0.99 * count) - 1], worst_ms=ordered[-1])


def report(times, samples):
    result = performance(times)
    minutes = []
    elapsed = 0
    start = 0
    boundary = 60000
    for end, interval in enumerate(times, 1):
        elapsed += interval
        if elapsed >= boundary or end == len(times):
            minutes.append(performance(times[start:end]))
            start = end
            boundary = (elapsed // 60000 + 1) * 60000
    result['windows'] = minutes
    if samples:
        result['device_summary'] = list(summarize_stats(samples))
        levels, rss = [], []
        powered = False
        for sample in samples:
            for line in sample.splitlines():
                parts = line.split()
                if len(parts) == 2 and parts[1].isdigit():
                    if parts[0] == 'level:':
                        levels.append(int(parts[1]))
                    elif parts[0] == 'rss_kib':
                        rss.append(int(parts[1]))
                if parts[-2:] == ['powered:', 'true']:
                    powered = True
        if len(levels) >= 2 and not powered and all('powered: false' in s for s in samples):
            result['battery_drop_points'] = levels[0] - levels[-1]
        if rss:
            result.update(peak_rss_kib=max(rss), median_rss_kib=statistics.median(rss))
    return result


def capture(seconds, samples=None):
    if samples is not None:
        first = device_stats()
        if 'unfocused' in first:
            raise SystemExit("Game lost focus or focus unavailable during capture")
        samples.append(first)
    previous = presentation_times(history())
    if not previous:
        raise SystemExit("No initial frame for UnicornActivity")
    last = previous[-1]
    times = []
    deadline = time.monotonic() + seconds
    next_sample = deadline - seconds + 5
    while (remaining := deadline - time.monotonic()) > 0:
        time.sleep(min(0.5, remaining))
        if samples is not None and (deadline - remaining >= next_sample or remaining <= 0.5):
            sample = device_stats()
            if 'unfocused' in sample:
                raise SystemExit("Game lost focus or focus unavailable during capture")
            samples.append(sample)
            next_sample += 5
        current = presentation_times(history())
        if last not in current:
            raise SystemExit("Lost presentation history during capture")
        for stamp in current[current.index(last) + 1:]:
            times.append((stamp - last) / 1e6)
            last = stamp
    return times


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seconds", type=float, default=0,
                        help="Capture consecutive frames for this duration instead of reading recent history")
    parser.add_argument("--device-stats", action="store_true",
                        help="Sample CPU limits, GPU load, battery and focus alongside a timed capture")
    parser.add_argument("--report", type=Path, help="Write a new JSON report with per-minute frame statistics")
    parser.add_argument("--histogram", action="store_true",
                        help="Count presentation intervals in 60 Hz timing buckets")
    args = parser.parse_args()
    seconds = args.seconds
    if args.device_stats and not seconds:
        parser.error("--device-stats requires --seconds")
    samples = [] if args.device_stats else None
    if not math.isfinite(seconds) or seconds < 0:
        parser.error("--seconds must be finite and nonnegative")
    times = capture(seconds, samples) if seconds else intervals(history())
    if samples:
        print(*list(summarize_stats(samples)), sep="\n")
    if not times:
        raise SystemExit("No presentation history available for UnicornActivity")
    metrics = report(times, samples)
    if args.report:
        with args.report.open("x", encoding="utf-8") as out:
            json.dump(metrics, out, indent=2)
            out.write("\n")
    p95 = metrics['p95_ms']
    print(f"{len(times)} intervals over {sum(times)/1000:.2f} s, "
          f"{1000/statistics.mean(times):.1f} FPS, "
          f"median {statistics.median(times):.2f} ms, p95 {p95:.2f} ms, "
          f"p99 {metrics['p99_ms']:.2f} ms, 1% low {metrics['low_1pct_fps']:.1f} FPS")
    if args.histogram:
        a, b, c, d = frame_histogram(times)
        print(f"Intervals in ms  <=16.8 {a}  (16.8,33.4] {b}  (33.4,50.1] {c}  >50.1 {d}")
