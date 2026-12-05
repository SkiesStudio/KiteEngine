// =============================================================================
// VSMMarkPages.hlsl - Cluster-DAG Virtual Shadow Map Depth Page Marking
// Dual-compiled HLSL 2021 (DXIL 6.0 & SPIR-V 1.3) for Milestone 29 (M29-A1.2).
// =============================================================================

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
    uint4    PoolBudgetParams;         // x = maxPhysicalPages, y = localViewStart, z = pageTableEntryCount, w = flags
};

cbuffer VSMMarkPagesCB : register(b0, space0) {
    VSMMarkPagesConstants u_VSMMark;
};

Texture2D<float>            g_SceneDepth      : register(t0, space2);
StructuredBuffer<VSMViewDesc> g_VSMViews      : register(t1, space2);
RWStructuredBuffer<uint>    g_VSMPageRequests : register(u2, space2);
RWStructuredBuffer<uint>    g_VSMMarkStats    : register(u3, space2); // [0]=dirMarked, [1]=localMarked, [2]=validDepthPixels, [3]=reserved

int PositiveMod(int value, int modulus) {
    int m = value % modulus;
    return (m < 0) ? (m + modulus) : m;
}

void MarkPageEntry(uint entryIndex, uint counterSlot) {
    uint prev = 0u;
    InterlockedOr(g_VSMPageRequests[entryIndex], VSM_PAGE_FLAG_REQUESTED, prev);
    if ((prev & VSM_PAGE_FLAG_REQUESTED) == 0u) {
        InterlockedAdd(g_VSMMarkStats[counterSlot], 1u);
    }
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

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    uint width = u_VSMMark.ViewportAndCounts.x;
    uint height = u_VSMMark.ViewportAndCounts.y;
    if (dtid.x >= width || dtid.y >= height) {
        return;
    }

    uint totalViews = u_VSMMark.ViewportAndCounts.w;
    if (totalViews == 0u) {
        return;
    }

    int2 px = int2(dtid.xy);
    float depth = g_SceneDepth.Load(int3(px, 0));
    if (!isfinite(depth) || depth <= 0.0 || depth >= 0.999999) {
        return;
    }

    float2 pxCenter = float2(dtid.xy) + 0.5;
    float ndcX = (pxCenter.x / float(width)) * 2.0 - 1.0;
    float ndcY = 1.0 - (pxCenter.y / float(height)) * 2.0;
    float4 clipH = mul(u_VSMMark.InvViewProjectionZO, float4(ndcX, ndcY, depth, 1.0));
    if (abs(clipH.w) <= 1e-6) {
        return;
    }
    float3 worldPos = clipH.xyz / clipH.w;
    InterlockedAdd(g_VSMMarkStats[2], 1u);

    uint dirCount = u_VSMMark.ViewportAndCounts.z;

    // 1. Mark finest containing directional clipmap page
    for (uint c = 0u; c < dirCount; ++c) {
        VSMViewDesc v = g_VSMViews[c];
        uint dim = v.TableLayoutAndFlags.y;
        if (dim == 0u || (v.TableLayoutAndFlags.w & 1u) == 0u) {
            continue;
        }
        float4 lightClip = mul(v.LightViewProjection, float4(worldPos, 1.0));
        if (abs(lightClip.w) <= 1e-6) {
            continue;
        }
        float3 lightNdc = lightClip.xyz / lightClip.w;
        if (lightNdc.x < -1.0 || lightNdc.x > 1.0 ||
            lightNdc.y < -1.0 || lightNdc.y > 1.0 ||
            lightNdc.z < 0.0 || lightNdc.z > 1.0) {
            continue;
        }
        float2 uv = float2(lightNdc.x * 0.5 + 0.5, 0.5 - lightNdc.y * 0.5);
        int pageX = clamp(int(floor(uv.x * float(dim))), 0, int(dim) - 1);
        int pageY = clamp(int(floor(uv.y * float(dim))), 0, int(dim) - 1);
        int tx = PositiveMod(pageX + v.ToroidalPageOffset.x, int(dim));
        int ty = PositiveMod(pageY + v.ToroidalPageOffset.y, int(dim));
        uint entryIdx = v.TableLayoutAndFlags.x + uint(ty) * dim + uint(tx);
        if (entryIdx < u_VSMMark.PoolBudgetParams.z) {
            MarkPageEntry(entryIdx, 0u);
        }
        break;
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
