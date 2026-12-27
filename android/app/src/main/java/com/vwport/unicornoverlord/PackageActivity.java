// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import android.app.Activity;
import android.content.Intent;
import android.content.res.ColorStateList;
import android.database.Cursor;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.View;
import android.view.WindowManager;
import android.widget.*;
import java.io.File;

import static com.vwport.unicornoverlord.LauncherSession.Screen.*;

/**
 * Touch-friendly landscape launcher for Unicorn Overlord Android.
 */
public final class PackageActivity extends Activity {
    private static final int GAME = 1, UPDATE = 2, FOLDER = 3, DRIVER = 4, DLC = 5, MISSION = 6, DATA_MOD = 7;

    // Royal-Navy & Burnished-Gold palette
    private static final int BG_DEEP = 0xff09101e;
    private static final int CARD_BG = 0xff121d33;
    private static final int TILE_BG = 0xff1a2944;
    private static final int BORDER_SUBTLE = 0xff283c60;
    private static final int GOLD = 0xfff4c974;
    private static final int GOLD_DARK = 0xff131e30;
    private static final int EMERALD = 0xff2da388;
    private static final int AMBER = 0xffe09d3e;
    private static final int TEXT = 0xfff0f4fc;
    private static final int MUTED = 0xff9fb2ce;

    private static LauncherSession session;
    private LinearLayout rootLayout;
    private TextView status;
    private ProgressBar bar;
    private Button pause;
    private LauncherSession.Screen rendered;
    private boolean foreground;
    private final Runnable refresh = this::render;

    private int dp(int value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }

