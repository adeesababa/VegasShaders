// exterior autowater surface shader without refraction (WATER002: reflection + depth, no refraction)

uniform float4 EyePos : register(c1);
uniform float4 ShallowColor : register(c2);
uniform float4 DeepColor : register(c3);
uniform float4 ReflectionColor : register(c4);
uniform float4 FresnelRI : register(c5); //x: reflectamount, y:fresnel, w: opacity, z:speed
uniform float4 VarAmounts : register(c8); // x: water glossiness y: reflectivity z: refrac, w: lod
uniform float4 FogParam : register(c9);
uniform float4 FogColor : register(c10);
uniform float2 DepthFalloff : register(c11); // start / end depth fog
uniform float4 SunDir : register(c12);
uniform float4 SunColor : register(c13);
uniform float4 TESR_WaveParams : register(c14); // x: choppiness, y:wave width, z: wave speed, w: reflectivity?
uniform float4 TESR_WaterVolume : register(c15); // x: caustic strength, y:shoreFactor, w: turbidity, z: caustic strength S ?
uniform float4 TESR_WaterSettings : register(c16); // x: caustic strength, y:depthDarkness, w: refraction, z: caustic strength S ?
uniform float4 TESR_GameTime : register(c17);
uniform float4 TESR_HorizonColor : register(c18);
uniform float4 TESR_SunDirection : register(c19);
uniform float4 TESR_ReciprocalResolution : register(c20);
uniform float4 TESR_WetnessData : register(c21);
uniform float4 TESR_WaterShorelineParams : register(c22);
uniform float4 TESR_WaterLODColor : register(c23);
uniform float4 TESR_DebugVar : register(c24);
uniform float4 TESR_SunAmount : register(c25);
uniform float4 TESR_RenderScale : register(c26);
uniform float4 TESR_WaterJitter : register(c27); // UNOFFICIAL waterline fix: jitter offset in UV for unjittered DepthMap sampling

uniform sampler2D ReflectionMap : register(s0);
uniform sampler2D RefractionMap : register(s1); //unused
uniform sampler2D NoiseMap : register(s2);
uniform sampler2D DisplacementMap : register(s3); //unused
uniform sampler2D DepthMap : register(s4);
uniform sampler2D TESR_samplerWater : register(s5) < string ResourceName = "Water\water_NRM.dds"; > = sampler_state { ADDRESSU = WRAP; ADDRESSV = WRAP; ADDRESSW = WRAP; MAGFILTER = ANISOTROPIC; MINFILTER = LINEAR; MIPFILTER = LINEAR; } ;
uniform sampler2D TESR_RippleSampler : register(s6) < string ResourceName = "Precipitations\ripples.dds"; > = sampler_state { ADDRESSU = WRAP; ADDRESSV = WRAP; MAGFILTER = LINEAR; MINFILTER = LINEAR; MIPFILTER = LINEAR; };

// UNOFFICIAL 2026-10-31 RT water reflections (Includes/Water.hlsl getRTWaterReflection)
#define RT_WATER
uniform float4 TESR_RTWaterData : register(c40); // x 1 = last frame's RT reflection holds the water, y 1 = no planar map this frame, z strength
uniform row_major float4x4 TESR_RTWaterReproject : register(c41); // camera-relative world now -> that frame's clip space
uniform sampler2D TESR_ReflectionsBuffer : register(s7) = sampler_state { ADDRESSU = CLAMP; ADDRESSV = CLAMP; MAGFILTER = LINEAR; MINFILTER = LINEAR; MIPFILTER = NONE; };
uniform samplerCUBE TESR_ReflectionsEnv : register(s8) = sampler_state { ADDRESSU = CLAMP; ADDRESSV = CLAMP; ADDRESSW = CLAMP; MAGFILTER = LINEAR; MINFILTER = LINEAR; MIPFILTER = LINEAR; };

#include "Includes/Helpers.hlsl"
#include "Includes/Water.hlsl"

