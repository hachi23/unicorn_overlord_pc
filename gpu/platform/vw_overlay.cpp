// SPDX-License-Identifier: GPL-2.0-or-later
#include "vw_overlay.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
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
// src/runtime_pad.c: button remapping (Controls tab).
int runtime_pad_button_count(void);
const char* runtime_pad_button_name(int i);
void runtime_pad_describe(int keyboard, int i, char* out, size_t size);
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
void RetireChoiceTextures();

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

#ifdef __ANDROID__
void ReleaseTouchPad();
#endif

void SetOpen(bool value) {
    if (menu_open.exchange(value) == value) {
        return;
    }
#ifndef __ANDROID__
    ImGui::GetIO().MouseDrawCursor = value;
#endif
    if (value) {
#ifdef __ANDROID__
        ReleaseTouchPad();
#endif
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
#ifdef __ANDROID__
    ImGui::PushID(label);
    if (v) ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(29,111,114,255));
    const bool changed = ImGui::Button(v ? "On###toggle" : "Off###toggle", {-FLT_MIN, 0});
    if (v) ImGui::PopStyleColor();
    if (changed) v = !v;
    ImGui::PopID();
#else
    const bool changed = ImGui::Checkbox(label, &v);
#endif
    Store(value, v, changed);
}

bool ChooseOption(const char* title, int* current, const char* const* labels, int count) {
#ifdef __ANDROID__
    // The desktop combo popup sizes its rows from the unscaled font.
    const auto screen = ImGui::GetIO().DisplaySize;
    const float unit = screen.y / 1080.f;
    const float itemWidth = ImGui::CalcItemWidth();
    ImGui::PushID(title);
    if (ImGui::Button(labels[*current], {itemWidth, 0})) ImGui::OpenPopup(title);
    const int columns = count > 5 ? 2 : 1;
    const float width = screen.x * (columns == 2 ? .88f : .58f);
    ImGui::SetNextWindowPos({screen.x*.5f, screen.y*.5f}, ImGuiCond_Always, {.5f, .5f});
    ImGui::SetNextWindowSize({width, 0});
    bool changed = false;
    if (ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize |
                                              ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove)) {
        ImGui::SetWindowFontScale(1.72f * unit / base_scale);
        ImGui::SeparatorText(title);
        const float cell = (ImGui::GetContentRegionAvail().x -
                            (columns-1)*ImGui::GetStyle().ItemSpacing.x) / columns;
        for (int i = 0; i < count; ++i) {
            if (i % columns) ImGui::SameLine();
            bool selected = *current == i;
            if (selected) ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(29,111,114,255));
            if (ImGui::Button(labels[i], {cell, 100*unit})) {
                *current = i;
                changed = !selected;
                ImGui::CloseCurrentPopup();
            }
            if (selected) ImGui::SetItemDefaultFocus();
            if (selected) ImGui::PopStyleColor();
        }
        if (ImGui::Button("Cancel", {-FLT_MIN, 94*unit})) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
#else
    return ImGui::Combo(title, current, labels, count);
#endif
}

