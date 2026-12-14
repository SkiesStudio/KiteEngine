// =============================================================================
// VSMMarkPages.hlsl - Cluster-DAG Virtual Shadow Map Depth Page Marking & Clear
// Dual-compiled HLSL 2021 (DXIL 6.0 & SPIR-V 1.3) for Milestone 29 (M29-A1.2/B1.1).
// =============================================================================

#include "KiteDepthCommon.hlsli"

#ifdef KITE_VSM_CLEAR_TILES

struct VSMClearTilesConstants {
    uint DirtyTileCount;
    uint TilesPerAxis;
    uint PageSizeTexels;
    uint ClearValue;
};

#if defined(__spirv__)
[[vk::push_constant]]
VSMClearTilesConstants u_VSMClear;
#else
cbuffer VSMClearTilesCB : register(b0, space0) {
    VSMClearTilesConstants u_VSMClear;
};
#endif

StructuredBuffer<uint> g_DirtyTileList : register(t0, space2);
#if defined(__spirv__)
[[vk::image_format("r32ui")]]
#endif
RWTexture2D<uint>      u_VSMPhysicalShadowPages : register(u1, space2);

[numthreads(8, 8, 1)]
void CSClearDirtyTiles(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.z >= u_VSMClear.DirtyTileCount) {
        return;
    }
    uint pageSize = max(u_VSMClear.PageSizeTexels, 1u);
    if (dtid.x >= pageSize || dtid.y >= pageSize) {
        return;
    }
    uint tilesPerAxis = max(u_VSMClear.TilesPerAxis, 1u);
    uint physicalTileIndex = g_DirtyTileList[dtid.z];
    uint tileX = physicalTileIndex % tilesPerAxis;
    uint tileY = physicalTileIndex / tilesPerAxis;
    uint2 physCoord = uint2(tileX * pageSize + dtid.x, tileY * pageSize + dtid.y);
    u_VSMPhysicalShadowPages[physCoord] = u_VSMClear.ClearValue;
}

#else // !KITE_VSM_CLEAR_TILES

#define VSM_PAGE_FLAG_REQUESTED 0x00002000u

struct VSMViewDesc {
    float4x4 LightViewProjection;
    float4x4 LightView;
    float4   LightPositionOrDir;   // xyz = pos (local) or dir (directional), w = range/extent
    int4     ToroidalPageOffset;   // xy = toroidal offset, z = mip tier, w = clipmap/light index
    uint4    TableLayoutAndFlags;  // x = pageTableBaseOffset, y = pageTableDim, z = viewType, w = viewFlags
    float4   ProjectionParams;     // x = texelWorldSize, y = nearClip, z = farClip, w = normalBiasScale
};

struct VSMMarkPagesConstants {
    float4x4 InvViewProjectionZO;
    float4   CameraPositionAndMaxDist; // xyz = camera world pos, w = max shadow dist
    uint4    ViewportAndCounts;        // x = width, y = height, z = directionalViewCount, w = totalViewCount
    float4   ClipmapParams;            // x = clipmap0Extent, y = scaleRatio, z = nearClip, w = farClip
    uint4    PoolBudgetParams;         // x = maxPhysicalPages, y = localViewStart, z = pageTableEntryCount, w = dirtyTileCount
};

cbuffer VSMMarkPagesCB : register(b0, space0) {
    VSMMarkPagesConstants u_VSMMark;
};

Texture2D<float>              g_SceneDepth      : register(t0, space2);
StructuredBuffer<VSMViewDesc> g_VSMViews        : register(t1, space2);
RWStructuredBuffer<uint>      g_VSMPageRequests : register(u2, space2);
RWStructuredBuffer<uint>      g_VSMMarkStats    : register(u3, space2); // [0]=dirMarked, [1]=localMarked, [2]=validDepthPixels, [3]=reserved

int PositiveMod(int value, int modulus) {
    int m = value % modulus;
    return (m < 0) ? (m + modulus) : m;
}

