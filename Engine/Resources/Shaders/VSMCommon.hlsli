#ifndef KITE_VSM_COMMON_HLSLI
#define KITE_VSM_COMMON_HLSLI

#include "KiteDepthCommon.hlsli"

// =============================================================================
// VSMCommon.hlsli - Cluster-DAG Virtual Shadow Map Receiver Sampling (M29-C1.1)
// Dual-compiled HLSL 2021 (DXIL 6.0 & SPIR-V 1.3).
// Compute callers define KITE_VSM_COMPUTE_CALLER (and pre-declare g_SceneDepth,
// u_ResolveInvViewProjection, u_ResolveViewportParams); fragment callers define
// KITE_VSM_FRAGMENT_CALLER; volumetric callers define KITE_VSM_VOLUMETRIC_CALLER.
// =============================================================================

#define KITE_VSM_PAGE_INDEX_MASK   0x0FFFu
#define KITE_VSM_PAGE_FLAG_MAPPED  (1u << 12u)
#define KITE_VSM_PAGE_FLAG_VALID   (1u << 15u)

struct VSMViewDesc {
    float4x4 LightViewProjection;
    float4x4 LightView;
    float4   LightPositionOrDir;   // xyz = world pos (local) or dir toward sun (dir); w = range or clipmap world extent
    int4     ToroidalPageOffset;   // xy = toroidal offset, z = mip tier, w = light/clipmap index
    uint4    TableLayoutAndFlags;  // x = pageTableBaseOffset, y = pageTableDim, z = VSMViewType, w = viewFlags
    float4   ProjectionParams;     // x = texelWorldSize, y = nearClip, z = farClip, w = normalBiasScale
};

cbuffer VSMReceiverConstants : register(b13, space2) {
    uint4  u_VSMConfig;               // x=enabled(0/1), y=dirClipmaps, z=localViews, w=totalViews
    uint4  u_VSMPoolParams;           // x=poolDim, y=pageSizeTexels(128), z=tilesPerAxis, w=maxPhysicalPages
    float4 u_VSMBiasParams;           // x=shadowBias, y=slopeBias, z=normalBias, w=filterRadius
    float4 u_VSMClipmapRangeParams;   // x=clipmap0Extent, y=scaleRatio, z=maxDist, w=pinnedFallbackIdx
    uint4  u_VSMSpotLightViewIndex[4];
    uint4  u_VSMPointLightBaseViewIndex[4];
    float4 u_VSMViewportParams;       // x=width, y=height, z=1/width, w=1/height
    float4 u_VSMSoftShadowParams;     // x=angularRadius, y=smrtRays, z=coarseFallbackFlag, w=filterMode
    float4 u_VSMReserved[2];
};

Texture2D<uint>               u_VSMPhysicalShadowPages : register(t14, space2);
StructuredBuffer<uint>        g_VSMPageTable           : register(t15, space2);
StructuredBuffer<VSMViewDesc> g_VSMViews               : register(t16, space2);

bool KiteVSMIsActive() {
    return (u_VSMConfig.x != 0u) && (u_VSMConfig.w > 0u) && (u_VSMPoolParams.y > 0u) && (u_VSMPoolParams.z > 0u);
}

int KiteVSMPositiveMod(int value, int modulus) {
    int m = value % modulus;
    return (m < 0) ? (m + modulus) : m;
}

float KiteVSMInterleavedGradientNoise(float2 pixelCoord) {
    float3 magic = float3(0.06711056, 0.00583715, 52.9829189);
    return frac(magic.z * frac(dot(pixelCoord, magic.xy)));
}

float2 KiteVSMVogelDiskSample(uint sampleIndex, uint sampleCount, float phi) {
    float goldenAngle = 2.39996323;
    float r = sqrt((float(sampleIndex) + 0.5) / float(max(sampleCount, 1u)));
    float theta = float(sampleIndex) * goldenAngle + phi;
    return float2(cos(theta), sin(theta)) * r;
}

#ifdef KITE_VSM_COMPUTE_CALLER
float3 KiteVSMUnprojectScreenPx(float2 pxCenter, float depth) {
    float2 safeInvVP = u_ResolveViewportParams.zw;
    float ndcX = (pxCenter.x * safeInvVP.x) * 2.0 - 1.0;
    float ndcY = 1.0 - (pxCenter.y * safeInvVP.y) * 2.0;
    float4 clipH = mul(u_ResolveInvViewProjection, float4(ndcX, ndcY, depth, 1.0));
    return (abs(clipH.w) > 1e-6) ? (clipH.xyz / clipH.w) : float3(0.0, 0.0, 0.0);
}
#endif

