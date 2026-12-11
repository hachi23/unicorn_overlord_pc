// SPDX-License-Identifier: GPL-2.0-or-later
// On-device PS4 SELF + PRX preparer producing byte-identical G3PROBE5 boot-linked.bin
// and G3CONT01 content.bin (matching scripts/prepare.py, scripts/link_modules.py,
// and scripts/content_profile.py).
#include "prepare_boot.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

constexpr uint64_t kMaxImageSize = 512ULL * 1024ULL * 1024ULL;
constexpr uint32_t kPtLoad = 1;
constexpr uint32_t kPtDynamic = 2;
constexpr uint32_t kPtTls = 7;
constexpr uint32_t kPtSceDynlibData = 0x61000000u;
constexpr uint32_t kPtSceProcParam = 0x61000001u;
constexpr uint32_t kPtSceRelro = 0x61000010u;

constexpr uint64_t kDtInit = 12;
constexpr uint64_t kDtSceModuleInfo = 0x6100000du;
constexpr uint64_t kDtSceNeededModule = 0x6100000fu;
constexpr uint64_t kDtSceExportLib = 0x61000013u;
constexpr uint64_t kDtSceImportLib = 0x61000015u;
constexpr uint64_t kDtSceJmpRel = 0x61000029u;
constexpr uint64_t kDtScePltRelSz = 0x6100002du;
constexpr uint64_t kDtSceRela = 0x6100002fu;
constexpr uint64_t kDtSceRelaSz = 0x61000031u;
constexpr uint64_t kDtSceStrTab = 0x61000035u;
constexpr uint64_t kDtSceStrSz = 0x61000037u;
constexpr uint64_t kDtSceSymTab = 0x61000039u;
constexpr uint64_t kDtSceSymTabSz = 0x6100003fu;

// Precomputed PS4 NID for "_init_env" (sha1("_init_env" + PS4_SALT)[:8][::-1] base64).
constexpr const char* kInitEnvNid = "bzQExy189ZI";

// Unicorn Overlord profile PRX link order (scripts/link_modules.py + scripts/game_profiles.py).
constexpr const char* kDefaultUoModules[] = {
    "libc.prx",
    "libSceFios2.prx",
    "libSceNpToolkit2.prx",
    "libSceNpCppWebApi.prx",
    "libSceJobManager.prx",
};

constexpr uint8_t kFsLoadPattern[9] = {0x64, 0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00};

bool SetErr(char* err, size_t cap, const std::string& msg) {
    if (err && cap) {
        std::snprintf(err, cap, "%s", msg.c_str());
    }
    return false;
}

bool ReadFile(const std::string& path, std::vector<uint8_t>& out, char* err, size_t cap) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return SetErr(err, cap, "cannot open " + path + ": " + std::strerror(errno));
    if (std::fseek(f, 0, SEEK_END) != 0) {
        std::fclose(f);
        return SetErr(err, cap, "seek failed on " + path);
    }
    const long sz = std::ftell(f);
    if (sz < 0 || static_cast<uint64_t>(sz) > kMaxImageSize) {
        std::fclose(f);
        return SetErr(err, cap, "invalid file size for " + path);
    }
    std::rewind(f);
    out.resize(static_cast<size_t>(sz));
    if (sz > 0 && std::fread(out.data(), 1, static_cast<size_t>(sz), f) != static_cast<size_t>(sz)) {
        std::fclose(f);
        return SetErr(err, cap, "read failed on " + path);
    }
    std::fclose(f);
    return true;
}

bool WriteFileAtomic(const std::string& path, const std::vector<uint8_t>& data, char* err, size_t cap) {
    const std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return SetErr(err, cap, "cannot create " + tmp + ": " + std::strerror(errno));
    if (!data.empty() && std::fwrite(data.data(), 1, data.size(), f) != data.size()) {
        std::fclose(f);
        std::remove(tmp.c_str());
        return SetErr(err, cap, "write failed on " + tmp);
    }
    if (std::fclose(f) != 0) {
        std::remove(tmp.c_str());
        return SetErr(err, cap, "close failed on " + tmp);
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        return SetErr(err, cap, "rename failed to " + path + ": " + std::strerror(errno));
    }
    return true;
}

bool CheckSpan(size_t total, uint64_t off, uint64_t sz) {
    return off <= total && sz <= total - off;
}

template <typename T>
bool ReadLe(const uint8_t* data, size_t total, uint64_t off, T& out) {
    if (!CheckSpan(total, off, sizeof(T))) return false;
    std::memcpy(&out, data + off, sizeof(T));
    return true;
}

void AppendU64(std::vector<uint8_t>& buf, uint64_t v) {
    const size_t pos = buf.size();
    buf.resize(pos + 8);
    std::memcpy(buf.data() + pos, &v, 8);
}

void AppendI64(std::vector<uint8_t>& buf, int64_t v) {
    const size_t pos = buf.size();
    buf.resize(pos + 8);
    std::memcpy(buf.data() + pos, &v, 8);
}

void AppendU32(std::vector<uint8_t>& buf, uint32_t v) {
    const size_t pos = buf.size();
    buf.resize(pos + 4);
    std::memcpy(buf.data() + pos, &v, 4);
}

std::string EncodeId(uint64_t value) {
    static constexpr const char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-";
    std::string result(1, kAlphabet[value & 63u]);
    value >>= 6;
    while (value) {
        result.insert(result.begin(), kAlphabet[value & 63u]);
        value >>= 6;
    }
    return result;
}

