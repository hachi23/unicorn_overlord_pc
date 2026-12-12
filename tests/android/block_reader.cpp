// SPDX-License-Identifier: GPL-2.0-or-later
#include "../../gpu/pkg/block_reader.h"
#include <array>
#include <cassert>
#include <cstdio>

int main() {
    auto file = std::tmpfile();
    assert(file);
    int fd = fileno(file);
    constexpr off_t offset = (5LL << 30) + 123;
    assert(pwrite(fd, "test", 4, offset) == 4);
    assert(lseek(fd, 23, SEEK_SET) == 23);
    BlockReader reader("/proc/self/fd/" + std::to_string(fd));
    std::array<unsigned char, 4> bytes{};
    reader.readAt(offset, bytes);
    assert((bytes == std::array<unsigned char, 4>{'t','e','s','t'}));
    assert(lseek(fd, 0, SEEK_CUR) == 23);
    try {
        reader.readAt(offset + 1, bytes);
        assert(false);
    } catch (const std::runtime_error&) {}
    fclose(file);
}
