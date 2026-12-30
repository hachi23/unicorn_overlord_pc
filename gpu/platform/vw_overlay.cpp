// SPDX-License-Identifier: GPL-2.0-or-later
#include "vw_overlay.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include <SDL3/SDL.h>
#include "vw_settings.h"
#include "vw_graphics.h"
#include "vw_perf_stats.h"
#include "../vwgpu.h"

extern "C" {
void runtime_restart(void); // src/probe.c: starts run.py again, ends this process
void runtime_restart_with(const char* name); // the same with another command (VW_CHOOSE_GAME_COMMAND)
void runtime_pad_capture_mouse(void);
void runtime_pad_mouse_release(uint32_t mask);
// src/runtime_pad.c: button remapping (Controls tab).
int runtime_pad_matches(uint32_t id);
int runtime_pad_pulse(uint32_t id, int percent, int duration_ms);
int runtime_pad_button_count(void);
const char* runtime_pad_button_name(int i);
void runtime_pad_describe(int keyboard, int i, char* out, size_t size);
int runtime_pad_conflict(int keyboard, int i, int source);
void runtime_pad_bind(int keyboard, int i, int source);
void runtime_pad_reset(int keyboard);
void runtime_pad_spec(int keyboard, char* out, size_t size);
}
#include "imgui.h"
#include "imgui_internal.h" // RegisterUserTexture (save pictures)
#include "imgui_impl_vulkan.h"
#include "platform.h"

// DejaVu Sans (Cyrillic), embedded (third_party/fonts, Bitstream Vera license).
#ifdef _WIN32
asm(".section .rdata,\"dr\"\n"
    ".balign 16\n"
    ".global vw_font_ttf\n"
    "vw_font_ttf:\n"
    ".incbin \"" VW_FONT_PATH "\"\n"
    ".global vw_font_ttf_end\n"
    "vw_font_ttf_end:\n"
    ".text\n");
#else
asm(".section .rodata\n"
    ".balign 16\n"
    ".hidden vw_font_ttf\n"
    ".global vw_font_ttf\n"
    "vw_font_ttf:\n"
    ".incbin \"" VW_FONT_PATH "\"\n"
    ".hidden vw_font_ttf_end\n"
    ".global vw_font_ttf_end\n"
    "vw_font_ttf_end:\n"
    ".previous\n");
#endif
extern "C" const unsigned char vw_font_ttf[];
extern "C" const unsigned char vw_font_ttf_end[];

namespace VwOverlay {

namespace {

std::mutex imgui_mutex; // the ImGui context: window thread (input) and present thread
std::atomic<bool> initialized{false};
std::atomic<bool> menu_open{false};
bool r3_down = false, l2_down = false;
bool dirty = false; // settings changed while open: saved on close
int requested_tab = -1; // switch on the next frame (L1/R1, Q/E, menu opened)
// Keyboard legend (issue #50): the game's prompts show controller icons (Xbox letters when only
// a keyboard is used), so F1 shows which key presses each one. The first key press of a session
// shows a hint for it for a few seconds.
std::atomic<bool> key_legend_open{false};
std::chrono::steady_clock::time_point key_hint_until{};
bool key_hint_shown = false;

// Controls tab: the PS4 button waiting for a new key (keyboard) or pad button, -1 none.
int binding_button = -1;
bool binding_keyboard = false;
uint64_t binding_revision = 0;
// The game's text dialog (SetTextEntry), guarded by imgui_mutex.
std::atomic<bool> text_entry_active{false};
std::string text_entry_prompt, text_entry_text;
// The game's save list (sceSaveDataDialog): a choice made with the arrows/D-pad.
std::atomic<bool> choice_active{false};
std::string choice_title;
std::vector<std::string> choice_items;
int choice_index = 0;
std::atomic<int> choice_result{-1}; // -1 open, -2 cancelled, else the chosen index
// Save pictures: decoded by BeginChoice, made textures on the present thread (null = none).
// Closed lists' textures wait in choice_retired until the backend has destroyed them.
std::vector<VwPng::Image> choice_pictures;
std::vector<ImTextureData*> choice_textures, choice_retired;
std::atomic<bool> choice_retiring{false};
float base_scale = 1.0f;

// Present rate for the FPS counter.
std::chrono::steady_clock::time_point last_present{};
float last_frame_ms = 0.0f;
float frame_ms_avg = 0.0f;

bool pad_navigation = false;
int focus_tab = -1;
bool clear_binding = false;
// ImGui scrolls the viewport for analog stick events. Use the same focus
// movement as the D-pad, keeping both input sources independent on release.
unsigned directions[4]{};
void MenuPulse(SDL_JoystickID id) {
    static Uint64 last = 0;
    const Uint64 now = SDL_GetTicks();
    if ((last && now - last < 65) || !VwSettings::Get().vibration_enabled) return;
    const int strength = VwSettings::CurrentPad().menu_feedback;
    if (strength) {
        last = now;
        runtime_pad_pulse(id, strength, 32);
    }
}

void Direction(ImGuiKey key, unsigned source, bool down, SDL_JoystickID id) {
    auto& held = directions[key - ImGuiKey_GamepadDpadLeft];
    if (down && !held) MenuPulse(id);
    held = down ? held | source : held & ~source;
    ImGui::GetIO().AddKeyEvent(key, held != 0);
}
int pending_target = -1, pending_source = -1, conflict = -1;
bool pending_keyboard = false;

void SetOpen(bool value) {
    if (menu_open == value) {
        return;
    }
    if (!value) runtime_pad_capture_mouse();
    menu_open = value;
    ImGui::GetIO().MouseDrawCursor = value && !pad_navigation;
    binding_button = pending_target = -1;
    if (!value) {
        ImGui::GetIO().ClearEventsQueue();
        ImGui::GetIO().ClearInputKeys();
        ImGui::GetIO().ClearInputMouse();
        for (auto& held : directions) held = 0;
        clear_binding = false;
        focus_tab = -1;
    }
    if (value) {
        requested_tab = VwSettings::Get().menu_tab;
    }
    if (!value && dirty) {
        dirty = false;
        VwSettings::Save();
    }
}

ImGuiKey KeyFromSdl(SDL_Keycode key) {
    switch (key) {
    case SDLK_TAB: return ImGuiKey_Tab;
    case SDLK_LEFT: return ImGuiKey_LeftArrow;
    case SDLK_RIGHT: return ImGuiKey_RightArrow;
    case SDLK_UP: return ImGuiKey_UpArrow;
    case SDLK_DOWN: return ImGuiKey_DownArrow;
    case SDLK_PAGEUP: return ImGuiKey_PageUp;
    case SDLK_PAGEDOWN: return ImGuiKey_PageDown;
    case SDLK_HOME: return ImGuiKey_Home;
    case SDLK_END: return ImGuiKey_End;
    case SDLK_DELETE: return ImGuiKey_Delete;
    case SDLK_BACKSPACE: return ImGuiKey_Backspace;
    case SDLK_SPACE: return ImGuiKey_Space;
    case SDLK_RETURN: return ImGuiKey_Enter;
    case SDLK_KP_ENTER: return ImGuiKey_KeypadEnter;
    case SDLK_ESCAPE: return ImGuiKey_Escape;
    case SDLK_Q: return ImGuiKey_Q;
    case SDLK_E: return ImGuiKey_E;
    case SDLK_LCTRL: return ImGuiKey_LeftCtrl;
    case SDLK_RCTRL: return ImGuiKey_RightCtrl;
    case SDLK_LSHIFT: return ImGuiKey_LeftShift;
    case SDLK_RSHIFT: return ImGuiKey_RightShift;
    case SDLK_LALT: return ImGuiKey_LeftAlt;
    case SDLK_RALT: return ImGuiKey_RightAlt;
    default: return ImGuiKey_None;
    }
}

ImGuiKey KeyFromGamepad(u8 button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return ImGuiKey_GamepadFaceDown;
    case SDL_GAMEPAD_BUTTON_EAST: return ImGuiKey_GamepadFaceRight;
    case SDL_GAMEPAD_BUTTON_WEST: return ImGuiKey_GamepadFaceLeft;
    case SDL_GAMEPAD_BUTTON_NORTH: return ImGuiKey_GamepadFaceUp;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return ImGuiKey_GamepadDpadUp;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ImGuiKey_GamepadDpadDown;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ImGuiKey_GamepadDpadLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ImGuiKey_GamepadDpadRight;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return ImGuiKey_GamepadL1;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return ImGuiKey_GamepadR1;
    case SDL_GAMEPAD_BUTTON_START: return ImGuiKey_GamepadStart;
    case SDL_GAMEPAD_BUTTON_BACK: return ImGuiKey_GamepadBack;
    default: return ImGuiKey_None;
    }
}

float PixelDensity(SDL_WindowID id) {
    SDL_Window* window = SDL_GetWindowFromID(id);
    const float density = window ? SDL_GetWindowPixelDensity(window) : 1.0f;
    return density > 0.0f ? density : 1.0f;
}

// Marks the settings dirty when a widget changed them.
template <typename T>
void Store(std::atomic<T>& target, T value, bool changed) {
    if (changed) {
        target = value;
        dirty = true;
    }
}

void Checkbox(const char* label, std::atomic<bool>& value) {
    bool v = value;
    const bool changed = ImGui::Checkbox(label, &v);
    Store(value, v, changed);
}

// A combo over `count` labels storing an index or a value from `values`.
void Choice(const char* label, std::atomic<int>& target, const char* const* labels, const int* values,
            int count) {
    int current = 0;
    for (int i = 0; i < count; ++i) {
        if ((values ? values[i] : i) == target.load()) current = i;
    }
    if (ImGui::Combo(label, &current, labels, count)) {
        Store(target, values ? values[current] : current, true);
    }
}

// The note for the item under the mouse or the gamepad/keyboard focus, shown in the footer.
const char* footer_help = nullptr;

void Help(const char* text) {
    if (text && (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) || ImGui::IsItemFocused())) {
        footer_help = text;
    }
}

