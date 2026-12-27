// SPDX-License-Identifier: GPL-2.0-or-later
// Authentic PS4-style trophy unlock notification banner, chime, and Trophies tab for PC.
// Included inside VwOverlay anonymous namespace with ImGui context and imgui_mutex held.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>

#include "trophy_trp.h"

extern "C" {
int vw_trophy_pending(void);
const char* vw_trophy_pop(int* id);
int vw_trophy_list(const char** names, uint64_t* ticks, int capacity, int reveal);
int vw_trophy_grade(int id);
const char* vw_trophy_desc(int id, int reveal);
int vw_trophy_scan_all_saves(void);
}

constexpr const char* trophy_grade_names[] = {"", "Platinum", "Gold", "Silver", "Bronze"};
constexpr ImU32 trophy_grade_colors[] = {
    0,
    IM_COL32(158, 224, 255, 255), // Platinum (ice blue-silver)
    IM_COL32(248, 206, 118, 255), // Gold
    IM_COL32(214, 224, 240, 255), // Silver
    IM_COL32(232, 160, 110, 255), // Bronze
};
constexpr ImU32 trophy_grade_glows[] = {
    0,
    IM_COL32(120, 205, 255, 95),
    IM_COL32(248, 198, 92, 90),
    IM_COL32(195, 210, 232, 75),
    IM_COL32(224, 148, 96, 75),
};

// Crisp metallic PS4-style trophy cup silhouette drawn at (cx, cy) with radius r.
void DrawTrophyCup(ImDrawList* dl, ImVec2 c, float r, ImU32 color, ImU32 rim) {
    const float s = r / 26.f;
    dl->AddCircle({c.x - 14.f * s, c.y - 4.f * s}, 7.f * s, color, 16, 2.8f * s);
    dl->AddCircle({c.x + 14.f * s, c.y - 4.f * s}, 7.f * s, color, 16, 2.8f * s);
    dl->AddRectFilled({c.x - 13.f * s, c.y - 14.f * s}, {c.x + 13.f * s, c.y + 7.f * s},
                      color, 11.f * s, ImDrawFlags_RoundCornersBottom);
    dl->AddLine({c.x - 11.f * s, c.y - 12.f * s}, {c.x + 11.f * s, c.y - 12.f * s}, rim, 2.4f * s);
    dl->AddRectFilled({c.x - 3.2f * s, c.y + 6.f * s}, {c.x + 3.2f * s, c.y + 15.f * s}, color, 1.5f * s);
    dl->AddRectFilled({c.x - 10.f * s, c.y + 14.f * s}, {c.x + 10.f * s, c.y + 18.f * s}, color, 2.f * s);
    dl->AddRectFilled({c.x - 13.f * s, c.y + 17.5f * s}, {c.x + 13.f * s, c.y + 21.f * s}, rim, 2.f * s);
}

SDL_AudioStream* trophy_audio_stream = nullptr;
void PlayTrophyChime(int grade) {
    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return;
    }
    if (!trophy_audio_stream) {
        const SDL_AudioSpec spec{SDL_AUDIO_F32, 1, 48000};
        trophy_audio_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
        if (!trophy_audio_stream) return;
        SDL_ResumeAudioStreamDevice(trophy_audio_stream);
    }
    const bool special = (grade == 1 || grade == 2);
    static const auto make_sound = [](bool bright) {
        std::array<float, 48000> samples{};
        for (int i = 0; i < int(samples.size()); ++i) {
            const float t = float(i) / 48000.f;
            auto ping = [](float dt, float f0, float amp, float decay) {
                if (dt < 0.f) return 0.f;
                const float env = std::min(1.f, dt * 320.f) * std::exp(-decay * dt);
                const float w = 6.2831853f * f0 * dt;
                return amp * env * (0.68f * std::sin(w) + 0.22f * std::sin(w * 2.0f) + 0.10f * std::sin(w * 3.01f));
            };
            float s = ping(t, 1046.50f, 0.16f, 7.5f)           // C6
                    + ping(t - 0.085f, 1567.98f, 0.20f, 4.6f)  // G6
                    + ping(t - 0.085f, 3135.96f, 0.055f, 6.2f); // G7 sparkle
            if (bright) {
                s += ping(t - 0.175f, 2093.00f, 0.14f, 3.8f);  // C7 shimmer for Gold/Platinum
            }
            samples[i] = std::clamp(s, -0.85f, 0.85f);
        }
        return samples;
    };
    static const auto regular_sound = make_sound(false);
    static const auto special_sound = make_sound(true);
    const auto& snd = special ? special_sound : regular_sound;
    SDL_PutAudioStreamData(trophy_audio_stream, snd.data(), int(snd.size() * sizeof(float)));
    SDL_FlushAudioStream(trophy_audio_stream);
}