struct Phdr {
    uint32_t type = 0;
    uint32_t flags = 0;
    uint64_t offset = 0;
    uint64_t vaddr = 0;
    uint64_t paddr = 0;
    uint64_t filesz = 0;
    uint64_t memsz = 0;
    uint64_t align = 0;
};

struct ParsedSelf {
    std::vector<uint8_t> elf;
    uint64_t entry = 0;
    std::vector<Phdr> ph;
};

bool ParseSelf(const std::vector<uint8_t>& data, ParsedSelf& out, char* err, size_t cap) {
    if (data.size() < 32 || std::memcmp(data.data(), "O\x15=\x1d", 4) != 0) {
        return SetErr(err, cap, "expected plaintext PS4 SELF");
    }
    uint16_t count = 0;
    if (!ReadLe(data.data(), data.size(), 24, count)) return SetErr(err, cap, "truncated SELF header");
    const uint64_t base = 32ULL + uint64_t(count) * 32ULL;
    if (!CheckSpan(data.size(), base, 64)) return SetErr(err, cap, "truncated ELF header inside SELF");
    if (std::memcmp(data.data() + base, "\x7f" "ELF\x02\x01\x01", 7) != 0) {
        return SetErr(err, cap, "expected little-endian 64-bit ELF");
    }
    uint16_t machine = 0, phentsize = 0, phnum = 0;
    uint64_t entry = 0, phoff = 0;
    ReadLe(data.data(), data.size(), base + 18, machine);
    ReadLe(data.data(), data.size(), base + 24, entry);
    ReadLe(data.data(), data.size(), base + 32, phoff);
    ReadLe(data.data(), data.size(), base + 54, phentsize);
    ReadLe(data.data(), data.size(), base + 56, phnum);
    if (machine != 62) return SetErr(err, cap, "expected x86-64 ELF");
    if (phentsize != 56 || phnum == 0 || phnum >= 256) return SetErr(err, cap, "unsupported program headers");

    out.entry = entry;
    out.ph.resize(phnum);
    uint64_t end = 0;
    for (uint16_t i = 0; i < phnum; ++i) {
        const uint64_t po = base + phoff + uint64_t(i) * 56ULL;
        Phdr& p = out.ph[i];
        if (!ReadLe(data.data(), data.size(), po + 0, p.type) ||
            !ReadLe(data.data(), data.size(), po + 4, p.flags) ||
            !ReadLe(data.data(), data.size(), po + 8, p.offset) ||
            !ReadLe(data.data(), data.size(), po + 16, p.vaddr) ||
            !ReadLe(data.data(), data.size(), po + 24, p.paddr) ||
            !ReadLe(data.data(), data.size(), po + 32, p.filesz) ||
            !ReadLe(data.data(), data.size(), po + 40, p.memsz) ||
            !ReadLe(data.data(), data.size(), po + 48, p.align)) {
            return SetErr(err, cap, "truncated program header table");
        }
        if (p.offset > kMaxImageSize || p.filesz > kMaxImageSize - p.offset) {
            return SetErr(err, cap, "probe image exceeds 512 MiB limit");
        }
        end = std::max(end, p.offset + p.filesz);
    }
    const uint64_t header_end = phoff + uint64_t(phnum) * 56ULL;
    if (end < header_end) end = header_end;
    if (end > kMaxImageSize) return SetErr(err, cap, "probe image exceeds 512 MiB limit");
    if (!CheckSpan(data.size(), base, header_end)) return SetErr(err, cap, "ELF headers out of bounds");

    out.elf.assign(static_cast<size_t>(end), 0);
    std::memcpy(out.elf.data(), data.data() + base, static_cast<size_t>(header_end));

    std::vector<std::pair<uint64_t, uint64_t>> covered;
    covered.emplace_back(0, header_end);

    for (uint16_t i = 0; i < count; ++i) {
        uint64_t flags = 0, off = 0, sz = 0, mem = 0;
        const uint64_t so = 32ULL + uint64_t(i) * 32ULL;
        ReadLe(data.data(), data.size(), so + 0, flags);
        ReadLe(data.data(), data.size(), so + 8, off);
        ReadLe(data.data(), data.size(), so + 16, sz);
        ReadLe(data.data(), data.size(), so + 24, mem);
        if ((flags & 0x800ULL) == 0) continue;
        if ((flags & 10ULL) != 0) return SetErr(err, cap, "encrypted/compressed SELF segment is unsupported");
        const uint64_t idx = (flags >> 20) & 4095ULL;
        if (idx >= out.ph.size()) return SetErr(err, cap, "invalid SELF segment index");
        const Phdr& p = out.ph[idx];
        if (sz != p.filesz || sz != mem) return SetErr(err, cap, "unsupported blocked SELF segment layout");
        if (!CheckSpan(data.size(), off, sz)) return SetErr(err, cap, "SELF segment out of bounds");
        std::memcpy(out.elf.data() + p.offset, data.data() + off, static_cast<size_t>(sz));
        covered.emplace_back(p.offset, p.offset + sz);
    }

    for (size_t i = 0; i < out.ph.size(); ++i) {
        const Phdr& p = out.ph[i];
        if (!p.filesz) continue;
        bool ok = false;
        for (const auto& [a, z] : covered) {
            if (a <= p.offset && p.offset + p.filesz <= z) {
                ok = true;
                break;
            }
        }
        if (!ok && (p.type == kPtLoad || p.type == kPtDynamic || p.type == kPtSceDynlibData || p.type == kPtSceRelro)) {
            return SetErr(err, cap, "required SELF segment " + std::to_string(i) + " is unavailable");
        }
    }
    return true;
}