PS_OUTPUT main(PS_INPUT pa, float2 pixel_pos : VPOS) {
    PS_OUTPUT pr;

    float4 lin_sun_color = linearize(SunColor);
    float4 lin_shallow_color = linearize(ShallowColor);
    float4 lin_deep_color = linearize(DeepColor);
    float4 lin_horizon_color = linearize(TESR_HorizonColor);

    float3 eye_vector = EyePos.xyz - pa.LTEXCOORD_0.xyz; // vector of camera position to point being shaded
    float3 eye_direction = normalize(eye_vector);         // normalized eye to world vector (for lighting)
    float flat_dist = length(eye_vector.xy);              // surface distance to eye
    float eye_range = length(eye_vector);                 // depth distance to eye

    float4 screen_pos = getScreenpos(pa);                 // point coordinates in screen space for water surface

    float lodfade = saturate(smoothstep(4096, 4096 * 2, flat_dist));
    float is_day_time = smoothstep(0, 0.5, TESR_SunAmount.x);
    float sun_luma = luma(lin_sun_color) * is_day_time;
    float exterior_refraction_modifier = TESR_WaterSettings.w;
    float exterior_depth_modifier = 1;

    float3 surface_normal = getWaveTexture(pa, flat_dist, TESR_WaveParams).xyz;
    float3 rippled_normal = getRipples(pa, TESR_RippleSampler, surface_normal, flat_dist, TESR_WetnessData.z);
    surface_normal = normalize(lerp(rippled_normal, surface_normal, lodfade));

    float lod_refraction_coeff = (saturate(flat_dist * 0.002) * (-4 + VarAmounts.w)) + 4;
    float3 unbent_depth = float3(1.0f, 1.0f, 1.0f);
    float water_depth_x = 1.0f;
    float refraction_coeff = lod_refraction_coeff;
    [branch] if (lodfade < 1.0f) {
        unbent_depth = tex2Dlod(DepthMap, float4(waterDepthUV(screen_pos, TESR_WaterJitter), 0.0f, 0.0f)).rgb;
        float depth_fog = saturate(invlerp(DepthFalloff.x, DepthFalloff.y, unbent_depth.y));
        refraction_coeff = lerp((unbent_depth.y * depth_fog) * lod_refraction_coeff, lod_refraction_coeff, lodfade);
        water_depth_x = unbent_depth.x;
    }
    float4 reflection_pos = getReflectionSamplePosition(pa, surface_normal, refraction_coeff * exterior_refraction_modifier);
    float4 refl_c = getRTWaterReflection(pa, surface_normal, eye_direction, refraction_coeff * exterior_refraction_modifier, linearize(tex2Dproj(ReflectionMap, reflection_pos)), lin_horizon_color);

    float4 pix = linearize(TESR_WaterLODColor) * sun_luma;
    float fresnel_w = 1.0f;
    [branch] if (lodfade < 1.0f) {
        float3 depth_sample = unbent_depth * exterior_depth_modifier;
        pix = lin_deep_color * sun_luma;
        pix = getLightTravel(depth_sample, lin_shallow_color, lin_deep_color, sun_luma, TESR_WaterSettings, pix);
        pix = lerp(getTurbidityFog(depth_sample, lin_shallow_color, TESR_WaterVolume, sun_luma, pix), linearize(TESR_WaterLODColor) * sun_luma, lodfade);
        fresnel_w = lerp(smoothstep(0, 0.2, depth_sample.x), 1, lodfade);
    }
    pix = lerp(pix, getFresnel(surface_normal, eye_direction, refl_c, TESR_WaveParams.w, pix), fresnel_w);
    pix = getSpecular(surface_normal, TESR_SunDirection.xyz, eye_direction, lin_sun_color.rgb, pix);
    [branch] if (lodfade < 1.0f) {
        pix = lerp(getShoreFade(pa, water_depth_x, TESR_WaterShorelineParams.x, TESR_WaterVolume.y, pix), pix, lodfade);
    }

    pix = delinearize(pix);

    // Standard fog.
    float fog_strength = pow(1 - saturate((FogParam.x - eye_range) / FogParam.y), FresnelRI.y);

    pr.color_0.rgb = fog_strength * (FogColor.rgb - pix.rgb) + pix.rgb;
    pr.color_0.a = lerp(pix.a, 1, lodfade);

    return pr;
};
