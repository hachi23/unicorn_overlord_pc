// SPDX-License-Identifier: GPL-2.0-or-later
#include "vw_settings.h"
#include "vw_graphics.h"
#include "../vwgpu.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <string_view>

namespace VwSettings {

namespace {

const char* Path() {
    const char* env = std::getenv("VW_CONFIG");
    return env && env[0] ? env : "vw.ini";
}

std::mutex text_mutex;
std::map<std::string, std::string> texts; // key_map, pad_map, button_icons
// Keys this build does not know (the other renderer's settings): written back unchanged.
std::map<std::string, std::string> extras;
constexpr const char* TextKeys[] = {"key_map", "pad_map", "button_icons"};

void Set(Values& v, const std::string& key, const std::string& value) {
    for (const char* text_key : TextKeys) {
        if (key == text_key) {
            std::scoped_lock lock{text_mutex};
            texts[key] = value;
            return;
        }
    }
    const int i = std::atoi(value.c_str());
    static const char* const overlay_keys[] = {"overlay_fps", "overlay_frametime", "overlay_resolution",
                                               "overlay_gpu", "overlay_cpu", "overlay_ram", "overlay_vram"};
    for (unsigned item = 0; item < 7; ++item) {
        if (key == overlay_keys[item]) {
            const unsigned bit = 1u << item;
            v.overlay_items = i ? (v.overlay_items | bit) : (v.overlay_items & ~bit);
            return;
        }
    }
    if (key == "overlay_scale") {
        v.overlay_scale = std::clamp(i, 50, 300);
        return;
    }
    if (key == "overlay_corner") {
        v.overlay_corner = i >= 0 && i <= 3 ? i : 1;
        return;
    }
    if (key == "overlay_opacity") {
        v.overlay_opacity = std::clamp(i, 0, 100);
        return;
    }
    if (key == "overlay_layout") {
        v.overlay_layout = i == 1 ? 1 : 0;
        return;
    }
    if (key == "menu_tab") {
#ifdef __ANDROID__
        constexpr int last_tab = 5;
#else
        constexpr int last_tab = 3;
#endif
        v.menu_tab = i >= 0 && i <= last_tab ? i : 0;
        return;
    }
    if (key == "show_fps") {
        v.show_fps = i != 0;
    } else if (key == "check_updates") {
        v.check_updates = i != 0;
    } else if (key == "display_mode") {
        v.display_mode = VwGraphics::ParseDisplayMode(value);
    } else if (key == "window_size") {
        v.window_size = VwGraphics::ParseWindowSize(value);
    } else if (key == "screen_fit") {
        v.screen_fit = VwGraphics::ParseScreenFit(value);
    } else if (key == "vsync") {
        v.vsync = i != 0;
    } else if (key == "fsr1") {
        v.fsr1 = i != 0;
    } else if (key == "anime4k") {
        v.anime4k = VwGraphics::ParseAnime4k(value.empty() ? -1 : i);
    } else if (key == "rcas") {
        v.rcas = i != 0;
    } else if (key == "rcas_strength") {
        v.rcas_strength = VwGraphics::ParseRcasStrength(value.empty() ? -1 : i);
#ifdef __ANDROID__
    } else if (key == "touch_controls") {
        v.touch_controls = i != 0;
    } else if (key == "touch_opacity") {
        v.touch_opacity = std::clamp(i, 20, 100);
    } else if (key == "touch_scale") {
        v.touch_scale = std::clamp(i, 70, 130);
    } else if (key == "adaptive_thermal") {
        v.adaptive_thermal = i != 0;
    } else if (key == "reduced_effects") {
        v.reduced_effects = i != 0;
#endif
    } else if (key == "render_resolution") {
        v.render_resolution = VwGraphics::ParseResolution(value);
    } else if (key == "aspect_ratio") {
        v.aspect_ratio = VwGraphics::ParseAspectRatio(value);
    } else if (key == "text_language") {
        v.text_language = VwGraphics::ParseTextLanguage(value);
    } else if (key == "restart_unconfirmed") {
        v.restart_unconfirmed = i != 0;
    } else if (key == "stick_dead_zone") {
        v.stick_dead_zone = std::clamp(i, 0, StickDeadZoneMax);
    } else if (key == "renderer") {
        v.renderer = value == "shadps4" ? 1 : 0;
    } else if (key == "fps_limit") {
        v.fps_limit = VwGraphics::ParseFpsLimit(i);
    } else if (key == "unlock_true_zenoiran") {
        v.unlock_true_zenoiran = i != 0;
    } else if (key == "imperfect_battle_preview" || key == "battle_preview") {
        v.battle_preview = std::clamp(i, 0, 2);
    } else if (key == "battle_timer_freeze") {
        v.battle_timer_freeze = i != 0;
    } else {
        std::scoped_lock lock{text_mutex};
        extras[key] = value;
    }
}

} // namespace

std::string Text(const std::string& key) {
    std::scoped_lock lock{text_mutex};
    const auto it = texts.find(key);
    return it == texts.end() ? std::string{} : it->second;
}

void SetText(const std::string& key, const std::string& value) {
    std::scoped_lock lock{text_mutex};
    texts[key] = value;
}

Values& Get() {
    static Values values;
    return values;
}

void Load() {
    auto& v = Get();
    {
        std::scoped_lock lock{text_mutex};
        extras.clear();
    }
    if (FILE* file = std::fopen(Path(), "r")) {
        char line[1280];
        while (std::fgets(line, sizeof(line), file)) {
            std::string text{line};
            text.erase(text.find_last_not_of(" \t\r\n") + 1);
            const auto eq = text.find('=');
            if (text.empty() || text[0] == '#' || eq == std::string::npos) {
                continue;
            }
            Set(v, text.substr(0, eq), text.substr(eq + 1));
        }
        std::fclose(file);
        std::printf("Settings: %s\n", Path());
    }
    // Environment overrides (scripts, A/B tests).
    const std::pair<const char*, const char*> env_keys[] = {
        {"VW_FSR1", "fsr1"}, {"VW_ANIME4K", "anime4k"}, {"VW_RCAS", "rcas"},
        {"VW_STICK_DEAD_ZONE", "stick_dead_zone"}, {"VW_VSYNC", "vsync"},
        {"VW_ASPECT_RATIO", "aspect_ratio"},
        {"VW_SCREEN_FIT", "screen_fit"},
        {"VW_UNLOCK_TRUE_ZENOIRAN", "unlock_true_zenoiran"},
        {"VW_BATTLE_PREVIEW", "battle_preview"},
        {"VW_BATTLE_TIMER_FREEZE", "battle_timer_freeze"},
    };
    for (const auto& [env, key] : env_keys) {
        if (const char* value = std::getenv(env); value && value[0]) {
            Set(v, key, value);
        }
    }
    SyncTrueZenoiran();
    SyncBattlePreview();
    SyncBattleTimer();
#ifdef __ANDROID__
    v.startup_reduced_effects = v.reduced_effects;
#endif
    v.startup_render_resolution = v.render_resolution;
    v.startup_aspect_ratio = v.aspect_ratio;
    v.startup_text_language = v.text_language;
    v.startup_renderer = v.renderer;
}

bool GraphicsNeedRestart() {
    const auto& v = Get();
#ifdef __ANDROID__
    if (v.reduced_effects != v.startup_reduced_effects) return true;
#endif
    return v.render_resolution != v.startup_render_resolution || v.aspect_ratio != v.startup_aspect_ratio ||
           v.text_language != v.startup_text_language || v.renderer != v.startup_renderer;
}

// Written beside vw.ini, then renamed over it: a crash or a suspend while writing kept an empty
// or cut-off vw.ini, and every setting went back to its default.
void Save() {
    static std::mutex save_mutex; // the overlay and the game's Options screen both save
    std::scoped_lock save_lock{save_mutex};
    const auto& v = Get();
    const std::string temp = std::string(Path()) + ".tmp";
    FILE* file = std::fopen(temp.c_str(), "w");
    if (!file) {
        std::printf("Settings: cannot write %s\n", temp.c_str());
        return;
    }
    std::fprintf(file, "# vw settings (in-game menu: Insert / R3+L2)\nshow_fps=%d\ncheck_updates=%d\n",
                 int(v.show_fps.load()), int(v.check_updates.load()));
    std::fprintf(file,
                 "overlay_fps=%d\noverlay_frametime=%d\noverlay_resolution=%d\noverlay_gpu=%d\n"
                 "overlay_cpu=%d\noverlay_ram=%d\noverlay_vram=%d\noverlay_scale=%d\noverlay_corner=%d\n"
                 "overlay_opacity=%d\noverlay_layout=%d\nmenu_tab=%d\n",
                 int(v.overlay_items >> 0 & 1), int(v.overlay_items >> 1 & 1), int(v.overlay_items >> 2 & 1),
                 int(v.overlay_items >> 3 & 1), int(v.overlay_items >> 4 & 1), int(v.overlay_items >> 5 & 1),
                 int(v.overlay_items >> 6 & 1), v.overlay_scale.load(), v.overlay_corner.load(),
                 v.overlay_opacity.load(), v.overlay_layout.load(), v.menu_tab.load());
#ifdef __ANDROID__
    std::fprintf(file, "touch_controls=%d\ntouch_opacity=%d\ntouch_scale=%d\n",
                 int(v.touch_controls.load()), v.touch_opacity.load(), v.touch_scale.load());
    std::fprintf(file, "adaptive_thermal=%d\n", int(v.adaptive_thermal.load()));
    std::fprintf(file, "reduced_effects=%d\n", int(v.reduced_effects.load()));
#endif
    std::fprintf(file,
                 "display_mode=%s\nwindow_size=%s\nscreen_fit=%s\nvsync=%d\nfps_limit=%d\n"
                 "fsr1=%d\nanime4k=%d\nrcas=%d\nrcas_strength=%d\n"
                 "render_resolution=%s\naspect_ratio=%s\n"
                 "text_language=%s\nrestart_unconfirmed=%d\nstick_dead_zone=%d\n",
                 VwGraphics::DisplayModeKeys[std::clamp(v.display_mode.load(), 0, 2)].data(),
                 VwGraphics::WindowSizes[std::clamp(v.window_size.load(), 0,
                                                    int(VwGraphics::WindowSizes.size()) - 1)]
                     .data(),
                 VwGraphics::ScreenFitKeys[std::clamp(v.screen_fit.load(), 0,
                                                      int(VwGraphics::ScreenFitKeys.size()) - 1)]
                     .data(),
                 int(v.vsync.load()), v.fps_limit.load(),
                 int(v.fsr1.load()), v.anime4k.load(), int(v.rcas.load()), v.rcas_strength.load(),
                 VwGraphics::Resolutions[std::clamp(v.render_resolution.load(), 0,
                                                      int(VwGraphics::Resolutions.size()) - 1)]
                     .data(),
                 VwGraphics::AspectRatios[std::clamp(v.aspect_ratio.load(), 0,
                                                       int(VwGraphics::AspectRatios.size()) - 1)]
                     .data(),
                 VwGraphics::TextLanguages[std::clamp(v.text_language.load(), 0,
                                                        int(VwGraphics::TextLanguages.size()) - 1)]
                     .data(),
                 int(v.restart_unconfirmed.load()), v.stick_dead_zone.load());
    std::fprintf(file, "renderer=%s\nunlock_true_zenoiran=%d\nbattle_preview=%d\nbattle_timer_freeze=%d\n",
                 v.renderer.load() == 1 ? "shadps4" : "native",
                 int(v.unlock_true_zenoiran.load()),
                 v.battle_preview.load(),
                 int(v.battle_timer_freeze.load()));
    SyncTrueZenoiran();
    SyncBattlePreview();
    SyncBattleTimer();
    {
        std::scoped_lock lock{text_mutex};
        for (const char* key : TextKeys) {
            if (const auto it = texts.find(key); it != texts.end() && !it->second.empty()) {
                std::fprintf(file, "%s=%s\n", key, it->second.c_str());
            }
        }
        for (const auto& [key, value] : extras) {
            std::fprintf(file, "%s=%s\n", key.c_str(), value.c_str());
        }
    }
    const bool written = !std::ferror(file);
    if (std::fclose(file) != 0 || !written) {
        std::printf("Settings: cannot write %s\n", temp.c_str());
        std::remove(temp.c_str());
        return;
    }
    std::error_code error;
    std::filesystem::rename(temp, Path(), error);
    if (error) {
        std::printf("Settings: cannot replace %s (%s)\n", Path(), error.message().c_str());
        std::remove(temp.c_str());
    }
}

} // namespace VwSettings

