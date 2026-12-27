// SPDX-License-Identifier: GPL-2.0-or-later
// Separable blur for the native draw-record ABI (src/native_abi.h).
#version 460
#extension GL_EXT_buffer_reference2 : require
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require

layout(location = 0) in vec4 attr;
layout(location = 15) flat in uint record_index;
layout(location = 0) out vec4 color;
layout(set = 0, binding = 0) uniform texture2D images[];
layout(set = 0, binding = 1) uniform sampler samplers[];
layout(buffer_reference, std430, buffer_reference_align = 8) readonly buffer Draw {
    uint slots[8];
    uint64_t constants[32];
};
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer Kernel {
    vec4 taps[128];
    vec2 limit;
};
layout(push_constant) uniform Push { uint64_t records; };

void main() {
    Draw draw = Draw(records + uint64_t(record_index) * 544ul);
    uint slot = draw.slots[0];
    Kernel kernel = Kernel(draw.constants[16]);
    vec2 limit = kernel.limit;
    vec4 sum = vec4(0);
    // Keep the centre and symmetric offsets. Normalize surviving weights at image edges.
    for (int i = 39; i <= 87; i += 3) {
        vec4 tap = kernel.taps[i];
        vec2 uv = attr.xy + tap.xy;
        float weight = all(greaterThanEqual(uv, vec2(0))) && all(lessThanEqual(uv, limit)) ? tap.w : 0.0;
        vec3 rgb = textureLod(nonuniformEXT(sampler2D(images[nonuniformEXT(slot & 0xfffffu)],
                                                     samplers[nonuniformEXT(slot >> 20)])), uv, 0.0).rgb;
        sum += vec4(rgb, 1) * weight;
    }
    color = vec4(sum.rgb / max(sum.w, 1e-20), 1);
}
