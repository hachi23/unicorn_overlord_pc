/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Shared binary contract between the native SPIR-V translator (src/native_shader_spirv.c)
 * and the Vulkan renderer (src/native_vk.c). Both sides include this header so field offsets,
 * slot counts, and push-constant layout can never drift silently. */
#ifndef NATIVE_ABI_H
#define NATIVE_ABI_H

#include <stddef.h>
#include <stdint.h>

enum {
    NATIVE_TEXTURE_SLOTS = 8,
    NATIVE_GAME_SLOTS = 16,
    NATIVE_RECORD_STREAMS = 16,
    NATIVE_INDEX_LOCATION = 15,
    NATIVE_CONSTANT_BUFFER_STRIDE = 16,
    NATIVE_RECORD_SIZE = 544
};

/* One vertex stream entry inside a draw record (16 bytes). */
typedef struct {
    uint32_t address_low, address_high, stride, format;
} NativeRecordStream;

/* Each draw's record (544 bytes):
 *   - slot[8]:        bindless texture index (low 20 bits) | sampler index (high 12 bits)
 *   - block[2][16]:   GPU device address of each VS/PS constant buffer slot (0 -> zeroed ring start)
 *   - stream[16]:     vertex input streams (address, stride, format code) */
typedef struct {
    uint32_t slot[NATIVE_TEXTURE_SLOTS];
    uint64_t block[2][NATIVE_GAME_SLOTS];
    NativeRecordStream stream[NATIVE_RECORD_STREAMS];
} NativeRecord;

typedef struct {
    uint64_t records;
} NativePush;

_Static_assert(sizeof(NativeRecord) == NATIVE_RECORD_SIZE, "NativeRecord layout must match SPIR-V");
_Static_assert(offsetof(NativeRecord, slot) == 0, "NativeRecord.slot offset");
_Static_assert(offsetof(NativeRecord, block) == 32, "NativeRecord.block offset");
_Static_assert(offsetof(NativeRecord, stream) == 288, "NativeRecord.stream offset");

#endif