// Two-column rows: the name on the left, the control on the right.
bool BeginRows(const char* id) {
    if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
        return false;
    }
    ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch, 0.52f);
    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 0.48f);
    return true;
}

void Row(const char* label) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::PushID(label);
}

void CheckRow(const char* label, std::atomic<bool>& value, const char* help = nullptr) {
    Row(label);
    Checkbox("##value", value);
    Help(help);
    ImGui::PopID();
}

void ChoiceRow(const char* label, std::atomic<int>& target, const char* const* labels, const int* values,
               int count, const char* help = nullptr) {
    Row(label);
    Choice("##value", target, labels, values, count);
    Help(help);
    ImGui::PopID();
}

void InfoRow(const char* label, const char* text) {
    Row(label);
    ImGui::TextDisabled("%s", text);
    ImGui::PopID();
}

void SliderRow(const char* label, std::atomic<int>& value, int lo, int hi, const char* format, const char* help) {
    Row(label);
    int v = value;
    if (ImGui::SliderInt("##value", &v, lo, hi, format, ImGuiSliderFlags_AlwaysClamp)) {
        Store(value, std::clamp(v, lo, hi), true);
    }
    Help(help);
    ImGui::PopID();
}

// The performance overlay's text with the current settings (also the menu's preview).
std::string OverlayText() {
    namespace P = VwPerfStats;
    const auto& s = VwSettings::Get();
    const unsigned items = s.overlay_items;
    if ((items & (P::Gpu | P::Cpu | P::Ram | P::Vram)) && initialized) {
        P::Start();
    }
    P::Sample sample = P::Latest();
    sample.fps = frame_ms_avg > 0.0f ? 1000.0f / frame_ms_avg : 0.0f;
    sample.frame_ms = frame_ms_avg;
    if (s.image_width > 0) {
        sample.resolution = std::to_string(s.image_width.load()) + "x" + std::to_string(s.image_height.load());
    }
    return P::Format(sample, items, s.overlay_layout == 0);
}

void Section(const char* name) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(.97f,.83f,.56f,1));
    ImGui::SeparatorText(name);
    ImGui::PopStyleColor();
}

// The presentation thread owns both this bounded history and the menu.
constexpr int HistorySize = 180;
float intervals[HistorySize]{};
int sample_count = 0, write_index = 0;

void FrameHistory() {
    if (!sample_count) return;
    Section("Frame pacing");
    const float average = frame_ms_avg;
    const float peak = *std::max_element(intervals, intervals + sample_count);
    ImGui::TextDisabled("Last %d frames", sample_count);
    ImGui::SameLine();
    ImGui::Text("     %.2f ms smoothed      /      %.2f ms peak", average, peak);
    const auto start = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x, height = 114 * base_scale;
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(start, ImVec2(start.x+width,start.y+height), IM_COL32(16,40,53,255), 5);
    const float top = std::max(36.0f, peak * 1.1f);
    const auto y = [&](float ms) { return start.y + height * (1.0f - ms / top); };
    for (float ms : {1000.f/30, 1000.f/60}) {
        draw->AddLine(ImVec2(start.x,y(ms)), ImVec2(start.x+width,y(ms)), IM_COL32(70,104,113,235));
    }
    const int first = sample_count == HistorySize ? write_index : 0;
    const float step = width / HistorySize;
    for (int i = 0; i < sample_count; ++i) {
        const float ms = intervals[(first+i) % HistorySize];
        const float x = start.x + (HistorySize - sample_count + i) * step;
        draw->AddRectFilled(ImVec2(x,y(ms)), ImVec2(x+step-0.5f,start.y+height),
                            ms > 25 ? IM_COL32(244,190,112,255) : IM_COL32(67,170,159,255));
    }
    ImGui::Dummy(ImVec2(width,height));
    ImGui::TextDisabled("Lower is better. Gold marks intervals above 25 ms.");
}

void ImageTab() {
    namespace G = VwGraphics;
    auto& s = VwSettings::Get();
    Section("Display");
    if (BeginRows("##display")) {
        ChoiceRow("Display mode", s.display_mode, G::DisplayModeNames.data(), nullptr, G::DisplayModeCount,
                  "Windowed, borderless window or exclusive fullscreen.");
        ChoiceRow("Screen fit", s.screen_fit, G::ScreenFitNames.data(), nullptr, G::ScreenFitCount,
                  "How the game fits a screen of another shape (such as 16:10): Fit keeps aspect with bars, "
                  "Stretch fills the whole screen without cropping.");
        ImGui::BeginDisabled(s.display_mode != G::Windowed);
        ChoiceRow("Window size", s.window_size, G::WindowSizeNames.data(), nullptr, int(G::WindowSizes.size()),
                  "The window's size in Windowed mode. Fit screen is the largest that fits your screen; a "
                  "larger size is shrunk to fit. The window can also be resized by dragging its edge.");
        ImGui::EndDisabled();
        CheckRow("VSync", s.vsync, "Waits for the monitor: no tearing, a little more input delay.");
        ImGui::EndTable();
    }
    const int iw = s.image_width, ih = s.image_height, ww = s.window_width, wh = s.window_height;
    const bool upscaling = iw < ww && ih < wh;
    const bool downscaling = iw > ww || ih > wh;
    const bool rcas_blocked = s.rcas && !s.rcas_applied;
    Section("Scaling and sharpening");
    if (BeginRows("##scaling")) {
        ChoiceRow("Anime4K", s.anime4k, G::Anime4kNames.data(), nullptr, G::Anime4kCount,
                  "Redraws the game's lines and art sharper. When the window is larger than the game's image "
                  "it also doubles the image, before FSR 1. Quality costs the most GPU time.");
        CheckRow("Upscale with FSR 1", s.fsr1,
                 "Enlarges a smaller game image to the window. For more FPS: Render resolution 720p + FSR 1.");
        ImGui::BeginDisabled(rcas_blocked);
        CheckRow("Sharpening (RCAS)", s.rcas,
                 rcas_blocked && downscaling ? "No effect: the game's image is larger than the window."
                 : rcas_blocked              ? "Needs FSR 1: the game's image is smaller than the window."
                                             : "Sharpens the final image.");
        ImGui::EndDisabled();
        ImGui::BeginDisabled(!s.rcas || rcas_blocked);
        SliderRow("Sharpening strength", s.rcas_strength, 0, 100, "%d%%", "How strong the sharpening is.");
        ImGui::EndDisabled();
        ImGui::EndTable();
    }
    Section("Information");
    if (BeginRows("##image_info")) {
        char text[96];
        std::snprintf(text, sizeof(text), "%d x %d", iw, ih);
        InfoRow("Game image", text);
        std::snprintf(text, sizeof(text), "%d x %d", ww, wh);
        InfoRow("Window", text);
        InfoRow("Anime4K", !s.anime4k ? "off" : s.anime4k_upscaled ? "restore and x2 upscale" : "restore");
        InfoRow("FSR 1", !s.fsr1                ? "off"
                         : s.anime4k_upscaled   ? "no effect (Anime4K enlarged the image)"
                         : upscaling            ? "active"
                                                : "no effect (image not smaller than window)");
        InfoRow("Sharpening", s.rcas_applied ? (downscaling ? "applied (CAS)" : "applied") : "not applied");
        InfoRow("Supersampling", downscaling ? "on: the larger image is averaged down to the window" : "off");
        ImGui::EndTable();
    }
}

