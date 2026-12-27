// SPDX-License-Identifier: GPL-2.0-or-later
#version 450
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_EXT_control_flow_attributes : require

// Match NativeRecord in native_abi.h. PS15 carries the trim and compact tap counts.
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer Kernel {
    vec4 taps[128];
    vec2 limit;
};
struct Record {
    uint slots[8];
    Kernel vs[16];
    Kernel ps[15];
    uvec2 trim;
    uvec4 streams[16];
};
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer Records {
    Record draws[];
};
layout(push_constant) uniform Push { Records records; };
layout(set = 0, binding = 0) uniform texture2D images[];
layout(set = 0, binding = 1) uniform sampler filters[];
layout(location = 15) flat in uint drawIndex;
layout(location = 0) in vec4 uv;
layout(location = 0) out vec4 color;

void main() {
    Kernel kernel = records.draws[drawIndex].ps[0];
    uint bindingWord = records.draws[drawIndex].slots[0];
    uint texIdx = bindingWord & 0xfffffu;
    uint sampIdx = bindingWord >> 20;
    vec2 limit = kernel.limit;
    // Keep the loop small on Adreno. The source images have a single mip.
    uvec2 control = records.draws[drawIndex].trim;
    int trim = int(control.x);
    // Compact kernel is pre-normalized: clamp UVs inside the loop to eliminate
    // the divergent 49-tap edge branch (~12% of pixels on 1080p).
    if (control.y != 0u) {
        Kernel compact = records.draws[drawIndex].ps[14];
        mediump vec3 sum = vec3(0.0);
        [[dont_unroll]] for (uint i = 0; i < control.y; ++i) {
            vec4 tap = compact.taps[i];
            vec2 at = clamp(uv.xy + tap.xy, vec2(0.0), limit);
            mediump vec3 rgb = textureLod(nonuniformEXT(sampler2D(images[texIdx], filters[sampIdx])),
                                          at, 0.0).rgb;
            mediump float w = tap.w;
            sum += rgb * w;
        }
        color = vec4(sum, 1.0);
        return;
    }
    mediump vec4 sum = vec4(0.0);
    if (any(lessThan(uv.xy, vec2(0))) || any(greaterThan(uv.xy, limit))) trim = 0;
    [[dont_unroll]] for (int i = trim; i < 127 - trim; ++i) {
        vec4 tap = kernel.taps[i];
        vec2 at = uv.xy + tap.xy;
        if (tap.w != 0.0 && all(greaterThanEqual(at, vec2(0))) && all(lessThanEqual(at, limit))) {
            mediump vec3 rgb = textureLod(nonuniformEXT(sampler2D(images[texIdx], filters[sampIdx])),
                                          at, 0.0).rgb;
            mediump float w = tap.w;
            sum += vec4(rgb, 1.0) * w;
        }
    }
    color = vec4(sum.a != 0.0 ? sum.rgb / sum.a : vec3(0.0), 1.0);
}
