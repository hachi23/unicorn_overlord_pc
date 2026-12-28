// SPDX-License-Identifier: GPL-2.0-or-later
// Touch-first Android in-game menu and authentic PS4-style trophy notifications.
// Included inside VwOverlay anonymous namespace with ImGui context and imgui_mutex held.
#include "trophy_trp.h"

extern "C" const char* android_trophy_pop(int* id);
extern "C" int android_trophy_list(const char** names, uint64_t* ticks, int capacity, int reveal);
extern "C" int android_trophy_grade(int id);
extern "C" const char* android_trophy_desc(int id, int reveal);

constexpr const char* grade_names[] = {"", "Platinum", "Gold", "Silver", "Bronze"};
constexpr ImU32 grade_colors[] = {
    0,
    IM_COL32(158, 224, 255, 255), // Platinum (ice blue-silver)
    IM_COL32(248, 206, 118, 255), // Gold
    IM_COL32(214, 224, 240, 255), // Silver
    IM_COL32(232, 160, 110, 255), // Bronze
};
constexpr ImU32 grade_glows[] = {
    0,
    IM_COL32(120, 205, 255, 95),
    IM_COL32(248, 198, 92, 90),
    IM_COL32(195, 210, 232, 75),
    IM_COL32(224, 148, 96, 75),
};

// Crisp metallic PS4-style trophy cup silhouette drawn at (cx, cy) with radius r.
void DrawTrophyCup(ImDrawList* dl, ImVec2 c, float r, ImU32 color, ImU32 rim) {
    const float s = r / 26.f;
    // Left and right handles
    dl->AddCircle({c.x - 14.f * s, c.y - 4.f * s}, 7.f * s, color, 16, 2.8f * s);
    dl->AddCircle({c.x + 14.f * s, c.y - 4.f * s}, 7.f * s, color, 16, 2.8f * s);
    // Main chalice bowl
    dl->AddRectFilled({c.x - 13.f * s, c.y - 14.f * s}, {c.x + 13.f * s, c.y + 7.f * s},
                      color, 11.f * s, ImDrawFlags_RoundCornersBottom);
    // Specular highlight along top rim
    dl->AddLine({c.x - 11.f * s, c.y - 12.f * s}, {c.x + 11.f * s, c.y - 12.f * s}, rim, 2.4f * s);
    // Stem and tiered pedestal base
    dl->AddRectFilled({c.x - 3.2f * s, c.y + 6.f * s}, {c.x + 3.2f * s, c.y + 15.f * s}, color, 1.5f * s);
    dl->AddRectFilled({c.x - 10.f * s, c.y + 14.f * s}, {c.x + 10.f * s, c.y + 18.f * s}, color, 2.f * s);
    dl->AddRectFilled({c.x - 13.f * s, c.y + 17.5f * s}, {c.x + 13.f * s, c.y + 21.f * s}, rim, 2.f * s);
}

// ---- Touch-first custom widgets ----

// Section card header with subtle gold accent rule.
void TouchSection(const char* title, float u) {
    ImGui::Spacing();
    ImGui::TextColored(ImVec4(0.95f, 0.80f, 0.48f, 1.0f), "%s", title);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    ImGui::GetWindowDrawList()->AddLine(p, {p.x + w, p.y}, IM_COL32(242, 204, 122, 55), 2.f * u);
    ImGui::Dummy({0, 10.f * u});
}

// Animated-feel pill toggle switch row with label + concise subtitle.
bool TouchToggleRow(const char* id, const char* label, const char* subtitle, bool value, float u,
                    bool disabled = false) {
    ImGui::PushID(id);
    if (disabled) ImGui::BeginDisabled();
    const float avail = ImGui::GetContentRegionAvail().x;
    const float row_h = subtitle && *subtitle ? 104.f * u : 84.f * u;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1 = {p0.x + avail, p0.y + row_h};
    auto* dl = ImGui::GetWindowDrawList();
    const bool clicked = ImGui::InvisibleButton("##row", {avail, row_h});
    const bool hovered = ImGui::IsItemHovered();
    const ImU32 card_bg = hovered ? IM_COL32(28, 43, 68, 255) : IM_COL32(20, 32, 52, 240);
    dl->AddRectFilled(p0, p1, card_bg, 16.f * u);
    dl->AddRect(p0, p1, value ? IM_COL32(62, 178, 152, 130) : IM_COL32(55, 78, 112, 110), 16.f * u, 0, 1.8f * u);

    const float pad_x = 24.f * u;
    const float sw_w = 114.f * u, sw_h = 56.f * u;
    const float text_max_w = avail - sw_w - pad_x * 3.f;
    auto* font = ImGui::GetFont();
    const float title_sz = 30.f * u;
    const float sub_sz = 22.f * u;
    const float title_y = subtitle && *subtitle ? (p0.y + 18.f * u) : (p0.y + (row_h - title_sz) * 0.5f);
    dl->AddText(font, title_sz, {p0.x + pad_x, title_y},
                disabled ? IM_COL32(130, 145, 168, 200) : IM_COL32(238, 244, 252, 255), label);
    if (subtitle && *subtitle) {
        dl->AddText(font, sub_sz, {p0.x + pad_x, p0.y + 56.f * u}, IM_COL32(152, 172, 200, 230),
                    subtitle, nullptr, text_max_w);
    }

    // Pill switch on the right
    const ImVec2 sw0 = {p1.x - pad_x - sw_w, p0.y + (row_h - sw_h) * 0.5f};
    const ImVec2 sw1 = {sw0.x + sw_w, sw0.y + sw_h};
    const ImU32 track = value ? IM_COL32(42, 160, 138, 255) : IM_COL32(48, 62, 86, 255);
    dl->AddRectFilled(sw0, sw1, track, sw_h * 0.5f);
    const float knob_r = sw_h * 0.39f;
    const float knob_x = value ? (sw1.x - sw_h * 0.5f) : (sw0.x + sw_h * 0.5f);
    dl->AddCircleFilled({knob_x, (sw0.y + sw1.y) * 0.5f}, knob_r, IM_COL32(248, 250, 255, 255), 24);
    if (disabled) ImGui::EndDisabled();
    ImGui::PopID();
    ImGui::Dummy({0, 8.f * u});
    return clicked;
}

void TouchToggleAtomic(const char* label, const char* subtitle, std::atomic<bool>& target, float u,
                       bool disabled = false) {
    bool v = target.load();
    if (TouchToggleRow(label, label, subtitle, v, u, disabled)) {
        Store(target, !v, true);
    }
}