std::atomic<int> preview_trophy_id{-1};
int preview_trophy_cycle = 0;
std::atomic<bool> trophy_banner_showing{false};

bool TrophyBannerActive() {
    return trophy_banner_showing.load(std::memory_order_relaxed) ||
           preview_trophy_id.load(std::memory_order_relaxed) >= 0 ||
           vw_trophy_pending() != 0;
}

void TrophyBanner() {
    static const char* active_name = nullptr;
    static int active_id = -1;
    static std::chrono::steady_clock::time_point banner_start{};
    constexpr double kTotalDuration = 4.6;

    const auto now = std::chrono::steady_clock::now();
    if (active_name) {
        const double elapsed = std::chrono::duration<double>(now - banner_start).count();
        if (elapsed >= kTotalDuration) {
            active_name = nullptr;
            trophy_banner_showing.store(false, std::memory_order_relaxed);
        }
    }
    if (!active_name) {
        active_name = vw_trophy_pop(&active_id);
        if (!active_name) {
            const int pid = preview_trophy_id.exchange(-1, std::memory_order_relaxed);
            if (pid >= 0) {
                active_id = pid;
                const char* names[64]{};
                uint64_t ticks[64]{};
                if (vw_trophy_list(names, ticks, 64, 1) > active_id) {
                    active_name = names[active_id];
                } else {
                    active_name = "Unicorn Overlord";
                }
            }
        }
        if (!active_name) {
            trophy_banner_showing.store(false, std::memory_order_relaxed);
            return;
        }
        banner_start = now;
        trophy_banner_showing.store(true, std::memory_order_relaxed);
        PlayTrophyChime(vw_trophy_grade(active_id));
    }

    const float t = float(std::chrono::duration<double>(now - banner_start).count());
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
    const float u = std::clamp(ds.y / 1080.f, 0.70f, 2.2f);
    const float h = 112.f * u;
    const float width = std::min(560.f * u, ds.x * 0.60f);
    const float margin_x = 28.f * u;
    const float y = 28.f * u;
    const float x = margin_x - (1.f - slide) * (width + margin_x + 24.f * u);

    const int grade = vw_trophy_grade(active_id);
    const ImU32 gcol = trophy_grade_colors[grade];
    auto fade_col = [&](ImU32 col) -> ImU32 {
        const int a = int(((col >> 24) & 0xff) * alpha);
        return (col & 0x00ffffffu) | (ImU32(std::clamp(a, 0, 255)) << 24);
    };

    // Soft PS4-style drop shadow + translucent dark slate glass card
    dl->AddRectFilled({x + 5.f * u, y + 6.f * u}, {x + width + 5.f * u, y + h + 6.f * u},
                      fade_col(IM_COL32(0, 0, 0, 145)), 18.f * u);
    dl->AddRectFilled({x, y}, {x + width, y + h}, fade_col(IM_COL32(16, 20, 30, 242)), 16.f * u);
    dl->AddRectFilled({x + 2.f * u, y + 2.f * u}, {x + width - 2.f * u, y + h * 0.45f},
                      fade_col(IM_COL32(255, 255, 255, 11)), 14.f * u, ImDrawFlags_RoundCornersTop);
    dl->AddRect({x, y}, {x + width, y + h}, fade_col(IM_COL32(255, 255, 255, 42)), 16.f * u, 0, 1.5f * u);

    // Subtle specular sheen sweep across the card on arrival
    if (t >= 0.22f && t <= 1.00f) {
        const float p = (t - 0.22f) / 0.78f;
        const float sx = x + p * width;
        dl->AddRectFilled({std::max(x, sx - 36.f * u), y + 2.f * u},
                          {std::min(x + width, sx + 36.f * u), y + h - 2.f * u},
                          fade_col(IM_COL32(255, 255, 255, 20)), 10.f * u);
    }

    // Left artwork frame: real TROPxxx.PNG from trophy00.trp (or metallic vector trophy cup fallback)
    const float icon_sz = 80.f * u;
    const ImVec2 i0 = {x + 16.f * u, y + (h - icon_sz) * 0.5f};
    const ImVec2 i1 = {i0.x + icon_sz, i0.y + icon_sz};
    dl->AddRectFilled(i0, i1, fade_col(IM_COL32(24, 34, 52, 255)), 12.f * u);
    if (ImTextureData* tex = VwTrophyArt::Instance().GetIcon(active_id)) {
        dl->AddImageRounded(tex->GetTexRef(), i0, i1, {0, 0}, {1, 1}, fade_col(IM_COL32_WHITE), 10.f * u);
    } else {
        DrawTrophyCup(dl, {(i0.x + i1.x) * 0.5f, (i0.y + i1.y) * 0.5f}, icon_sz * 0.36f,
                      fade_col(gcol), fade_col(IM_COL32(255, 252, 240, 235)));
    }
    dl->AddRect(i0, i1, fade_col(gcol), 12.f * u, 0, 2.2f * u);

    // Header line: mini cup + "Trophy Earned!" + grade pill
    const float tx = i1.x + 18.f * u;
    const float max_tw = (x + width) - tx - 18.f * u;
    auto* font = ImGui::GetFont();
    DrawTrophyCup(dl, {tx + 11.f * u, y + 30.f * u}, 11.5f * u,
                  fade_col(gcol), fade_col(IM_COL32(255, 255, 255, 220)));
    const char* heading = (grade == 1) ? "Platinum Trophy Earned!" : "Trophy Earned!";
    dl->AddText(font, 19.f * u, {tx + 30.f * u, y + 19.f * u}, fade_col(IM_COL32(204, 214, 228, 245)), heading);

    const char* gname = trophy_grade_names[grade];
    const float gsz = 16.f * u;
    const float gw = ImGui::CalcTextSize(gname).x * (gsz / ImGui::GetFontSize()) + 20.f * u;
    const ImVec2 gp0 = {x + width - 16.f * u - gw, y + 16.f * u};
    const ImVec2 gp1 = {x + width - 16.f * u, y + 40.f * u};
    dl->AddRectFilled(gp0, gp1, fade_col(trophy_grade_glows[grade]), 12.f * u);
    dl->AddRect(gp0, gp1, fade_col(gcol), 12.f * u, 0, 1.2f * u);
    dl->AddText(font, gsz, {gp0.x + 10.f * u, gp0.y + 3.f * u}, fade_col(gcol), gname);

    // Bold Trophy Name (auto-fitted cleanly)
    const float raw_w = std::max(1.f, ImGui::CalcTextSize(active_name).x);
    const float title_sz = std::min(26.f * u, max_tw * ImGui::GetFontSize() / raw_w);
    dl->AddText(font, title_sz, {tx, y + 54.f * u}, fade_col(IM_COL32_WHITE), active_name);

    // Subtle metallic grade accent bar along bottom edge
    dl->AddRectFilled({x + 16.f * u, y + h - 3.5f * u}, {x + width - 16.f * u, y + h - 1.f * u},
                      fade_col(gcol), 1.5f * u);
}