using LibId = std::pair<std::string, uint16_t>;
struct SymIdentity {
    std::string nid;
    LibId lib;
    LibId mod;
    bool valid = false;

    bool operator<(const SymIdentity& o) const {
        return std::tie(valid, nid, lib, mod) < std::tie(o.valid, o.nid, o.lib, o.mod);
    }
    bool operator==(const SymIdentity& o) const {
        return valid == o.valid && nid == o.nid && lib == o.lib && mod == o.mod;
    }
};

std::string CanonicalName(const SymIdentity& id, const std::string& fallback) {
    return id.valid ? (id.nid + "#" + id.lib.first) : fallback;
}

struct ElfSym {
    std::string name;
    uint8_t type = 0;
    uint8_t binding = 0;
    uint16_t section = 0;
    uint64_t value = 0;
    uint64_t size = 0;
    SymIdentity id;
};

struct ElfReloc {
    uint64_t target = 0;
    uint32_t kind = 0;
    uint32_t sym = 0;
    int64_t addend = 0;
};

struct ParsedModule {
    ParsedSelf self;
    std::map<uint64_t, uint64_t> tags;
    std::map<std::string, LibId> libraries;
    std::map<std::string, LibId> modules;
    std::vector<ElfSym> symbols;
    std::vector<ElfReloc> relocs;
};

bool ReadCString(const uint8_t* base, size_t len, uint64_t off, std::string& out) {
    if (off >= len) return false;
    const void* nul = std::memchr(base + off, 0, len - static_cast<size_t>(off));
    if (!nul) return false;
    const size_t slen = static_cast<const uint8_t*>(nul) - (base + off);
    out.assign(reinterpret_cast<const char*>(base + off), slen);
    return true;
}

