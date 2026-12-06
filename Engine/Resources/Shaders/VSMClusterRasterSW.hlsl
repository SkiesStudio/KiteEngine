// =============================================================================
// VSMClusterRasterSW.hlsl - 32-Bit InterlockedMin Compute SW VSM Shadow Rasterizer
// Dual-compiled HLSL 2021 (DXIL 6.0 & SPIR-V 1.3) for Milestone 29 (M29-B2.2a/b).
// Rasterizes binned micro-clusters directly into dirty 128x128 R32_UINT physical tiles
// and (under KITE_VSM_FINALIZE_PAGE_TABLE) finalizes Dirty -> Valid page-table bits.
// =============================================================================

#ifdef KITE_VSM_FINALIZE_PAGE_TABLE

struct VSMFinalizePageTablePush {
    uint EntryCount;
    uint ValidBit;
    uint DirtyBit;
    uint Pad0;
};

#if defined(__spirv__)
[[vk::push_constant]]
VSMFinalizePageTablePush g_VSMFinalizePush;
#define u_FinPush g_VSMFinalizePush
#else
cbuffer VSMFinalizePageTablePushCB : register(b0, space0) {
    VSMFinalizePageTablePush u_FinPush;
};
#endif

RWStructuredBuffer<uint> u_VirtualPageTable : register(u0, space2);

[numthreads(64, 1, 1)]
void CSFinalizePageTable(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= u_FinPush.EntryCount) {
        return;
    }
    uint entry = u_VirtualPageTable[dtid.x];
    if ((entry & u_FinPush.DirtyBit) != 0u) {
        u_VirtualPageTable[dtid.x] = (entry & ~u_FinPush.DirtyBit) | u_FinPush.ValidBit;
    }
}

#else // !KITE_VSM_FINALIZE_PAGE_TABLE

#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"

#define VSM_SW_MAX_VERTS  64u
#define VSM_SW_MAX_TRIS   126u
#define VSM_SW_HASH_SLOTS 128u

struct VSMViewDesc {
    float4x4 LightViewProjection;
    float4x4 LightView;
    float4   LightPositionOrDir;
    int4     ToroidalPageOffset;
    uint4    TableLayoutAndFlags;
    float4   ProjectionParams;
};

struct VSMTileBinRecord {
    uint ClusterIndex;
    uint VSMViewIndex;
    uint VirtualPageCoordPacked;
    uint PhysicalTileCoordPacked;
};

struct VSMSWRasterPushConstants {
    uint PoolDim;
    uint PageSizeTexels;
    uint TilesPerAxis;
    uint MaxSWBins;
};

#if defined(__spirv__)
[[vk::push_constant]]
VSMSWRasterPushConstants g_VSMSWPush;
#define u_SWRast g_VSMSWPush
#else
cbuffer VSMSWRasterPushCB : register(b0, space0) {
    VSMSWRasterPushConstants u_SWRast;
};
#endif

#if defined(__spirv__)
[[vk::image_format("r32ui")]]
#endif
RWTexture2D<uint>                     u_VSMPhysicalShadowPages : register(u0, space2);
StructuredBuffer<VSMViewDesc>         g_VSMViews               : register(t1, space2);
StructuredBuffer<VSMTileBinRecord>    g_VSMSWQueue             : register(t2, space2);
StructuredBuffer<GPUSelectedCluster>  g_VSMSelectedClusters    : register(t3, space2);

StructuredBuffer<GPUInstanceData>     g_Instances              : register(t0, space8);
ByteAddressBuffer                     g_GeometryArena          : register(t1, space8);
ByteAddressBuffer                     g_DeformedArena          : register(t2, space8);
ByteAddressBuffer                     g_VGPagePool             : register(t3, space8);

groupshared uint   gs_HashKey[VSM_SW_HASH_SLOTS];
groupshared uint   gs_HashVal[VSM_SW_HASH_SLOTS];
groupshared uint   gs_UniqueVertGlobalIdx[VSM_SW_MAX_VERTS];
groupshared uint   gs_UniqueVertCount;
groupshared uint   gs_Overflow;
groupshared uint3  gs_TriLocalIndices[VSM_SW_MAX_TRIS];
groupshared float4 gs_ClipPos[VSM_SW_MAX_VERTS];

