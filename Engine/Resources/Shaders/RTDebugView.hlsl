// =============================================================================
// KiteEngine - Viewport Hardware Ray Tracing Debug Visualizer (M47-D1.1)
// Compiles cleanly under SM 6.0 (ScreenBuffers / Fallback) and SM 6.6 (RayQuery).
// Modes:
//   1 = ASBounds    (TLAS InstanceID / EntityID hash + barycentric wireframe + RTPR tint)
//   2 = RayHitDist  (Primary RayQuery hit distance heatmap + contour rings)
//   3 = ShadowMask  (RT Shadow Mask channels: R=Sun, G=Local0, B=Local1)
//   4 = Reflections (RT Reflection HDR buffer + confidence/active border)
//   5 = DDGI        (RT-DDGI Multi-bounce Volume Irradiance on primary surfaces)
// =============================================================================

#include "KiteDepthCommon.hlsli"

#ifndef KITE_RT_DEBUG_RAYQUERY
#define KITE_RT_DEBUG_RAYQUERY 0
#endif

#if KITE_RT_DEBUG_RAYQUERY
#define KITE_DDGI_CBUFFER_REGISTER b1
#include "RayTracingCommon.hlsli"
#include "DDGICommon.hlsli"
#endif

cbuffer RTDebugConstants : register(b0, space0) {
    float4x4 u_InvViewProj;
    float4   u_ScreenSize;           // (width, height, 1/width, 1/height)
    float4   u_CamPosAndMode;        // xyz = camera TLAS-relative pos, w = mode (1..5)
    float4   u_TLASOriginAndMaxDist; // xyz = LWC TLAS origin offset, w = maxRayDist (m)
    uint4    u_ActiveFlags;          // x = tlasValid, y = shadowMaskValid, z = reflValid, w = ddgiValid
};

Texture2D<float>  u_SceneDepth     : register(t0, space1);
Texture2D<float4> u_RTShadowMask   : register(t1, space1);
Texture2D<float4> u_RTReflection   : register(t2, space1);
Texture2D<float4> u_DDGIIrradiance : register(t3, space1);
Texture2D<float4> u_DDGIDistance   : register(t4, space1);
Texture2D<float4> u_HDRSceneInput  : register(t5, space1);
SamplerState      u_LinearClampSampler : register(s0, space1);

#if KITE_RT_DEBUG_RAYQUERY
RaytracingAccelerationStructure      g_SceneTLAS    : register(t6, space1);
StructuredBuffer<KiteRTInstanceMeta> g_InstanceMeta : register(t7, space1);
#endif

#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> u_DebugOut : register(u0, space2);

float3 RTDebugReconstructTLASPos(float2 uv, float rawDepth) {
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 clip = float4(ndc, rawDepth, 1.0);
    float4 worldH = mul(u_InvViewProj, clip);
    return worldH.xyz / max(abs(worldH.w), 1e-6);
}

float3 RTDebugHashColor(uint id) {
    uint h = id * 747796405u + 2891336453u;
    h = ((h >> 16u) ^ h) * 0x45d9f3bu;
    h = ((h >> 16u) ^ h) * 0x45d9f3bu;
    h = (h >> 16u) ^ h;
    float r = 0.25 + 0.70 * (float((h) & 255u) / 255.0);
    float g = 0.25 + 0.70 * (float((h >> 8u) & 255u) / 255.0);
    float b = 0.25 + 0.70 * (float((h >> 16u) & 255u) / 255.0);
    return float3(r, g, b);
}

float3 RTDebugHeatRamp(float t) {
    float x = saturate(t);
    float3 c0 = float3(0.05, 0.25, 0.75);
    float3 c1 = float3(0.05, 0.80, 0.65);
    float3 c2 = float3(0.95, 0.85, 0.15);
    float3 c3 = float3(0.95, 0.18, 0.12);
    if (x < 0.33) return lerp(c0, c1, x / 0.33);
    if (x < 0.66) return lerp(c1, c2, (x - 0.33) / 0.33);
    return lerp(c2, c3, (x - 0.66) / 0.34);
}