void KiteVSMComputeWorldDerivatives(float2 screenPx, float3 worldPos, out float3 outDPdx, out float3 outDPdy) {
#if defined(KITE_VSM_FRAGMENT_CALLER)
    outDPdx = ddx(worldPos);
    outDPdy = ddy(worldPos);
#elif defined(KITE_VSM_COMPUTE_CALLER)
    outDPdx = float3(0.0, 0.0, 0.0);
    outDPdy = float3(0.0, 0.0, 0.0);
    int w = int(u_ResolveViewportParams.x);
    int h = int(u_ResolveViewportParams.y);
    if (w <= 2 || h <= 2) {
        return;
    }
    int2 px = clamp(int2(screenPx), int2(0, 0), int2(w - 1, h - 1));
    float dC = g_SceneDepth.Load(int3(px, 0));
    if (!KiteIsValidSceneDepth(dC)) {
        return;
    }

    int2 pxR = min(px + int2(1, 0), int2(w - 1, h - 1));
    int2 pxL = max(px - int2(1, 0), int2(0, 0));
    float dR = g_SceneDepth.Load(int3(pxR, 0));
    float dL = g_SceneDepth.Load(int3(pxL, 0));
    if (abs(dR - dC) <= abs(dC - dL)) {
        if (KiteIsValidSceneDepth(dR) && abs(dR - dC) < 0.02) {
            outDPdx = KiteVSMUnprojectScreenPx(float2(pxR) + 0.5, dR) - worldPos;
        }
    } else {
        if (KiteIsValidSceneDepth(dL) && abs(dC - dL) < 0.02) {
            outDPdx = worldPos - KiteVSMUnprojectScreenPx(float2(pxL) + 0.5, dL);
        }
    }

    int2 pxD = min(px + int2(0, 1), int2(w - 1, h - 1));
    int2 pxU = max(px - int2(0, 1), int2(0, 0));
    float dD = g_SceneDepth.Load(int3(pxD, 0));
    float dU = g_SceneDepth.Load(int3(pxU, 0));
    if (abs(dD - dC) <= abs(dC - dU)) {
        if (KiteIsValidSceneDepth(dD) && abs(dD - dC) < 0.02) {
            outDPdy = KiteVSMUnprojectScreenPx(float2(pxD) + 0.5, dD) - worldPos;
        }
    } else {
        if (KiteIsValidSceneDepth(dU) && abs(dC - dU) < 0.02) {
            outDPdy = worldPos - KiteVSMUnprojectScreenPx(float2(pxU) + 0.5, dU);
        }
    }
#else
    outDPdx = float3(0.0, 0.0, 0.0);
    outDPdy = float3(0.0, 0.0, 0.0);
#endif
}

bool KiteVSMProjectToView(VSMViewDesc view, float3 worldPos, out float2 outUV, out float outDepth) {
    outUV = float2(0.0, 0.0);
    outDepth = 1.0;
    float4 clip = mul(view.LightViewProjection, float4(worldPos, 1.0));
    if (clip.w <= 1e-5) {
        return false;
    }
    float3 ndc = clip.xyz / clip.w;
    if (ndc.z < 0.0 || ndc.z > 1.0) {
        return false;
    }
    outUV = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    if (outUV.x < 0.0 || outUV.x >= 1.0 || outUV.y < 0.0 || outUV.y >= 1.0) {
        return false;
    }
    outDepth = saturate(ndc.z);
    return true;
}

