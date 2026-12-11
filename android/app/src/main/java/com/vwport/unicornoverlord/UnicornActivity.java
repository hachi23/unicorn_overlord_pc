// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import android.app.Activity;
import android.content.Intent;
import android.content.res.AssetManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.DocumentsContract;
import android.provider.Settings;
import android.util.Log;
import android.view.View;
import android.view.WindowManager;
import android.widget.Toast;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import org.libsdl.app.SDLActivity;

public class UnicornActivity extends SDLActivity {
    private static final String TAG = "UnicornOverlord";
    private static final int REQ_PICK_TURNIP = 4101;
    private static final int REQ_PICK_GAME_FOLDER = 4102;
    private static volatile UnicornActivity sInstance;

    @Override
    protected String[] getLibraries() {
        return new String[] {
            "c++_shared",
            "main"
        };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        sInstance = this;
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        applyImmersiveMode();
        extractBuilderAssetsAsync();
    }

    // Copies APK assets/variants/ and assets/bundle/ into external/internal storage so
    // libuorecomp.so can read them as regular filesystem paths.
    private void extractBuilderAssetsAsync() {
        new Thread(() -> {
            File base = getExternalFilesDir(null);
            if (base == null) base = getFilesDir();
            copyAssetDir(getAssets(), "variants", new File(base, "variants"));
            copyAssetDir(getAssets(), "bundle", new File(base, "bundle"));
        }, "vw-assets").start();
    }

    private static void copyAssetDir(AssetManager am, String assetPath, File destDir) {
        try {
            String[] entries = am.list(assetPath);
            if (entries == null || entries.length == 0) return;
            if (!destDir.exists()) destDir.mkdirs();
            for (String name : entries) {
                File out = new File(destDir, name);
                if (out.exists() && out.length() > 0) continue;
                try (InputStream in = am.open(assetPath + "/" + name);
                     FileOutputStream fos = new FileOutputStream(out)) {
                    byte[] buf = new byte[16384];
                    int r;
                    while ((r = in.read(buf)) > 0) fos.write(buf, 0, r);
                } catch (Exception ignored) {
                }
            }
        } catch (Exception e) {
            Log.w(TAG, "Asset copy skipped for " + assetPath + ": " + e.getMessage());
        }
    }

