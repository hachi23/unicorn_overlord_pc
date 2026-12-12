# Android package import

Select the merged game folder containing eboot.bin to copy it into app storage. Alternatively, select the CUSA36381 base game and its separate 01.04 update, or just the standalone HK 1.05 game. The picker needs seekable local files. Each install starts from the original packages. The previous install stays active until the replacement finishes. Saves remain in the shared user directory.

The Android build script uses CMake, Git and GNU patch to build the pinned [Android PKG Extractor](https://github.com/not-so-vishal/pkg-extractor-android) sources and package their notices. The reader patch bounds extraction, normalizes archive names, checks output writes and reports byte progress. The I/O patch reads Android document descriptors directly.

For a Linux host check, use a C++23 compiler and zlib development headers.

```sh
cmake -S gpu/pkg -B out/pkg-host -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build out/pkg-host -j4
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