// Inline segmented pill selector for 2..4 choices (zero popups needed!).
void TouchSegmentRow(const char* label, const char* subtitle, std::atomic<int>& target,
                     const char* const* labels, const int* values, int count, float u, bool disabled = false) {
    ImGui::PushID(label);
    if (disabled) ImGui::BeginDisabled();
    const float avail = ImGui::GetContentRegionAvail().x;
    const float header_h = subtitle && *subtitle ? 72.f * u : 44.f * u;
    const float btn_h = 68.f * u;
    const float pad = 20.f * u;
    const float total_h = header_h + btn_h + pad * 1.4f;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1 = {p0.x + avail, p0.y + total_h};
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, IM_COL32(20, 32, 52, 240), 16.f * u);
    dl->AddRect(p0, p1, IM_COL32(55, 78, 112, 110), 16.f * u, 0, 1.6f * u);

    auto* font = ImGui::GetFont();
    dl->AddText(font, 29.f * u, {p0.x + pad, p0.y + 14.f * u}, IM_COL32(238, 244, 252, 255), label);
    if (subtitle && *subtitle) {
        dl->AddText(font, 21.f * u, {p0.x + pad, p0.y + 48.f * u}, IM_COL32(152, 172, 200, 230), subtitle);
    }

    int current = 0;
    for (int i = 0; i < count; ++i) {
        if ((values ? values[i] : i) == target.load()) current = i;
    }

    const float gap = 10.f * u;
    const float inner_w = avail - pad * 2.f;
    const float cell_w = (inner_w - gap * (count - 1)) / float(count);
    ImGui::SetCursorScreenPos({p0.x + pad, p0.y + header_h + 6.f * u});
    for (int i = 0; i < count; ++i) {
        if (i) ImGui::SameLine(0, gap);
        const bool sel = (i == current);
        ImGui::PushStyleColor(ImGuiCol_Button, sel ? IM_COL32(42, 148, 134, 255) : IM_COL32(31, 46, 72, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, sel ? IM_COL32(52, 168, 152, 255) : IM_COL32(45, 65, 98, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(240, 198, 110, 255));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 12.f * u);
        if (ImGui::Button(labels[i], {cell_w, btn_h})) {
            Store(target, values ? values[i] : i, !sel);
        }
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(3);
    }
    ImGui::SetCursorScreenPos({p0.x, p1.y + 10.f * u});
    ImGui::Dummy({0, 0});
    if (disabled) ImGui::EndDisabled();
    ImGui::PopID();
}

// Large card button that opens a big touch-friendly modal picker for 5+ options.
bool TouchPickerRow(const char* label, const char* subtitle, int* current,
                    const char* const* labels, int count, float u) {
    ImGui::PushID(label);
    const float avail = ImGui::GetContentRegionAvail().x;
    const float row_h = subtitle && *subtitle ? 104.f * u : 88.f * u;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1 = {p0.x + avail, p0.y + row_h};
    auto* dl = ImGui::GetWindowDrawList();
    if (ImGui::InvisibleButton("##pick", {avail, row_h})) {
        ImGui::OpenPopup("##modal");
    }
    const bool hovered = ImGui::IsItemHovered();
    dl->AddRectFilled(p0, p1, hovered ? IM_COL32(28, 43, 68, 255) : IM_COL32(20, 32, 52, 240), 16.f * u);
    dl->AddRect(p0, p1, IM_COL32(55, 78, 112, 120), 16.f * u, 0, 1.6f * u);

    const float pad = 24.f * u;
    auto* font = ImGui::GetFont();
    const float title_y = subtitle && *subtitle ? (p0.y + 18.f * u) : (p0.y + (row_h - 30.f * u) * 0.5f);
    dl->AddText(font, 30.f * u, {p0.x + pad, title_y}, IM_COL32(238, 244, 252, 255), label);
    if (subtitle && *subtitle) {
        dl->AddText(font, 21.f * u, {p0.x + pad, p0.y + 56.f * u}, IM_COL32(152, 172, 200, 230), subtitle);
    }

    // Current value pill on right
    const char* cur = (*current >= 0 && *current < count) ? labels[*current] : "";
    const float val_sz = 26.f * u;
    const float ratio = val_sz / ImGui::GetFontSize();
    const ImVec2 ext = ImGui::CalcTextSize(cur);
    const float pill_w = std::min(avail * 0.44f, ext.x * ratio + 54.f * u);
    const float pill_h = 56.f * u;
    const ImVec2 pv0 = {p1.x - pad - pill_w, p0.y + (row_h - pill_h) * 0.5f};
    const ImVec2 pv1 = {pv0.x + pill_w, pv0.y + pill_h};
    dl->AddRectFilled(pv0, pv1, IM_COL32(34, 52, 82, 255), 12.f * u);
    dl->AddRect(pv0, pv1, IM_COL32(242, 204, 122, 140), 12.f * u, 0, 1.5f * u);
    dl->AddText(font, val_sz, {pv0.x + 18.f * u, pv0.y + (pill_h - val_sz) * 0.5f},
                IM_COL32(248, 224, 165, 255), cur);

    bool changed = false;
    const auto screen = ImGui::GetIO().DisplaySize;
    const int cols = count > 5 ? 2 : 1;
    ImGui::SetNextWindowPos({screen.x * 0.5f, screen.y * 0.5f}, ImGuiCond_Always, {0.5f, 0.5f});
    ImGui::SetNextWindowSize({screen.x * (cols == 2 ? 0.84f : 0.56f), 0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 20.f * u);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 14.f * u);
    if (ImGui::BeginPopupModal("##modal", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove)) {
        ImGui::SetWindowFontScale(1.65f * u / base_scale);
        ImGui::TextColored(ImVec4(0.95f, 0.80f, 0.48f, 1.0f), "%s", label);
        ImGui::Separator();
        ImGui::Spacing();
        const float cell = (ImGui::GetContentRegionAvail().x - (cols - 1) * 14.f * u) / float(cols);
        for (int i = 0; i < count; ++i) {
            if (i % cols) ImGui::SameLine(0, 14.f * u);
            const bool sel = (*current == i);
            ImGui::PushStyleColor(ImGuiCol_Button, sel ? IM_COL32(42, 148, 134, 255) : IM_COL32(31, 46, 72, 255));
            if (ImGui::Button(labels[i], {cell, 86.f * u})) {
                *current = i;
                changed = !sel;
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopStyleColor();
        }
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(50, 62, 82, 255));
        if (ImGui::Button("Cancel", {-FLT_MIN, 76.f * u})) ImGui::CloseCurrentPopup();
        ImGui::PopStyleColor();
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    ImGui::PopID();
    ImGui::Dummy({0, 8.f * u});
    return changed;
}

void TouchPickerAtomic(const char* label, const char* subtitle, std::atomic<int>& target,
                       const char* const* labels, const int* values, int count, float u) {
    int current = 0;
    for (int i = 0; i < count; ++i) {
        if ((values ? values[i] : i) == target.load()) current = i;
    }
    if (TouchPickerRow(label, subtitle, &current, labels, count, u)) {
        Store(target, values ? values[current] : current, true);
    }
}

// Touch-friendly stepper + slider row: [-] [====slider====] [+] with crisp value badge.
void TouchStepperRow(const char* label, const char* subtitle, std::atomic<int>& target,
                     int lo, int hi, int step, const char* fmt, float u, bool disabled = false) {
    ImGui::PushID(label);
    if (disabled) ImGui::BeginDisabled();
    const float avail = ImGui::GetContentRegionAvail().x;
    const float header_h = subtitle && *subtitle ? 72.f * u : 46.f * u;
    const float ctrl_h = 68.f * u;
    const float pad = 20.f * u;
    const float total_h = header_h + ctrl_h + pad * 1.35f;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1 = {p0.x + avail, p0.y + total_h};
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, IM_COL32(20, 32, 52, 240), 16.f * u);
    dl->AddRect(p0, p1, IM_COL32(55, 78, 112, 110), 16.f * u, 0, 1.6f * u);

    int v = target.load();
    char val_buf[32];
    std::snprintf(val_buf, sizeof(val_buf), fmt, v);

    auto* font = ImGui::GetFont();
    dl->AddText(font, 29.f * u, {p0.x + pad, p0.y + 14.f * u}, IM_COL32(238, 244, 252, 255), label);
    const float vsz = 27.f * u;
    const float vw = ImGui::CalcTextSize(val_buf).x * (vsz / ImGui::GetFontSize());
    dl->AddText(font, vsz, {p1.x - pad - vw, p0.y + 14.f * u}, IM_COL32(248, 212, 126, 255), val_buf);
    if (subtitle && *subtitle) {
        dl->AddText(font, 21.f * u, {p0.x + pad, p0.y + 46.f * u}, IM_COL32(152, 172, 200, 230), subtitle);
    }

    const float btn_w = 88.f * u;
    const float gap = 12.f * u;
    const float slider_w = std::max(80.f * u, avail - pad * 2.f - btn_w * 2.f - gap * 2.f);
    ImGui::SetCursorScreenPos({p0.x + pad, p0.y + header_h + 6.f * u});
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 12.f * u);
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(34, 52, 82, 255));
    if (ImGui::Button("-", {btn_w, ctrl_h})) {
        Store(target, std::clamp(v - step, lo, hi), true);
    }
    ImGui::SameLine(0, gap);
    ImGui::SetNextItemWidth(slider_w);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(14, 23, 38, 255));
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, IM_COL32(242, 204, 122, 255));
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, IM_COL32(255, 224, 150, 255));
    int sv = target.load();
    if (ImGui::SliderInt("##s", &sv, lo, hi, "", ImGuiSliderFlags_AlwaysClamp)) {
        Store(target, std::clamp(sv, lo, hi), true);
    }
    ImGui::PopStyleColor(3);
    ImGui::SameLine(0, gap);
    if (ImGui::Button("+", {btn_w, ctrl_h})) {
        Store(target, std::clamp(v + step, lo, hi), true);
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    ImGui::SetCursorScreenPos({p0.x, p1.y + 10.f * u});
    ImGui::Dummy({0, 0});
    if (disabled) ImGui::EndDisabled();
    ImGui::PopID();
}