void PerformanceTab() {
    namespace G = VwGraphics;
    auto& s = VwSettings::Get();
    Section("Frame rate");
    if (BeginRows("##frame_rate")) {
        ImGui::BeginDisabled(std::getenv("VW_FPS_LIMIT") && *std::getenv("VW_FPS_LIMIT"));
        static constexpr const char* deck_rates[] = {"60 FPS", "50 FPS", "45 FPS", "40 FPS", "30 FPS"};
        static_assert(std::size(deck_rates) == G::FpsLimits.size());
        ChoiceRow("FPS limit", s.fps_limit, s.deck ? deck_rates : G::FpsLimitNames.data(), G::FpsLimits.data(), int(G::FpsLimits.size()),
                  s.deck ? "At 60 Hz, 30 FPS saves power with even pacing. Match other limits to the display refresh rate." :
                  "Shows fewer frames per second: less GPU work, heat and battery use (handhelds, laptops). "
                  "The game keeps its normal speed. On a 60 Hz screen 30 is the smoothest; 40 suits a 120 Hz "
                  "or variable refresh screen (Steam Deck: set the screen to 40 Hz too).");
        ImGui::EndDisabled();
        ImGui::EndTable();
    }
    const char* scale = std::getenv("VW_RENDER_SCALE");
    const char* aspect = std::getenv("VW_ASPECT_RATIO");
    Section(scale && *scale && aspect && *aspect ? "Launcher settings" : "Applied on restart");
    if (BeginRows("##restart")) {
        const auto& resolution_labels = s.aspect_ratio == G::ParseAspectRatio("16:10")
            ? G::ResolutionNames1610 : G::ResolutionNames;
        if (scale && *scale) {
            char size[48];
            std::snprintf(size, sizeof(size), "%d x %d", s.image_width.load(), s.image_height.load());
            InfoRow("Render resolution", s.image_width > 0 ? size : scale);
        } else ChoiceRow("Render resolution", s.render_resolution, resolution_labels.data(), nullptr, int(G::Resolutions.size()),
                  "Higher resolutions improve sharpness at a GPU cost. Eco uses 60% scale. Restart to apply.");
        static const char* const aspect_labels[] = {"16:9", "21:9 (ultrawide)", "32:9 (super ultrawide)", "16:10 (Steam Deck)"};
        if (aspect && *aspect) InfoRow("Aspect ratio", aspect);
        else ChoiceRow("Aspect ratio (experimental)", s.aspect_ratio, aspect_labels, nullptr, int(G::AspectRatios.size()),
                  "16:10 expands vertically. Ultrawide expands horizontally. Restart to apply.");
        // run.py: VW_RENDERERS lists the game executables this build has.
        if (const char* list = std::getenv("VW_RENDERERS"); list && std::strstr(list, "shadps4")) {
            static const char* const renderer_labels[] = {"Native (experimental)", "shadPS4"};
            ChoiceRow("Renderer", s.renderer, renderer_labels, nullptr, 2,
                      "Native: the port's own renderer (v1.6), faster, still experimental. shadPS4: the "
                      "emulated PS4 GPU of v1.5 and earlier, slower but long tested. When the game does not "
                      "start after a switch, the next start goes back to the previous renderer.");
        }
        ImGui::EndTable();
    }
    if (ImGui::CollapsingHeader("Frame timing details")) FrameHistory();
}

// The remapping as vw.ini keeps it (key_map, pad_map); saved when the menu closes.
void StoreButtonMap(bool keyboard, uint64_t revision) {
    char spec[1024];
    runtime_pad_spec(keyboard, spec, sizeof(spec));
    if (keyboard) VwSettings::SetText("key_map", spec);
    else if (!VwSettings::SetPadMap(revision, spec)) return;
    dirty = true;
}

void ProposeBinding(int source) {
    if (!binding_keyboard && binding_revision != vwgpu_pad_revision()) return;
    conflict = runtime_pad_conflict(binding_keyboard, binding_button, source);
    if (conflict == -1) {
        runtime_pad_bind(binding_keyboard, binding_button, source);
        StoreButtonMap(binding_keyboard, binding_revision);
    } else {
        pending_target = binding_button;
        pending_source = source;
        pending_keyboard = binding_keyboard;
    }
}

bool HandleBindingEvent(const SDL_Event& event) {
    if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
        const SDL_Scancode code = event.key.scancode;
        const char* name = SDL_GetScancodeName(code);
        // Esc cancels; Insert opens the menu; vw.ini can't hold names with , | or =.
        if (code != SDL_SCANCODE_ESCAPE && code != SDL_SCANCODE_INSERT && binding_keyboard && name && *name &&
            !std::strpbrk(name, ",|=")) {
            ProposeBinding(int(code));
        }
        binding_button = -1;
        return true;
    }
    if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        if (!runtime_pad_matches(event.gbutton.which)) return true;
        if (!binding_keyboard && event.gbutton.button != SDL_GAMEPAD_BUTTON_BACK) {
            ProposeBinding(event.gbutton.button);
        }
        binding_button = -1; // on a key binding, any pad button cancels
        return true;
    }
    // ImGui must see the release of the button that started capture.
    return false;
}

