// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import java.io.BufferedInputStream;
import java.io.IOException;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;

final class MissionMod {
    // SHA-256 of the verified base + 01.04 linked game image, encoded by LauncherSession.
    static final String BUILD = "gMAXsqqtAtWb8TipA8_43R7WrdUg_rSWF-DSzF6Vgjs-";

    static String identify(Path file) throws IOException {
        if (!Files.isRegularFile(file)) return "Off";
        if (Files.size(file) > 128 * 1024) return "Unsupported";
        StringBuilder digest = new StringBuilder();
        for (byte b : BuildStore.digest(file)) digest.append(String.format(java.util.Locale.ROOT, "%02x", b & 255));
        switch (digest.toString()) {
            case "facf4630d4241af77aa94ee16c7ecaabac71d5cd6ea53e16c91cb7ac5293ad8f":
                return "True Overlord 1.1.2";
            case "b919683b453cfa989874f20897489e561a4594633c1729164123b4531c7237a9":
                return "Smart Enemies 2 (261103)";
            default: return "Unsupported";
        }
    }

    private static void copy(InputStream input, Path target, int limit) throws IOException {
        try (OutputStream out = Files.newOutputStream(target)) {
            byte[] bytes = new byte[8192];
            for (int n; (n = input.read(bytes)) != -1;) {
                limit -= n;
                if (limit < 0) throw new IOException("Extract and select exefs/main.pchtxt.");
                out.write(bytes, 0, n);
            }
        }
    }

    private static void extract(Path archive, Path output) throws IOException {
        try (ZipFile zip = new ZipFile(archive.toFile())) {
            ZipEntry patch = null;
            var entries = zip.entries();
            while (entries.hasMoreElements()) {
                ZipEntry entry = entries.nextElement();
                if (entry.isDirectory()) continue;
                String name = "/" + entry.getName().replace('\\', '/').toLowerCase(java.util.Locale.ROOT);
                if (name.endsWith("/exefs/main.pchtxt") && patch == null) patch = entry;
                else if (name.contains("/exefs/") || name.contains("/romfs/") || name.contains("/cheats/"))
                    throw new IOException("Mixed ZIP. Select one mission patch and import data separately.");
            }
            if (patch == null) throw new IOException("Missing exefs/main.pchtxt in ZIP.");
            try (InputStream input = zip.getInputStream(patch)) { copy(input, output, 128 * 1024); }
        }
    }

    static String install(Path target, InputStream stream) throws IOException {
        if (stream == null) throw new IOException("Cannot open mission mod.");
        Path tmp = target.resolveSibling("mission.tmp");
        Path archive = target.resolveSibling("mission.zip.tmp");
        try {
            try (BufferedInputStream in = new BufferedInputStream(stream)) {
                in.mark(4);
                boolean zip = in.read() == 'P' && in.read() == 'K';
                in.reset();
                if (zip) {
                    copy(in, archive, 8 * 1024 * 1024);
                    extract(archive, tmp);
                } else copy(in, tmp, 128 * 1024);
            }
            String name = identify(tmp);
            if (name.equals("Unsupported")) throw new IOException("Select the original main.pchtxt from True Overlord 1.1.2 or Smart Enemies 2 (261103).");
            BuildStore.replace(tmp, target);
            return name;
        } finally {
            Files.deleteIfExists(tmp);
            Files.deleteIfExists(archive);
        }
    }
}
