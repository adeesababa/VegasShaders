// Bindless GBufferV2 + ambient/emissive/fog writer for GPU-driven static world meshes (1.9-gpuworld).
// Build: glslangValidator -V --target-env vulkan1.2 -o GpuWorld.frag.spv GpuWorld.frag
#version 450
#extension GL_GOOGLE_include_directive : enable
#extension GL_EXT_nonuniform_qualifier : require
#include "GpuWorldCommon.glsl"
#ifdef GPU_WORLD_OPAQUE
layout(early_fragment_tests) in;
#endif

layout(set = 0, binding = 0) uniform sampler u_samplers[4];
layout(set = 0, binding = 1) uniform texture2D u_textures[];

layout(set = 1, binding = 0, std430) readonly buffer FrameBuf     { GpuWorldFrame f; };
layout(set = 1, binding = 1, std430) readonly buffer InstancesBuf { GpuWorldInstance instances[]; };

layout(push_constant) uniform Push {
    uvec4 params; // x = passTag (1 = Pass1, 2 = Pass2)
} pc;

layout(location = 0) in vec3 v_worldPos;
layout(location = 1) in vec3 v_smoothNormal;
layout(location = 2) in vec4 v_tangent;
layout(location = 3) in vec2 v_uv;
layout(location = 4) in vec4 v_color;
layout(location = 5) flat in uint v_instIdx;

layout(location = 0) out vec4 o_color;
layout(location = 1) out vec4 o_albedo;
layout(location = 2) out vec4 o_material;
layout(location = 3) out vec4 o_normal;

vec4 sampleBindless(uint texSlot, uint smpIdx, vec2 uv, float bias) {
    if (smpIdx == 0u) return texture(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[0]), uv, bias);
    if (smpIdx == 1u) return texture(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[1]), uv, bias);
    if (smpIdx == 2u) return texture(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[2]), uv, bias);
    return texture(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[3]), uv, bias);
}

