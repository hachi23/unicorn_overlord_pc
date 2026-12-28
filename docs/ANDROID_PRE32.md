# Experimental Android pre32

Pre32 uses version code 34 and the pre31 application ID. Keep the existing signing key. A fresh checkout with a new debug key cannot upgrade pre31. Before sharing any candidate run `bash tools/android/verify_experimental.sh candidate.apk pre31.apk` against the exact distributed APK.

## Adaptive thermal limit

Enable the optional thermal limit under Performance. Android reports a thermal status every five seconds. Moderate limits rendering to 40 FPS and severe or higher to 30 FPS. A lower user limit wins. A fixed environment override bypasses the monitor. Recovery requires a minute of consistent cooler readings. Missing readings interrupt recovery. Disable the option to return to the selected limit.

## Verification

- Run `bash tools/android/check_host.sh` for the thermal state machine and Java installation and mod tests. CI also compiles the test for ARM64 and checks the launcher with Android lint. These checks exclude the external native libraries and the bundled compiler.
- Build the full APK using `bash tools/android/build_android.sh` with the documented native dependencies. Verify it before installation.
- On a backed-up test device check an in-place upgrade, load a save, suspend and resume, then repeat the same battle and map route for 30 and 60 minutes with the toggle off and on. Record model, Android build, driver, display refresh, graphics preset, thermal status, frame times, battery drain and peak memory. Stop on a device warning. Verify the cap releases after cooling and never exceeds a lower user setting.
- Keep the experimental label until sustained play and upgrade checks pass on physical devices. Keep pre31 on the unified release page until then.