float2 KiteVSMComputeReceiverPlaneSlope(VSMViewDesc view,
                                        float3 biasedWorldPos,
                                        float2 centerUV,
                                        float centerDepth,
                                        float3 dPdx,
                                        float3 dPdy) {
    float2 uvX, uvY;
    float zX, zY;
    bool okX = (dot(dPdx, dPdx) > 1e-12) && KiteVSMProjectToView(view, biasedWorldPos + dPdx, uvX, zX);
    bool okY = (dot(dPdy, dPdy) > 1e-12) && KiteVSMProjectToView(view, biasedWorldPos + dPdy, uvY, zY);
    if (!okX || !okY) {
        return float2(0.0, 0.0);
    }
    float2 dUVdx = uvX - centerUV;
    float2 dUVdy = uvY - centerUV;
    float  dZdx  = zX - centerDepth;
    float  dZdy  = zY - centerDepth;
    float det = dUVdx.x * dUVdy.y - dUVdy.x * dUVdx.y;
    if (abs(det) <= 1e-8) {
        return float2(0.0, 0.0);
    }
    float invDet = 1.0 / det;
    float dZdU = ( dUVdy.y * dZdx - dUVdx.y * dZdy) * invDet;
    float dZdV = (-dUVdy.x * dZdx + dUVdx.x * dZdy) * invDet;
    return clamp(float2(dZdU, dZdV), float2(-2.0, -2.0), float2(2.0, 2.0));
}

bool KiteVSMLookupDepth(VSMViewDesc view, float2 uv, out float outDepth) {
    outDepth = 1.0;
    uint dim = view.TableLayoutAndFlags.y;
    if (dim == 0u || uv.x < 0.0 || uv.x >= 1.0 || uv.y < 0.0 || uv.y >= 1.0) {
        return false;
    }

    float2 scaled = uv * float(dim);
    int pageX = clamp(int(floor(scaled.x)), 0, int(dim) - 1);
    int pageY = clamp(int(floor(scaled.y)), 0, int(dim) - 1);
    int tx = KiteVSMPositiveMod(pageX + view.ToroidalPageOffset.x, int(dim));
    int ty = KiteVSMPositiveMod(pageY + view.ToroidalPageOffset.y, int(dim));

    uint entryIdx = view.TableLayoutAndFlags.x + uint(ty) * dim + uint(tx);
    uint entry = g_VSMPageTable[entryIdx];
    uint requiredFlags = KITE_VSM_PAGE_FLAG_MAPPED | KITE_VSM_PAGE_FLAG_VALID;
    if ((entry & requiredFlags) != requiredFlags) {
        return false;
    }

    uint physIdx = entry & KITE_VSM_PAGE_INDEX_MASK;
    if (physIdx >= u_VSMPoolParams.w) {
        return false;
    }

    uint pageSize = u_VSMPoolParams.y;
    uint tilesPerAxis = u_VSMPoolParams.z;
    uint tileX = physIdx % tilesPerAxis;
    uint tileY = physIdx / tilesPerAxis;

    float2 subPage = saturate(scaled - float2(float(pageX), float(pageY)));
    uint subX = min(uint(subPage.x * float(pageSize)), pageSize - 1u);
    uint subY = min(uint(subPage.y * float(pageSize)), pageSize - 1u);
    int2 poolCoord = int2(tileX * pageSize + subX, tileY * pageSize + subY);

    uint depthBits = u_VSMPhysicalShadowPages.Load(int3(poolCoord, 0));
    outDepth = asfloat(depthBits);
    return isfinite(outDepth);
}

