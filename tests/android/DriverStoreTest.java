// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import java.io.*;
import java.nio.file.*;
import java.util.Arrays;

public class DriverStoreTest {
    public static void main(String[] args) throws Exception {
        Path root = Files.createTempDirectory("drivers");
        try {
            byte[] real = Files.readAllBytes(Paths.get(args[1]));
            DriverStore.install(root, Files.newInputStream(Paths.get(args[0])), 16384);
            Path driver = DriverStore.file(root);
            assert Arrays.equals(real, Files.readAllBytes(driver));
            byte[] smallPages = real.clone();
            java.nio.ByteBuffer elf = java.nio.ByteBuffer.wrap(smallPages).order(java.nio.ByteOrder.LITTLE_ENDIAN);
            int ph = (int)elf.getLong(32);
            while (elf.getInt(ph) != 1) ph += 56;
            elf.putLong(ph + 48, 4096);
            try {
                DriverStore.install(root, new ByteArrayInputStream(smallPages), 16384);
                throw new AssertionError("Accepted 4 KiB driver on a 16 KiB phone");
            } catch (IOException expected) {
                assert expected.getMessage().contains("16 KiB");
                assert Arrays.equals(real, Files.readAllBytes(driver));
            }
            byte[] wrong = real.clone();
            wrong[18] = 62;
            for (InputStream bad : new InputStream[]{
                    new ByteArrayInputStream(wrong),
                    new ByteArrayInputStream(real, 0, 4096),
                    new ByteArrayInputStream(new byte[]{80, 75, 3, 4}),
                    new FilterInputStream(new ByteArrayInputStream(real)) {
                        @Override public int read(byte[] b, int off, int len) throws IOException {
                            if (available() < real.length) throw new IOException("transfer interrupted");
                            return super.read(b, off, len);
                        }
                    }}) {
                try {
                    DriverStore.install(root, bad, 4096);
                    throw new AssertionError("Accepted invalid driver");
                } catch (IOException expected) {
                    assert Arrays.equals(real, Files.readAllBytes(driver));
                    assert !Files.exists(driver.resolveSibling("driver.tmp"));
                }
            }
            DriverStore.install(root, new ByteArrayInputStream(real) {
                @Override public int read(byte[] b, int off, int len) {
                    return super.read(b, off, pos < 4 ? 1 : len);
                }
            }, 4096);
            assert Arrays.equals(real, Files.readAllBytes(driver));
        } finally {
            InstallStore.discard(root);
        }
    }
}
