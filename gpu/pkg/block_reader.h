// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cerrno>
#include <fcntl.h>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <unistd.h>

// SAF descriptors can share a cursor with the provider and with dup() streams.
class BlockReader {
    int fd;
public:
    explicit BlockReader(const std::filesystem::path& path)
        : fd(path.native().starts_with("/proc/self/fd/")
             ? dup(std::stoi(path.filename().string())) : open(path.c_str(), O_RDONLY | O_CLOEXEC)) {
        if (fd < 0) throw std::runtime_error("Cannot open local PKG");
    }
    BlockReader(const BlockReader&) = delete;
    BlockReader& operator=(const BlockReader&) = delete;
    ~BlockReader() { close(fd); }

    void readAt(uint64_t offset, std::span<unsigned char> bytes) const {
        while (!bytes.empty()) {
            auto n = pread(fd, bytes.data(), bytes.size(), offset);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) throw std::runtime_error("PKG read failed at byte " + std::to_string(offset));
            bytes = bytes.subspan(n);
            offset += n;
        }
    }
};