void ControlsTab() {
    static const char* const labels[] = {"Cross", "Circle", "Square", "Triangle", "L1", "R1", "L2", "R2", "L3",
                                         "R3", "Options", "Touchpad", "D-pad up", "D-pad down", "D-pad left",
                                         "D-pad right"};
    const int count = std::min(runtime_pad_button_count(), int(std::size(labels)));
    {
        // button_icons= (src/runtime_pad.c, src/unicorn_button_icons.h): the game's own PS4,
        // Xbox and Switch icons, switched at once.
        static const char* const keys[] = {"auto", "playstation", "xbox", "nintendo"};
        static const char* const names[] = {"Auto (the controller in use)", "PlayStation", "Xbox", "Nintendo"};
        const std::string current = VwSettings::Text("button_icons");
        int selected = 0;
        for (int i = 1; i < 4; ++i) {
            if (current == keys[i]) selected = i;
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Button icons");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
        if (ImGui::Combo("##button_icons", &selected, names, 4)) {
            VwSettings::SetText("button_icons", selected ? keys[selected] : "");
            dirty = true;
        }
    }
    auto profile = VwSettings::CurrentPad();
    if (!profile.guid.empty()) {
        ImGui::TextWrapped("Controller: %s", profile.name.c_str());
        bool custom = profile.custom;
        if (ImGui::Checkbox("Remember controls for this model", &custom)) {
            if (VwSettings::UseCustomPad(profile.guid, custom)) dirty = true;
            profile = VwSettings::CurrentPad();
        }
    }
    const auto revision = vwgpu_pad_revision();
    if (!binding_keyboard && binding_revision != revision) binding_button = -1;
    Checkbox("Toggle fast-forward (R2)", VwSettings::Get().fast_forward_toggle);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Press R2 once to hold it, then again to release it. Applies to all R2 bindings.");
    auto& tuning = profile.tuning;
    bool edited = false;
    ImGui::PushID(profile.guid.c_str());
    ImGui::PushID(int(profile.custom));
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tuning.right_zone < 0 ? "Stick dead zone" : "Left stick dead zone");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
        edited = ImGui::SliderInt("##stick_dead_zone", &tuning.left_zone, 0, VwSettings::StickDeadZoneMax,
                                  "%d%%", ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Raise the dead zone if the cursor or camera drifts by itself.");
    }
    if (ImGui::CollapsingHeader("Controller vibration")) {
        auto& enabled = VwSettings::Get().vibration_enabled;
        static uint64_t tested = 0;
        static int result = 0;
        const bool before = enabled.load();
        Checkbox("Allow vibration in game", enabled);
        if (before && !enabled) {
            runtime_pad_pulse(0, 0, 0);
            result = 0;
        }
        ImGui::BeginDisabled(!enabled);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 13.0f);
        if (ImGui::SliderInt("Overlay feedback", &profile.menu_feedback, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) {
            edited = true;
            result = 0;
        }
        if (ImGui::Button("Test vibration")) {
            tested = revision;
            result = runtime_pad_pulse(0, profile.menu_feedback ? profile.menu_feedback : 25, 180) ? 1 : -1;
        }
        ImGui::EndDisabled();
        if (result && tested == revision)
            ImGui::TextWrapped("%s", result > 0 ? "Test pulse sent." : "No active controller accepted vibration.");
        else
            ImGui::TextWrapped("Zero disables navigation pulses. The test uses 25%% strength when the slider is at zero.");
    }
    if (ImGui::CollapsingHeader("Battle map mouse")) {
        auto& speed = VwSettings::Get().map_mouse_speed;
        int value = speed.load();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 13.0f);
        if (ImGui::SliderInt("Cursor speed", &value, 0, 300, "%d%%", ImGuiSliderFlags_AlwaysClamp))
            Store(speed, value, true);
        ImGui::TextWrapped("100%% is normal. Set to zero to ignore mouse movement from Steam Input while keeping clicks.");
    }
    if (ImGui::CollapsingHeader("Stick response and triggers")) {
        bool linked = tuning.right_zone < 0;
        if (ImGui::Checkbox("Use the same dead zone for both sticks", &linked)) {
            tuning.right_zone = linked ? -1 : tuning.left_zone;
            edited = true;
        }
        const auto slider = [&](const char* label, int& value, int minimum, int maximum) {
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 13.0f);
            if (ImGui::SliderInt(label, &value, minimum, maximum, "%d%%", ImGuiSliderFlags_AlwaysClamp))
                edited = true;
        };
        if (!linked) slider("Right stick dead zone", tuning.right_zone, 0, VwSettings::StickDeadZoneMax);
        slider("Left response", tuning.left_curve, -100, 100);
        slider("Right response", tuning.right_curve, -100, 100);
        ImGui::TextWrapped("Negative values give finer control near center. Positive values respond faster. Zero is linear.");
        slider("L2 / R2 activation", tuning.trigger_threshold, 1, 100);
        if (ImGui::Button("Reset stick and trigger settings")) {
            tuning = {15, -1, 0, 0, 12};
            edited = true;
        }
    }
    ImGui::PopID();
    ImGui::PopID();
    if (edited && VwSettings::EditPad(profile)) dirty = true;
    ImGui::TextWrapped("%s", pad_navigation ? "A   Remap      X   Clear      View   Cancel binding      B   Back"
        : "Enter to remap. Delete clears the focused binding. Esc cancels. WASD and arrows also move the sticks.");
    const ImGuiIO& io = ImGui::GetIO();
    const bool delete_pressed = ImGui::IsKeyPressed(ImGuiKey_Delete, false) && io.NavVisible &&
                                !io.WantTextInput && binding_button < 0 && pending_target < 0 &&
                                !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
    const bool pad_only = pad_navigation;
    if (ImGui::BeginTable(pad_only ? "##pad_controls" : "##controls", pad_only ? 2 : 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("PS4 button", ImGuiTableColumnFlags_WidthStretch, 0.8f);
        if (!pad_only) ImGui::TableSetupColumn("Keyboard", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Controller", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        ImGui::TableHeadersRow();
        ImGui::PopItemFlag();
        for (int i = 0; i < count; ++i) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(labels[i]);
            for (int keyboard = pad_only ? 0 : 1; keyboard >= 0; --keyboard) {
                ImGui::TableNextColumn();
                char text[160];
                if (binding_button == i && binding_keyboard == bool(keyboard)) {
                    std::snprintf(text, sizeof(text), keyboard ? "press a key..." : "press a button...");
                } else {
                    runtime_pad_describe(keyboard, i, text, sizeof(text));
                    if (!text[0]) {
                        std::snprintf(text, sizeof(text), "(none)");
                    }
                }
                ImGui::PushID(i * 2 + keyboard);
                if (ImGui::Button(text, ImVec2(-FLT_MIN, 0))) {
                    binding_button = i;
                    binding_keyboard = keyboard;
                    binding_revision = revision;
                }
                if ((ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) ||
                    (ImGui::IsItemFocused() && (clear_binding || (delete_pressed && binding_button < 0)))) {
                    runtime_pad_bind(keyboard, i, -1);
                    StoreButtonMap(keyboard, revision);
                }
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
    }
    if (pending_target >= 0 && !ImGui::IsPopupOpen("Binding conflict")) ImGui::OpenPopup("Binding conflict");
    if (pending_target >= 0 && ImGui::BeginPopupModal("Binding conflict", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (!pending_keyboard && binding_revision != revision) {
            pending_target = -1;
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }
        if (conflict == -2) ImGui::TextUnformatted("This key also controls a stick or the touchpad.");
        else ImGui::Text("This input already controls %s.", labels[conflict]);
        ImGui::Text("Also bind it to %s?", labels[pending_target]);
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight)) {
            pending_target = -1;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button("Bind both") && pending_target >= 0) {
            runtime_pad_bind(pending_keyboard, pending_target, pending_source);
            StoreButtonMap(pending_keyboard, binding_revision);
            pending_target = -1;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (!pad_navigation) ImGui::TextDisabled("Right click a box to clear it.");
    if (!pad_only) {
        if (ImGui::Button("Reset keyboard")) {
            runtime_pad_reset(1);
            StoreButtonMap(true, revision);
        }
        ImGui::SameLine();
    }
    if (ImGui::Button("Reset controller")) {
        runtime_pad_reset(0);
        StoreButtonMap(false, revision);
    }
}

void OverlayTab() {
    namespace P = VwPerfStats;
    auto& s = VwSettings::Get();
    if (BeginRows("##language")) {
        static const char* const language_labels[] = {
            "Game default", "Japanese", "Traditional Chinese", "Simplified Chinese", "Korean (needs Unicorn_KO.CPK)",
            "English (Switch text or English patch)", "Fran\xc3\xa7" "ais (Switch text)", "Espa\xc3\xb1" "ol (Switch text)",
            "Deutsch (Switch text)", "Italiano (Switch text)"};
        static_assert(std::size(language_labels) == VwGraphics::TextLanguages.size());
        ChoiceRow("Text language (on restart)", s.text_language, language_labels, nullptr,
                  int(std::size(language_labels)),
                  "Game default uses English with the patch. Other translations require matching files.");
        ImGui::EndTable();
    }
    if (BeginRows("##overlay_on")) {
        CheckRow("Show overlay", s.show_fps, "The performance overlay in a corner of the screen.");
        ImGui::EndTable();
    }
    ImGui::BeginDisabled(!s.show_fps);
    Section("What to show");
    if (ImGui::BeginTable("##overlay_items", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
        ImGui::TableNextColumn();
        static const char* const names[] = {"FPS", "Frametime", "Render resolution", "GPU (name and use)", "CPU (game)",
                                            "RAM (game / total)", "VRAM (used / available)"};
        for (unsigned item = 0; item < 7; ++item) {
            const unsigned bit = 1u << item;
            bool on = (s.overlay_items & bit) != 0;
            if (ImGui::Checkbox(names[item], &on)) {
                s.overlay_items = on ? (s.overlay_items | bit) : (s.overlay_items & ~bit);
                dirty = true;
            }
        }
        ImGui::TableNextColumn();
        ImGui::TextDisabled("Preview");
        ImGui::BeginChild("##preview", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
        ImGui::SetWindowFontScale(s.overlay_scale / 100.0f);
        const std::string text = OverlayText();
        ImGui::TextUnformatted(text.empty() ? "(nothing selected)" : text.c_str());
        ImGui::SetWindowFontScale(1.0f);
        ImGui::EndChild();
        ImGui::EndTable();
    }
    Section("Appearance");
    if (BeginRows("##appearance")) {
        SliderRow("Font size", s.overlay_scale, 50, 300, "%d%%", "Size of the overlay text.");
        static const char* const corners[] = {"Top left", "Top right", "Bottom left", "Bottom right"};
        ChoiceRow("Corner", s.overlay_corner, corners, nullptr, 4, "Where the overlay sits.");
        SliderRow("Background opacity", s.overlay_opacity, 0, 100, "%d%%", "0% is no background.");
        static const char* const layouts[] = {"One line", "One item per line"};
        ChoiceRow("Layout", s.overlay_layout, layouts, nullptr, 2, "Items side by side or stacked.");
        ImGui::EndTable();
    }
    ImGui::EndDisabled();
    Section("Game options");
    if (BeginRows("##about")) {
        char text[160];
        InfoRow("Game", Platform::game_serial.c_str());
        InfoRow("Renderer", "Native (experimental)");
        CheckRow("Unlock True Zenoiran difficulty", s.unlock_true_zenoiran,
                 "Offer True Zenoiran in the New Game difficulty prompt (after Palevia Harbor) "
                 "without needing a cleared save (#110). Takes effect next time the prompt opens.");
        VwSettings::SyncTrueZenoiran();
        static const char* const preview_labels[] = {
            "Exact (default)", "Imperfect (5-run average)", "Hidden (blind)"};
        ChoiceRow("Battle preview", s.battle_preview, preview_labels, nullptr,
                  int(std::size(preview_labels)),
                  "Exact: vanilla deterministic forecast. Imperfect: average of 5 RNG seeds. "
                  "Hidden: suppress predicted HP/damage (ports of melisand.re, #128). Applies live.");
        VwSettings::SyncBattlePreview();
        CheckRow("Freeze battle timer", s.battle_timer_freeze,
                 "Pause the in-stage battle countdown clock (port of melisand.re, #128). Applies live.");
        VwSettings::SyncBattleTimer();
        CheckRow("Check for updates at start", s.check_updates,
                 "The start program looks for a newer version of the port and asks before downloading.");
        ImGui::EndTable();
    }
    // The start program (launcher/vw_launcher.py) asks for the folder again, then starts the game.
    ImGui::BeginDisabled(!std::getenv("VW_CHOOSE_GAME_COMMAND"));
    if (ImGui::Button("Change game folder (restarts the game)")) {
        VwSettings::Save();
        runtime_restart_with("VW_CHOOSE_GAME_COMMAND");
    }
    ImGui::EndDisabled();
}

#include "trophy_ui.h"

// Startup options changed since this launch (applied by "Apply and restart").
int RestartChanges() {
    const auto& s = VwSettings::Get();
    return (s.render_resolution != s.startup_render_resolution) + (s.aspect_ratio != s.startup_aspect_ratio) +
           (s.text_language != s.startup_text_language) + (s.renderer != s.startup_renderer);
}

void MenuHeading() {
    const auto& s = VwSettings::Get();
    ImGui::PushFont(nullptr, 25);
    ImGui::TextColored(ImVec4(1,.88f,.65f,1), "Advanced options");
    ImGui::PopFont();
    if (s.image_width && ImGui::GetContentRegionAvail().x > 420 * base_scale) {
        char size[80];
        std::snprintf(size, sizeof(size), "%d x %d", s.image_width.load(), s.image_height.load());
        ImGui::SameLine();
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(size).x);
        ImGui::TextDisabled("%s",size);
    }
}

void Menu() {
    auto& s = VwSettings::Get();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(844.0f * base_scale, viewport->WorkSize.x * 0.95f),
                                    std::min(746.0f * base_scale, viewport->WorkSize.y * 0.9f)),
                             ImGuiCond_Appearing);
    bool keep_open = true;
    ImGui::GetBackgroundDrawList()->AddRectFilled(viewport->Pos, ImVec2(viewport->Pos.x + viewport->Size.x, viewport->Pos.y + viewport->Size.y), IM_COL32(1,8,14,115));
    if (!ImGui::Begin("##system_menu", &keep_open, ImGuiWindowFlags_NoTitleBar)) {
        ImGui::End();
        return;
    }
    MenuHeading();
    if (pad_navigation) ImGui::SetNavCursorVisible(true);
    footer_help = nullptr;
    constexpr int TabCount = 5;
    const ImGuiIO& io = ImGui::GetIO();
    if (!io.WantTextInput && binding_button < 0 && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) {
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false)) requested_tab = 2;
        const int step = ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || ImGui::IsKeyPressed(ImGuiKey_E, false) ? 1
                         : ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_Q, false)
                             ? -1
                             : 0;
        if (step) {
            requested_tab = (s.menu_tab + step + TabCount) % TabCount;
        }
    }
    // The selected tab becomes visible on the next frame. Keep focus pending
    // until its body actually exists, or Down can jump straight to Quit.
    if (requested_tab >= 0) focus_tab = pad_navigation ? requested_tab : -1;
    const float footer = ImGui::GetFrameHeightWithSpacing() * 2.0f + ImGui::GetTextLineHeightWithSpacing() * 3.0f;
    const float tab_width = (ImGui::GetContentRegionAvail().x - 4*ImGui::GetStyle().ItemInnerSpacing.x) / TabCount;
    if (ImGui::BeginTabBar("##tabs", ImGuiTabBarFlags_DrawSelectedOverline)) {
        static const char* const tabs[TabCount] = {"  Image  ", "  Performance  ", "  Controls  ", "Extras", "  Trophies  "};
        for (int tab = 0; tab < TabCount; ++tab) {
            const ImGuiTabItemFlags flags = requested_tab == tab ? ImGuiTabItemFlags_SetSelected : 0;
            if (tab_width > ImGui::GetFontSize()*8) ImGui::SetNextItemWidth(tab_width);
            if (!ImGui::BeginTabItem(tabs[tab], nullptr, flags)) {
                continue;
            }
            if (s.menu_tab != tab && requested_tab < 0) {
                s.menu_tab = tab;
                dirty = true;
            }
            ImGui::PushID(tab);
            if (ImGui::BeginChild("##body", ImVec2(0, -footer), ImGuiChildFlags_NavFlattened)) {
                if (focus_tab == tab) {
                    focus_tab = -1;
                    ImGui::SetWindowFocus();
                    ImGui::SetKeyboardFocusHere();
                    ImGui::SetScrollY(0);
                }
                switch (tab) {
                case 0: ImageTab(); break;
                case 1: PerformanceTab(); break;
                case 2: ControlsTab(); break;
                case 3: OverlayTab(); break;
                default: TrophiesTab(); break;
                }
            }
            ImGui::EndChild();
            ImGui::PopID();
            ImGui::EndTabItem();
        }
        if (requested_tab >= 0) {
            s.menu_tab = requested_tab;
            dirty = true;
            requested_tab = -1;
        }
        ImGui::EndTabBar();
    }

    ImGui::Separator();
    ImGui::PushTextWrapPos(0.0f);
    clear_binding = false;
    const char* navigation = pad_navigation ? "LB / RB   Tabs       Y   Controls       A   Select       B   Back"
                                            : "Q / E   Tabs       Enter   Select       Esc   Back";
    if (pad_navigation && footer_help && binding_button < 0) ImGui::TextUnformatted(navigation);
    ImGui::TextDisabled("%s", binding_button >= 0 ? (pad_navigation ? "Press a button to bind. View cancels." : "Press a key to bind. Esc cancels.")
                                               : footer_help ? footer_help : navigation);
    ImGui::PopTextWrapPos();
    if (const int changes = RestartChanges()) {
        ImGui::TextColored(ImVec4(0.85f, 0.72f, 0.45f, 1.0f), "%d change%s need%s a restart (unsaved progress is lost).",
                           changes, changes == 1 ? "" : "s", changes == 1 ? "s" : "");
        ImGui::SameLine();
        ImGui::BeginDisabled(!std::getenv("VW_RESTART_COMMAND"));
        if (ImGui::Button("Apply and restart")) {
            ImGui::OpenPopup("Restart the game?");
        }
        ImGui::EndDisabled();
        if (ImGui::BeginPopupModal("Restart the game?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted("Progress since your last save will be lost.");
            if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight)) {
                ImGui::CloseCurrentPopup();
            }
            ImGui::SetItemDefaultFocus();
            ImGui::SameLine();
            if (ImGui::Button("Restart")) {
                // run.py restores the previous settings if launch fails.
                s.restart_unconfirmed = true;
                VwSettings::Save();
                runtime_restart();
            }
            ImGui::EndPopup();
        }
    } else {
        ImGui::NewLine();
    }
    // Quit (issue #91): the same way out as closing the window, after a confirmation.
    if (ImGui::Button("Quit game")) {
        ImGui::OpenPopup("Quit the game?");
    }
    if (ImGui::BeginPopupModal("Quit the game?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Progress since your last save is lost.");
        if (ImGui::Button("Quit")) {
            vwgpu_quit();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight)) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::SetItemDefaultFocus();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    const float close_width = ImGui::CalcTextSize("Close").x + ImGui::GetStyle().FramePadding.x * 2;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - close_width);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(.92f,.76f,.48f,1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1,.87f,.62f,1));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(.04f,.09f,.14f,1));
    if (ImGui::Button("Close")) {
        keep_open = false;
    }
    ImGui::PopStyleColor(3);
    ImGui::End();
    if (!keep_open) {
        SetOpen(false);
    }
}

