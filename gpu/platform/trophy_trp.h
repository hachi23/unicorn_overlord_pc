// SPDX-License-Identifier: GPL-2.0-or-later
// Extracts real unencrypted PNG trophy artwork (TROP000.PNG .. TROP050.PNG) from the
// game's own sce_sys/trophy/trophy00.trp archive and caches them as Dear ImGui textures.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <zlib.h>

#include "imgui.h"
#include "imgui_internal.h"
#include "vw_png.h"

extern "C" const char* runtime_file_app_dir(void);
extern "C" const char* runtime_file_user_dir(void);

namespace AndroidTrophyArt {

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

    void Scan() {
        if (scanned) return;
        scanned = true;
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
        const long table_offset = (ver >= 3) ? 96L : 64L;
        if (std::fseek(f, table_offset, SEEK_SET) != 0) {
            std::fclose(f);
            return;
        }
        std::vector<uint8_t> rec(entry_size);
        int found = 0;
        for (uint32_t i = 0; i < entry_count; ++i) {
            if (std::fread(rec.data(), 1, entry_size, f) != entry_size) break;
            char name[33]{};
            std::memcpy(name, rec.data(), 32);
            if (std::strncmp(name, "TROP", 4) == 0 && std::strlen(name) == 11 &&
                std::strcmp(name + 7, ".PNG") == 0 &&
                name[4] >= '0' && name[4] <= '9' &&
                name[5] >= '0' && name[5] <= '9' &&
                name[6] >= '0' && name[6] <= '9') {
                int id = (name[4] - '0') * 100 + (name[5] - '0') * 10 + (name[6] - '0');
                if (id >= 0 && id < int(entries.size())) {
                    entries[id].offset = ReadBE64(rec.data() + 32);
                    entries[id].size = ReadBE64(rec.data() + 40);
                    ++found;
                }
            }
        }
        std::fclose(f);
        if (found > 0) {
            std::printf("Trophies: indexed %d PNG icons from %s\n", found, trp_path.c_str());
        }
    }

    // Fast standalone zlib PNG decoder for 8-bit RGB/RGBA non-interlaced PNGs (all PS4 trophy icons).
    // Works even when Android's minimal FFmpeg build omits AV_CODEC_ID_PNG.
    static bool DecodePngZlib(const uint8_t* data, size_t size, VwPng::Image& out) {
        static constexpr uint8_t kSig[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
        if (size < 33 || std::memcmp(data, kSig, 8) != 0) return false;
        uint32_t w = 0, h = 0;
        uint8_t depth = 0, ctype = 0, interlace = 0;
        std::vector<uint8_t> idat;
        size_t pos = 8;
        while (pos + 12 <= size) {
            const uint32_t len = ReadBE32(data + pos);
            const uint8_t* tag = data + pos + 4;
            if (len > size - pos - 12) return false;
            const uint8_t* body = data + pos + 8;
            if (std::memcmp(tag, "IHDR", 4) == 0 && len >= 13) {
                w = ReadBE32(body);
                h = ReadBE32(body + 4);
                depth = body[8];
                ctype = body[9];
                interlace = body[12];
            } else if (std::memcmp(tag, "IDAT", 4) == 0) {
                idat.insert(idat.end(), body, body + len);
            } else if (std::memcmp(tag, "IEND", 4) == 0) {
                break;
            }
            pos += size_t(len) + 12;
        }
        if (!w || !h || w > 1024 || h > 1024 || depth != 8 || (ctype != 6 && ctype != 2) || interlace != 0 ||
            idat.empty()) {
            return false;
        }
        const int bpp = (ctype == 6) ? 4 : 3;
        const size_t stride = size_t(w) * size_t(bpp);
        const size_t raw_size = size_t(h) * (stride + 1);
        std::vector<uint8_t> raw(raw_size);
        uLongf dst_len = uLongf(raw_size);
        if (uncompress(raw.data(), &dst_len, idat.data(), uLong(idat.size())) != Z_OK || dst_len != raw_size) {
            return false;
        }
        std::vector<uint8_t> recon(size_t(h) * stride);
        auto paeth = [](int a, int b, int c) -> uint8_t {
            const int p = a + b - c;
            const int pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
            return uint8_t((pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c));
        };
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t filt = raw[size_t(y) * (stride + 1)];
            const uint8_t* src = raw.data() + size_t(y) * (stride + 1) + 1;
            uint8_t* dst = recon.data() + size_t(y) * stride;
            const uint8_t* up = y ? (recon.data() + size_t(y - 1) * stride) : nullptr;
            for (size_t x = 0; x < stride; ++x) {
                const uint8_t a = (x >= size_t(bpp)) ? dst[x - bpp] : 0;
                const uint8_t b = up ? up[x] : 0;
                const uint8_t c = (up && x >= size_t(bpp)) ? up[x - bpp] : 0;
                uint8_t v = src[x];
                if (filt == 1) v = uint8_t(v + a);
                else if (filt == 2) v = uint8_t(v + b);
                else if (filt == 3) v = uint8_t(v + ((int(a) + int(b)) >> 1));
                else if (filt == 4) v = uint8_t(v + paeth(a, b, c));
                else if (filt != 0) return false;
                dst[x] = v;
            }
        }
        out.width = int(w);
        out.height = int(h);
        if (bpp == 4) {
            out.rgba = std::move(recon);
        } else {
            out.rgba.resize(size_t(w) * size_t(h) * 4);
            for (size_t i = 0, n = size_t(w) * size_t(h); i < n; ++i) {
                out.rgba[i * 4 + 0] = recon[i * 3 + 0];
                out.rgba[i * 4 + 1] = recon[i * 3 + 1];
                out.rgba[i * 4 + 2] = recon[i * 3 + 2];
                out.rgba[i * 4 + 3] = 255;
            }
        }
        return true;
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
        const bool ok = std::fseek(f, long(e.offset), SEEK_SET) == 0 &&
                        std::fread(png.data(), 1, png.size(), f) == png.size();
        std::fclose(f);
        if (!ok) return nullptr;
        VwPng::Image img;
        if ((!DecodePngZlib(png.data(), png.size(), img) && !VwPng::DecodeRgba(png.data(), png.size(), img)) ||
            img.rgba.empty() || img.width <= 0 || img.height <= 0) {
            return nullptr;
        }
        ImTextureData* tex = IM_NEW(ImTextureData)();
        tex->Create(ImTextureFormat_RGBA32, img.width, img.height);
        std::memcpy(tex->GetPixels(), img.rgba.data(), img.rgba.size());
        ImGui::RegisterUserTexture(tex);
        textures[id] = tex;
        return tex;
    }
};

inline Cache& Instance() {
    static Cache cache;
    return cache;
}

} // namespace AndroidTrophyArt