bool KiteVSMSampleView(uint viewIndex,
                       float3 worldPos,
                       float3 N,
                       float3 L,
                       float2 screenPx,
                       float3 dPdx,
                       float3 dPdy,
                       out float outVisibility) {
    outVisibility = 1.0;
    if (viewIndex >= u_VSMConfig.w) {
        return false;
    }
    VSMViewDesc view = g_VSMViews[viewIndex];
    uint dim = view.TableLayoutAndFlags.y;
    if (dim == 0u || (view.TableLayoutAndFlags.w & 1u) == 0u) {
        return false;
    }

    float NdotL = saturate(dot(N, L));
    float texelWorld = max(view.ProjectionParams.x, 1e-4);
    float normalScale = max(view.ProjectionParams.w, 1.0);
    float normalOffsetDist = texelWorld * max(u_VSMBiasParams.z * 20.0, 0.35) * normalScale * (1.0 - NdotL);
    float3 biasedPos = worldPos + N * normalOffsetDist;

    float2 centerUV;
    float receiverDepth;
    if (!KiteVSMProjectToView(view, biasedPos, centerUV, receiverDepth)) {
        return false;
    }

    float baseBias = clamp(u_VSMBiasParams.x, 0.00005, 0.0035) + texelWorld * 0.00025 * (1.0 - NdotL);
    float2 rpdbSlope = KiteVSMComputeReceiverPlaneSlope(view, biasedPos, centerUV, receiverDepth, dPdx, dPdy);

    uint filterMode = uint(u_VSMSoftShadowParams.w + 0.5);
    float virtualDimF = float(max(dim * u_VSMPoolParams.y, 1u));
    float invVirtualDim = 1.0 / virtualDimF;
    float ign = KiteVSMInterleavedGradientNoise(screenPx) * 6.2831853;

    [branch]
    if (filterMode == 2u) {
        // PCSS: 8-tap blocker search + dynamic penumbra 12-tap Vogel PCF
        float searchRadiusUV = max(u_VSMBiasParams.w, 1.5) * 2.5 * invVirtualDim;
        float blockerSum = 0.0;
        uint blockerCount = 0u;
        uint mappedSearch = 0u;
        [loop]
        for (uint b = 0u; b < 8u; ++b) {
            float2 offUV = KiteVSMVogelDiskSample(b, 8u, ign) * searchRadiusUV;
            float rpdb = clamp(dot(rpdbSlope, offUV), -0.004, 0.004);
            float storedDepth;
            if (KiteVSMLookupDepth(view, centerUV + offUV, storedDepth)) {
                ++mappedSearch;
                if (storedDepth < (receiverDepth - baseBias + rpdb)) {
                    blockerSum += storedDepth;
                    ++blockerCount;
                }
            }
        }
        if (mappedSearch == 0u) {
            return false;
        }
        if (blockerCount == 0u) {
            outVisibility = 1.0;
            return true;
        }
        float avgBlocker = blockerSum / float(blockerCount);
        float angScale = clamp(max(u_VSMSoftShadowParams.x, 0.001) / 0.00462512, 0.25, 16.0);
        float penumbraNorm = saturate((receiverDepth - avgBlocker) * max(2.0 * angScale, 1.0));
        float pcfRadiusUV = lerp(0.5, 5.0 * clamp(angScale, 0.5, 4.0), penumbraNorm) * max(u_VSMBiasParams.w, 1.0) * invVirtualDim;
        float visSum = 0.0;
        uint mappedTaps = 0u;
        [loop]
        for (uint s = 0u; s < 12u; ++s) {
            float2 offUV = KiteVSMVogelDiskSample(s, 12u, ign + 0.7854) * pcfRadiusUV;
            float rpdb = clamp(dot(rpdbSlope, offUV), -0.004, 0.004);
            float storedDepth;
            if (KiteVSMLookupDepth(view, centerUV + offUV, storedDepth)) {
                ++mappedTaps;
                visSum += ((receiverDepth - baseBias + rpdb) <= storedDepth) ? 1.0 : 0.0;
            }
        }
        if (mappedTaps == 0u) {
            return false;
        }
        outVisibility = visSum / float(mappedTaps);
        return true;
    }

    [branch]
    if (filterMode == 3u) {
        // SMRT: Multi-ray screen/light-space short raymarch
        uint rayCount = clamp(uint(max(u_VSMSoftShadowParams.y, 4.0)), 4u, 12u);
        uint stepCount = 4u;
        float angScale = clamp(max(u_VSMSoftShadowParams.x, 0.001) / 0.00462512, 0.25, 16.0);
        float coneRadiusUV = max(u_VSMBiasParams.w, 1.5) * clamp(angScale, 0.5, 4.0) * 2.0 * invVirtualDim;
        float rayVis = 0.0;
        uint validRays = 0u;
        [loop]
        for (uint r = 0u; r < rayCount; ++r) {
            float2 dirUV = KiteVSMVogelDiskSample(r, rayCount, ign) * coneRadiusUV;
            bool hit = false;
            bool anyMapped = false;
            [loop]
            for (uint st = 1u; st <= 4u; ++st) {
                float fracT = float(st) / float(stepCount);
                float2 offUV = dirUV * fracT;
                float rpdb = clamp(dot(rpdbSlope, offUV), -0.004, 0.004);
                float storedDepth;
                if (KiteVSMLookupDepth(view, centerUV + offUV, storedDepth)) {
                    anyMapped = true;
                    float rayZ = receiverDepth - baseBias + rpdb - 0.0005 * fracT;
                    if (storedDepth < rayZ) {
                        hit = true;
                        break;
                    }
                }
            }
            if (anyMapped) {
                ++validRays;
                rayVis += hit ? 0.0 : 1.0;
            }
        }
        if (validRays == 0u) {
            return false;
        }
        outVisibility = rayVis / float(validRays);
        return true;
    }

    // Mode 0 (HardPCF 1-tap) & Mode 1 (Default SoftPCF 9-tap rotated Vogel disk)
    uint tapCount = (filterMode == 0u) ? 1u : 9u;
    float radiusUV = (filterMode == 0u) ? 0.0 : (max(u_VSMBiasParams.w, 1.0) * invVirtualDim);
    float sumVis = 0.0;
    uint mappedCount = 0u;
    [loop]
    for (uint i = 0u; i < tapCount; ++i) {
        float2 offUV = (i == 0u) ? float2(0.0, 0.0) : (KiteVSMVogelDiskSample(i, tapCount, ign) * radiusUV);
        float rpdb = clamp(dot(rpdbSlope, offUV), -0.004, 0.004);
        float storedDepth;
        if (KiteVSMLookupDepth(view, centerUV + offUV, storedDepth)) {
            ++mappedCount;
            sumVis += ((receiverDepth - baseBias + rpdb) <= storedDepth) ? 1.0 : 0.0;
        }
    }
    if (mappedCount == 0u) {
        return false;
    }
    outVisibility = sumVis / float(mappedCount);
    return true;
}