void TouchInfoRow(const char* label, const char* value, float u) {
    const float avail = ImGui::GetContentRegionAvail().x;
    const float row_h = 58.f * u;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1 = {p0.x + avail, p0.y + row_h};
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, IM_COL32(16, 26, 44, 210), 12.f * u);
    auto* font = ImGui::GetFont();
    const float sz = 25.f * u;
    const float y = p0.y + (row_h - sz) * 0.5f;
    dl->AddText(font, sz, {p0.x + 20.f * u, y}, IM_COL32(160, 178, 205, 255), label);
    const float vw = ImGui::CalcTextSize(value).x * (sz / ImGui::GetFontSize());
    dl->AddText(font, sz, {p1.x - 20.f * u - vw, y}, IM_COL32(236, 242, 250, 255), value);
    ImGui::Dummy({avail, row_h + 6.f * u});
}

// ---- Authentic PS4-Style Trophy Chime & Unlock Notification Banner ----

SDL_AudioStream* trophy_stream = nullptr;
void TrophyChime(int grade) {
    // Rich crystalline 48 kHz synthesized two-tone bell with shimmering overtones
    // (inspired by console trophy notifications; Platinum/Gold add a subtle airy harmonic).
    if (!trophy_stream) {
        const SDL_AudioSpec spec{SDL_AUDIO_F32, 1, 48000};
        trophy_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
        if (!trophy_stream) return;
        SDL_ResumeAudioStreamDevice(trophy_stream);
    }
    const bool special = (grade == 1 || grade == 2);
    static const auto make_sound = [](bool bright) {
        std::array<float, 48000> samples{}; // 1.0 s crisp crystalline tail
        for (int i = 0; i < int(samples.size()); ++i) {
            const float t = float(i) / 48000.f;
            auto ping = [](float dt, float f0, float amp, float decay) {
                if (dt < 0.f) return 0.f;
                const float env = std::min(1.f, dt * 320.f) * std::exp(-decay * dt);
                const float w = 6.2831853f * f0 * dt;
                return amp * env * (0.68f * std::sin(w) + 0.22f * std::sin(w * 2.0f) + 0.10f * std::sin(w * 3.01f));
            };
            // Signature bright upward fifth + airy octave shimmer
            float s = ping(t, 1046.50f, 0.16f, 7.5f)        // C6
                    + ping(t - 0.085f, 1567.98f, 0.20f, 4.6f) // G6
                    + ping(t - 0.085f, 3135.96f, 0.055f, 6.2f); // G7 sparkle
            if (bright) {
                s += ping(t - 0.175f, 2093.00f, 0.14f, 3.8f); // C7 celebratory shimmer
            }
            samples[i] = std::clamp(s, -0.85f, 0.85f);
        }
        return samples;
    };
    static const auto regular_sound = make_sound(false);
    static const auto special_sound = make_sound(true);
    const auto& snd = special ? special_sound : regular_sound;
    SDL_PutAudioStreamData(trophy_stream, snd.data(), int(snd.size() * sizeof(float)));
    SDL_FlushAudioStream(trophy_stream);
}

int preview_trophy_id = -1;
int preview_cycle = 0;

