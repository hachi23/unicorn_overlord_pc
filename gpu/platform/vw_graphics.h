// SPDX-License-Identifier: GPL-2.0-or-later
// vw: graphics options of the in-game menu (Insert / R3+L2), kept in vw.ini. The live ones
// apply on the next frame; the startup ones (render resolution, GPU readback modes) are read at
// launch and apply through "Apply and restart". The launcher reads and writes the same keys.
#pragma once

#include <algorithm>
#include <array>
#include <string_view>

namespace VwGraphics {

enum DisplayMode : int { Windowed = 0, Borderless = 1, Fullscreen = 2, DisplayModeCount };
inline constexpr std::array<std::string_view, DisplayModeCount> DisplayModeKeys = {
    "windowed", "borderless", "fullscreen"};
inline constexpr std::array<const char*, DisplayModeCount> DisplayModeNames = {
    "Windowed", "Borderless", "Fullscreen"};

/// Render resolutions: the game's 1920x1080 frame drawn at another size (the probe's render
/// scale patch, src/unicorn_render_scale.h) and scaled to the window. Index 0 is the default.
/// Append the experimental option to preserve existing indices.
inline constexpr std::array<std::string_view, 7> Resolutions = {"native", "720p", "900p", "1800p",
                                                                "4K", "1440p", "0.6"};

/// Height of each entry of Resolutions.
inline constexpr std::array<int, 7> ResolutionHeights = {1080, 720, 900, 1800, 2160, 1440, 648};

// The probe accepts numeric scale factors. Keep the original indices and
// expose the power-saving scale through the same selector on every platform.
inline constexpr auto ResolutionNames = std::to_array<const char*>({
    "1080p (native)", "720p", "900p", "1800p", "4K", "1440p (experimental)", "Eco (60%)"});
inline constexpr auto ResolutionNames1610 = std::to_array<const char*>({
    "1920 x 1200", "1280 x 800", "1600 x 1000", "3200 x 2000", "3840 x 2400", "2560 x 1600", "Eco 1152 x 720"});
static_assert(ResolutionNames.size() == Resolutions.size() && ResolutionNames1610.size() == Resolutions.size());

struct Size {
    int w, h;
};

/// Window sizes in Windowed mode (vw.ini window_size), apart from the render resolution: "auto"
/// is the largest window the screen has room for. Index 0 is the default.
inline constexpr std::array<std::string_view, 6> WindowSizes = {"auto", "720p", "900p", "1080p", "1440p", "4K"};
inline constexpr std::array<const char*, 6> WindowSizeNames = {"Fit screen", "720p", "900p",
                                                               "1080p", "1440p", "4K"};
/// Height of each entry of WindowSizes; 0: fit the screen.
inline constexpr std::array<int, 6> WindowSizeHeights = {0, 720, 900, 1080, 1440, 2160};

/// Size of the window in Windowed mode: WindowSizes[window_size] at the aspect ratio, shrunk to
/// fit the display's usable area so that no side falls off the screen (issue #70: a 1920x1080
/// window on a 1280x1024 monitor). "auto" fills that area; without one it is 1080p.
inline Size WindowedSize(int window_size, int aspect_w, int aspect_h, int usable_w, int usable_h) {
    const bool usable = usable_w > 0 && usable_h > 0;
    int height = window_size > 0 && window_size < int(WindowSizeHeights.size())
                     ? WindowSizeHeights[window_size] : 0;
    if (height == 0) height = usable ? usable_h : 1080;
    Size s{height * aspect_w / aspect_h, height};
    if (usable && (s.w > usable_w || s.h > usable_h)) {
        if (s.w * usable_h > usable_w * s.h) {  // width is the tighter side
            s.h = s.h * usable_w / s.w;
            s.w = usable_w;
        } else {
            s.w = s.w * usable_h / s.h;
            s.h = usable_h;
        }
    }
    return s;
}

/// Text languages (the probe's text language patch, src/probe.c). "auto" leaves the game's
/// choice, Traditional Chinese for the English system language the port reports; with the fan
/// English patch it is English (scripts/mods.py runs the patch's text in the English mode). Korean needs Unicorn_KO.CPK, which the Asia version does not ship. English,
/// French, Spanish, German and Italian are the game's own Western languages: they need the
/// Switch version's Unicorn_US/FR/ES/DE/IT.CPK in data/languages (scripts/mods.py). New keys go
/// at the end: vw.ini stores the key, the menu the index.
inline constexpr std::array<std::string_view, 10> TextLanguages = {
    "auto", "japanese", "traditional_chinese", "simplified_chinese", "korean",
    "english", "french", "spanish", "german", "italian"};

/// Aspect ratios of the game's image (src/unicorn_ultrawide.h): 16:10 (Steam Deck / WUXGA, Vert+)
/// expands vertically; 21:9 (64:27, 2560x1080) and 32:9 (Hor+) widen horizontally; menus keep their
/// 16:9 framing uncropped. Index 0 is the default.
inline constexpr std::array<std::string_view, 4> AspectRatios = {"16:9", "21:9", "32:9", "16:10"};

template <typename T, std::size_t N>
constexpr int IndexOf(const std::array<T, N>& values, const T& value, int fallback) {
    for (std::size_t i = 0; i < N; ++i) {
        if (values[i] == value) return int(i);
    }
    return fallback;
}

inline int ParseDisplayMode(std::string_view text) {
    return IndexOf(DisplayModeKeys, text, Windowed);
}
/// Index into WindowSizes; unknown text is "auto".
inline int ParseWindowSize(std::string_view text) {
    return IndexOf(WindowSizes, text, 0);
}
/// Index into Resolutions; unknown text is native.
inline int ParseResolution(std::string_view text) {
    return IndexOf(Resolutions, text, 0);
}
/// Index into TextLanguages; unknown text is auto.
inline int ParseTextLanguage(std::string_view text) {
    return IndexOf(TextLanguages, text, 0);
}

/// Index into AspectRatios; unknown text is 16:9.
inline int ParseAspectRatio(std::string_view text) {
    return IndexOf(AspectRatios, text, 0);
}

/// RCAS strength in percent; invalid values fall back to 75.
inline int ParseRcasStrength(int value) {
    return value >= 0 && value <= 100 ? value : 75;
}
/// FSR RCAS attenuation for a strength: 0 is the sharpest, 2 the softest.
inline float RcasAttenuation(int strength) {
    return 2.0f * (1.0f - float(ParseRcasStrength(strength)) / 100.0f);
}
/// Whether the FSR pass runs: FSR 1 when the window is larger than the game's image, RCAS
/// alone when they are the same size. A smaller window is left to the regular scaling.
inline bool FsrPassRuns(bool fsr1, bool rcas, int in_w, int in_h, int out_w, int out_h) {
    const bool upscale = in_w < out_w && in_h < out_h;
    const bool same = in_w == out_w && in_h == out_h;
    return (fsr1 && upscale) || (rcas && same);
}

/// Anime4K (host_passes/anime4k_pass.cpp), a line-art upscaler: off, or its restore and x2
/// upscale models in the small (Fast) or medium (Quality) size.
// FPS limit (fps_limit=, issue #111): fewer frames for less GPU work and battery use on handhelds.
// The game's movement and timers follow real time, so it plays at the same speed. 0 = none (60).
inline constexpr std::array<int, 5> FpsLimits = {0, 50, 45, 40, 30};
inline constexpr std::array<const char*, 5> FpsLimitNames = {"Off (60)", "50", "45", "40", "30"};
inline int ParseFpsLimit(int value) {
    for (const int limit : FpsLimits) {
        if (value == limit) return value;
    }
    return 0;
}

enum Anime4k : int { Anime4kOff = 0, Anime4kFast = 1, Anime4kQuality = 2, Anime4kCount };
inline constexpr std::array<const char*, Anime4kCount> Anime4kNames = {"Off", "Fast", "Quality"};
inline int ParseAnime4k(int value) {
    return value >= 0 && value < Anime4kCount ? value : Anime4kOff;
}
/// Anime4K's x2 upscale runs when the window is over 1.2 times the image both ways (its mpv
/// condition); otherwise only the restore model runs and FSR 1 or the scaling does the rest.
inline bool Anime4kUpscales(int in_w, int in_h, int out_w, int out_h) {
    return out_w * 5 > in_w * 6 && out_h * 5 > in_h * 6;
}

/// How the game's image fills a window with a different aspect ratio (e.g. 16:9 on 16:10).
enum ScreenFit : int { ScreenFitFit = 0, ScreenFitStretch = 1, ScreenFitCount };
inline constexpr std::array<std::string_view, ScreenFitCount> ScreenFitKeys = {"fit", "stretch"};
inline constexpr std::array<const char*, ScreenFitCount> ScreenFitNames = {
    "Fit (black bars)", "Stretch (fill screen)"};
inline int ParseScreenFit(std::string_view text) {
    return IndexOf(ScreenFitKeys, text, ScreenFitFit);
}

/// Presenter frame size for `target_w x target_h` and `game_ratio` under `screen_fit`.
inline Size FrameSize(int target_w, int target_h, float game_ratio, int screen_fit) {
    const int tw = std::max(target_w, 1), th = std::max(target_h, 1);
    if (screen_fit == ScreenFitStretch || !(game_ratio > 0.0f)) {
        return {tw, th};
    }
    int w = tw, h = th;
    if (float(tw) / float(th) > game_ratio)
        w = int(float(th) * game_ratio);
    else
        h = int(float(tw) / game_ratio);
    return {std::max(w, 1), std::max(h, 1)};
}

} // namespace VwGraphics
