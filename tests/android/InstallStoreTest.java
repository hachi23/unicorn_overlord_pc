// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import java.nio.file.*;

public class InstallStoreTest {
    public static void main(String[] args) throws Exception {
        Path root = Files.createTempDirectory("installer");
        try {
            InstallStore store = new InstallStore(root);
            Path first = store.begin();
            Files.createDirectories(first);
            Files.write(first.resolve("partial"), new byte[10]);
            new InstallStore(root).recover();
            assert !Files.exists(first.getParent());

            Path old = store.begin();
            Files.createDirectories(old);
            store.commit(old);
            store.finish(old);
            Path other = Files.createDirectories(root.resolve("packages/install-999"));
            Files.createFile(other.resolve(".managed"));
            Path partial = store.begin();
            Files.createDirectories(partial);
            assert store.recover().equals(old);
            assert Files.exists(old) && !Files.exists(partial);

            Path next = store.begin();
            Files.createDirectories(next);
            // Process death immediately after the atomic game_dir switch.
            BuildStore.save(root.resolve("user/game_dir.txt"), next.toString().getBytes("UTF-8"));
            InstallStore restarted = new InstallStore(root);
            assert restarted.recover().equals(next);
            assert Files.exists(old); // verification hasn't run yet
            restarted.finish(next);
            restarted.finish(next);
            assert Files.exists(next) && !Files.exists(old);
            assert Files.exists(other.resolve(".managed"));
            assert Files.exists(next.getParent().resolve(".managed"));

            // A damaged marker must never point cleanup outside packages.
            Path untrusted = restarted.begin();
            Files.createDirectories(untrusted);
            Files.write(untrusted.getParent().resolve(".importing"), "../install-888".getBytes("UTF-8"));
            Path outside = Files.createDirectories(root.resolve("install-888"));
            Files.createFile(outside.resolve(".managed"));
            restarted.commit(untrusted);
            restarted.finish(untrusted);
            assert Files.exists(outside.resolve(".managed"));
            assert Files.exists(next);
            Files.createFile(outside.resolve(".importing"));
            Files.createSymbolicLink(root.resolve("packages/install-777"), outside);
            assert restarted.recover().equals(untrusted);
            assert Files.exists(outside.resolve(".importing"));
        } finally {
            InstallStore.discard(root);
        }
    }
}
