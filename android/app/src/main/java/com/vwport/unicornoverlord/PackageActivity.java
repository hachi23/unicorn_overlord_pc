// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import android.app.Activity;
import android.content.Intent;
import android.database.Cursor;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.util.Log;
import android.view.Gravity;
import android.view.View;
import android.view.WindowManager;
import android.widget.*;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

import static com.vwport.unicornoverlord.LauncherSession.Screen.*;

public final class PackageActivity extends Activity {
    private static final String TAG = "UnicornLauncher";
    private static final int GAME = 1, UPDATE = 2, FOLDER = 3, DRIVER = 4, DLC = 5;
    private static final int GOLD = 0xffffd68c, TEXT = 0xffedf2fb, MUTED = 0xffb7c5da;
    private static LauncherSession session;
    private LinearLayout layout;
    private TextView status;
    private ProgressBar bar;
    private Button pause;
    private LauncherSession.Screen rendered;
    private boolean foreground;
    private final Runnable refresh = this::render;

    private int dp(int value) { return Math.round(value * getResources().getDisplayMetrics().density); }

    private TextView text(String message, int size, int color) {
        TextView t = new TextView(this);
        t.setTextColor(color);
        t.setTextSize(size);
        t.setText(message);
        t.setPadding(0, dp(3), 0, dp(5));
        layout.addView(t);
        return t;
    }

    private LinearLayout row() {
        LinearLayout line = new LinearLayout(this);
        line.setGravity(Gravity.CENTER_VERTICAL);
        layout.addView(line);
        return line;
    }