// The game's text dialog: what is typed, and how to finish (keyboard or controller).
void TextEntryBox() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.42f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(viewport->WorkSize.x * 0.32f, 0.0f),
                                        ImVec2(viewport->WorkSize.x * 0.8f, FLT_MAX));
    ImGui::SetNextWindowBgAlpha(0.92f);
    ImGui::Begin("##text_entry", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextColored(ImVec4(0.85f, 0.72f, 0.45f, 1.0f), "%s", text_entry_prompt.c_str());
    ImGui::Separator();
    ImGui::SetWindowFontScale(1.4f);
    ImGui::Text("%s_", text_entry_text.c_str());
    ImGui::SetWindowFontScale(1.0f);
    ImGui::Separator();
    ImGui::TextDisabled("Keyboard: type, Backspace to erase, Enter = OK, Esc = cancel");
    ImGui::TextDisabled("Controller: Cross (A) = OK, Circle (B) = cancel");
    ImGui::End();
}

void ChoiceBox() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(viewport->WorkSize.x * 0.36f, 0.0f),
                                        ImVec2(viewport->WorkSize.x * 0.8f, viewport->WorkSize.y * 0.8f));
    ImGui::SetNextWindowBgAlpha(0.94f);
    ImGui::Begin("##choice", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextColored(ImVec4(0.85f, 0.72f, 0.45f, 1.0f), "%s", choice_title.c_str());
    ImGui::Separator();
    // Save pictures are 228x128; rows without one keep the text aligned when others have one.
    const bool pictures = std::any_of(choice_textures.begin(), choice_textures.end(),
                                      [](ImTextureData* tex) { return tex != nullptr; });
    const ImVec2 picture_size(228.0f * base_scale, 128.0f * base_scale);
    for (int i = 0; i < int(choice_items.size()); ++i) {
        const bool selected = i == choice_index;
        ImGui::BeginGroup();
        ImTextureData* tex = i < int(choice_textures.size()) ? choice_textures[i] : nullptr;
        if (tex) {
            ImGui::Image(tex->GetTexRef(), picture_size);
        } else if (pictures) {
            ImGui::Dummy(picture_size);
        }
        if (pictures) {
            ImGui::SameLine();
        }
        if (selected) {
            ImGui::TextColored(ImVec4(1.0f, 0.9f, 0.55f, 1.0f), "> %s", choice_items[i].c_str());
        } else {
            ImGui::Text("  %s", choice_items[i].c_str());
        }
        ImGui::EndGroup();
        if (selected) {
            if (pictures) {
                const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
                const float pad = 3.0f * base_scale;
                ImGui::GetWindowDrawList()->AddRect(ImVec2(min.x - pad, min.y - pad),
                                                    ImVec2(max.x + pad, max.y + pad),
                                                    IM_COL32(255, 230, 140, 255), 0.0f, 0,
                                                    2.0f * base_scale);
            }
            ImGui::SetScrollHereY();
        }
    }
    ImGui::Separator();
    ImGui::TextDisabled("Up/Down or D-pad: choose   Enter or Cross (A): OK   Esc or Circle (B): cancel");
    ImGui::End();
}

