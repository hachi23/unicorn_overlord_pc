// SPDX-License-Identifier: GPL-2.0-or-later
#include "vw_settings.h"
#include "vw_graphics.h"
#include "../vwgpu.h"

#include <algorithm>
#include <array>
#include <charconv>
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

// Owned by the presenter after Load. Never confirm a new restart request
// using frames from the process that requested it.
unsigned confirmation_frames;
std::mutex text_mutex;
std::map<std::string, std::string> texts; // key_map, pad_map, button_icons
// Keys this build does not know (the other renderer's settings): written back unchanged.
std::map<std::string, std::string> extras;
constexpr const char* TextKeys[] = {"key_map", "pad_map", "button_icons"};

struct PadEntry {
    bool enabled;
    VwPadTuning tuning;
};
std::map<std::string, PadEntry> pad_profiles;
std::string pad_guid, pad_name;
std::atomic<uint64_t> pad_revision{0};
// Empty overrides explicitly restore the factory layout, even with a custom shared layout.
std::map<std::string, std::string> pad_bindings;
std::map<std::string, int> pad_feedback;

bool ValidGuid(std::string_view id) {
    return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == id.npos &&
           id.find_first_not_of('0') != id.npos;
}

VwPadTuning SharedPad() {
    const auto& v = Get();
    return {v.stick_dead_zone.load(), v.right_stick_dead_zone.load(), v.left_stick_curve.load(),
            v.right_stick_curve.load(), v.trigger_threshold.load()};
}

// Only called under text_mutex. A controller without a profile needs no entry.
PadEntry* ActivePad() {
    const auto it = pad_profiles.find(pad_guid);
    return it != pad_profiles.end() && it->second.enabled ? &it->second : nullptr;
}

bool ParsePad(std::string_view input, PadEntry& entry) {
    int fields[6];
    for (int i = 0; i < 6; ++i) {
        const auto end = input.data() + input.size();
        const auto [next, error] = std::from_chars(input.data(), end, fields[i]);
        if (error != std::errc{} || (i == 5 ? next != end : next == end || *next != ',')) return false;
        if (i < 5) input.remove_prefix(next - input.data() + 1);
    }
    const auto [enabled, left, right, x, y, threshold] = fields;
    if ((enabled != 0 && enabled != 1) || left < 0 || left > StickDeadZoneMax ||
        right < -1 || right > StickDeadZoneMax || x < -100 || x > 100 || y < -100 || y > 100 ||
        threshold < 1 || threshold > 100) return false;
    entry = {enabled == 1, {left, right, x, y, threshold}};
    return true;
}

