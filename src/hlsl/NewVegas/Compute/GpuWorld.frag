// Bindless GBufferV2 + ambient/emissive/fog writer for GPU-driven static world meshes (1.9-gpuworld).
// Build: glslangValidator -V --target-env vulkan1.2 -o GpuWorld.frag.spv GpuWorld.frag
#version 450
#extension GL_GOOGLE_include_directive : enable
#extension GL_EXT_nonuniform_qualifier : require
#include "GpuWorldCommon.glsl"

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
    const uint smpIdx      = (clampU ? 1u : 0u) | (clampV ? 2u : 0u);

    vec4 diffSample = vec4(1.0);
    if (inst.tex.x != 0u)
        diffSample = texture(sampler2D(u_textures[nonuniformEXT(inst.tex.x)], u_samplers[smpIdx]), v_uv);

    if (alphaTest && diffSample.a < inst.bmin.w)
        discard;

    vec4 normSample = vec4(0.5, 0.5, 1.0, 0.0);
    if (inst.tex.y != 0u)
        normSample = texture(sampler2D(u_textures[nonuniformEXT(inst.tex.y)], u_samplers[smpIdx]), v_uv);

    const vec3 albedoStored = hasVColor ? (diffSample.rgb * v_color.rgb) : diffSample.rgb;
    const float gamma = f.ambientColor.w;
    const float invGamma = f.fogParams.w;
    const vec3 baseColor = (gamma > 1.0) ? pow(max(albedoStored, vec3(0.0)), vec3(gamma)) : albedoStored;

    // Smooth normal (CapturedNormalOutTri: triangle-side flip)
    const vec3 dp1 = dFdx(v_worldPos);
    const vec3 dp2 = dFdy(v_worldPos);
    const vec3 faceN = cross(dp1, dp2);

    float lenN2 = dot(v_smoothNormal, v_smoothNormal);
    vec3 smoothN = lenN2 >= 1.0e-6 ? (v_smoothNormal * inversesqrt(lenN2)) : normalize(faceN * (dot(faceN, v_worldPos) > 0.0 ? -1.0 : 1.0));
    if (lenN2 >= 1.0e-6) {
        smoothN *= triangleFlip(smoothN, v_worldPos, faceN);
    }

    // Normal-mapped shading normal (CapturedDerivFrame using screen derivatives, matching HLSL Schuler frame)
    vec3 tsN = normSample.xyz * 2.0 - 1.0;
    const vec2 duv1 = dFdx(v_uv);
    const vec2 duv2 = dFdy(v_uv);
    const vec3 dp2perp = cross(dp2, smoothN);
    const vec3 dp1perp = cross(smoothN, dp1);
    const vec3 t = dp2perp * duv1.x + dp1perp * duv2.x;
    const vec3 b = dp2perp * duv1.y + dp1perp * duv2.y;
    const float invmax = inversesqrt(max(max(dot(t, t), dot(b, b)), 1.0e-30));
    vec3 shadeN = normalize((t * tsN.x + b * tsN.y) * (-invmax) + smoothN * tsN.z);

    // Ambient lighting (flat ambient + SH skylight in exteriors)
    vec3 lighting = f.ambientColor.rgb * f.misc2.x * baseColor;
    if (isExterior && f.sunDir.w > 0.0) {
        vec3 sky = skyAmbientRadiance(smoothN);
        if (gamma > 1.0) sky = pow(max(sky, vec3(0.0)), vec3(gamma));
        lighting += sky * f.sunDir.w * baseColor;
    }

    // Emissive contribution
    const vec3 emitCol = vec3(inst.matParams.z, inst.matParams.w, inst.matParams2.x);
    if (any(greaterThan(emitCol, vec3(0.0)))) {
        vec3 emitLin = (gamma > 1.0) ? pow(max(emitCol, vec3(0.0)), vec3(gamma)) : emitCol;
        lighting += baseColor * emitLin;
    }

    // Fog in stored curve + LinearSceneOut decode
    vec3 shaded = (gamma > 1.0) ? pow(max(lighting, vec3(0.0)), vec3(invGamma)) : lighting;
    float fogKeep = 1.0;
    if (f.fogColor.w > 0.5) {
        const float dist = length(v_worldPos);
        const float rawFog = clamp((dist - f.fogParams.x) * f.fogParams.y, 0.0, 1.0);
        const float fogAmt = pow(rawFog, max(f.fogParams.z, 1.0e-4));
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

    // Roughness & GBufferV2 packing
    float gloss = normSample.a;
    float rough = clamp(max(0.043, 1.0 - gloss) * f.misc2.y, 0.02, 1.0);
    const float deferredSheen = f.misc.w;
    bool outSpecBit = hasSpec;
    if (!hasSpec && deferredSheen > 0.0) {
        outSpecBit = true;
        rough = deferredSheen;
    }
    const float gbv2Rough = noHighlight ? (-2.0 - rough) : rough;

    const float matClass = float((flags >> 8u) & 0xFu);
    const float specBit  = outSpecBit ? 16.0 : 0.0;
    const float metal    = clamp(inst.matParams.y, 0.0, 1.0);
    const vec2 shadeOct  = encodeNormal(shadeN);
    const vec2 smoothOct = encodeNormal(smoothN);

    o_color    = vec4(outColor, 1.0);
    o_albedo   = vec4(baseColor, (hasSun ? 1.0 : 3.0) + fogKeep);
    o_material = vec4(matClass + specBit + 0.49 * metal, shadeOct.x, gbv2Rough, shadeOct.y);
    o_normal   = vec4(smoothOct.x, smoothOct.y, min(length(v_worldPos), 65000.0), 1.0);
}
