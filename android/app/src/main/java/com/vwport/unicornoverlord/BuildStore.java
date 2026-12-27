// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Arrays;

// Keep compiler output and resumable shards private, keyed by the actual boot image and tools.
final class BuildStore {
    final Path directory;
    final Path library;
    private final Path checksum;
    private final Path started;

    static BuildStore selected(Path base) {
        return new BuildStore(Files.isRegularFile(base.resolve("mission.pchtxt")) ? base.resolve("slots-v1") : base);
    }

    boolean fixedSlots() { return directory.getFileName().toString().equals("slots-v1"); }
    Path base() { return fixedSlots() ? directory.getParent() : directory; }

    BuildStore(Path directory) {
        this.directory = directory;
        library = directory.resolve("libuoaot.so");
        checksum = directory.resolve("complete.sha256");
        started = directory.resolve("building");
    }

    static void replace(Path temp, Path target) throws IOException {
        Files.move(temp, target, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
    }

    static void save(Path file, byte[] bytes) throws IOException {
        Path tmp = file.resolveSibling(file.getFileName() + ".new");
        Files.write(tmp, bytes);
        replace(tmp, file);
    }

    static byte[] digest(Path file) throws IOException {
        try {
            MessageDigest hash = MessageDigest.getInstance("SHA-256");
            try (InputStream in = Files.newInputStream(file)) {
                byte[] buffer = new byte[256 * 1024];
                int n;
                while ((n = in.read(buffer)) != -1) hash.update(buffer, 0, n);
            }
            return hash.digest();
        } catch (NoSuchAlgorithmException e) {
            throw new AssertionError(e);
        }
    }

    boolean resumable() { return Files.exists(started); }

    void begin() throws IOException {
        Files.deleteIfExists(checksum);
        Files.write(started, new byte[0]);
    }

    void complete() throws IOException {
        if (!validElf(library)) throw new IOException("Compiler did not produce an ARM64 shared library. Retry the build.");
        save(checksum, digest(library));
        Files.deleteIfExists(started);
    }

    boolean ready() throws IOException {
        return Files.isRegularFile(checksum) && validElf(library)
                && Arrays.equals(Files.readAllBytes(checksum), digest(library));
    }

    static boolean validElf(Path library) throws IOException {
        if (!Files.isRegularFile(library) || Files.size(library) <= 64) return false;
        byte[] h = new byte[20];
        try (java.io.DataInputStream in = new java.io.DataInputStream(Files.newInputStream(library))) {
            in.readFully(h);
        }
        return h[0] == 127 && h[1] == 'E' && h[2] == 'L' && h[3] == 'F'
                && h[4] == 2 && h[5] == 1 && h[16] == 3 && h[17] == 0
                && (h[18] & 255) == 183 && h[19] == 0;
    }
}
