// KiteEngine Experimental DDGI Compute Kernels (M15 U7)
// Compiles to D3D12 DXIL 6.0 and Vulkan 1.3 SPIR-V.
//
// CSSeedClear:          Clears/initializes irradiance & distance moment atlases on reset.
// CSUpdateIrradiance:   Integrates 6x16x16 rasterized probe cube tiles -> 8x8 (6+1 border) octahedral irradiance.
// CSUpdateDistance:     Integrates radial hit distance Chebyshev moments -> 16x16 (14+1 border) distance moments.

#define KITE_DDGI_CBUFFER_REGISTER b0
#include "DDGICommon.hlsli"
#include "KiteDepthCommon.hlsli"

Texture2D<float4> u_CaptureColor   : register(t0, space1);
Texture2D<float>  u_CaptureDepth   : register(t1, space1);
SamplerState      u_CaptureSampler : register(s0, space1);

#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> u_IrradianceAtlas : register(u0, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> u_DistanceAtlas   : register(u1, space2);
RWStructuredBuffer<float4> u_RelocationFeedback : register(u2, space2);

static const float3 g_FaceForward[6] = {
    float3( 1.0,  0.0,  0.0),
    float3(-1.0,  0.0,  0.0),
    float3( 0.0,  1.0,  0.0),
    float3( 0.0, -1.0,  0.0),
    float3( 0.0,  0.0,  1.0),
    float3( 0.0,  0.0, -1.0)
};

// Matches ReflectionCaptureContract::GetCubeFaceBasis + glm::lookAtRH (s = cross(F, U))
static const float3 g_FaceRightRH[6] = {
    float3( 0.0,  0.0,  1.0),
    float3( 0.0,  0.0, -1.0),
    float3(-1.0,  0.0,  0.0),
    float3(-1.0,  0.0,  0.0),
    float3(-1.0,  0.0,  0.0),
    float3( 1.0,  0.0,  0.0)
};

static const float3 g_FaceUp[6] = {
    float3(0.0, 1.0,  0.0),
    float3(0.0, 1.0,  0.0),
    float3(0.0, 0.0, -1.0),
    float3(0.0, 0.0,  1.0),
    float3(0.0, 1.0,  0.0),
    float3(0.0, 1.0,  0.0)
};

// Unprojects capture scratch pixel to world ray direction and clamped radial distance
float4 UnprojectCaptureRay(uint captureSlot, uint face, uint2 localPx, uint cascadeIdx, out float outFrontFlag) {
    uint cols = max(uint(u_DDGIUpdateParams.z + 0.5), 1u);
    uint faceRes = max(uint(u_DDGIUpdateParams.w + 0.5), 1u);
    uint linearFace = captureSlot * 6u + face;
    uint2 tile = uint2(linearFace % cols, linearFace / cols);
    uint2 px = tile * faceRes + localPx;

    float2 uv = (float2(localPx) + 0.5) / float(faceRes);
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float3 unnormDir = g_FaceForward[face] + ndc.x * g_FaceRightRH[face] + ndc.y * g_FaceUp[face];
    float rayLenPerUnitZ = length(unnormDir);
    float3 rayDir = unnormDir / max(rayLenPerUnitZ, 1e-6);

    float depth = u_CaptureDepth.Load(int3(px, 0));
    float maxProbeDist = max(u_DDGICascadeOrigin[min(cascadeIdx, 2u)].w, 1.0);
    float n = max(u_DDGIClipParams.x, 1e-4);
    float f = max(u_DDGIClipParams.y, n + 1.0);

    float radialDist = maxProbeDist;
    outFrontFlag = 1.0;
    if (!KiteIsSkyDepth(depth)) {
        float viewZ = KiteLinearizeSceneDepthFromNearFar(depth, n, f, true);
        radialDist = min(viewZ * rayLenPerUnitZ, maxProbeDist);
        float alpha = u_CaptureColor.Load(int3(px, 0)).a;
        outFrontFlag = (alpha >= 0.5) ? 1.0 : 0.0;
    }

    return float4(rayDir, radialDist);
}

