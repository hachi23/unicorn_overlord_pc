#!/usr/bin/env python3
"""Report recent presented frame intervals for the running Android game via adb."""
import argparse
import bisect
import math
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
        dumpsys battery | grep 'temperature:'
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


def capture(seconds, samples=None):
    if samples is not None:
        samples.append(device_stats())
    previous = presentation_times(history())
    if not previous:
        raise SystemExit("No initial frame for UnicornActivity")
    last = previous[-1]
    times = []
    deadline = time.monotonic() + seconds
    while (remaining := deadline - time.monotonic()) > 0:
        time.sleep(min(0.5, remaining))
        if samples is not None:
            samples.append(device_stats())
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
    p95 = sorted(times)[math.ceil(0.95 * len(times)) - 1]
    print(f"{len(times)} intervals over {sum(times)/1000:.2f} s, "
          f"{1000/statistics.mean(times):.1f} FPS, "
          f"median {statistics.median(times):.2f} ms, p95 {p95:.2f} ms")
    if args.histogram:
        a, b, c, d = frame_histogram(times)
        print(f"Intervals in ms  <=16.8 {a}  (16.8,33.4] {b}  (33.4,50.1] {c}  >50.1 {d}")
