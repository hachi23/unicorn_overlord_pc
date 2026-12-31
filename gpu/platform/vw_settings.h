// SPDX-License-Identifier: GPL-2.0-or-later
// vw: user settings changed at run time from the in-game menu (vw_overlay.h) and kept
// in vw.ini (VW_CONFIG overrides the path). Environment variables override the file at
// start. Readers load the atomics every frame; writers are the menu and Load().

#pragma once

#include "../vwgpu.h"
#include <atomic>
#include <string>

namespace VwSettings {

struct PadProfile {
    std::string guid, name;
    bool custom;
    int menu_feedback;
    VwPadTuning tuning; // right_zone = -1 keeps the two dead zones linked
};

PadProfile CurrentPad();
bool EditPad(const PadProfile& profile);
bool SetPadMap(uint64_t revision, const std::string& spec);
bool UseCustomPad(const std::string& guid, bool enabled);

struct Values {
    std::atomic<bool> show_fps{false};
    /// The start program looks for a newer release (scripts/updates.py); it reads vw.ini itself.
    std::atomic<bool> check_updates{true};
    /// Performance overlay (vw_perf_stats.h): items shown, font size and background opacity
    /// in percent, corner (0 top left, 1 top right, 2 bottom left, 3 bottom right), layout
    /// (0 one line, 1 one item per line). menu_tab: the menu's last tab.
    std::atomic<unsigned> overlay_items{7};
    std::atomic<int> overlay_scale{100}, overlay_corner{1}, overlay_opacity{50}, overlay_layout{0};
    std::atomic<int> menu_tab{0};
    // Graphics (vw_graphics.h). Live: applied on the next frame.
    // Only affects first-launch and reset defaults.
    bool deck = false;
    std::atomic<int> display_mode{0};
    /// Index into VwGraphics::WindowSizes: the window's size in Windowed mode.
    std::atomic<int> window_size{0};
    /// Index into VwGraphics::ScreenFit: fit (letterbox) or stretch.
    std::atomic<int> screen_fit{0};
    std::atomic<bool> image_stretched{false};  // last presented game image filled the window
    std::atomic<bool> vsync{true};
    /// Frames per second shown at most (VwGraphics::FpsLimits; 0 none). Read by VideoOut every
    /// vblank; VW_FPS_LIMIT (any number, for measurements) overrides it.
    std::atomic<int> fps_limit{0};
    std::atomic<bool> fsr1{false};
    /// Anime4K preset (VwGraphics::Anime4k), before FSR 1.
    std::atomic<int> anime4k{0};
    std::atomic<bool> rcas{true};
    std::atomic<int> rcas_strength{75};
    /// Set by the presenter: sharpening ran on the last frame (it needs FSR 1 when the game's
    /// image is smaller than the window).
    std::atomic<bool> rcas_applied{false};
    /// Set by the presenter: the game's image and the window it is shown in, in pixels.
    std::atomic<int> image_width{0}, image_height{0}, window_width{0}, window_height{0};
    /// Set by the presenter: Anime4K doubled the image on the last frame.
    std::atomic<bool> anime4k_upscaled{false};
    /// Controls: the sticks' dead zone in percent of their travel (src/runtime_pad.c). Worn or
    /// non-PlayStation sticks rest off centre, and the game reads that as a held direction.
    std::atomic<int> stick_dead_zone{15};
    std::atomic<int> right_stick_dead_zone{-1}; // -1 follows the existing shared setting
    std::atomic<int> left_stick_curve{0}, right_stick_curve{0};
    std::atomic<int> trigger_threshold{12};
    std::atomic<int> map_mouse_speed{100};
    std::atomic<bool> fast_forward_toggle{false};
    bool configured_fast_forward_toggle = false;
    std::atomic<int> loaded_fast_forward_toggle{0};
    std::atomic<bool> vibration_enabled{true};
    std::atomic<int> menu_feedback{0};
    /// Optional subtle triangular SDR dithering in the final present pass (default off).
    std::atomic<bool> sdr_dither{false};
    bool configured_sdr_dither = false;
    std::atomic<int> loaded_sdr_dither{0};
    /// Offer True Zenoiran difficulty at the New Game prompt without a cleared save (#110).
    std::atomic<bool> unlock_true_zenoiran{false};
    bool configured_unlock_true_zenoiran = false;
    std::atomic<int> loaded_unlock_true_zenoiran{0}; // -1 once explicitly changed by user
    /// Battle Preview mode: 0 = Exact, 1 = Imperfect (5-run avg), 2 = Hidden (melisand.re, #128).
    std::atomic<int> battle_preview{0};
    int configured_battle_preview = 0;
    std::atomic<int> loaded_battle_preview{0}; // -1 once explicitly changed by user
    /// Freeze in-stage battle clock (port of melisand.re Battle Timer Freeze, #128).
    std::atomic<bool> battle_timer_freeze{false};
    bool configured_battle_timer_freeze = false;
    std::atomic<int> loaded_battle_timer_freeze{0}; // -1 once explicitly changed by user
    // Startup: run.py turns them into patches and environment variables; "Apply and restart".
    std::atomic<int> render_resolution{0};
    std::atomic<int> aspect_ratio{0};
    /// Index into VwGraphics::TextLanguages; the probe reads text_language= itself.
    std::atomic<int> text_language{0};
    /// Set before an "Apply and restart"; cleared once the new launch shows the game. run.py
    /// restores the previous startup options when a launch never cleared it.
    std::atomic<bool> restart_unconfirmed{false};
    /// 0 native, 1 shadPS4: the game executable run.py starts (renderer=; bin/shadps4/ has the
    /// shadPS4 one). Switching needs a restart.
    std::atomic<int> renderer{0};
    int startup_render_resolution = 0, startup_aspect_ratio = 0, startup_text_language = 0;
    int startup_renderer = 0;
};

Values& Get();

constexpr int StickDeadZoneMax = 40;

/// Text settings: "key_map" and "pad_map" (button remapping, src/runtime_pad.c format).
std::string Text(const std::string& key);
void SetText(const std::string& key, const std::string& value);

/// Reads the file, then the environment overrides. Called once at start.
void Load();
/// Count only successful game presentations, including frames with the overlay hidden.
void NotePresentedFrame();
/// A startup option (graphics, text language) differs from the one this launch started with.
bool GraphicsNeedRestart();
/// Writes the file (menu changes).
void Save();
/// Updates the live in-memory True Zenoiran difficulty mask (4 or 5) if registered by the loader.
void SyncTrueZenoiran();
/// Updates the live in-memory Battle Preview mode (0, 1, or 2) if registered by the loader.
void SyncBattlePreview();
/// Updates the live in-memory Battle Timer Freeze flag (0 or 1) if registered by the loader.
void SyncBattleTimer();
/// Updates the live in-memory Imperfect Battle Preview flag (0 or 1) if registered by the loader.
void SyncBattlePreview();

} // namespace VwSettings
