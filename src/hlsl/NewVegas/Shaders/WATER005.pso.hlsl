// placed water surface shader without a depth map (WATER005: refraction only, no reflection, no depth)

uniform float4 NotUsed0 : register(c0);
uniform float4 EyePos : register(c1);
uniform float4 ShallowColor : register(c2);
uniform float4 DeepColor : register(c3);
uniform float4 ReflectionColor : register(c4);
uniform float4 FresnelRI : register(c5);
uniform float4 BlendRadius : register(c6);
uniform float4 NotUsed7 : register(c7);
uniform float4 VarAmounts : register(c8);
uniform float4 FogParam : register(c9);
uniform float4 FogColor : register(c10);
uniform float4 SunDir : register(c12);
uniform float4 SunColor : register(c13);

uniform float4 TESR_PlacedWaveParams : register(c14); // x: choppiness, y:wave width, z: wave speed, w: reflectivity?
uniform float4 TESR_PlacedWaterVolume : register(c15); // x: caustic strength, y:shoreFactor, w: turbidity, z: caustic strength S ?
uniform float4 TESR_PlacedWaterSettings : register(c16); // x: caustic strength, y:depthDarkness, w: refraction, z: caustic strength S ?
uniform float4 TESR_GameTime : register(c17);
uniform float4 TESR_HorizonColor : register(c18);
uniform float4 TESR_SunDirection : register(c19);
uniform float4 TESR_WetnessData : register(c20);
uniform float4 TESR_PlacedWaterShorelineParams : register(c21);
uniform float4 TESR_WaterLODColor : register(c22);
uniform float4 TESR_DebugVar : register(c23);
uniform float4 TESR_SunAmount : register(c24);
uniform float4 TESR_RenderScale : register(c25); // UNOFFICIAL 2026-10-27 RenderScale: xy = the internal resolution / the screen's while the world is drawn smaller, else 1
uniform float4 TESR_ReciprocalResolution : register(c26); // UNOFFICIAL 2026-11-16: one pixel of the screen (= the refraction copy) in uv, for refractionLookup (Includes/Water.hlsl)

uniform sampler2D ReflectionMap : register(s0); //unused
uniform sampler2D RefractionMap : register(s1);
uniform sampler2D NoiseMap : register(s2);
uniform sampler2D DisplacementMap : register(s3);

uniform sampler2D TESR_samplerWater : register(s5) < string ResourceName = "Water\watercalm_NRM.dds"; > = sampler_state { ADDRESSU = WRAP; ADDRESSV = WRAP; ADDRESSW = WRAP; MAGFILTER = ANISOTROPIC; MINFILTER = ANISOTROPIC; MIPFILTER = ANISOTROPIC; } ;
uniform sampler2D TESR_RippleSampler : register(s6) < string ResourceName = "Precipitations\ripples.dds"; > = sampler_state { ADDRESSU = WRAP; ADDRESSV = WRAP; MAGFILTER = LINEAR; MINFILTER = LINEAR; MIPFILTER = LINEAR; };

#include "Includes/Helpers.hlsl"
#include "Includes/Water.hlsl"

PS_OUTPUT main(PS_INPUT pa, float2 pixel_pos : VPOS) {
    PS_OUTPUT pr;

    float4 lin_sun_color = linearize(SunColor);
    float4 lin_shallow_color = linearize(ShallowColor);
    float4 lin_deep_color = linearize(DeepColor);
    float4 lin_horizon_color = linearize(TESR_HorizonColor);

    float opacity = pa.LTEXCOORD_6.w;

    float3 eye_vector = EyePos.xyz - pa.LTEXCOORD_0.xyz; // vector of camera position to point being shaded
    float3 eye_direction = normalize(eye_vector);         // normalized eye to world vector (for lighting)
    float flat_dist = length(eye_vector.xy);              // surface distance to eye
    float eye_range = length(eye_vector);                 // depth distance to eye

    float is_day_time = smoothstep(0, 0.5, TESR_SunAmount.x);
    float sun_luma = luma(lin_sun_color) * is_day_time;
    float placed_water_refraction_modifier = TESR_PlacedWaterSettings.w;

    float3 surface_normal = getWaveTexture(pa, flat_dist, TESR_PlacedWaveParams).xyz;
    surface_normal = getRipples(pa, TESR_RippleSampler, surface_normal, flat_dist, TESR_WetnessData.z);

    const float3 unbent_depth = float3(1.0f, 1.0f, 1.0f); // no depth map: deep water everywhere
    float refraction_coeff = (saturate(flat_dist * 0.002) * (-4 + VarAmounts.w)) + 4;
    float4 reflection_pos = getReflectionSamplePosition(pa, surface_normal, refraction_coeff * placed_water_refraction_modifier);
    float4 refraction_pos = reflection_pos;
    refraction_pos.y = refraction_pos.w - reflection_pos.y;

    float4 refr_c = linearize(tex2Dproj(RefractionMap, refractionLookup(refraction_pos, TESR_RenderScale, TESR_ReciprocalResolution)));
    float4 pix = refr_c;
    pix = getLightTravel(unbent_depth, lin_shallow_color, lin_deep_color, sun_luma, TESR_PlacedWaterSettings, pix);
    pix = getTurbidityFog(unbent_depth, lin_shallow_color, TESR_PlacedWaterVolume, sun_luma, pix);
    pix = getFresnel(surface_normal, eye_direction, lin_horizon_color, TESR_PlacedWaveParams.w, pix);
    pix = getSpecular(surface_normal, TESR_SunDirection.xyz, eye_direction, lin_sun_color.rgb, pix);

    pix = delinearize(pix);

    // Standard fog.
    float fog_strength = pow(1 - saturate((FogParam.x - eye_range) / FogParam.y), FresnelRI.y);

    pr.color_0.rgb = fog_strength * (FogColor.rgb - pix.rgb) + pix.rgb;
    pr.color_0.a = opacity;
    return pr;
};
