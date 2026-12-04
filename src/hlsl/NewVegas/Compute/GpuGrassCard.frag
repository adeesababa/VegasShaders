// Bindless GBufferV2 + FoliageDeferred grass card pixel shader (1.9-gpuworld).
// Mirrors GRASS23x000TMS.pso.hlsl (FOLIAGE_DEFERRED 1, GBufferV2).
// Build: glslangValidator -V --target-env vulkan1.2 -o GpuGrassCard.frag.spv GpuGrassCard.frag
#version 450
#extension GL_GOOGLE_include_directive : enable
#extension GL_EXT_nonuniform_qualifier : require
#include "GpuGrassCardCommon.glsl"

layout(set = 0, binding = 0) uniform sampler u_samplers[4];
layout(set = 0, binding = 1) uniform texture2D u_textures[];

layout(set = 1, binding = 0, std430) readonly buffer FrameBuf { GpuGrassFrame f; };
layout(set = 1, binding = 1, std430) readonly buffer BatchBuf { GpuGrassBatch batches[]; };

layout(location = 0) in vec3 v_worldPos;
layout(location = 1) in vec3 v_lightNormal;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in vec4 v_color;
layout(location = 4) in vec4 v_amount;
layout(location = 5) in vec4 v_fogAndFade;
layout(location = 6) in float v_fogAmt;
layout(location = 7) in float v_bendDebug;
layout(location = 8) flat in uint v_batchIdx;

layout(location = 0) out vec4 o_color;
layout(location = 1) out vec4 o_albedo;
layout(location = 2) out vec4 o_material;
layout(location = 3) out vec4 o_normal;