bool DDGIShouldClearProbe(uint globalProbeIdx, uint totalProbes, uint probesPerCascade, uint cascadeCount, int3 dims, out float outMaxDist) {
    uint c = min(globalProbeIdx / max(probesPerCascade, 1u), 2u);
    outMaxDist = max(u_DDGICascadeOrigin[c].w, 1.0);
    if (u_DDGIFlags.z > 0.5) {
        return true;
    }
    if (globalProbeIdx >= totalProbes) {
        return false;
    }
    uint cascade = globalProbeIdx / max(probesPerCascade, 1u);
    if (cascade >= cascadeCount) {
        return false;
    }
    uint resetMask = uint(u_DDGIRelocationParams.z + 0.5);
    if (((resetMask >> cascade) & 1u) != 0u || u_DDGICascadeScrollDelta[cascade].w > 0.5) {
        return true;
    }
    int3 delta = int3(round(u_DDGICascadeScrollDelta[cascade].xyz));
    if (all(delta == int3(0, 0, 0))) {
        return false;
    }
    uint localIdx = globalProbeIdx % max(probesPerCascade, 1u);
    int3 storageCoord = DDGIProbeIndexToCoord(localIdx, dims);
    int3 scrollOffset = int3(round(u_DDGICascadeScrollOffset[cascade].xyz));
    int3 localCoord = DDGIPositiveMod3(storageCoord - scrollOffset, dims);

    if (delta.x > 0 && localCoord.x >= (dims.x - delta.x)) return true;
    if (delta.x < 0 && localCoord.x < -delta.x) return true;
    if (delta.y > 0 && localCoord.y >= (dims.y - delta.y)) return true;
    if (delta.y < 0 && localCoord.y < -delta.y) return true;
    if (delta.z > 0 && localCoord.z >= (dims.z - delta.z)) return true;
    if (delta.z < 0 && localCoord.z < -delta.z) return true;
    return false;
}

[numthreads(8, 8, 1)]
void CSSeedClear(uint3 dispatchID : SV_DispatchThreadID) {
    uint irradW = uint(u_DDGIAtlasSize.x + 0.5);
    uint irradH = uint(u_DDGIAtlasSize.y + 0.5);
    uint distW = uint(u_DDGIAtlasSize.z + 0.5);
    uint distH = uint(u_DDGIAtlasSize.w + 0.5);
    uint atlasCols = max(uint(u_DDGIGridOrigin.w + 0.5), 1u);
    uint atlasRows = max(uint(u_DDGIFlags.w + 0.5), 1u);
    uint distTileHeightPx = atlasRows * DDGI_DISTANCE_TILE;
    uint probesPerCascade = max(uint(u_DDGIGridDimensions.w + 0.5), 1u);
    uint cascadeCount = clamp(uint(u_DDGIClipParams.z + 0.5), 1u, 3u);
    uint totalProbes = max(uint(u_DDGIRelocationParams.w + 0.5), probesPerCascade);
    int3 dims = max(int3(u_DDGIGridDimensions.xyz + 0.5), int3(1, 1, 1));

    if (dispatchID.x < irradW && dispatchID.y < irradH) {
        uint2 tile = dispatchID.xy / DDGI_IRRADIANCE_TILE;
        uint globalProbeIdx = tile.y * atlasCols + tile.x;
        float dummyMaxDist = 10.0;
        if (DDGIShouldClearProbe(globalProbeIdx, totalProbes, probesPerCascade, cascadeCount, dims, dummyMaxDist)) {
            u_IrradianceAtlas[dispatchID.xy] = float4(0.0, 0.0, 0.0, 0.0);
        }
    }
    if (dispatchID.x < distW && dispatchID.y < distH) {
        if (dispatchID.y < distTileHeightPx) {
            uint2 tile = dispatchID.xy / DDGI_DISTANCE_TILE;
            uint globalProbeIdx = tile.y * atlasCols + tile.x;
            float maxDist = 10.0;
            if (DDGIShouldClearProbe(globalProbeIdx, totalProbes, probesPerCascade, cascadeCount, dims, maxDist)) {
                u_DistanceAtlas[dispatchID.xy] = float4(maxDist, maxDist * maxDist, 0.0, 0.0);
            }
        } else if (dispatchID.x < atlasCols) {
            uint row = dispatchID.y - distTileHeightPx;
            uint globalProbeIdx = row * atlasCols + dispatchID.x;
            float dummyMaxDist = 10.0;
            if (DDGIShouldClearProbe(globalProbeIdx, totalProbes, probesPerCascade, cascadeCount, dims, dummyMaxDist)) {
                u_DistanceAtlas[dispatchID.xy] = float4(0.0, 0.0, 0.0, 0.0);
            }
        }
    }
}

