// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import java.io.*;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

final class DriverStore {
    private static final int LIMIT = 128 << 20;

    static Path file(Path files) {
        return files.resolve("drivers/libvulkan_freedreno.so");
    }

    // Own the provider stream. Close it successfully before publishing any bytes.
    static void install(Path files, InputStream source, long pageSize) throws IOException {
        if (source == null) throw new IOException("Cannot open selected driver.");
        Path target = file(files);
        Path temp = target.resolveSibling("driver.tmp");
        try {
            try (DataInputStream in = new DataInputStream(new BufferedInputStream(source))) {
                Files.createDirectories(target.getParent());
                in.mark(4);
                int magic = in.readInt();
                in.reset();
                try (OutputStream out = Files.newOutputStream(temp)) {
                    if (magic == 0x504b0304) extract(in, out);
                    else if (magic == 0x7f454c46) copy(in, out, LIMIT);
                    else throw new IOException("Choose a Turnip ZIP or ARM64 .so file.");
                }
            }
            if (!BuildStore.validElf(temp) || !completeSegments(temp, pageSize))
                throw new IOException("Invalid or incomplete ARM64 driver.");
            BuildStore.replace(temp, target);
        } catch (EOFException e) {
            throw new IOException("Incomplete driver file.", e);
        } finally {
            Files.deleteIfExists(temp);
        }
    }

    private static void extract(InputStream in, OutputStream out) throws IOException {
        try (ZipInputStream zip = new ZipInputStream(in)) {
            int remaining = LIMIT;
            ZipEntry entry;
            while ((entry = zip.getNextEntry()) != null) {
                String path = entry.getName().toLowerCase(Locale.ROOT);
                String name = path.substring(path.lastIndexOf('/') + 1);
                boolean driver = name.endsWith(".so") && (name.startsWith("vulkan.")
                        || name.startsWith("libvulkan") || name.contains("freedreno") || name.contains("turnip"));
                remaining = copy(zip, driver ? out : null, remaining);
                if (driver) return;
            }
        }
        throw new IOException("No Turnip library found in ZIP.");
    }

    private static int copy(InputStream in, OutputStream out, int remaining) throws IOException {
        byte[] buffer = new byte[65536];
        for (int n; (n = in.read(buffer)) != -1;) {
            remaining -= n;
            if (remaining < 0) throw new IOException("Driver exceeds 128 MiB unpacked.");
            if (out != null) out.write(buffer, 0, n);
        }
        return remaining;
    }

    private static boolean completeSegments(Path path, long pageSize) throws IOException {
        try (RandomAccessFile f = new RandomAccessFile(path.toFile(), "r")) {
            ByteBuffer h = ByteBuffer.allocate(64).order(ByteOrder.LITTLE_ENDIAN);
            f.readFully(h.array());
            long table = h.getLong(32);
            int count = h.getShort(56) & 65535;
            if (table < 64 || h.getShort(54) != 56 || table > f.length() - count * 56L) return false;
            f.seek(table);
            boolean executable = false, dynamic = false;
            for (int i = 0; i < count; i++) {
                f.readFully(h.array(), 0, 56);
                long offset = h.getLong(8), size = h.getLong(32);
                if (offset < 0 || size < 0 || offset > f.length() - size) return false;
                if (h.getInt(0) == 1) {
                    long address = h.getLong(16), memory = h.getLong(40), alignment = h.getLong(48);
                    if (memory < size || address < 0 || address > Long.MAX_VALUE - memory) return false;
                    if (alignment < pageSize || (address - offset) % pageSize != 0)
                        throw new IOException("Driver incompatible with " + (pageSize / 1024) +
                                " KiB pages. Choose a compatible Turnip build.");
                    if (size > 0 && (h.getInt(4) & 1) != 0) executable = true;
                }
                if (h.getInt(0) == 2 && size > 0) dynamic = true;
            }
            return executable && dynamic;
        }
    }
}