void FpsCounter() {
    const auto& s = VwSettings::Get();
    const std::string text = OverlayText();
    if (text.empty()) {
        return;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 12.0f * base_scale;
    const int corner = s.overlay_corner;
    const bool right = corner == 1 || corner == 3, bottom = corner >= 2;
    ImGui::SetNextWindowPos(ImVec2(right ? viewport->WorkPos.x + viewport->WorkSize.x - pad : viewport->WorkPos.x + pad,
                                   bottom ? viewport->WorkPos.y + viewport->WorkSize.y - pad : viewport->WorkPos.y + pad),
                            ImGuiCond_Always, ImVec2(right ? 1.0f : 0.0f, bottom ? 1.0f : 0.0f));
    ImGui::SetNextWindowBgAlpha(s.overlay_opacity / 100.0f);
    ImGui::Begin("##fps", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::SetWindowFontScale(s.overlay_scale / 100.0f);
    ImGui::TextUnformatted(text.c_str());
    ImGui::End();
}

bool KeyHintShowing() {
    return key_hint_until != std::chrono::steady_clock::time_point{} &&
           std::chrono::steady_clock::now() < key_hint_until;
}

// What the game's icon looks like for each of runtime_pad's buttons (its order): the Xbox letter
// (what keyboard-only play shows) and the PlayStation name.
constexpr const char* kLegendIcons[][2] = {
    {"A", "Cross"}, {"B", "Circle"}, {"X", "Square"}, {"Y", "Triangle"}, {"LB", "L1"}, {"RB", "R1"},
    {"LT", "L2"}, {"RT", "R2"}, {"LS (press)", "L3"}, {"RS (press)", "R3"}, {"Menu", "Options"},
    {"View", "Touchpad"}, {"D-pad up", "Up"}, {"D-pad down", "Down"}, {"D-pad left", "Left"},
    {"D-pad right", "Right"}};

void KeyLegend() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 12.0f * base_scale;
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - pad, viewport->WorkPos.y + pad),
                            ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.88f);
    ImGui::Begin("##key_legend", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextColored(ImVec4(0.85f, 0.72f, 0.45f, 1.0f), "Keyboard and mouse (F1 closes)");
    ImGui::Separator();
    // Keep all rows visible at Deck height without shrinking the text.
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(ImGui::GetStyle().CellPadding.x, 2 * base_scale));
    if (ImGui::BeginTable("##keys", 2, ImGuiTableFlags_SizingFixedFit)) {
        static_assert(std::size(kLegendIcons) == 16);
        const int count = std::min(runtime_pad_button_count(), int(std::size(kLegendIcons)));
        for (int i = 0; i < count; ++i) {
            char keys[128];
            runtime_pad_describe(1, i, keys, sizeof(keys));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("%s / %s", kLegendIcons[i][0], kLegendIcons[i][1]);
            ImGui::TableNextColumn();
            // The touchpad also has Tab (its left half) and Backspace (its right half), fixed keys
            // outside the bindings (runtime_pad.c).
            const bool touchpad = !std::strcmp(kLegendIcons[i][1], "Touchpad");
            if (touchpad) {
                ImGui::Text("%s%sTab, Backspace (right side)", keys, *keys ? ", " : "");
            } else {
                ImGui::TextUnformatted(*keys ? keys : "(none)");
            }
        }
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted("Left stick");
        ImGui::TableNextColumn();
        ImGui::TextUnformatted("W A S D");
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted("Right stick");
        ImGui::TableNextColumn();
        ImGui::TextUnformatted("Arrow keys");
        ImGui::EndTable();
    }
    ImGui::PopStyleVar();
    ImGui::Separator();
    ImGui::TextUnformatted("Left click = A / Cross     Right click = B / Circle");
    ImGui::TextUnformatted("Mouse movement only moves the battle map cursor.");
    ImGui::TextUnformatted("Use keys or a controller to navigate game menus.");
    ImGui::TextDisabled("Change keys: Insert > Controls");
    ImGui::End();
}

void KeyHint() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 12.0f * base_scale;
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - pad, viewport->WorkPos.y + pad),
                            ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.7f);
    ImGui::Begin("##key_hint", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextUnformatted("Playing with the keyboard? F1 shows which key is which button.");
    ImGui::End();
}

} // namespace

