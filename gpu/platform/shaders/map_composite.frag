// SPDX-License-Identifier: GPL-2.0-or-later
#version 450
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_nonuniform_qualifier : require

// NativeRecord in native_abi.h. Only the texture slots are read.
struct Record {
    uint slots[8];
    uvec2 blocks[32];
    uvec4 streams[16];
};
layout(buffer_reference, std430, buffer_reference_align=16) readonly buffer Records { Record draw[]; };
layout(push_constant) uniform Push { Records records; };
layout(set=0,binding=0) uniform texture2D images[];
layout(set=0,binding=1) uniform sampler filters[];
layout(location=15) flat in uint id;
layout(location=1) in vec4 sourceUV;
layout(location=6) in vec4 blurUV;
layout(location=7) in vec4 maskUV;
layout(location=0) out vec4 color;

mediump vec4 sampleSlotLod0(uint slot, vec2 uv) {
    uint word = records.draw[id].slots[slot];
    return textureLod(nonuniformEXT(sampler2D(images[word & 0xfffffu], filters[word >> 20])), uv, 0.0);
}

// For a black distortion map, the source UV offset is zero.
// All targets are single-mip: use textureLod(..., 0.0) to avoid quad-derivative LOD work.
void main() {
    mediump vec4 source = sampleSlotLod0(0, sourceUV.xy);
    mediump float mask = sampleSlotLod0(7, maskUV.xy).a;
    if (mask <= 0.0) {
        color = source;
        return;
    }
    mediump vec4 blur = sampleSlotLod0(6, blurUV.xy);
    color = mix(source, blur, mask);
}