// A combo over `count` labels storing an index or a value from `values`.
void Choice(const char* label, std::atomic<int>& target, const char* const* labels, const int* values,
            int count) {
    int current = 0;
    for (int i = 0; i < count; ++i) {
        if ((values ? values[i] : i) == target.load()) current = i;
    }
    if (ChooseOption(label, &current, labels, count)) {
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
    if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingStretchProp)) {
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
#ifdef __ANDROID__
    Choice(label, target, labels, values, count);
#else
    Choice("##value", target, labels, values, count);
#endif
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

#ifdef __ANDROID__
struct TouchButton {
    const char* label;
    float cx, cy, r; // normalized [0..1] screen coords (r relative to height)
    uint32_t mask;
};

constexpr TouchButton kTouchButtons[] = {
    // D-pad (mid-left)
    {"U", 0.105f, 0.44f, 0.052f, 0x000010u},
    {"D", 0.105f, 0.58f, 0.052f, 0x000040u},
    {"L", 0.055f, 0.51f, 0.052f, 0x000080u},
    {"R", 0.155f, 0.51f, 0.052f, 0x000020u},
    // Face buttons (bottom-right)
    {"/\\", 0.895f, 0.60f, 0.052f, 0x001000u}, // Triangle
    {"O",   0.948f, 0.72f, 0.052f, 0x002000u}, // Circle
    {"X",   0.895f, 0.84f, 0.052f, 0x004000u}, // Cross
    {"[]",  0.842f, 0.72f, 0.052f, 0x008000u}, // Square
    // Shoulders / triggers
    {"L1",  0.07f,  0.14f, 0.052f, 0x000400u},
    {"L2",  0.15f,  0.14f, 0.052f, 0x000100u},
    {"R1",  0.85f,  0.14f, 0.052f, 0x000800u},
    {"R2",  0.77f,  0.14f, 0.052f, 0x000200u},
    // Center buttons
    {"MAP", 0.42f,  0.90f, 0.042f, 0x100000u}, // Touchpad
    {"OPT", 0.58f,  0.90f, 0.042f, 0x000008u}, // Options
};

constexpr float kStickCx = 0.12f;
constexpr float kStickCy = 0.79f;
constexpr float kStickRadius = 0.105f;

// Top-right touch Menu pill (normalized rect — sleek & compact so it avoids the minimap).
constexpr float kMenuBtnX0 = 0.912f, kMenuBtnY0 = 0.018f, kMenuBtnX1 = 0.990f, kMenuBtnY1 = 0.106f;

struct TouchFingerOwner {
    SDL_FingerID id = 0;
    bool active = false;
    int target = -1; // -2 = left stick, >=0 = index in kTouchButtons
    float nx = 0.0f, ny = 0.0f;
};

std::mutex touch_pad_mutex;
TouchFingerOwner touch_fingers[8]{};
uint32_t touch_buttons_mask = 0;
uint8_t touch_lx = 128, touch_ly = 128;

void ReleaseTouchPad() {
    std::scoped_lock tlock{touch_pad_mutex};
    for (auto& f : touch_fingers) f = {};
    touch_buttons_mask = 0;
    touch_lx = 128;
    touch_ly = 128;
}

void RecomputeTouchPadLocked(float aspect) {
    uint32_t mask = 0;
    uint8_t lx = 128, ly = 128;
    for (const auto& f : touch_fingers) {
        if (!f.active) continue;
        if (f.target >= 0 && f.target < int(std::size(kTouchButtons))) {
            mask |= kTouchButtons[f.target].mask;
        } else if (f.target == -2) {
            float dx = (f.nx - kStickCx) * aspect;
            float dy = (f.ny - kStickCy);
            const float len = std::sqrt(dx * dx + dy * dy);
            if (len > kStickRadius && len > 0.0f) {
                dx = dx * (kStickRadius / len);
                dy = dy * (kStickRadius / len);
            }
            const float nx = dx / kStickRadius;
            const float ny = dy / kStickRadius;
            lx = uint8_t(std::clamp(int(128.0f + nx * 127.0f), 0, 255));
            ly = uint8_t(std::clamp(int(128.0f + ny * 127.0f), 0, 255));
        }
    }
    touch_buttons_mask = mask;
    touch_lx = lx;
    touch_ly = ly;
}

bool HandleAndroidTouchEvent(const SDL_Event& event) {
    if (event.type != SDL_EVENT_FINGER_DOWN && event.type != SDL_EVENT_FINGER_MOTION &&
        event.type != SDL_EVENT_FINGER_UP && event.type != SDL_EVENT_FINGER_CANCELED) {
        return false;
    }
    const float x = event.tfinger.x;
    const float y = event.tfinger.y;
    const SDL_FingerID fid = event.tfinger.fingerID;

    // Top-right Menu pill toggles the Dear ImGui overlay even in Setup mode or in-game.
    if (!menu_open && event.type == SDL_EVENT_FINGER_DOWN &&
        x >= kMenuBtnX0 && x <= kMenuBtnX1 && y >= kMenuBtnY0 && y <= kMenuBtnY1) {
        SetOpen(true);
        return true;
    }

    if (menu_open || choice_active || text_entry_active || !VwSettings::Get().touch_controls) {
        return false;
    }

    const ImVec2 ds = ImGui::GetIO().DisplaySize;
    const float aspect = (ds.y > 1.0f) ? (ds.x / ds.y) : (16.0f / 9.0f);
    const float tscale = std::clamp(VwSettings::Get().touch_scale.load(), 70, 130) / 100.0f;

    std::scoped_lock tlock{touch_pad_mutex};
    if (event.type == SDL_EVENT_FINGER_DOWN) {
        int target = -1;
        const float sdx = (x - kStickCx) * aspect;
        const float sdy = (y - kStickCy);
        const float sr_hit = kStickRadius * tscale * 1.25f;
        if (sdx * sdx + sdy * sdy <= sr_hit * sr_hit) {
            target = -2;
        } else {
            for (int i = 0; i < int(std::size(kTouchButtons)); ++i) {
                const float dx = (x - kTouchButtons[i].cx) * aspect;
                const float dy = (y - kTouchButtons[i].cy);
                const float r = kTouchButtons[i].r * tscale * 1.25f;
                if (dx * dx + dy * dy <= r * r) {
                    target = i;
                    break;
                }
            }
        }
        if (target == -1) return false;
        for (auto& f : touch_fingers) {
            if (!f.active) {
                f = {fid, true, target, x, y};
                break;
            }
        }
        RecomputeTouchPadLocked(aspect);
        return true;
    }

    for (auto& f : touch_fingers) {
        if (!f.active || f.id != fid) continue;
        if (event.type == SDL_EVENT_FINGER_UP || event.type == SDL_EVENT_FINGER_CANCELED) {
            f = {};
        } else {
            f.nx = x;
            f.ny = y;
        }
        RecomputeTouchPadLocked(aspect);
        return true;
    }
    return false;
}

void DrawAndroidTouchOverlay(ImVec2 display_size) {
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float w = display_size.x;
    const float h = display_size.y;
    const float u = h / 1080.f;

    auto label = [&](ImVec2 center, const char* text, float size, ImU32 ink) {
        const float ratio = size / ImGui::GetFontSize();
        const ImVec2 extent = ImGui::CalcTextSize(text);
        dl->AddText(ImGui::GetFont(), size, {center.x - extent.x * ratio * 0.5f, center.y - extent.y * ratio * 0.5f},
                    ink, text);
    };

    // Always draw sleek top-right Menu pill (with compact hamburger icon + Menu text).
    if (!menu_open) {
        const ImVec2 m0(kMenuBtnX0 * w, kMenuBtnY0 * h);
        const ImVec2 m1(kMenuBtnX1 * w, kMenuBtnY1 * h);
        dl->AddRectFilled(m0, m1, IM_COL32(12, 20, 35, 195), 22.f * u);
        dl->AddRect(m0, m1, IM_COL32(242, 204, 122, 200), 22.f * u, 0, 2.f * u);
        const float cy = (m0.y + m1.y) * 0.5f;
        const float bx = m0.x + 22.f * u;
        for (int row = -1; row <= 1; ++row) {
            dl->AddLine({bx, cy + row * 9.f * u}, {bx + 24.f * u, cy + row * 9.f * u},
                        IM_COL32(242, 204, 122, 235), 2.8f * u);
        }
        label({(m0.x + m1.x) * 0.5f + 16.f * u, cy}, "Menu", 28.f * u, IM_COL32(244, 246, 252, 245));
    }

    if (menu_open || choice_active || text_entry_active || !VwSettings::Get().touch_controls) {
        return;
    }

    const float opacity = std::clamp(VwSettings::Get().touch_opacity.load(), 20, 100) / 100.0f;
    const float tscale = std::clamp(VwSettings::Get().touch_scale.load(), 70, 130) / 100.0f;
    auto with_alpha = [&](ImU32 col) -> ImU32 {
        const int a = int(((col >> 24) & 0xff) * opacity);
        return (col & 0x00ffffffu) | (ImU32(std::clamp(a, 0, 255)) << 24);
    };

    uint32_t held_mask = 0;
    uint8_t lx = 128, ly = 128;
    {
        std::scoped_lock tlock{touch_pad_mutex};
        held_mask = touch_buttons_mask;
        lx = touch_lx;
        ly = touch_ly;
    }

    // Left virtual analog stick with subtle directional ring.
    const ImVec2 sc(kStickCx * w, kStickCy * h);
    const float sr = kStickRadius * tscale * h;
    dl->AddCircleFilled(sc, sr, with_alpha(IM_COL32(14, 22, 36, 125)), 36);
    dl->AddCircle(sc, sr, with_alpha(IM_COL32(228, 206, 158, 175)), 36, 2.2f * u);
    dl->AddCircle(sc, sr * 0.55f, with_alpha(IM_COL32(228, 206, 158, 55)), 28, 1.2f * u);
    const bool stick_moved = (lx != 128 || ly != 128);
    const ImVec2 knob(sc.x + ((float(lx) - 128.0f) / 127.0f) * sr * 0.62f,
                      sc.y + ((float(ly) - 128.0f) / 127.0f) * sr * 0.62f);
    dl->AddCircleFilled(knob, sr * 0.36f,
                        with_alpha(stick_moved ? IM_COL32(244, 206, 122, 235) : IM_COL32(220, 200, 154, 180)), 28);
    dl->AddCircle(knob, sr * 0.36f, with_alpha(IM_COL32(255, 245, 220, 220)), 28, 2.f * u);

    // Virtual buttons: ergonomic shoulder pills, directional D-pad arrows, PS-accented face buttons.
    for (const auto& b : kTouchButtons) {
        const ImVec2 c(b.cx * w, b.cy * h);
        const float r = b.r * tscale * h;
        const bool pressed = (held_mask & b.mask) != 0;
        const bool is_shoulder = (b.mask == 0x000400u || b.mask == 0x000100u ||
                                  b.mask == 0x000800u || b.mask == 0x000200u);
        const bool is_center = (b.mask == 0x100000u || b.mask == 0x000008u);
        const bool is_dpad = (b.mask == 0x000010u || b.mask == 0x000040u ||
                              b.mask == 0x000080u || b.mask == 0x000020u);

        ImU32 ring_col = pressed ? IM_COL32(255, 234, 170, 255) : IM_COL32(220, 202, 160, 175);
        ImU32 fill_col = pressed ? IM_COL32(236, 194, 108, 215) : IM_COL32(14, 22, 36, 138);
        ImU32 ink_col = pressed ? IM_COL32(16, 20, 30, 255) : IM_COL32(242, 244, 250, 240);

        // Signature PlayStation face-button color accents
        if (!pressed) {
            if (b.mask == 0x001000u) { ink_col = IM_COL32(102, 224, 178, 245); ring_col = IM_COL32(102, 224, 178, 170); }
            else if (b.mask == 0x002000u) { ink_col = IM_COL32(250, 118, 118, 245); ring_col = IM_COL32(250, 118, 118, 170); }
            else if (b.mask == 0x004000u) { ink_col = IM_COL32(126, 186, 255, 245); ring_col = IM_COL32(126, 186, 255, 170); }
            else if (b.mask == 0x008000u) { ink_col = IM_COL32(238, 138, 206, 245); ring_col = IM_COL32(238, 138, 206, 170); }
        }

        if (is_shoulder || is_center) {
            const float hw = r * (is_shoulder ? 1.28f : 1.32f);
            const float hh = r * (is_shoulder ? 0.72f : 0.66f);
            const ImVec2 p0(c.x - hw, c.y - hh), p1(c.x + hw, c.y + hh);
            dl->AddRectFilled(p0, p1, with_alpha(fill_col), hh);
            dl->AddRect(p0, p1, with_alpha(ring_col), hh, 0, 2.2f * u);
            label(c, b.label, hh * 0.88f, with_alpha(ink_col));
            continue;
        }

        if (is_dpad) {
            const float hs = r * 0.90f;
            const ImVec2 p0(c.x - hs, c.y - hs), p1(c.x + hs, c.y + hs);
            dl->AddRectFilled(p0, p1, with_alpha(fill_col), 14.f * u);
            dl->AddRect(p0, p1, with_alpha(ring_col), 14.f * u, 0, 2.f * u);
            const float a = hs * 0.42f;
            const ImU32 arrow_ink = with_alpha(ink_col);
            if (b.mask == 0x000010u) dl->AddTriangleFilled({c.x, c.y - a}, {c.x - a, c.y + a * 0.7f}, {c.x + a, c.y + a * 0.7f}, arrow_ink);
            else if (b.mask == 0x000040u) dl->AddTriangleFilled({c.x, c.y + a}, {c.x - a, c.y - a * 0.7f}, {c.x + a, c.y - a * 0.7f}, arrow_ink);
            else if (b.mask == 0x000080u) dl->AddTriangleFilled({c.x - a, c.y}, {c.x + a * 0.7f, c.y - a}, {c.x + a * 0.7f, c.y + a}, arrow_ink);
            else dl->AddTriangleFilled({c.x + a, c.y}, {c.x - a * 0.7f, c.y - a}, {c.x - a * 0.7f, c.y + a}, arrow_ink);
            continue;
        }

        dl->AddCircleFilled(c, r, with_alpha(fill_col), 28);
        dl->AddCircle(c, r, with_alpha(ring_col), 28, 2.2f * u);
        const float d = r * 0.36f, stroke = 4.2f * u;
        const ImU32 glyph = with_alpha(ink_col);
        switch (b.mask) {
        case 0x001000u:
            dl->AddTriangle({c.x, c.y - d * 1.15f}, {c.x - d, c.y + d * 0.72f}, {c.x + d, c.y + d * 0.72f}, glyph, stroke);
            break;
        case 0x002000u:
            dl->AddCircle(c, d * 0.96f, glyph, 24, stroke);
            break;
        case 0x004000u:
            dl->AddLine({c.x - d, c.y - d}, {c.x + d, c.y + d}, glyph, stroke);
            dl->AddLine({c.x - d, c.y + d}, {c.x + d, c.y - d}, glyph, stroke);
            break;
        case 0x008000u:
            dl->AddRect({c.x - d * 0.92f, c.y - d * 0.92f}, {c.x + d * 0.92f, c.y + d * 0.92f}, glyph, 2.f * u, 0, stroke);
            break;
        default:
            label(c, b.label, r * 0.50f, glyph);
        }
    }
}
#endif

void ImageTab() {
    namespace G = VwGraphics;
    auto& s = VwSettings::Get();
    ImGui::SeparatorText("Display");
    if (BeginRows("##display")) {
#ifndef __ANDROID__
        ChoiceRow("Display mode", s.display_mode, G::DisplayModeNames.data(), nullptr, G::DisplayModeCount,
                  "Windowed, borderless window or exclusive fullscreen.");
#endif
        ChoiceRow("Screen fit", s.screen_fit, G::ScreenFitNames.data(), nullptr, G::ScreenFitCount,
                  "How the game fits a screen of another shape (such as 16:10): Fit keeps aspect with bars, "
                  "Stretch fills the whole screen without cropping.");
#ifndef __ANDROID__
        ImGui::BeginDisabled(s.display_mode != G::Windowed);
        ChoiceRow("Window size", s.window_size, G::WindowSizeNames.data(), nullptr, int(G::WindowSizes.size()),
                  "The window's size in Windowed mode. Fit screen is the largest that fits your screen; a "
                  "larger size is shrunk to fit. The window can also be resized by dragging its edge.");
        ImGui::EndDisabled();
#endif
        CheckRow("VSync", s.vsync, "Waits for the monitor: no tearing, a little more input delay.");
        ImGui::EndTable();
    }
    const int iw = s.image_width, ih = s.image_height, ww = s.window_width, wh = s.window_height;
    const bool upscaling = iw < ww && ih < wh;
    const bool downscaling = iw > ww || ih > wh;
    const bool rcas_blocked = s.rcas && !s.rcas_applied;
    ImGui::SeparatorText("Scaling and sharpening");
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
    ImGui::SeparatorText("Information");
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
    ImGui::SeparatorText("Frame rate");
    if (BeginRows("##frame_rate")) {
        ImGui::BeginDisabled(std::getenv("VW_FPS_LIMIT") && *std::getenv("VW_FPS_LIMIT"));
        ChoiceRow("FPS limit", s.fps_limit, G::FpsLimitNames.data(), G::FpsLimits.data(), int(G::FpsLimits.size()),
                  "Shows fewer frames per second: less GPU work, heat and battery use (handhelds, laptops). "
                  "The game keeps its normal speed. On a 60 Hz screen 30 is the smoothest; 40 suits a 120 Hz "
                  "or variable refresh screen (Steam Deck: set the screen to 40 Hz too).");
        ImGui::EndDisabled();
        ImGui::EndTable();
    }
    ImGui::SeparatorText("Applied on restart");
    if (BeginRows("##restart")) {
        static const char* const resolution_labels[] = {"Native (1080p)", "720p (less GPU work)",
                                                        "900p (less GPU work)", "1800p (supersampling)",
                                                        "4K (supersampling)",
#ifdef __ANDROID__
                                                        "540p (lower resolution)",
#endif
        };
#ifdef __ANDROID__
        CheckRow("Lower resolution effects", s.reduced_effects,
                 "Draw 720p offscreen layers at 640 x 360. This can soften lighting and shadows. "
                 "The main image keeps your selected resolution.");
#endif
        static_assert(std::size(resolution_labels) == G::Resolutions.size());
        ChoiceRow("Render resolution", s.render_resolution, resolution_labels, nullptr, int(G::Resolutions.size()),
                  "Above 1080p, supersampling: drawn larger and averaged down to the window (smoother "
                  "edges, sharper art, more GPU work). 720p and 900p: less GPU work for weak GPUs, softer image; the "
                  "layout stays the same.");
        static const char* const aspect_labels[] = {"16:9", "21:9 (ultrawide)", "32:9 (super ultrawide)", "16:10 (Steam Deck)"};
        ChoiceRow("Aspect ratio (experimental)", s.aspect_ratio, aspect_labels, nullptr, int(G::AspectRatios.size()),
                  "Wider than 16:9: more of the scene at the sides, for an ultrawide monitor. Menus and "
                  "text stay 16:9 in the middle. On a 16:9 screen it shows black bars above and below. "
                  "Experimental: not yet tested on an ultrawide monitor; reports are welcome (README, "
                  "Ultrawide).");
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
}

// The remapping as vw.ini keeps it (key_map, pad_map); saved when the menu closes.
void StoreButtonMaps() {
    char spec[1024];
    runtime_pad_spec(1, spec, sizeof(spec));
    VwSettings::SetText("key_map", spec);
    runtime_pad_spec(0, spec, sizeof(spec));
    VwSettings::SetText("pad_map", spec);
    dirty = true;
}

// Called from HandleEvent (imgui_mutex held) while a button waits for its new key or pad button.
bool HandleBindingEvent(const SDL_Event& event) {
    if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
        const SDL_Scancode code = event.key.scancode;
        const char* name = SDL_GetScancodeName(code);
        // Esc cancels; Insert opens the menu; vw.ini can't hold names with , | or =.
        if (code != SDL_SCANCODE_ESCAPE && code != SDL_SCANCODE_INSERT && binding_keyboard && name && *name &&
            !std::strpbrk(name, ",|=")) {
            runtime_pad_bind(1, binding_button, int(code));
            StoreButtonMaps();
        }
        binding_button = -1;
        return true;
    }
    if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        if (!binding_keyboard) {
            runtime_pad_bind(0, binding_button, event.gbutton.button);
            StoreButtonMaps();
        }
        binding_button = -1; // on a key binding, any pad button cancels
        return true;
    }
    return event.type == SDL_EVENT_KEY_UP || event.type == SDL_EVENT_GAMEPAD_BUTTON_UP;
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
#ifdef __ANDROID__
        if (ChooseOption("Button icons", &selected, names, 4)) {
#else
        if (ChooseOption("##button_icons", &selected, names, 4)) {
#endif
            VwSettings::SetText("button_icons", selected ? keys[selected] : "");
            dirty = true;
        }
    }
    {
        // stick_dead_zone= (src/runtime_pad.c): sticks that rest off centre drift without it.
        auto& s = VwSettings::Get();
        int zone = s.stick_dead_zone;
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Stick dead zone");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
        if (ImGui::SliderInt("##stick_dead_zone", &zone, 0, VwSettings::StickDeadZoneMax, "%d%%",
                             ImGuiSliderFlags_AlwaysClamp)) {
            Store(s.stick_dead_zone, zone, true);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("How far a stick moves before the game sees it. Raise it if the cursor or "
                              "camera drifts by itself.");
        }
    }
#ifdef __ANDROID__
    if (BeginRows("##touch")) {
        CheckRow("Show on-screen controls", VwSettings::Get().touch_controls);
        ImGui::EndTable();
    }
    ImGui::TextWrapped("Tap a binding, then press the new key or controller button.");
#else
    ImGui::TextWrapped("Choose a box, then press the new key or controller button (Esc cancels). Applied at "
                       "once. Sticks and triggers stay as they are; keyboard sticks: WASD and the arrow keys.");
#endif
    if (ImGui::BeginTable("##controls", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("PS4 button", ImGuiTableColumnFlags_WidthStretch, 0.8f);
        ImGui::TableSetupColumn("Keyboard", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Controller", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableHeadersRow();
        for (int i = 0; i < count; ++i) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(labels[i]);
            for (int keyboard = 1; keyboard >= 0; --keyboard) {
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
                }
                if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                    runtime_pad_bind(keyboard, i, -1); // right click: clear
                    StoreButtonMaps();
                }
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
    }
#ifndef __ANDROID__
    ImGui::TextDisabled("Right click a box to clear it.");
#endif
    if (ImGui::Button("Reset keyboard")) {
        runtime_pad_reset(1);
        StoreButtonMaps();
    }
    ImGui::SameLine();
    if (ImGui::Button("Reset controller")) {
        runtime_pad_reset(0);
        StoreButtonMaps();
    }
}

void GameTab();

void OverlayTab() {
    namespace P = VwPerfStats;
    auto& s = VwSettings::Get();
    if (BeginRows("##overlay_on")) {
        CheckRow("Show overlay", s.show_fps, "The performance overlay in a corner of the screen.");
        ImGui::EndTable();
    }
    ImGui::BeginDisabled(!s.show_fps);
    ImGui::SeparatorText("What to show");
    if (ImGui::BeginTable("##overlay_items", 2, ImGuiTableFlags_SizingStretchProp)) {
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
    ImGui::SeparatorText("Appearance");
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
#ifndef __ANDROID__
    GameTab();
#endif
}

void GameTab() {
    auto& s = VwSettings::Get();
    ImGui::SeparatorText("About");
    if (BeginRows("##about")) {
        InfoRow("Game", Platform::game_serial.c_str());
        InfoRow("Renderer", "Native (experimental)");
        static const char* const language_labels[] = {
            "Game default", "Japanese", "Traditional Chinese", "Simplified Chinese", "Korean (needs Unicorn_KO.CPK)",
            "English (Switch text or English patch)", "Fran\xc3\xa7" "ais (Switch text)", "Espa\xc3\xb1" "ol (Switch text)",
            "Deutsch (Switch text)", "Italiano (Switch text)"};
        static_assert(std::size(language_labels) == VwGraphics::TextLanguages.size());
        ChoiceRow("Text language (on restart)", s.text_language, language_labels, nullptr,
                  int(std::size(language_labels)),
                  "Game default: Traditional Chinese on the Asia version; with the English patch, its text "
                  "in the game's English mode (Traditional Chinese shows it the old way). The Switch text "
                  "languages need that language's Unicorn_XX.CPK from your Switch dump in data/languages "
                  "(docs/LANGUAGE_MODS.md).");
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
#ifndef __ANDROID__
        CheckRow("Check for updates at start", s.check_updates,
                 "The start program looks for a newer version of the port and asks before downloading.");
#endif
        ImGui::EndTable();
    }
#ifndef __ANDROID__
    // The start program (launcher/vw_launcher.py) asks for the folder again, then starts the game.
    ImGui::BeginDisabled(!std::getenv("VW_CHOOSE_GAME_COMMAND"));
    if (ImGui::Button("Change game folder (restarts the game)")) {
        VwSettings::Save();
        runtime_restart_with("VW_CHOOSE_GAME_COMMAND");
    }
    ImGui::EndDisabled();
#endif
}

// Startup options changed since this launch (applied by "Apply and restart").
int RestartChanges() {
    const auto& s = VwSettings::Get();
    int changes = 0;
#ifdef __ANDROID__
    changes += s.reduced_effects != s.startup_reduced_effects;
#endif
    return changes + (s.render_resolution != s.startup_render_resolution) + (s.aspect_ratio != s.startup_aspect_ratio) +
           (s.text_language != s.startup_text_language) + (s.renderer != s.startup_renderer);
}

#ifdef __ANDROID__
#include "android_menu.h"
#endif

void Menu() {
#ifdef __ANDROID__
    AndroidMenu();
    return;
#endif
    auto& s = VwSettings::Get();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(760.0f * base_scale, viewport->WorkSize.x * 0.95f),
                                    std::min(680.0f * base_scale, viewport->WorkSize.y * 0.9f)),
                             ImGuiCond_Appearing);
    bool keep_open = true;
    // vw: the game's own title (param.sfo), not a fixed one. The menu font has Latin letters
    // only: the Asia version's Chinese title showed as boxes.
    static const std::string heading = [] {
        const std::string_view title = Platform::game_title;
        const bool latin = std::all_of(title.begin(), title.end(), [](char c) { return (unsigned char)c < 0x80; });
        return std::string(title.empty() || !latin ? "PC settings" : title) + "  (Insert / R3+L2)";
    }();
    if (!ImGui::Begin(heading.c_str(), &keep_open, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }
    footer_help = nullptr;
    constexpr int TabCount = 4;
    const ImGuiIO& io = ImGui::GetIO();
    if (!io.WantTextInput) {
        const int step = ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || ImGui::IsKeyPressed(ImGuiKey_E, false) ? 1
                         : ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_Q, false)
                             ? -1
                             : 0;
        if (step) {
            requested_tab = (s.menu_tab + step + TabCount) % TabCount;
        }
    }
    const float footer = ImGui::GetFrameHeightWithSpacing() * 2.0f + ImGui::GetTextLineHeightWithSpacing() * 2.0f;
    if (ImGui::BeginTabBar("##tabs")) {
        static const char* const tabs[TabCount] = {"Image", "Performance", "Controls", "Overlay"};
        for (int tab = 0; tab < TabCount; ++tab) {
            const ImGuiTabItemFlags flags = requested_tab == tab ? ImGuiTabItemFlags_SetSelected : 0;
            if (!ImGui::BeginTabItem(tabs[tab], nullptr, flags)) {
                continue;
            }
            if (s.menu_tab != tab && requested_tab < 0) {
                s.menu_tab = tab;
                dirty = true;
            }
            if (ImGui::BeginChild("##body", ImVec2(0, -footer))) {
                switch (tab) {
                case 0: ImageTab(); break;
                case 1: PerformanceTab(); break;
                case 2: ControlsTab(); break;
                default: OverlayTab(); break;
                }
            }
            ImGui::EndChild();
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
    ImGui::TextDisabled("%s", footer_help ? footer_help : "L1 / R1 or Q / E: switch tabs. Settings are saved in vw.ini.");
    ImGui::PopTextWrapPos();
    if (const int changes = RestartChanges()) {
        ImGui::TextColored(ImVec4(0.85f, 0.72f, 0.45f, 1.0f), "%d change%s need%s a restart (unsaved progress is lost).",
                           changes, changes == 1 ? "" : "s", changes == 1 ? "s" : "");
        ImGui::SameLine();
        if (std::getenv("VW_RESTART_COMMAND")) {
            if (ImGui::Button("Apply and restart")) {
                // The new launch confirms the options once the game shows; run.py restores the
                // previous ones if it never does (restart_unconfirmed).
                s.restart_unconfirmed = true;
                VwSettings::Save();
                runtime_restart();
            }
        } else {
            if (ImGui::Button("Save for next launch")) {
                VwSettings::Save();
            }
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
        if (ImGui::Button("Cancel")) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    const float close_width = ImGui::CalcTextSize("Close").x + ImGui::GetStyle().FramePadding.x * 2;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - close_width);
    if (ImGui::Button("Close")) {
        keep_open = false;
    }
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
    ImGuiWindowFlags choice_flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                    ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing;
#ifndef __ANDROID__
    choice_flags |= ImGuiWindowFlags_NoInputs;
#endif
    ImGui::Begin("##choice", nullptr, choice_flags);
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
#ifdef __ANDROID__
        if (ImGui::IsItemClicked()) {
            choice_index = i;
            choice_result = i;
            choice_active = false;
            RetireChoiceTextures();
        }
#endif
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
    float right_edge = viewport->WorkPos.x + viewport->WorkSize.x - pad;
#ifdef __ANDROID__
    if (corner == 1) right_edge = viewport->WorkPos.x + viewport->WorkSize.x * kMenuBtnX0 - pad;
#endif
    ImGui::SetNextWindowPos(ImVec2(right ? right_edge : viewport->WorkPos.x + pad,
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
    ImGui::TextColored(ImVec4(0.85f, 0.72f, 0.45f, 1.0f), "Keyboard keys (F1 closes)");
    ImGui::Separator();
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
    ImGui::Separator();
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
    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 4.0f;
    style.Colors[ImGuiCol_WindowBg].w = 0.92f;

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
    // Font atlas plus the save list pictures and real PS4 trophy PNG icons.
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
#ifdef __ANDROID__
        if (trophy_stream) SDL_DestroyAudioStream(trophy_stream);
        trophy_stream = nullptr;
#endif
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
        return event.type == SDL_EVENT_KEY_UP || event.type == SDL_EVENT_GAMEPAD_BUTTON_UP;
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
#ifdef __ANDROID__
    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST || event.type == SDL_EVENT_DID_ENTER_BACKGROUND) {
        ReleaseTouchPad();
    }
    if (HandleAndroidTouchEvent(event)) {
        return true;
    }
#endif
    if (choice_active && !menu_open) {
#ifdef __ANDROID__
        // Allow touch-synthesized mouse clicks to select items in ChoiceBox.
        if (event.type == SDL_EVENT_MOUSE_MOTION) {
            const float density = PixelDensity(event.motion.windowID);
            ImGui::GetIO().AddMousePosEvent(event.motion.x * density, event.motion.y * density);
            return true;
        }
        if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
            if (event.button.button == SDL_BUTTON_LEFT) {
                ImGui::GetIO().AddMouseButtonEvent(0, event.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
            }
            return true;
        }
#endif
        return HandleChoiceEvent(event);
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
        if (const ImGuiKey key = KeyFromGamepad(button); key != ImGuiKey_None) {
            io.AddKeyEvent(key, down);
        }
        return true;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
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

// After "Apply and restart", the new options are kept once the game has shown about ten
// seconds of frames after loading (run.py restores the previous ones otherwise).
void ConfirmRestart() {
    static u32 frames = 0;
    auto& s = VwSettings::Get();
    if (!s.restart_unconfirmed || ++frames < 600) {
        return;
    }
    s.restart_unconfirmed = false;
    VwSettings::Save();
    std::puts("Settings: graphics options confirmed after restart");
}

bool Visible() {
#ifdef __ANDROID__
    return initialized;
#else
    const auto& s = VwSettings::Get();
    return initialized && (menu_open || text_entry_active || choice_active ||
                           choice_retiring || s.show_fps || key_legend_open || KeyHintShowing());
#endif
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
#ifdef __ANDROID__
    ReleaseTouchPad();
#endif
    choice_active = true;
}

int PollChoice() {
    return choice_result;
}

void SetTextEntry(bool active, const std::string& prompt, const std::string& text) {
    std::scoped_lock lock{imgui_mutex};
#ifdef __ANDROID__
    if (active) ReleaseTouchPad();
#endif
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

void Render(VkCommandBuffer cmdbuf, VkImageView view, VkExtent2D extent, bool inside_rendering) {
    const float ms = last_frame_ms;
    ConfirmRestart();
    if (!Visible()) {
        return;
    }
    std::scoped_lock lock{imgui_mutex};
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(extent.width), float(extent.height));
    io.DeltaTime = ms > 0.0f && ms < 1000.0f ? ms / 1000.0f : 1.0f / 60.0f;
    // UI scale follows the display height (1080p = 1).
    const float scale = std::max(float(extent.height) / 1080.0f, 0.75f);
    if (std::abs(scale - base_scale) > 0.01f) {
        ImGuiStyle& style = ImGui::GetStyle();
        style.ScaleAllSizes(scale / base_scale);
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
#ifdef __ANDROID__
    if (!menu_open) DrawAndroidTouchOverlay(io.DisplaySize);
    TrophyBanner();
#endif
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
    if (!inside_rendering) vkCmdBeginRendering(cmdbuf, &rendering);
    {
        // Font atlas uploads submit to the graphics queue themselves.
        std::scoped_lock submit_lock{Platform::queue_mutex};
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmdbuf);
    }
    if (!inside_rendering) vkCmdEndRendering(cmdbuf);
}

} // namespace VwOverlay

extern "C" void vwgpu_quit(void) {
    VwSettings::Save();
    SDL_Event quit{};
    quit.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&quit);
}

extern "C" int vwgpu_touch_pad_state(uint32_t* buttons, uint8_t* lx, uint8_t* ly, uint8_t* rx,
                                     uint8_t* ry, uint8_t* l2, uint8_t* r2) {
#ifdef __ANDROID__
    std::scoped_lock tlock{VwOverlay::touch_pad_mutex};
    if (!VwSettings::Get().touch_controls) return 0;
    const uint32_t m = VwOverlay::touch_buttons_mask;
    if (buttons) *buttons = m;
    if (lx) *lx = VwOverlay::touch_lx;
    if (ly) *ly = VwOverlay::touch_ly;
    if (rx) *rx = 128;
    if (ry) *ry = 128;
    if (l2) *l2 = (m & 0x100u) ? 255 : 0;
    if (r2) *r2 = (m & 0x200u) ? 255 : 0;
    return 1;
#else
    (void)buttons; (void)lx; (void)ly; (void)rx; (void)ry; (void)l2; (void)r2;
    return 0;
#endif
}
