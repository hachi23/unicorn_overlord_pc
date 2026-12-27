# Android package import

Select the merged game folder containing eboot.bin to copy it into app storage. Alternatively, select the CUSA36381 base game and its separate 01.04 update, or just the standalone HK 1.05 game. The picker needs seekable local files. Each install starts from the original packages. The previous install stays active until the replacement finishes. Saves remain in the shared user directory.

The Android build script uses CMake, Git and GNU patch to build the pinned [Android PKG Extractor](https://github.com/not-so-vishal/pkg-extractor-android) sources and package their notices. The reader patch bounds extraction, normalizes archive names, checks output writes and reports byte progress. The I/O patch reads Android document descriptors directly.

The host and Android builds use the same pinned zlib inflater. Block reads use explicit 64-bit offsets. If decompression fails, the launcher reports the package and byte offset and checks SHA-256 for the known base and V2 update sizes. This diagnostic never blocks other supported releases.

For a Linux host check, use a C++23 compiler.

```sh
cmake -S gpu/pkg -B out/pkg-host -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build out/pkg-host -j4
c++ -std=c++23 tests/android/block_reader.cpp -o out/pkg-host/block-test && out/pkg-host/block-test
UO_PKG_CLI=out/pkg-host/uopkg python3 tests/test_pkg_import.py
```

For an integration test, run `out/pkg-host/uopkg NEW_DIRECTORY GAME.pkg [UPDATE.pkg]` with a fresh destination. The host CLI leaves the output for inspection, including partial files on error. The Android installer removes unsuccessful staging directories.

Both routes check the CPK headers, prepare the boot image and modules, and verify the supported title and version before replacing the selected path. Build on the phone once. The launcher resumes completed shards for matching inputs and checks the output checksum before offering Play. Game saves remain separate. A pre5 installation can reuse its game files but needs one build in the new private build directory.

## Linux launcher smoke test

Use a JDK, a new destination directory and local test fixtures. The mock compiler exercises pause, worker exit and checksum handling. Supply the final optional argument and two file descriptors to additionally compare the real PKG pair with the merged folder. The test writes extracted files to the destination.

```sh
cmake -S gpu/pkg -B out/pkg-jni -G Ninja -DUO_HOST_JNI=ON -DCMAKE_BUILD_TYPE=Release
cmake --build out/pkg-jni -j4
javac -d out/pkg-jni android/app/src/main/java/com/vwport/unicornoverlord/BuildStore.java tests/android/LauncherSession.java
java -Djava.library.path=out/pkg-jni -cp out/pkg-jni com.vwport.unicornoverlord.LauncherSession \
    NEW_DIRECTORY MERGED_FOLDER HK_FOLDER UNPATCHED_FOLDER compare 7<BASE.pkg 8<UPDATE.pkg
```

## Package preflight

**Verify & install** checks the game and patch metadata, then reads the update before the base. The launcher matches the header digest against the PC collection and checks the full SHA-256 of each recognized file before native extraction. The collection covers the 1.01 base, both English 01.04 updates, standalone HK 1.05 and the emblem DLC. Other compatible packages receive header and readability checks plus an image checksum when present. Archive contents and the boot image are checked in staging before activation.

Use **Add DLC PKG** on the build or play screen for each owned CUSA36381 add-on. The launcher stores checked files in the app's dlc directory and passes their labels to the runtime on the next launch.

Run the Java checks against local fixtures, including simulated damage to V2 and the emblem package.

```sh
javac -d out/pkg-host android/app/src/main/java/com/vwport/unicornoverlord/PackageCheck.java tests/android/PackageCheckTest.java
java -cp out/pkg-host com.vwport.unicornoverlord.PackageCheckTest /path/to/fixtures/*.pkg
```

## Restart and driver tests

A new install stays in a marked staging directory while verification runs. The atomic replacement of `user/game_dir.txt` selects the new game. After an interruption, launch again to discard partial copies or finish retiring the previous managed install after re-verification. A partial transfer requires reselecting the source.

Run these host tests with a Turnip ZIP and its corresponding uncompressed library. They use temporary directories and leave the input files untouched.

```bash
java_src=android/app/src/main/java/com/vwport/unicornoverlord
javac -d out/pkg-host "$java_src"/{BuildStore,InstallStore,DriverStore}.java tests/android/{InstallStoreTest,DriverStoreTest}.java
java -ea -cp out/pkg-host com.vwport.unicornoverlord.InstallStoreTest
java -ea -cp out/pkg-host com.vwport.unicornoverlord.DriverStoreTest /path/to/turnip.zip /path/to/vulkan.ad07xx.so
```
