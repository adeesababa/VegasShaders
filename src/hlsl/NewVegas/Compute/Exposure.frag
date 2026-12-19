// Exposure's pass as a Vulkan pass (needs NVR DXVK): Effects/Exposure.fx.hlsl technique 0 (ExposurePS), line for line.
// Output: the frame's colour corrected, delinearised, alpha 1. effects/Exposure.cpp ExtRender fills the push block.
#version 450
#extension GL_GOOGLE_include_directive : enable
#extension GL_EXT_samplerless_texture_functions : enable
#include "Common.glsl"

layout(location = 0) out vec4 outColor;

layout(set = 1, binding = 0) uniform texture2D t_rendered;	// TESR_RenderedBuffer (the frame before exposure)
layout(set = 1, binding = 1) uniform texture2D t_avgLuma;	// TESR_AvgLumaBuffer (1 x 1)

layout(push_constant) uniform Push {
    vec4 exposureData;	// 0: TESR_ExposureData (x pivot, y strength)
    uint samplerIndex;	// 16: LINEAR, CLAMP
    float minMeteredLuma;
    uint mode;			// 24: 0 classic, 1 GT7
    uint pad;
    vec4 gt7Params;		// 32: x aeStrength, y wbStrength, z lightLimit, w envDuv
} pc;

vec2 gt7PlanckUV(float T) {
    float u = (0.860117757 + 1.54118254e-4 * T + 1.28641212e-7 * T * T) / (1.0 + 8.42420235e-4 * T + 7.08145163e-7 * T * T);
    float v = (0.317398726 + 4.22806245e-5 * T + 4.20481691e-8 * T * T) / (1.0 - 2.89741816e-5 * T + 1.61456053e-7 * T * T);
    return vec2(u, v);
}

vec2 gt7UVtoXY(vec2 uv) {
    float d = 2.0 * uv.x - 8.0 * uv.y + 4.0;
    return vec2(3.0 * uv.x, 2.0 * uv.y) / d;
}

vec2 gt7LocusNormal(float T) {
    vec2 t = gt7PlanckUV(T * 1.01) - gt7PlanckUV(T * 0.99);
    vec2 n = normalize(vec2(-t.y, t.x));
    return n.y < 0.0 ? -n : n;
}

vec2 gt7WhiteXY(float T, float duv) {
    return gt7UVtoXY(gt7PlanckUV(T) + duv * gt7LocusNormal(T));
}

vec3 gt7WhiteBalance(vec3 rgb, vec2 srcXY, float strength) {
    const vec2 d65 = vec2(0.31271, 0.32902);
    const mat3 rgb2xyz = mat3(
        0.4124564, 0.2126729, 0.0193339,
        0.3575761, 0.7151522, 0.1191920,
        0.1804375, 0.0721750, 0.9503041
    );
    const mat3 xyz2rgb = mat3(
         3.2404542, -0.9692660,  0.0556434,
        -1.5371385,  1.8760108, -0.2040259,
        -0.4985314,  0.0415560,  1.0572252
    );
    const mat3 bradford = mat3(
         0.8951, -0.7502,  0.0389,
         0.2664,  1.7135, -0.0685,
        -0.1614,  0.0367,  1.0296
    );
    const mat3 bradfordInv = mat3(
         0.9869929,  0.4323053, -0.0085287,
        -0.1470543,  0.5183603,  0.0400428,
         0.1599627,  0.0492912,  0.9684867
    );
    srcXY = mix(d65, srcXY, clamp(strength, 0.0, 1.0));
    vec3 srcLMS = bradford * vec3(srcXY.x / srcXY.y, 1.0, (1.0 - srcXY.x - srcXY.y) / srcXY.y);
    vec3 dstLMS = bradford * vec3(d65.x / d65.y, 1.0, (1.0 - d65.x - d65.y) / d65.y);
    vec3 lms = (bradford * (rgb2xyz * rgb)) * (dstLMS / srcLMS);
    return xyz2rgb * (bradfordInv * lms);
}

void main() {
    const float floorValue = 1.0e-6;
    vec2 size = vec2(textureSize(t_rendered, 0));
    vec2 uv = gl_FragCoord.xy / size;

    vec3 linearColour = linearize(textureLod(sampler2D(t_rendered, NVR_SAMPLER(pc.samplerIndex)), uv, 0.0).rgb);
    if (pc.mode != 0u) {
        vec4 state = textureLod(sampler2D(t_avgLuma, NVR_SAMPLER(pc.samplerIndex)), vec2(0.5), 0.0);
        vec3 corrected = linearColour;
        if (state.a > 50.0) {
            float T = 1.0e6 / state.a;
            corrected = gt7WhiteBalance(corrected, gt7WhiteXY(T, pc.gt7Params.w), pc.gt7Params.y);
            corrected *= exp2(max(pc.gt7Params.z - state.r, 0.0) * pc.gt7Params.x);
        }
        outColor = vec4(delinearize(max(corrected, vec3(0.0))), 1.0);
        return;
    }

    float average = max(textureLod(sampler2D(t_avgLuma, NVR_SAMPLER(pc.samplerIndex)), vec2(0.5), 0.0).g, max(pc.minMeteredLuma, floorValue));
    float pivot = max(pc.exposureData.x, floorValue);
    float strength = pc.exposureData.y;

    float up = max(log(average / pivot), 0.0) + 1.0;
    float down = max(log(pivot / average), 0.0) + 1.0;
    float factor = up / down;

    vec3 corrected = mix(linearColour, linearColour / factor, strength);
    outColor = vec4(delinearize(corrected), 1.0);
}