bool ParseModule(const std::string& path, ParsedModule& m, char* err, size_t cap) {
    std::vector<uint8_t> raw;
    if (!ReadFile(path, raw, err, cap)) return false;
    if (!ParseSelf(raw, m.self, err, cap)) return false;

    const Phdr* dp = nullptr;
    const Phdr* lp = nullptr;
    for (const auto& p : m.self.ph) {
        if (p.type == kPtDynamic && !dp) dp = &p;
        if (p.type == kPtSceDynlibData && !lp) lp = &p;
    }
    if (!dp || !lp) return SetErr(err, cap, path + ": missing PT_DYNAMIC or PT_SCE_DYNLIBDATA");
    if (!CheckSpan(m.self.elf.size(), lp->offset, lp->filesz)) {
        return SetErr(err, cap, path + ": dynlibdata out of bounds");
    }

    std::vector<std::pair<uint64_t, uint64_t>> dynamic;
    for (uint64_t pos = dp->offset; pos + 16 <= dp->offset + dp->filesz; pos += 16) {
        uint64_t tag = 0, val = 0;
        ReadLe(m.self.elf.data(), m.self.elf.size(), pos, tag);
        ReadLe(m.self.elf.data(), m.self.elf.size(), pos + 8, val);
        if (tag == 0) break;
        dynamic.emplace_back(tag, val);
        m.tags[tag] = val;
    }

    auto get_tag = [&](uint64_t t, uint64_t& v) -> bool {
        auto it = m.tags.find(t);
        if (it == m.tags.end()) return false;
        v = it->second;
        return true;
    };

    const uint8_t* blob = m.self.elf.data() + lp->offset;
    const size_t blob_sz = static_cast<size_t>(lp->filesz);

    uint64_t str_off = 0, str_sz = 0, sym_off = 0, sym_sz = 0;
    if (!get_tag(kDtSceStrTab, str_off) || !get_tag(kDtSceStrSz, str_sz) ||
        !get_tag(kDtSceSymTab, sym_off) || !get_tag(kDtSceSymTabSz, sym_sz) ||
        !CheckSpan(blob_sz, str_off, str_sz) || !CheckSpan(blob_sz, sym_off, sym_sz) ||
        (sym_sz % 24) != 0) {
        return SetErr(err, cap, path + ": invalid SCE string/symbol tables");
    }
    const uint8_t* strings = blob + str_off;
    const size_t strings_sz = static_cast<size_t>(str_sz);

    for (const auto& [tag, value] : dynamic) {
        if (tag == kDtSceExportLib || tag == kDtSceImportLib ||
            tag == kDtSceModuleInfo || tag == kDtSceNeededModule) {
            auto& tbl = (tag == kDtSceExportLib || tag == kDtSceImportLib) ? m.libraries : m.modules;
            const std::string key = EncodeId(value >> 48);
            std::string sname;
            if (!ReadCString(strings, strings_sz, value & 0xffffffffULL, sname)) {
                return SetErr(err, cap, path + ": bad library/module name offset");
            }
            const LibId id{sname, static_cast<uint16_t>((value >> 32) & 0xffffu)};
            auto it = tbl.find(key);
            if (it != tbl.end() && it->second != id) {
                return SetErr(err, cap, path + ": conflicting module/library IDs");
            }
            tbl[key] = id;
        }
    }

    auto parse_identity = [&](const std::string& name) -> SymIdentity {
        SymIdentity out;
        const size_t p1 = name.find('#');
        if (p1 == std::string::npos) return out;
        const size_t p2 = name.find('#', p1 + 1);
        if (p2 == std::string::npos || name.find('#', p2 + 1) != std::string::npos) return out;
        const std::string n = name.substr(0, p1);
        const std::string lib_k = name.substr(p1 + 1, p2 - p1 - 1);
        const std::string mod_k = name.substr(p2 + 1);
        auto lit = m.libraries.find(lib_k);
        auto mit = m.modules.find(mod_k);
        if (lit == m.libraries.end() || mit == m.modules.end()) return out;
        out.nid = n;
        out.lib = lit->second;
        out.mod = mit->second;
        out.valid = true;
        return out;
    };

    const uint8_t* syms = blob + sym_off;
    m.symbols.reserve(static_cast<size_t>(sym_sz / 24));
    for (uint64_t pos = 0; pos < sym_sz; pos += 24) {
        uint32_t name_off = 0;
        uint8_t info = 0, other = 0;
        uint16_t shndx = 0;
        uint64_t val = 0, sz = 0;
        ReadLe(syms, static_cast<size_t>(sym_sz), pos + 0, name_off);
        ReadLe(syms, static_cast<size_t>(sym_sz), pos + 4, info);
        ReadLe(syms, static_cast<size_t>(sym_sz), pos + 5, other);
        ReadLe(syms, static_cast<size_t>(sym_sz), pos + 6, shndx);
        ReadLe(syms, static_cast<size_t>(sym_sz), pos + 8, val);
        ReadLe(syms, static_cast<size_t>(sym_sz), pos + 16, sz);
        (void)other;
        ElfSym s;
        if (!ReadCString(strings, strings_sz, name_off, s.name)) {
            return SetErr(err, cap, path + ": bad symbol name offset");
        }
        s.type = info & 15u;
        s.binding = info >> 4;
        s.section = shndx;
        s.value = val;
        s.size = sz;
        if (!s.name.empty()) s.id = parse_identity(s.name);
        m.symbols.push_back(std::move(s));
    }

    const std::array<std::pair<uint64_t, uint64_t>, 2> rel_tables = {{
        {kDtSceJmpRel, kDtScePltRelSz},
        {kDtSceRela, kDtSceRelaSz},
    }};
    for (const auto& [ot, st] : rel_tables) {
        uint64_t roff = 0, rsz = 0;
        if (!get_tag(ot, roff) || !get_tag(st, rsz) || !CheckSpan(blob_sz, roff, rsz) || (rsz % 24) != 0) {
            return SetErr(err, cap, path + ": invalid relocation table");
        }
        const uint8_t* tbl = blob + roff;
        for (uint64_t pos = 0; pos < rsz; pos += 24) {
            uint64_t target = 0, info = 0;
            int64_t addend = 0;
            ReadLe(tbl, static_cast<size_t>(rsz), pos + 0, target);
            ReadLe(tbl, static_cast<size_t>(rsz), pos + 8, info);
            ReadLe(tbl, static_cast<size_t>(rsz), pos + 16, addend);
            m.relocs.push_back(ElfReloc{target, static_cast<uint32_t>(info & 0xffffffffu),
                                        static_cast<uint32_t>(info >> 32), addend});
        }
    }
    return true;
}

bool InspectLibcInitEnvIsRet(const ParsedModule& libc_mod) {
    for (const auto& s : libc_mod.symbols) {
        if (!s.section || s.type != 2) continue;
        const size_t hash = s.name.find('#');
        const std::string key = (hash != std::string::npos) ? s.name.substr(0, hash) : s.name;
        if (key != kInitEnvNid) continue;
        for (const auto& p : libc_mod.self.ph) {
            if (p.type == kPtLoad && (p.flags & 1u) && s.value >= p.vaddr && s.value < p.vaddr + p.filesz) {
                const uint64_t off = p.offset + (s.value - p.vaddr);
                if (s.size == 1 && CheckSpan(libc_mod.self.elf.size(), off, 1) &&
                    libc_mod.self.elf[static_cast<size_t>(off)] == 0xC3u) {
                    return true;
                }
            }
        }
    }
    return false;
}

uint32_t PatchFsLoads(std::vector<uint8_t>& image, const std::vector<Phdr>& ph, uint64_t base) {
    uint32_t patched = 0;
    for (const auto& p : ph) {
        if (p.type != kPtLoad || (p.flags & 1u) == 0) continue;
        const uint64_t start = base + p.vaddr;
        const uint64_t end = start + p.filesz;
        if (end > image.size() || end < start + sizeof(kFsLoadPattern)) continue;
        for (uint64_t pos = start; pos + sizeof(kFsLoadPattern) <= end;) {
            if (std::memcmp(image.data() + pos, kFsLoadPattern, sizeof(kFsLoadPattern)) == 0) {
                image[static_cast<size_t>(pos)] = 0x65u;
                ++patched;
                pos += sizeof(kFsLoadPattern);
            } else {
                ++pos;
            }
        }
    }
    return patched;
}

struct SfoInfo {
    std::string title_id;
    std::string app_ver;
    std::string version;
    std::string title;
    std::array<uint32_t, 4> user_params{{0, 0, 0, 0}};
};

