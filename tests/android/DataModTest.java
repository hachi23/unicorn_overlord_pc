// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import java.io.*;
import java.nio.file.*;
import java.util.Arrays;

public class DataModTest {
    public static void main(String[] args) throws Exception {
        Path root = Files.createTempDirectory("data-mod");
        try {
            Path game = Files.createDirectory(root.resolve("game"));
            Path boot = Files.createFile(game.resolve("eboot.bin"));
            Path build = Files.createDirectory(root.resolve("build"));
            DataMod pack = new DataMod(game, build);
            assert pack.selected().equals(game);
            Path archive = game.resolve("UnicornPatch.CPK");
            byte[] vanilla = "CPK 0123456789ab".getBytes("US-ASCII");
            Files.write(archive, vanilla);
            ByteArrayOutputStream bytes = new ByteArrayOutputStream();
            try (DataOutputStream out = new DataOutputStream(bytes)) {
                out.writeBytes("UOM1");
                out.writeByte(1);
                out.writeByte(0);
                out.writeLong(17);
                out.writeLong(0);
                out.writeInt(16);
                out.writeLong(-1);
                out.writeInt(1);
                out.writeByte(42);
                byte[] changed = Arrays.copyOf(vanilla, 17);
                changed[16] = 42;
                out.write(java.security.MessageDigest.getInstance("SHA-256").digest(changed));
            }
            byte[] input = bytes.toByteArray();
            pack.install(new ByteArrayInputStream(input));
            Path first = pack.selected();
            assert Files.isSameFile(first.resolve("eboot.bin"), boot);
            assert Files.size(first.resolve(archive.getFileName())) == 17;
            for (int offset : new int[]{0,4,5,13,14,22,input.length-1}) {
                byte[] bad = input.clone();
                bad[offset] ^= 64;
                try {
                    pack.install(new ByteArrayInputStream(bad));
                    throw new AssertionError("Accepted invalid pack at " + offset);
                } catch (IOException expected) {}
                assert pack.selected().equals(first);
            }
            pack.install(new ByteArrayInputStream(input));
            assert !Files.exists(first);
            Path marker = build.resolve("data-mods/active");
            Files.write(marker, new byte[]{7});
            assert pack.selected().equals(game);
            assert pack.hasStoredPack();
            Files.write(marker, new byte[0]);
            assert pack.selected().equals(game);
            pack.disable();
            assert !pack.hasStoredPack();
            pack.install(new ByteArrayInputStream(input));
            DataMod other = new DataMod(Files.createDirectory(root.resolve("replacement")), build);
            assert other.selected().equals(root.resolve("replacement")) && other.hasStoredPack();
            other.disable();
            assert !pack.hasStoredPack();
            assert pack.selected().equals(game);
            assert Files.exists(boot) && Arrays.equals(vanilla, Files.readAllBytes(archive));
            assert !BuildStore.selected(build).fixedSlots();
            Files.createFile(build.resolve("mission.pchtxt"));
            assert BuildStore.selected(build).fixedSlots();
            assert BuildStore.selected(build).base().equals(build);
            if (args.length == 2) {
                DataMod real = new DataMod(Paths.get(args[0]).toAbsolutePath(), build);
                real.install(Files.newInputStream(Paths.get(args[1])));
                System.out.println("Validated merged archives at " + real.selected());
                real.disable();
            }
        } finally { InstallStore.discard(root); }
    }
}
