// Programmable vertex-pulling shader for GPU-driven static world meshes (1.9-gpuworld).
// Build: glslangValidator -V --target-env vulkan1.2 -o GpuWorld.vert.spv GpuWorld.vert
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "GpuWorldCommon.glsl"

layout(set = 1, binding = 0, std430) readonly buffer FrameBuf     { GpuWorldFrame f; };
layout(set = 1, binding = 1, std430) readonly buffer InstancesBuf { GpuWorldInstance instances[]; };
layout(set = 1, binding = 2, std430) readonly buffer VertexBuf    { GpuWorldVertex vertices[]; };

layout(location = 0) out vec3 v_worldPos;
layout(location = 1) out vec3 v_smoothNormal;
layout(location = 2) out vec4 v_tangent;
layout(location = 3) out vec2 v_uv;
layout(location = 4) out vec4 v_color;
layout(location = 5) flat out uint v_instIdx;

vec3 TransformVec(vec3 v, vec4 r0, vec4 r1, vec4 r2) {
    return vec3(dot(r0.xyz, v), dot(r1.xyz, v), dot(r2.xyz, v));
}

void main() {
    const uint instIdx = uint(gl_InstanceIndex);
    const GpuWorldInstance inst = instances[instIdx];
    const GpuWorldVertex vert = vertices[uint(gl_VertexIndex)];

    const vec3 lp = vert.pos_u.xyz;
    const vec3 wp = vec3(
        dot(inst.row0.xyz, lp) + inst.row0.w,
        dot(inst.row1.xyz, lp) + inst.row1.w,
        dot(inst.row2.xyz, lp) + inst.row2.w);

    const vec4 clip = vec4(
        dot(f.vpRows[0].xyz, wp) + f.vpRows[0].w,
        dot(f.vpRows[1].xyz, wp) + f.vpRows[1].w,
        dot(f.vpRows[2].xyz, wp) + f.vpRows[2].w,
        dot(f.vpRows[3].xyz, wp) + f.vpRows[3].w);

    gl_Position = vec4(clip.x, -clip.y, clip.z, clip.w);

    v_worldPos     = wp;
    v_smoothNormal = TransformVec(vert.norm_v.xyz, inst.row0, inst.row1, inst.row2);
    v_tangent      = vec4(TransformVec(vert.tan_sign.xyz, inst.row0, inst.row1, inst.row2), vert.tan_sign.w);
    v_uv           = vec2(vert.pos_u.w, vert.norm_v.w);

    // Unpack D3DCOLOR (A<<24 | R<<16 | G<<8 | B)
    const uint c = vert.extra.x;
    v_color = vec4(
        float((c >> 16u) & 0xFFu) / 255.0,
        float((c >> 8u)  & 0xFFu) / 255.0,
        float(c          & 0xFFu) / 255.0,
        float((c >> 24u) & 0xFFu) / 255.0);
    v_instIdx = instIdx;
}