bool ParseSfo(const std::string& path, SfoInfo& info, char* err, size_t cap) {
    std::vector<uint8_t> data;
    if (!ReadFile(path, data, err, cap)) return false;
    if (data.size() < 20 || std::memcmp(data.data(), "\0PSF", 4) != 0) {
        return SetErr(err, cap, path + ": bad SFO signature");
    }
    uint32_t keys_off = 0, vals_off = 0, count = 0;
    ReadLe(data.data(), data.size(), 8, keys_off);
    ReadLe(data.data(), data.size(), 12, vals_off);
    ReadLe(data.data(), data.size(), 16, count);
    if (!CheckSpan(data.size(), 20, uint64_t(count) * 16ULL)) {
        return SetErr(err, cap, path + ": truncated SFO entry table");
    }
    for (uint32_t i = 0; i < count; ++i) {
        uint16_t key_rel = 0, fmt = 0;
        uint32_t sz = 0, cap_sz = 0, val_rel = 0;
        const uint64_t eo = 20ULL + uint64_t(i) * 16ULL;
        ReadLe(data.data(), data.size(), eo + 0, key_rel);
        ReadLe(data.data(), data.size(), eo + 2, fmt);
        ReadLe(data.data(), data.size(), eo + 4, sz);
        ReadLe(data.data(), data.size(), eo + 8, cap_sz);
        ReadLe(data.data(), data.size(), eo + 12, val_rel);
        (void)cap_sz;
        std::string key;
        if (!ReadCString(data.data(), data.size(), uint64_t(keys_off) + key_rel, key)) {
            return SetErr(err, cap, path + ": bad SFO key offset");
        }
        const uint64_t voff = uint64_t(vals_off) + val_rel;
        if (!CheckSpan(data.size(), voff, sz)) return SetErr(err, cap, path + ": SFO value out of bounds");
        if (fmt == 0x404u && sz >= 4) {
            uint32_t v = 0;
            ReadLe(data.data(), data.size(), voff, v);
            if (key == "USER_DEFINED_PARAM_1") info.user_params[0] = v;
            else if (key == "USER_DEFINED_PARAM_2") info.user_params[1] = v;
            else if (key == "USER_DEFINED_PARAM_3") info.user_params[2] = v;
            else if (key == "USER_DEFINED_PARAM_4") info.user_params[3] = v;
        } else {
            size_t slen = sz;
            while (slen > 0 && data[static_cast<size_t>(voff + slen - 1)] == 0) --slen;
            const std::string val(reinterpret_cast<const char*>(data.data() + voff), slen);
            if (key == "TITLE_ID") info.title_id = val;
            else if (key == "APP_VER") info.app_ver = val;
            else if (key == "VERSION") info.version = val;
            else if (key == "TITLE") info.title = val;
        }
    }
    return true;
}

} // namespace

