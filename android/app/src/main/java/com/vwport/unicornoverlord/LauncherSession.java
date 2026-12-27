// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import android.content.Context;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.util.Log;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.Base64;

final class LauncherSession {
    enum Screen { HOME, PACKAGES, MISSION_IMPORT, DRIVER_IMPORT, CHECKING, VERIFIED, BUILDING, READY }
    private final Context app;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final InstallStore installs;
    private final Path builds, worker;
    final Path root;
    private native void checkSlots(int game, int patch) throws IOException;
    private native String importPackages(int baseFd, int patchFd, String destination);
    private native String prepare(String game, String output) throws IOException;
    private native void prepareSlots(String path) throws IOException;
    private native void beginBuild(String executable, String game, String output) throws IOException;
    private native int pollBuild() throws IOException;
    private native void pauseBuild();

    // These fields and the observer belong to the main thread, across activity recreation.
    Runnable observer;
    Screen screen = Screen.HOME;
    String message = "";
    int percent = -1;
    Uri base, patch;
    boolean autoPlay, pausing;
    private boolean pauseAvailable;
    private String pendingLoadError;
    private Verified active;
    private Path dataGame;

    private static final class Verified {
        final Path game;
        final String version;
        final BuildStore build;
        final boolean ready;
        Verified(Path game, String version, BuildStore build, boolean ready) {
            this.game = game;
            this.version = version;
            this.build = build;
            this.ready = ready;
        }
    }

    LauncherSession(Context context) {
        app = context.getApplicationContext();
        LogStore.installCrashHandler(app, LogStore.LAUNCHER_LOG, "Launcher");
        LogStore.startLauncherLog(app);
        File external = app.getExternalFilesDir(null);
        root = (external == null ? app.getFilesDir() : external).toPath();
        installs = new InstallStore(root);
        builds = app.getNoBackupFilesDir().toPath().resolve("builds");
        worker = new File(app.getApplicationInfo().nativeLibraryDir, "libuorecomp.so").toPath();
        LogStore.appendLauncher(app, "LauncherSession initialized (root=" + root + ", worker=" + worker + ")");
        if (installs.needsCheck())
            verifySource(null, false);
    }

    boolean busy() { return screen == Screen.MISSION_IMPORT || screen == Screen.DRIVER_IMPORT || screen == Screen.CHECKING || screen == Screen.BUILDING; }
    boolean canPause() { return pauseAvailable && !pausing; }
    boolean hasGame() { return active != null; }
    boolean resumable() { return active != null && active.build.resumable(); }
    String version() { return active == null ? "" : active.version; }
    String[] launchArgs() {
        return new String[]{dataGame.toString(), active.build.base().toString()};
    }

    void show(Screen next, String msg) {
        screen = next;
        percent = -1;
        message = msg;
        if (observer != null) observer.run();
    }

    void current(String msg) {
        show(active == null ? Screen.HOME : active.ready ? Screen.READY : Screen.VERIFIED, msg);
    }

    private void update(String message, int percent) {
        this.message = message;
        this.percent = percent;
        if (observer != null) observer.run();
    }

    private void report(String msg, int percent) { ui.post(() -> update(msg, percent)); }
    private void progress(boolean update, int percent) {
        report(update ? "Applying update" : "Installing base game", percent);
    }
    private void buildProgress(String msg, int percent) {
        ui.post(() -> {
            pauseAvailable = true;
            if (!pausing) update(msg, percent);
        });
    }

    private void failed(Throwable e, Screen retry) {
        Log.e("UnicornLauncher", "Launcher operation failed", e);
        String reason = e.getMessage() != null ? e.getMessage() : e.getClass().getSimpleName();
        LogStore.appendLauncher(app, "ERROR (" + retry + "): " + reason + " [" + e.getClass().getName() + "]");
        ui.post(() -> show(retry, reason));
    }