float3 RTDebugChecker(uint2 px, float3 a, float3 b) {
    uint cell = ((px.x >> 4u) ^ (px.y >> 4u)) & 1u;
    return cell != 0u ? a : b;
}

float3 RTDebugEvaluateScreenMode(uint2 px, float2 uv, uint mode) {
    float rawDepth = u_SceneDepth.Load(int3(px, 0));
    float3 baseHdr = u_HDRSceneInput.Load(int3(px, 0)).rgb;

    if (mode == 3u) { // ShadowMask
        if (u_ActiveFlags.y == 0u) {
            return lerp(baseHdr * 0.25, RTDebugChecker(px, float3(0.35, 0.08, 0.08), float3(0.14, 0.04, 0.04)), 0.65);
        }
        if (KiteIsSkyDepth(rawDepth)) {
            return float3(0.04, 0.06, 0.10);
        }
        float4 mask = u_RTShadowMask.SampleLevel(u_LinearClampSampler, uv, 0.0);
        // Visualize sun visibility (white/amber) + local lights (cyan/green)
        float3 col = float3(mask.r, mask.r * 0.96, mask.r * 0.90);
        col += float3(0.0, mask.g * 0.25, mask.g * 0.35) * (1.0 - mask.r * 0.4);
        col += float3(mask.b * 0.20, mask.b * 0.30, 0.0) * (1.0 - mask.r * 0.4);
        return col;
    }

    if (mode == 4u) { // Reflections
        if (u_ActiveFlags.z == 0u) {
            return lerp(baseHdr * 0.25, RTDebugChecker(px, float3(0.08, 0.24, 0.38), float3(0.04, 0.12, 0.20)), 0.65);
        }
        if (KiteIsSkyDepth(rawDepth)) {
            return baseHdr * 0.20;
        }
        float4 refl = u_RTReflection.SampleLevel(u_LinearClampSampler, uv, 0.0);
        return max(refl.rgb, 0.0.xxx);
    }

    // Modes 1, 2, 5 fallback when TLAS / RayQuery is inactive
    if (mode == 5u && u_ActiveFlags.w == 0u) {
        return lerp(baseHdr * 0.25, RTDebugChecker(px, float3(0.32, 0.22, 0.06), float3(0.16, 0.11, 0.03)), 0.65);
    }
    return lerp(baseHdr * 0.25, RTDebugChecker(px, float3(0.28, 0.08, 0.28), float3(0.12, 0.04, 0.12)), 0.65);
}

#if KITE_RT_DEBUG_RAYQUERY

float3 RTDebugEstimateWorldNormal(uint2 px, uint2 dims, float2 uv, float rawDepth, float3 centerTLAS) {
    uint2 pxR = uint2(min(px.x + 1u, dims.x - 1u), px.y);
    uint2 pxD = uint2(px.x, min(px.y + 1u, dims.y - 1u));
    float dR = u_SceneDepth.Load(int3(pxR, 0));
    float dD = u_SceneDepth.Load(int3(pxD, 0));
    float3 pR = KiteIsSkyDepth(dR) ? centerTLAS : RTDebugReconstructTLASPos((float2(pxR) + 0.5) * u_ScreenSize.zw, dR);
    float3 pD = KiteIsSkyDepth(dD) ? centerTLAS : RTDebugReconstructTLASPos((float2(pxD) + 0.5) * u_ScreenSize.zw, dD);
    float3 tangentX = pR - centerTLAS;
    float3 tangentY = centerTLAS - pD;
    float3 n = cross(tangentY, tangentX);
    float len2 = dot(n, n);
    if (len2 <= 1e-12) return float3(0.0, 1.0, 0.0);
    n /= sqrt(len2);
    float3 toCam = normalize(u_CamPosAndMode.xyz - centerTLAS);
    return (dot(n, toCam) < 0.0) ? -n : n;
}

