# Experimental Android pre32

Pre32 uses version code 34 and the pre31 application ID. Keep the existing signing key. A fresh checkout with a new debug key cannot upgrade pre31. Before sharing any candidate run `bash tools/android/verify_experimental.sh candidate.apk pre31.apk` against the exact distributed APK.

## Adaptive thermal limit

Enable the optional thermal limit under Performance. Android reports a thermal status every five seconds. Moderate limits rendering to 40 FPS on 80 or 120 Hz displays, 45 FPS on 90 Hz displays and 30 FPS otherwise. Severe or higher always limits rendering to 30 FPS. A lower user limit wins. A fixed environment override bypasses the monitor. Each step back up requires a minute of consistent cooler readings. Missing readings interrupt recovery. Disable the option to return to the selected limit.

## Verification

- Run `bash tools/android/check_host.sh` for the thermal state machine and Java installation and mod tests. CI also compiles the test for ARM64 and checks the launcher with Android lint. These checks exclude the external native libraries and the bundled compiler.
- Build the full APK using `bash tools/android/build_android.sh` with the documented native dependencies. Verify it before installation.
- On a backed-up test device check an in-place upgrade, load a save, suspend and resume, then repeat the same battle and map route for 30 and 60 minutes with the toggle off and on. Record model, Android build, driver, display refresh, graphics preset, thermal status, frame times, battery drain and peak memory. Stop on a device warning. Verify the cap releases after cooling and never exceeds a lower user setting.
- Keep the experimental label until sustained play and upgrade checks pass on physical devices. Keep pre31 on the unified release page until then.

## Repeatable measurements

With the same scene in the foreground, run the following from the repository root. Use a fresh filename for every capture.

```bash
python3 tools/android/frame_times.py --seconds 600 --device-stats --report baseline-10m.json
```

Repeat with 1800 and 3600 seconds for longer sessions. The report includes minute windows, median, p95 and p99 presentation intervals and average FPS. The 1% low is 1000 divided by the mean of the slowest 1% of intervals in milliseconds. Memory is sampled resident size when readable. Android can hide process counters. Battery drop in percentage points is omitted when the phone reports external power. Use wireless debugging for battery comparisons. A lost presentation history or a sampled focus interruption invalidates the run.