void FormatTrophyDate(uint64_t ticks, char* out, size_t size) {
    out[0] = 0;
    const time_t seconds = time_t(ticks / 1000000ULL) - 62135596800LL;
    struct tm local{};
#ifdef _WIN32
    if (localtime_s(&local, &seconds) == 0) {
        std::strftime(out, size, "%Y-%m-%d %H:%M", &local);
    }
#else
    if (localtime_r(&seconds, &local) != nullptr) {
        std::strftime(out, size, "%Y-%m-%d %H:%M", &local);
    }
#endif
}

void TrophiesTab() {
    const char* names[64]{};
    uint64_t ticks[64]{};
    static bool reveal_hidden = false;
    static int filter_mode = 0; // 0 = All, 1 = Earned, 2 = Locked
    const int total = vw_trophy_list(names, ticks, 64, reveal_hidden ? 1 : 0);
    if (!total) {
        ImGui::TextWrapped("Trophy storage is unavailable. Your existing trophy file has been preserved.");
        return;
    }

    int earned = 0, g_counts[5] = {}, g_totals[5] = {};
    for (int i = 0; i < total; ++i) {
        const int g = vw_trophy_grade(i);
        if (g >= 1 && g <= 4) ++g_totals[g];
        if (ticks[i]) {
            ++earned;
            if (g >= 1 && g <= 4) ++g_counts[g];
        }
    }

    const float u = base_scale;
    const float avail = ImGui::GetContentRegionAvail().x;
    auto* dl = ImGui::GetWindowDrawList();
    auto* font = ImGui::GetFont();

    // PS4-style Trophy Summary Card
    const float sum_h = 94.f * u;
    const ImVec2 sp0 = ImGui::GetCursorScreenPos();
    const ImVec2 sp1 = {sp0.x + avail, sp0.y + sum_h};
    dl->AddRectFilled(sp0, sp1, IM_COL32(20, 28, 44, 240), 10.f * u);
    dl->AddRect(sp0, sp1, IM_COL32(238, 198, 118, 100), 10.f * u, 0, 1.4f * u);

    char pct[64];
    std::snprintf(pct, sizeof(pct), "%d%%   -   %d / %d Trophies", earned * 100 / total, earned, total);
    dl->AddText(font, 22.f * u, {sp0.x + 16.f * u, sp0.y + 10.f * u}, IM_COL32(248, 224, 165, 255), pct);

    float gx = sp0.x + 16.f * u;
    const float gy = sp0.y + 42.f * u;
    for (int g = 1; g <= 4; ++g) {
        DrawTrophyCup(dl, {gx + 9.f * u, gy + 9.f * u}, 9.5f * u, trophy_grade_colors[g], IM_COL32(255, 255, 255, 220));
        char gb[32];
        std::snprintf(gb, sizeof(gb), "%s %d/%d", trophy_grade_names[g], g_counts[g], g_totals[g]);
        dl->AddText(font, 16.f * u, {gx + 24.f * u, gy}, trophy_grade_colors[g], gb);
        gx += 148.f * u;
    }

    const ImVec2 pb0 = {sp0.x + 16.f * u, sp1.y - 18.f * u};
    const ImVec2 pb1 = {sp1.x - 16.f * u, sp1.y - 9.f * u};
    dl->AddRectFilled(pb0, pb1, IM_COL32(36, 48, 70, 255), 5.f * u);
    if (earned > 0) {
        const float fill = std::max(10.f * u, (pb1.x - pb0.x) * float(earned) / float(total));
        dl->AddRectFilled(pb0, {pb0.x + fill, pb1.y}, IM_COL32(242, 204, 122, 255), 5.f * u);
    }
    ImGui::Dummy({avail, sum_h + 6.f * u});

    // Action row: Preview PS4 Notification + Scan Saves + Show Hidden + Filter
    if (ImGui::Button("Preview PS4 Notification")) {
        static constexpr int sample_ids[] = {17, 11, 16, 0}; // Bronze, Silver, Gold, Platinum
        preview_trophy_id.store(sample_ids[preview_trophy_cycle % 4], std::memory_order_relaxed);
        ++preview_trophy_cycle;
    }
    if (ImGui::IsItemHovered()) {
        footer_help = "Tests the PS4-style trophy notification banner and chime (cycles Bronze, Silver, Gold, Platinum) without unlocking anything.";
    }
    ImGui::SameLine();
    if (ImGui::Button("Scan Saves")) {
        vw_trophy_scan_all_saves();
    }
    if (ImGui::IsItemHovered()) {
        footer_help = "Scans existing PS4 and imported Switch saves to unlock already-earned trophies.";
    }
    ImGui::SameLine();
    ImGui::Checkbox("Show hidden trophies", &reveal_hidden);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.f * u);
    static const char* const filter_names[] = {"All", "Earned", "Locked"};
    ImGui::Combo("##trophy_filter", &filter_mode, filter_names, 3);
    ImGui::Separator();

    // Scrollable Trophy Cards List with real TROPxxx.PNG artwork
    const float card_h = 78.f * u;
    const float icon_sz = 60.f * u;
    const float win_top = ImGui::GetWindowPos().y - card_h;
    const float win_bot = ImGui::GetWindowPos().y + ImGui::GetWindowHeight() + card_h;
    int shown = 0;
    for (int i = 0; i < total; ++i) {
        const bool unlocked = ticks[i] != 0;
        if (filter_mode == 1 && !unlocked) continue;
        if (filter_mode == 2 && unlocked) continue;
        ++shown;
        const ImVec2 c0 = ImGui::GetCursorScreenPos();
        const ImVec2 c1 = {c0.x + avail, c0.y + card_h};
        ImGui::Dummy({avail, card_h + 4.f * u});
        if (c1.y < win_top || c0.y > win_bot) continue;

        const int g = vw_trophy_grade(i);
        const ImU32 gcol = trophy_grade_colors[g];
        dl->AddRectFilled(c0, c1, unlocked ? IM_COL32(24, 38, 60, 240) : IM_COL32(18, 25, 38, 210), 10.f * u);
        dl->AddRect(c0, c1, unlocked ? gcol : IM_COL32(52, 68, 96, 110), 10.f * u, 0, unlocked ? 1.6f * u : 1.f * u);

        const ImVec2 i0 = {c0.x + 10.f * u, c0.y + (card_h - icon_sz) * 0.5f};
        const ImVec2 i1 = {i0.x + icon_sz, i0.y + icon_sz};
        dl->AddRectFilled(i0, i1, IM_COL32(12, 18, 30, 255), 8.f * u);
        if (ImTextureData* tex = VwTrophyArt::Instance().GetIcon(i)) {
            dl->AddImageRounded(tex->GetTexRef(), i0, i1, {0, 0}, {1, 1},
                                unlocked ? IM_COL32_WHITE : IM_COL32(140, 150, 170, 150), 8.f * u);
        } else {
            DrawTrophyCup(dl, {(i0.x + i1.x) * 0.5f, (i0.y + i1.y) * 0.5f}, icon_sz * 0.34f,
                          unlocked ? gcol : IM_COL32(95, 108, 128, 200), IM_COL32(255, 255, 255, 160));
        }
        dl->AddRect(i0, i1, unlocked ? gcol : IM_COL32(70, 86, 112, 140), 8.f * u, 0, 1.4f * u);

        const float tx = i1.x + 14.f * u;
        const float text_w = (c1.x - 12.f * u) - tx;
        dl->AddText(font, 19.f * u, {tx, c0.y + 8.f * u},
                    unlocked ? IM_COL32(246, 249, 255, 255) : IM_COL32(180, 194, 214, 235), names[i]);
        const char* desc = vw_trophy_desc(i, reveal_hidden ? 1 : 0);
        dl->AddText(font, 15.f * u, {tx, c0.y + 32.f * u},
                    unlocked ? IM_COL32(182, 200, 224, 240) : IM_COL32(124, 140, 162, 210),
                    desc, nullptr, text_w);

        char meta[64];
        if (unlocked) {
            char date[32];
            FormatTrophyDate(ticks[i], date, sizeof(date));
            std::snprintf(meta, sizeof(meta), "%s  -  Earned %s", trophy_grade_names[g], date);
        } else {
            std::snprintf(meta, sizeof(meta), "%s  -  Locked", trophy_grade_names[g]);
        }
        dl->AddText(font, 14.f * u, {tx, c0.y + 54.f * u}, unlocked ? gcol : IM_COL32(118, 134, 158, 200), meta);
    }
    if (!shown) {
        ImGui::Spacing();
        ImGui::TextDisabled(filter_mode == 1 ? "No trophies earned yet." : "All trophies earned!");
    }
}
