// =============================================================================
// KiteEngine - Inline RayQuery Directional & Bounded Local Shadows (M47-C1.1)
// Compiles to D3D12 DXIL 6.6 & Vulkan 1.3 SPIR-V (SPV_KHR_ray_query).
// Outputs RGBA16F: R = soft sun vis, G = local0 vis, B = local1 vis, A = RT blend/fade.
// =============================================================================

#include "KiteDepthCommon.hlsli"
#include "RayTracingCommon.hlsli"

struct RTLocalShadowLight {
    float4 PositionAndRange;     // xyz = LWC TLAS-relative pos, w = max range (m)
    float4 DirAndSourceRadius;   // xyz = normalized spot dir, w = light emitter radius (m)
    float4 ConeAndType;          // x = cosOuter (spot), y = type (1=point, 2=spot, 3=rect), z = rectWidth, w = rectHeight
};

cbuffer RTShadowConstants : register(b0, space0) {
    float4x4 u_InvViewProj;
    float4   u_ScreenSize;              // (width, height, 1/width, 1/height)
    float4   u_SunDirAndTanRadius;      // xyz = toward sun dir, w = tan(SolarAngularRadius)
    float4   u_TLASOriginOffsetAndMax;  // xyz = tlas origin subtract offset, w = max ray distance (m)
    float4   u_CamPosAndNormalBias;     // xyz = camera LWC pos, w = surface normal bias base
    uint4    u_Params;                  // x = spp, y = frameIndex, z = sunEnabled, w = localLightCount (0..2)
    RTLocalShadowLight u_LocalLights[2];
    float4   u_Reserved[17];            // 512-byte CBV alignment
};

Texture2D<float>                       u_SceneDepth   : register(t0, space1);
Texture2D<float4>                      u_SceneNormal  : register(t1, space1);
RaytracingAccelerationStructure        g_SceneTLAS    : register(t2, space1);
StructuredBuffer<KiteRTInstanceMeta>   g_InstanceMeta : register(t3, space1);
StructuredBuffer<KiteRTVertexAttr>     g_GeoVertices  : register(t4, space1);
StructuredBuffer<uint>                 g_GeoIndices   : register(t5, space1);

#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> u_RawRTShadowOut : register(u0, space2);

float2 RTShadowR2Noise(uint2 px, uint sampleIndex) {
    uint h = (px.x * 1664525u + px.y * 1013904223u) ^ (sampleIndex * 747796405u + 2891336453u);
    h = ((h >> 16u) ^ h) * 0x45d9f3bu;
    h = ((h >> 16u) ^ h) * 0x45d9f3bu;
    h = (h >> 16u) ^ h;
    float u = float(h & 0xFFFFu) / 65536.0;
    float v = float((h >> 16u) & 0xFFFFu) / 65536.0;
    float2 r2 = float2(0.7548776662466927, 0.5698402909980532) * float(sampleIndex);
    return frac(float2(u, v) + r2);
}