void MarkPageEntry(uint entryIndex, uint counterSlot) {
    if ((g_VSMPageRequests[entryIndex] & VSM_PAGE_FLAG_REQUESTED) != 0u) {
        return;
    }
    uint prev = 0u;
    InterlockedOr(g_VSMPageRequests[entryIndex], VSM_PAGE_FLAG_REQUESTED, prev);
    if ((prev & VSM_PAGE_FLAG_REQUESTED) == 0u) {
        InterlockedAdd(g_VSMMarkStats[counterSlot], 1u);
    }
}

bool MarkDirectionalClipmapPage(uint clipIdx, float3 worldPos, out float2 outUV) {
    outUV = float2(0.0, 0.0);
    VSMViewDesc v = g_VSMViews[clipIdx];
    uint dim = v.TableLayoutAndFlags.y;
    if (dim == 0u || (v.TableLayoutAndFlags.w & 1u) == 0u) {
        return false;
    }
    float4 lightClip = mul(v.LightViewProjection, float4(worldPos, 1.0));
    if (abs(lightClip.w) <= 1e-6) {
        return false;
    }
    float3 lightNdc = lightClip.xyz / lightClip.w;
    if (lightNdc.x < -1.0 || lightNdc.x > 1.0 ||
        lightNdc.y < -1.0 || lightNdc.y > 1.0 ||
        lightNdc.z < 0.0 || lightNdc.z > 1.0) {
        return false;
    }
    outUV = float2(lightNdc.x * 0.5 + 0.5, 0.5 - lightNdc.y * 0.5);
    int pageX = clamp(int(floor(outUV.x * float(dim))), 0, int(dim) - 1);
    int pageY = clamp(int(floor(outUV.y * float(dim))), 0, int(dim) - 1);
    int tx = PositiveMod(pageX + v.ToroidalPageOffset.x, int(dim));
    int ty = PositiveMod(pageY + v.ToroidalPageOffset.y, int(dim));
    uint entryIdx = v.TableLayoutAndFlags.x + uint(ty) * dim + uint(tx);
    if (entryIdx < u_VSMMark.PoolBudgetParams.z) {
        MarkPageEntry(entryIdx, 0u);
    }
    return true;
}

[numthreads(64, 1, 1)]
void CSClearRequests(uint3 dtid : SV_DispatchThreadID) {
    uint entryCount = u_VSMMark.PoolBudgetParams.z;
    if (dtid.x < entryCount) {
        g_VSMPageRequests[dtid.x] = 0u;
    }
    if (dtid.x < 4u) {
        g_VSMMarkStats[dtid.x] = 0u;
    }
}