bool KiteVSMSampleLocalView(uint viewIndex,
                            float3 worldPos,
                            float3 N,
                            float3 L,
                            float2 screenPx,
                            float3 dPdx,
                            float3 dPdy,
                            out float outVisibility) {
    outVisibility = 1.0;
    if (viewIndex >= u_VSMConfig.w) {
        return false;
    }
    VSMViewDesc view = g_VSMViews[viewIndex];
    uint dim = view.TableLayoutAndFlags.y;
    if (dim == 0u || (view.TableLayoutAndFlags.w & 1u) == 0u) {
        return false;
    }

    float NdotL = saturate(dot(N, L));
    float texelWorld = max(view.ProjectionParams.x, 1e-4);
    float normalScale = max(view.ProjectionParams.w, 1.0);
    float normalOffsetDist = texelWorld * max(u_VSMBiasParams.z * 20.0, 0.35) * normalScale * (1.0 - NdotL);
    float3 biasedPos = worldPos + N * normalOffsetDist;

    float2 centerUV;
    float receiverDepth;
    if (!KiteVSMProjectToView(view, biasedPos, centerUV, receiverDepth)) {
        return false;
    }

    float baseBias = clamp(u_VSMBiasParams.x, 0.00005, 0.0035) + texelWorld * 0.00025 * (1.0 - NdotL);
    float2 rpdbSlope = KiteVSMComputeReceiverPlaneSlope(view, biasedPos, centerUV, receiverDepth, dPdx, dPdy);

    uint filterMode = uint(u_VSMSoftShadowParams.w + 0.5);
    float virtualDimF = float(max(dim * u_VSMPoolParams.y, 1u));
    float invVirtualDim = 1.0 / virtualDimF;
    uint tapCount = (filterMode == 0u) ? 1u : 9u;
    float radiusScale = (filterMode >= 2u) ? 1.5 : 1.0;
    float radiusUV = (filterMode == 0u) ? 0.0 : (max(u_VSMBiasParams.w, 1.0) * radiusScale * invVirtualDim);
    float ign = KiteVSMInterleavedGradientNoise(screenPx) * 6.2831853;

    float sumVis = 0.0;
    uint mappedCount = 0u;
    [loop]
    for (uint i = 0u; i < tapCount; ++i) {
        float2 offUV = (i == 0u) ? float2(0.0, 0.0) : (KiteVSMVogelDiskSample(i, tapCount, ign) * radiusUV);
        float rpdb = clamp(dot(rpdbSlope, offUV), -0.004, 0.004);
        float storedDepth;
        if (KiteVSMLookupDepth(view, centerUV + offUV, storedDepth)) {
            ++mappedCount;
            sumVis += ((receiverDepth - baseBias + rpdb) <= storedDepth) ? 1.0 : 0.0;
        }
    }
    if (mappedCount == 0u) {
        return false;
    }
    outVisibility = sumVis / float(mappedCount);
    return true;
}