    void verifySource(Uri folder, boolean packages) {
        if (busy()) return;
        Uri game = base, update = patch;
        if (packages && (game == null || game.equals(update))) {
            show(Screen.PACKAGES, "Select the base game and a different update file.");
            return;
        }
        show(Screen.CHECKING, packages ? "Checking packages…" : "Checking game folder…");
        new Thread(() -> {
            try {
                System.loadLibrary("c++_shared");
                System.loadLibrary("uopkg");
                Verified verified;
                if (packages || folder != null) {
                    verified = install(folder, game, update);
                } else {
                    Path source = installs.recover();
                    if (source.equals(root.resolve("game")) && !Files.isRegularFile(source.resolve("eboot.bin"))) {
                        ui.post(() -> show(Screen.HOME, "Choose a game folder or PKG files."));
                        return;
                    }
                    verified = verify(source);
                }
                try {
                    installs.finish(verified.game);
                } catch (IOException e) {
                    Log.w("UnicornLauncher", "Will retry install cleanup on next launch", e);
                }
                Path selected = new DataMod(verified.game, verified.build.base()).selected();
                ui.post(() -> {
                    dataGame = selected;
                    active = verified;
                    base = patch = null;
                    if (pendingLoadError != null) {
                        String reason = pendingLoadError;
                        pendingLoadError = null;
                        requireRebuild(reason);
                        return;
                    }
                    current(verified.ready ? "Native code verified." : "Game files verified. Ready to compile.");
                });
            } catch (Exception | LinkageError e) {
                failed(e, packages ? Screen.PACKAGES : Screen.HOME);
            }
        }, "game-verification").start();
    }

    private Verified verify(Path game) throws IOException {
        report("Verifying game archives, version and modules…", -1);
        Files.createDirectories(builds);
        Path temp = Files.createTempDirectory(builds, "verify-");
        try {
            String version = prepare(game.toString(), temp.toString());
            Path boot = temp.resolve("boot-linked.bin");
            String key = Base64.getUrlEncoder().withoutPadding().encodeToString(BuildStore.digest(boot));
            if (!Files.isRegularFile(worker)) throw new IOException("Compiler missing from this APK.");
            String compiler = toolIdentity();
            Path dir = Files.createDirectories(builds.resolve(key + "-" + compiler));
            BuildStore.replace(boot, dir.resolve("boot-linked.bin"));
            BuildStore.replace(temp.resolve("content.bin"), dir.resolve("content.bin"));
            BuildStore build = BuildStore.selected(dir);
            return new Verified(game, version, build, build.ready());
        } finally {
            InstallStore.discard(temp);
        }
    }

    private Verified install(Uri folder, Uri game, Uri update) throws IOException {
        Path target = installs.begin();
        boolean committed = false;
        try {
            if (folder != null) {
                new FolderImport(app.getContentResolver(), folder).copy(target, this::report);
            } else {
                try (ParcelFileDescriptor b = app.getContentResolver().openFileDescriptor(game, "r");
                     ParcelFileDescriptor u = update == null ? null : app.getContentResolver().openFileDescriptor(update, "r")) {
                    if (b == null || (update != null && u == null)) throw new IOException("Reselect local PKG files.");
                    int patchFd = u == null ? -1 : u.getFd();
                    checkSlots(b.getFd(), patchFd);
                    if (u != null) checkPackage(u, "Update PKG");
                    checkPackage(b, "Game PKG");
                    report("Indexing verified packages…", -1);
                    String error = importPackages(b.getFd(), patchFd, target.toString());
                    if (error != null) throw new IOException(error);
                }
            }
            Verified verified = verify(target);
            installs.commit(target);
            committed = true;
            return verified;
        } finally {
            if (!committed) InstallStore.discard(target.getParent());
        }
    }

    private void checkPackage(ParcelFileDescriptor file, String slot) throws IOException {
        PackageCheck.check((bytes, length, offset) -> {
            try {
                return android.system.Os.pread(file.getFileDescriptor(), bytes, 0, length, offset);
            } catch (android.system.ErrnoException e) {
                throw new IOException(slot + " read failed. Choose a local file.", e);
            }
        }, file.getStatSize(), slot, false, this::report);
    }

