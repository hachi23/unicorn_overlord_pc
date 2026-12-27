// SPDX-License-Identifier: GPL-2.0-or-later
#version 450
#extension GL_EXT_nonuniform_qualifier : require

// NativePush.records occupies bytes 0..7. The descriptor index and
// lighting are uniform across every instance in this indirect batch.
layout(push_constant) uniform Push {
    layout(offset=8) uint word;
    float contrast;
    float brightness;
#ifdef MAP_NIGHT
    uint lut;
    vec2 lookup;
#endif
#ifdef MAP_FOG
    layout(offset=32) vec4 fog;
#endif
    layout(offset=48) vec4 scale;
};
layout(set=0,binding=0) uniform texture2D images[];
layout(set=0,binding=1) uniform sampler filters[];
layout(location=0) in vec4 tint;
layout(location=1) in vec4 uv;
layout(location=0) out vec4 color;

// Day and night sprite, wave and fog variants are selected by native_map_tone.h.
// Both fog variants mix PS0 bytes 80..95 before the optional nighttime lookup.
// All game textures are single-mip (maxLod=0): use textureLod(..., 0.0) to skip
// quad-derivative LOD overhead and helper-lane penalties around discard on Adreno.
void main() {
    uint texIdx = word & 0xfffffu;
    uint sampIdx = (word >> 20u) & 0x3fu;
    mediump vec4 texel = textureLod(sampler2D(images[texIdx], filters[sampIdx]), uv.xy, 0.0);
    mediump float alpha = (texel.a * tint.a) * scale.a;
    // Under standard source-alpha blending (bit 31 set), pixels that round to 0/255 alpha
    // leave the destination untouched. Discarding early skips LUT fetch, lighting math, and GMEM blend RMW.
    if ((word & 0x80000000u) != 0u && alpha < (0.5 / 255.0)) {
        discard;
    }
#ifdef MAP_FOG
    mediump vec3 rgb = texel.rgb * tint.rgb;
    rgb = mix(rgb, fog.rgb, fog.w);
#elif defined(MAP_NIGHT)
    mediump vec3 rgb = texel.rgb * tint.rgb;
#else
    mediump vec3 rgb = (texel.rgb * tint.rgb) * scale.rgb;
#endif
#ifdef MAP_NIGHT
    if (lookup.x != 0.0) {
        mediump float luma = dot(rgb, vec3(0.2235, 0.6313, 0.0588));
        mediump vec3 mapped = textureLod(sampler2D(images[lut & 0xfffffu], filters[(lut >> 20u) & 0x3fu]),
                                         vec2(luma, lookup.y), 0.0).rgb;
        rgb = mix(rgb, mapped, lookup.x);
    }
#endif
#if defined(MAP_FOG) || defined(MAP_NIGHT)
    rgb *= scale.rgb;
#endif
    mediump vec3 result = clamp(contrast * ((rgb + brightness) - 0.5) + 0.5, 0.0, 1.0);
    color = vec4(result, alpha);
}