vec2 encodeNormal(vec3 n) {
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1.0e-6);
    vec2 e = n.xy;
    if (n.z < 0.0) e = (1.0 - abs(e.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return e;
}

float triangleFlip(vec3 n, vec3 p, vec3 face) {
    const float ff = dot(face, face);
    const float side = dot(face, p);
    const float nf = dot(n, face);
    const bool usable = side * side > 1.0e-8 * ff * dot(p, p);
    const float test = usable ? (nf * nf > 0.01 * dot(n, n) * ff ? nf * side : -1.0) : dot(n, p);
    return test > 0.0 ? -1.0 : 1.0;
}

vec3 skyAmbientRadiance(vec3 N) {
    vec3 E = f.skySH[0].rgb
           + f.skySH[1].rgb * N.y
           + f.skySH[2].rgb * N.z
           + f.skySH[3].rgb * N.x
           + f.skySH[4].rgb * (N.x * N.y)
           + f.skySH[5].rgb * (N.y * N.z)
           + f.skySH[6].rgb * (3.0 * N.z * N.z - 1.0)
           + f.skySH[7].rgb * (N.x * N.z)
           + f.skySH[8].rgb * (N.x * N.x - N.y * N.y);
    return sqrt(max(E, vec3(0.0)));
}

void main() {
    const vec3 dp1 = dFdx(v_worldPos);
    const vec3 dp2 = dFdy(v_worldPos);
    const vec2 duv1 = dFdx(v_uv);
    const vec2 duv2 = dFdy(v_uv);
    const float mipBias = f.texParams.x;

    const GpuWorldInstance inst = instances[v_instIdx];
    const uint flags = inst.geom.w;

    const bool twoSided    = (flags & GW_FLAG_TWO_SIDED) != 0u;
    const bool alphaTest   = (flags & GW_FLAG_ALPHA_TEST) != 0u;
    const bool hasSpec     = (flags & GW_FLAG_SPECULAR) != 0u;
    const bool hasSun      = (flags & GW_FLAG_HAS_SUN) != 0u;
    const bool clampU      = (flags & GW_FLAG_CLAMP_U) != 0u;
    const bool clampV      = (flags & GW_FLAG_CLAMP_V) != 0u;
    const bool noHighlight = (flags & GW_FLAG_NO_HIGHLIGHT) != 0u;
    const bool hasVColor   = (flags & GW_FLAG_HAS_VCOLOR) != 0u;
    const bool isExterior  = (flags & GW_FLAG_IS_EXTERIOR) != 0u;
    const bool isEnvMapped = (flags & GW_FLAG_ENV_MAPPED) != 0u;
    const bool hasGlow     = (flags & GW_FLAG_HAS_GLOW) != 0u;
    const uint smpIdx      = (clampU ? 1u : 0u) | (clampV ? 2u : 0u);

    vec4 diffSample = vec4(1.0);
    if (inst.tex.x != 0u)
        diffSample = sampleBindless(inst.tex.x, smpIdx, v_uv, mipBias);

#ifndef GPU_WORLD_OPAQUE
    const float alphaFw = fwidth(diffSample.a);

    if (alphaTest) {
        float cutAlpha = diffSample.a;
        if (f.texParams.y > 0.5) {
            // FarCoverage (mirrors AlphaHash.hlsl AlphaCutCoverage)
            if (f.alphaHash.w > 0.0 && f.alphaHash.x < 1.5 && inst.tex.x != 0u) {
                const float q = floor(f.alphaHash.w * 0.5);
                const float scale = f.alphaHash.w - 2.0 * q;
                const vec2 texSz = vec2(textureSize(sampler2D(u_textures[nonuniformEXT(inst.tex.x)], u_samplers[0]), 0));
                const vec2 dx = duv1 * texSz;
                const vec2 dy = duv2 * texSz;
                const float footprint = max(dot(dx, dx), dot(dy, dy));
                const float mip = 0.5 * log2(max(footprint, 1.0e-12)) + mipBias;
                cutAlpha = clamp(cutAlpha * (1.0 + max(mip, 0.0) * scale), 0.0, 1.0);
            }
            // SmoothCutouts hashed alpha test (mirrors AlphaHash.hlsl AlphaHash)
            if (f.alphaHash.x > 0.5) {
                const float style = floor(f.alphaHash.z * (1.0 / 16.0));
                const float width = max(alphaFw * (f.alphaHash.z - 16.0 * style), 1.0 / 255.0);
                const float band = style > 5.5 ? 3.0 : style > 4.5 ? 1.5 : style > 2.5 ? 2.0 : 1.0;
                const float ref = inst.bmin.w;
                const float soft = clamp((cutAlpha - ref) * band + ref, 0.0, 1.0);
                const float coverage = (f.alphaHash.x > 1.5) ? soft : clamp((cutAlpha - ref) / width + 0.5, 0.0, 1.0);
                const vec2 vpos = gl_FragCoord.xy - vec2(0.5);
                const vec2 p = vpos + (style < 0.5 ? f.alphaHash.y : 0.0);
                const float noise = fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))) + (style < 0.5 ? 0.0 : f.alphaHash.y));
                cutAlpha = (coverage > noise) ? 1.0 : -1.0;
            }
        }
        if (cutAlpha < inst.bmin.w)
            discard;
    }
