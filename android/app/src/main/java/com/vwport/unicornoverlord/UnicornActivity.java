// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import android.content.Intent;
import android.os.Bundle;
import android.view.View;
import android.view.WindowManager;
import org.libsdl.app.SDLActivity;

public class UnicornActivity extends SDLActivity {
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

    // Called from native code to obtain ApplicationInfo.nativeLibraryDir for libadrenotools hooks.
    public static String getNativeLibDirPath() {
        final UnicornActivity act = sInstance;
        if (act == null || act.getApplicationInfo() == null) return "";
        String dir = act.getApplicationInfo().nativeLibraryDir;
        return dir != null ? dir : "";
    }

    @Override protected String[] getArguments() {
        return getIntent().getStringArrayExtra("paths");
    }

    public void buildError(String reason) {
        runOnUiThread(() -> {
            Intent intent = new Intent(this, PackageActivity.class);
            intent.putExtra("loadError", reason);
            startActivity(intent);
            finish();
        });
    }
}