groupshared float4 gs_FaceColor[256];
groupshared float4 gs_FaceRayDist[256];
groupshared float4 gs_IrradTile[64];

[numthreads(8, 8, 1)]
void CSUpdateIrradiance(uint3 groupID : SV_GroupID, uint3 localID : SV_GroupThreadID) {
    uint captureSlot = groupID.x;
    uint updateCount = uint(u_DDGIUpdateParams.y + 0.5);
    if (captureSlot >= updateCount) {
        return;
    }

    uint batchPacked = DDGIUnpackBatchSlot(captureSlot);
    uint probeIdx = batchPacked & 0xFFFFu;
    uint cascadeIdx = min((batchPacked >> 16u) & 0x3u, 2u);
    bool slotReset = ((batchPacked >> 18u) & 1u) != 0u;

    uint atlasCols = max(uint(u_DDGIGridOrigin.w + 0.5), 1u);
    uint2 probeTile = DDGIProbeIndexToAtlasTile(probeIdx, atlasCols);
    uint2 tileOrigin = probeTile * DDGI_IRRADIANCE_TILE;

    uint localLinear = localID.y * 8u + localID.x;
    uint faceRes = max(uint(u_DDGIUpdateParams.w + 0.5), 1u);
    uint cols = max(uint(u_DDGIUpdateParams.z + 0.5), 1u);
    float dA = (2.0 / float(faceRes)) * (2.0 / float(faceRes));

    bool isInterior = (localID.x >= 1u && localID.x <= DDGI_IRRADIANCE_INTERIOR &&
                       localID.y >= 1u && localID.y <= DDGI_IRRADIANCE_INTERIOR);
    float3 normalDir = float3(0.0, 1.0, 0.0);
    if (isInterior) {
        float2 oct = ((float2(localID.xy - 1u) + 0.5) / float(DDGI_IRRADIANCE_INTERIOR)) * 2.0 - 1.0;
        normalDir = DDGIOctDecode(oct);
    }

    float3 irradSum = float3(0.0, 0.0, 0.0);
    float cosWeightSum = 0.0;
    float frontSamples = 0.0;

    for (uint face = 0u; face < 6u; ++face) {
        uint linearFace = captureSlot * 6u + face;
        uint2 capTile = uint2(linearFace % cols, linearFace / cols);

        [unroll]
        for (uint stepIdx = 0u; stepIdx < 4u; ++stepIdx) {
            uint idx = localLinear + stepIdx * 64u;
            uint2 localPx = uint2(idx % 16u, idx / 16u);
            uint2 px = capTile * faceRes + localPx;

            float frontFlag = 1.0;
            float4 rayDist = UnprojectCaptureRay(captureSlot, face, localPx, cascadeIdx, frontFlag);
            float3 rad = max(u_CaptureColor.Load(int3(px, 0)).rgb, float3(0.0, 0.0, 0.0));
            if (any(isnan(rad)) || any(isinf(rad))) {
                rad = float3(0.0, 0.0, 0.0);
            }
            float2 uv = (float2(localPx) + 0.5) / float(faceRes);
            float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
            float r2 = 1.0 + ndc.x * ndc.x + ndc.y * ndc.y;
            float dOmega = dA / (r2 * sqrt(r2));

            gs_FaceColor[idx] = float4(rad, frontFlag);
            gs_FaceRayDist[idx] = float4(rayDist.xyz, dOmega);
        }
        GroupMemoryBarrierWithGroupSync();

        if (isInterior) {
            for (uint k = 0u; k < 256u; ++k) {
                float4 colFront = gs_FaceColor[k];
                float4 dirOmega = gs_FaceRayDist[k];
                frontSamples += colFront.a;
                float cosTheta = max(dot(dirOmega.xyz, normalDir), 0.0);
                float w = cosTheta * dirOmega.w;
                irradSum += colFront.rgb * (w * colFront.a);
                cosWeightSum += w;
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (isInterior) {
        // Normalized to match ForwardPBR pre-convolved irradiance map scale (1 / PI * integral L*cos dw)
        float3 newIrrad = (cosWeightSum > 1e-6) ? (irradSum / cosWeightSum) : float3(0.0, 0.0, 0.0);
        uint2 writeCoord = tileOrigin + localID.xy;
        float4 prev = u_IrradianceAtlas[writeCoord];
        bool valid = frontSamples / 1536.0 > 1.0 - DDGI_BACKFACE_REJECT_RATIO;
        bool resetSeed = slotReset || (u_DDGIFlags.z > 0.5) || (prev.a <= 0.001);
        float hysteresis = resetSeed ? 0.0 : clamp(u_DDGIParams.y, 0.0, 0.99);
        float3 blended = lerp(newIrrad, max(prev.rgb, float3(0.0, 0.0, 0.0)), hysteresis);
        gs_IrradTile[localLinear] = valid ? float4(blended, 1.0) : float4(0.0, 0.0, 0.0, 0.0);
    } else {
        gs_IrradTile[localLinear] = float4(0.0, 0.0, 0.0, 0.0);
    }
    GroupMemoryBarrierWithGroupSync();

    uint2 srcCoord = DDGIMirrorInteriorCoord(localID.xy, DDGI_IRRADIANCE_INTERIOR);
    u_IrradianceAtlas[tileOrigin + localID.xy] = gs_IrradTile[srcCoord.y * 8u + srcCoord.x];
}

groupshared float4 gs_DistTile[256];

[numthreads(16, 16, 1)]
void CSUpdateDistanceMoments(uint3 groupID : SV_GroupID, uint3 localID : SV_GroupThreadID) {
    uint captureSlot = groupID.x;
    uint updateCount = uint(u_DDGIUpdateParams.y + 0.5);
    if (captureSlot >= updateCount) {
        return;
    }

    uint batchPacked = DDGIUnpackBatchSlot(captureSlot);
    uint probeIdx = batchPacked & 0xFFFFu;
    uint cascadeIdx = min((batchPacked >> 16u) & 0x3u, 2u);
    bool slotReset = ((batchPacked >> 18u) & 1u) != 0u;

    uint atlasCols = max(uint(u_DDGIGridOrigin.w + 0.5), 1u);
    uint2 probeTile = DDGIProbeIndexToAtlasTile(probeIdx, atlasCols);
    uint2 tileOrigin = probeTile * DDGI_DISTANCE_TILE;

    uint localLinear = localID.y * 16u + localID.x;
    bool isInterior = (localID.x >= 1u && localID.x <= DDGI_DISTANCE_INTERIOR &&
                       localID.y >= 1u && localID.y <= DDGI_DISTANCE_INTERIOR);
    float3 texelDir = float3(0.0, 1.0, 0.0);
    if (isInterior) {
        float2 oct = ((float2(localID.xy - 1u) + 0.5) / float(DDGI_DISTANCE_INTERIOR)) * 2.0 - 1.0;
        texelDir = DDGIOctDecode(oct);
    }

    float rSum = 0.0;
    float rSqSum = 0.0;
    float weightSum = 0.0;
    float backfaceCount = 0.0;

    for (uint face = 0u; face < 6u; ++face) {
        float frontFlag = 1.0;
        float4 rayDist = UnprojectCaptureRay(captureSlot, face, localID.xy, cascadeIdx, frontFlag);
        // Reuse gs_FaceRayDist: xyz = rayDir, w = packed sign (+dist for front, -dist for backface)
        gs_FaceRayDist[localLinear] = float4(rayDist.xyz, (frontFlag >= 0.5) ? rayDist.w : -rayDist.w);
        GroupMemoryBarrierWithGroupSync();

        if (isInterior) {
            for (uint k = 0u; k < 256u; ++k) {
                float4 rd = gs_FaceRayDist[k];
                bool isBack = (rd.w < 0.0);
                if (isBack) {
                    backfaceCount += 1.0;
                }
                float cosAlpha = max(dot(rd.xyz, texelDir), 0.0);
                if (cosAlpha > 0.0) {
                    float w = pow(cosAlpha, 24.0);
                    if (w > 1e-5) {
                        float dist = abs(rd.w);
                        rSum += dist * w;
                        rSqSum += (dist * dist) * w;
                        weightSum += w;
                    }
                }
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (isInterior) {
        float maxDist = max(u_DDGICascadeOrigin[cascadeIdx].w, 1.0);
        float newMean = (weightSum > 1e-6) ? clamp(rSum / weightSum, 0.0, maxDist) : maxDist;
        float newMeanSq = (weightSum > 1e-6) ? clamp(rSqSum / weightSum, newMean * newMean, maxDist * maxDist) : (maxDist * maxDist);
        float backfaceRatio = saturate(backfaceCount / 1536.0);

        uint2 writeCoord = tileOrigin + localID.xy;
        float4 prev = u_DistanceAtlas[writeCoord];
        bool resetSeed = slotReset || (u_DDGIFlags.z > 0.5) || (prev.z <= 0.001) || prev.w >= DDGI_BACKFACE_REJECT_RATIO;
        float hysteresis = resetSeed ? 0.0 : clamp(u_DDGIParams.y, 0.0, 0.99);

        float mean = lerp(newMean, prev.x, hysteresis);
        float meanSq = lerp(newMeanSq, prev.y, hysteresis);
        // Geometric validity must reflect the current capture even when moments blend.
        gs_DistTile[localLinear] = float4(mean, meanSq, 1.0, backfaceRatio);
    } else {
        gs_DistTile[localLinear] = float4(0.0, 0.0, 0.0, 0.0);
    }
    GroupMemoryBarrierWithGroupSync();

    uint2 srcCoord = DDGIMirrorInteriorCoord(localID.xy, DDGI_DISTANCE_INTERIOR);
    u_DistanceAtlas[tileOrigin + localID.xy] = gs_DistTile[srcCoord.y * 16u + srcCoord.x];
}

// Reuses gs_FaceColor, gs_FaceRayDist, and gs_DistTile (keeping total groupshared <= 13 KB).
[numthreads(16, 16, 1)]
void CSRelocateAndClassifyProbes(uint3 groupID : SV_GroupID, uint3 localID : SV_GroupThreadID) {
    uint captureSlot = groupID.x;
    uint updateCount = uint(u_DDGIUpdateParams.y + 0.5);
    if (captureSlot >= updateCount) {
        return;
    }

    uint batchPacked = DDGIUnpackBatchSlot(captureSlot);
    uint probeIdx = batchPacked & 0xFFFFu;
    uint cascadeIdx = min((batchPacked >> 16u) & 0x3u, 2u);
    bool slotReset = ((batchPacked >> 18u) & 1u) != 0u;

    uint localLinear = localID.y * 16u + localID.x;
    float maxDist = max(u_DDGICascadeOrigin[cascadeIdx].w, 1.0);

    float threadBackCount = 0.0;
    float closestBackDist = maxDist + 1.0;
    float3 closestBackDir = float3(0.0, 1.0, 0.0);
    float closestFrontDist = maxDist + 1.0;
    float3 closestFrontDir = float3(0.0, 1.0, 0.0);
    float farthestFrontDist = 0.0;

    for (uint face = 0u; face < 6u; ++face) {
        float frontFlag = 1.0;
        float4 rayDist = UnprojectCaptureRay(captureSlot, face, localID.xy, cascadeIdx, frontFlag);
        if (frontFlag < 0.5) {
            threadBackCount += 1.0;
            if (rayDist.w < closestBackDist) {
                closestBackDist = rayDist.w;
                closestBackDir = rayDist.xyz;
            }
        } else {
            if (rayDist.w < closestFrontDist) {
                closestFrontDist = rayDist.w;
                closestFrontDir = rayDist.xyz;
            }
            if (rayDist.w > farthestFrontDist) {
                farthestFrontDist = rayDist.w;
            }
        }
    }

    gs_FaceColor[localLinear] = float4(closestBackDir, closestBackDist);
    gs_FaceRayDist[localLinear] = float4(closestFrontDir, closestFrontDist);
    gs_DistTile[localLinear] = float4(threadBackCount, farthestFrontDist, 0.0, 0.0);
    GroupMemoryBarrierWithGroupSync();

    if (localLinear == 0u) {
        float totalBack = 0.0;
        float cBackDist = maxDist + 1.0;
        float3 cBackDir = float3(0.0, 1.0, 0.0);
        float cFrontDist = maxDist + 1.0;
        float3 cFrontDir = float3(0.0, 1.0, 0.0);
        float fFrontDist = 0.0;

        for (uint k = 0u; k < 256u; ++k) {
            float4 bInfo = gs_FaceColor[k];
            float4 fInfo = gs_FaceRayDist[k];
            float4 dInfo = gs_DistTile[k];
            totalBack += dInfo.x;
            fFrontDist = max(fFrontDist, dInfo.y);
            if (bInfo.w < cBackDist) {
                cBackDist = bInfo.w;
                cBackDir = bInfo.xyz;
            }
            if (fInfo.w < cFrontDist) {
                cFrontDist = fInfo.w;
                cFrontDir = fInfo.xyz;
            }
        }

        uint atlasCols = max(uint(u_DDGIGridOrigin.w + 0.5), 1u);
        uint atlasRows = max(uint(u_DDGIFlags.w + 0.5), 1u);
        int2 metaTexel = DDGIProbeDataTexel(probeIdx, atlasCols, atlasRows);
        bool resetAll = slotReset || (u_DDGIFlags.z > 0.5);
        float4 prevData = resetAll ? float4(0.0, 0.0, 0.0, 0.0) : u_DistanceAtlas[metaTexel];
        float3 prevOffset = prevData.xyz;
        if (any(isnan(prevOffset)) || any(isinf(prevOffset))) {
            prevOffset = float3(0.0, 0.0, 0.0);
        }

        float backfaceRatio = saturate(totalBack / 1536.0);
        float3 spacing = max(u_DDGICascadeSpacing[cascadeIdx].xyz, float3(0.05, 0.05, 0.05));
        float minSpacing = min(spacing.x, min(spacing.y, spacing.z));
        float minFrontDist = min(max(u_DDGIRelocationParams.x, 0.02), minSpacing * 0.35);
        float3 maxOffset = spacing * clamp(u_DDGIRelocationParams.y, 0.0, 0.45);
        uint featureFlags = uint(u_DDGIClipParams.w + 0.5);

        float3 newOffset = prevOffset;
        if ((featureFlags & 1u) != 0u) {
            float3 delta = float3(0.0, 0.0, 0.0);
            if (backfaceRatio > DDGI_BACKFACE_REJECT_RATIO && cBackDist < maxDist) {
                delta = cBackDir * (cBackDist + minFrontDist * 0.5);
            } else if (cFrontDist < minFrontDist && fFrontDist > minFrontDist) {
                delta = -cFrontDir * (minFrontDist - cFrontDist);
            } else if (cFrontDist > minFrontDist * 2.5 && backfaceRatio < 0.02 && length(prevOffset) > 1e-3) {
                delta = -prevOffset * 0.1;
            }
            newOffset = clamp(prevOffset + delta, -maxOffset, maxOffset);
            if (any(isnan(newOffset)) || any(isinf(newOffset))) {
                newOffset = float3(0.0, 0.0, 0.0);
            }
        } else {
            newOffset = float3(0.0, 0.0, 0.0);
        }

        float state = 1.0;
        if ((featureFlags & 2u) != 0u) {
            if (backfaceRatio >= DDGI_BACKFACE_REJECT_RATIO) {
                state = -1.0;
            } else if (length(newOffset) > 0.01) {
                state = 2.0;
            } else {
                state = 1.0;
            }
        } else if (length(newOffset) > 0.01) {
            state = 2.0;
        }

        float4 packed = float4(newOffset, state);
        u_DistanceAtlas[metaTexel] = packed;
        u_RelocationFeedback[captureSlot] = packed;
    }
}