float KiteVSMSunShadowVisibilityWithDerivs(float3 worldPos, float3 N, float3 L, float2 screenPx, float3 dPdx, float3 dPdy) {
    if (!KiteVSMIsActive()) {
        return 1.0;
    }

    uint dirCount = min(u_VSMConfig.y, u_VSMConfig.w);
    float transBand = clamp(u_VSMReserved[0].x, 0.0, 0.25);
    bool hasFine = false;
    float fineVis = 1.0;
    float fineWeight = 1.0;

    [loop]
    for (uint c = 0u; c < dirCount; ++c) {
        VSMViewDesc view = g_VSMViews[c];
        float2 uv;
        float depth;
        if (!KiteVSMProjectToView(view, worldPos, uv, depth)) {
            continue;
        }
        float edgeDist = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
        if (!hasFine && edgeDist < 0.015 && (c + 1u) < dirCount) {
            continue;
        }
        float vis = 1.0;
        if (!KiteVSMSampleView(c, worldPos, N, L, screenPx, dPdx, dPdy, vis)) {
            continue;
        }
        if (hasFine) {
            return lerp(vis, fineVis, fineWeight);
        }
        if ((c + 1u) < dirCount && transBand > 0.015 && edgeDist < transBand) {
            hasFine = true;
            fineVis = vis;
            fineWeight = smoothstep(0.015, transBand, edgeDist);
            continue;
        }
        return vis;
    }
    return hasFine ? fineVis : 1.0;
}

float KiteVSMSunShadowVisibility(float3 worldPos, float3 N, float3 L, float2 screenPx) {
    float3 dPdx, dPdy;
    KiteVSMComputeWorldDerivatives(screenPx, worldPos, dPdx, dPdy);
    return KiteVSMSunShadowVisibilityWithDerivs(worldPos, N, L, screenPx, dPdx, dPdy);
}

float KiteVSMSpotShadowVisibilityWithDerivs(uint spotLightIndex, float3 worldPos, float3 N, float3 L, float2 screenPx, float3 dPdx, float3 dPdy) {
    if (!KiteVSMIsActive() || spotLightIndex >= 16u) {
        return 1.0;
    }
    uint viewIdx = u_VSMSpotLightViewIndex[spotLightIndex / 4u][spotLightIndex % 4u];
    if (viewIdx >= u_VSMConfig.w) {
        return 1.0;
    }
    float vis = 1.0;
    return KiteVSMSampleLocalView(viewIdx, worldPos, N, L, screenPx, dPdx, dPdy, vis) ? vis : 1.0;
}

float KiteVSMSpotShadowVisibility(uint spotLightIndex, float3 worldPos, float3 N, float3 L, float2 screenPx) {
    float3 dPdx, dPdy;
    KiteVSMComputeWorldDerivatives(screenPx, worldPos, dPdx, dPdy);
    return KiteVSMSpotShadowVisibilityWithDerivs(spotLightIndex, worldPos, N, L, screenPx, dPdx, dPdy);
}

uint KiteVSMSelectPointCubeFace(float3 toPixel) {
    float ax = abs(toPixel.x);
    float ay = abs(toPixel.y);
    float az = abs(toPixel.z);
    if (ax >= ay && ax >= az) {
        return (toPixel.x >= 0.0) ? 0u : 1u;
    }
    if (ay >= az) {
        return (toPixel.y >= 0.0) ? 2u : 3u;
    }
    return (toPixel.z >= 0.0) ? 4u : 5u;
}

float KiteVSMPointShadowVisibilityWithDerivs(uint pointLightIndex, float3 lightPos, float3 worldPos, float3 N, float3 L, float2 screenPx, float3 dPdx, float3 dPdy) {
    if (!KiteVSMIsActive() || pointLightIndex >= 16u) {
        return 1.0;
    }
    uint baseViewIdx = u_VSMPointLightBaseViewIndex[pointLightIndex / 4u][pointLightIndex % 4u];
    if (baseViewIdx >= u_VSMConfig.w) {
        return 1.0;
    }
    uint face = KiteVSMSelectPointCubeFace(worldPos - lightPos);
    uint viewIdx = baseViewIdx + face;
    if (viewIdx >= u_VSMConfig.w) {
        return 1.0;
    }
    float vis = 1.0;
    return KiteVSMSampleLocalView(viewIdx, worldPos, N, L, screenPx, dPdx, dPdy, vis) ? vis : 1.0;
}

float KiteVSMPointShadowVisibility(uint pointLightIndex, float3 lightPos, float3 worldPos, float3 N, float3 L, float2 screenPx) {
    float3 dPdx, dPdy;
    KiteVSMComputeWorldDerivatives(screenPx, worldPos, dPdx, dPdy);
    return KiteVSMPointShadowVisibilityWithDerivs(pointLightIndex, lightPos, worldPos, N, L, screenPx, dPdx, dPdy);
}