void TrophyBanner() {
    static const char* name = nullptr;
    static int id = -1;
    static double start = 0.0;
    const double now = ImGui::GetTime();
    constexpr double kTotalDuration = 4.6;
    if (name && now - start >= kTotalDuration) name = nullptr;
    if (!name) {
        name = android_trophy_pop(&id);
        if (!name && preview_trophy_id >= 0) {
            id = preview_trophy_id;
            preview_trophy_id = -1;
            const char* names[64]{};
            uint64_t ticks[64]{};
            if (android_trophy_list(names, ticks, 64, 1) > id) {
                name = names[id];
            } else {
                name = "Unicorn Overlord";
            }
        }
        if (!name) return;
        start = now;
        TrophyChime(android_trophy_grade(id));
    }

    const float t = float(now - start);
    // Smooth cubic ease-out slide-in (0..0.34s), hold (0.34..4.15s), smooth cubic slide-out (4.15..4.60s)
    auto ease_out = [](float x) { float a = 1.f - x; return 1.f - a * a * a; };
    auto ease_in = [](float x) { return x * x * x; };
    float slide = 1.f;
    float alpha = 1.f;
    if (t < 0.34f) {
        slide = ease_out(std::clamp(t / 0.34f, 0.f, 1.f));
        alpha = std::clamp(t / 0.22f, 0.f, 1.f);
    } else if (t > 4.15f) {
        const float out = std::clamp((t - 4.15f) / 0.45f, 0.f, 1.f);
        slide = 1.f - ease_in(out);
        alpha = 1.f - out;
    }

    auto* dl = ImGui::GetForegroundDrawList();
    const ImVec2 ds = ImGui::GetIO().DisplaySize;
    const float u = ds.y / 1080.f;
    const float h = 136.f * u;
    const float width = std::min(740.f * u, ds.x * 0.72f);
    const float margin_x = 34.f * u;
    const float y = 34.f * u;
    const float x = margin_x - (1.f - slide) * (width + margin_x + 24.f * u);

    const int grade = android_trophy_grade(id);
    const ImU32 gcol = grade_colors[grade];
    auto fade_col = [&](ImU32 col) -> ImU32 {
        const int a = int(((col >> 24) & 0xff) * alpha);
        return (col & 0x00ffffffu) | (ImU32(std::clamp(a, 0, 255)) << 24);
    };

    // Soft PS4-style drop shadow
    dl->AddRectFilled({x + 6.f * u, y + 8.f * u}, {x + width + 6.f * u, y + h + 8.f * u},
                      fade_col(IM_COL32(0, 0, 0, 140)), 22.f * u);
    // Dark PS4 translucent slate glass card
    dl->AddRectFilled({x, y}, {x + width, y + h}, fade_col(IM_COL32(16, 20, 30, 242)), 20.f * u);
    // Subtle top sheen & outer rim
    dl->AddRectFilled({x + 2.f * u, y + 2.f * u}, {x + width - 2.f * u, y + h * 0.45f},
                      fade_col(IM_COL32(255, 255, 255, 11)), 18.f * u, ImDrawFlags_RoundCornersTop);
    dl->AddRect({x, y}, {x + width, y + h}, fade_col(IM_COL32(255, 255, 255, 42)), 20.f * u, 0, 1.8f * u);

    // Subtle specular sweep across the banner at t = 0.25..0.95s
    if (t >= 0.22f && t <= 1.00f) {
        const float p = (t - 0.22f) / 0.78f;
        const float sx = x + p * width;
        dl->AddRectFilled({std::max(x, sx - 42.f * u), y + 2.f * u},
                          {std::min(x + width, sx + 42.f * u), y + h - 2.f * u},
                          fade_col(IM_COL32(255, 255, 255, 20)), 12.f * u);
    }

    // Left artwork frame: real PS4 trophy PNG from trophy00.trp (or crisp vector trophy cup fallback)
    const float icon_sz = 96.f * u;
    const ImVec2 i0 = {x + 20.f * u, y + (h - icon_sz) * 0.5f};
    const ImVec2 i1 = {i0.x + icon_sz, i0.y + icon_sz};
    dl->AddRectFilled(i0, i1, fade_col(IM_COL32(24, 34, 52, 255)), 14.f * u);
    if (ImTextureData* tex = AndroidTrophyArt::Instance().GetIcon(id)) {
        dl->AddImageRounded(tex->GetTexRef(), i0, i1, {0, 0}, {1, 1}, fade_col(IM_COL32_WHITE), 12.f * u);
    } else {
        DrawTrophyCup(dl, {(i0.x + i1.x) * 0.5f, (i0.y + i1.y) * 0.5f}, icon_sz * 0.36f,
                      fade_col(gcol), fade_col(IM_COL32(255, 252, 240, 235)));
    }
    // Metallic grade border around icon
    dl->AddRect(i0, i1, fade_col(gcol), 14.f * u, 0, 2.6f * u);

    // Text column (authentic PS4 layout: [trophy cup] "Trophy Earned!" + Grade badge / Bold Title)
    const float tx = i1.x + 22.f * u;
    const float max_tw = (x + width) - tx - 22.f * u;
    auto* font = ImGui::GetFont();

    // Mini metallic trophy cup icon next to header
    DrawTrophyCup(dl, {tx + 14.f * u, y + 36.f * u}, 14.f * u,
                  fade_col(gcol), fade_col(IM_COL32(255, 255, 255, 220)));
    const char* sub_heading = (grade == 1) ? "Platinum Trophy Earned!" : "Trophy Earned!";
    dl->AddText(font, 24.f * u, {tx + 38.f * u, y + 23.f * u}, fade_col(IM_COL32(204, 214, 228, 245)), sub_heading);

    // Grade pill on top-right of banner
    const char* gname = grade_names[grade];
    const float gsz = 20.f * u;
    const float gw = ImGui::CalcTextSize(gname).x * (gsz / ImGui::GetFontSize()) + 24.f * u;
    const ImVec2 gp0 = {x + width - 20.f * u - gw, y + 20.f * u};
    const ImVec2 gp1 = {x + width - 20.f * u, y + 50.f * u};
    dl->AddRectFilled(gp0, gp1, fade_col(grade_glows[grade]), 15.f * u);
    dl->AddRect(gp0, gp1, fade_col(gcol), 15.f * u, 0, 1.3f * u);
    dl->AddText(font, gsz, {gp0.x + 12.f * u, gp0.y + 4.f * u}, fade_col(gcol), gname);

    // Bold Trophy Name (auto-fitted cleanly)
    const float raw_w = std::max(1.f, ImGui::CalcTextSize(name).x);
    const float title_sz = std::min(34.f * u, max_tw * ImGui::GetFontSize() / raw_w);
    dl->AddText(font, title_sz, {tx, y + 66.f * u}, fade_col(IM_COL32_WHITE), name);

    // Subtle grade accent bar along bottom edge
    dl->AddRectFilled({x + 20.f * u, y + h - 4.f * u}, {x + width - 20.f * u, y + h - 1.f * u},
                      fade_col(gcol), 2.f * u);
}