void RTShadowBuildBasis(float3 n, out float3 t, out float3 b) {
    float3 up = (abs(n.z) < 0.999) ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

float3 RTShadowJitterDiskDirection(float3 baseDir, float tanHalfAngle, float2 xi) {
    if (tanHalfAngle <= 1e-6) return baseDir;
    float r = sqrt(saturate(xi.x)) * tanHalfAngle;
    float phi = 6.28318530718 * xi.y;
    float3 t, b;
    RTShadowBuildBasis(baseDir, t, b);
    return normalize(baseDir + (cos(phi) * r) * t + (sin(phi) * r) * b);
}

float3 RTShadowReconstructWorldNormal(uint2 px, uint2 size, float2 invSize, float3 tlasPos, float depth) {
    uint2 nSize;
    u_SceneNormal.GetDimensions(nSize.x, nSize.y);
    uint2 nPx = min(px, max(nSize, uint2(1u, 1u)) - 1u);
    float4 nSample = u_SceneNormal.Load(int3(nPx, 0));
    if (dot(nSample.xyz, nSample.xyz) > 0.01) {
        return normalize(nSample.xyz);
    }
    uint2 maxPx = size - 1u;
    float2 uvC = (float2(px) + 0.5) * invSize;
    float dR = u_SceneDepth.Load(int3(min(px + uint2(1u, 0u), maxPx), 0));
    float dL = u_SceneDepth.Load(int3(uint2(px.x > 0u ? px.x - 1u : 0u, px.y), 0));
    float dD = u_SceneDepth.Load(int3(min(px + uint2(0u, 1u), maxPx), 0));
    float dU = u_SceneDepth.Load(int3(uint2(px.x, px.y > 0u ? px.y - 1u : 0u), 0));
    bool useR = abs(dR - depth) < abs(dL - depth);
    bool useD = abs(dD - depth) < abs(dU - depth);
    float2 uvX = uvC + float2(useR ? invSize.x : -invSize.x, 0.0);
    float2 uvY = uvC + float2(0.0, useD ? invSize.y : -invSize.y);
    float4 hX = mul(u_InvViewProj, float4(uvX.x * 2.0 - 1.0, (1.0 - uvX.y) * 2.0 - 1.0, useR ? dR : dL, 1.0));
    float4 hY = mul(u_InvViewProj, float4(uvY.x * 2.0 - 1.0, (1.0 - uvY.y) * 2.0 - 1.0, useD ? dD : dU, 1.0));
    float3 pX = hX.xyz / max(abs(hX.w), 1e-6) - u_TLASOriginOffsetAndMax.xyz;
    float3 pY = hY.xyz / max(abs(hY.w), 1e-6) - u_TLASOriginOffsetAndMax.xyz;
    float3 dpdx = useR ? (pX - tlasPos) : (tlasPos - pX);
    float3 dpdy = useD ? (pY - tlasPos) : (tlasPos - pY);
    float3 c = cross(dpdy, dpdx);
    return (dot(c, c) > 1e-12) ? normalize(c) : float3(0.0, 1.0, 0.0);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    uint2 size = max(uint2(u_ScreenSize.xy), uint2(1u, 1u));
    if (dtid.x >= size.x || dtid.y >= size.y) return;
    uint2 px = dtid.xy;

    float depth = u_SceneDepth.Load(int3(px, 0));
    if (!KiteIsValidSceneDepth(depth)) {
        u_RawRTShadowOut[px] = float4(1.0, 1.0, 1.0, 0.0);
        return;
    }

    float2 uv = (float2(px) + 0.5) * u_ScreenSize.zw;
    float4 worldH = mul(u_InvViewProj, float4(uv.x * 2.0 - 1.0, (1.0 - uv.y) * 2.0 - 1.0, depth, 1.0));
    float3 tlasPos = worldH.xyz / max(abs(worldH.w), 1e-6) - u_TLASOriginOffsetAndMax.xyz;
    float3 camVec = tlasPos - u_CamPosAndNormalBias.xyz;
    float camDist = length(camVec);
    float maxDist = max(u_TLASOriginOffsetAndMax.w, 1.0);
    if (camDist > maxDist) {
        u_RawRTShadowOut[px] = float4(1.0, 1.0, 1.0, 0.0);
        return;
    }

    float3 N = RTShadowReconstructWorldNormal(px, size, u_ScreenSize.zw, tlasPos, depth);
    float normalBias = max(u_CamPosAndNormalBias.w, 0.01) * (1.0 + camDist * 0.025);
    float3 rayOrigin = KiteRTNormalOffsetRayOrigin(tlasPos, N, normalBias);
    float rangeConfidence = 1.0 - smoothstep(maxDist * 0.85, maxDist, camDist);

    uint spp = clamp(u_Params.x, 1u, 4u);
    uint frameIdx = u_Params.y;

    float sunVis = 1.0;
    if (u_Params.z > 0u) {
        float3 sunDir = KiteRTSafeNormalize(u_SunDirAndTanRadius.xyz, float3(0.0, 1.0, 0.0));
        if (dot(N, sunDir) <= 0.0) {
            sunVis = 0.0;
        } else {
            float tanRadius = clamp(u_SunDirAndTanRadius.w, 0.0, 0.15);
            float accum = 0.0;
            for (uint s = 0u; s < spp; ++s) {
                float2 xi = RTShadowR2Noise(px, frameIdx * spp + s);
                float3 sampleDir = RTShadowJitterDiskDirection(sunDir, tanRadius, xi);
                if (dot(N, sampleDir) > 0.0) {
                    bool unoccluded = KiteTraceVisibilityRay(
                        g_SceneTLAS, g_InstanceMeta, g_GeoVertices, g_GeoIndices,
                        rayOrigin, sampleDir, 0.005, maxDist, KITE_RT_MASK_SHADOW, 0.0);
                    accum += unoccluded ? 1.0 : 0.0;
                }
            }
            sunVis = accum / float(spp);
        }
    }

    float localVis[2] = { 1.0, 1.0 };
    uint localCount = min(u_Params.w, 2u);
    for (uint li = 0u; li < 2u; ++li) {
        if (li >= localCount) break;
        RTLocalShadowLight Lgt = u_LocalLights[li];
        float range = Lgt.PositionAndRange.w;
        float3 toL = Lgt.PositionAndRange.xyz - tlasPos;
        float dist = length(toL);
        if (range <= 0.0 || dist >= range || dist <= 1e-4) continue;
        float3 baseDir = toL / dist;
        if (dot(N, baseDir) <= 0.0) {
            localVis[li] = 0.0;
            continue;
        }
        if (Lgt.ConeAndType.y > 1.5 && Lgt.ConeAndType.y < 2.5) {
            // Spot cone guard
            if (dot(-baseDir, KiteRTSafeNormalize(Lgt.DirAndSourceRadius.xyz, float3(0, -1, 0))) <= Lgt.ConeAndType.x) {
                continue;
            }
        }
        float tanLocal = clamp(Lgt.DirAndSourceRadius.w / max(dist, 0.05), 0.0, 0.25);
        float accumL = 0.0;
        for (uint s = 0u; s < spp; ++s) {
            float2 xi = RTShadowR2Noise(px, (frameIdx + 7u * (li + 1u)) * spp + s);
            float3 sDir = RTShadowJitterDiskDirection(baseDir, tanLocal, xi);
            bool unoccluded = KiteTraceVisibilityRay(
                g_SceneTLAS, g_InstanceMeta, g_GeoVertices, g_GeoIndices,
                rayOrigin, sDir, 0.005, max(dist - 0.02, 0.01), KITE_RT_MASK_SHADOW, 0.0);
            accumL += unoccluded ? 1.0 : 0.0;
        }
        localVis[li] = accumL / float(spp);
    }

    u_RawRTShadowOut[px] = float4(sunVis, localVis[0], localVis[1], rangeConfidence);
}