#endif

    vec4 normSample = vec4(0.5, 0.5, 1.0, 0.0);
    if (inst.tex.y != 0u)
        normSample = sampleBindless(inst.tex.y, smpIdx, v_uv, mipBias);

    const vec3 albedoStored = hasVColor ? (diffSample.rgb * v_color.rgb) : diffSample.rgb;
    const float gamma = f.ambientColor.w;
    const float invGamma = f.fogParams.w;
    const vec3 baseColor = (gamma > 1.0) ? pow(max(albedoStored, vec3(0.0)), vec3(gamma)) : albedoStored;

    // Smooth normal (CapturedNormalOutTri: triangle-side flip)
    const vec3 faceN = cross(dp1, dp2);

    float lenN2 = dot(v_smoothNormal, v_smoothNormal);
    vec3 smoothN = lenN2 >= 1.0e-6 ? (v_smoothNormal * inversesqrt(lenN2)) : normalize(faceN * (dot(faceN, v_worldPos) > 0.0 ? -1.0 : 1.0));
    if (lenN2 >= 1.0e-6) {
        smoothN *= triangleFlip(smoothN, v_worldPos, faceN);
    }

    // Normal-mapped shading normal (CapturedDerivFrame using screen derivatives, matching HLSL Schuler frame)
    vec3 shadeN = smoothN;
    if (inst.tex.y != 0u) {
        vec3 tsN = normSample.xyz * 2.0 - 1.0;
        const vec3 dp2perp = cross(dp2, smoothN);
        const vec3 dp1perp = cross(smoothN, dp1);
        const vec3 t = dp2perp * duv1.x + dp1perp * duv2.x;
        const vec3 b = dp2perp * duv1.y + dp1perp * duv2.y;
        const float invmax = inversesqrt(max(max(dot(t, t), dot(b, b)), 1.0e-30));
        shadeN = normalize((t * tsN.x + b * tsN.y) * (-invmax) + smoothN * tsN.z);
    }

    // Ambient lighting (flat ambient + SH skylight in exteriors, scaled by _rmaos occlusion when present)
    const bool hasRmaos = (inst.matParams2.y < -0.5);
    vec4 rmaos = vec4(1.0, 0.0, 1.0, 1.0);
    float rmaosAmb = 1.0;
    if (hasRmaos && inst.tex.w != 0u) {
        rmaos = sampleBindless(inst.tex.w, smpIdx, v_uv, mipBias);
        if (inst.matParams.y < -0.5) {
            if (rmaos.g > 0.10 && rmaos.g < 0.62 && inst.matParams.x > 0.0)
                rmaos.r = max(rmaos.r, inst.matParams.x * 0.85);
            rmaos.g *= smoothstep(0.58, 0.75, rmaos.g);
        }
        const float aoRaw = -inst.matParams2.y - 1.0;
        const float aoStr = (aoRaw >= 7.5) ? (aoRaw - 8.0) : aoRaw;
        rmaosAmb = mix(1.0, rmaos.b, clamp(aoStr, 0.0, 1.0));
    }
    vec3 lighting = f.ambientColor.rgb * f.misc2.x * baseColor * rmaosAmb;
    if (isExterior && f.sunDir.w > 0.0) {
        vec3 sky = skyAmbientRadiance(smoothN);
        if (gamma > 1.0) sky = pow(max(sky, vec3(0.0)), vec3(gamma));
        lighting += sky * f.sunDir.w * baseColor * rmaosAmb;
    }

    // Emissive / glow-map contribution
    const vec3 emitCol = vec3(inst.matParams.z, inst.matParams.w, inst.matParams2.x);
    float glowDecouple = 0.0;
    if (hasGlow && inst.tex.z != 0u) {
        const vec3 glowTex = sampleBindless(inst.tex.z, smpIdx, v_uv, mipBias).rgb;
        const vec3 glowRaw = glowTex * emitCol;
        const float glowScale = f.pbrEnv.x;
        glowDecouple = (glowScale > 0.0) ? clamp(max(glowRaw.r, max(glowRaw.g, glowRaw.b)), 0.0, 1.0) : 0.0;
        const vec3 glowLin = (gamma > 1.0) ? pow(max(glowRaw, vec3(0.0)), vec3(gamma)) : glowRaw;
        lighting = lighting * (1.0 - glowDecouple) + baseColor * glowLin * (glowScale > 0.0 ? glowScale : 1.0);
    } else if (any(greaterThan(emitCol, vec3(0.0)))) {
        vec3 emitLin = (gamma > 1.0) ? pow(max(emitCol, vec3(0.0)), vec3(gamma)) : emitCol;
        lighting += baseColor * emitLin;
    }

    // Fog in stored curve + LinearSceneOut decode
    vec3 shaded = (gamma > 1.0) ? pow(max(lighting, vec3(0.0)), vec3(invGamma)) : lighting;
    float fogKeep = 1.0;
    if (f.fogColor.w > 0.5) {
        const float dist = length(v_worldPos);
        const float rawFog = clamp((dist - f.fogParams.x) * f.fogParams.y, 0.0, 1.0);
        const float fogAmt = (rawFog > 0.0) ? pow(rawFog, max(f.fogParams.z, 1.0e-4)) : 0.0;
        shaded = mix(shaded, f.fogColor.rgb, fogAmt);
        fogKeep = 1.0 - fogAmt;
    }

    const int dbg = int(f.misc.y + 0.5);
    if (dbg == 1) {
        shaded = vec3(0.15, 0.85, 0.95);
    } else if (dbg == 2) {
        shaded = (pc.params.x == 1u) ? vec3(0.15, 0.90, 0.25) : vec3(0.95, 0.85, 0.15);
    }

    vec3 outColor = (f.misc.z > 0.5 && gamma > 1.0) ? pow(max(shaded, vec3(0.0)), vec3(gamma)) : shaded;

    // Roughness, env/rule/_rmaos metalness & GBufferV2 packing
    const float gloss = normSample.a;
    float rough = clamp(max(0.043, 1.0 - gloss) * f.misc2.y, 0.02, 1.0);
    if (inst.matParams.x >= 0.0) {
        rough = clamp(mix(inst.matParams.x, inst.matParams2.w, clamp(1.0 - gloss, 0.0, 1.0)), 0.02, 1.0);
    }

    const float deferredSheen = f.misc.w;
    bool outSpecBit = hasSpec;
    if (!hasSpec && deferredSheen > 0.0) {
        outSpecBit = true;
        rough = deferredSheen;
    }

    float metal = 0.0;
    if (hasRmaos) {
        rough = max(rmaos.r, 0.02);
        const bool metalFromMap = (-inst.matParams2.y - 1.0) >= 7.5;
        if (metalFromMap)
            metal = clamp(rmaos.g, 0.0, 1.0) * f.pbrEnv.w;
    } else if (isEnvMapped) {
        const float envMaskVal = (inst.tex.w != 0u)
            ? sampleBindless(inst.tex.w, smpIdx, v_uv, mipBias).g
            : mix(gloss, 1.0, inst.matParams2.y);
        metal = clamp(inst.matParams.y * envMaskVal, 0.0, 1.0) * f.pbrEnv.w;
        if (metal > 0.001) {
            const float metalRough = (inst.matParams.x >= 0.0)
                ? mix(inst.matParams2.w, inst.matParams.x, envMaskVal)
                : mix(f.pbrEnv.y, f.pbrEnv.z, envMaskVal);
            rough = mix(rough, clamp(metalRough, 0.02, 1.0), metal);
        }
    } else if (inst.matParams.y > 0.0) {
        metal = clamp(inst.matParams.y, 0.0, 1.0) * f.pbrEnv.w;
        if (metal > 0.001) {
            const float metalRough = (inst.matParams.x >= 0.0)
                ? mix(inst.matParams2.w, inst.matParams.x, gloss)
                : mix(f.pbrEnv.y, f.pbrEnv.z, gloss);
            rough = mix(rough, clamp(metalRough, 0.02, 1.0), metal);
        }
    }

    const vec3 outAlbedo = baseColor * (1.0 - glowDecouple);
    rough = mix(rough, 1.0, glowDecouple);
    metal *= (1.0 - glowDecouple);

    const float gbv2Rough = noHighlight ? (-2.0 - rough) : rough;

    const float matClass = float((flags >> 8u) & 0xFu);
    const float specBit  = outSpecBit ? 16.0 : 0.0;
    const vec2 shadeOct  = encodeNormal(shadeN);
    const vec2 smoothOct = encodeNormal(smoothN);

    float normAlpha = 1.0;
    if (hasRmaos) {
        const float f0 = 0.04 * rmaos.a * (1.0 - glowDecouple);
        const float s = 1.0 + floor(clamp(f0 * 12.5, 0.0, 1.0) * 8.0 + 0.5);
        normAlpha = 1.0 + (48.0 * s) / 1024.0;
    }

    o_color    = vec4(outColor, 1.0);
    o_albedo   = vec4(outAlbedo, (hasSun ? 1.0 : 3.0) + fogKeep);
    o_material = vec4(matClass + specBit + 0.49 * metal, shadeOct.x, gbv2Rough, shadeOct.y);
    o_normal   = vec4(smoothOct.x, smoothOct.y, min(length(v_worldPos), 65000.0), normAlpha);
}