void Init(VkFormat format, u32 image_count) {
    std::scoped_lock lock{imgui_mutex};
    if (initialized) {
        return;
    }
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // window positions are not kept
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    io.BackendPlatformName = "vw";

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(22, 14);
    style.FramePadding = ImVec2(12, 6);
    style.CellPadding = ImVec2(8, 4);
    style.ItemSpacing = ImVec2(10, 8);
    style.ScrollbarSize = 14;
    style.WindowRounding = 3;
    style.TabBarOverlineSize = 3;
    style.TabRounding = 1;
    style.FrameRounding = style.GrabRounding = 4;
    style.SeparatorTextBorderSize = 1;
    style.SeparatorTextPadding = ImVec2(4, 5);
    auto& c = style.Colors;
    const ImVec4 gold(.94f,.79f,.51f,1), sea(.46f,.35f,.19f,1), deep(.17f,.153f,.13f,1);
    c[ImGuiCol_WindowBg] = ImVec4(.075f,.067f,.059f,.95f);
    c[ImGuiCol_PopupBg] = ImVec4(.115f,.098f,.078f,.995f);
    c[ImGuiCol_Border] = ImVec4(.75f,.61f,.36f,.95f);
    c[ImGuiCol_Text] = ImVec4(.94f,.94f,.89f,1);
    c[ImGuiCol_TextDisabled] = ImVec4(.79f,.75f,.68f,1);
    c[ImGuiCol_Separator] = ImVec4(.61f,.54f,.37f,.6f);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(.38f,.69f,.73f,.055f);
    c[ImGuiCol_TitleBgActive] = c[ImGuiCol_Tab] = c[ImGuiCol_FrameBg] = deep;
    c[ImGuiCol_Header] = c[ImGuiCol_Button] = ImVec4(.26f,.211f,.143f,1);
    c[ImGuiCol_TabSelected] = ImVec4(.37f,.271f,.123f,1);
    c[ImGuiCol_HeaderHovered] = c[ImGuiCol_TabHovered] = c[ImGuiCol_ButtonHovered] = sea;
    c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_ButtonActive] = c[ImGuiCol_HeaderActive] = sea;
    c[ImGuiCol_FrameBgActive] = c[ImGuiCol_ScrollbarGrab] = c[ImGuiCol_TabSelected];
    c[ImGuiCol_NavCursor] = c[ImGuiCol_TabSelectedOverline] = c[ImGuiCol_CheckMark] = gold;
    c[ImGuiCol_SliderGrab] = c[ImGuiCol_SliderGrabActive] = c[ImGuiCol_ScrollbarGrabActive] = gold;
    ImFontConfig font_config;
    font_config.FontDataOwnedByAtlas = false;
    io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(vw_font_ttf),
                                   int(vw_font_ttf_end - vw_font_ttf), 18.0f, &font_config);

    ImGui_ImplVulkan_LoadFunctions(
        Platform::vk.api_version,
        [](const char* name, void*) { return vkGetInstanceProcAddr(Platform::vk.instance, name); }, nullptr);

    const VkFormat color_format = format;
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = Platform::vk.api_version;
    info.Instance = Platform::vk.instance;
    info.PhysicalDevice = Platform::vk.physical;
    info.Device = Platform::vk.device;
    info.QueueFamily = Platform::vk.family;
    info.Queue = Platform::vk.queue;
    // Font atlas plus save list pictures and up to 51 PS4 trophy PNG icons.
    info.DescriptorPoolSize = 256;
    info.MinImageCount = std::max(image_count, 2u);
    info.ImageCount = std::max(image_count, 2u);
    info.UseDynamicRendering = true;
    info.PipelineInfoMain.PipelineRenderingCreateInfo = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &color_format,
    };
    if (!ImGui_ImplVulkan_Init(&info)) {
        std::printf("Overlay: ImGui Vulkan backend init failed\n");
        ImGui::DestroyContext();
        return;
    }
    initialized = true;
    std::printf("Overlay: menu ready (Insert or R3+L2)\n");
}

void UpdateTextInput(SDL_Window* window) {
    bool want = false;
    {
        std::scoped_lock lock{imgui_mutex};
        want = initialized && menu_open && ImGui::GetIO().WantTextInput;
    }
    if (want != SDL_TextInputActive(window)) {
        if (want) {
            SDL_StartTextInput(window);
        } else {
            SDL_StopTextInput(window);
        }
    }
}

// imgui_mutex held. The backend frees a texture some frames after its last use.
void RetireChoiceTextures() {
    for (ImTextureData* tex : choice_textures) {
        if (tex) {
            tex->WantDestroyNextFrame = true;
            choice_retired.push_back(tex);
        }
    }
    choice_textures.clear();
    choice_pictures.clear();
    choice_retiring = !choice_retired.empty();
}

// imgui_mutex held, before NewFrame: new pictures become textures, destroyed ones are freed.
void UpdateChoiceTextures() {
    if (!choice_pictures.empty()) {
        choice_textures.assign(choice_pictures.size(), nullptr);
        for (size_t i = 0; i < choice_pictures.size(); ++i) {
            const VwPng::Image& picture = choice_pictures[i];
            if (picture.rgba.empty()) {
                continue;
            }
            ImTextureData* tex = IM_NEW(ImTextureData)();
            tex->Create(ImTextureFormat_RGBA32, picture.width, picture.height);
            std::memcpy(tex->GetPixels(), picture.rgba.data(), picture.rgba.size());
            ImGui::RegisterUserTexture(tex);
            choice_textures[i] = tex;
        }
        choice_pictures.clear();
    }
    std::erase_if(choice_retired, [](ImTextureData* tex) {
        if (tex->Status != ImTextureStatus_Destroyed) {
            return false;
        }
        ImGui::UnregisterUserTexture(tex);
        IM_DELETE(tex);
        return true;
    });
    choice_retiring = !choice_retired.empty();
}

// The save list takes the keys and buttons that move and confirm; the rest stays with the game
// (held neutral by CapturesInput).
bool HandleChoiceEvent(const SDL_Event& event) {
    int move = 0, finish = 0; // finish: 1 accept, 2 cancel
    if (event.type == SDL_EVENT_KEY_DOWN) {
        const SDL_Keycode key = event.key.key;
        move = key == SDLK_UP || key == SDLK_W ? -1 : key == SDLK_DOWN || key == SDLK_S ? 1 : 0;
        finish = key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE ? 1
                 : key == SDLK_ESCAPE || key == SDLK_BACKSPACE                   ? 2
                                                                                 : 0;
    } else if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        const u8 button = event.gbutton.button;
        move = button == SDL_GAMEPAD_BUTTON_DPAD_UP ? -1 : button == SDL_GAMEPAD_BUTTON_DPAD_DOWN ? 1 : 0;
        finish = button == SDL_GAMEPAD_BUTTON_SOUTH ? 1 : button == SDL_GAMEPAD_BUTTON_EAST ? 2 : 0;
    } else {
        // ImGui must see the release of the button that started capture.
    return false;
    }
    const int count = int(choice_items.size());
    if (move && count) {
        choice_index = (choice_index + move + count) % count;
    }
    if (finish) {
        choice_result = finish == 1 && count ? choice_index : -2;
        choice_active = false;
        RetireChoiceTextures();
    }
    return true;
}

