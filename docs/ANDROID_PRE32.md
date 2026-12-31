# Experimental Android pre32

Pre32 uses version code 34 and the pre31 application ID. Keep the existing signing key. A fresh checkout with a new debug key cannot upgrade pre31. Before sharing any candidate run `bash tools/android/verify_experimental.sh candidate.apk pre31.apk` against the exact distributed APK.

The release build currently uses Gradle’s **debug signing configuration**. Build on a trusted machine with the original pre31 keystore. A successful release build alone gives no assurance of key continuity. Use the actual published pre31 APK as the comparison file, never a local rebuild. Stop distribution if the original key or APK is unavailable, the verifier fails, or an in-place upgrade fails. Do not uninstall pre31 to bypass a mismatch.

## Workflow ownership

- `.github/workflows/android.yml` runs host checks, cross-compiles both C++ tests for ARM64 API 31, and runs release Java compilation and lint. It does not sign or publish a candidate.
- This branch also has legacy Android checks in `build.yml`, so some runs overlap. Preserve the desktop jobs in `build.yml` when merging desktop CI. Keep Android verification independent in `android.yml`.
- `build-android-recomp.yml` builds the external compiler and bundle on selected recompiler changes or manual dispatch. Its ELF diagnostics are informational. The final APK still requires verification and physical qualification.

## Adaptive thermal limit

Enable the optional thermal limit under Performance. Android reports a thermal status every five seconds. Moderate limits rendering to 40 FPS on displays whose refresh rate is divisible by 40 Hz (such as 80, 120 or 160 Hz), 45 FPS when divisible by 45 Hz (such as 90 or 180 Hz, with 40 Hz precedence if both divide evenly), and 30 FPS otherwise. Severe or higher always limits rendering to 30 FPS. A lower user limit wins. A fixed environment override bypasses the monitor. Each step back up requires a minute of consistent cooler readings. Moderate, Light and None all count toward the first step from 30 FPS on displays with a 40 or 45 FPS balanced tier. Only Light and None count toward release. At 60 Hz recovery goes directly from 30 FPS to the selected limit. Severe heat, missing readings, backwards time, sampling gaps over ten seconds and refresh changes interrupt recovery. Disable the option to return to the selected limit.

## Verification

- Run `bash tools/android/check_host.sh` for the thermal, display refresh, Java installation, mod and Python capture tests. These checks exclude the external native libraries and the bundled compiler.
- Build the full APK using `bash tools/android/build_android.sh` with the documented native dependencies. Verify it before installation.
- On a backed-up test device check an in-place upgrade, load a save, suspend and resume, then repeat the same battle and map route for 30 and 60 minutes with the toggle off and on. Record model, Android build, driver, display refresh, graphics preset, thermal status, frame times, battery drain and peak memory. Stop on a device warning. Verify the cap releases after cooling and never exceeds a lower user setting.
- Keep the experimental label until sustained play and upgrade checks pass on physical devices. Keep pre31 on the unified release page until then.

## Repeatable measurements

With the same scene in the foreground, run the following from the repository root. Use a fresh filename for every capture.

```bash
python3 tools/android/frame_times.py --seconds 600 --device-stats --report baseline-10m.json
```

Choose a new writable report path before each run. The tool reserves it before contacting ADB. Timed reports include `requested_seconds`, host monotonic `elapsed_seconds` and device presentation `frame_span_seconds`. A short host run or frame coverage short by more than the smaller of 0.5 seconds and 5% of the request invalidates the capture. Missed polling slots are skipped.

Repeat with 1800 and 3600 seconds for longer sessions. The report includes minute windows, median, p95 and p99 presentation intervals and average FPS. The 1% low is 1000 divided by the mean of the slowest 1% of intervals in milliseconds. Memory is sampled resident size when readable. Android can hide process counters. Battery drop in percentage points is omitted when the phone reports external power. Use wireless debugging for battery comparisons. A lost presentation history or a sampled focus interruption invalidates the run.
