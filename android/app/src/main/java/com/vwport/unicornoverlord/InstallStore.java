// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.Comparator;
import java.util.stream.Stream;

final class InstallStore {
    private final Path packages, config, fallback;

    InstallStore(Path root) {
        packages = root.resolve("packages");
        config = root.resolve("user/game_dir.txt");
        fallback = root.resolve("game");
    }

    boolean needsCheck() {
        return Files.isRegularFile(config) || Files.isRegularFile(fallback.resolve("eboot.bin"))
                || Files.isDirectory(packages);
    }

    private Path selected() throws IOException {
        if (!Files.isRegularFile(config)) return fallback;
        String name = new String(Files.readAllBytes(config), StandardCharsets.UTF_8).trim();
        if (name.isEmpty()) throw new IOException("Empty game path. Choose the game again.");
        return Paths.get(name).normalize();
    }

    // game_dir.txt is the commit point. Never sweep unreferenced managed games.
    Path recover() throws IOException {
        Path active = selected();
        if (Files.isDirectory(packages, LinkOption.NOFOLLOW_LINKS)) {
            try (DirectoryStream<Path> dirs = Files.newDirectoryStream(packages, "install-*")) {
                for (Path dir : dirs) {
                    if (!active.startsWith(dir) && marked(dir, ".importing")) retire(dir, ".importing");
                }
            }
        }
        return active;
    }

    private boolean marked(Path dir, String marker) {
        return dir != null && packages.equals(dir.getParent())
                && dir.getFileName().toString().matches("install-[0-9]+")
                && !Files.isSymbolicLink(dir)
                && Files.isRegularFile(dir.resolve(marker), LinkOption.NOFOLLOW_LINKS);
    }

    Path begin() throws IOException {
        Path old = recover();
        Files.createDirectories(packages);
        if (Files.isSymbolicLink(packages)) throw new IOException("Invalid package directory.");
        String previous = old.endsWith("CUSA36381") && marked(old.getParent(), ".managed")
                ? old.getParent().getFileName().toString() : "";
        Path stage = Files.createTempDirectory(packages, "install-");
        try {
            Files.write(stage.resolve(".importing"), previous.getBytes(StandardCharsets.UTF_8));
            return stage.resolve("CUSA36381");
        } catch (IOException e) {
            discard(stage);
            throw e;
        }
    }

    void commit(Path game) throws IOException {
        Files.createDirectories(config.getParent());
        BuildStore.save(config, game.toString().getBytes(StandardCharsets.UTF_8));
    }

    // Only retire the previous install after the selected game passes verification.
    void finish(Path game) throws IOException {
        Path stage = game.getParent();
        if (!game.endsWith("CUSA36381") || Files.isSymbolicLink(packages)
                || !marked(stage, ".importing") || !game.equals(selected())) return;
        Path marker = stage.resolve(".importing");
        String name = new String(Files.readAllBytes(marker), StandardCharsets.UTF_8);
        if (name.matches("install-[0-9]+")) {
            Path old = packages.resolve(name);
            if (!old.equals(stage) && marked(old, ".managed")) retire(old, ".managed");
        }
        BuildStore.replace(marker, stage.resolve(".managed"));
    }

    // Keep ownership evidence until every payload file has been removed.
    private static void retire(Path dir, String marker) throws IOException {
        Path tag = dir.resolve(marker);
        try (DirectoryStream<Path> children = Files.newDirectoryStream(dir)) {
            for (Path child : children) {
                if (!child.equals(tag)) {
                    discard(child);
                    if (!Files.notExists(child, LinkOption.NOFOLLOW_LINKS))
                        throw new IOException("Unable to clean up interrupted install.");
                }
            }
        }
        Files.delete(tag);
        Files.delete(dir);
    }

    static void discard(Path dir) {
        try (Stream<Path> files = Files.walk(dir)) {
            files.sorted(Comparator.reverseOrder()).forEach(path -> {
                try { Files.deleteIfExists(path); } catch (IOException ignored) {}
            });
        } catch (IOException ignored) {}
    }
}