    private Button button(LinearLayout row, String label, boolean primary, View.OnClickListener onClick) {
        Button b = new Button(this);
        b.setAllCaps(false);
        b.setText(label);
        b.setTextSize(15);
        b.setTypeface(Typeface.DEFAULT_BOLD);
        b.setTextColor(primary ? 0xff142033 : TEXT);
        b.setOnClickListener(onClick);
        b.setPadding(dp(12), dp(9), dp(12), dp(9));
        b.setMinHeight(dp(50));
        GradientDrawable bg = new GradientDrawable();
        bg.setCornerRadius(dp(10));
        bg.setColor(primary ? GOLD : 0xff20314b);
        b.setBackground(new android.graphics.drawable.RippleDrawable(
                android.content.res.ColorStateList.valueOf(0x553278ab), bg, null));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, -2, 1);
        lp.setMargins(0, dp(5), dp(8), dp(5));
        row.addView(b, lp);
        return b;
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(0xff0d1729);
        scroll.setFillViewport(true);
        layout = new LinearLayout(this);
        layout.setGravity(Gravity.CENTER_VERTICAL);
        layout.setOrientation(LinearLayout.VERTICAL);
        layout.setPadding(dp(32), dp(14), dp(24), dp(14));
        scroll.addView(layout);
        setContentView(scroll);
        if (session == null) session = new LauncherSession(this);
        String error = getIntent().getStringExtra("loadError");
        if (error != null) {
            getIntent().removeExtra("loadError");
            session.loadError(error);
        }
        session.observer = refresh;
        render();
    }

    @Override protected void onResume() {
        super.onResume();
        foreground = true;
        render();
    }

    @Override protected void onPause() {
        foreground = false;
        super.onPause();
    }

    @Override protected void onDestroy() {
        if (session.observer == refresh) session.observer = null;
        super.onDestroy();
    }

    private void play() {
        if (session.screen != READY || isFinishing()) return;
        session.autoPlay = false;
        startActivity(new Intent(this, UnicornActivity.class).putExtra("paths", session.launchArgs()));
        finish();
    }

    private void render() {
        if (session.autoPlay && foreground && session.screen == READY) { play(); return; }
        if (rendered != session.screen) {
            rendered = session.screen;
            layout.removeAllViews();
            pause = null;
            String step;
            switch (rendered) {
                case VERIFIED: case BUILDING: step = "03   /   BUILD"; break;
                case CHECKING: step = "02   /   VERIFY"; break;
                case READY: step = "04   /   PLAY"; break;
                default: step = "01   /   SOURCE";
            }
            text("CUSA36381      •      " + step, 12, GOLD).setLetterSpacing(0.09f);
            text("Unicorn Overlord", 28, TEXT).setTypeface(Typeface.SERIF, Typeface.BOLD);
            status = text("", 15, MUTED);
            bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
            bar.setProgressTintList(android.content.res.ColorStateList.valueOf(GOLD));
            layout.addView(bar);
            switch (rendered) {
                case HOME:
                    text("Choose a folder with the update already applied, or install from local PKG files.", 15, TEXT);
                    LinearLayout sources = row();
                    button(sources, "Updated game folder", false, v -> pick(FOLDER));
                    button(sources, "Separate PKG files", false, v -> session.show(PACKAGES, ""));
                    text("Folder import copies the game into app storage. Select the folder containing eboot.bin.", 13, MUTED);
                    if (session.hasGame()) button(row(), "Back to verified game", true, v -> session.current(""));
                    break;
                case PACKAGES:
                    text("Base + 01.04 update (including English V1 or V2), or HK 1.05 alone. Both files are checked before installation.", 15, TEXT);
                    LinearLayout files = row();
                    button(files, "Game PKG\n" + label(session.base), false, v -> pick(GAME));
                    button(files, "Update PKG\n" + label(session.patch), false, v -> pick(UPDATE));
                    LinearLayout actions = row();
                    button(actions, "Back", false, v -> session.show(HOME, ""));
                    if (session.patch != null) button(actions, "Clear update", false, v -> {
                        session.patch = null;
                        redraw();
                    });
                    Button install = button(actions, "Verify & install", true, v -> session.verifySource(null, true));
                    install.setEnabled(session.base != null);
                    install.setAlpha(install.isEnabled() ? 1f : 0.45f);
                    break;
                case VERIFIED: case READY:
                    text("Verified   •   CUSA36381   /   " + session.version(), 16, GOLD);
                    if (rendered == VERIFIED) {
                        text("Build once on this phone. Completed parts are saved if you pause. The game starts when the build finishes.", 15, TEXT);
                        button(row(), session.resumable() ? "Resume build on this phone" : "Build ARM64 code on this phone",
                                true, v -> session.build());
                    } else {
                        button(row(), "Play", true, v -> play());
                    }
                    LinearLayout options = row();
                    button(options, "Change game source", false, v -> session.show(HOME, ""));
                    button(options, "Add DLC PKG", false, v -> pick(DLC));
                    button(options, "GPU driver", false, v -> driverOptions());
                    break;
                case BUILDING:
                    pause = button(row(), "Pause build", false, v -> session.pause());
                    break;
                case CHECKING:
                    text("Keep the app open. The build option appears when verification finishes.", 14, TEXT);
                    break;
            }
        }
        status.setText(session.message + (session.percent >= 0 ? "   " + session.percent + "%" : ""));
        status.setVisibility(session.message.isEmpty() ? View.GONE : View.VISIBLE);
        bar.setVisibility(session.busy() ? View.VISIBLE : View.GONE);
        bar.setIndeterminate(session.percent < 0);
        if (session.percent >= 0) bar.setProgress(session.percent);
        if (pause != null) pause.setEnabled(session.canPause());
        if (session.busy()) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    }

    private void redraw() {
        rendered = null;
        session.show(PACKAGES, "");
    }

    private String label(Uri uri) {
        if (uri == null) return "Choose file";
        try (Cursor c = getContentResolver().query(uri, new String[]{OpenableColumns.DISPLAY_NAME},
                null, null, null)) {
            if (c != null && c.moveToFirst()) return c.getString(0);
        } catch (RuntimeException ignored) {}
        return "Selected";
    }

    private void pick(int slot) {
        Intent intent = slot == FOLDER ? new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE)
                : new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*");
        startActivityForResult(intent.putExtra(Intent.EXTRA_LOCAL_ONLY, true), slot);
    }

    @Override protected void onActivityResult(int slot, int result, Intent data) {
        super.onActivityResult(slot, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null || session.busy()) return;
        Uri uri = data.getData();
        if (slot == FOLDER) session.verifySource(uri, false);
        else if (slot == DLC) session.addDlc(uri);
        else if (slot == DRIVER) installTurnipFromUri(uri);
        else {
            if (slot == GAME) session.base = uri;
            if (slot == UPDATE) session.patch = uri;
            redraw();
        }
    }

    @Override public void onBackPressed() {
        if (session.busy()) return;
        if (session.screen == PACKAGES) session.show(HOME, "");
        else if (session.screen == HOME && session.hasGame()) session.current("");
        else super.onBackPressed();
    }

    private void driverOptions() {
        File custom = session.root.resolve("drivers/libvulkan_freedreno.so").toFile();
        new android.app.AlertDialog.Builder(this)
                .setTitle(custom.isFile() ? "Custom Turnip installed" : "System Adreno driver")
                .setItems(new String[]{"Import Turnip (.zip or .so)", "Use system driver"}, (dialog, choice) -> {
                    if (choice == 0) pick(DRIVER);
                    else if (custom.exists() && !custom.delete())
                        Toast.makeText(this, "Unable to remove custom driver.", Toast.LENGTH_LONG).show();
                }).show();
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

            Toast.makeText(this, "Turnip driver installed.", Toast.LENGTH_LONG).show();
        } catch (Exception e) {
            Log.e(TAG, "Failed to install Turnip driver", e);
            Toast.makeText(this, "Turnip install failed: " + e.getMessage(), Toast.LENGTH_LONG).show();
        }
    }
}
