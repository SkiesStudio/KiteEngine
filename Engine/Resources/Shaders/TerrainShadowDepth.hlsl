// TerrainShadowDepth.hlsl — M49-B1.2 VSM Dirty-Page Terrain Shadow Rasterizer & RT Proxy Builder
// Dual-compiled HLSL 2021 (DXIL SM 6.0 & Vulkan 1.3 SPIR-V).

#include "TerrainHeightfieldCommon.hlsli"

struct VSMViewDesc {
    float4x4 LightViewProjection;
    float4x4 LightView;
    float4   LightPositionOrDir;
    int4     ToroidalPageOffset;
    uint4    TableLayoutAndFlags; // x=PageTableBase, y=Dim, z=ViewType, w=Flags
    float4   ProjectionParams;
};

struct TerrainShadowCB {
    float4x4 InvLightClipToWorld[16];
    float4   AtlasOriginAndInvSpanXZ;
    float4   AtlasSpanAndTexelXZ;
    float4   HeightAndSpacing;
    float4   DeformOriginAndInvSpan;
    float4   RTProxyCenterAndRadius; // xy=centerRelXZ, z=halfExtentMeters, w=gridDim
    uint4    VSMConfig;              // x=ViewCount, y=PageSizeTexels, z=TilesPerAxis, w=TerrainFlags
    uint4    DirtyTileCountAndPad;   // x=DirtyTileCount, y=MaxRaySteps, z=0, w=0
};

cbuffer TerrainShadowCBuf : register(b0, space0) {
    TerrainShadowCB u_Shadow;
};

SamplerState g_LinearClamp : register(s0, space1);
SamplerState g_PointClamp  : register(s1, space1);

Texture2D<float>  g_HeightmapAtlas : register(t0, space1);
Texture2D<float2> g_DeformGrid     : register(t1, space1);
Texture2D<float>  g_HoleMask       : register(t2, space1);

StructuredBuffer<VSMViewDesc> g_VSMViews              : register(t0, space2);
StructuredBuffer<uint>        g_VSMVirtualPageTable   : register(t1, space2);
StructuredBuffer<uint>        g_VSMDirtyTiles         : register(t2, space2);
#if defined(__spirv__)
[[vk::image_format("r32ui")]]
#endif
RWTexture2D<uint>            u_VSMPhysicalShadowPages : register(u3, space2);
RWStructuredBuffer<float3>    u_RTProxyVertices       : register(u4, space2);

inline float SampleTerrainHeightShadow(float2 relXZ) {
    float baseH = KiteSampleTerrainBaseHeight(
        g_HeightmapAtlas, g_LinearClamp, relXZ,
        u_Shadow.AtlasOriginAndInvSpanXZ, u_Shadow.AtlasSpanAndTexelXZ,
        u_Shadow.HeightAndSpacing, u_Shadow.VSMConfig.w);
    float2 def = KiteSampleTerrainDeform(
        g_DeformGrid, g_LinearClamp, relXZ,
        u_Shadow.DeformOriginAndInvSpan, u_Shadow.VSMConfig.w);
    return u_Shadow.HeightAndSpacing.x + baseH + def.x;
}