// ---- Redesigned Touch-First Tabs ----

void AndroidDisplayTab(float u) {
    namespace G = VwGraphics;
    auto& s = VwSettings::Get();
    TouchSection("Display", u);
    TouchSegmentRow("Screen fit", "Keep 16:9 aspect ratio with bars or stretch to fill display",
                    s.screen_fit, G::ScreenFitNames.data(), nullptr, G::ScreenFitCount, u);
    TouchToggleAtomic("VSync", "Sync frames to display refresh (reduces tearing)", s.vsync, u);

    const int iw = s.image_width, ih = s.image_height, ww = s.window_width, wh = s.window_height;
    const bool rcas_blocked = s.rcas && !s.rcas_applied;
    TouchSection("Upscaling & Sharpening", u);
    TouchSegmentRow("Anime4K", "Art restoration & 2x upscaling (higher GPU load)",
                    s.anime4k, G::Anime4kNames.data(), nullptr, G::Anime4kCount, u);
    TouchToggleAtomic("FSR 1 Upscaling", "Upscale lower render resolutions (720p/540p) to display", s.fsr1, u);
    TouchToggleAtomic("Sharpening (RCAS)",
                      rcas_blocked ? "Enable FSR 1 when rendering below display size" : "Crisp final image sharpening",
                      s.rcas, u, rcas_blocked);
    TouchStepperRow("Sharpening strength", "Controls RCAS sharpening intensity",
                    s.rcas_strength, 0, 100, 5, "%d%%", u, !s.rcas || rcas_blocked);

    TouchSection("Live Resolution Info", u);
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%d x %d", iw, ih);
    TouchInfoRow("Game image", buf, u);
    std::snprintf(buf, sizeof(buf), "%d x %d", ww, wh);
    TouchInfoRow("Display frame", buf, u);
    TouchInfoRow("Active sharpening", s.rcas_applied ? "Applied" : "Off", u);
}

void AndroidPerformanceTab(float u) {
    namespace G = VwGraphics;
    auto& s = VwSettings::Get();
    TouchSection("Frame Rate", u);
    static const char* const fps_short[] = {"Uncapped", "30 FPS", "40 FPS", "60 FPS"};
    static const int fps_vals[] = {0, 30, 40, 60};
    const bool env_locked = std::getenv("VW_FPS_LIMIT") && *std::getenv("VW_FPS_LIMIT");
    TouchSegmentRow("FPS limit", "Lower cap reduces heat and battery drain while keeping full speed",
                    s.fps_limit, fps_short, fps_vals, 4, u, env_locked);

    TouchToggleAtomic("Adaptive thermal limit",
                      "Cap at 40 or 30 FPS when hot. Recover after a minute of cooling.",
                      s.adaptive_thermal, u, env_locked);
    TouchSection("Quality (Applied on Restart)", u);
    TouchToggleAtomic("Lower resolution effects",
                      "Render 720p lighting/mask layers at 640x360 (recommended for 60 FPS)",
                      s.reduced_effects, u);
    static const char* const res_labels[] = {
        "Native (1080p)", "720p (Faster)", "900p (Balanced)",
        "1800p (Supersample)", "4K (Supersample)", "540p (Max FPS)"
    };
    static_assert(std::size(res_labels) == G::Resolutions.size());
    TouchPickerAtomic("Render resolution", "Lower resolution greatly increases FPS on warm devices",
                      s.render_resolution, res_labels, nullptr, int(G::Resolutions.size()), u);
    static const char* const aspect_labels[] = {"16:9", "21:9", "32:9", "16:10"};
    TouchSegmentRow("Aspect ratio", "Wider modes expand gameplay view (menus stay 16:9)",
                    s.aspect_ratio, aspect_labels, nullptr, int(G::AspectRatios.size()), u);
}

void AndroidControlsTab(float u) {
    auto& s = VwSettings::Get();
    TouchSection("On-Screen Virtual Gamepad", u);
    TouchToggleAtomic("Show virtual gamepad", "Auto-hides when a Bluetooth or USB controller is used",
                      s.touch_controls, u);
    TouchStepperRow("Touch button opacity", "Transparency of on-screen controls",
                    s.touch_opacity, 20, 100, 5, "%d%%", u, !s.touch_controls);
    TouchStepperRow("Touch button size", "Scale of on-screen D-pad, stick, and face buttons",
                    s.touch_scale, 70, 130, 5, "%d%%", u, !s.touch_controls);

    TouchSection("Controller Settings", u);
    static const char* const icon_keys[] = {"auto", "playstation", "xbox", "nintendo"};
    static const char* const icon_names[] = {"Auto", "PlayStation", "Xbox", "Nintendo"};
    const std::string cur_icon = VwSettings::Text("button_icons");
    int icon_idx = 0;
    for (int i = 1; i < 4; ++i) if (cur_icon == icon_keys[i]) icon_idx = i;
    static std::atomic<int> icon_atomic{0};
    icon_atomic.store(icon_idx);
    TouchSegmentRow("Button prompts", "Prompt icons shown in-game", icon_atomic, icon_names, nullptr, 4, u);
    if (icon_atomic.load() != icon_idx) {
        const int sel = icon_atomic.load();
        VwSettings::SetText("button_icons", sel ? icon_keys[sel] : "");
        dirty = true;
    }
    TouchStepperRow("Stick dead zone", "Increase if analog sticks drift near center",
                    s.stick_dead_zone, 0, VwSettings::StickDeadZoneMax, 1, "%d%%", u);

    TouchSection("Button Remapping", u);
    static int remap_mode = 0; // 0 = Controller, 1 = Keyboard
    static std::atomic<int> remap_atomic{0};
    static const char* const mode_labels[] = {"Controller", "Keyboard"};
    remap_atomic.store(remap_mode);
    TouchSegmentRow("Input device", "Tap any action below, then press the new button or key",
                    remap_atomic, mode_labels, nullptr, 2, u);
    remap_mode = remap_atomic.load();

    static const char* const labels[] = {
        "Cross", "Circle", "Square", "Triangle", "L1", "R1", "L2", "R2",
        "L3", "R3", "Options", "Touchpad", "D-pad Up", "D-pad Down", "D-pad Left", "D-pad Right"
    };
    const int count = std::min(runtime_pad_button_count(), int(std::size(labels)));
    const int kb = remap_mode == 1 ? 1 : 0;
    const float avail = ImGui::GetContentRegionAvail().x;
    const float col_w = (avail - 14.f * u) * 0.5f;
    for (int i = 0; i < count; ++i) {
        if (i % 2) ImGui::SameLine(0, 14.f * u);
        char desc[128];
        if (binding_button == i && binding_keyboard == bool(kb)) {
            std::snprintf(desc, sizeof(desc), "%s: press now...", labels[i]);
        } else {
            char cur[96];
            runtime_pad_describe(kb, i, cur, sizeof(cur));
            std::snprintf(desc, sizeof(desc), "%s  ·  %s", labels[i], cur[0] ? cur : "None");
        }
        ImGui::PushID(i);
        const bool waiting = (binding_button == i && binding_keyboard == bool(kb));
        ImGui::PushStyleColor(ImGuiCol_Button, waiting ? IM_COL32(220, 165, 65, 255) : IM_COL32(26, 40, 64, 255));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 12.f * u);
        if (ImGui::Button(desc, {col_w, 72.f * u})) {
            binding_button = i;
            binding_keyboard = (kb != 0);
        }
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        ImGui::PopID();
    }
    ImGui::Spacing();
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 12.f * u);
    if (ImGui::Button(kb ? "Reset keyboard defaults" : "Reset controller defaults", {avail, 72.f * u})) {
        runtime_pad_reset(kb);
        StoreButtonMaps();
    }
    ImGui::PopStyleVar();
}