groupshared uint gs_ValidDepthCount;

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID, uint gtid : SV_GroupIndex) {
    if (gtid == 0u) {
        gs_ValidDepthCount = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    uint width = u_VSMMark.ViewportAndCounts.x;
    uint height = u_VSMMark.ViewportAndCounts.y;
    uint totalViews = u_VSMMark.ViewportAndCounts.w;
    bool active = (dtid.x < width && dtid.y < height && totalViews > 0u);

    float depth = 0.0;
    if (active) {
        int2 px = int2(dtid.xy);
        depth = g_SceneDepth.Load(int3(px, 0));
        active = KiteIsValidSceneDepth(depth);
    }

    float3 worldPos = float3(0.0, 0.0, 0.0);
    float pixelWorldFootprint = 0.0;
    if (active) {
        float2 pxCenter = float2(dtid.xy) + 0.5;
        float ndcX = (pxCenter.x / float(width)) * 2.0 - 1.0;
        float ndcY = 1.0 - (pxCenter.y / float(height)) * 2.0;
        float4 clipH = mul(u_VSMMark.InvViewProjectionZO, float4(ndcX, ndcY, depth, 1.0));
        if (abs(clipH.w) <= 1e-6) {
            active = false;
        } else {
            worldPos = clipH.xyz / clipH.w;
            // Approximate view-plane world footprint of 1 screen pixel at this depth so
            // coarse viewports / distant surfaces naturally select an appropriately sized clipmap.
            float ndcXRight = ((pxCenter.x + 1.0) / float(width)) * 2.0 - 1.0;
            float4 clipRight = mul(u_VSMMark.InvViewProjectionZO, float4(ndcXRight, ndcY, depth, 1.0));
            float3 worldRight = (abs(clipRight.w) > 1e-6) ? (clipRight.xyz / clipRight.w) : worldPos;
            pixelWorldFootprint = length(worldRight - worldPos);
            InterlockedAdd(gs_ValidDepthCount, 1u);
        }
    }

    GroupMemoryBarrierWithGroupSync();
    if (gtid == 0u && gs_ValidDepthCount > 0u) {
        InterlockedAdd(g_VSMMarkStats[2], gs_ValidDepthCount);
    }
    if (!active) {
        return;
    }

    uint dirCount = u_VSMMark.ViewportAndCounts.z;
    float transBand = clamp(float(u_VSMMark.PoolBudgetParams.w & 0xFFFFu) * 0.001, 0.0, 0.25);
    bool requestCoarseBackup = (u_VSMMark.PoolBudgetParams.w & 0x00010000u) != 0u;
    uint dirBias = (u_VSMMark.PoolBudgetParams.w >> 17u) & 0x7u;
    // At dirBias=0, 1.5x keeps close-up shadows crisp; each +1 bias halves threshold (shifting pixels
    // to the next coarser directional clipmap -> ~4x fewer pages per step under pool pressure).
    float dirTexelScale = 1.5 / float(1u << min(dirBias, 4u));
    float maxShadowDist = u_VSMMark.CameraPositionAndMaxDist.w;
    float camDist = length(worldPos - u_VSMMark.CameraPositionAndMaxDist.xyz);

    // 1. Mark finest directional clipmap page matching pixel footprint within MaxShadowDistance
    if (maxShadowDist <= 0.0 || camDist <= maxShadowDist * 1.05) {
        for (uint c = 0u; c < dirCount; ++c) {
            VSMViewDesc v = g_VSMViews[c];
            if ((c + 1u) < dirCount && (v.ProjectionParams.x * dirTexelScale) < pixelWorldFootprint) {
                continue;
            }
            float2 uv;
            if (!MarkDirectionalClipmapPage(c, worldPos, uv)) {
                continue;
            }
            float edgeDist = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
            if ((c + 1u) < dirCount && transBand > 0.015 && edgeDist < transBand) {
                float2 dummyUV;
                MarkDirectionalClipmapPage(c + 1u, worldPos, dummyUV);
            }
            if (requestCoarseBackup && (c + 1u) < dirCount) {
                float2 coarseUV;
                MarkDirectionalClipmapPage(dirCount - 1u, worldPos, coarseUV);
            }
            break;
        }
    }

    // 2. Mark active local light views (spot & point faces) whose frustum contains worldPos
    for (uint li = dirCount; li < totalViews; ++li) {
        VSMViewDesc v = g_VSMViews[li];
        uint dim = v.TableLayoutAndFlags.y;
        if (dim == 0u || (v.TableLayoutAndFlags.w & 1u) == 0u) {
            continue;
        }
        float3 toPixel = worldPos - v.LightPositionOrDir.xyz;
        float maxRange = v.LightPositionOrDir.w;
        if (dot(toPixel, toPixel) > maxRange * maxRange) {
            continue;
        }
        float4 lightClip = mul(v.LightViewProjection, float4(worldPos, 1.0));
        if (lightClip.w <= 1e-5) {
            continue;
        }
        float3 lightNdc = lightClip.xyz / lightClip.w;
        if (lightNdc.x < -1.0 || lightNdc.x > 1.0 ||
            lightNdc.y < -1.0 || lightNdc.y > 1.0 ||
            lightNdc.z < 0.0 || lightNdc.z > 1.0) {
            continue;
        }
        float2 uv = float2(lightNdc.x * 0.5 + 0.5, 0.5 - lightNdc.y * 0.5);
        uint pageX = uint(clamp(int(floor(uv.x * float(dim))), 0, int(dim) - 1));
        uint pageY = uint(clamp(int(floor(uv.y * float(dim))), 0, int(dim) - 1));
        uint entryIdx = v.TableLayoutAndFlags.x + pageY * dim + pageX;
        if (entryIdx < u_VSMMark.PoolBudgetParams.z) {
            MarkPageEntry(entryIdx, 1u);
        }
    }
}

#endif // !KITE_VSM_CLEAR_TILES
