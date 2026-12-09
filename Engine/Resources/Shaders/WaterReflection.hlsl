// =============================================================================
// KiteEngine - Water Reflection Pass (M48-B1.2)
// Evaluates Planar reflection (if active) + Water Hi-Z/Screen-Space Raymarch +
// M46 SkyViewLUT horizon fallback into half-res RGBA16_FLOAT WaterReflectionTex.
// Dual-compiled HLSL 2021 (DXIL SM 6.0 & Vulkan 1.3 SPIR-V). Root signature <= 64 DWORDs.
// =============================================================================

#include "KiteDepthCommon.hlsli"
#include "AtmosphereCommon.hlsli"

cbuffer WaterReflectionConstants : register(b0, space0) {
    column_major float4x4 u_ViewProj;
    column_major float4x4 u_InvViewProj;
    column_major float4x4 u_PlanarViewProj;
    column_major float4x4 u_Proj;
    float4 u_CameraPosAndWaterY;   // xyz = camera world pos (cam-rel origin), w = dominant water plane Y (rel)
    float4 u_OutputSizeAndScale;   // x = outW, y = outH, z = 1/outW, w = 1/outH
    float4 u_SunDirAndIntensity;   // xyz = toward sun dir, w = intensity
    float4 u_SunColorAndDistort;   // rgb = sunColor * intensity, w = planar wave distortion
    float4 u_AtmoParams;           // x = camAltKm, y = groundR, z = topR, w = skyIntensity
    uint4  u_ReflFlags;            // x = HasPlanar, y = HasBackdrop, z = HasAtmoLUT, w = FrameIndex
};

Texture2D<float4> u_OpaqueColor    : register(t0, space1);
Texture2D<float>  u_OpaqueDepth    : register(t1, space1);
Texture2D<float4> u_PlanarColor    : register(t2, space1);
Texture2D<float4> u_SkyViewLUT     : register(t3, space1);
Texture2D<float4> u_Transmittance  : register(t4, space1);
SamplerState      u_LinearClamp    : register(s0, space1);

#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> u_WaterReflectionOut : register(u0, space2);

float3 ReconstructWorldPos(float2 uv, float rawDepth) {
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 wp = mul(u_InvViewProj, float4(ndc, rawDepth, 1.0));
    return wp.xyz / (abs(wp.w) > 1e-6 ? wp.w : 1.0);
}

float3 SampleFallbackSky(float3 dir) {
    float3 rDir = normalize(float3(dir.x, max(dir.y, 0.005), dir.z));
    if (u_ReflFlags.z != 0u) {
        float groundR = max(u_AtmoParams.y, 100.0);
        float topR = max(u_AtmoParams.z, groundR + 5.0);
        float r = groundR + max(u_AtmoParams.x, 0.0);
        uint sw = 192u, sh = 108u;
        u_SkyViewLUT.GetDimensions(sw, sh);
        float lat = 0.0, hLat = 0.0;
        float2 skyUV = AtmoSkyViewDirToUVDims(rDir, r, groundR, float2(max(sw, 2u), max(sh, 2u)), lat, hLat);
        float3 sky = max(u_SkyViewLUT.SampleLevel(u_LinearClamp, skyUV, 0.0).rgb, 0.0);
        float cosTheta = dot(rDir, normalize(u_SunDirAndIntensity.xyz));
        if (cosTheta > 0.99) {
            float2 transUV = AtmoTransmittanceTexelUV(r, u_SunDirAndIntensity.y, groundR, topR);
            float3 sunT = max(u_Transmittance.SampleLevel(u_LinearClamp, transUV, 0.0).rgb, 0.0);
            sky += u_SunColorAndDistort.rgb * sunT * pow(saturate(cosTheta), 512.0) * 10.0;
        }
        return max(sky * max(u_AtmoParams.w, 1.0), 0.0);
    }
    float t = pow(saturate(1.0 - rDir.y), 3.0);
    return lerp(float3(0.14, 0.34, 0.68), float3(0.56, 0.72, 0.88), t) * max(u_AtmoParams.w, 0.75);
}