void AndroidOverlayTab(float u) {
    auto& s = VwSettings::Get();
    TouchSection("Performance HUD", u);
    TouchToggleAtomic("Show performance overlay", "Displays live FPS, frame time, and stats on screen",
                      s.show_fps, u);
    if (!s.show_fps) return;

    // Live preview pill
    {
        const std::string text = OverlayText();
        TouchInfoRow("Live preview", text.empty() ? "(select items below)" : text.c_str(), u);
    }

    TouchSection("Metrics to Display", u);
    static const char* const names[] = {
        "FPS", "Frame Time", "Resolution", "GPU Load", "CPU Usage", "RAM", "VRAM"
    };
    const float avail = ImGui::GetContentRegionAvail().x;
    const float chip_w = (avail - 14.f * u) * 0.5f;
    for (unsigned item = 0; item < 7; ++item) {
        if (item % 2) ImGui::SameLine(0, 14.f * u);
        const unsigned bit = 1u << item;
        const bool on = (s.overlay_items & bit) != 0;
        ImGui::PushID(int(item));
        ImGui::PushStyleColor(ImGuiCol_Button, on ? IM_COL32(42, 148, 134, 255) : IM_COL32(26, 40, 64, 255));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 14.f * u);
        char lbl[48];
        std::snprintf(lbl, sizeof(lbl), "%s  %s", on ? "[ON]" : "[OFF]", names[item]);
        if (ImGui::Button(lbl, {chip_w, 74.f * u})) {
            s.overlay_items = on ? (s.overlay_items & ~bit) : (s.overlay_items | bit);
            dirty = true;
        }
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        ImGui::PopID();
    }

    TouchSection("HUD Appearance", u);
    static const char* const corners[] = {"Top Left", "Top Right", "Bottom Left", "Bottom Right"};
    TouchSegmentRow("Screen corner", "Anchor position for the HUD", s.overlay_corner, corners, nullptr, 4, u);
    static const char* const layouts[] = {"Compact line", "Stacked list"};
    TouchSegmentRow("Layout style", "Single horizontal bar or multi-line stack", s.overlay_layout, layouts, nullptr, 2, u);
    TouchStepperRow("HUD font size", "Text zoom percentage", s.overlay_scale, 50, 300, 10, "%d%%", u);
    TouchStepperRow("HUD background opacity", "0% for transparent text only", s.overlay_opacity, 0, 100, 10, "%d%%", u);
}

void AndroidGameTab(float u) {
    auto& s = VwSettings::Get();
    TouchSection("Gameplay Options", u);
    TouchToggleAtomic("Unlock True Zenoiran", "Offer True Zenoiran difficulty on New Game without a cleared save",
                      s.unlock_true_zenoiran, u);
    VwSettings::SyncTrueZenoiran();

    static const char* const preview_labels[] = {"Exact", "Imperfect", "Hidden"};
    TouchSegmentRow("Battle preview", "Exact vanilla forecast, 5-run average, or hidden (applies live)",
                    s.battle_preview, preview_labels, nullptr, 3, u);
    VwSettings::SyncBattlePreview();

    TouchToggleAtomic("Freeze battle timer", "Pause the stage countdown clock (applies live)",
                      s.battle_timer_freeze, u);
    VwSettings::SyncBattleTimer();

    TouchSection("Language & Build Info", u);
    static const char* const language_labels[] = {
        "Game default", "Japanese", "Traditional Chinese", "Simplified Chinese", "Korean (needs CPK)",
        "English", "Fran\xc3\xa7" "ais", "Espa\xc3\xb1" "ol", "Deutsch", "Italiano"
    };
    static_assert(std::size(language_labels) == VwGraphics::TextLanguages.size());
    TouchPickerAtomic("Text language (restart)", "Requires Switch language CPK in mods/languages for EU/KO",
                      s.text_language, language_labels, nullptr, int(std::size(language_labels)), u);
    TouchInfoRow("Game ID", Platform::game_serial.c_str(), u);
    TouchInfoRow("Renderer", "Native Vulkan (ARM64 AOT)", u);
    TouchInfoRow("Logs folder", "Downloads/UnicornOverlord/", u);
}