// The rows the game's Options screen shows (vwgpu.h, src/unicorn_native_settings.h).
namespace {

namespace G = VwGraphics;

enum Row {
    Heading, DisplayMode, Vsync, Resolution, AspectRatio, Fsr1, Sharpening, SharpeningStrength, ButtonIcons,
    StickDeadZone, Overlay, RowCount
};

constexpr const char* DisplayModes[] = {"Windowed", "Borderless", "Fullscreen"};
constexpr const char* ResolutionNames[] = {"1080p (native)", "720p", "900p", "1800p (supersampling)",
                                           "4K (supersampling)",
#ifdef __ANDROID__
                                           "540p (lower resolution)",
#endif
};
constexpr const char* IconKeys[] = {"auto", "playstation", "xbox", "nintendo"};
constexpr const char* IconNames[] = {"Auto", "PlayStation", "Xbox", "Nintendo"};
constexpr const char* AspectNames[] = {"16:9", "21:9 (ultrawide)", "32:9 (super ultrawide)", "16:10 (Steam Deck)"};
static_assert(std::size(ResolutionNames) == G::Resolutions.size());
static_assert(std::size(AspectNames) == G::AspectRatios.size());

const VwgpuSettingRow Rows[RowCount] = {
    {"PC", nullptr, VWGPU_ROW_SECTION, 0, nullptr, 0, 0, 0, 0, nullptr},
    {"Display Mode", "Plays in a window, a borderless window or exclusive fullscreen.", VWGPU_ROW_CHOICE,
     int(std::size(DisplayModes)), DisplayModes, float(G::Windowed), 0, 0, 0, nullptr},
    {"VSync", "Waits for the monitor: no tearing, slightly more input delay.", VWGPU_ROW_SWITCH, 0, nullptr, 1, 0,
     0, 0, nullptr},
    {"Render Resolution",
     "The size the game is drawn at: lower is faster, higher is sharper.\nAbove 1080p it supersamples: drawn "
     "larger and averaged down, for smooth edges.\nTakes effect the next time the game "
     "starts.",
     VWGPU_ROW_CHOICE, int(std::size(ResolutionNames)), ResolutionNames, 0, 0, 0, 0, nullptr},
    {"Aspect Ratio",
     "Experimental. Wider than 16:9 shows more of the scene at the sides, for an ultrawide monitor; "
     "menus stay 16:9 in the middle.\nTakes effect the next time the game starts.",
     VWGPU_ROW_CHOICE, int(std::size(AspectNames)), AspectNames, 0, 0, 0, 0, nullptr},
    {"FSR 1 Upscaling", "Upscales a render resolution smaller than the window with AMD FSR 1.", VWGPU_ROW_SWITCH,
     0, nullptr, 0, 0, 0, 0, nullptr},
    {"Sharpening", "Sharpens the final image.", VWGPU_ROW_SWITCH, 0, nullptr, VwSettings::DefaultSharpening, 0, 0, 0, nullptr},
    {"Sharpening Strength", "How strong the sharpening is.\n(Range: 0% to 100%)", VWGPU_ROW_SLIDER, 0, nullptr, 75,
     0, 100, 1, "%.0f%%"},
    {"Button Icons", "The button icons in prompts.\nAuto follows the controller in use.", VWGPU_ROW_CHOICE,
     int(std::size(IconNames)), IconNames, 0, 0, 0, 0, nullptr},
    {"Stick Dead Zone",
     "How far a stick moves before the game sees it.\nRaise it if the cursor or camera drifts by itself.\n"
     "(Range: 0% to 40%)",
     VWGPU_ROW_SLIDER, 0, nullptr, 15, 0, float(VwSettings::StickDeadZoneMax), 1, "%.0f%%"},
    {"Performance Overlay",
     "Shows the frame rate and other measurements in a corner.\nMore settings: Insert or R3+L2.", VWGPU_ROW_SWITCH, 0,
     nullptr, 0, 0, 0, 0, nullptr},
};

int IconIndex() {
    const std::string key = VwSettings::Text("button_icons");
    for (int i = 1; i < int(std::size(IconKeys)); ++i) {
        if (key == IconKeys[i]) return i;
    }
    return 0;
}

} // namespace

