// =============================================================================
// KiteEngine - Hardware RayQuery Water Specular Reflection Trace (M48-B1.2)
// Compiles under SM 6.6 DXIL (D3D12) and Vulkan 1.3 SPIR-V (SPV_KHR_ray_query).
// Root signature strictly <= 64 DWORDs.
// =============================================================================

#include "KiteDepthCommon.hlsli"
#include "RayTracingCommon.hlsli"

cbuffer WaterRTConstants : register(b0, space0) {
    column_major float4x4 u_ViewProj;
    column_major float4x4 u_InvViewProj;
    float4 u_CameraPosAndWaterY;     // xyz = camera pos (cam-rel), w = dominant water elevation (cam-rel)
    float4 u_TLASOriginAndMaxDist;   // xyz = TLAS subtract offset, w = maxRayDistance
    float4 u_OutputSizeAndInv;       // xy = out size, zw = 1 / out size
    float4 u_SunDirAndRadius;        // xyz = toward sun dir, w = solarAngularRadius
    float4 u_SunColorAndDayFactor;   // rgb = sunColor * intensity, w = dayFactor
    float4 u_AtmoParams;             // x = camAltKm, y = groundRadiusKm, z = topRadiusKm, w = skyIntensity
    uint4  u_TraceFlags;             // x = frameIdx, y = hasAtmoLUT, z = hasTLAS, w = reserved
};

Texture2D<float4>                     u_OpaqueColor     : register(t0, space1);
Texture2D<float>                      u_OpaqueDepth     : register(t1, space1);
Texture2D<float4>                     u_SkyViewLUT      : register(t2, space1);
Texture2D<float4>                     u_Transmittance   : register(t3, space1);
TextureCube<float4>                   u_FallbackEnvCube : register(t4, space1);
RaytracingAccelerationStructure       g_SceneTLAS       : register(t5, space1);
StructuredBuffer<KiteRTInstanceMeta>  g_InstanceMeta    : register(t6, space1);
StructuredBuffer<KiteRTVertexAttr>    g_GeoVertices     : register(t7, space1);
StructuredBuffer<uint>                g_GeoIndices      : register(t8, space1);
SamplerState                          u_LinearClamp     : register(s0, space1);

#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> u_WaterReflectionOut : register(u0, space2);

float3 ReconstructWaterViewPoint(float2 uv, float rawDepth) {
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 wp = mul(u_InvViewProj, float4(ndc, rawDepth, 1.0));
    return wp.xyz / (abs(wp.w) > 1e-6 ? wp.w : 1.0);
}

[numthreads(8, 8, 1)]
void CSTraceWaterRT(uint3 tid : SV_DispatchThreadID) {
    uint outW = uint(u_OutputSizeAndInv.x);
    uint outH = uint(u_OutputSizeAndInv.y);
    if (tid.x >= outW || tid.y >= outH) {
        return;
    }

    float2 uv = (float2(tid.xy) + 0.5) * u_OutputSizeAndInv.zw;
    float3 nearPos = ReconstructWaterViewPoint(uv, KiteNearDepth);
    float3 farPos  = ReconstructWaterViewPoint(uv, 0.005);
    float3 camPos  = u_CameraPosAndWaterY.xyz;
    float3 viewRay = normalize(farPos - nearPos);

    float hitT = 150.0;
    if (abs(viewRay.y) > 1e-4) {
        float planeT = (u_CameraPosAndWaterY.w - camPos.y) / viewRay.y;
        if (planeT > 0.05) hitT = min(planeT, 4000.0);
    }
    float3 waterPos = camPos + viewRay * hitT;
    float3 reflDir = normalize(float3(viewRay.x, abs(viewRay.y), viewRay.z));
    float3 sunDir = KiteRTSafeNormalize(u_SunDirAndRadius.xyz, float3(0.0, 1.0, 0.0));

    float3 missSky = (u_TraceFlags.y != 0u)
        ? KiteSampleSkyMissRadiance(
              u_SkyViewLUT, u_Transmittance, u_LinearClamp,
              reflDir, sunDir, u_SunColorAndDayFactor.rgb,
              u_AtmoParams.x, u_AtmoParams.y, u_AtmoParams.z,
              u_SunColorAndDayFactor.w, u_AtmoParams.w, u_SunDirAndRadius.w)
        : u_FallbackEnvCube.SampleLevel(u_LinearClamp, reflDir, 0.0).rgb;

    if (u_TraceFlags.z == 0u) {
        u_WaterReflectionOut[tid.xy] = float4(clamp(missSky, 0.0, 65000.0), 0.0);
        return;
    }

    float3 tlasOrigin = (waterPos - u_TLASOriginAndMaxDist.xyz) + float3(0.0, 0.05, 0.0);
    KiteRTHitSurface surf = KiteTraceClosestHitSurface(
        g_SceneTLAS, g_InstanceMeta, g_GeoVertices, g_GeoIndices,
        tlasOrigin, reflDir, 0.05, max(u_TLASOriginAndMaxDist.w, 10.0),
        KITE_RT_MASK_REFLECTION, 1.0, true);

    if (!surf.Hit) {
        u_WaterReflectionOut[tid.xy] = float4(clamp(missSky, 0.0, 65000.0), 0.0);
        return;
    }

    float ndotl = saturate(dot(surf.WorldNormal, sunDir));
    float shadowVis = 1.0;
    if (ndotl > 0.0) {
        shadowVis = KiteTraceVisibilityRay(
            g_SceneTLAS, g_InstanceMeta, g_GeoVertices, g_GeoIndices,
            surf.WorldPos + surf.WorldNormal * 0.04, sunDir,
            0.05, max(u_TLASOriginAndMaxDist.w, 10.0), KITE_RT_MASK_SHADOW, 1.0) ? 1.0 : 0.15;
    }
    float3 albedo = surf.Albedo.rgb * (1.0 - 0.5 * surf.Metallic);
    float3 direct = albedo * (u_SunColorAndDayFactor.rgb * (ndotl * shadowVis * 0.31830989));
    float3 ambient = albedo * (missSky * 0.25 * surf.AO);
    float3 lit = direct + ambient + surf.Emissive;

    float fadeOut = 1.0 - smoothstep(u_TLASOriginAndMaxDist.w * 0.75, u_TLASOriginAndMaxDist.w, surf.HitT);
    float3 finalCol = lerp(missSky, lit, fadeOut);
    u_WaterReflectionOut[tid.xy] = float4(clamp(finalCol, 0.0, 65000.0), fadeOut);
}
