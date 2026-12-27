// SPDX-License-Identifier: GPL-2.0-or-later
// Extracts official unencrypted PNG trophy artwork (TROP000.PNG .. TROP050.PNG) from the
// game's sce_sys/trophy/trophy00.trp archive and caches them as Dear ImGui textures.
#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"
#include "vw_png.h"

extern "C" const char* runtime_file_app_dir(void);
extern "C" const char* runtime_file_user_dir(void);

namespace VwTrophyArt {

struct Entry {
    uint64_t offset = 0;
    uint64_t size = 0;
};

struct Cache {
    bool scanned = false;
    std::string trp_path;
    std::array<Entry, 64> entries{};
    std::array<ImTextureData*, 64> textures{};
    std::array<bool, 64> attempted{};

    static uint32_t ReadBE32(const uint8_t* p) {
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
    }
    static uint64_t ReadBE64(const uint8_t* p) {
        return (uint64_t(ReadBE32(p)) << 32) | uint64_t(ReadBE32(p + 4));
    }

    static bool Seek64(FILE* f, uint64_t offset) {
#ifdef _WIN32
        return _fseeki64(f, static_cast<int64_t>(offset), SEEK_SET) == 0;
#else
        return fseeko(f, off_t(offset), SEEK_SET) == 0;
#endif
    }

    void Scan() {
        if (scanned) return;
        scanned = true;
        entries.fill({});
        FILE* f = nullptr;
        const char* app_dir = runtime_file_app_dir();
        if (app_dir && *app_dir) {
            trp_path = std::string(app_dir) + "/sce_sys/trophy/trophy00.trp";
            f = std::fopen(trp_path.c_str(), "rb");
        }
        if (!f) {
            const char* user_dir = runtime_file_user_dir();
            if (user_dir && *user_dir) {
                trp_path = std::string(user_dir) + "/trophy00.trp";
                f = std::fopen(trp_path.c_str(), "rb");
            }
        }
        if (!f) {
            const char* trophy_dir = std::getenv("VW_TROPHY_DIR");
            if (trophy_dir && *trophy_dir) {
                trp_path = std::string(trophy_dir) + "/trophy00.trp";
                f = std::fopen(trp_path.c_str(), "rb");
            }
        }
        if (!f) return;
        uint8_t hdr[64]{};
        if (std::fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
            std::fclose(f);
            return;
        }
        const uint32_t magic = ReadBE32(hdr);
        const uint32_t ver = ReadBE32(hdr + 4);
        const uint32_t entry_count = ReadBE32(hdr + 16);
        const uint32_t entry_size = ReadBE32(hdr + 20);
        if (magic != 0xdca24d00u || entry_size < 48 || entry_size > 256 || entry_count > 512) {
            std::fclose(f);
            return;
        }
        // PS4 TRP v3 adds a 32-byte digest after the 64-byte header (entries begin at offset 96).
        const uint64_t table_offset = (ver >= 3) ? 96u : 64u;
        const uint64_t end = table_offset + uint64_t(entry_count) * entry_size;
#ifdef _WIN32
        const auto length = _fseeki64(f, 0, SEEK_END) == 0 ? _ftelli64(f) : -1;
#else
        const auto length = fseeko(f, 0, SEEK_END) == 0 ? ftello(f) : -1;
#endif
        if (length < 0 || end > uint64_t(length) || !Seek64(f, table_offset)) {
            std::fclose(f);
            return;
        }
        std::vector<uint8_t> rec(entry_size);
        int found = 0;
        for (uint32_t i = 0; i < entry_count; ++i) {
            if (std::fread(rec.data(), 1, entry_size, f) != entry_size) {
                entries.fill({});
                std::fclose(f);
                return;
            }
            char name[33]{};
            std::memcpy(name, rec.data(), 32);
            if (std::strncmp(name, "TROP", 4) == 0 && std::strlen(name) == 11 &&
                std::strcmp(name + 7, ".PNG") == 0 &&
                name[4] >= '0' && name[4] <= '9' &&
                name[5] >= '0' && name[5] <= '9' &&
                name[6] >= '0' && name[6] <= '9') {
                int id = (name[4] - '0') * 100 + (name[5] - '0') * 10 + (name[6] - '0');
                if (id >= 0 && id < int(entries.size())) {
                    const uint64_t offset = ReadBE64(rec.data() + 32);
                    const uint64_t size = ReadBE64(rec.data() + 40);
                    if (offset < end || offset > uint64_t(length) || !size || size > (4u << 20) ||
                        size > uint64_t(length) - offset) continue;
                    entries[id] = {offset, size};
                    ++found;
                }
            }
        }
        std::fclose(f);
        if (found > 0) {
            std::printf("Trophies: indexed %d PNG icons from %s\n", found, trp_path.c_str());
        }
    }

    // Must be called with imgui_mutex held (inside the overlay render pass).
    ImTextureData* GetIcon(int id) {
        if (id < 0 || id >= int(textures.size())) return nullptr;
        if (textures[id]) return textures[id];
        if (attempted[id]) return nullptr;
        attempted[id] = true;
        Scan();
        const Entry e = entries[id];
        if (!e.offset || !e.size || e.size > (4u << 20)) return nullptr;
        FILE* f = std::fopen(trp_path.c_str(), "rb");
        if (!f) return nullptr;
        std::vector<unsigned char> png(size_t(e.size));
        const bool ok = Seek64(f, e.offset) && std::fread(png.data(), 1, png.size(), f) == png.size();
        std::fclose(f);
        if (!ok) return nullptr;
        VwPng::Image img;
        if (!VwPng::DecodeRgba(png.data(), png.size(), img) || img.rgba.empty() || img.width <= 0 || img.height <= 0) {
            return nullptr;
        }
        ImTextureData* tex = IM_NEW(ImTextureData)();
        tex->Create(ImTextureFormat_RGBA32, img.width, img.height);
        std::memcpy(tex->GetPixels(), img.rgba.data(), img.rgba.size());
        ImGui::RegisterUserTexture(tex);
        textures[id] = tex;
        return tex;
    }

    // Call during ImGui shutdown before destroying the context.
    void Clear() {
        for (ImTextureData*& tex : textures) {
            if (tex) {
                tex->SetStatus(ImTextureStatus_WantDestroy);
                tex = nullptr;
            }
        }
        attempted.fill(false);
        scanned = false;
    }
};

inline Cache& Instance() {
    static Cache cache;
    return cache;
}

} // namespace VwTrophyArt