static std::atomic<uint32_t*> true_zenoiran_slot{nullptr};
static std::atomic<uint32_t*> battle_preview_slot{nullptr};
static std::atomic<uint32_t*> battle_timer_slot{nullptr};

namespace VwSettings {
void SyncTrueZenoiran() {
    if (uint32_t* slot = true_zenoiran_slot.load(std::memory_order_acquire)) {
        const uint32_t val = Get().unlock_true_zenoiran.load(std::memory_order_relaxed) ? 5u : 4u;
        __atomic_store_n(slot, val, __ATOMIC_RELEASE);
    }
}
void SyncBattlePreview() {
    if (uint32_t* slot = battle_preview_slot.load(std::memory_order_acquire)) {
        const int mode = Get().battle_preview.load(std::memory_order_relaxed);
        const uint32_t val = (mode >= 0 && mode <= 2) ? uint32_t(mode) : 0u;
        __atomic_store_n(slot, val, __ATOMIC_RELEASE);
    }
}
void SyncBattleTimer() {
    if (uint32_t* slot = battle_timer_slot.load(std::memory_order_acquire)) {
        const uint32_t val = Get().battle_timer_freeze.load(std::memory_order_relaxed) ? 1u : 0u;
        __atomic_store_n(slot, val, __ATOMIC_RELEASE);
    }
}
} // namespace VwSettings

