// =============================================================================
// DecalTileCullCS.hlsl - Stage 2 Clustered 16x16 Screen-Tile Decal Culler
// Dual-compiled HLSL 2021 (DXIL 6.0 & SPIR-V 1.3) for M24-C1.2 (`C24-05.2`).
// Builds per-tile SceneDepth [minZ, maxZ] bounds, tests active OBB decals,
// deterministically retains highest-priority <= 32 decals per tile, and records
// atomic tile overflow telemetry.
// =============================================================================

#include "DecalCommon.hlsli"

cbuffer DecalPassConstantsCB : register(b0, space0) {
    DecalPassConstants u_DecalPass;
};

RWStructuredBuffer<uint> out_TileDecalCounts        : register(u0, space2);
RWStructuredBuffer<uint> out_TileDecalIndices       : register(u1, space2);
RWStructuredBuffer<uint> out_DecalOverflowTelemetry : register(u2, space2); // [0]=OverflowTiles, [1]=MaxTileOccupancy, [2]=MaxRawMatches, [3]=OmittedTileInstances
Texture2D<float>         g_SceneDepth               : register(t3, space2);

StructuredBuffer<GPUDecalVolume> g_DecalVolumes     : register(t0, space8);

groupshared uint   gs_MinDepthU;
groupshared uint   gs_MaxDepthU;
groupshared uint   gs_MatchBitmap[8];
groupshared float3 gs_TileCorners[8];
groupshared float3 gs_TileAABBMin;
groupshared float3 gs_TileAABBMax;
groupshared float4 gs_TileNDCAndZ; // x=ndcX0, y=ndcX1, z=ndcYBot, w=ndcYTop
groupshared float2 gs_TileZRange;  // x=minZ, y=maxZ
groupshared uint   gs_TileHasGeo;
groupshared uint   gs_KeptIndices[KITE_MAX_DECALS_PER_TILE];
groupshared uint   gs_KeptKeys[KITE_MAX_DECALS_PER_TILE];

float3 UnprojectDecalClipPoint(float ndcX, float ndcY, float z) {
    float4 worldH = mul(u_DecalPass.InvViewProjection, float4(ndcX, ndcY, z, 1.0));
    float invW = (abs(worldH.w) > 1e-6) ? (1.0 / worldH.w) : 1.0;
    return worldH.xyz * invW;
}

bool TestDecalIntersectsTile(GPUDecalVolume d) {
    // 1. Sphere vs tile WS AABB broadphase.
    float3 clamped = clamp(d.BoundsSphere.xyz, gs_TileAABBMin, gs_TileAABBMax);
    float3 delta = d.BoundsSphere.xyz - clamped;
    float paddedR = max(d.BoundsSphere.w, 0.0) + 1e-3;
    if (dot(delta, delta) > paddedR * paddedR) {
        return false;
    }

    // 2. Tile frustum 8 corners transformed into decal local [-0.5, +0.5]^3 space.
    float3 locMin = float3(1e9, 1e9, 1e9);
    float3 locMax = float3(-1e9, -1e9, -1e9);
    [unroll]
    for (uint i = 0u; i < 8u; ++i) {
        float3 l = KiteTransformWorldToDecalLocal(d, gs_TileCorners[i]);
        locMin = min(locMin, l);
        locMax = max(locMax, l);
    }
    if (any(locMax < float3(-0.501, -0.501, -0.501)) ||
        any(locMin > float3(0.501, 0.501, 0.501))) {
        return false;
    }

    // 3. Invert 3x3 WorldToLocal to recover decal OBB 8 corners in world/clip space.
    float3 r0 = d.WorldToLocalRow0.xyz;
    float3 r1 = d.WorldToLocalRow1.xyz;
    float3 r2 = d.WorldToLocalRow2.xyz;
    float det = dot(r0, cross(r1, r2));
    if (abs(det) <= 1e-12) {
        return false;
    }
    float invDet = 1.0 / det;
    float3 col0 = cross(r1, r2) * invDet;
    float3 col1 = cross(r2, r0) * invDet;
    float3 col2 = cross(r0, r1) * invDet;
    float3 wsOrigin = -(col0 * d.WorldToLocalRow0.w +
                        col1 * d.WorldToLocalRow1.w +
                        col2 * d.WorldToLocalRow2.w);
    float3 hx = 0.5 * col0;
    float3 hy = 0.5 * col1;
    float3 hz = 0.5 * col2;

    float2 dNdcMin = float2(1e9, 1e9);
    float2 dNdcMax = float2(-1e9, -1e9);
    float  dZMin   = 1e9;
    float  dZMax   = -1e9;
    bool   allInFront = true;
    [unroll]
    for (uint ci = 0u; ci < 8u; ++ci) {
        float sx = (ci & 1u) != 0u ? 1.0 : -1.0;
        float sy = (ci & 2u) != 0u ? 1.0 : -1.0;
        float sz = (ci & 4u) != 0u ? 1.0 : -1.0;
        float3 cornerWS = wsOrigin + hx * sx + hy * sy + hz * sz;
        float4 clip = mul(u_DecalPass.ViewProjection, float4(cornerWS, 1.0));
        if (clip.w <= 1e-4) {
            allInFront = false;
            break;
        }
        float3 ndc = clip.xyz / clip.w;
        dNdcMin = min(dNdcMin, ndc.xy);
        dNdcMax = max(dNdcMax, ndc.xy);
        dZMin = min(dZMin, ndc.z);
        dZMax = max(dZMax, ndc.z);
    }
    if (allInFront) {
        if (dNdcMax.x < gs_TileNDCAndZ.x || dNdcMin.x > gs_TileNDCAndZ.y ||
            dNdcMax.y < gs_TileNDCAndZ.z || dNdcMin.y > gs_TileNDCAndZ.w ||
            dZMax < gs_TileZRange.x || dZMin > gs_TileZRange.y) {
            return false;
        }
    }
    return true;
}