    boolean supportsMissionMods() {
        return active != null && active.build.base().getFileName().toString().startsWith(MissionMod.BUILD);
    }

    private Path missionPath() { return active.build.base().resolve("mission.pchtxt"); }

    String missionName() {
        try { return MissionMod.identify(missionPath()); }
        catch (IOException e) { return "Unreadable"; }
    }

    void changeMission(Uri uri) {
        if (busy() || !supportsMissionMods()) return;
        Screen retry = screen;
        Path path = missionPath();
        show(Screen.MISSION_IMPORT, "Checking mission mod…");
        new Thread(() -> {
            try {
                String message;
                if (uri == null) {
                    Files.deleteIfExists(path);
                    message = "Mission mod disabled.";
                } else {
                    message = MissionMod.install(path, app.getContentResolver().openInputStream(uri)) + " selected.";
                }
                BuildStore next = BuildStore.selected(path.getParent());
                boolean ready = next.ready();
                ui.post(() -> {
                    active = new Verified(active.game, active.version, next, ready);
                    current(message + (ready ? "" : " Build once for this mode."));
                });
            } catch (Exception e) { failed(e, retry); }
        }, "mission-import").start();
    }

    boolean hasStoredPack() {
        return active != null && new DataMod(active.game, active.build.base()).hasStoredPack();
    }

    boolean dataEnabled() { return active != null && !active.game.equals(dataGame); }

    void changeData(Uri uri) {
        if (busy() || active == null) return;
        Screen retry = screen;
        DataMod pack = new DataMod(active.game, active.build.base());
        show(Screen.MISSION_IMPORT, "Checking data mod archives…");
        new Thread(() -> {
            try {
                if (uri == null) pack.disable();
                else pack.install(app.getContentResolver().openInputStream(uri));
                Path selected = pack.selected();
                ui.post(() -> {
                    dataGame = selected;
                    current(dataEnabled() ? "Data mod enabled." : "Data mod disabled.");
                });
            } catch (Exception e) { failed(e, retry); }
        }, "data-import").start();
    }

    void installDriver(Uri uri) {
        if (busy()) return;
        Screen retry = screen;
        show(Screen.DRIVER_IMPORT, "Checking Turnip driver…");
        new Thread(() -> {
            try {
                long pageSize = android.system.Os.sysconf(android.system.OsConstants._SC_PAGESIZE);
                DriverStore.install(app.getFilesDir().toPath(), app.getContentResolver().openInputStream(uri),
                        Math.max(4096L, pageSize));
                LogStore.appendLauncher(app, "Installed custom Turnip driver (pageSize=" + pageSize + ")");
                ui.post(() -> show(retry, "Turnip driver installed."));
            } catch (Exception e) { failed(e, retry); }
        }, "driver-import").start();
    }

    void addDlc(Uri uri) {
        if (busy()) return;
        Screen retry = screen;
        show(Screen.CHECKING, "Checking DLC…");
        new Thread(() -> {
            try {
                Path dir = Files.createDirectories(root.resolve("dlc"));
                Path temp = dir.resolve("pending.tmp");
                try {
                    try (InputStream in = app.getContentResolver().openInputStream(uri)) {
                        if (in == null) throw new IOException("Cannot open DLC.");
                        byte[] header = new byte[120];
                        new java.io.DataInputStream(in).readFully(header);
                        PackageCheck.dlcLabel(header);
                        try (var out = Files.newOutputStream(temp)) {
                            out.write(header);
                            byte[] chunk = new byte[65536];
                            int n;
                            while ((n = in.read(chunk)) != -1) out.write(chunk, 0, n);
                        }
                    }
                    String label;
                    try (var channel = java.nio.channels.FileChannel.open(temp)) {
                        label = PackageCheck.check((bytes, length, offset) ->
                                channel.read(java.nio.ByteBuffer.wrap(bytes, 0, length), offset),
                                channel.size(), "DLC", true, this::report);
                    }
                    BuildStore.replace(temp, dir.resolve(label + ".pkg"));
                    ui.post(() -> show(retry, "Added DLC · " + label));
                } finally { Files.deleteIfExists(temp); }
            } catch (Exception e) { failed(e, retry); }
        }, "dlc-import").start();
    }

