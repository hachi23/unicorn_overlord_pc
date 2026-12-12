/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Software BC1/BC2/BC3/BC4/BC5/BC7 -> RGBA8 block decoder fallback.
 * Used on mobile/Android GPUs or emulators that do not expose VkPhysicalDeviceFeatures.textureCompressionBC. */
#ifndef VW_BC_DECODE_H
#define VW_BC_DECODE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Decode a tightly-packed 2D BCn image (width x height pixels, row stride = ((width+3)/4)*block_bytes)
 * into tightly-packed RGBA8 (width * height * 4 bytes).
 * fmt matches GNM_FMT_BC1..BC7 (35..39, 41). Returns 1 on success, 0 if unsupported format. */
int vw_bc_decode_image(uint32_t gnm_fmt, const uint8_t *src, uint8_t *dst_rgba, uint32_t width, uint32_t height);

/* Pitch is in compressed blocks. For tiled surfaces morton maps each position
 * in an 8x8 tile to its block offset. Pass NULL for linear rows. */
int vw_bc_decode_surface(uint32_t gnm_fmt, const uint8_t *src, uint8_t *dst_rgba,
                         uint32_t width, uint32_t height, uint32_t pitch, const uint8_t *morton);

#ifdef __cplusplus
}
#endif

#endif /* VW_BC_DECODE_H */
