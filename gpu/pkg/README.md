# Android package import

Select the CUSA36381 base game and its separate 01.04 update, or just the standalone HK 1.05 game. The picker needs seekable local files. Each install starts from the original packages. The previous install stays active until the replacement finishes. Saves remain in the shared user directory.

The Android build script uses CMake, Git and GNU patch to build the pinned [Android PKG Extractor](https://github.com/not-so-vishal/pkg-extractor-android) sources and package their notices. The reader patch bounds extraction, normalizes archive names, checks output writes and reports byte progress. The I/O patch reads Android document descriptors directly.

For a Linux host check, use a C++23 compiler and zlib development headers.

```sh
cmake -S gpu/pkg -B out/pkg-host -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build out/pkg-host -j4
UO_PKG_CLI=out/pkg-host/uopkg python3 tests/test_pkg_import.py
```

For an integration test, run `out/pkg-host/uopkg NEW_DIRECTORY GAME.pkg [UPDATE.pkg]` with a fresh destination. The host CLI leaves the output for inspection, including partial files on error. The Android installer removes unsuccessful staging directories.