vec3 LinColor(vec3 c, float gamma) {
    return (gamma > 1.0) ? pow(max(c, vec3(0.0)), vec3(gamma)) : c;
}
vec3 LinEncode(vec3 c, float gamma, float invGamma) {
    return (gamma > 1.0) ? pow(max(c, vec3(0.0)), vec3(invGamma)) : c;
}
float LinFalloff(float a, float gamma, float falloffExp) {
    return (gamma > 1.0) ? pow(max(a, 0.0), falloffExp) : a;
}
vec3 SkyAmbient(vec3 N, float valid, float gamma) {
    if (valid <= 0.0 || f.pbrMisc.w <= 0.0) return vec3(0.0);
    const vec3 E = f.skySH[0].rgb
                 + f.skySH[1].rgb * N.y
                 + f.skySH[2].rgb * N.z
                 + f.skySH[3].rgb * N.x
                 + f.skySH[4].rgb * (N.x * N.y)
                 + f.skySH[5].rgb * (N.y * N.z)
                 + f.skySH[6].rgb * (3.0 * N.z * N.z - 1.0)
                 + f.skySH[7].rgb * (N.x * N.z)
                 + f.skySH[8].rgb * (N.x * N.x - N.y * N.y);
    return LinColor(sqrt(max(E, vec3(0.0))), gamma) * f.pbrMisc.w * valid;
}
vec2 OctEncode(vec3 n) {
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1.0e-6);
    vec2 e = n.xy;
    if (n.z < 0.0) e = (1.0 - abs(e.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return e;
}

void main() {
    const GpuGrassBatch batch = batches[v_batchIdx];

    // Top-level screen derivatives before discard
    const vec3 dp1 = dFdx(v_worldPos);
    const vec3 dp2 = dFdy(v_worldPos);
    const vec2 duv1 = dFdx(v_uv);
    const vec2 duv2 = dFdy(v_uv);

    vec4 baseRgb = vec4(1.0);
    if (batch.texAndTufts.x != 0u) {
        baseRgb = texture(sampler2D(u_textures[nonuniformEXT(batch.texAndTufts.x)], u_samplers[0]), v_uv, f.extraParams.y);
    }

    const float alphaRef = (batch.lodBatch.w > 0.0) ? batch.lodBatch.w : 0.4;
    const float ditherV = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    if (v_fogAndFade.w < ditherV || baseRgb.a < alphaRef)
        discard;

    const float gamma = f.ambientColor.w;
    const float invGamma = f.fogParams.w;

    const vec3 grassFace = normalize(cross(dp1, dp2) + vec3(0.0, 0.0, 1.0e-7));
    const vec3 shadowNormal = grassFace * (dot(grassFace, -v_worldPos) >= 0.0 ? 1.0 : -1.0);
    const float grassDistSq = dot(v_worldPos, v_worldPos);

    vec4 normal = vec4(normalize(v_lightNormal + vec3(0.0, 0.0, 1.0e-7)), 1.0);
    float sunBase = v_amount.y;
    if (batch.texAndTufts.y != 0u && f.materialParams.x > 0.0 && grassDistSq < 62500.0) {
        const vec3 dp2perp = cross(dp2, normal.xyz);
        const vec3 dp1perp = cross(normal.xyz, dp1);
        const vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
        const vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;
        const float frame = inversesqrt(max(max(dot(T, T), dot(B, B)), 1.0e-20));
        const float mipScale = exp2(f.extraParams.y);
        vec4 m = textureGrad(sampler2D(u_textures[nonuniformEXT(batch.texAndTufts.y)], u_samplers[0]), v_uv, duv1 * mipScale, duv2 * mipScale);
        m.xyz = m.xyz * 2.0 - 1.0;
        normal = vec4(normalize(normal.xyz + (T * m.x + B * m.y) * (frame * f.materialParams.x)), m.a);
        sunBase = v_amount.z * (clamp(dot(f.sunDir.xyz, normal.xyz), 0.0, 1.0) + v_amount.w);
    }

    const float skyScale = (f.sunColor.w > 0.5) ? v_amount.x : 1.0;
    const vec3 sunCol = LinColor(v_color.rgb * f.sunColor.rgb * f.pbrMisc.y, gamma);
    const float sunLum = dot(sunCol, vec3(0.2126, 0.7152, 0.0722));
    const float sunNightScale = mix(1.0, f.brightness.y, clamp(1.0 - sunLum * 2.5, 0.0, 1.0));

    // Specular highlight
    vec3 fdSpec = vec3(0.0);
    if (f.materialParams.y > 0.0 && grassDistSq < 62500.0) {
        const vec3 fdL = normalize(f.sunDir.xyz);
        const vec3 fdH = normalize(fdL - normalize(v_worldPos));
        fdSpec = sunCol * (v_amount.z * pow(clamp(dot(normal.xyz, fdH), 0.0, 1.0), f.materialParams.z) * clamp(dot(normal.xyz, fdL), 0.0, 1.0) * f.materialParams.y * normal.w);
    }

    // Ambient + Sky + GrassLamps (deferred mode checks lightData.z < 0.5)
    const vec3 ambEncoded = mix(f.ambientColor.rgb, vec3(1.0, 0.0, 0.0), v_bendDebug);
    vec3 fdRest = (LinColor(ambEncoded * f.pbrMisc.z, gamma) * v_amount.x + SkyAmbient(shadowNormal, skyScale, gamma)) * f.brightness.y;
    if (f.lightData.x > 0.0 && f.lightData.z < 0.5) {
        const int count = int(min(f.lightData.x, 8.0));
        vec3 lamps = vec3(0.0);
        for (int i = 0; i < count; i++) {
            const vec3 toL = f.lampPos[i].xyz - v_worldPos;
            const float d2 = dot(toL, toL);
            const float rad = f.lampPos[i].w;
            const float att = clamp(1.0 - d2 / (rad * rad), 0.0, 1.0);
            if (att > 0.0) {
                const vec3 dir = toL * inversesqrt(max(d2, 1.0));
                const float wrap = clamp((dot(normal.xyz, dir) + 0.35) / 1.35, 0.0, 1.0);
                lamps += LinColor(f.lampColor[i].rgb * f.pbrMisc.y, gamma) * (LinFalloff(att, gamma, f.extraParams.x) * wrap);
            }
        }
        fdRest += lamps * f.lightData.y * v_amount.x;
    }

    const vec3 fdSun = sunCol * (sunBase * sunNightScale);
    const vec3 fdBase = LinColor(baseRgb.rgb, gamma);
    const float keepQ = floor(clamp(1.0 - v_fogAmt, 0.0, 1.0) * 127.0 + 0.5) / 127.0;

    vec3 outShaded = mix(LinEncode(fdRest * fdBase * f.brightness.x, gamma, invGamma), v_fogAndFade.rgb, 1.0 - keepQ);
    if (int(f.lightData.w + 0.5) == 1) {
        outShaded = vec3(0.20, 0.95, 0.35);
    }
    const vec3 outColor = (f.pbrMisc.x > 0.5 && gamma > 1.0) ? pow(max(outShaded, vec3(0.0)), vec3(gamma)) : outShaded;

    // Albedo & FoliageDeferred codes (matches FoliageDeferred.hlsl + DeferredPixel.hlsl)
    const vec3 fdSunBaseCol = LinColor(f.sunColor.rgb * f.pbrMisc.y, gamma);
    const vec3 fdHue = (dot(fdSunBaseCol, vec3(0.2126, 0.7152, 0.0722)) > 1.0e-8)
        ? (fdSunBaseCol / dot(fdSunBaseCol, vec3(0.2126, 0.7152, 0.0722)))
        : vec3(0.0);
    const vec3 fdTint = (max(fdSunBaseCol.r, max(fdSunBaseCol.g, fdSunBaseCol.b)) > 1.0e-5)
        ? clamp(sunCol / max(fdSunBaseCol, vec3(1.0e-6)), 0.0, 1.0)
        : vec3(1.0);
    const float grassShade = mix(v_amount.x, 1.0, clamp(f.brightness.z, 0.0, 1.0));
    const vec3 fdAlbedo = clamp(fdBase * f.brightness.x * fdTint * grassShade, 0.0, 1.0);

    const vec3 sunBasis = fdAlbedo * fdHue;
    const float bbSun = dot(sunBasis, sunBasis);
    const float sunW = (bbSun > 1.0e-12) ? max(dot(fdSun * fdBase * f.brightness.x, sunBasis), 0.0) / bbSun : 0.0;
    const float sunCode = 2.0 + LinEncode(vec3(max(sunW, 0.0)), gamma, invGamma).x;

    const float bbHi = dot(fdHue, fdHue);
    const float hiW = (bbHi > 1.0e-12) ? max(dot(fdSpec * (sunNightScale * f.brightness.x), fdHue), 0.0) / bbHi : 0.0;
    const float hiEnc = LinEncode(vec3(clamp(hiW, 0.0, 1.0)), gamma, invGamma).x;

    const float codeI = 40.0 * floor(clamp(keepQ, 0.0, 1.0) * 127.0 + 0.5) + floor(clamp(hiEnc, 0.0, 1.0) * 39.0 + 0.5);
    const float oct = floor(codeI / 1024.0 + 1.0e-4);
    const float p2 = 32.0 * exp2(oct);
    const float grassCode = p2 * (1.0 + (codeI - 1024.0 * oct) / 1024.0);

    const float grassClass = (f.brightness.w > 0.5) ? f.brightness.w : 7.0;
    vec3 grassN = v_lightNormal * inversesqrt(max(dot(v_lightNormal, v_lightNormal), 1.0e-12));
    const vec3 grassV = -v_worldPos * inversesqrt(max(grassDistSq, 1.0e-12));
    grassN += grassV * max(0.15 - dot(grassN, grassV), 0.0);
    grassN = normalize(grassN);
    const vec2 gOct = OctEncode(grassN);

    o_color    = vec4(outColor, 1.0);
    o_albedo   = vec4(fdAlbedo, 1.0);
    o_material = vec4(grassClass, grassCode, sunCode, 1.0);
    o_normal   = vec4(gOct.x, gOct.y, min(length(v_worldPos), 65000.0), 1.0);
}