// Each thread group processes an 8x8 tile within one physical 128x128 page -> 16x16 groups per dirty tile.
// Dispatch(16, 16, DirtyTileCount)
[numthreads(8, 8, 1)]
void CSRenderTerrainVSMShadows(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
    uint dirtyIdx = gid.z;
    if (dirtyIdx >= u_Shadow.DirtyTileCountAndPad.x) {
        return;
    }

    uint physTileIdx = g_VSMDirtyTiles[dirtyIdx];
    uint tilesPerAxis = max(1u, u_Shadow.VSMConfig.z);
    uint pageSize = max(1u, u_Shadow.VSMConfig.y);
    uint physTileX = physTileIdx % tilesPerAxis;
    uint physTileY = physTileIdx / tilesPerAxis;

    uint2 localPx = gid.xy * 8u + gtid.xy;
    if (localPx.x >= pageSize || localPx.y >= pageSize) {
        return;
    }

    // Locate which VSM view & virtual page owns physTileIdx (fast scan over <= 16 views)
    uint viewCount = min(u_Shadow.VSMConfig.x, 16u);
    uint foundView = 0xFFFFFFFFu;
    uint foundVirtX = 0u;
    uint foundVirtY = 0u;

    for (uint vi = 0u; vi < viewCount; ++vi) {
        VSMViewDesc view = g_VSMViews[vi];
        if ((view.TableLayoutAndFlags.w & 1u) == 0u || view.TableLayoutAndFlags.z != 0u) {
            continue; // Directional clipmaps only for broad terrain shadows
        }
        uint baseIdx = view.TableLayoutAndFlags.x;
        uint dim = view.TableLayoutAndFlags.y;
        uint totalEntries = dim * dim;
        for (uint e = 0u; e < totalEntries; ++e) {
            uint entry = g_VSMVirtualPageTable[baseIdx + e];
            // Mirrors VirtualShadowMapData.hpp & VSMCommon.hlsli:
            // Bits 0..11 = physical page index (0x0FFF), Bit 12 (0x1000) = mapped flag.
            if ((entry & 0x1000u) != 0u && (entry & 0x0FFFu) == physTileIdx) {
                foundView = vi;
                int2 wrapped = int2(e % dim, e / dim);
                int2 rawCoord = (wrapped - view.ToroidalPageOffset.xy);
                rawCoord.x = (rawCoord.x % int(dim) + int(dim)) % int(dim);
                rawCoord.y = (rawCoord.y % int(dim) + int(dim)) % int(dim);
                foundVirtX = uint(rawCoord.x);
                foundVirtY = uint(rawCoord.y);
                break;
            }
        }
        if (foundView != 0xFFFFFFFFu) {
            break;
        }
    }
    if (foundView == 0xFFFFFFFFu) {
        return;
    }

    VSMViewDesc view = g_VSMViews[foundView];
    uint dim = max(1u, view.TableLayoutAndFlags.y);
    float2 vsmUV = (float2(foundVirtX, foundVirtY) * float(pageSize) + float2(localPx) + 0.5) / float(dim * pageSize);
    float2 ndcXY = float2(vsmUV.x * 2.0 - 1.0, 1.0 - vsmUV.y * 2.0);

    // Reconstruct light ray (Reversed-Z near depth = 1.0 to far depth = 0.0) in ViewOriginD-relative world space
    float4 pNearH = mul(u_Shadow.InvLightClipToWorld[foundView], float4(ndcXY, 1.0, 1.0));
    float4 pFarH  = mul(u_Shadow.InvLightClipToWorld[foundView], float4(ndcXY, 0.0, 1.0));
    float3 pNear = pNearH.xyz / (abs(pNearH.w) > 1e-6 ? pNearH.w : 1e-6);
    float3 pFar  = pFarH.xyz  / (abs(pFarH.w) > 1e-6 ? pFarH.w  : 1e-6);

    float minWorldY = u_Shadow.HeightAndSpacing.x + u_Shadow.HeightAndSpacing.y - 4.0;
    float maxWorldY = u_Shadow.HeightAndSpacing.x + u_Shadow.HeightAndSpacing.z + 4.0;
    float rayDy = pFar.y - pNear.y;
    if (abs(rayDy) < 1e-5) {
        return;
    }

    float t0 = saturate((maxWorldY - pNear.y) / rayDy);
    float t1 = saturate((minWorldY - pNear.y) / rayDy);
    float tMin = min(t0, t1);
    float tMax = max(t0, t1);
    if (tMax <= tMin) {
        return;
    }

    uint steps = clamp(u_Shadow.DirtyTileCountAndPad.y, 4u, 16u);
    float dt = (tMax - tMin) / float(steps);
    float tPrev = tMin;
    float prevDiff = (lerp(pNear, pFar, tPrev).y) - SampleTerrainHeightShadow(lerp(pNear, pFar, tPrev).xz);
    bool hit = (prevDiff <= 0.0);
    float tHit = tPrev;

    for (uint s = 1u; s <= steps && !hit; ++s) {
        float tCurr = tMin + dt * float(s);
        float3 pCurr = lerp(pNear, pFar, tCurr);
        float hCurr = SampleTerrainHeightShadow(pCurr.xz);
        float diff = pCurr.y - hCurr;
        if (diff <= 0.0) {
            float frac = prevDiff / max(1e-5, prevDiff - diff);
            tHit = lerp(tPrev, tCurr, saturate(frac));
            hit = true;
            break;
        }
        tPrev = tCurr;
        prevDiff = diff;
    }
    if (!hit) {
        return;
    }

    float3 hitPos = lerp(pNear, pFar, tHit);
    if (!KiteTerrainIsInAtlasBounds(hitPos.xz, u_Shadow.AtlasOriginAndInvSpanXZ)) {
        return;
    }
    if ((u_Shadow.VSMConfig.w & KITE_TERRAIN_CLIPMAP_FLAG_HAS_HOLES) != 0u) {
        float2 huv = KiteTerrainWorldXZToAtlasUV(hitPos.xz, u_Shadow.AtlasOriginAndInvSpanXZ, u_Shadow.AtlasSpanAndTexelXZ);
        if (g_HoleMask.SampleLevel(g_PointClamp, huv, 0.0).r > 0.5) {
            return;
        }
    }

    float4 clipHit = mul(view.LightViewProjection, float4(hitPos, 1.0));
    float depthZO = clipHit.z / max(abs(clipHit.w), 1e-6);
    if (depthZO <= 0.0 || depthZO >= 1.0) {
        return;
    }

    uint2 physPx = uint2(physTileX, physTileY) * pageSize + localPx;
    uint dummyPrev = 0u;
    InterlockedMax(u_VSMPhysicalShadowPages[physPx], asuint(depthZO), dummyPrev);
}

[numthreads(8, 8, 1)]
void CSBuildTerrainRTProxy(uint3 dtid : SV_DispatchThreadID) {
    uint gridDim = max(2u, uint(u_Shadow.RTProxyCenterAndRadius.w));
    if (dtid.x >= gridDim || dtid.y >= gridDim) {
        return;
    }

    float2 uv = float2(dtid.xy) / float(gridDim - 1u);
    float2 relXZ = u_Shadow.RTProxyCenterAndRadius.xy + (uv * 2.0 - 1.0) * u_Shadow.RTProxyCenterAndRadius.z;
    float2 clampedXZ = clamp(
        relXZ,
        u_Shadow.AtlasOriginAndInvSpanXZ.xy,
        u_Shadow.AtlasOriginAndInvSpanXZ.xy + u_Shadow.AtlasSpanAndTexelXZ.xy);
    float y = SampleTerrainHeightShadow(clampedXZ);

    uint idx = dtid.y * gridDim + dtid.x;
    u_RTProxyVertices[idx] = float3(clampedXZ.x, y, clampedXZ.y);
}