bool HandleEvent(const SDL_Event& event) {
    std::scoped_lock lock{imgui_mutex};
    if (!initialized) {
        return false;
    }
    if (event.type == SDL_EVENT_MOUSE_BUTTON_UP &&
        (event.button.button == SDL_BUTTON_LEFT || event.button.button == SDL_BUTTON_RIGHT)) {
        runtime_pad_mouse_release(SDL_BUTTON_MASK(event.button.button));
    }
    if (choice_active && !menu_open) {
        return HandleChoiceEvent(event);
    }
    if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || (event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION &&
        event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER && event.gaxis.value > 16000)) {
        pad_navigation = true;
        ImGui::GetIO().MouseDrawCursor = false;
    } else if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
        pad_navigation = false;
        ImGui::GetIO().MouseDrawCursor = menu_open;
    }
    if (binding_button >= 0) {
        if (!menu_open) {
            binding_button = -1;
        } else if (HandleBindingEvent(event)) {
            return true;
        }
    }
    ImGuiIO& io = ImGui::GetIO();
    const bool is_open = menu_open;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
        const bool down = event.type == SDL_EVENT_KEY_DOWN;
        if (down && !event.key.repeat && event.key.key == SDLK_F1 && !is_open) {
            key_legend_open = !key_legend_open;
            key_hint_until = {};
            return true;
        }
        if (down && !event.key.repeat && !key_hint_shown && !is_open) {
            key_hint_shown = true;  // once a session, at the first key press
            key_hint_until = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        }
        if (down && !event.key.repeat &&
            (event.key.key == SDLK_INSERT || (is_open && event.key.key == SDLK_ESCAPE))) {
            SetOpen(event.key.key == SDLK_INSERT ? !is_open : false);
            return true;
        }
        if (!is_open) {
            return false;
        }
        // Capture consumes the initial Delete down, so a repeat could look like a fresh press.
        if (down && event.key.repeat && event.key.key == SDLK_DELETE) return true;
        io.AddKeyEvent(ImGuiMod_Ctrl, (event.key.mod & SDL_KMOD_CTRL) != 0);
        io.AddKeyEvent(ImGuiMod_Shift, (event.key.mod & SDL_KMOD_SHIFT) != 0);
        io.AddKeyEvent(ImGuiMod_Alt, (event.key.mod & SDL_KMOD_ALT) != 0);
        if (const ImGuiKey key = KeyFromSdl(event.key.key); key != ImGuiKey_None) {
            io.AddKeyEvent(key, down);
        }
        return true;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        const bool down = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        const u8 button = event.gbutton.button;
        // R3+L2 opens the menu: L3+R3 is a game action in many games.
        if (button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) {
            r3_down = down;
            if (down && l2_down) {
                SetOpen(!is_open);
                return true;
            }
        }
        if (!is_open) {
            return false;
        }
        // X normally activates Dear ImGui window navigation. In Controls
        // consume it here so clearing a binding never moves focus to the tabs.
        if (button == SDL_GAMEPAD_BUTTON_WEST && VwSettings::Get().menu_tab == 2) {
            if (down && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) clear_binding = true;
            return true;
        }
        if (down && button == SDL_GAMEPAD_BUTTON_EAST && !ImGui::IsAnyItemActive() &&
            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) {
            SetOpen(false);
            return true;
        }
        if (const ImGuiKey key = KeyFromGamepad(button); key != ImGuiKey_None) {
            if (key >= ImGuiKey_GamepadDpadLeft && key <= ImGuiKey_GamepadDpadDown)
                Direction(key, 1, down, event.gbutton.which);
            else {
                if (down) MenuPulse(event.gbutton.which);
                io.AddKeyEvent(key, down);
            }
        }
        return true;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        if (is_open && (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX || event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY)) {
            const bool horizontal = event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX;
            const float axis = float(event.gaxis.value) / 32768.0f;
            if (std::abs(axis) > .45f) {
                pad_navigation = true;
                io.MouseDrawCursor = false;
            }
            Direction(horizontal ? ImGuiKey_GamepadDpadLeft : ImGuiKey_GamepadDpadUp, 2, axis < -.45f, event.gaxis.which);
            Direction(horizontal ? ImGuiKey_GamepadDpadRight : ImGuiKey_GamepadDpadDown, 2, axis > .45f, event.gaxis.which);
            return true;
        }
        if (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER) {
            const bool down = event.gaxis.value > 16000;
            if (down && !l2_down && r3_down) {
                l2_down = true;
                SetOpen(!is_open);
                return true;
            }
            l2_down = down;
        }
        return false;
    }
    case SDL_EVENT_TEXT_INPUT: {
        // Typed characters (Ctrl+click on a slider, a text field): key events alone erase but
        // do not type. SDL sends them while text input is on (UpdateTextInput).
        if (!is_open) {
            return false;
        }
        io.AddInputCharactersUTF8(event.text.text);
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        if (!is_open) {
            return false;
        }
        const float density = PixelDensity(event.motion.windowID);
        io.AddMousePosEvent(event.motion.x * density, event.motion.y * density);
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        if (!is_open) {
            return false;
        }
        const int button = event.button.button == SDL_BUTTON_LEFT    ? 0
                           : event.button.button == SDL_BUTTON_RIGHT  ? 1
                           : event.button.button == SDL_BUTTON_MIDDLE ? 2
                                                                      : -1;
        if (button >= 0) {
            io.AddMouseButtonEvent(button, event.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        }
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        if (!is_open) {
            return false;
        }
        io.AddMouseWheelEvent(event.wheel.x, event.wheel.y);
        return true;
    default:
        return false;
    }
}

bool Visible() {
    const auto& s = VwSettings::Get();
    return initialized && (menu_open || text_entry_active || choice_active ||
                           choice_retiring || s.show_fps || key_legend_open || KeyHintShowing() ||
                           TrophyBannerActive());
}

bool CapturesInput() {
    return menu_open || text_entry_active || choice_active;
}

void BeginChoice(const std::string& title, const std::vector<std::string>& items,
                 std::vector<VwPng::Image> pictures, int focus) {
    std::scoped_lock lock{imgui_mutex};
    RetireChoiceTextures();
    choice_pictures = std::move(pictures);
    choice_pictures.resize(items.size());
    choice_title = title;
    choice_items = items;
    choice_index = focus >= 0 && focus < int(items.size()) ? focus : 0;
    choice_result = -1;
    choice_active = true;
}

int PollChoice() {
    return choice_result;
}

void SetTextEntry(bool active, const std::string& prompt, const std::string& text) {
    std::scoped_lock lock{imgui_mutex};
    text_entry_active = active;
    text_entry_prompt = prompt;
    text_entry_text = text;
}

void NotePresent() {
    const auto now = std::chrono::steady_clock::now();
    const float ms = std::chrono::duration<float, std::milli>(now - last_present).count();
    last_present = now;
    last_frame_ms = ms;
    if (ms > 0.0f && ms < 1000.0f) {
        intervals[write_index] = ms;
        write_index = (write_index + 1) % HistorySize;
        sample_count = std::min(sample_count + 1, HistorySize);
        frame_ms_avg = frame_ms_avg == 0.0f ? ms : frame_ms_avg * 0.95f + ms * 0.05f;
    }
    // VW_FPS_LOG=1: one line per second with the frames presented and the mean interval.
    static const bool fps_log = [] {
        const char* v = std::getenv("VW_FPS_LOG");
        return v && v[0] && v[0] != '0';
    }();
    if (fps_log) {
        static auto window_start = now;
        static int window_frames = 0;
        ++window_frames;
        const float window_s = std::chrono::duration<float>(now - window_start).count();
        if (window_s >= 1.0f) {
            std::fprintf(stderr, "[fps] %.1f (%.2f ms)\n", window_frames / window_s,
                         window_s * 1000.0f / window_frames);
            window_start = now;
            window_frames = 0;
        }
    }
}

void Render(VkCommandBuffer cmdbuf, VkImageView view, VkExtent2D extent) {
    const float ms = last_frame_ms;
    if (!Visible()) {
        return;
    }
    std::scoped_lock lock{imgui_mutex};
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(extent.width), float(extent.height));
    io.DeltaTime = ms > 0.0f && ms < 1000.0f ? ms / 1000.0f : 1.0f / 60.0f;
    // UI scale follows the display height (1080p = 1).
    const float scale = std::max(float(extent.height) / 1080.0f,
                                 std::clamp(float(extent.height) / 800.0f, .75f, 1.0f));
    if (std::abs(scale - base_scale) > 0.01f) {
        ImGuiStyle& style = ImGui::GetStyle();
        style.ScaleAllSizes(scale / base_scale);
        style.SeparatorTextBorderSize = style.WindowBorderSize = std::max(1.0f, scale);
        style.FontScaleMain = scale;
        base_scale = scale;
    }

    UpdateChoiceTextures();
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
    if (menu_open) {
        Menu();
    }
    if (VwSettings::Get().show_fps && !menu_open) {
        FpsCounter();
    }
    if (text_entry_active) {
        TextEntryBox();
    }
    if (choice_active && !menu_open) {
        ChoiceBox();
    }
    if (key_legend_open && !menu_open) {
        KeyLegend();
    } else if (KeyHintShowing() && !menu_open) {
        KeyHint();
    }
    TrophyBanner();
    ImGui::Render();

    const VkRenderingAttachmentInfo attachment{
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = view,
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    };
    const VkRenderingInfo rendering{
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = {{0, 0}, extent},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &attachment,
    };
    vkCmdBeginRendering(cmdbuf, &rendering);
    {
        // Font atlas uploads submit to the graphics queue themselves.
        std::scoped_lock submit_lock{Platform::queue_mutex};
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmdbuf);
    }
    vkCmdEndRendering(cmdbuf);
}

} // namespace VwOverlay

extern "C" void vwgpu_quit(void) {
    VwSettings::Save();
    SDL_Event quit{};
    quit.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&quit);
}
