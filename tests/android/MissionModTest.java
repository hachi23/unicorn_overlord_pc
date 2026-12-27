// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import java.io.*;
import java.nio.file.*;
import java.util.Arrays;
import java.util.zip.*;

public class MissionModTest {
    public static void main(String[] args) throws Exception {
        Path dir = Files.createTempDirectory("mission-mod");
        try {
            Path file = dir.resolve("mission.pchtxt");
            Files.write(file, new byte[]{42});
            if (args.length == 2) {
                String raw = MissionMod.install(file, Files.newInputStream(Paths.get(args[0])));
                assert raw.startsWith("True Overlord");
                String zip = MissionMod.install(file, Files.newInputStream(Paths.get(args[1])));
                assert zip.startsWith("Smart Enemies") && MissionMod.identify(file).equals(zip);
            }
            byte[] original = Files.readAllBytes(file);
            for (String extra : new String[]{"readme", "romfs/Unicorn.CPK", "Other/exefs/main.pchtxt"}) {
                ByteArrayOutputStream data = new ByteArrayOutputStream();
                try (ZipOutputStream zip = new ZipOutputStream(data)) {
                    zip.putNextEntry(new ZipEntry("Mod/exefs/main.pchtxt"));
                    zip.write(extra.equals("readme") ? new byte[131073] : original);
                    zip.putNextEntry(new ZipEntry(extra));
                }
                try {
                    MissionMod.install(file, new ByteArrayInputStream(data.toByteArray()));
                    throw new AssertionError("Unexpected ZIP accepted");
                } catch (IOException expected) {}
                assert Arrays.equals(original, Files.readAllBytes(file));
                assert !Files.exists(dir.resolve("mission.tmp"));
                assert !Files.exists(dir.resolve("mission.zip.tmp"));
            }
        } finally { InstallStore.discard(dir); }
    }
}
