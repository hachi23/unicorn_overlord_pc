#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
for suite in thermal_limit display_refresh; do
    "${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror "tests/test_$suite.cpp" -o "$tmp/$suite"
    "$tmp/$suite"
done
src=android/app/src/main/java/com/vwport/unicornoverlord
javac -d "$tmp" "$src"/{BuildStore,DataMod,InstallStore,MissionMod}.java tests/android/{DataMod,InstallStore,MissionMod}Test.java
for suite in DataMod InstallStore MissionMod; do
    java -ea -cp "$tmp" "com.vwport.unicornoverlord.${suite}Test"
done
python3 -m unittest discover -s tests -p test_android_frame_times.py
