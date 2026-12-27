// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import android.app.ActivityManager;
import android.content.ContentResolver;
import android.content.ContentUris;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;
import android.os.Environment;
import android.os.ParcelFileDescriptor;
import android.provider.MediaStore;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.text.SimpleDateFormat;
import java.util.Arrays;
import java.util.Date;
import java.util.Locale;

/**
 * Stores Unicorn Overlord Android logs in the public Downloads/UnicornOverlord/
 * folder via MediaStore.Downloads (requires zero runtime storage permissions on
 * Android 10–16, including scoped-storage devices).
 */
final class LogStore {
    private static final String TAG = "UnicornLog";
    static final String SUBDIR = "UnicornOverlord";
    static final String GAME_LOG = "last_run.txt";
    static final String LAUNCHER_LOG = "launcher.txt";
    static final String PUBLIC_DISPLAY_PATH = "Downloads/" + SUBDIR + "/";

    private static final Object LOCK = new Object();
    private static volatile Uri lastGameLogUri;
    private static volatile Uri lastLauncherLogUri;

    static String relativePath() {
        return Environment.DIRECTORY_DOWNLOADS + "/" + SUBDIR;
    }

    static String publicDirectoryPath() {
        File dl = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS);
        return new File(dl, SUBDIR).getAbsolutePath();
    }

    private static String timestamp() {
        return new SimpleDateFormat("yyyy-MM-dd HH:mm:ss.SSS Z", Locale.US).format(new Date());
    }

    private static String formatVulkanVersion(int ver) {
        if (ver <= 0) return "unknown";
        int major = (ver >> 22) & 0x3ff;
        int minor = (ver >> 12) & 0x3ff;
        int patch = ver & 0xfff;
        return major + "." + minor + "." + patch + " (0x" + Integer.toHexString(ver) + ")";
    }

    private static String driverSummary(Context context) {
        Path p = DriverStore.file(context.getFilesDir().toPath());
        File f = p.toFile();
        if (!f.isFile()) return "system (no custom Turnip installed)";
        long len = f.length();
        String hash = "?";
        try {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            try (InputStream in = Files.newInputStream(p)) {
                byte[] buf = new byte[65536];
                int n;
                while ((n = in.read(buf)) > 0) md.update(buf, 0, n);
            }
            byte[] d = md.digest();
            StringBuilder sb = new StringBuilder();
            for (int i = 0; i < 6 && i < d.length; ++i) sb.append(String.format(Locale.US, "%02x", d[i] & 0xff));
            hash = sb.toString();
        } catch (Exception ignored) {}
        return "custom Turnip (" + len + " bytes, sha256:" + hash + "...)";
    }

    static String buildDeviceHeader(Context context, String role, String gameDir, String preparedDir) {
        StringBuilder sb = new StringBuilder(1024);
        String verName = "?";
        long verCode = 0;
        try {
            PackageInfo pi = context.getPackageManager().getPackageInfo(context.getPackageName(), 0);
            verName = pi.versionName != null ? pi.versionName : "?";
            verCode = pi.getLongVersionCode();
        } catch (Exception ignored) {}

        long pageSize = 4096;
        try {
            pageSize = Os.sysconf(OsConstants._SC_PAGESIZE);
        } catch (Throwable ignored) {}

        String socInfo = Build.HARDWARE + " / " + Build.BOARD;
        if (Build.VERSION.SDK_INT >= 31) {
            socInfo = Build.SOC_MANUFACTURER + " " + Build.SOC_MODEL + " (" + Build.BOARD + " / " + Build.HARDWARE + ")";
        }

        String memInfo = "unknown";
        try {
            ActivityManager am = (ActivityManager) context.getSystemService(Context.ACTIVITY_SERVICE);
            if (am != null) {
                ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
                am.getMemoryInfo(mi);
                memInfo = String.format(Locale.US, "total=%d MiB, avail=%d MiB, lowMem=%s, threshold=%d MiB",
                        mi.totalMem >> 20, mi.availMem >> 20, mi.lowMemory, mi.threshold >> 20);
            }
        } catch (Exception ignored) {}

        int vkVersion = 0, vkLevel = -1;
        try {
            FeatureInfo[] features = context.getPackageManager().getSystemAvailableFeatures();
            if (features != null) {
                for (FeatureInfo fi : features) {
                    if (PackageManager.FEATURE_VULKAN_HARDWARE_VERSION.equals(fi.name)) vkVersion = fi.version;
                    else if (PackageManager.FEATURE_VULKAN_HARDWARE_LEVEL.equals(fi.name)) vkLevel = fi.version;
                }
            }
        } catch (Exception ignored) {}

        sb.append("================================================================\n");
        sb.append("Unicorn Overlord Android Log (").append(role).append(")\n");
        sb.append("Timestamp : ").append(timestamp()).append('\n');
        sb.append("App       : ").append(verName).append(" (versionCode=").append(verCode)
          .append(", pid=").append(android.os.Process.myPid()).append(")\n");
        sb.append("Device    : ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL)
          .append(" (device=").append(Build.DEVICE).append(", product=").append(Build.PRODUCT).append(")\n");
        sb.append("SoC       : ").append(socInfo).append('\n');
        sb.append("Android   : ").append(Build.VERSION.RELEASE).append(" (API ").append(Build.VERSION.SDK_INT)
          .append(", security=").append(Build.VERSION.SECURITY_PATCH).append(")\n");
        sb.append("ABIs      : ").append(Arrays.toString(Build.SUPPORTED_ABIS))
          .append(" | PageSize=").append(pageSize).append(" bytes (").append(pageSize / 1024).append(" KiB)\n");
        sb.append("Memory    : ").append(memInfo).append('\n');
        sb.append("SysVulkan : level=").append(vkLevel).append(", version=").append(formatVulkanVersion(vkVersion)).append('\n');
        sb.append("Driver    : ").append(driverSummary(context)).append('\n');
        sb.append("LogFolder : ").append(PUBLIC_DISPLAY_PATH).append('\n');
        if (gameDir != null && !gameDir.isEmpty()) sb.append("GameDir   : ").append(gameDir).append('\n');
        if (preparedDir != null && !preparedDir.isEmpty()) sb.append("BuildDir  : ").append(preparedDir).append('\n');
        sb.append("================================================================\n");
        return sb.toString();
    }

    private static Uri findOwnedDownload(ContentResolver resolver, String fileName) {
        String[] projection = {MediaStore.MediaColumns._ID, MediaStore.MediaColumns.RELATIVE_PATH};
        String selection = MediaStore.MediaColumns.DISPLAY_NAME + "=? AND "
                + MediaStore.MediaColumns.RELATIVE_PATH + " LIKE ?";
        String[] args = {fileName, Environment.DIRECTORY_DOWNLOADS + "/" + SUBDIR + "%"};
        try (Cursor c = resolver.query(MediaStore.Downloads.EXTERNAL_CONTENT_URI,
                projection, selection, args, MediaStore.MediaColumns.DATE_MODIFIED + " DESC")) {
            if (c != null && c.moveToFirst()) {
                long id = c.getLong(0);
                return ContentUris.withAppendedId(MediaStore.Downloads.EXTERNAL_CONTENT_URI, id);
            }
        } catch (Exception e) {
            Log.w(TAG, "MediaStore query failed for " + fileName, e);
        }
        return null;
    }

    private static Uri insertDownload(ContentResolver resolver, String fileName) {
        ContentValues cv = new ContentValues();
        cv.put(MediaStore.MediaColumns.DISPLAY_NAME, fileName);
        cv.put(MediaStore.MediaColumns.MIME_TYPE, "text/plain");
        cv.put(MediaStore.MediaColumns.RELATIVE_PATH, relativePath());
        try {
            return resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, cv);
        } catch (Exception e) {
            Log.w(TAG, "MediaStore insert failed for " + fileName, e);
            return null;
        }
    }

    private static ParcelFileDescriptor openMediaStoreFd(Context context, String fileName, boolean truncate) {
        ContentResolver resolver = context.getContentResolver();
        String mode = truncate ? "wt" : "wa";
        Uri uri = findOwnedDownload(resolver, fileName);
        if (uri != null) {
            try {
                ParcelFileDescriptor pfd = resolver.openFileDescriptor(uri, mode);
                if (pfd != null) {
                    rememberUri(fileName, uri);
                    return pfd;
                }
            } catch (Exception ignored) {
                // Likely owned by an older install with a different UID; fall through to insert.
            }
        }
        Uri fresh = insertDownload(resolver, fileName);
        if (fresh != null) {
            try {
                ParcelFileDescriptor pfd = resolver.openFileDescriptor(fresh, truncate ? "wt" : "wa");
                if (pfd != null) {
                    rememberUri(fileName, fresh);
                    return pfd;
                }
            } catch (Exception e) {
                Log.w(TAG, "Failed opening inserted MediaStore file " + fresh, e);
            }
        }
        return null;
    }

    private static void rememberUri(String fileName, Uri uri) {
        if (GAME_LOG.equals(fileName)) lastGameLogUri = uri;
        else if (LAUNCHER_LOG.equals(fileName)) lastLauncherLogUri = uri;
    }

    private static File fallbackFile(Context context, String fileName) {
        File ext = context.getExternalFilesDir(Environment.DIRECTORY_DOWNLOADS);
        File dir = new File(ext != null ? ext : context.getFilesDir(), SUBDIR);
        dir.mkdirs();
        return new File(dir, fileName);
    }

    /**
     * Opens Downloads/UnicornOverlord/last_run.log, writes the full device header,
     * and returns a detached POSIX fd for native stdout/stderr + crash mirroring.
     */
    static int openGameLogFd(Context context, String gameDir, String preparedDir) {
        String header = buildDeviceHeader(context, "Game", gameDir, preparedDir);
        byte[] bytes = header.getBytes(StandardCharsets.UTF_8);
        synchronized (LOCK) {
            ParcelFileDescriptor pfd = openMediaStoreFd(context, GAME_LOG, true);
            if (pfd != null) {
                try {
                    FileOutputStream fos = new FileOutputStream(pfd.getFileDescriptor());
                    fos.write(bytes);
                    fos.flush();
                    return pfd.detachFd();
                } catch (Exception e) {
                    Log.w(TAG, "Failed writing header to MediaStore game log", e);
                    try { pfd.close(); } catch (IOException ignored) {}
                }
            }
            // Fallback to app-external Downloads folder if MediaStore is unavailable.
            try {
                File f = fallbackFile(context, GAME_LOG);
                try (FileOutputStream fos = new FileOutputStream(f, false)) {
                    fos.write(bytes);
                    fos.flush();
                }
                ParcelFileDescriptor fb = ParcelFileDescriptor.open(f,
                        ParcelFileDescriptor.MODE_WRITE_ONLY | ParcelFileDescriptor.MODE_APPEND);
                return fb.detachFd();
            } catch (Exception e) {
                Log.e(TAG, "Failed opening fallback game log", e);
                return -1;
            }
        }
    }

    static void startLauncherLog(Context context) {
        writeText(context, LAUNCHER_LOG, buildDeviceHeader(context, "Launcher", null, null), true);
    }

    static void appendLauncher(Context context, String line) {
        appendLine(context, LAUNCHER_LOG, line);
    }

    static void appendGame(Context context, String line) {
        appendLine(context, GAME_LOG, line);
    }

    private static void appendLine(Context context, String fileName, String line) {
        String entry = "[" + timestamp() + "] " + line + "\n";
        writeText(context, fileName, entry, false);
    }

    private static void writeText(Context context, String fileName, String text, boolean truncate) {
        byte[] data = text.getBytes(StandardCharsets.UTF_8);
        synchronized (LOCK) {
            ParcelFileDescriptor pfd = openMediaStoreFd(context, fileName, truncate);
            if (pfd != null) {
                try (ParcelFileDescriptor owned = pfd;
                     OutputStream out = new FileOutputStream(owned.getFileDescriptor())) {
                    out.write(data);
                    out.flush();
                    return;
                } catch (Exception e) {
                    Log.w(TAG, "Write to MediaStore log failed: " + fileName, e);
                }
            }
            try {
                File f = fallbackFile(context, fileName);
                try (FileOutputStream out = new FileOutputStream(f, !truncate)) {
                    out.write(data);
                    out.flush();
                }
            } catch (Exception e) {
                Log.w(TAG, "Fallback log write failed: " + fileName, e);
            }
        }
    }

    static void installCrashHandler(Context context, String fileName, String role) {
        final Context app = context.getApplicationContext();
        final Thread.UncaughtExceptionHandler previous = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler((thread, throwable) -> {
            try {
                StringWriter sw = new StringWriter();
                PrintWriter pw = new PrintWriter(sw);
                pw.println("\n=== UNCAUGHT JAVA EXCEPTION (" + role + " / thread=" + thread.getName() + ") ===");
                throwable.printStackTrace(pw);
                pw.flush();
                appendLine(app, fileName, sw.toString());
            } catch (Throwable ignored) {}
            if (previous != null) previous.uncaughtException(thread, throwable);
        });
    }

    static Uri getLogUri(Context context, String fileName) {
        Uri cached = GAME_LOG.equals(fileName) ? lastGameLogUri : lastLauncherLogUri;
        if (cached != null) return cached;
        Uri found = findOwnedDownload(context.getContentResolver(), fileName);
        if (found != null) rememberUri(fileName, found);
        return found;
    }

    static String readTail(Context context, String fileName, int maxBytes) {
        Uri uri = getLogUri(context, fileName);
        if (uri != null) {
            try (InputStream in = context.getContentResolver().openInputStream(uri)) {
                if (in != null) return readStreamTail(in, maxBytes);
            } catch (Exception ignored) {}
        }
        File fb = fallbackFile(context, fileName);
        if (fb.isFile()) {
            try (InputStream in = Files.newInputStream(fb.toPath())) {
                return readStreamTail(in, maxBytes);
            } catch (Exception ignored) {}
        }
        return "";
    }

    private static String readStreamTail(InputStream in, int maxBytes) throws IOException {
        if (maxBytes <= 0) return "";
        byte[] ring = new byte[maxBytes];
        byte[] chunk = new byte[8192];
        int pos = 0;
        long total = 0;
        int n;
        while ((n = in.read(chunk)) > 0) {
            int off = 0;
            while (off < n) {
                int take = Math.min(n - off, maxBytes - pos);
                System.arraycopy(chunk, off, ring, pos, take);
                pos = (pos + take) % maxBytes;
                off += take;
            }
            total += n;
        }
        if (total <= maxBytes) {
            return new String(ring, 0, (int) total, StandardCharsets.UTF_8);
        }
        byte[] ordered = new byte[maxBytes];
        int tail = maxBytes - pos;
        System.arraycopy(ring, pos, ordered, 0, tail);
        System.arraycopy(ring, 0, ordered, tail, pos);
        int start = 0;
        while (start < ordered.length && (ordered[start] & 0xc0) == 0x80) start++;
        return "... (truncated, full file in " + PUBLIC_DISPLAY_PATH + ")\n"
                + new String(ordered, start, ordered.length - start, StandardCharsets.UTF_8);
    }

    static Intent createShareIntent(Context context, String fileName) {
        Uri uri = getLogUri(context, fileName);
        Intent intent = new Intent(Intent.ACTION_SEND);
        intent.setType("text/plain");
        intent.putExtra(Intent.EXTRA_SUBJECT, "Unicorn Overlord Android Log (" + fileName + ")");
        if (uri != null) {
            intent.putExtra(Intent.EXTRA_STREAM, uri);
            intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } else {
            String text = readTail(context, fileName, 128 * 1024);
            if (text.isEmpty()) text = buildDeviceHeader(context, "Diagnostic", null, null) + "\n(No log file yet)\n";
            intent.putExtra(Intent.EXTRA_TEXT, text);
        }
        return Intent.createChooser(intent, "Share " + fileName);
    }
}