    private GradientDrawable roundedBg(int fill, int stroke, int radiusDp) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(fill);
        gd.setCornerRadius(dp(radiusDp));
        if (stroke != 0) gd.setStroke(Math.max(1, dp(1)), stroke);
        return gd;
    }

    private View pill(String label, int bgColor, int textColor) {
        TextView tv = new TextView(this);
        tv.setText(label);
        tv.setTextSize(12);
        tv.setTypeface(Typeface.DEFAULT_BOLD);
        tv.setTextColor(textColor);
        tv.setPadding(dp(12), dp(5), dp(12), dp(5));
        tv.setBackground(roundedBg(bgColor, 0, 20));
        return tv;
    }

    private Button primaryButton(String label, View.OnClickListener onClick) {
        Button b = new Button(this);
        b.setAllCaps(false);
        b.setText(label);
        b.setTextSize(18);
        b.setTypeface(Typeface.DEFAULT_BOLD);
        b.setTextColor(GOLD_DARK);
        b.setMinHeight(dp(60));
        b.setPadding(dp(20), dp(14), dp(20), dp(14));
        b.setBackground(new RippleDrawable(
                ColorStateList.valueOf(0x44000000),
                roundedBg(GOLD, 0xffffe5ac, 14), null));
        b.setOnClickListener(onClick);
        return b;
    }

    private Button secondaryButton(String label, View.OnClickListener onClick) {
        Button b = new Button(this);
        b.setAllCaps(false);
        b.setText(label);
        b.setTextSize(15);
        b.setTypeface(Typeface.DEFAULT_BOLD);
        b.setTextColor(TEXT);
        b.setMinHeight(dp(54));
        b.setPadding(dp(16), dp(12), dp(16), dp(12));
        b.setBackground(new RippleDrawable(
                ColorStateList.valueOf(0x4468a0d8),
                roundedBg(TILE_BG, BORDER_SUBTLE, 12), null));
        b.setOnClickListener(onClick);
        return b;
    }

    // Large touch-friendly tile with bold title + live status subtitle.
    private LinearLayout actionTile(String title, String subtitle, int accentStroke, View.OnClickListener onClick) {
        LinearLayout tile = new LinearLayout(this);
        tile.setOrientation(LinearLayout.VERTICAL);
        tile.setGravity(Gravity.CENTER_VERTICAL);
        tile.setMinimumHeight(dp(64));
        tile.setPadding(dp(16), dp(12), dp(16), dp(12));
        tile.setClickable(true);
        tile.setFocusable(true);
        tile.setBackground(new RippleDrawable(
                ColorStateList.valueOf(0x44f4c974),
                roundedBg(TILE_BG, accentStroke != 0 ? accentStroke : BORDER_SUBTLE, 14), null));
        tile.setOnClickListener(onClick);

        TextView t = new TextView(this);
        t.setText(title);
        t.setTextSize(15);
        t.setTypeface(Typeface.DEFAULT_BOLD);
        t.setTextColor(TEXT);
        t.setSingleLine(true);
        t.setEllipsize(TextUtils.TruncateAt.END);
        tile.addView(t);

        if (subtitle != null && !subtitle.isEmpty()) {
            TextView s = new TextView(this);
            s.setText(subtitle);
            s.setTextSize(12);
            s.setTextColor(MUTED);
            s.setSingleLine(true);
            s.setEllipsize(TextUtils.TruncateAt.END);
            s.setPadding(0, dp(2), 0, 0);
            tile.addView(s);
        }
        return tile;
    }

    private LinearLayout makeCard(int padDp) {
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(padDp), dp(padDp), dp(padDp), dp(padDp));
        card.setBackground(roundedBg(CARD_BG, BORDER_SUBTLE, 18));
        return card;
    }

    private LinearLayout.LayoutParams lp(int w, int h, float weight, int l, int t, int r, int b) {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(w, h, weight);
        p.setMargins(dp(l), dp(t), dp(r), dp(b));
        return p;
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (!isTaskRoot() && Intent.ACTION_MAIN.equals(getIntent().getAction())
                && getIntent().hasCategory(Intent.CATEGORY_LAUNCHER)) {
            finish();
            return;
        }
        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(BG_DEEP);
        scroll.setFillViewport(true);
        rootLayout = new LinearLayout(this);
        rootLayout.setGravity(Gravity.CENTER_VERTICAL);
        rootLayout.setOrientation(LinearLayout.VERTICAL);
        rootLayout.setPadding(dp(24), dp(16), dp(24), dp(16));
        scroll.addView(rootLayout);
        setContentView(scroll);
        getWindow().setStatusBarColor(BG_DEEP);
        getWindow().setNavigationBarColor(BG_DEEP);
        if (android.os.Build.VERSION.SDK_INT >= 30 && getWindow().getDecorView() != null) {
            android.view.WindowInsetsController ic = getWindow().getInsetsController();
            if (ic != null) {
                ic.setSystemBarsAppearance(0,
                        android.view.WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS
                                | android.view.WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS);
            }
        }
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
        if (isFinishing()) return;
        foreground = true;
        render();
    }

    @Override protected void onPause() {
        foreground = false;
        super.onPause();
    }

    @Override protected void onDestroy() {
        if (session != null && session.observer == refresh) session.observer = null;
        super.onDestroy();
    }

    private boolean hasCustomTurnip() {
        return DriverStore.file(getFilesDir().toPath()).toFile().isFile();
    }

    private boolean needsTurnip() {
        return !hasCustomTurnip()
                && !getPackageManager().hasSystemFeature(
                        android.content.pm.PackageManager.FEATURE_VULKAN_HARDWARE_VERSION, 0x403000);
    }

    private int dlcCount() {
        File ext = getExternalFilesDir(null);
        File dlc = new File(ext != null ? ext : getFilesDir(), "dlc");
        File[] files = dlc.listFiles();
        int n = 0;
        if (files != null) for (File f : files) {
            if (f.getName().toLowerCase(java.util.Locale.ROOT).endsWith(".pkg")) ++n;
        }
        return n;
    }

    private void play() {
        if (session.screen != READY || isFinishing()) return;
        session.autoPlay = false;
        if (needsTurnip()) {
            new android.app.AlertDialog.Builder(this)
                    .setTitle("Vulkan 1.3 required")
                    .setMessage("Android reports an older system driver. On Snapdragon Adreno, import a trusted "
                            + "Turnip ZIP or .so for your GPU, then tap Play again. Your game build stays installed.")
                    .setPositiveButton("Import Turnip", (dialog, which) -> pick(DRIVER))
                    .setNeutralButton("Try system driver", (dialog, which) -> startGame())
                    .setNegativeButton("Cancel", null).show();
            return;
        }
        startGame();
    }

    private void startGame() {
        if (session.screen != READY || isFinishing()) return;
        LogStore.appendLauncher(this, "Launching UnicornActivity");
        startActivity(new Intent(this, UnicornActivity.class).putExtra("paths", session.launchArgs()));
        finish();
    }

    private void render() {
        if (rendered != session.screen) {
            rendered = session.screen;
            rootLayout.removeAllViews();
            pause = null;
            if (rendered == READY || rendered == VERIFIED) {
                renderReadyLayout();
            } else {
                renderStepLayout();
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
        if (session.autoPlay && foreground && session.screen == READY) play();
    }

    private void renderReadyLayout() {
        LinearLayout columns = new LinearLayout(this);
        columns.setOrientation(LinearLayout.HORIZONTAL);
        columns.setGravity(Gravity.CENTER_VERTICAL);
        rootLayout.addView(columns, new LinearLayout.LayoutParams(-1, -2));

        // ---- Left Hero Card (54% width) ----
        LinearLayout hero = makeCard(20);
        columns.addView(hero, lp(0, -2, 1.15f, 0, 0, 14, 0));

        LinearLayout badges = new LinearLayout(this);
        badges.setOrientation(LinearLayout.HORIZONTAL);
        badges.addView(pill("CUSA36381 · " + session.version(), 0x33f4c974, GOLD));
        badges.addView(pill(rendered == READY ? "READY" : "BUILD NEEDED",
                rendered == READY ? 0x332da388 : 0x33e09d3e,
                rendered == READY ? 0xff7ae8cd : GOLD), lp(-2, -2, 0, 8, 0, 0, 0));
        hero.addView(badges);

        TextView title = new TextView(this);
        title.setText("Unicorn Overlord");
        title.setTextSize(30);
        title.setTypeface(Typeface.SERIF, Typeface.BOLD);
        title.setTextColor(TEXT);
        title.setPadding(0, dp(10), 0, dp(4));
        hero.addView(title);

        status = new TextView(this);
        status.setTextSize(14);
        status.setTextColor(MUTED);
        status.setPadding(0, dp(2), 0, dp(6));
        hero.addView(status);

        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setProgressTintList(ColorStateList.valueOf(GOLD));
        hero.addView(bar, lp(-1, -2, 0, 0, 2, 0, 8));

        if (needsTurnip()) {
            TextView warn = new TextView(this);
            warn.setText("System driver is below Vulkan 1.3 · Tap GPU Driver to import Turnip.");
            warn.setTextSize(13);
            warn.setTextColor(GOLD);
            warn.setPadding(dp(12), dp(8), dp(12), dp(8));
            warn.setBackground(roundedBg(0x28e09d3e, AMBER, 10));
            hero.addView(warn, lp(-1, -2, 0, 0, 6, 0, 10));
        }

        if (rendered == VERIFIED) {
            TextView hint = new TextView(this);
            hint.setText("Compile native ARM64 code once on this phone. Progress saves if paused.");
            hint.setTextSize(13);
            hint.setTextColor(MUTED);
            hint.setPadding(0, dp(2), 0, dp(10));
            hero.addView(hint);
            hero.addView(primaryButton(session.resumable() ? "Resume ARM64 Build" : "Build ARM64 Code",
                    v -> session.build()), lp(-1, -2, 0, 0, 6, 0, 0));
        } else {
            hero.addView(primaryButton("Play Unicorn Overlord", v -> play()), lp(-1, -2, 0, 0, 10, 0, 0));
        }

        // ---- Right Management Tile Grid (46% width) ----
        LinearLayout right = new LinearLayout(this);
        right.setOrientation(LinearLayout.VERTICAL);
        columns.addView(right, lp(0, -2, 0.95f, 0, 0, 0, 0));

        LinearLayout row1 = new LinearLayout(this);
        row1.setOrientation(LinearLayout.HORIZONTAL);
        String drvSub = hasCustomTurnip() ? "Custom Turnip active" : (needsTurnip() ? "Import Turnip needed" : "System Adreno");
        row1.addView(actionTile("GPU Driver", drvSub, needsTurnip() ? AMBER : (hasCustomTurnip() ? EMERALD : 0),
                v -> driverOptions()), lp(0, -2, 1f, 0, 0, 8, 8));

        String modSub = session.dataEnabled() ? "Data pack on"
                : (session.supportsMissionMods() && !"None".equals(session.missionName()) ? session.missionName() : "Off");
        row1.addView(actionTile("Mods", modSub, session.dataEnabled() ? EMERALD : 0,
                v -> modOptions()), lp(0, -2, 1f, 0, 0, 0, 8));
        right.addView(row1);

        LinearLayout row2 = new LinearLayout(this);
        row2.setOrientation(LinearLayout.HORIZONTAL);
        int dlcs = dlcCount();
        row2.addView(actionTile("Add DLC PKG", dlcs > 0 ? (dlcs + " installed") : "Optional add-ons", 0,
                v -> pick(DLC)), lp(0, -2, 1f, 0, 0, 8, 8));
        row2.addView(actionTile("Game Source", "Folder or PKG files", 0,
                v -> session.show(HOME, "")), lp(0, -2, 1f, 0, 0, 0, 8));
        right.addView(row2);

        right.addView(actionTile("Diagnostic Logs", LogStore.PUBLIC_DISPLAY_PATH + " · View or Share", 0,
                v -> logOptions()), lp(-1, -2, 0, 0, 0, 0, 0));
    }

    private void renderStepLayout() {
        LinearLayout card = makeCard(22);
        rootLayout.addView(card, lp(-1, -2, 0, 0, 0, 0, 0));

        String step;
        switch (rendered) {
            case BUILDING: step = "STEP 3 OF 4 · BUILDING ARM64"; break;
            case MISSION_IMPORT: step = "MOD IMPORT"; break;
            case DRIVER_IMPORT: step = "GPU DRIVER IMPORT"; break;
            case CHECKING: step = "STEP 2 OF 4 · VERIFYING"; break;
            default: step = "STEP 1 OF 4 · GAME SOURCE";
        }
        LinearLayout header = new LinearLayout(this);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.addView(pill(step, 0x33f4c974, GOLD));
        card.addView(header);

        TextView title = new TextView(this);
        title.setText("Unicorn Overlord");
        title.setTextSize(28);
        title.setTypeface(Typeface.SERIF, Typeface.BOLD);
        title.setTextColor(TEXT);
        title.setPadding(0, dp(8), 0, dp(4));
        card.addView(title);

        status = new TextView(this);
        status.setTextSize(15);
        status.setTextColor(MUTED);
        status.setPadding(0, dp(2), 0, dp(6));
        card.addView(status);

        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setProgressTintList(ColorStateList.valueOf(GOLD));
        card.addView(bar, lp(-1, -2, 0, 0, 4, 0, 10));

        switch (rendered) {
            case HOME: {
                TextView intro = new TextView(this);
                intro.setText("Select an already-updated game folder (containing eboot.bin), or install directly from PS4 PKG files.");
                intro.setTextSize(14);
                intro.setTextColor(TEXT);
                intro.setPadding(0, 0, 0, dp(12));
                card.addView(intro);

                LinearLayout sources = new LinearLayout(this);
                sources.addView(actionTile("Updated Game Folder", "Copies folder containing eboot.bin", 0,
                        v -> pick(FOLDER)), lp(0, -2, 1f, 0, 0, 10, 0));
                sources.addView(actionTile("Separate PKG Files", "Base + 01.04 update, or HK 1.05", 0,
                        v -> session.show(PACKAGES, "")), lp(0, -2, 1f, 0, 0, 0, 0));
                card.addView(sources, lp(-1, -2, 0, 0, 0, 0, 12));

                LinearLayout foot = new LinearLayout(this);
                if (session.hasGame()) {
                    foot.addView(primaryButton("Back to Verified Game", v -> session.current("")),
                            lp(0, -2, 1.3f, 0, 0, 10, 0));
                }
                foot.addView(secondaryButton("Logs (" + LogStore.PUBLIC_DISPLAY_PATH + ")", v -> logOptions()),
                        lp(0, -2, 1f, 0, 0, 0, 0));
                card.addView(foot);
                break;
            }
            case PACKAGES: {
                TextView desc = new TextView(this);
                desc.setText("Choose CUSA36381 Base + 01.04 Update (including English V1/V2), or HK 1.05 Base alone.");
                desc.setTextSize(14);
                desc.setTextColor(TEXT);
                desc.setPadding(0, 0, 0, dp(12));
                card.addView(desc);

                LinearLayout files = new LinearLayout(this);
                files.addView(actionTile("Game Base PKG", label(session.base), session.base != null ? EMERALD : 0,
                        v -> pick(GAME)), lp(0, -2, 1f, 0, 0, 10, 0));
                files.addView(actionTile("Update PKG (Optional)", label(session.patch), session.patch != null ? EMERALD : 0,
                        v -> pick(UPDATE)), lp(0, -2, 1f, 0, 0, 0, 0));
                card.addView(files, lp(-1, -2, 0, 0, 0, 0, 12));

                LinearLayout actions = new LinearLayout(this);
                actions.addView(secondaryButton("Back", v -> session.show(HOME, "")), lp(0, -2, 0.8f, 0, 0, 8, 0));
                if (session.patch != null) {
                    actions.addView(secondaryButton("Clear Update", v -> {
                        session.patch = null;
                        redraw();
                    }), lp(0, -2, 0.9f, 0, 0, 8, 0));
                }
                Button install = primaryButton("Verify & Install", v -> session.verifySource(null, true));
                install.setEnabled(session.base != null);
                install.setAlpha(install.isEnabled() ? 1f : 0.45f);
                actions.addView(install, lp(0, -2, 1.4f, 0, 0, 0, 0));
                card.addView(actions);
                break;
            }
            case BUILDING:
                pause = secondaryButton("Pause Build (Saves Progress)", v -> session.pause());
                card.addView(pause, lp(-1, -2, 0, 0, 8, 0, 0));
                break;
            case DRIVER_IMPORT: {
                TextView t = new TextView(this);
                t.setText("Keep the app open while verifying the Turnip driver ELF & page alignment.");
                t.setTextSize(14);
                t.setTextColor(TEXT);
                card.addView(t);
                break;
            }
            case CHECKING: {
                TextView t = new TextView(this);
                t.setText("Keep the app open. The build option appears once verification completes.");
                t.setTextSize(14);
                t.setTextColor(TEXT);
                card.addView(t);
                break;
            }
            default:
                break;
        }
    }

    private void redraw() {
        rendered = null;
        session.show(PACKAGES, "");
    }

    private String label(Uri uri) {
        if (uri == null) return "Tap to choose file";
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
        else if (slot == DATA_MOD) session.changeData(uri);
        else if (slot == MISSION) session.changeMission(uri);
        else if (slot == DLC) session.addDlc(uri);
        else if (slot == DRIVER) session.installDriver(uri);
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

    private void modOptions() {
        java.util.ArrayList<String> entries = new java.util.ArrayList<>();
        entries.add("Import PC data pack (.uomod)");
        boolean stored = session.hasStoredPack();
        if (stored) entries.add(session.dataEnabled() ? "Disable data pack" : "Remove inactive data pack");
        if (session.supportsMissionMods()) entries.add("Mission mod · " + session.missionName());
        new android.app.AlertDialog.Builder(this)
                .setTitle(session.dataEnabled() ? "Mods · Data pack on" : "Mods · Data pack off")
                .setItems(entries.toArray(new String[0]), (dialog, choice) -> {
                    if (choice == 0) pick(DATA_MOD);
                    else if (choice == 1 && stored) session.changeData(null);
                    else missionOptions();
                }).setNegativeButton("Cancel", null).show();
    }

    private void missionOptions() {
        new android.app.AlertDialog.Builder(this)
                .setTitle("Mission mod · " + session.missionName())
                .setMessage("Choose the Smart Enemies 2 (261103) ZIP or exefs/main.pchtxt from either mod. Extract True Overlord 1.1.2 from its RAR first. "
                        + "One mod at a time. Squad, tactics and equipment data are supported. "
                        + "Build once for fixed accessory slots. Both mods share that build. Disabling restores the original build.")
                .setPositiveButton("Choose file", (d, i) -> pick(MISSION))
                .setNegativeButton("Disable", (d, i) -> session.changeMission(null))
                .setNeutralButton("Cancel", null).show();
    }

    private void logOptions() {
        new android.app.AlertDialog.Builder(this)
                .setTitle("Logs · " + LogStore.PUBLIC_DISPLAY_PATH)
                .setItems(new String[]{
                        "Share game log (last_run.txt)",
                        "View game log (last_run.txt)",
                        "Share launcher log (launcher.txt)",
                        "View launcher log (launcher.txt)"
                }, (dialog, choice) -> {
                    if (choice == 0) startActivity(LogStore.createShareIntent(this, LogStore.GAME_LOG));
                    else if (choice == 1) showLogViewer(LogStore.GAME_LOG);
                    else if (choice == 2) startActivity(LogStore.createShareIntent(this, LogStore.LAUNCHER_LOG));
                    else showLogViewer(LogStore.LAUNCHER_LOG);
                }).setNegativeButton("Close", null).show();
    }

    private void showLogViewer(String fileName) {
        String content = LogStore.readTail(this, fileName, 32 * 1024);
        if (content.isEmpty()) content = "No log written yet.\nSaved to: " + LogStore.PUBLIC_DISPLAY_PATH + fileName;
        ScrollView sv = new ScrollView(this);
        TextView tv = new TextView(this);
        tv.setText(content);
        tv.setTextColor(TEXT);
        tv.setTextSize(11);
        tv.setTypeface(Typeface.MONOSPACE);
        tv.setTextIsSelectable(true);
        tv.setPadding(dp(16), dp(12), dp(16), dp(12));
        sv.addView(tv);
        new android.app.AlertDialog.Builder(this)
                .setTitle(LogStore.PUBLIC_DISPLAY_PATH + fileName)
                .setView(sv)
                .setPositiveButton("Share", (d, w) -> startActivity(LogStore.createShareIntent(this, fileName)))
                .setNegativeButton("Close", null)
                .show();
    }

    private void driverOptions() {
        File custom = DriverStore.file(getFilesDir().toPath()).toFile();
        new android.app.AlertDialog.Builder(this)
                .setTitle(custom.isFile() ? "Custom Turnip installed" : "System Adreno driver")
                .setItems(new String[]{"Import Turnip (.zip or .so)", "Use system driver"}, (dialog, choice) -> {
                    if (choice == 0) pick(DRIVER);
                    else if (custom.exists() && !custom.delete())
                        Toast.makeText(this, "Unable to remove custom driver.", Toast.LENGTH_LONG).show();
                    else {
                        rendered = null;
                        session.current("System driver selected.");
                    }
                }).show();
    }
}
