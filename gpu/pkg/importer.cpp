// SPDX-License-Identifier: GPL-2.0-or-later
#include <cstring>
#include "common/io_file.h"
#include <functional>
#include <iostream>
#include <set>
#include "core/file_format/pkg.h"

namespace fs = std::filesystem;
using Progress = std::function<void(bool, int)>;

static void require(bool ok, const char* reason = "Incomplete or invalid PKG.") {
    if (!ok) throw std::runtime_error(reason);
}

// SFO offsets are little endian, unlike the outer package table.
static std::string field(const std::string& data, const char* key) {
    auto word = [&](size_t pos) {
        u32 value;
        require(pos + 4 <= data.size());
        std::memcpy(&value, data.data() + pos, 4);
        return value;
    };
    require(word(0) == 0x46535000);
    size_t keys = word(8), values = word(12), count = word(16);
    require(20 + count * 16 <= keys && keys <= values && values <= data.size());
    for (size_t i = 20; i < 20 + count * 16; i += 16) {
        size_t name = keys + (word(i) & 65535);
        require(name < values);
        if (data.compare(name, strlen(key) + 1, key, strlen(key) + 1)) continue;
        size_t start = values + word(i + 12), len = word(i + 4);
        require(len && start + len <= data.size() && data[start + len - 1] == 0);
        return data.substr(start, len - 1);
    }
    return {};
}

static void validate(const fs::path& path, bool update, bool standalone) {
    Common::FS::IOFile file(path, Common::FS::FileAccessMode::Read);
    PKGHeader h{};
    require(file.IsOpen() && file.Read(h) && h.magic == 0x7f434e54,
            "Choose a local, readable PS4 PKG.");
    require(h.pkg_content_type == 0x1a &&
            !memcmp(h.pkg_content_id, "HP0177-CUSA36381_00-UNICORNOVERLORD0", 36),
            "Expected Unicorn Overlord CUSA36381 game or update. Use Add DLC for add-ons.");
    u64 size = file.GetSize();
    require(h.pkg_size == size && h.pfs_image_offset < size &&
            h.pfs_image_size <= size - h.pfs_image_offset && h.pkg_table_entry_count <= 4096);
    file.Seek(u32(h.pkg_table_entry_offset));
    std::string sfo;
    for (u32 i = 0; i < h.pkg_table_entry_count; ++i) {
        PKGEntry entry{};
        require(file.Read(entry));
        require(u64(entry.offset) + entry.size <= size);
        if (entry.id != 0x1000) continue;
        require(sfo.empty() && entry.size <= 1024 * 1024);
        auto back = file.Tell();
        file.Seek(u32(entry.offset));
        sfo.resize(entry.size);
        require(file.ReadRaw<char>(sfo.data(), sfo.size()) == sfo.size());
        file.Seek(back);
    }
    require(field(sfo, "TITLE_ID") == "CUSA36381");
    require(field(sfo, "CATEGORY") == (update ? "gp" : "gd"),
            update ? "Select an update in the second slot." : "Select the base game in the first slot.");
    if (update) require(field(sfo, "APP_VER") == "01.04", "Expected update 01.04.");
    if (standalone) require(field(sfo, "VERSION") == "01.05" && field(sfo, "APP_VER") == "01.00",
                            "This base needs the separate 01.04 update PKG.");
}

static thread_local std::function<void(u64)> onBytes;
void ReportPackageBytes(u64 count) { onBytes(count); }

struct Package {
    PKG reader;
    std::vector<u32> files;
    u64 total = 0;

    void index(const fs::path& path, const fs::path& destination) {
        std::string error;
        require(reader.Extract(path, destination, error), "Cannot unpack PKG. Check format and free space.");
    }

    void plan(const std::set<std::string>& replaced = {}) {
        for (u32 i = 0; i < reader.GetNumberOfFiles(); ++i) {
            if (replaced.contains(reader.GetFileName(i))) continue;
            require(reader.GetFileSize(i) <= (64ull << 30) - total);
            total += reader.GetFileSize(i);
            files.push_back(i);
        }
        require(total > 0);
    }