    @Override
    protected void onDestroy() {
        if (sInstance == this) {
            sInstance = null;
        }
        super.onDestroy();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            applyImmersiveMode();
        }
    }

    private void applyImmersiveMode() {
        View decor = getWindow().getDecorView();
        decor.setSystemUiVisibility(
            View.SYSTEM_UI_FLAG_LAYOUT_STABLE
            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
            | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
            | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
            | View.SYSTEM_UI_FLAG_FULLSCREEN
            | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
        );
    }

    // Called from native code (src/android_bridge.cpp) to let the user pick their PS4 dump folder.
    public static void launchGameFolderPicker() {
        final UnicornActivity act = sInstance;
        if (act == null) return;
        act.runOnUiThread(() -> {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R && !Environment.isExternalStorageManager()) {
                Toast.makeText(act, "Grant 'All files access' so the game can read your PS4 dump folder directly.", Toast.LENGTH_LONG).show();
                try {
                    Intent perm = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                            Uri.parse("package:" + act.getPackageName()));
                    act.startActivity(perm);
                    return;
                } catch (Exception e) {
                    Log.w(TAG, "All-files-access settings intent failed; falling back to SAF picker", e);
                }
            }
            Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
            intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
            try {
                act.startActivityForResult(intent, REQ_PICK_GAME_FOLDER);
            } catch (Exception e) {
                Log.e(TAG, "Failed to launch game folder picker", e);
                Toast.makeText(act, "Could not open folder picker: " + e.getMessage(), Toast.LENGTH_LONG).show();
            }
        });
    }

    // Called from native code (src/android_bridge.cpp) to let the user pick a Mesa Turnip .zip or .so.
    public static void launchTurnipPicker() {
        final UnicornActivity act = sInstance;
        if (act == null) return;
        act.runOnUiThread(() -> {
            Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            intent.addCategory(Intent.CATEGORY_OPENABLE);
            intent.setType("*/*");
            intent.putExtra(Intent.EXTRA_MIME_TYPES, new String[] {
                "application/zip",
                "application/octet-stream",
                "*/*"
            });
            try {
                act.startActivityForResult(intent, REQ_PICK_TURNIP);
            } catch (Exception e) {
                Log.e(TAG, "Failed to launch Turnip picker", e);
                Toast.makeText(act, "Could not open file picker: " + e.getMessage(), Toast.LENGTH_LONG).show();
            }
        });
    }

    // Called from native code to obtain ApplicationInfo.nativeLibraryDir for libadrenotools hooks.
    public static String getNativeLibDirPath() {
        final UnicornActivity act = sInstance;
        if (act == null || act.getApplicationInfo() == null) return "";
        String dir = act.getApplicationInfo().nativeLibraryDir;
        return dir != null ? dir : "";
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        if (requestCode == REQ_PICK_TURNIP && resultCode == Activity.RESULT_OK && data != null && data.getData() != null) {
            installTurnipFromUri(data.getData());
            return;
        }
        if (requestCode == REQ_PICK_GAME_FOLDER && resultCode == Activity.RESULT_OK && data != null && data.getData() != null) {
            saveGameFolderFromTreeUri(data.getData());
            return;
        }
        super.onActivityResult(requestCode, resultCode, data);
    }

    private void saveGameFolderFromTreeUri(Uri treeUri) {
        try {
            getContentResolver().takePersistableUriPermission(treeUri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (Exception ignored) {
        }
        String resolved = resolveTreeUriToPath(treeUri);
        if (resolved == null || resolved.isEmpty()) {
            Toast.makeText(this, "Could not resolve folder path. Pick a folder on internal storage or SD card.", Toast.LENGTH_LONG).show();
            return;
        }
        File base = getExternalFilesDir(null);
        if (base == null) base = getFilesDir();
        File userDir = new File(base, "user");
        if (!userDir.exists()) userDir.mkdirs();
        File cfg = new File(userDir, "game_dir.txt");
        try (FileOutputStream fos = new FileOutputStream(cfg)) {
            fos.write(resolved.getBytes(StandardCharsets.UTF_8));
        } catch (Exception e) {
            Log.e(TAG, "Failed to save game_dir.txt", e);
            Toast.makeText(this, "Failed to save game folder: " + e.getMessage(), Toast.LENGTH_LONG).show();
            return;
        }
        Log.i(TAG, "Saved game folder: " + resolved);
        Toast.makeText(this, "Game folder set to:\n" + resolved + "\nRestart app to launch.", Toast.LENGTH_LONG).show();
    }

    private static String resolveTreeUriToPath(Uri treeUri) {
        String docId = DocumentsContract.getTreeDocumentId(treeUri);
        if (docId == null) return null;
        int colon = docId.indexOf(':');
        if (colon < 0) return null;
        String vol = docId.substring(0, colon);
        String rel = docId.substring(colon + 1);
        if ("primary".equalsIgnoreCase(vol)) {
            String root = Environment.getExternalStorageDirectory().getAbsolutePath();
            return rel.isEmpty() ? root : (root + "/" + rel);
        }
        return rel.isEmpty() ? ("/storage/" + vol) : ("/storage/" + vol + "/" + rel);
    }

    private void installTurnipFromUri(Uri uri) {
        File base = getExternalFilesDir(null);
        if (base == null) base = getFilesDir();
        File driversDir = new File(base, "drivers");
        if (!driversDir.exists()) driversDir.mkdirs();
        File dest = new File(driversDir, "libvulkan_freedreno.so");

        try (InputStream raw = getContentResolver().openInputStream(uri)) {
            if (raw == null) throw new IllegalStateException("Unable to open selected file");
            byte[] header = new byte[4];
            int n = raw.read(header);
            if (n < 4) throw new IllegalStateException("Selected file is empty");

            boolean isZip = (header[0] == 'P' && header[1] == 'K' && header[2] == 3 && header[3] == 4);
            boolean isElf = (header[0] == 0x7f && header[1] == 'E' && header[2] == 'L' && header[3] == 'F');

            if (isZip) {
                boolean extracted = false;
                try (InputStream zipStream = getContentResolver().openInputStream(uri);
                     ZipInputStream zis = new ZipInputStream(zipStream)) {
                    ZipEntry entry;
                    while ((entry = zis.getNextEntry()) != null) {
                        String name = entry.getName();
                        if (!entry.isDirectory() && name.endsWith(".so") &&
                            (name.contains("vulkan") || name.contains("freedreno") || name.contains("turnip"))) {
                            try (FileOutputStream fos = new FileOutputStream(dest)) {
                                byte[] buf = new byte[16384];
                                int r;
                                while ((r = zis.read(buf)) > 0) fos.write(buf, 0, r);
                            }
                            extracted = true;
                            Log.i(TAG, "Installed Turnip driver from ZIP entry: " + name + " -> " + dest);
                            break;
                        }
                    }
                }
                if (!extracted) {
                    throw new IllegalStateException("No Turnip libvulkan*.so found inside ZIP");
                }
            } else if (isElf) {
                try (FileOutputStream fos = new FileOutputStream(dest)) {
                    fos.write(header, 0, n);
                    byte[] buf = new byte[16384];
                    int r;
                    while ((r = raw.read(buf)) > 0) fos.write(buf, 0, r);
                }
                Log.i(TAG, "Installed raw Turnip driver -> " + dest);
            } else {
                throw new IllegalStateException("File must be a Mesa Turnip .zip or ELF .so");
            }

            Toast.makeText(this, "Turnip driver installed! Restart app to activate.", Toast.LENGTH_LONG).show();
        } catch (Exception e) {
            Log.e(TAG, "Failed to install Turnip driver", e);
            Toast.makeText(this, "Turnip install failed: " + e.getMessage(), Toast.LENGTH_LONG).show();
        }
    }
}