uint VSMSWInsertUniqueVertex(uint globalVertIdx) {
    uint h = (globalVertIdx * 2654435761u) & (VSM_SW_HASH_SLOTS - 1u);
    [loop]
    for (uint step = 0u; step < VSM_SW_HASH_SLOTS; ++step) {
        uint slot = (h + step) & (VSM_SW_HASH_SLOTS - 1u);
        uint prev = 0xFFFFFFFFu;
        InterlockedCompareExchange(gs_HashKey[slot], 0xFFFFFFFFu, globalVertIdx, prev);
        if (prev == 0xFFFFFFFFu || prev == globalVertIdx) {
            return slot;
        }
    }
    return 0u;
}

uint VSMSWLookupLocalVertex(uint globalVertIdx) {
    uint h = (globalVertIdx * 2654435761u) & (VSM_SW_HASH_SLOTS - 1u);
    [loop]
    for (uint step = 0u; step < VSM_SW_HASH_SLOTS; ++step) {
        uint slot = (h + step) & (VSM_SW_HASH_SLOTS - 1u);
        if (gs_HashKey[slot] == globalVertIdx) {
            return min(gs_HashVal[slot], VSM_SW_MAX_VERTS - 1u);
        }
    }
    return 0u;
}

[numthreads(128, 1, 1)]
void CSRasterSW(uint3 gid : SV_GroupID, uint gtid : SV_GroupThreadID) {
    uint binIdx = gid.x;
    if (binIdx >= u_SWRast.MaxSWBins) {
        return;
    }

    VSMTileBinRecord bin = g_VSMSWQueue[binIdx];
    GPUSelectedCluster sc = g_VSMSelectedClusters[bin.ClusterIndex];
    VSMViewDesc view = g_VSMViews[bin.VSMViewIndex];
    GPUInstanceData inst = g_Instances[sc.InstanceIndex];

    uint pageSize = max(u_SWRast.PageSizeTexels, 1u);
    uint pageX = bin.VirtualPageCoordPacked & 0xFFFFu;
    uint pageY = (bin.VirtualPageCoordPacked >> 16u) & 0xFFFFu;
    uint tileX = bin.PhysicalTileCoordPacked & 0xFFFFu;
    uint tileY = (bin.PhysicalTileCoordPacked >> 16u) & 0xFFFFu;
    uint2 physTileOrigin = uint2(tileX * pageSize, tileY * pageSize);
    float dimF = float(max(view.TableLayoutAndFlags.y, 1u));

    uint triCount = 0u;
    bool isDeformed = (sc.Flags & KITE_SELECTED_CLUSTER_DEFORMED_ARENA) != 0u;
    bool isVPAG = !isDeformed && ((sc.Flags & KITE_SELECTED_CLUSTER_VPAG_PAGE_POOL) != 0u);
    bool isQuantized = !isDeformed && !isVPAG && ((sc.Flags & KITE_SELECTED_CLUSTER_QUANTIZED_CDAG) != 0u);

    if (gtid == 0u) {
        gs_Overflow = 0u;
    }
    if (!isQuantized && !isVPAG) {
        gs_HashKey[gtid] = 0xFFFFFFFFu;
        gs_HashVal[gtid] = 0u;
        if (gtid == 0u) {
            gs_UniqueVertCount = 0u;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (isVPAG) {
        KiteVirtualGeometryPageHeader ph =
            KiteLoadVirtualGeometryPageHeader(g_VGPagePool, sc.FirstIndex);
        if (ph.Magic == KITE_VPAG_MAGIC &&
            sc.ClusterIndex < ph.ClusterCount) {
            KiteQuantizedClusterHeader qCluster = KiteLoadQuantizedClusterHeader(
                g_VGPagePool, sc.FirstIndex, ph.QuantizedHeadersByteOffset, sc.ClusterIndex);
            triCount = min(qCluster.TriangleCount, VSM_SW_MAX_TRIS);
            uint qVertCount = min(qCluster.VertexCount, VSM_SW_MAX_VERTS);
            if (gtid < triCount) {
                gs_TriLocalIndices[gtid] = KiteLoadClusterLocalTriangleIndices(
                    g_VGPagePool, sc.FirstIndex, qCluster, gtid);
            }
            if (gtid < qVertCount) {
                float3 qPos = KiteDecodeQuantizedClusterPosition(
                    g_VGPagePool, sc.FirstIndex, qCluster, gtid);
                float4 wp = KiteInstanceTransformPoint(inst, qPos);
                gs_ClipPos[gtid] = mul(view.LightViewProjection, wp);
            }
        }
        GroupMemoryBarrierWithGroupSync();
    } else if (isQuantized) {
        KiteQuantizedClusterPayloadHeader qPayload =
            KiteLoadQuantizedClusterPayloadHeader(g_GeometryArena, sc.FirstIndex);
        if (qPayload.Magic == KITE_CDGQ_MAGIC &&
            qPayload.Version == KITE_CDGQ_VERSION &&
            sc.ClusterIndex < qPayload.NodeCount) {
            KiteQuantizedClusterHeader qCluster = KiteLoadQuantizedClusterHeader(
                g_GeometryArena, sc.FirstIndex, qPayload.HeadersByteOffset, sc.ClusterIndex);
            triCount = min(qCluster.TriangleCount, VSM_SW_MAX_TRIS);
            uint qVertCount = min(qCluster.VertexCount, VSM_SW_MAX_VERTS);
            if (gtid < triCount) {
                gs_TriLocalIndices[gtid] = KiteLoadClusterLocalTriangleIndices(
                    g_GeometryArena, sc.FirstIndex, qCluster, gtid);
            }
            if (gtid < qVertCount) {
                float3 qPos = KiteDecodeQuantizedClusterPosition(
                    g_GeometryArena, sc.FirstIndex, qCluster, gtid);
                float4 wp = KiteInstanceTransformPoint(inst, qPos);
                gs_ClipPos[gtid] = mul(view.LightViewProjection, wp);
            }
        }
        GroupMemoryBarrierWithGroupSync();
    } else {
        triCount = min(sc.IndexCount / 3u, VSM_SW_MAX_TRIS);
        uint3 triGlobal = uint3(0u, 0u, 0u);
        if (gtid < triCount) {
            uint idxByte = (sc.FirstIndex + gtid * 3u) * 4u;
            uint3 triIdx = isDeformed ? g_DeformedArena.Load3(idxByte) : g_GeometryArena.Load3(idxByte);
            triGlobal = uint3(
                uint(max(0, sc.BaseVertex + int(triIdx.x))),
                uint(max(0, sc.BaseVertex + int(triIdx.y))),
                uint(max(0, sc.BaseVertex + int(triIdx.z))));
            VSMSWInsertUniqueVertex(triGlobal.x);
            VSMSWInsertUniqueVertex(triGlobal.y);
            VSMSWInsertUniqueVertex(triGlobal.z);
        }
        GroupMemoryBarrierWithGroupSync();

        if (gs_HashKey[gtid] != 0xFFFFFFFFu) {
            uint localV = 0u;
            InterlockedAdd(gs_UniqueVertCount, 1u, localV);
            if (localV < VSM_SW_MAX_VERTS) {
                gs_HashVal[gtid] = localV;
                gs_UniqueVertGlobalIdx[localV] = gs_HashKey[gtid];
            } else {
                gs_Overflow = 1u;
            }
        }
        GroupMemoryBarrierWithGroupSync();

        uint uniqueVertCount = min(gs_UniqueVertCount, VSM_SW_MAX_VERTS);
        if (gtid < triCount && gs_Overflow == 0u) {
            gs_TriLocalIndices[gtid] = uint3(
                VSMSWLookupLocalVertex(triGlobal.x),
                VSMSWLookupLocalVertex(triGlobal.y),
                VSMSWLookupLocalVertex(triGlobal.z));
        }
        if (gtid < uniqueVertCount && gs_Overflow == 0u) {
            uint posByte = gs_UniqueVertGlobalIdx[gtid] * 64u;
            float3 localPos = asfloat(isDeformed ? g_DeformedArena.Load3(posByte) : g_GeometryArena.Load3(posByte));
            float4 wp = KiteInstanceTransformPoint(inst, localPos);
            gs_ClipPos[gtid] = mul(view.LightViewProjection, wp);
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (gs_Overflow != 0u || triCount == 0u || gtid >= triCount) {
        return;
    }

    uint cullMode = (inst.MaterialAndFlags.y >> 24u) & 0xFFu;
    if ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_TWO_SIDED) != 0u) {
        cullMode = 2u;
    }
    float det3 = dot(cross(inst.WorldCol0.xyz, inst.WorldCol1.xyz), inst.WorldCol2.xyz);
    bool reverseWinding = (det3 < 0.0);

    {
        uint3 l = gs_TriLocalIndices[gtid];
        float4 c0 = gs_ClipPos[l.x];
        float4 c1 = gs_ClipPos[l.y];
        float4 c2 = gs_ClipPos[l.z];
        if (c0.w <= 1e-5 || c1.w <= 1e-5 || c2.w <= 1e-5) {
            return;
        }
        if (c0.z < 0.0 && c1.z < 0.0 && c2.z < 0.0) {
            return;
        }
        if (c0.z > c0.w && c1.z > c1.w && c2.z > c2.w) {
            return;
        }

        float3 n0 = c0.xyz / c0.w;
        float3 n1 = c1.xyz / c1.w;
        float3 n2 = c2.xyz / c2.w;

        float2 p0 = (float2(n0.x * 0.5 + 0.5, 0.5 - n0.y * 0.5) * dimF - float2(float(pageX), float(pageY))) * float(pageSize);
        float2 p1 = (float2(n1.x * 0.5 + 0.5, 0.5 - n1.y * 0.5) * dimF - float2(float(pageX), float(pageY))) * float(pageSize);
        float2 p2 = (float2(n2.x * 0.5 + 0.5, 0.5 - n2.y * 0.5) * dimF - float2(float(pageX), float(pageY))) * float(pageSize);
        float z0 = saturate(n0.z);
        float z1 = saturate(n1.z);
        float z2 = saturate(n2.z);

        float area = (p1.x - p0.x) * (p2.y - p0.y) - (p1.y - p0.y) * (p2.x - p0.x);
        float frontSign = reverseWinding ? area : -area;
        if (abs(area) <= 1e-6 ||
            (cullMode == 0u && frontSign <= 0.0) ||
            (cullMode == 1u && frontSign >= 0.0)) {
            return;
        }
        if (area < 0.0) {
            float2 tmpP = p1; p1 = p2; p2 = tmpP;
            float tmpZ = z1; z1 = z2; z2 = tmpZ;
            area = -area;
        }

        int minX = max(0, int(floor(min(p0.x, min(p1.x, p2.x)))));
        int minY = max(0, int(floor(min(p0.y, min(p1.y, p2.y)))));
        int maxX = min(int(pageSize) - 1, int(ceil(max(p0.x, max(p1.x, p2.x)))));
        int maxY = min(int(pageSize) - 1, int(ceil(max(p0.y, max(p1.y, p2.y)))));
        if (minX > maxX || minY > maxY) {
            return;
        }

        float invArea = 1.0 / area;
        float z0s = z0 * invArea;
        float z1s = z1 * invArea;
        float z2s = z2 * invArea;

        float e0X = p1.y - p2.y;
        float e1X = p2.y - p0.y;
        float e2X = p0.y - p1.y;
        float e0Y = p2.x - p1.x;
        float e1Y = p0.x - p2.x;
        float e2Y = p1.x - p0.x;
        float dzDx = e0X * z0s + e1X * z1s + e2X * z2s;
        float dzDy = e0Y * z0s + e1Y * z1s + e2Y * z2s;

        float2 startP = float2(float(minX) + 0.5, float(minY) + 0.5);
        float w0Row = (p2.x - p1.x) * (startP.y - p1.y) - (p2.y - p1.y) * (startP.x - p1.x);
        float w1Row = (p0.x - p2.x) * (startP.y - p2.y) - (p0.y - p2.y) * (startP.x - p2.x);
        float w2Row = (p1.x - p0.x) * (startP.y - p0.y) - (p1.y - p0.y) * (startP.x - p0.x);
        float zRow  = w0Row * z0s + w1Row * z1s + w2Row * z2s;

        for (int py = minY; py <= maxY; ++py) {
            float w0 = w0Row;
            float w1 = w1Row;
            float w2 = w2Row;
            float zPx = zRow;
            for (int px = minX; px <= maxX; ++px) {
                if (w0 >= -1e-4 && w1 >= -1e-4 && w2 >= -1e-4) {
                    uint depthU = asuint(saturate(zPx));
                    uint2 physPx = physTileOrigin + uint2(uint(px), uint(py));
                    if (depthU < u_VSMPhysicalShadowPages[physPx]) {
                        InterlockedMin(u_VSMPhysicalShadowPages[physPx], depthU);
                    }
                }
                w0 += e0X;
                w1 += e1X;
                w2 += e2X;
                zPx += dzDx;
            }
            w0Row += e0Y;
            w1Row += e1Y;
            w2Row += e2Y;
            zRow  += dzDy;
        }
    }
}

#endif // KITE_VSM_FINALIZE_PAGE_TABLE