[numthreads(8, 8, 1)]
void CSWaterReflect(uint3 tid : SV_DispatchThreadID) {
    uint outW = uint(u_OutputSizeAndScale.x);
    uint outH = uint(u_OutputSizeAndScale.y);
    if (tid.x >= outW || tid.y >= outH) {
        return;
    }

    float2 uv = (float2(tid.xy) + 0.5) * u_OutputSizeAndScale.zw;
    // Ray through the camera frustum intersecting dominant horizontal water plane y = u_CameraPosAndWaterY.w
    float3 nearPos = ReconstructWorldPos(uv, KiteNearDepth);
    float3 farPos  = ReconstructWorldPos(uv, 0.005);
    float3 camPos  = u_CameraPosAndWaterY.xyz;
    float3 viewRay = normalize(farPos - nearPos);

    float hitT = 150.0;
    if (abs(viewRay.y) > 1e-4) {
        float planeT = (u_CameraPosAndWaterY.w - camPos.y) / viewRay.y;
        if (planeT > 0.05) {
            hitT = min(planeT, 4000.0);
        }
    }
    float3 waterWorldPos = camPos + viewRay * hitT;
    float3 reflDir = normalize(float3(viewRay.x, abs(viewRay.y), viewRay.z));

    float3 accumColor = SampleFallbackSky(reflDir);
    float confidence = 0.0;

    // Tier A: Planar Reflection Capture sampling (flipped mirrored projection)
    if (u_ReflFlags.x != 0u) {
        float4 pClip = mul(u_PlanarViewProj, float4(waterWorldPos, 1.0));
        if (pClip.w > 1e-4) {
            float2 pNdc = pClip.xy / pClip.w;
            float2 pUV = float2(pNdc.x * 0.5 + 0.5, 0.5 - pNdc.y * 0.5);
            if (all(pUV >= 0.005) && all(pUV <= 0.995)) {
                float2 edge = smoothstep(0.0, 0.06, min(pUV, 1.0 - pUV));
                float w = edge.x * edge.y;
                float3 planarSample = u_PlanarColor.SampleLevel(u_LinearClamp, pUV, 0.0).rgb;
                accumColor = lerp(accumColor, planarSample, w);
                confidence = max(confidence, w);
            }
        }
    }

    // Tier B: Water Screen-Space Raymarch against OpaqueDepth/OpaqueColor for local shoreline/hulls
    if (u_ReflFlags.y != 0u && confidence < 0.92) {
        float waterLinearZ = KiteLinearizeSceneDepth(
            clamp((mul(u_ViewProj, float4(waterWorldPos, 1.0)).z /
                   max(mul(u_ViewProj, float4(waterWorldPos, 1.0)).w, 1e-4)), 0.0, 1.0),
            u_Proj);
        float maxRayDist = clamp(waterLinearZ * 0.65, 12.0, 120.0);
        const uint kSteps = 16u;
        float stepLen = maxRayDist / float(kSteps);

        float prevT = stepLen;
        for (uint s = 1u; s <= kSteps; ++s) {
            float curT = float(s) * stepLen;
            float3 probeWS = waterWorldPos + reflDir * curT;
            float4 clipP = mul(u_ViewProj, float4(probeWS, 1.0));
            if (clipP.w <= 1e-4) break;
            float3 ndc = clipP.xyz / clipP.w;
            float2 rayUV = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
            if (any(rayUV < 0.002) || any(rayUV > 0.998)) break;

            float rawBgDepth = u_OpaqueDepth.SampleLevel(u_LinearClamp, rayUV, 0.0);
            if (KiteIsValidSceneDepth(rawBgDepth)) {
                float bgZ = KiteLinearizeSceneDepth(rawBgDepth, u_Proj);
                float rayZ = KiteLinearizeSceneDepth(ndc.z, u_Proj);
                if (rayZ > bgZ && (rayZ - bgZ) < stepLen * 2.5) {
                    // 4 binary refinement iterations
                    float lo = prevT, hi = curT;
                    float2 bestUV = rayUV;
                    [unroll]
                    for (uint b = 0u; b < 4u; ++b) {
                        float mid = 0.5 * (lo + hi);
                        float3 mp = waterWorldPos + reflDir * mid;
                        float4 mc = mul(u_ViewProj, float4(mp, 1.0));
                        float3 mNdc = mc.xyz / max(mc.w, 1e-4);
                        float2 mUV = float2(mNdc.x * 0.5 + 0.5, 0.5 - mNdc.y * 0.5);
                        float md = u_OpaqueDepth.SampleLevel(u_LinearClamp, mUV, 0.0);
                        float mBgZ = KiteLinearizeSceneDepth(md, u_Proj);
                        float mRayZ = KiteLinearizeSceneDepth(mNdc.z, u_Proj);
                        if (KiteIsValidSceneDepth(md) && mRayZ > mBgZ) {
                            hi = mid;
                            bestUV = mUV;
                        } else {
                            lo = mid;
                        }
                    }
                    float2 ssrEdge = smoothstep(0.0, 0.08, min(bestUV, 1.0 - bestUV));
                    float ssrWeight = ssrEdge.x * ssrEdge.y * saturate(1.0 - confidence);
                    float3 ssrCol = u_OpaqueColor.SampleLevel(u_LinearClamp, bestUV, 0.0).rgb;
                    accumColor = lerp(accumColor, ssrCol, ssrWeight);
                    confidence = max(confidence, ssrWeight);
                    break;
                }
            }
            prevT = curT;
        }
    }

    u_WaterReflectionOut[tid.xy] = float4(clamp(accumColor, 0.0, 65000.0), saturate(confidence));
}