void Set(Values& v, const std::string& key, const std::string& value) {
    for (const char* text_key : TextKeys) {
        if (key == text_key) {
            std::scoped_lock lock{text_mutex};
            texts[key] = value;
            return;
        }
    }
    constexpr std::string_view feedback = "pad_feedback_";
    if (key.starts_with(feedback) || key == "menu_feedback") {
        int strength = 0;
        const auto end = value.data() + value.size();
        const auto [next, error] = std::from_chars(value.data(), end, strength);
        if (error != std::errc{} || next != end || strength < 0 || strength > 100) return;
        if (key == "menu_feedback") {
            v.menu_feedback = strength;
        } else if (const auto guid = key.substr(feedback.size()); ValidGuid(guid)) {
            std::scoped_lock lock{text_mutex};
            pad_feedback[guid] = strength;
        }
        return;
    }
    constexpr std::string_view bindings = "pad_bindings_";
    if (key.starts_with(bindings)) {
        const auto guid = key.substr(bindings.size());
        if (ValidGuid(guid) && value.size() < 1024) {
            std::scoped_lock lock{text_mutex};
            pad_bindings[guid] = value;
        }
        return;
    }
    constexpr std::string_view prefix = "pad_profile_";
    if (key.starts_with(prefix)) {
        const auto guid = key.substr(prefix.size());
        PadEntry entry{};
        if (ValidGuid(guid) && ParsePad(value, entry)) {
            std::scoped_lock lock{text_mutex};
            pad_profiles[guid] = entry;
        }
        return;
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
        v.menu_tab = i >= 0 && i <= 4 ? i : 0;
        return;
    }
    if (key == "show_fps") {
        v.show_fps = i != 0;
    } else if (key == "check_updates") {
        v.check_updates = value != "0";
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
    } else if (key == "right_stick_dead_zone") {
        v.right_stick_dead_zone = std::clamp(i, -1, StickDeadZoneMax);
    } else if (key == "left_stick_curve") {
        v.left_stick_curve = std::clamp(i, -100, 100);
    } else if (key == "right_stick_curve") {
        v.right_stick_curve = std::clamp(i, -100, 100);
    } else if (key == "fast_forward_toggle") {
        v.fast_forward_toggle = i != 0;
    } else if (key == "vibration_enabled") {
        v.vibration_enabled = i != 0;
    } else if (key == "map_mouse_speed") {
        v.map_mouse_speed = std::clamp(i, 0, 300);
    } else if (key == "trigger_threshold") {
        v.trigger_threshold = std::clamp(i, 1, 100);
    } else if (key == "renderer") {
        v.renderer = value == "shadps4" ? 1 : 0;
    } else if (key == "fps_limit") {
        v.fps_limit = VwGraphics::ParseFpsLimit(i);
    } else if (key == "sdr_dither") {
        v.sdr_dither = i != 0;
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
    if (key == "pad_map" && ActivePad()) {
        const auto it = pad_bindings.find(pad_guid);
        if (it != pad_bindings.end()) return it->second;
    }
    const auto it = texts.find(key);
    return it == texts.end() ? std::string{} : it->second;
}

void SetText(const std::string& key, const std::string& value) {
    std::scoped_lock lock{text_mutex};
    texts[key] = value;
}

bool SetPadMap(uint64_t revision, const std::string& spec) {
    std::scoped_lock lock{text_mutex};
    if (revision != pad_revision.load()) {
        // Discard a remap interrupted by a device change and refresh the live binding table.
        ++pad_revision;
        return false;
    }
    if (ActivePad()) pad_bindings[pad_guid] = spec;
    else texts["pad_map"] = spec;
    return true;
}

Values& Get() {
    static Values values;
    return values;
}

void SelectPad(const char* guid, const char* name) {
    std::scoped_lock lock{text_mutex};
    pad_guid = guid && ValidGuid(guid) ? guid : "";
    pad_name = name ? name : "Controller";
    ++pad_revision;
    if (!pad_guid.empty())
        std::printf("Settings: %s stick and trigger settings selected\n", ActivePad() ? "controller-specific" : "shared");
}

PadProfile CurrentPad() {
    std::scoped_lock lock{text_mutex};
    const auto* active = ActivePad();
    const auto it = pad_feedback.find(pad_guid);
    const int feedback = active && it != pad_feedback.end() ? it->second : Get().menu_feedback.load();
    return {pad_guid, pad_name, active != nullptr, feedback, active ? active->tuning : SharedPad()};
}

bool UseCustomPad(const std::string& guid, bool enabled) {
    std::scoped_lock lock{text_mutex};
    if (guid.empty() || guid != pad_guid) return false;
    auto& profile = pad_profiles.try_emplace(guid, PadEntry{enabled, SharedPad()}).first->second;
    if (enabled) {
        pad_bindings.try_emplace(guid, texts["pad_map"]);
        pad_feedback.try_emplace(guid, Get().menu_feedback.load());
    }
    profile.enabled = enabled;
    ++pad_revision;
    return true;
}

bool EditPad(const PadProfile& profile) {
    std::scoped_lock lock{text_mutex};
    auto* active = ActivePad();
    // Do not apply edits from an overlay drawn before a hot swap.
    if (profile.guid != pad_guid || profile.custom != (active != nullptr)) return false;
    const auto& t = profile.tuning;
    if (active) {
        active->tuning = t;
        pad_feedback[pad_guid] = profile.menu_feedback;
    } else {
        auto& v = Get();
        v.menu_feedback = profile.menu_feedback;
        v.stick_dead_zone = t.left_zone;
        v.right_stick_dead_zone = t.right_zone;
        v.left_stick_curve = t.left_curve;
        v.right_stick_curve = t.right_curve;
        v.trigger_threshold = t.trigger_threshold;
    }
    return true;
}

void Load() {
    auto& v = Get();
    {
        std::scoped_lock lock{text_mutex};
        extras.clear();
        pad_profiles.clear();
        pad_bindings.clear();
        pad_feedback.clear();
        texts.erase("pad_map");
        ++pad_revision;
    }
    const auto enabled = [](const char* key) {
        const char* value = std::getenv(key);
        return value && !std::strcmp(value, "1");
    };
    v.fast_forward_toggle = false;
    v.configured_fast_forward_toggle = false;
    v.loaded_fast_forward_toggle.store(0, std::memory_order_relaxed);
    v.sdr_dither = false;
    v.configured_sdr_dither = false;
    v.loaded_sdr_dither.store(0, std::memory_order_relaxed);
    v.unlock_true_zenoiran = false;
    v.configured_unlock_true_zenoiran = false;
    v.loaded_unlock_true_zenoiran.store(0, std::memory_order_relaxed);
    v.battle_preview = 0;
    v.configured_battle_preview = 0;
    v.loaded_battle_preview.store(0, std::memory_order_relaxed);
    v.battle_timer_freeze = false;
    v.configured_battle_timer_freeze = false;
    v.loaded_battle_timer_freeze.store(0, std::memory_order_relaxed);
    v.deck = enabled("VW_DECK");
    if (v.deck) {
        v.render_resolution = VwGraphics::ParseResolution("720p");
        v.aspect_ratio = VwGraphics::ParseAspectRatio("16:10");
        v.display_mode = VwGraphics::Borderless;
        v.vsync = false;
    }
    if (FILE* file = std::fopen(Path(), "r")) {
        char line[1280];
        while (std::fgets(line, sizeof(line), file)) {
            std::string text{line};
            text.erase(text.find_last_not_of(" \t\r\n") + 1);
            text.erase(0, text.find_first_not_of(" \t"));
            const auto eq = text.find('=');
            if (text.empty() || text[0] == '#' || eq == std::string::npos) {
                continue;
            }
            auto key = text.substr(0, eq);
            key.erase(key.find_last_not_of(" \t") + 1);
            auto value = text.substr(eq + 1);
            value.erase(0, value.find_first_not_of(" \t"));
            if (!key.empty()) Set(v, key, value);
        }
        std::fclose(file);
        std::printf("Settings: %s\n", Path());
    }
    v.configured_fast_forward_toggle = v.fast_forward_toggle.load();
    v.configured_sdr_dither = v.sdr_dither.load();
    v.configured_unlock_true_zenoiran = v.unlock_true_zenoiran.load();
    v.configured_battle_preview = v.battle_preview.load();
    v.configured_battle_timer_freeze = v.battle_timer_freeze.load();
    // Environment overrides (scripts, A/B tests).
    const std::pair<const char*, const char*> env_keys[] = {
        {"VW_FAST_FORWARD_TOGGLE", "fast_forward_toggle"},
        {"VW_SDR_DITHER", "sdr_dither"},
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
    v.loaded_fast_forward_toggle.store(int(v.fast_forward_toggle.load()), std::memory_order_relaxed);
    v.loaded_sdr_dither.store(int(v.sdr_dither.load()), std::memory_order_relaxed);
    v.loaded_unlock_true_zenoiran.store(int(v.unlock_true_zenoiran.load()), std::memory_order_relaxed);
    v.loaded_battle_preview.store(v.battle_preview.load(), std::memory_order_relaxed);
    v.loaded_battle_timer_freeze.store(int(v.battle_timer_freeze.load()), std::memory_order_relaxed);
    SyncTrueZenoiran();
    SyncBattlePreview();
    SyncBattleTimer();
    v.startup_render_resolution = v.render_resolution;
    v.startup_aspect_ratio = v.aspect_ratio;
    v.startup_text_language = v.text_language;
    v.startup_renderer = v.renderer;
    confirmation_frames = v.restart_unconfirmed ? 600 : 0;
}

void NotePresentedFrame() {
    if (!confirmation_frames || --confirmation_frames) return;
    Get().restart_unconfirmed = false;
    Save();
    std::puts("Settings: graphics options confirmed after restart");
}

bool GraphicsNeedRestart() {
    const auto& v = Get();
    return v.render_resolution != v.startup_render_resolution || v.aspect_ratio != v.startup_aspect_ratio ||
           v.text_language != v.startup_text_language || v.renderer != v.startup_renderer;
}

// Written beside vw.ini, then renamed over it: a crash or a suspend while writing kept an empty
// or cut-off vw.ini, and every setting went back to its default.
void Save() {
    static std::mutex save_mutex; // the overlay and the game's Options screen both save
    std::scoped_lock save_lock{save_mutex};
    auto& v = Get();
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
    std::fprintf(file, "vibration_enabled=%d\nmenu_feedback=%d\n", int(v.vibration_enabled.load()), v.menu_feedback.load());
    const bool cur_ff = v.fast_forward_toggle.load(std::memory_order_relaxed);
    const int loaded_ff = v.loaded_fast_forward_toggle.load(std::memory_order_relaxed);
    const bool save_ff = int(cur_ff) == loaded_ff ? v.configured_fast_forward_toggle : cur_ff;
    if (loaded_ff >= 0 && int(cur_ff) != loaded_ff)
        v.loaded_fast_forward_toggle.store(-1, std::memory_order_relaxed);
    std::fprintf(file, "fast_forward_toggle=%d\n", int(save_ff));
    std::fprintf(file, "map_mouse_speed=%d\n", v.map_mouse_speed.load());
    std::fprintf(file, "right_stick_dead_zone=%d\nleft_stick_curve=%d\nright_stick_curve=%d\ntrigger_threshold=%d\n",
                 v.right_stick_dead_zone.load(), v.left_stick_curve.load(), v.right_stick_curve.load(),
                 v.trigger_threshold.load());
    const bool cur_dither = v.sdr_dither.load(std::memory_order_relaxed);
    const int loaded_dither = v.loaded_sdr_dither.load(std::memory_order_relaxed);
    const bool save_dither = int(cur_dither) == loaded_dither ? v.configured_sdr_dither : cur_dither;
    if (loaded_dither >= 0 && int(cur_dither) != loaded_dither)
        v.loaded_sdr_dither.store(-1, std::memory_order_relaxed);
    const bool cur_tz = v.unlock_true_zenoiran.load(std::memory_order_relaxed);
    const bool save_tz = int(cur_tz) == v.loaded_unlock_true_zenoiran.load(std::memory_order_relaxed)
        ? v.configured_unlock_true_zenoiran : cur_tz;
    const int cur_bp = v.battle_preview.load(std::memory_order_relaxed);
    const int save_bp = cur_bp == v.loaded_battle_preview.load(std::memory_order_relaxed)
        ? v.configured_battle_preview : cur_bp;
    const bool cur_bt = v.battle_timer_freeze.load(std::memory_order_relaxed);
    const bool save_bt = int(cur_bt) == v.loaded_battle_timer_freeze.load(std::memory_order_relaxed)
        ? v.configured_battle_timer_freeze : cur_bt;
    std::fprintf(file, "renderer=%s\nsdr_dither=%d\nunlock_true_zenoiran=%d\nbattle_preview=%d\nbattle_timer_freeze=%d\n",
                 v.renderer.load() == 1 ? "shadps4" : "native",
                 int(save_dither),
                 int(save_tz),
                 save_bp,
                 int(save_bt));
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
        for (const auto& [guid, profile] : pad_profiles) {
            const auto& t = profile.tuning;
            std::fprintf(file, "pad_profile_%s=%d,%d,%d,%d,%d,%d\n", guid.c_str(), int(profile.enabled),
                         t.left_zone, t.right_zone, t.left_curve, t.right_curve, t.trigger_threshold);
        }
        for (const auto& [guid, strength] : pad_feedback)
            std::fprintf(file, "pad_feedback_%s=%d\n", guid.c_str(), strength);
        for (const auto& [guid, spec] : pad_bindings) {
            std::fprintf(file, "pad_bindings_%s=%s\n", guid.c_str(), spec.c_str());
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
constexpr const char* IconKeys[] = {"auto", "playstation", "xbox", "nintendo"};
constexpr const char* IconNames[] = {"Auto", "PlayStation", "Xbox", "Nintendo"};
constexpr const char* AspectNames[] = {"16:9", "21:9 (ultrawide)", "32:9 (super ultrawide)", "16:10 (Steam Deck)"};
static_assert(std::size(AspectNames) == G::AspectRatios.size());

const VwgpuSettingRow Rows[RowCount] = {
    {"PC", nullptr, VWGPU_ROW_SECTION, 0, nullptr, 0, 0, 0, 0, nullptr},
    {"Display Mode", "Plays in a window, a borderless window or exclusive fullscreen.", VWGPU_ROW_CHOICE,
     int(std::size(DisplayModes)), DisplayModes, float(G::Windowed), 0, 0, 0, nullptr},
    {"VSync", "Waits for the monitor: no tearing, slightly more input delay.", VWGPU_ROW_SWITCH, 0, nullptr, 1, 0,
     0, 0, nullptr},
    {"Render Resolution",
     "Higher resolutions sharpen the image and use more GPU power. Eco lowers power use.\n"
     "Restart to apply. For frame limits, hold LT and click the right stick, or press Insert.",
     VWGPU_ROW_CHOICE, int(G::Resolutions.size()), G::ResolutionNames.data(), 0, 0, 0, 0, nullptr},
    {"Aspect Ratio",
     "16:10 shows more above and below. Ultrawide shows more on the sides. Restart to apply.",
     VWGPU_ROW_CHOICE, int(std::size(AspectNames)), AspectNames, 0, 0, 0, 0, nullptr},
    {"FSR 1 Upscaling", "Upscales a render resolution smaller than the window with AMD FSR 1.", VWGPU_ROW_SWITCH,
     0, nullptr, 0, 0, 0, 0, nullptr},
    {"Sharpening", "Sharpens the final image.", VWGPU_ROW_SWITCH, 0, nullptr, 1, 0, 0, 0, nullptr},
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

// The native menu retains these rows for the lifetime of the process.
// Keep base resolution labels independent of pending aspect ratio changes.
const VwgpuSettingRow* ActiveRows() {
    static const auto defaults = [] {
        auto rows = std::to_array(Rows);
        rows[DisplayMode].fallback = float(G::Borderless);
        rows[Vsync].fallback = 0;
        rows[Resolution].fallback = float(G::ParseResolution("720p"));
        rows[AspectRatio].fallback = float(G::ParseAspectRatio("16:10"));
        return rows;
    }();
    return VwSettings::Get().deck ? defaults.data() : Rows;
}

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
    auto& v = Get();
    const int cur = int(v.unlock_true_zenoiran.load(std::memory_order_relaxed));
    const int loaded = v.loaded_unlock_true_zenoiran.load(std::memory_order_relaxed);
    if (loaded >= 0 && cur != loaded)
        v.loaded_unlock_true_zenoiran.store(-1, std::memory_order_relaxed);
    if (uint32_t* slot = true_zenoiran_slot.load(std::memory_order_acquire)) {
        const uint32_t val = cur ? 5u : 4u;
        __atomic_store_n(slot, val, __ATOMIC_RELEASE);
    }
}
void SyncBattlePreview() {
    auto& v = Get();
    const int mode = v.battle_preview.load(std::memory_order_relaxed);
    const int loaded = v.loaded_battle_preview.load(std::memory_order_relaxed);
    if (loaded >= 0 && mode != loaded)
        v.loaded_battle_preview.store(-1, std::memory_order_relaxed);
    if (uint32_t* slot = battle_preview_slot.load(std::memory_order_acquire)) {
        const uint32_t val = (mode >= 0 && mode <= 2) ? uint32_t(mode) : 0u;
        __atomic_store_n(slot, val, __ATOMIC_RELEASE);
    }
}
void SyncBattleTimer() {
    auto& v = Get();
    const int cur = int(v.battle_timer_freeze.load(std::memory_order_relaxed));
    const int loaded = v.loaded_battle_timer_freeze.load(std::memory_order_relaxed);
    if (loaded >= 0 && cur != loaded)
        v.loaded_battle_timer_freeze.store(-1, std::memory_order_relaxed);
    if (uint32_t* slot = battle_timer_slot.load(std::memory_order_acquire)) {
        const uint32_t val = cur ? 1u : 0u;
        __atomic_store_n(slot, val, __ATOMIC_RELEASE);
    }
}
} // namespace VwSettings

extern "C" int vwgpu_map_mouse_speed(void) {
    return VwSettings::Get().map_mouse_speed.load();
}

extern "C" int vwgpu_fast_forward_toggle(void) {
    return VwSettings::Get().fast_forward_toggle.load();
}

extern "C" int vwgpu_vibration_enabled(void) {
    return VwSettings::Get().vibration_enabled.load();
}

extern "C" uint64_t vwgpu_pad_revision(void) {
    return VwSettings::pad_revision.load();
}

extern "C" void vwgpu_select_pad(const char* guid, const char* name) {
    VwSettings::SelectPad(guid, name);
}

extern "C" VwPadTuning vwgpu_pad_tuning(void) {
    std::scoped_lock lock{VwSettings::text_mutex};
    const auto* active = VwSettings::ActivePad();
    auto t = active ? active->tuning : VwSettings::SharedPad();
    if (t.right_zone < 0) t.right_zone = t.left_zone;
    return t;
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
    if (rows) *rows = ActiveRows();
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
    case StickDeadZone: return float(vwgpu_pad_tuning().left_zone);
    case Overlay: return v.show_fps ? 1.0f : 0.0f;
    default: return 0.0f;
    }
}

extern "C" void vwgpu_setting_set(int row, float value) {
    if (row <= Heading || row >= RowCount || value != value) return;
    auto& v = VwSettings::Get();
    const auto& r = ActiveRows()[row];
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
    case StickDeadZone: {
        auto profile = VwSettings::CurrentPad();
        profile.tuning.left_zone = std::clamp(i, int(r.min), int(r.max));
        VwSettings::EditPad(profile);
        break;
    }
    case Overlay: v.show_fps = i != 0; break;
    }
    VwSettings::Save();
}
