// SPDX-License-Identifier: GPL-2.0-or-later
// Host JNI smoke test, outside Android source sets. Use an empty output directory.
// Arguments: output, merged game, HK 1.05, unpatched game, optional inherited PKG fds 7 and 8.
package com.vwport.unicornoverlord;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;

public class LauncherSession {
    private native String prepare(String source, String output) throws IOException;
    private native void checkSlots(int game, int update) throws IOException;
    private native String importPackages(int game, int update, String dest);
    private native void beginBuild(String exe, String source, String output) throws IOException;
    private native int pollBuild() throws IOException;
    private native void pauseBuild();
    private boolean progressSeen;
    void progress(boolean update, int percent) {
        if (percent % 20 == 0) System.out.println((update ? "Patch " : "Game ") + percent);
    }
    void buildProgress(String status, int percent) {
        if (status.contains("compile")) progressSeen = true;
    }
    private void check(String folder, Path dir, String expected) throws Exception {
        String found = prepare(folder, dir.toString());
        if (!expected.equals(found)) throw new AssertionError(found);
        System.out.println("Verified " + found);
    }
    public static void main(String[] args) throws Exception {
        System.loadLibrary("uopkg");
        LauncherSession s = new LauncherSession();
        Path out = Files.createDirectory(Path.of(args[0]));
        s.check(args[1], out, "01.04");
        byte[] hash = BuildStore.digest(out.resolve("boot-linked.bin"));
        s.check(args[2], out, "HK 1.05");
        try {
            s.prepare(args[3], out.toString());
            throw new AssertionError("Accepted unpatched base");
        } catch (IOException expected) {
            System.out.println("Rejected base: " + expected.getMessage());
        }
        if (args.length > 4) {
            Path dest = out.resolve("CUSA36381");
            s.checkSlots(7, 8);
            try {
                s.checkSlots(8, 7);
                throw new AssertionError("Accepted reversed slots");
            } catch (IOException expected) {}
            String error = s.importPackages(7, 8, dest.toString());
            if (error != null) throw new AssertionError(error);
            s.check(dest.toString(), out, "01.04");
            if (!java.util.Arrays.equals(hash, BuildStore.digest(out.resolve("boot-linked.bin"))))
                throw new AssertionError("Different boot images");
        }
        Path script = out.resolve("worker");
        Files.writeString(script, "#!/bin/sh\n" +
                "echo 'BBR-PROGRESS compile 1 64'\n" +
                "if [ ! -f \"$0.saved\" ]; then touch \"$0.saved\"; exec sleep 5; fi\n" +
                "echo 'BBR-DONE 0'\nsleep .1\ntouch \"$0.finished\"\n");
        if (!script.toFile().setExecutable(true)) throw new AssertionError();
        BuildStore store = new BuildStore(out);
        store.begin();
        s.beginBuild(script.toString(), args[1], out.toString());
        for (int i=0;i<100 && !s.progressSeen;++i) { Thread.sleep(10); s.pollBuild(); }
        if (!s.progressSeen) throw new AssertionError("No compiler progress");
        s.pauseBuild();
        int code;
        do { Thread.sleep(10); code = s.pollBuild(); } while (code == 0);
        if (code != -1 || !store.resumable() || store.ready()) throw new AssertionError("Pause failed");
        s.beginBuild(script.toString(), args[1], out.toString());
        do { Thread.sleep(10); code = s.pollBuild(); } while (code == 0);
        if (code != 100 || !Files.exists(out.resolve("worker.finished"))) throw new AssertionError("Early success");
        byte[] elf = new byte[128];
        elf[0]=127; elf[1]='E'; elf[2]='L'; elf[3]='F'; elf[4]=2; elf[5]=1; elf[16]=3; elf[18]=(byte)183;
        Files.write(store.library, elf);
        store.complete();
        if (!store.ready() || store.resumable()) throw new AssertionError("Completion failed");
        elf[100]=1;
        Files.write(store.library, elf);
        if (store.ready()) throw new AssertionError("Accepted corrupt output");
        System.out.println("Worker pause, resume, exit and checksum OK");
    }
}