uint KiteVSMGetRectLightViewIndex(uint rectLightIndex) {
    if (rectLightIndex >= 8u) {
        return 0xFFFFFFFFu;
    }
    uint slot = rectLightIndex >> 1u;
    uint shift = (rectLightIndex & 1u) * 16u;
    uint word = asuint(u_VSMReserved[1][slot]);
    uint viewIdx = (word >> shift) & 0xFFFFu;
    return (viewIdx != 0xFFFFu && viewIdx < u_VSMConfig.w) ? viewIdx : 0xFFFFFFFFu;
}

float KiteVSMLinearizePerspectiveDepth(float depthZO, float nearClip, float farClip) {
    return (nearClip * farClip) / max(farClip - saturate(depthZO) * (farClip - nearClip), 1e-5);
}

bool KiteVSMSampleAreaView(uint viewIndex,
                           float3 worldPos,
                           float3 N,
                           float3 L,
                           float2 emitterSize,
                           float2 screenPx,
                           float3 dPdx,
                           float3 dPdy,
                           out float outVisibility) {
    outVisibility = 1.0;
    if (viewIndex >= u_VSMConfig.w) {
        return false;
    }
    VSMViewDesc view = g_VSMViews[viewIndex];
    uint dim = view.TableLayoutAndFlags.y;
    if (dim == 0u || (view.TableLayoutAndFlags.w & 1u) == 0u) {
        return false;
    }

    float NdotL = saturate(dot(N, L));
    float texelWorld = max(view.ProjectionParams.x, 1e-4);
    float normalScale = max(view.ProjectionParams.w, 1.0);
    float normalOffsetDist = texelWorld * max(u_VSMBiasParams.z * 20.0, 0.35) * normalScale * (1.0 - NdotL);
    float3 biasedPos = worldPos + N * normalOffsetDist;

    float2 centerUV;
    float receiverDepth;
    if (!KiteVSMProjectToView(view, biasedPos, centerUV, receiverDepth)) {
        return false;
    }

    float baseBias = clamp(u_VSMBiasParams.x, 0.00005, 0.0035) + texelWorld * 0.00025 * (1.0 - NdotL);
    float2 rpdbSlope = KiteVSMComputeReceiverPlaneSlope(view, biasedPos, centerUV, receiverDepth, dPdx, dPdy);

    float virtualDimF = float(max(dim * u_VSMPoolParams.y, 1u));
    float invVirtualDim = 1.0 / virtualDimF;
    float ign = KiteVSMInterleavedGradientNoise(screenPx) * 6.2831853;

    float emitterScale = clamp(0.5 * (max(emitterSize.x, 0.01) + max(emitterSize.y, 0.01)), 0.05, 10.0);
    float nearClip = max(view.ProjectionParams.y, 0.02);
    float farClip = max(view.ProjectionParams.z, nearClip + 0.1);
    float twoTanHalfFov = max((texelWorld * virtualDimF) / max(farClip, 0.1), 0.1);
    float receiverLinearZ = KiteVSMLinearizePerspectiveDepth(receiverDepth, nearClip, farClip);
    float emitterUVRadius = clamp(emitterScale / max(receiverLinearZ * twoTanHalfFov, 0.1),
                                  1.5 * invVirtualDim, 18.0 * invVirtualDim);

    uint filterMode = uint(u_VSMSoftShadowParams.w + 0.5);
    if (filterMode == 0u) {
        float storedDepth = 1.0;
        if (!KiteVSMLookupDepth(view, centerUV, storedDepth)) {
            return false;
        }
        outVisibility = ((receiverDepth - baseBias) <= storedDepth) ? 1.0 : 0.0;
        return true;
    }

    // Blocker search scaled by area emitter footprint
    float searchRadiusUV = clamp(emitterUVRadius * 1.15, 2.0 * invVirtualDim, 18.0 * invVirtualDim);
    float blockerLinearSum = 0.0;
    uint blockerCount = 0u;
    uint mappedSearch = 0u;
    [loop]
    for (uint b = 0u; b < 8u; ++b) {
        float2 offUV = KiteVSMVogelDiskSample(b, 8u, ign) * searchRadiusUV;
        float rpdb = clamp(dot(rpdbSlope, offUV), -0.004, 0.004);
        float storedDepth;
        if (KiteVSMLookupDepth(view, centerUV + offUV, storedDepth)) {
            ++mappedSearch;
            if (storedDepth < (receiverDepth - baseBias + rpdb)) {
                blockerLinearSum += KiteVSMLinearizePerspectiveDepth(storedDepth, nearClip, farClip);
                ++blockerCount;
            }
        }
    }
    if (mappedSearch == 0u) {
        return false;
    }
    if (blockerCount == 0u) {
        outVisibility = 1.0;
        return true;
    }

    float avgBlockerLinearZ = blockerLinearSum / float(blockerCount);
    float penumbraWorld = emitterScale * max(receiverLinearZ - avgBlockerLinearZ, 0.0) / max(avgBlockerLinearZ, 0.05);
    float pcfRadiusUV = clamp(penumbraWorld / max(receiverLinearZ * twoTanHalfFov, 0.1),
                              1.0 * invVirtualDim, 20.0 * invVirtualDim);

    float visSum = 0.0;
    uint mappedTaps = 0u;
    [loop]
    for (uint s = 0u; s < 16u; ++s) {
        float2 offUV = KiteVSMVogelDiskSample(s, 16u, ign + 0.7854) * pcfRadiusUV;
        float rpdb = clamp(dot(rpdbSlope, offUV), -0.004, 0.004);
        float storedDepth;
        if (KiteVSMLookupDepth(view, centerUV + offUV, storedDepth)) {
            ++mappedTaps;
            visSum += ((receiverDepth - baseBias + rpdb) <= storedDepth) ? 1.0 : 0.0;
        }
    }
    if (mappedTaps == 0u) {
        return false;
    }
    outVisibility = visSum / float(mappedTaps);
    return true;
}