extern "C" int vw_prepare_game_boot(const VwPrepareRequest* req, VwPrepareResult* out,
                                    char* err, size_t err_cap) {
    if (!req || !req->game_dir || !*req->game_dir || !req->out_boot_path || !*req->out_boot_path) {
        return SetErr(err, err_cap, "invalid prepare request") ? 1 : 0;
    }
    const std::string game_dir(req->game_dir);

    // 1. Parse sce_sys/param.sfo if present (required for content.bin and build metadata).
    SfoInfo sfo{};
    const std::string sfo_path = game_dir + "/sce_sys/param.sfo";
    if (FILE* sf = std::fopen(sfo_path.c_str(), "rb")) {
        std::fclose(sf);
        if (!ParseSfo(sfo_path, sfo, err, err_cap)) return 0;
    } else if (req->out_content_path && *req->out_content_path) {
        return SetErr(err, err_cap, "missing sce_sys/param.sfo") ? 1 : 0;
    }

    // 2. Parse eboot.bin.
    ParsedModule main_mod;
    if (!ParseModule(game_dir + "/eboot.bin", main_mod, err, err_cap)) return 0;

    std::vector<Phdr> main_loads;
    uint64_t main_size = 0;
    for (const auto& p : main_mod.self.ph) {
        if (p.type == kPtLoad || p.type == kPtSceRelro) {
            if (p.filesz > p.memsz || p.vaddr > kMaxImageSize || p.memsz > kMaxImageSize - p.vaddr) {
                return SetErr(err, err_cap, "eboot.bin: invalid load segment") ? 1 : 0;
            }
            main_loads.push_back(p);
            main_size = std::max(main_size, p.vaddr + p.memsz);
        }
    }
    auto mapped_in = [](const std::vector<Phdr>& loads, uint64_t addr, uint64_t len) -> bool {
        for (const auto& p : loads) {
            if (addr >= p.vaddr && len <= p.memsz && (addr - p.vaddr) <= p.memsz - len) return true;
        }
        return false;
    };
    if (main_size == 0 || main_size > kMaxImageSize || !mapped_in(main_loads, main_mod.self.entry, 1)) {
        return SetErr(err, err_cap, "eboot.bin: invalid memory image or entry point") ? 1 : 0;
    }

    std::vector<uint8_t> image(static_cast<size_t>(main_size), 0);
    std::vector<std::array<uint64_t, 3>> segments;
    for (const auto& p : main_loads) {
        if (!CheckSpan(main_mod.self.elf.size(), p.offset, p.filesz)) {
            return SetErr(err, err_cap, "eboot.bin: segment file span out of bounds") ? 1 : 0;
        }
        std::memcpy(image.data() + p.vaddr, main_mod.self.elf.data() + p.offset, static_cast<size_t>(p.filesz));
        segments.push_back({p.vaddr, p.memsz, p.flags});
    }

    // Track imports in exact insertion order (matches Python 3.7+ dict order byte-for-byte).
    struct ImportEntry {
        SymIdentity id;
        std::string canonical;
    };
    std::vector<ImportEntry> import_list;
    std::map<SymIdentity, uint64_t> identity_to_index;
    std::map<uint32_t, uint64_t> main_sym_to_import;

    struct RelocOut {
        uint64_t target;
        uint64_t kind;
        int64_t value;
        int64_t addend;
    };
    std::vector<RelocOut> relocs;
    relocs.reserve(main_mod.relocs.size());

    for (const auto& r : main_mod.relocs) {
        if (!mapped_in(main_loads, r.target, 8)) {
            return SetErr(err, err_cap, "eboot.bin: relocation outside mapped segments") ? 1 : 0;
        }
        if (r.kind == 8) {
            relocs.push_back({r.target, 0, r.addend, 0});
        } else if (r.kind == 1 || r.kind == 6 || r.kind == 7) {
            if (r.sym >= main_mod.symbols.size()) {
                return SetErr(err, err_cap, "eboot.bin: relocation symbol out of bounds") ? 1 : 0;
            }
            const ElfSym& sym = main_mod.symbols[r.sym];
            if (sym.section) {
                if (sym.section == 0xfff1u) {
                    const uint64_t v = static_cast<uint64_t>(static_cast<int64_t>(sym.value) + r.addend);
                    std::memcpy(image.data() + r.target, &v, 8);
                } else {
                    relocs.push_back({r.target, 0, static_cast<int64_t>(sym.value) + r.addend, 0});
                }
            } else {
                auto it = main_sym_to_import.find(r.sym);
                uint64_t idx = 0;
                if (it == main_sym_to_import.end()) {
                    idx = import_list.size();
                    main_sym_to_import[r.sym] = idx;
                    import_list.push_back({sym.id, CanonicalName(sym.id, sym.name)});
                    if (sym.id.valid) identity_to_index[sym.id] = idx;
                } else {
                    idx = it->second;
                }
                const uint64_t rk = (sym.type == 1) ? 2 : 1;
                if ((rk == 1 && r.addend != 0) || r.addend < 0 || r.addend >= 4096) {
                    return SetErr(err, err_cap, "eboot.bin: unsupported import addend") ? 1 : 0;
                }
                relocs.push_back({r.target, rk, static_cast<int64_t>(idx), r.addend});
            }
        } else {
            return SetErr(err, err_cap, "eboot.bin: unsupported relocation type " + std::to_string(r.kind)) ? 1 : 0;
        }
    }

    auto get_or_add_import = [&](const ElfSym& sym) -> uint64_t {
        auto it = identity_to_index.find(sym.id);
        if (it != identity_to_index.end()) return it->second;
        const uint64_t idx = import_list.size();
        import_list.push_back({sym.id, CanonicalName(sym.id, sym.name)});
        identity_to_index[sym.id] = idx;
        return idx;
    };

    // 3. Determine PRX module list (explicit or Unicorn Overlord 5-PRX default).
    std::vector<std::string> module_names;
    if (req->modules && req->module_count > 0) {
        for (size_t i = 0; i < req->module_count; ++i) {
            if (req->modules[i] && *req->modules[i]) module_names.emplace_back(req->modules[i]);
        }
    } else {
        for (const char* mname : kDefaultUoModules) {
            const std::string full = game_dir + "/sce_module/" + mname;
            if (FILE* mf = std::fopen(full.c_str(), "rb")) {
                std::fclose(mf);
                module_names.emplace_back(mname);
            } else if (std::strcmp(mname, "libc.prx") == 0 || std::strcmp(mname, "libSceFios2.prx") == 0) {
                return SetErr(err, err_cap, "missing required PRX: " + full) ? 1 : 0;
            }
        }
    }

    struct ExportVal {
        uint64_t addr;
        uint64_t kind;
    };
    std::map<SymIdentity, ExportVal> exports;
    std::map<std::pair<std::string, std::string>, std::vector<ExportVal>> by_nid;

    struct ModTableEntry {
        uint64_t base, size, init, tls_address, tls_memsz, tls_filesz, tls_module;
    };
    std::vector<ModTableEntry> mod_table;

    uint64_t base = (main_size + 65535ULL) & ~65535ULL;
    uint32_t fs_patched = PatchFsLoads(image, main_mod.self.ph, 0);
    uint64_t tls_module = 2;
    int init_env_is_ret = 0;

    for (const std::string& filename : module_names) {
        ParsedModule mod;
        if (!ParseModule(game_dir + "/sce_module/" + filename, mod, err, err_cap)) return 0;
        if (filename == "libc.prx") {
            init_env_is_ret = InspectLibcInitEnvIsRet(mod) ? 1 : 0;
        }
        std::vector<Phdr> loads;
        uint64_t modsize = 0;
        for (const auto& p : mod.self.ph) {
            if (p.type == kPtLoad || p.type == kPtSceRelro) {
                if (p.filesz > p.memsz || p.vaddr > kMaxImageSize || p.memsz > kMaxImageSize - p.vaddr) {
                    return SetErr(err, err_cap, filename + ": invalid segment size") ? 1 : 0;
                }
                loads.push_back(p);
                modsize = std::max(modsize, p.vaddr + p.memsz);
            }
        }
        if (base > kMaxImageSize || modsize > kMaxImageSize - base) {
            return SetErr(err, err_cap, "linked image exceeds 512 MiB limit") ? 1 : 0;
        }
        if (image.size() < base + modsize) {
            image.resize(static_cast<size_t>(base + modsize), 0);
        }
        for (const auto& p : loads) {
            if (!CheckSpan(mod.self.elf.size(), p.offset, p.filesz)) {
                return SetErr(err, err_cap, filename + ": segment file span out of bounds") ? 1 : 0;
            }
            std::memcpy(image.data() + base + p.vaddr, mod.self.elf.data() + p.offset, static_cast<size_t>(p.filesz));
            segments.push_back({base + p.vaddr, p.memsz, p.flags});
        }

        const Phdr* tls = nullptr;
        for (const auto& p : mod.self.ph) {
            if (p.type == kPtTls) { tls = &p; break; }
        }
        uint64_t module_id = 0;
        if (tls) {
            if (tls->filesz > tls->memsz || !mapped_in(loads, tls->vaddr, tls->memsz)) {
                return SetErr(err, err_cap, filename + ": unsupported TLS layout") ? 1 : 0;
            }
            module_id = tls_module++;
        }

        for (const auto& r : mod.relocs) {
            if (!mapped_in(loads, r.target, 8)) {
                return SetErr(err, err_cap, filename + ": relocation outside image") ? 1 : 0;
            }
            const uint64_t target = base + r.target;
            if (r.kind == 8) {
                relocs.push_back({target, 0, static_cast<int64_t>(base) + r.addend, 0});
            } else if (r.kind == 16) {
                if (r.sym >= mod.symbols.size()) return SetErr(err, err_cap, filename + ": bad TLS sym") ? 1 : 0;
                const ElfSym& sym = mod.symbols[r.sym];
                if (!sym.name.empty() || sym.type != 3 || r.addend != 0 || module_id == 0) {
                    return SetErr(err, err_cap, filename + ": unsupported external TLS relocation") ? 1 : 0;
                }
                std::memcpy(image.data() + target, &module_id, 8);
            } else if (r.kind == 1 || r.kind == 6 || r.kind == 7) {
                if (r.sym >= mod.symbols.size()) return SetErr(err, err_cap, filename + ": bad reloc sym") ? 1 : 0;
                const ElfSym& sym = mod.symbols[r.sym];
                if (sym.section) {
                    if (sym.section == 0xfff1u) {
                        const uint64_t v = static_cast<uint64_t>(static_cast<int64_t>(sym.value) + r.addend);
                        std::memcpy(image.data() + target, &v, 8);
                    } else {
                        relocs.push_back({target, 0, static_cast<int64_t>(base + sym.value) + r.addend, 0});
                    }
                } else if (!sym.id.valid && sym.binding == 2) {
                    const uint64_t zero = 0;
                    std::memcpy(image.data() + target, &zero, 8);
                } else {
                    const uint64_t rk = (sym.type == 1) ? 2 : 1;
                    if ((rk == 1 && r.addend != 0) || r.addend < 0 || r.addend >= 4096) {
                        return SetErr(err, err_cap, filename + ": unsupported import addend") ? 1 : 0;
                    }
                    relocs.push_back({target, rk, static_cast<int64_t>(get_or_add_import(sym)), r.addend});
                }
            } else {
                return SetErr(err, err_cap, filename + ": unsupported relocation type") ? 1 : 0;
            }
        }

        for (const auto& s : mod.symbols) {
            if (s.section && (s.binding == 1 || s.binding == 2) && s.id.valid && (s.type == 1 || s.type == 2)) {
                if (!mapped_in(loads, s.value, std::max<uint64_t>(1, s.size))) {
                    return SetErr(err, err_cap, filename + ": export outside load segments") ? 1 : 0;
                }
                if (exports.find(s.id) != exports.end()) {
                    return SetErr(err, err_cap, filename + ": ambiguous export") ? 1 : 0;
                }
                const ExportVal ev{base + s.value, (s.type == 1) ? 2ULL : 1ULL};
                exports[s.id] = ev;
                by_nid[{s.id.nid, s.id.lib.first}].push_back(ev);
            }
        }

        fs_patched += PatchFsLoads(image, mod.self.ph, base);
        uint64_t init_off = 0;
        auto init_it = mod.tags.find(kDtInit);
        if (init_it != mod.tags.end()) init_off = init_it->second;
        mod_table.push_back(ModTableEntry{
            base, modsize, base + init_off,
            tls ? (base + tls->vaddr) : 0ULL,
            tls ? tls->memsz : 0ULL,
            tls ? tls->filesz : 0ULL,
            module_id
        });
        base = (base + modsize + 65535ULL) & ~65535ULL;
    }

    // 4. Resolve native bindings in exact import_list insertion order (matches Python dict iteration).
    struct BindingOut { uint64_t index, addr, kind; };
    std::vector<BindingOut> bindings;
    for (size_t idx = 0; idx < import_list.size(); ++idx) {
        const SymIdentity& id = import_list[idx].id;
        if (!id.valid) continue;
        const ExportVal* found = nullptr;
        auto it = exports.find(id);
        if (it != exports.end()) {
            found = &it->second;
        } else if (id.lib.first == "libSceLibcInternal") {
            auto nit = by_nid.find({id.nid, "libc"});
            if (nit != by_nid.end() && nit->second.size() == 1) {
                found = &nit->second[0];
            }
        }
        if (found) {
            bindings.push_back({static_cast<uint64_t>(idx), found->addr, found->kind});
        }
    }

    // 5. Eboot PT_TLS + PT_SCE_PROCPARAM.
    const Phdr* main_tls = nullptr;
    const Phdr* procparam = nullptr;
    for (const auto& p : main_mod.self.ph) {
        if (p.type == kPtTls && !main_tls) main_tls = &p;
        if (p.type == kPtSceProcParam && !procparam) procparam = &p;
    }
    if (!procparam) return SetErr(err, err_cap, "eboot.bin: missing PT_SCE_PROCPARAM") ? 1 : 0;
    if (main_tls && (main_tls->filesz > main_tls->memsz || main_tls->memsz > 1024ULL * 1024ULL ||
                     main_tls->vaddr + main_tls->filesz > main_size)) {
        return SetErr(err, err_cap, "eboot.bin: unsupported TLS layout") ? 1 : 0;
    }

    // 6. Serialize G3PROBE5 boot-linked.bin.
    std::vector<uint8_t> blob;
    blob.reserve(256 + mod_table.size() * 56 + bindings.size() * 24 + segments.size() * 24 +
                 import_list.size() * 128 + relocs.size() * 32 + image.size());
    const char magic[8] = {'G', '3', 'P', 'R', 'O', 'B', 'E', '5'};
    blob.insert(blob.end(), magic, magic + 8);
    AppendU64(blob, image.size());
    AppendU64(blob, main_mod.self.entry);
    AppendU64(blob, segments.size());
    AppendU64(blob, relocs.size());
    AppendU64(blob, import_list.size());
    AppendU64(blob, static_cast<uint64_t>(init_env_is_ret));
    AppendU64(blob, procparam->vaddr);
    AppendU64(blob, main_tls ? main_tls->vaddr : 0ULL);
    AppendU64(blob, main_tls ? main_tls->filesz : 0ULL);
    AppendU64(blob, main_tls ? main_tls->memsz : 0ULL);
    AppendU64(blob, main_tls ? main_tls->align : 0ULL);
    AppendU64(blob, mod_table.size());
    for (const auto& t : mod_table) {
        AppendU64(blob, t.base);
        AppendU64(blob, t.size);
        AppendU64(blob, t.init);
        AppendU64(blob, t.tls_address);
        AppendU64(blob, t.tls_memsz);
        AppendU64(blob, t.tls_filesz);
        AppendU64(blob, t.tls_module);
    }
    AppendU64(blob, bindings.size());
    for (const auto& b : bindings) {
        AppendU64(blob, b.index);
        AppendU64(blob, b.addr);
        AppendU64(blob, b.kind);
    }
    for (const auto& seg : segments) {
        AppendU64(blob, seg[0]);
        AppendU64(blob, seg[1]);
        AppendU64(blob, seg[2]);
    }
    for (const auto& imp : import_list) {
        if (imp.canonical.size() >= 128) return SetErr(err, err_cap, "import name >= 128 bytes") ? 1 : 0;
        const size_t pos = blob.size();
        blob.resize(pos + 128, 0);
        std::memcpy(blob.data() + pos, imp.canonical.data(), imp.canonical.size());
    }
    for (const auto& r : relocs) {
        AppendU64(blob, r.target);
        AppendU64(blob, r.kind);
        AppendI64(blob, r.value);
        AppendI64(blob, r.addend);
    }
    blob.insert(blob.end(), image.begin(), image.end());

    if (!WriteFileAtomic(req->out_boot_path, blob, err, err_cap)) return 0;

    // 7. Optionally serialize G3CONT01 content.bin (full-game SKU = 3).
    if (req->out_content_path && *req->out_content_path) {
        std::vector<uint8_t> cont;
        cont.reserve(28);
        const char cmagic[8] = {'G', '3', 'C', 'O', 'N', 'T', '0', '1'};
        cont.insert(cont.end(), cmagic, cmagic + 8);
        AppendU32(cont, 3u); // full SKU
        for (uint32_t p : sfo.user_params) AppendU32(cont, p);
        if (!WriteFileAtomic(req->out_content_path, cont, err, err_cap)) return 0;
    }

    if (out) {
        std::memset(out, 0, sizeof(*out));
        std::snprintf(out->title_id, sizeof(out->title_id), "%s", sfo.title_id.c_str());
        std::snprintf(out->app_ver, sizeof(out->app_ver), "%s", sfo.app_ver.c_str());
        std::snprintf(out->version, sizeof(out->version), "%s", sfo.version.c_str());
        std::snprintf(out->title, sizeof(out->title), "%s", sfo.title.c_str());
        out->image_size = image.size();
        out->entry_vaddr = main_mod.self.entry;
        out->module_count = static_cast<uint32_t>(mod_table.size());
        out->binding_count = static_cast<uint32_t>(bindings.size());
        out->import_count = static_cast<uint32_t>(import_list.size());
        out->fs_patched = fs_patched;
        out->init_env_is_ret = init_env_is_ret;
        out->is_hk_105 = (sfo.app_ver == "01.00" && sfo.version == "01.05") ? 1 : 0;
    }
    return 1;
}