void AndroidTrophyTab(float u) {
    const char* names[64]{};
    uint64_t ticks[64]{};
    static bool reveal = false;
    const int total = android_trophy_list(names, ticks, 64, reveal ? 1 : 0);
    if (!total) {
        ImGui::TextWrapped("Trophy storage unavailable. Your existing data has been preserved.");
        return;
    }
    int earned = 0, g_counts[5] = {}, g_totals[5] = {};
    for (int i = 0; i < total; ++i) {
        const int g = android_trophy_grade(i);
        if (g >= 1 && g <= 4) ++g_totals[g];
        if (ticks[i]) {
            ++earned;
            if (g >= 1 && g <= 4) ++g_counts[g];
        }
    }

    // PS4-style Trophy Summary Card
    const float avail = ImGui::GetContentRegionAvail().x;
    const float sum_h = 152.f * u;
    const ImVec2 sp0 = ImGui::GetCursorScreenPos();
    const ImVec2 sp1 = {sp0.x + avail, sp0.y + sum_h};
    auto* dl = ImGui::GetWindowDrawList();
    auto* font = ImGui::GetFont();
    dl->AddRectFilled(sp0, sp1, IM_COL32(18, 30, 50, 248), 18.f * u);
    dl->AddRect(sp0, sp1, IM_COL32(242, 204, 122, 110), 18.f * u, 0, 1.8f * u);

    char pct[48];
    std::snprintf(pct, sizeof(pct), "%d%%   ·   %d / %d Trophies", earned * 100 / total, earned, total);
    dl->AddText(font, 32.f * u, {sp0.x + 24.f * u, sp0.y + 18.f * u}, IM_COL32(248, 224, 165, 255), pct);

    // Grade breakdown (Platinum / Gold / Silver / Bronze)
    float gx = sp0.x + 24.f * u;
    const float gy = sp0.y + 68.f * u;
    for (int g = 1; g <= 4; ++g) {
        DrawTrophyCup(dl, {gx + 14.f * u, gy + 12.f * u}, 14.f * u, grade_colors[g], IM_COL32(255, 255, 255, 220));
        char gb[32];
        std::snprintf(gb, sizeof(gb), "%s %d/%d", grade_names[g], g_counts[g], g_totals[g]);
        dl->AddText(font, 23.f * u, {gx + 36.f * u, gy}, grade_colors[g], gb);
        gx += 196.f * u;
    }

    // Progress bar inside summary card
    const ImVec2 pb0 = {sp0.x + 24.f * u, sp1.y - 28.f * u};
    const ImVec2 pb1 = {sp1.x - 24.f * u, sp1.y - 14.f * u};
    dl->AddRectFilled(pb0, pb1, IM_COL32(32, 46, 70, 255), 7.f * u);
    if (earned > 0) {
        const float fill = std::max(14.f * u, (pb1.x - pb0.x) * float(earned) / float(total));
        dl->AddRectFilled(pb0, {pb0.x + fill, pb1.y}, IM_COL32(242, 204, 122, 255), 7.f * u);
    }
    ImGui::Dummy({avail, sum_h + 12.f * u});

    // Action row: Test PS4 Notification (cycles Bronze/Silver/Gold/Platinum) + Show Hidden toggle
    const float btn_w = (avail - 14.f * u) * 0.5f;
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 14.f * u);
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(42, 148, 134, 255));
    if (ImGui::Button("Preview PS4 Notification", {btn_w, 76.f * u})) {
        static constexpr int sample_ids[] = {17, 11, 16, 0}; // Bronze, Silver, Gold, Platinum
        preview_trophy_id = sample_ids[preview_cycle % 4];
        ++preview_cycle;
    }
    ImGui::PopStyleColor();
    ImGui::SameLine(0, 14.f * u);
    ImGui::PushStyleColor(ImGuiCol_Button, reveal ? IM_COL32(190, 140, 58, 255) : IM_COL32(34, 52, 82, 255));
    if (ImGui::Button(reveal ? "Hide Hidden Trophies" : "Show Hidden Trophies", {btn_w, 76.f * u})) {
        reveal = !reveal;
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    ImGui::Dummy({0, 10.f * u});

    // PS4-style Trophy Cards List with real TROPxxx.PNG artwork
    const float card_h = 112.f * u;
    const float icon_sz = 82.f * u;
    const float win_top = ImGui::GetWindowPos().y - card_h;
    const float win_bot = ImGui::GetWindowPos().y + ImGui::GetWindowHeight() + card_h;
    for (int i = 0; i < total; ++i) {
        const ImVec2 c0 = ImGui::GetCursorScreenPos();
        const ImVec2 c1 = {c0.x + avail, c0.y + card_h};
        ImGui::Dummy({avail, card_h + 8.f * u});
        // Only decode/draw visible cards so opening the tab is instantaneous!
        if (c1.y < win_top || c0.y > win_bot) continue;

        const bool unlocked = ticks[i] != 0;
        const int g = android_trophy_grade(i);
        const ImU32 gcol = grade_colors[g];
        dl->AddRectFilled(c0, c1, unlocked ? IM_COL32(22, 36, 58, 245) : IM_COL32(15, 23, 38, 220), 14.f * u);
        dl->AddRect(c0, c1, unlocked ? gcol : IM_COL32(48, 64, 92, 110), 14.f * u, 0, unlocked ? 2.f * u : 1.2f * u);

        const ImVec2 i0 = {c0.x + 15.f * u, c0.y + (card_h - icon_sz) * 0.5f};
        const ImVec2 i1 = {i0.x + icon_sz, i0.y + icon_sz};
        dl->AddRectFilled(i0, i1, IM_COL32(12, 18, 30, 255), 10.f * u);
        if (ImTextureData* tex = AndroidTrophyArt::Instance().GetIcon(i)) {
            dl->AddImageRounded(tex->GetTexRef(), i0, i1, {0, 0}, {1, 1},
                                unlocked ? IM_COL32_WHITE : IM_COL32(140, 150, 170, 150), 10.f * u);
        } else {
            DrawTrophyCup(dl, {(i0.x + i1.x) * 0.5f, (i0.y + i1.y) * 0.5f}, icon_sz * 0.34f,
                          unlocked ? gcol : IM_COL32(95, 108, 128, 200), IM_COL32(255, 255, 255, 160));
        }
        dl->AddRect(i0, i1, unlocked ? gcol : IM_COL32(70, 86, 112, 140), 10.f * u, 0, 1.8f * u);

        const float tx = i1.x + 18.f * u;
        const float text_w = (c1.x - 16.f * u) - tx;
        dl->AddText(font, 28.f * u, {tx, c0.y + 16.f * u},
                    unlocked ? IM_COL32(246, 249, 255, 255) : IM_COL32(172, 188, 210, 235), names[i]);
        const char* desc = android_trophy_desc(i, reveal ? 1 : 0);
        dl->AddText(font, 21.f * u, {tx, c0.y + 52.f * u},
                    unlocked ? IM_COL32(180, 198, 224, 240) : IM_COL32(120, 136, 160, 210),
                    desc, nullptr, text_w);

        // Bottom-right status: Grade + Earned timestamp (or Locked)
        char meta[64];
        if (unlocked) {
            const time_t seconds = time_t(ticks[i] / 1000000) - 62135596800LL;
            struct tm local{};
            char date[32] = "";
            if (localtime_r(&seconds, &local)) strftime(date, sizeof(date), "%Y-%m-%d %H:%M", &local);
            std::snprintf(meta, sizeof(meta), "%s  ·  Earned %s", grade_names[g], date);
        } else {
            std::snprintf(meta, sizeof(meta), "%s  ·  Locked", grade_names[g]);
        }
        dl->AddText(font, 19.f * u, {tx, c0.y + 82.f * u}, unlocked ? gcol : IM_COL32(118, 134, 158, 200), meta);
    }
}