[numthreads(4, 1, 1)]
void CSClearTelemetry(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x < 4u) {
        out_DecalOverflowTelemetry[dtid.x] = 0u;
    }
}

[numthreads(16, 16, 1)]
void CSMain(uint3 groupId : SV_GroupID, uint3 localId : SV_GroupThreadID, uint localIdx : SV_GroupIndex) {
    uint tileCountX = max(u_DecalPass.TileGridAndCounts.x, 1u);
    uint tileCountY = max(u_DecalPass.TileGridAndCounts.y, 1u);
    if (groupId.x >= tileCountX || groupId.y >= tileCountY) {
        return;
    }

    uint width = max(uint(u_DecalPass.ViewportAndTileParams.x + 0.5), 1u);
    uint height = max(uint(u_DecalPass.ViewportAndTileParams.y + 0.5), 1u);
    uint tileIdx = groupId.y * tileCountX + groupId.x;
    uint activeDecalCount = min(u_DecalPass.TileGridAndCounts.z, KITE_MAX_DECALS_PER_VIEW);

    if (localIdx == 0u) {
        gs_MinDepthU = 0x3F800000u; // 1.0f
        gs_MaxDepthU = 0u;
        gs_TileHasGeo = 0u;
    }
    if (localIdx < 8u) {
        gs_MatchBitmap[localIdx] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    uint2 px = groupId.xy * KITE_DECAL_TILE_SIZE_PX + localId.xy;
    if (px.x < width && px.y < height && activeDecalCount > 0u) {
        float depth = g_SceneDepth.Load(int3(int2(px), 0));
        if (isfinite(depth) && depth >= 0.0 && depth < 0.999999) {
            uint dU = asuint(clamp(depth, 0.0, 0.999999));
            InterlockedMin(gs_MinDepthU, dU);
            InterlockedMax(gs_MaxDepthU, dU);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (localIdx == 0u) {
        if (activeDecalCount > 0u && gs_MinDepthU <= gs_MaxDepthU && gs_MinDepthU < 0x3F7FFFC0u) {
            float rcpW = u_DecalPass.ViewportAndTileParams.z;
            float rcpH = u_DecalPass.ViewportAndTileParams.w;
            float px0 = float(groupId.x * KITE_DECAL_TILE_SIZE_PX);
            float py0 = float(groupId.y * KITE_DECAL_TILE_SIZE_PX);
            float px1 = min(float((groupId.x + 1u) * KITE_DECAL_TILE_SIZE_PX), float(width));
            float py1 = min(float((groupId.y + 1u) * KITE_DECAL_TILE_SIZE_PX), float(height));
            float ndcX0 = px0 * rcpW * 2.0 - 1.0;
            float ndcX1 = px1 * rcpW * 2.0 - 1.0;
            float ndcYTop = 1.0 - py0 * rcpH * 2.0;
            float ndcYBot = 1.0 - py1 * rcpH * 2.0;
            float minZ = clamp(asfloat(gs_MinDepthU) - 1e-4, 0.0, 0.999999);
            float maxZ = clamp(asfloat(gs_MaxDepthU) + 1e-4, 0.0, 0.999999);
            gs_TileNDCAndZ = float4(ndcX0, ndcX1, ndcYBot, ndcYTop);
            gs_TileZRange = float2(minZ, maxZ);
            gs_TileHasGeo = 1u;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (gs_TileHasGeo == 0u) {
        if (localIdx == 0u) {
            out_TileDecalCounts[tileIdx] = 0u;
        }
        return;
    }

    if (localIdx < 8u) {
        float x = (localIdx & 1u) != 0u ? gs_TileNDCAndZ.y : gs_TileNDCAndZ.x;
        float y = (localIdx & 2u) != 0u ? gs_TileNDCAndZ.w : gs_TileNDCAndZ.z;
        float z = (localIdx & 4u) != 0u ? gs_TileZRange.y : gs_TileZRange.x;
        gs_TileCorners[localIdx] = UnprojectDecalClipPoint(x, y, z);
    }
    GroupMemoryBarrierWithGroupSync();

    if (localIdx == 0u) {
        float3 bmin = gs_TileCorners[0];
        float3 bmax = gs_TileCorners[0];
        [unroll]
        for (uint ci = 1u; ci < 8u; ++ci) {
            bmin = min(bmin, gs_TileCorners[ci]);
            bmax = max(bmax, gs_TileCorners[ci]);
        }
        gs_TileAABBMin = bmin;
        gs_TileAABBMax = bmax;
    }
    GroupMemoryBarrierWithGroupSync();

    if (localIdx < activeDecalCount) {
        GPUDecalVolume decal = g_DecalVolumes[localIdx];
        if (TestDecalIntersectsTile(decal)) {
            uint wordIdx = localIdx >> 5u;
            uint bitMask = 1u << (localIdx & 31u);
            InterlockedOr(gs_MatchBitmap[wordIdx], bitMask);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (localIdx == 0u) {
        uint totalMatches = 0u;
        [unroll]
        for (uint w = 0u; w < 8u; ++w) {
            totalMatches += countbits(gs_MatchBitmap[w]);
        }

        uint keepCount = min(totalMatches, KITE_MAX_DECALS_PER_TILE);
        uint skipCount = totalMatches - keepCount;
        if (skipCount > 0u) {
            InterlockedAdd(out_DecalOverflowTelemetry[0], 1u);
            InterlockedAdd(out_DecalOverflowTelemetry[3], skipCount);
        }
        InterlockedMax(out_DecalOverflowTelemetry[1], keepCount);
        InterlockedMax(out_DecalOverflowTelemetry[2], totalMatches);

        uint writePos = 0u;
        [unroll]
        for (uint w = 0u; w < 8u; ++w) {
            uint mask = gs_MatchBitmap[w];
            while (mask != 0u) {
                uint bit = firstbitlow(mask);
                mask &= (mask - 1u);
                if (skipCount > 0u) {
                    --skipCount;
                } else if (writePos < KITE_MAX_DECALS_PER_TILE) {
                    uint dIdx = (w << 5u) + bit;
                    uint biasedSort = (g_DecalVolumes[dIdx].TextureHandlesAndFlags.w >> 16u) & 0xFFFFu;
                    gs_KeptIndices[writePos] = dIdx;
                    gs_KeptKeys[writePos] = (biasedSort << 8u) | (dIdx & 0xFFu);
                    ++writePos;
                }
            }
        }
        // Sort retained <= 32 decals into ascending SortOrder for bottom-to-top DBuffer blending.
        for (uint si = 1u; si < writePos; ++si) {
            uint curIdx = gs_KeptIndices[si];
            uint curKey = gs_KeptKeys[si];
            uint sj = si;
            while (sj > 0u && gs_KeptKeys[sj - 1u] > curKey) {
                gs_KeptIndices[sj] = gs_KeptIndices[sj - 1u];
                gs_KeptKeys[sj] = gs_KeptKeys[sj - 1u];
                --sj;
            }
            gs_KeptIndices[sj] = curIdx;
            gs_KeptKeys[sj] = curKey;
        }
        uint tileBase = tileIdx * KITE_MAX_DECALS_PER_TILE;
        for (uint sk = 0u; sk < writePos; ++sk) {
            out_TileDecalIndices[tileBase + sk] = gs_KeptIndices[sk];
        }
        out_TileDecalCounts[tileIdx] = writePos;
    }
}