    private String toolIdentity() throws IOException {
        java.security.MessageDigest hash;
        try {
            hash = java.security.MessageDigest.getInstance("SHA-256");
        } catch (java.security.NoSuchAlgorithmException e) {
            throw new AssertionError(e);
        }
        hash.update(BuildStore.digest(worker));
        byte[] buf = new byte[65536];
        for (String folder : new String[]{"bundle", "variants"}) {
            String[] names = app.getAssets().list(folder);
            if (names == null || names.length == 0) throw new IOException("Missing compiler assets in " + folder);
            java.util.Arrays.sort(names);
            for (String name : names) {
                String path = folder + "/" + name;
                hash.update(path.getBytes(StandardCharsets.UTF_8));
                try (InputStream in = app.getAssets().open(path)) {
                    int count;
                    while ((count = in.read(buf)) != -1) hash.update(buf, 0, count);
                }
            }
        }
        return Base64.getUrlEncoder().withoutPadding().encodeToString(hash.digest());
    }

    private void copyTools(Path dir) throws IOException {
        if (!Files.isExecutable(worker)) throw new IOException("ARM64 compiler missing from this APK.");
        for (String folder : new String[]{"bundle", "variants"}) {
            Files.createDirectories(dir.resolve(folder));
            String[] names = app.getAssets().list(folder);
            if (names == null || names.length == 0) throw new IOException("Missing compiler assets in " + folder);
            for (String name : names) {
                String path = folder + "/" + name;
                try (InputStream in = app.getAssets().open(path)) {
                    Files.copy(in, dir.resolve(path), StandardCopyOption.REPLACE_EXISTING);
                }
            }
        }
    }

    void loadError(String error) {
        autoPlay = false;
        if (screen == Screen.CHECKING) pendingLoadError = error;
        else if (active != null) requireRebuild(error);
    }

    private void requireRebuild(String error) {
        active = new Verified(active.game, active.version, active.build, false);
        current("Could not load native code. Rebuild it here. " + error);
    }

    void build() {
        if (screen != Screen.VERIFIED) return;
        Verified v = active;
        pausing = pauseAvailable = false;
        show(Screen.BUILDING, "Preparing the ARM64 compiler…");
        new Thread(() -> {
            try {
                BuildStore store = v.build;
                if (store.fixedSlots()) {
                    Files.createDirectories(store.directory);
                    Path boot = store.directory.resolve("boot-linked.bin");
                    Files.copy(store.base().resolve("boot-linked.bin"), boot,
                            java.nio.file.StandardCopyOption.REPLACE_EXISTING);
                    prepareSlots(boot.toString());
                }
                copyTools(store.directory);
                store.begin();
                beginBuild(worker.toString(), v.game.toString(), store.directory.toString());
                int result;
                while ((result = pollBuild()) == 0) android.os.SystemClock.sleep(300);
                if (result < 0) {
                    ui.post(() -> current("Build paused. Completed parts are saved."));
                    return;
                }
                report("Checking compiled code…", -1);
                store.complete();
                ui.post(() -> {
                    active = new Verified(v.game, v.version, store, true);
                    autoPlay = true;
                    current("Build complete. Ready to play.");
                });
            } catch (Exception | LinkageError e) {
                failed(e, Screen.VERIFIED);
            }
        }, "arm64-build").start();
    }

    void pause() {
        if (screen != Screen.BUILDING || !canPause()) return;
        pausing = true;
        pauseBuild();
        update("Pausing build…", percent);
    }
}
