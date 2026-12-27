// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import java.io.*;
import java.nio.file.*;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Arrays;

// UOM1 is written by scripts/android_mod_pack.py. Only these data archives can be replaced.
final class DataMod {
    private static final String[] ARCHIVES = {"UnicornPatch.CPK", "Unicorn.CPK", "Unicorn_CN.CPK",
            "Unicorn_TW.CPK", "Unicorn_US.CPK", "Unicorn_FR.CPK", "Unicorn_ES.CPK",
            "Unicorn_DE.CPK", "Unicorn_IT.CPK", "Unicorn_KO.CPK"};
    private final Path game, root, selection;

    DataMod(Path game, Path build) {
        this.game = game;
        root = build.resolve("data-mods");
        selection = root.resolve("active");
    }

    private int slot() throws IOException {
        if (!Files.isRegularFile(selection) || Files.size(selection) != 1) return -1;
        byte[] value = Files.readAllBytes(selection);
        if (value.length != 1 || (value[0] != 0 && value[0] != 1))
            return -1;
        return value[0];
    }

    private Path folder(int id) { return root.resolve("pack-" + id); }

    Path selected() throws IOException {
        int id = slot();
        if (id < 0) return game;
        Path overlay = folder(id);
        Path boot = overlay.resolve("eboot.bin");
        return Files.isSymbolicLink(boot) && Files.readSymbolicLink(boot).equals(game.resolve("eboot.bin"))
                ? overlay : game;
    }

    boolean hasStoredPack() {
        return Files.exists(selection) || Files.exists(folder(0)) || Files.exists(folder(1));
    }

    void disable() throws IOException {
        Files.deleteIfExists(selection);
        for (int i=0; i<2; i++) InstallStore.discard(folder(i));
    }

    void install(InputStream stream) throws IOException {
        if (stream == null) throw new IOException("Cannot open data pack.");
        try (DataInputStream in = new DataInputStream(new BufferedInputStream(stream))) {
            if (in.readInt() != 0x554f4d31) throw new IOException("Select a data pack exported by the PC mod loader.");
            int count = in.readUnsignedByte();
            if (count < 1 || count > ARCHIVES.length) throw new IOException("Invalid archive count.");
            int old = slot(), next = old == 0 ? 1 : 0;
            Path stage = folder(next);
            Files.createDirectories(root);
            InstallStore.discard(stage);
            Files.createDirectory(stage);
            boolean committed = false;
            try {
                byte[] buffer = new byte[256 * 1024];
                long remaining = 12L << 30;
                for (int i=0; i<count; i++) {
                    int index = in.readUnsignedByte();
                    long length = in.readLong();
                    if (index >= ARCHIVES.length || length < 16 || length > remaining)
                        throw new IOException("Invalid archive header.");
                    remaining -= length;
                    restore(in, buffer, stage, ARCHIVES[index], length);
                }
                if (in.read() != -1) throw new IOException("Unexpected data after last archive.");
                try (DirectoryStream<Path> entries = Files.newDirectoryStream(game)) {
                    for (Path file : entries) {
                        Path link = stage.resolve(file.getFileName());
                        if (!Files.exists(link)) Files.createSymbolicLink(link, file);
                    }
                }
                BuildStore.save(selection, new byte[]{(byte)next});
                committed = true;
            } finally {
                if (!committed) InstallStore.discard(stage);
            }
            InstallStore.discard(folder(1 - next));
        } catch (EOFException e) {
            throw new IOException("Incomplete pack or mismatched game files.", e);
        }
    }

    private void restore(DataInputStream in, byte[] buffer, Path stage, String name, long length) throws IOException {
        Path base = game.resolve(name);
        MessageDigest digest;
        try { digest = MessageDigest.getInstance("SHA-256"); }
        catch (NoSuchAlgorithmException e) { throw new AssertionError(e); }
        Path target = stage.resolve(name);
        try (RandomAccessFile original = Files.isRegularFile(base) ? new RandomAccessFile(base.toFile(), "r") : null;
             OutputStream out = new BufferedOutputStream(Files.newOutputStream(target, StandardOpenOption.CREATE_NEW))) {
            while (length > 0) {
                long offset = in.readLong();
                int size = in.readInt();
                if (size <= 0 || size > 1048576 || size > length || offset < -1)
                    throw new IOException("Invalid data pack record.");
                if (offset >= 0) {
                    if (original == null || offset > original.length() - size)
                        throw new IOException("Missing or incompatible " + name);
                    original.seek(offset);
                }
                length -= size;
                while (size > 0) {
                    int n = Math.min(buffer.length, size);
                    if (offset == -1) in.readFully(buffer, 0, n);
                    else original.readFully(buffer, 0, n);
                    digest.update(buffer, 0, n);
                    out.write(buffer, 0, n);
                    size -= n;
                }
            }
        }
        byte[] expected = new byte[32];
        in.readFully(expected);
        try (DataInputStream header = new DataInputStream(Files.newInputStream(target))) {
            if (header.readInt() != 0x43504b20 || !Arrays.equals(expected, digest.digest()))
                throw new IOException("Check the data pack and base game for " + name);
        }
    }
}
