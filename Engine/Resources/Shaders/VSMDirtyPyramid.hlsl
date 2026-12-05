// =============================================================================
// VSMDirtyPyramid.hlsl - 7-Level Hierarchical Dirty-Page Flag Pyramid (M29-B1.2)
// Dual-compiled HLSL 2021 (DXIL 6.0 & SPIR-V 1.3).
// Builds unwrapped [0..127] mip 0 from toroidal/local g_VSMVirtualPageTable and
// reduces 128x128 -> 1x1 via bitwise/logical OR for O(1) cluster cull rejection.
// =============================================================================

#define VSM_DIRTY_PYRAMID_ENTRIES_PER_VIEW 21845u
#define VSM_DIRTY_PYRAMID_MIP7_OFFSET      21844u
#define VSM_VIEW_FLAG_ACTIVE               0x00000001u
#define VSM_PAGE_FLAG_MAPPED               0x00001000u
#define VSM_PAGE_FLAG_DIRTY                0x00004000u

struct VSMViewDesc {
    float4x4 LightViewProjection;
    float4x4 LightView;
    float4   LightPositionOrDir;
    int4     ToroidalPageOffset;
    uint4    TableLayoutAndFlags;
    float4   ProjectionParams;
};

struct VSMDirtyPyramidConstants {
    uint ViewCount;
    uint SrcMipOffset;
    uint DstMipOffset;
    uint DstDim;
};

#if defined(__spirv__)
[[vk::push_constant]]
VSMDirtyPyramidConstants u_VSMDirty;
#else
cbuffer VSMDirtyPyramidCB : register(b0, space0) {
    VSMDirtyPyramidConstants u_VSMDirty;
};
#endif

StructuredBuffer<VSMViewDesc> g_VSMViews            : register(t0, space2);
StructuredBuffer<uint>        g_VSMVirtualPageTable : register(t1, space2);
RWStructuredBuffer<uint>      u_VSMDirtyPyramid     : register(u2, space2);

int PositiveMod(int value, int modulus) {
    int m = value % modulus;
    return (m < 0) ? (m + modulus) : m;
}

[numthreads(8, 8, 1)]
void CSBuildDirtyMip0(uint3 dtid : SV_DispatchThreadID) {
    uint viewIdx = dtid.z;
    if (viewIdx >= u_VSMDirty.ViewCount || dtid.x >= 128u || dtid.y >= 128u) {
        return;
    }

    uint baseOut = viewIdx * VSM_DIRTY_PYRAMID_ENTRIES_PER_VIEW;
    uint outIdx = baseOut + dtid.y * 128u + dtid.x;

    VSMViewDesc v = g_VSMViews[viewIdx];
    uint dim = v.TableLayoutAndFlags.y;
    bool active = (v.TableLayoutAndFlags.w & VSM_VIEW_FLAG_ACTIVE) != 0u;
    if (!active || dim == 0u || dtid.x >= dim || dtid.y >= dim) {
        u_VSMDirtyPyramid[outIdx] = 0u;
        return;
    }

    uint tx = dtid.x;
    uint ty = dtid.y;
    if (v.TableLayoutAndFlags.z == 0u) {
        tx = uint(PositiveMod(int(dtid.x) + v.ToroidalPageOffset.x, int(dim)));
        ty = uint(PositiveMod(int(dtid.y) + v.ToroidalPageOffset.y, int(dim)));
    }

    uint tableIdx = v.TableLayoutAndFlags.x + ty * dim + tx;
    uint entry = g_VSMVirtualPageTable[tableIdx];
    uint dirty = ((entry & VSM_PAGE_FLAG_MAPPED) != 0u && (entry & VSM_PAGE_FLAG_DIRTY) != 0u) ? 1u : 0u;
    u_VSMDirtyPyramid[outIdx] = dirty;
}

[numthreads(8, 8, 1)]
void CSReduceDirtyMip(uint3 dtid : SV_DispatchThreadID) {
    uint viewIdx = dtid.z;
    uint dstDim = max(u_VSMDirty.DstDim, 1u);
    if (viewIdx >= u_VSMDirty.ViewCount || dtid.x >= dstDim || dtid.y >= dstDim) {
        return;
    }

    uint srcDim = dstDim * 2u;
    uint baseOut = viewIdx * VSM_DIRTY_PYRAMID_ENTRIES_PER_VIEW;
    uint srcBase = baseOut + u_VSMDirty.SrcMipOffset;
    uint dstBase = baseOut + u_VSMDirty.DstMipOffset;

    uint sx = dtid.x * 2u;
    uint sy = dtid.y * 2u;
    uint c00 = u_VSMDirtyPyramid[srcBase + sy * srcDim + sx];
    uint c10 = u_VSMDirtyPyramid[srcBase + sy * srcDim + (sx + 1u)];
    uint c01 = u_VSMDirtyPyramid[srcBase + (sy + 1u) * srcDim + sx];
    uint c11 = u_VSMDirtyPyramid[srcBase + (sy + 1u) * srcDim + (sx + 1u)];
    u_VSMDirtyPyramid[dstBase + dtid.y * dstDim + dtid.x] = (c00 | c10 | c01 | c11) != 0u ? 1u : 0u;
}