void AndroidMenu() {
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const float u = size.y / 1080.f;
    auto& s = VwSettings::Get();

    // Dimmed backdrop behind the touch menu
    ImGui::GetBackgroundDrawList()->AddRectFilled({0, 0}, size, IM_COL32(6, 10, 18, 185));

    const float pad_x = size.x * 0.03f, pad_y = size.y * 0.035f;
    ImGui::SetNextWindowPos({pad_x, pad_y});
    ImGui::SetNextWindowSize({size.x - pad_x * 2.f, size.y - pad_y * 2.f});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 22.f * u);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 14.f * u);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {18.f * u, 16.f * u});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {22.f * u, 22.f * u});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {14.f * u, 12.f * u});
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 32.f * u);
    ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, 46.f * u);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(11, 18, 32, 248));
    ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(242, 204, 122, 95));
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(30, 45, 70, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(44, 68, 104, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(58, 92, 136, 255));

    ImGui::Begin("##phone", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::SetWindowFontScale(1.52f * u / base_scale);

    constexpr const char* pages[] = {"Display", "Performance", "Controls", "Overlay", "Game", "Trophies"};
    constexpr int count = int(std::size(pages));
    static int page = 0;
    if (requested_tab >= 0) {
        page = std::clamp(requested_tab, 0, count - 1);
        requested_tab = -1;
    }
    const int step = int(ImGui::IsKeyPressed(ImGuiKey_GamepadR1)) - int(ImGui::IsKeyPressed(ImGuiKey_GamepadL1));
    int next = (page + step + count) % count;

    const float total_w = ImGui::GetContentRegionAvail().x;
    const float rail_w = std::clamp(total_w * 0.22f, 320.f * u, 420.f * u);

    // ---- Left Navigation Rail ----
    if (ImGui::BeginChild("##rail", {rail_w, 0}, ImGuiChildFlags_None)) {
        ImGui::SetWindowFontScale(1.55f * u / base_scale);
        ImGui::TextColored(ImVec4(0.95f, 0.80f, 0.48f, 1.0f), "Unicorn Overlord");
        ImGui::TextDisabled("%s", RestartChanges() ? "Restart needed" : "Touch Menu");
        ImGui::Dummy({0, 12.f * u});

        for (int i = 0; i < count; ++i) {
            const bool active = (i == page);
            const ImVec2 bp0 = ImGui::GetCursorScreenPos();
            ImGui::PushStyleColor(ImGuiCol_Button, active ? IM_COL32(34, 118, 116, 255) : IM_COL32(20, 32, 52, 235));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, active ? IM_COL32(42, 138, 134, 255) : IM_COL32(30, 48, 76, 255));
            if (ImGui::Button(pages[i], {rail_w - 8.f * u, 82.f * u})) next = i;
            ImGui::PopStyleColor(2);
            if (active) {
                ImGui::GetWindowDrawList()->AddRectFilled(
                    {bp0.x + 3.f * u, bp0.y + 12.f * u},
                    {bp0.x + 10.f * u, bp0.y + 70.f * u},
                    IM_COL32(248, 212, 126, 255), 4.f * u);
            }
        }

        // Bottom-pinned Resume & Quit controls
        const float bottom_h = (binding_button >= 0 ? 276.f : 186.f) * u;
        const float remain = ImGui::GetContentRegionAvail().y - bottom_h;
        if (remain > 8.f * u) ImGui::Dummy({0, remain});

        if (binding_button >= 0) {
            ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(160, 112, 42, 255));
            if (ImGui::Button("Clear binding", {rail_w - 8.f * u, 76.f * u})) {
                runtime_pad_bind(binding_keyboard, binding_button, -1);
                StoreButtonMaps();
                binding_button = -1;
            }
            ImGui::PopStyleColor();
        }

        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(242, 204, 122, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(252, 218, 142, 255));
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(16, 24, 38, 255));
        if (ImGui::Button(binding_button >= 0 ? "Cancel bind" : "Resume Game", {rail_w - 8.f * u, 86.f * u})) {
            if (binding_button >= 0) binding_button = -1;
            else SetOpen(false);
        }
        ImGui::PopStyleColor(3);

        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(92, 34, 42, 245));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(126, 44, 54, 255));
        if (ImGui::Button("Quit Game", {rail_w - 8.f * u, 74.f * u})) ImGui::OpenPopup("Leave game?");
        ImGui::PopStyleColor(2);

        const auto screen = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos({screen.x * 0.5f, screen.y * 0.5f}, ImGuiCond_Always, {0.5f, 0.5f});
        if (ImGui::BeginPopupModal("Leave game?", nullptr,
                                   ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove)) {
            ImGui::SetWindowFontScale(1.65f * u / base_scale);
            ImGui::TextColored(ImVec4(0.95f, 0.80f, 0.48f, 1.0f), "Quit Unicorn Overlord?");
            ImGui::Separator();
            ImGui::Spacing();
            ImGui::TextUnformatted("Unsaved progress will be lost.");
            ImGui::Spacing();
            if (ImGui::Button("Cancel", {220.f * u, 84.f * u})) ImGui::CloseCurrentPopup();
            ImGui::SameLine(0, 16.f * u);
            ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(150, 46, 54, 255));
            if (ImGui::Button("Quit", {220.f * u, 84.f * u})) {
                ImGui::CloseCurrentPopup();
                vwgpu_quit();
            }
            ImGui::PopStyleColor();
            ImGui::EndPopup();
        }
    }
    ImGui::EndChild();

    if (next != page) {
        binding_button = -1;
        page = next;
        s.menu_tab = page;
        dirty = true;
    }

    ImGui::SameLine(0, 18.f * u);

    // ---- Right Scrollable Content Pane ----
    footer_help = nullptr;
    ImGui::PushID(page);
    if (ImGui::BeginChild("##options", {0, 0}, ImGuiChildFlags_None, ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
        ImGui::SetWindowFontScale(1.52f * u / base_scale);
        // Smooth vertical touch drag-to-scroll over empty space & labels without fighting sliders.
        static bool dragging = false;
        if (ImGui::IsMouseClicked(0)) {
            dragging = ImGui::IsWindowHovered() &&
                       ImGui::GetIO().MousePos.x <
                           ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - ImGui::GetStyle().ScrollbarSize;
        }
        if (!ImGui::IsMouseDown(0)) dragging = false;
        auto* window = ImGui::GetCurrentWindow();
        const auto active = ImGui::GetActiveID();
        if (dragging && (!active || active == window->MoveId || active == window->RootWindow->MoveId) &&
            ImGui::IsMouseDragging(0, 12.f * u)) {
            ImGui::SetScrollY(ImGui::GetScrollY() - ImGui::GetIO().MouseDelta.y);
        }

        switch (page) {
        case 0: AndroidDisplayTab(u); break;
        case 1: AndroidPerformanceTab(u); break;
        case 2: AndroidControlsTab(u); break;
        case 3: AndroidOverlayTab(u); break;
        case 4: AndroidGameTab(u); break;
        default: AndroidTrophyTab(u); break;
        }
    }
    ImGui::EndChild();
    ImGui::PopID();

    ImGui::End();
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(7);
}