    void extract(bool update, Progress progress) {
        progress(update, 0);
        u64 done = 0;
        int last = 0;
        onBytes = [&](u64 count) {
            done += count;
            int percent = done * 100 / total;
            if (last != percent) progress(update, last = percent);
        };
        struct Reset { ~Reset() { onBytes = {}; } } reset;
        for (auto i : files) reader.ExtractFiles(i);
        require(done == total);
    }
};

static void install(fs::path base, fs::path patch, fs::path destination, Progress progress) {
    validate(base, false, patch.empty());
    if (!patch.empty()) validate(patch, true, false);
    require(fs::create_directory(destination), "Expected an empty staging area.");
    Package game, update;
    auto fromPackage = [](bool update, auto operation) {
        try { operation(); }
        catch (const std::runtime_error& e) {
            throw std::runtime_error(std::string(update ? "Update PKG: " : "Game PKG: ") + e.what());
        }
    };
    fromPackage(false, [&] { game.index(base, destination); });
    std::set<std::string> replaced;
    if (!patch.empty()) {
        fromPackage(true, [&] { update.index(patch, destination); });
        update.plan();
        for (auto i : update.files) {
            auto name = update.reader.GetFileName(i);
            if (name.starts_with("Unicorn") && name.ends_with(".CPK") && update.reader.GetFileSize(i))
                replaced.insert(name);
        }
    }
    game.plan(replaced);
    require(fs::space(destination).available > game.total + update.total + (256ull << 20),
            "Insufficient storage. Free space for the unpacked game and update.");
    fromPackage(false, [&] { game.extract(false, progress); });
    if (!patch.empty()) fromPackage(true, [&] { update.extract(true, progress); });
    require(fs::is_regular_file(destination / "eboot.bin") && fs::is_directory(destination / "sce_module") &&
            fs::is_regular_file(destination / "sce_sys/param.sfo"), "Incomplete game files.");
}

#if defined(__ANDROID__) || defined(UO_HOST_JNI)
#include <jni.h>
extern "C" JNIEXPORT void JNICALL
Java_com_vwport_unicornoverlord_LauncherSession_checkSlots(
        JNIEnv* env, jobject, jint game, jint patch) {
    try {
        validate("/proc/self/fd/" + std::to_string(game), false, patch < 0);
        if (patch >= 0) validate("/proc/self/fd/" + std::to_string(patch), true, false);
    } catch (const std::exception& e) {
        env->ThrowNew(env->FindClass("java/io/IOException"), e.what());
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_vwport_unicornoverlord_LauncherSession_importPackages(
        JNIEnv* env, jobject activity, jint game, jint patch, jstring output) {
    auto fdPath = [](int fd) { return "/proc/self/fd/" + std::to_string(fd); };
    auto callback = env->GetMethodID(env->GetObjectClass(activity), "progress", "(ZI)V");
    if (!callback) return nullptr;
    const char* path = env->GetStringUTFChars(output, nullptr);
    if (!path) return nullptr;
    std::string destination(path);
    env->ReleaseStringUTFChars(output, path);
    try {
        install(fdPath(game), patch < 0 ? "" : fdPath(patch), destination, [&](bool update, int percent) {
            env->CallVoidMethod(activity, callback, jboolean(update), percent);
        });
        return nullptr;
    } catch (const std::runtime_error& e) {
        return env->NewStringUTF(e.what());
    } catch (...) {
        return env->NewStringUTF("Cannot read this PKG. Choose a supported local file.");
    }
}
#else
int main(int argc, char** argv) {
    if (argc != 3 && argc != 4) return 2;
    try {
        install(argv[2], argc == 4 ? argv[3] : "", argv[1], [](bool update, int p) {
            std::cerr << (update ? "Update " : "Game ") << p << "%\n";
        });
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
#endif