extern "C" int vwgpu_stick_dead_zone(void) {
    return VwSettings::Get().stick_dead_zone.load();
}

extern "C" int vwgpu_unlock_true_zenoiran(void) {
    return VwSettings::Get().unlock_true_zenoiran.load() ? 1 : 0;
}

extern "C" void vwgpu_register_true_zenoiran_slot(uint32_t* slot) {
    true_zenoiran_slot.store(slot, std::memory_order_release);
    VwSettings::SyncTrueZenoiran();
}

extern "C" int vwgpu_imperfect_battle_preview(void) {
    return VwSettings::Get().battle_preview.load();
}

extern "C" void vwgpu_register_battle_preview_slot(uint32_t* slot) {
    battle_preview_slot.store(slot, std::memory_order_release);
    VwSettings::SyncBattlePreview();
}

extern "C" int vwgpu_battle_timer_freeze(void) {
    return VwSettings::Get().battle_timer_freeze.load() ? 1 : 0;
}

extern "C" void vwgpu_register_battle_timer_slot(uint32_t* slot) {
    battle_timer_slot.store(slot, std::memory_order_release);
    VwSettings::SyncBattleTimer();
}

extern "C" int vwgpu_setting_rows(const VwgpuSettingRow** rows) {
    if (rows) *rows = Rows;
    return RowCount;
}