float KiteVSMRectShadowVisibilityWithDerivs(uint rectLightIndex,
                                            float3 worldPos,
                                            float3 N,
                                            float3 L,
                                            float2 emitterSize,
                                            float2 screenPx,
                                            float3 dPdx,
                                            float3 dPdy) {
    if (!KiteVSMIsActive()) {
        return 1.0;
    }
    uint viewIdx = KiteVSMGetRectLightViewIndex(rectLightIndex);
    if (viewIdx == 0xFFFFFFFFu) {
        return 1.0;
    }
    float vis = 1.0;
    return KiteVSMSampleAreaView(viewIdx, worldPos, N, L, emitterSize, screenPx, dPdx, dPdy, vis) ? vis : 1.0;
}

float KiteVSMRectShadowVisibility(uint rectLightIndex, float3 worldPos, float3 N, float3 L, float2 emitterSize, float2 screenPx) {
    float3 dPdx, dPdy;
    KiteVSMComputeWorldDerivatives(screenPx, worldPos, dPdx, dPdy);
    return KiteVSMRectShadowVisibilityWithDerivs(rectLightIndex, worldPos, N, L, emitterSize, screenPx, dPdx, dPdy);
}

float KiteVSMVolumetricSunShadow(float3 worldPos) {
    if (!KiteVSMIsActive()) {
        return 1.0;
    }
    uint dirCount = min(u_VSMConfig.y, u_VSMConfig.w);
    [loop]
    for (uint c = 0u; c < dirCount; ++c) {
        float2 uv;
        float receiverDepth;
        if (KiteVSMProjectToView(g_VSMViews[c], worldPos, uv, receiverDepth)) {
            float storedDepth;
            if (KiteVSMLookupDepth(g_VSMViews[c], uv, storedDepth)) {
                return ((receiverDepth - 0.001) <= storedDepth) ? 1.0 : 0.0;
            }
        }
    }
    return 1.0;
}

float KiteVSMVolumetricLocalShadow(uint viewIndex, float3 worldPos) {
    if (!KiteVSMIsActive() || viewIndex >= u_VSMConfig.w) {
        return 1.0;
    }
    float2 uv;
    float receiverDepth;
    if (KiteVSMProjectToView(g_VSMViews[viewIndex], worldPos, uv, receiverDepth)) {
        float storedDepth;
        if (KiteVSMLookupDepth(g_VSMViews[viewIndex], uv, storedDepth)) {
            return ((receiverDepth - 0.001) <= storedDepth) ? 1.0 : 0.0;
        }
    }
    return 1.0;
}

#endif // KITE_VSM_COMMON_HLSLI
