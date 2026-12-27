/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdint.h>
#include <string.h>

/* The translated fragment shaders a507264e and 71d465c6 load contrast,
 * brightness and RGBA scales from PS13 at bytes 24, 28 and 32. Shader
 * 89f12bc3 reads PS10 at 0, 4 and 16. Keep all four live scales as the
 * command post transitions from daylight to night. */
typedef struct {
    float contrast, brightness, scale[4], lookup[2];
    int valid;
} MapTone;

static inline MapTone map_tone(const uint8_t *data, uint32_t bytes, uint32_t slot) {
    MapTone tone = {0};
    const uint32_t scale = slot == 10 ? 16 : 32;
    if (!data || (slot != 10 && slot != 13) || bytes < scale + sizeof(tone.scale)) return tone;
    memcpy(tone.scale, data + scale, sizeof(tone.scale));
    // Nighttime lighting reads strength and lookup row from PS13 or PS8.
    if (slot == 13) memcpy(tone.lookup, data + 16, sizeof(tone.lookup));
    tone.valid = 1;
    const uint32_t at = slot == 10 ? 0 : 24;
    memcpy(&tone.contrast, data + at, 4);
    memcpy(&tone.brightness, data + at + 4, 4);
    return tone;
}

#define MAP_SPRITE_VS 0xc60b2031u
#define MAP_WAVE_VS 0x11023290u
#define MAP_SPRITE_PS 0xa507264eu
#define MAP_FOG_PS 0x71d465c6u
#define MAP_WAVE_PS 0x89f12bc3u

#define MAP_NIGHT_SPRITE_PS 0x0902f52eu
#define MAP_NIGHT_FOG_PS 0x76b92563u
#define MAP_NIGHT_WAVE_PS 0x9d491e76u

typedef enum {
    MAP_DEFAULT, MAP_SPRITE, MAP_FOG, MAP_WAVE,
    MAP_NIGHT_SPRITE, MAP_NIGHT_FOG, MAP_NIGHT_WAVE, MAP_VARIANT_COUNT
} MapVariant;

static inline MapVariant map_variant(uint32_t vs, uint32_t ps, MapTone sprite, MapTone wave, uint32_t fog_bytes) {
    if (vs == MAP_WAVE_VS && ps == MAP_WAVE_PS && wave.valid) return MAP_WAVE;
    if (vs == MAP_WAVE_VS && ps == MAP_NIGHT_WAVE_PS && wave.valid) return MAP_NIGHT_WAVE;
    if (vs != MAP_SPRITE_VS || !sprite.valid) return MAP_DEFAULT;
    if (ps == MAP_NIGHT_SPRITE_PS) return MAP_NIGHT_SPRITE;
    if (ps == MAP_NIGHT_FOG_PS && fog_bytes >= 96) return MAP_NIGHT_FOG;
    if (ps == MAP_SPRITE_PS) return MAP_SPRITE;
    if (ps == MAP_FOG_PS && fog_bytes >= 96) return MAP_FOG;
    return MAP_DEFAULT;
}

/* Starts immediately after NativePush.records at byte 8. */
typedef struct {
    uint32_t texture;
    float contrast, brightness;
    uint32_t lut;
    float lookup[2];
    float fog[4], scale[4];
} MapPush;