extern "C" float vwgpu_setting_value(int row) {
    const auto& v = VwSettings::Get();
    switch (row) {
    case DisplayMode: return float(v.display_mode.load());
    case Vsync: return v.vsync ? 1.0f : 0.0f;
    case Resolution: return float(v.render_resolution.load());
    case AspectRatio: return float(v.aspect_ratio.load());
    case Fsr1: return v.fsr1 ? 1.0f : 0.0f;
    case Sharpening: return v.rcas ? 1.0f : 0.0f;
    case SharpeningStrength: return float(v.rcas_strength.load());
    case ButtonIcons: return float(IconIndex());
    case StickDeadZone: return float(v.stick_dead_zone.load());
    case Overlay: return v.show_fps ? 1.0f : 0.0f;
    default: return 0.0f;
    }
}

extern "C" void vwgpu_setting_set(int row, float value) {
    if (row <= Heading || row >= RowCount || value != value) return;
    auto& v = VwSettings::Get();
    const auto& r = Rows[row];
    // The game moves sliders in float steps: round to the nearest whole value.
    const int i = int(value + (value < 0 ? -0.5f : 0.5f));
    const int choice = std::clamp(i, 0, std::max(r.count - 1, 0));
    switch (row) {
    case DisplayMode: v.display_mode = choice; break;
    case Vsync: v.vsync = i != 0; break;
    case Resolution: v.render_resolution = choice; break;
    case AspectRatio: v.aspect_ratio = choice; break;
    case Fsr1: v.fsr1 = i != 0; break;
    case Sharpening: v.rcas = i != 0; break;
    case SharpeningStrength: v.rcas_strength = std::clamp(i, int(r.min), int(r.max)); break;
    case ButtonIcons: VwSettings::SetText("button_icons", choice ? IconKeys[choice] : ""); break;
    case StickDeadZone: v.stick_dead_zone = std::clamp(i, int(r.min), int(r.max)); break;
    case Overlay: v.show_fps = i != 0; break;
    }
    VwSettings::Save();
}
