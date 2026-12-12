// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import android.app.Activity;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import android.view.View;
import android.view.WindowManager;
import android.widget.*;
import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.Comparator;
import java.util.stream.Stream;

public final class PackageActivity extends Activity {
    private static final int GAME = 1, UPDATE = 2;
    private Uri game, update;
    private Button gameButton, updateButton, clearButton, installButton, playButton;
    private TextView status;
    private ProgressBar bar;
    private boolean busy;

    private native String importPackages(int gameFd, int patchFd, String destination);

    private Button button(LinearLayout row, String text, View.OnClickListener action) {
        Button b = new Button(this);
        b.setAllCaps(false);
        b.setMaxLines(2);
        b.setText(text);
        b.setOnClickListener(action);
        row.addView(b, new LinearLayout.LayoutParams(0, -2, 1));
        return b;
    }

    private LinearLayout row(LinearLayout parent) {
        LinearLayout line = new LinearLayout(this);
        parent.addView(line);
        return line;
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(0xff101827);
        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        int pad = (int)(16 * getResources().getDisplayMetrics().density);
        layout.setPadding(pad * 2, pad, pad * 2, pad);
        scroll.addView(layout);
        TextView title = new TextView(this);
        title.setText("Unicorn Overlord   /   CUSA36381");
        title.setTextSize(24);
        title.setTextColor(0xffffd58b);
        layout.addView(title);
        status = new TextView(this);
        status.setTextSize(16);
        status.setText("Choose the base and 01.04 update separately. For HK 1.05, choose only the base. Use local files.");
        status.setPadding(0, pad, 0, pad);
        layout.addView(status);
        LinearLayout files = row(layout);
        gameButton = button(files, "", v -> pick(GAME));
        updateButton = button(files, "", v -> pick(UPDATE));
        clearButton = button(row(layout), "Remove update selection", v -> { update = null; refresh(); });
        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setVisibility(View.GONE);
        layout.addView(bar);
        LinearLayout actions = row(layout);
        installButton = button(actions, "Install PKGs", v -> startInstall());
        playButton = button(actions, "Play / Folder setup", v -> {
            startActivity(new Intent(this, UnicornActivity.class));
            finish();
        });
        if (state != null) {
            game = state.getParcelable("game");
            update = state.getParcelable("update");
        }
        refresh();
        setContentView(scroll);
    }

    @Override protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        state.putParcelable("game", game);
        state.putParcelable("update", update);
    }

    private String label(Uri uri) {
        if (uri == null) return "Choose file";
        try (Cursor c = getContentResolver().query(uri, new String[]{OpenableColumns.DISPLAY_NAME},
                null, null, null)) {
            if (c != null && c.moveToFirst()) return c.getString(0);
        } catch (RuntimeException ignored) {}
        return uri.getLastPathSegment();
    }

    private void refresh() {
        gameButton.setText("Game PKG\n" + label(game));
        updateButton.setText("Update PKG\n" + label(update));
        clearButton.setVisibility(update == null ? View.GONE : View.VISIBLE);
        for (Button b : new Button[]{gameButton, updateButton, clearButton, playButton}) b.setEnabled(!busy);
        installButton.setEnabled(!busy && game != null);
        bar.setVisibility(busy ? View.VISIBLE : View.GONE);
    }

    private void pick(int slot) {
        startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT)
                .addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
                .putExtra(Intent.EXTRA_LOCAL_ONLY, true), slot);
    }

    @Override protected void onActivityResult(int slot, int result, Intent data) {
        super.onActivityResult(slot, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null || busy) return;
        if (slot == GAME) game = data.getData();
        if (slot == UPDATE) update = data.getData();
        refresh();
    }

    @Override public void onBackPressed() {
        if (!busy) super.onBackPressed();
    }

    private void progress(boolean patch, int percent) {
        runOnUiThread(() -> {
            bar.setProgress(percent);
            status.setText((patch ? "Applying update   " : "Installing base game   ") + percent + "%");
        });
    }

    private void startInstall() {
        if (game.equals(update)) {
            status.setText("Choose different game and update files.");
            return;
        }
        busy = true;
        refresh();
        bar.setProgress(0);
        status.setText("Checking packages…");
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        new Thread(() -> {
            String message;
            try {
                System.loadLibrary("c++_shared");
                System.loadLibrary("uopkg");
                install();
                message = "Installed. Open Play / Folder setup and choose Build Native ARM64 Code.";
            } catch (Exception | LinkageError error) {
                message = "Install failed. " + error.getMessage();
            }
            String result = message;
            runOnUiThread(() -> {
                busy = false;
                getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                status.setText(result);
                refresh();
            });
        }, "pkg-import").start();
    }

    private static void discard(Path dir) {
        try (Stream<Path> files = Files.walk(dir)) {
            files.sorted(Comparator.reverseOrder()).forEach(path -> {
                try { Files.deleteIfExists(path); } catch (IOException ignored) {}
            });
        } catch (Exception ignored) {}
    }

    private void install() throws IOException {
        File root = getExternalFilesDir(null);
        if (root == null) root = getFilesDir();
        Path packages = Files.createDirectories(root.toPath().resolve("packages"));
        Path user = Files.createDirectories(root.toPath().resolve("user"));
        Path config = user.resolve("game_dir.txt");
        String current = Files.exists(config) ? new String(Files.readAllBytes(config)).trim() : "";
        // Only reclaim marked installer directories. Keep the active install until commit.
        try (Stream<Path> dirs = Files.list(packages)) {
            dirs.filter(d -> d.getFileName().toString().startsWith("install-"))
                .filter(d -> !Files.isSymbolicLink(d) && Files.exists(d.resolve(".managed")))
                .filter(d -> !current.startsWith(d + "/")).forEach(PackageActivity::discard);
        }
        Path stage = Files.createTempDirectory(packages, "install-");
        Path target = stage.resolve("CUSA36381");
        boolean committed = false;
        try {
            Files.createFile(stage.resolve(".managed"));
            try (ParcelFileDescriptor base = getContentResolver().openFileDescriptor(game, "r");
                 ParcelFileDescriptor patch = update == null ? null : getContentResolver().openFileDescriptor(update, "r")) {
                if (base == null || (update != null && patch == null)) throw new IOException("Reselect local files.");
                String failure = importPackages(base.getFd(), patch == null ? -1 : patch.getFd(), target.toString());
                if (failure != null) throw new IOException(failure);
            }
            Path next = user.resolve("game_dir.pkg.tmp");
            Files.write(next, target.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8));
            Files.move(next, config, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            committed = true;
        } finally {
            if (!committed) discard(stage);
        }
        if (current.startsWith(packages + "/install-") && current.endsWith("/CUSA36381")) {
            Path old = new File(current).toPath().normalize().getParent();
            if (old != null && packages.equals(old.getParent()) && !old.equals(stage)
                    && Files.exists(old.resolve(".managed"))) discard(old);
        }
    }
}