[numthreads(8, 8, 1)]
void CSDebugRayQuery(uint3 dtid : SV_DispatchThreadID) {
    uint2 dims = uint2(u_ScreenSize.xy + 0.5);
    if (dtid.x >= dims.x || dtid.y >= dims.y) return;

    float2 uv = (float2(dtid.xy) + 0.5) * u_ScreenSize.zw;
    uint mode = uint(u_CamPosAndMode.w + 0.5);

    if (mode == 3u || mode == 4u || u_ActiveFlags.x == 0u) {
        u_DebugOut[dtid.xy] = float4(RTDebugEvaluateScreenMode(dtid.xy, uv, mode), 1.0);
        return;
    }

    float rawDepth = u_SceneDepth.Load(int3(dtid.xy, 0));
    float3 rayOrigin = u_CamPosAndMode.xyz;
    float3 farTLAS = RTDebugReconstructTLASPos(uv, 0.0005);
    float3 rayDir = normalize(farTLAS - rayOrigin);
    float maxDist = max(u_TLASOriginAndMaxDist.w, 1.0);

    RayDesc ray;
    ray.Origin = rayOrigin;
    ray.Direction = rayDir;
    ray.TMin = 0.01;
    ray.TMax = maxDist;

    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(g_SceneTLAS, RAY_FLAG_NONE, 0x08u, ray);
    while (q.Proceed()) {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            q.CommitNonOpaqueTriangleHit();
        }
    }

    float3 outColor = float3(0.03, 0.04, 0.08);
    if (mode == 1u) { // ASBounds + Triangle topology + RTPR proxy highlight
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            uint instID = q.CommittedInstanceID();
            KiteRTInstanceMeta meta = g_InstanceMeta[instID];
            float3 entityCol = RTDebugHashColor(meta.EntityID ^ (instID * 31u));
            bool usedProxy = (meta.InstanceFlags & 16u) != 0u;
            if (usedProxy) {
                entityCol = lerp(entityCol, float3(1.0, 0.62, 0.12), 0.35);
            }
            float2 b = q.CommittedTriangleBarycentrics();
            float edge = min(min(b.x, b.y), 1.0 - b.x - b.y);
            float wire = 1.0 - smoothstep(0.015, 0.06, edge);
            outColor = lerp(entityCol * 0.65, float3(0.98, 0.98, 1.0), wire * 0.85);
        } else {
            outColor = RTDebugChecker(dtid.xy, float3(0.05, 0.07, 0.12), float3(0.03, 0.04, 0.08));
        }
    } else if (mode == 2u) { // RayHitDist
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            float t = q.CommittedRayT();
            float normT = saturate(t / max(min(maxDist, 60.0), 1.0));
            float3 ramp = RTDebugHeatRamp(normT);
            float ring = smoothstep(0.05, 0.0, abs(frac(t * 0.5) - 0.5));
            outColor = lerp(ramp, float3(1.0, 1.0, 1.0), ring * 0.35);
        }
    } else if (mode == 5u) { // RT-DDGI Volume Irradiance
        if (u_ActiveFlags.w == 0u) {
            outColor = RTDebugEvaluateScreenMode(dtid.xy, uv, mode);
        } else if (!KiteIsSkyDepth(rawDepth)) {
            float3 posTLAS = RTDebugReconstructTLASPos(uv, rawDepth);
            float3 posWorld = posTLAS + u_TLASOriginAndMaxDist.xyz;
            float3 N = RTDebugEstimateWorldNormal(dtid.xy, dims, uv, rawDepth, posTLAS);
            float4 irrad = DDGISampleVolumeIrradiance(
                u_DDGIIrradiance, u_DDGIDistance, u_LinearClampSampler,
                posWorld, N, -rayDir);
            float normScale = max(u_DDGIParams.x, 1e-4);
            outColor = max(irrad.rgb / normScale, 0.0.xxx) * max(irrad.a, 0.05);
        }
    }

    u_DebugOut[dtid.xy] = float4(outColor, 1.0);
}

#else

[numthreads(8, 8, 1)]
void CSDebugScreenBuffers(uint3 dtid : SV_DispatchThreadID) {
    uint2 dims = uint2(u_ScreenSize.xy + 0.5);
    if (dtid.x >= dims.x || dtid.y >= dims.y) return;
    float2 uv = (float2(dtid.xy) + 0.5) * u_ScreenSize.zw;
    uint mode = uint(u_CamPosAndMode.w + 0.5);
    u_DebugOut[dtid.xy] = float4(RTDebugEvaluateScreenMode(dtid.xy, uv, mode), 1.0);
}

#endif
