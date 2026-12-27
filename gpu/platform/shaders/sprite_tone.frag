// SPDX-License-Identifier: GPL-2.0-or-later
#version 450
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_nonuniform_qualifier : require

// NativeRecord, with PS14/15 holding inline tone parameters and flags.
struct Record {
    uint slots[8];
    uvec2 blocks[30];
    vec2 tone;
    uvec2 flags;
    uvec4 streams[16];
};
layout(buffer_reference, std430, buffer_reference_align=16) readonly buffer Records { Record draw[]; };
layout(push_constant) uniform Push { Records records; };
layout(set=0,binding=0) uniform texture2D images[];
layout(set=0,binding=1) uniform sampler filters[];
layout(location=15) flat in uint id;
layout(location=0) in vec4 tint;
layout(location=1) in vec4 uv;
#ifdef LIGHT_MAP
layout(location=3) in vec4 lightUv;
#endif
layout(location=0) out vec4 color;

void main() {
    uint tex = records.draw[id].slots[0];
    mediump vec4 base = tint * textureLod(nonuniformEXT(sampler2D(images[tex & 0xfffffu], filters[tex >> 20u])), uv.xy, 0.0);
    bool fast = records.draw[id].flags.x != 0u;
    if (fast && base.a < (0.5 / 255.0)) {
        discard;
    }
#ifdef LIGHT_MAP
    uint light = records.draw[id].slots[2];
    mediump vec4 lighting = textureLod(nonuniformEXT(sampler2D(images[light & 0xfffffu], filters[light >> 20u])), lightUv.xy, 0.0);
    base *= lighting * vec4(2.0, 2.0, 2.0, 1.0);
#endif
    mediump vec2 tone = records.draw[id].tone;
    if (tone.x != 0.0) {
        uint lut = records.draw[id].slots[4];
        vec2 coord = vec2(dot(base.rgb, vec3(0.2235, 0.6313, 0.0588)), tone.y);
        mediump vec3 mapped = textureLod(nonuniformEXT(sampler2D(images[lut & 0xfffffu], filters[lut >> 20u])), coord, 0.0).rgb;
        base.rgb = mix(base.rgb, mapped, tone.x);
    }
    color = base;
}
