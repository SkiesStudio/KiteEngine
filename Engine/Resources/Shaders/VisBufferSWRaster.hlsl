// VisBufferSWRaster.hlsl — M26-D1.1 Reversed-Z 64-bit InterlockedMax Compute Micro-Polygon Rasterizer (SM 6.6)
// Supports both native RWTexture2D<uint64_t> (R64_UINT) and 8x8 tile-swizzled RWStructuredBuffer<uint64_t> fallback.

#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"
#include "VisBuffer64Common.hlsli"

#define KITE_SWRASTER_MODE_INDIRECT_QUEUE     1u
#define KITE_SWRASTER_MODE_EXPLICIT_CULL      2u
#define KITE_SWRASTER_MODE_ENABLE_STATS       4u
#define KITE_SWRASTER_MODE_DISABLE_EARLY_Z    8u

#define KITE_SWRASTER_MAX_VERTS               64u
#define KITE_SWRASTER_MAX_TRIS                126u
#define KITE_SWRASTER_HASH_SLOTS              128u

cbuffer VisBufferSWRasterCB : register(b0, space0)
{
    float4x4 u_ViewProjection;
    uint     u_ViewportWidth;
    uint     u_ViewportHeight;
    uint     u_ClusterBaseOffset;
    uint     u_ClusterCount;
    uint     u_ModeFlags;
    uint     u_ExplicitCullState;
    uint     u_TilesX;
    uint     u_Reserved0;
    float4   u_CameraPosAndNear;
    uint4    u_Reserved1;
};

#if defined(KITE_VISBUFFER64_USE_BUFFER_FALLBACK)
RWStructuredBuffer<uint64_t> u_VisBuffer64Buf : register(u0, space2);
#else
#if defined(__spirv__)
[[vk::image_format("r64ui")]]
#endif
RWTexture2D<uint64_t>        u_VisBuffer64    : register(u0, space2);
#endif
RWStructuredBuffer<uint>     g_SWRasterStats  : register(u1, space2);

StructuredBuffer<GPUInstanceData>    g_Instances        : register(t0, space8);
StructuredBuffer<GPUSelectedCluster> g_SelectedClusters : register(t1, space8);
ByteAddressBuffer                    g_GeometryArena    : register(t2, space8);
StructuredBuffer<uint>               g_SWClusterQueue   : register(t3, space8);
ByteAddressBuffer                    g_DeformedArena    : register(t4, space8);
ByteAddressBuffer                    g_VGPagePool       : register(t5, space8);

[numthreads(1, 1, 1)]
void CSClearSWRasterStats()
{
    g_SWRasterStats[0] = 0u;
    g_SWRasterStats[1] = 0u;
    g_SWRasterStats[2] = 0u;
    g_SWRasterStats[3] = 0u;
}

groupshared uint   gs_HashKey[KITE_SWRASTER_HASH_SLOTS];
groupshared uint   gs_HashVal[KITE_SWRASTER_HASH_SLOTS];
groupshared uint   gs_UniqueVertGlobalIdx[KITE_SWRASTER_MAX_VERTS];
groupshared uint   gs_UniqueVertCount;
groupshared uint   gs_OverflowFallback;
groupshared uint3  gs_TriLocalIndices[KITE_SWRASTER_MAX_TRIS];
groupshared float4 gs_ClipPos[KITE_SWRASTER_MAX_VERTS];
groupshared uint   gs_GroupTrisProc;
groupshared uint   gs_GroupTrisRast;
groupshared uint   gs_GroupPixels;

uint SWInsertUniqueVertex(uint globalVertIdx)
{
    uint h = (globalVertIdx * 2654435761u) & (KITE_SWRASTER_HASH_SLOTS - 1u);
    [loop]
    for (uint step = 0u; step < KITE_SWRASTER_HASH_SLOTS; ++step)
    {
        uint slot = (h + step) & (KITE_SWRASTER_HASH_SLOTS - 1u);
        uint prev = 0xFFFFFFFFu;
        InterlockedCompareExchange(gs_HashKey[slot], 0xFFFFFFFFu, globalVertIdx, prev);
        if (prev == 0xFFFFFFFFu || prev == globalVertIdx)
        {
            return slot;
        }
    }
    return 0u;
}

uint SWLookupLocalVertex(uint globalVertIdx)
{
    uint h = (globalVertIdx * 2654435761u) & (KITE_SWRASTER_HASH_SLOTS - 1u);
    [loop]
    for (uint step = 0u; step < KITE_SWRASTER_HASH_SLOTS; ++step)
    {
        uint slot = (h + step) & (KITE_SWRASTER_HASH_SLOTS - 1u);
        if (gs_HashKey[slot] == globalVertIdx)
        {
            uint localV = gs_HashVal[slot];
            return (localV < KITE_SWRASTER_MAX_VERTS) ? localV : 0u;
        }
    }
    return 0u;
}

bool SWIsTopLeftEdge(int2 a, int2 b)
{
    // In Y-down screen space with CW winding normalized (interior to the right of a->b):
    // Left edges go upward (b.y < a.y); Top edges are horizontal going right (b.y == a.y && b.x > a.x).
    return (b.y < a.y) || (b.y == a.y && b.x > a.x);
}

int64_t SWEdgeFunc64(int2 a, int2 b, int2 p)
{
    return int64_t(b.x - a.x) * int64_t(p.y - a.y) - int64_t(b.y - a.y) * int64_t(p.x - a.x);
}

int SWEdgeFunc32(int2 a, int2 b, int2 p)
{
    return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
}

bool SWWritePixel64(uint px, uint py, float depth, uint packedVisID)
{
    const uint64_t key = KitePackVisBuffer64Key(depth, packedVisID);
#if defined(KITE_VISBUFFER64_USE_BUFFER_FALLBACK)
    const uint swizzleIdx = KiteVisBuffer64SwizzleIndex(px, py, u_TilesX);
    if ((u_ModeFlags & KITE_SWRASTER_MODE_DISABLE_EARLY_Z) == 0u && u_VisBuffer64Buf[swizzleIdx] >= key)
    {
        return false;
    }
    InterlockedMax(u_VisBuffer64Buf[swizzleIdx], key);
#else
    if ((u_ModeFlags & KITE_SWRASTER_MODE_DISABLE_EARLY_Z) == 0u && u_VisBuffer64[uint2(px, py)] >= key)
    {
        return false;
    }
    InterlockedMax(u_VisBuffer64[uint2(px, py)], key);
#endif
    return true;
}

[numthreads(128, 1, 1)]
void CSVisBufferSWRaster(uint3 gid : SV_GroupID, uint gtid : SV_GroupThreadID)
{
    uint cluster = gid.x + gid.y * 64u;
    if (cluster >= u_ClusterCount || u_ViewportWidth == 0u || u_ViewportHeight == 0u)
    {
        return;
    }

    gs_HashKey[gtid] = 0xFFFFFFFFu;
    gs_HashVal[gtid] = 0xFFFFFFFFu;
    if (gtid == 0u)
    {
        gs_UniqueVertCount = 0u;
        gs_OverflowFallback = 0u;
        gs_GroupTrisProc = 0u;
        gs_GroupTrisRast = 0u;
        gs_GroupPixels = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint selectedIdx = ((u_ModeFlags & KITE_SWRASTER_MODE_INDIRECT_QUEUE) != 0u)
        ? g_SWClusterQueue[cluster]
        : (u_ClusterBaseOffset + cluster);

    if (selectedIdx == 0xFFFFFFFFu) return;
    GPUSelectedCluster sc = g_SelectedClusters[selectedIdx];
    GPUInstanceData inst = g_Instances[sc.InstanceIndex];
    const bool isDeformed = ((sc.Flags & KITE_SELECTED_CLUSTER_DEFORMED_ARENA) != 0u) ||
                            ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_DEFORMED_ARENA) != 0u);
    const bool isVPAG = ((sc.Flags & KITE_SELECTED_CLUSTER_VPAG_PAGE_POOL) != 0u) && !isDeformed;
    const bool useQuantizedCDAG = ((sc.Flags & KITE_SELECTED_CLUSTER_QUANTIZED_CDAG) != 0u) && !isDeformed && !isVPAG;
    uint triCount = 0u;
    uint3 triGlobalVerts = uint3(0u, 0u, 0u);

    if (isVPAG)
    {
        KiteVirtualGeometryPageHeader ph = KiteLoadVirtualGeometryPageHeader(g_VGPagePool, sc.FirstIndex);
        if (ph.Magic == KITE_VPAG_MAGIC && sc.ClusterIndex < ph.ClusterCount)
        {
            KiteQuantizedClusterHeader qCluster = KiteLoadQuantizedClusterHeader(
                g_VGPagePool, sc.FirstIndex, ph.QuantizedHeadersByteOffset, sc.ClusterIndex);
            triCount = min(qCluster.TriangleCount, KITE_SWRASTER_MAX_TRIS);
            const uint qVertCount = min(qCluster.VertexCount, KITE_SWRASTER_MAX_VERTS);
            if (gtid < triCount)
            {
                gs_TriLocalIndices[gtid] = KiteLoadClusterLocalTriangleIndices(
                    g_VGPagePool, sc.FirstIndex, qCluster, gtid);
            }
            if (gtid < qVertCount)
            {
                const float3 localPos = KiteDecodeQuantizedClusterPosition(
                    g_VGPagePool, sc.FirstIndex, qCluster, gtid);
                gs_ClipPos[gtid] = mul(u_ViewProjection, KiteInstanceTransformPoint(inst, localPos));
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }
    else if (useQuantizedCDAG)
    {
        KiteQuantizedClusterPayloadHeader qPayload =
            KiteLoadQuantizedClusterPayloadHeader(g_GeometryArena, sc.FirstIndex);
        if (qPayload.Magic == KITE_CDGQ_MAGIC &&
            qPayload.Version == KITE_CDGQ_VERSION &&
            sc.ClusterIndex < qPayload.NodeCount)
        {
            KiteQuantizedClusterHeader qCluster = KiteLoadQuantizedClusterHeader(
                g_GeometryArena, sc.FirstIndex, qPayload.HeadersByteOffset, sc.ClusterIndex);
            triCount = min(qCluster.TriangleCount, KITE_SWRASTER_MAX_TRIS);
            const uint qVertCount = min(qCluster.VertexCount, KITE_SWRASTER_MAX_VERTS);
            if (gtid < triCount)
            {
                gs_TriLocalIndices[gtid] = KiteLoadClusterLocalTriangleIndices(
                    g_GeometryArena, sc.FirstIndex, qCluster, gtid);
            }
            if (gtid < qVertCount)
            {
                KiteDecodedClusterVertex qv = KiteDecodeQuantizedClusterVertex(
                    g_GeometryArena, sc.FirstIndex, qCluster, gtid);
                gs_ClipPos[gtid] = mul(u_ViewProjection, KiteInstanceTransformPoint(inst, qv.Position));
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }
    else
    {
        triCount = min(sc.IndexCount / 3u, KITE_SWRASTER_MAX_TRIS);
        if (gtid < triCount)
        {
            const uint idxByte = (sc.FirstIndex + gtid * 3u) * 4u;
            const uint3 triIdx = isDeformed ? g_DeformedArena.Load3(idxByte) : g_GeometryArena.Load3(idxByte);
            triGlobalVerts = uint3(
                uint(max(0, sc.BaseVertex + int(triIdx.x))),
                uint(max(0, sc.BaseVertex + int(triIdx.y))),
                uint(max(0, sc.BaseVertex + int(triIdx.z))));
            SWInsertUniqueVertex(triGlobalVerts.x);
            SWInsertUniqueVertex(triGlobalVerts.y);
            SWInsertUniqueVertex(triGlobalVerts.z);
        }
        GroupMemoryBarrierWithGroupSync();

        if (gs_HashKey[gtid] != 0xFFFFFFFFu)
        {
            uint localV = 0u;
            InterlockedAdd(gs_UniqueVertCount, 1u, localV);
            if (localV < KITE_SWRASTER_MAX_VERTS)
            {
                gs_HashVal[gtid] = localV;
                gs_UniqueVertGlobalIdx[localV] = gs_HashKey[gtid];
            }
            else
            {
                gs_OverflowFallback = 1u;
            }
        }
        GroupMemoryBarrierWithGroupSync();

        const uint uniqueVertCount = min(gs_UniqueVertCount, KITE_SWRASTER_MAX_VERTS);
        if (gtid < triCount && gs_OverflowFallback == 0u)
        {
            gs_TriLocalIndices[gtid] = uint3(
                SWLookupLocalVertex(triGlobalVerts.x),
                SWLookupLocalVertex(triGlobalVerts.y),
                SWLookupLocalVertex(triGlobalVerts.z));
        }

        if (gtid < uniqueVertCount && gs_OverflowFallback == 0u)
        {
            const uint posByte = gs_UniqueVertGlobalIdx[gtid] * 64u;
            const float3 localPos = asfloat(isDeformed ? g_DeformedArena.Load3(posByte) : g_GeometryArena.Load3(posByte));
            const float4 worldPos = KiteInstanceTransformPoint(inst, localPos);
            gs_ClipPos[gtid] = mul(u_ViewProjection, worldPos);
        }
        GroupMemoryBarrierWithGroupSync();
    }

    uint cullMode = 0u; // 0 = Back, 1 = Front, 2 = None (matches Kite::CullMode & PackLODSurfaceCull)
    bool reverseWinding = false;
    if ((u_ModeFlags & KITE_SWRASTER_MODE_EXPLICIT_CULL) != 0u)
    {
        cullMode = u_ExplicitCullState & 3u;
        reverseWinding = (u_ExplicitCullState & 4u) != 0u;
    }
    else
    {
        cullMode = (inst.MaterialAndFlags.y >> 24u) & 0xFFu;
        if ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_TWO_SIDED) != 0u)
        {
            cullMode = 2u;
        }
        const float det3 = dot(cross(inst.WorldCol0.xyz, inst.WorldCol1.xyz), inst.WorldCol2.xyz);
        reverseWinding = (det3 < 0.0f);
    }

    uint localTrisProc = 0u;
    uint localTrisRast = 0u;
    uint localPixelsWritten = 0u;

    if (gtid < triCount)
    {
        localTrisProc = 1u;

        float4 c0;
        float4 c1;
        float4 c2;
        if (gs_OverflowFallback == 0u)
        {
            const uint3 l = gs_TriLocalIndices[gtid];
            c0 = gs_ClipPos[l.x];
            c1 = gs_ClipPos[l.y];
            c2 = gs_ClipPos[l.z];
        }
        else
        {
            const float4 wp0 = KiteInstanceTransformPoint(
                inst, asfloat(isDeformed ? g_DeformedArena.Load3(triGlobalVerts.x * 64u) : g_GeometryArena.Load3(triGlobalVerts.x * 64u)));
            const float4 wp1 = KiteInstanceTransformPoint(
                inst, asfloat(isDeformed ? g_DeformedArena.Load3(triGlobalVerts.y * 64u) : g_GeometryArena.Load3(triGlobalVerts.y * 64u)));
            const float4 wp2 = KiteInstanceTransformPoint(
                inst, asfloat(isDeformed ? g_DeformedArena.Load3(triGlobalVerts.z * 64u) : g_GeometryArena.Load3(triGlobalVerts.z * 64u)));
            c0 = mul(u_ViewProjection, wp0);
            c1 = mul(u_ViewProjection, wp1);
            c2 = mul(u_ViewProjection, wp2);
        }

        const bool frustumClipped =
            (c0.w <= 1e-6f || c1.w <= 1e-6f || c2.w <= 1e-6f) ||
            (c0.x < -c0.w && c1.x < -c1.w && c2.x < -c2.w) ||
            (c0.x >  c0.w && c1.x >  c1.w && c2.x >  c2.w) ||
            (c0.y < -c0.w && c1.y < -c1.w && c2.y < -c2.w) ||
            (c0.y >  c0.w && c1.y >  c1.w && c2.y >  c2.w) ||
            (c0.z <  0.0f  && c1.z <  0.0f  && c2.z <  0.0f) ||
            (c0.z >  c0.w && c1.z >  c1.w && c2.z >  c2.w);

        if (!frustumClipped)
        {
            const float3 ndc0 = c0.xyz / c0.w;
            const float3 ndc1 = c1.xyz / c1.w;
            const float3 ndc2 = c2.xyz / c2.w;

            const float2 vpSize = float2(float(u_ViewportWidth), float(u_ViewportHeight));
            precise float2 p0 = float2(ndc0.x * 0.5f + 0.5f, 0.5f - ndc0.y * 0.5f) * vpSize;
            precise float2 p1 = float2(ndc1.x * 0.5f + 0.5f, 0.5f - ndc1.y * 0.5f) * vpSize;
            precise float2 p2 = float2(ndc2.x * 0.5f + 0.5f, 0.5f - ndc2.y * 0.5f) * vpSize;

            int2 v0 = int2(floor(clamp(p0 * 256.0f + 0.5f, -2147483000.0f, 2147483000.0f)));
            int2 v1 = int2(floor(clamp(p1 * 256.0f + 0.5f, -2147483000.0f, 2147483000.0f)));
            int2 v2 = int2(floor(clamp(p2 * 256.0f + 0.5f, -2147483000.0f, 2147483000.0f)));
            float z0 = ndc0.z;
            float z1 = ndc1.z;
            float z2 = ndc2.z;

            int64_t area2 = int64_t(v1.x - v0.x) * int64_t(v2.y - v0.y) -
                            int64_t(v1.y - v0.y) * int64_t(v2.x - v0.x);

            // In pixel Y-down space, area2 has opposite sign to NDC Y-up determinant.
            const int64_t frontSign = reverseWinding ? area2 : -area2;
            const bool culled =
                (area2 == int64_t(0)) ||
                (cullMode == 0u && frontSign <= int64_t(0)) ||
                (cullMode == 1u && frontSign >= int64_t(0));

            if (!culled)
            {
                if (area2 < int64_t(0))
                {
                    const int2 tmpV = v1; v1 = v2; v2 = tmpV;
                    const float tmpZ = z1; z1 = z2; z2 = tmpZ;
                    area2 = -area2;
                }

                const int bbMinX = min(v0.x, min(v1.x, v2.x));
                const int bbMaxX = max(v0.x, max(v1.x, v2.x));
                const int bbMinY = min(v0.y, min(v1.y, v2.y));
                const int bbMaxY = max(v0.y, max(v1.y, v2.y));

                const int minX = (bbMinX <= 128) ? 0 : ((bbMinX + 127) >> 8);
                const int minY = (bbMinY <= 128) ? 0 : ((bbMinY + 127) >> 8);
                const int maxX = (bbMaxX < 128) ? -1 : min(int(u_ViewportWidth) - 1, (bbMaxX - 128) >> 8);
                const int maxY = (bbMaxY < 128) ? -1 : min(int(u_ViewportHeight) - 1, (bbMaxY - 128) >> 8);

                if (minX <= maxX && minY <= maxY)
                {
                    const int spanX = bbMaxX - bbMinX;
                    const int spanY = bbMaxY - bbMinY;
                    const float invArea = 1.0f / float(area2);
                    const uint packedVisID = ((selectedIdx + 1u) << 7u) | (gtid & 0x7Fu);
                    bool triTouchedPixel = false;

                    if (spanX <= 20480 && spanY <= 20480)
                    {
                        const int bias0 = SWIsTopLeftEdge(v1, v2) ? 0 : -1;
                        const int bias1 = SWIsTopLeftEdge(v2, v0) ? 0 : -1;
                        const int bias2 = SWIsTopLeftEdge(v0, v1) ? 0 : -1;

                        const int2 pStart = int2((minX << 8) + 128, (minY << 8) + 128);
                        int e0Row = SWEdgeFunc32(v1, v2, pStart) + bias0;
                        int e1Row = SWEdgeFunc32(v2, v0, pStart) + bias1;
                        int e2Row = SWEdgeFunc32(v0, v1, pStart) + bias2;

                        if (minX == maxX && minY == maxY)
                        {
                            if ((e0Row | e1Row | e2Row) >= 0)
                            {
                                const float b1 = float(e1Row - bias1) * invArea;
                                const float b2 = float(e2Row - bias2) * invArea;
                                const float depth = z0 + b1 * (z1 - z0) + b2 * (z2 - z0);
                                if (depth >= 0.0f && depth <= 1.0f)
                                {
                                    if (SWWritePixel64(uint(minX), uint(minY), depth, packedVisID))
                                    {
                                        ++localPixelsWritten;
                                        triTouchedPixel = true;
                                    }
                                }
                            }
                        }
                        else
                        {
                            const int stepX0 = -(v2.y - v1.y) * 256;
                            const int stepX1 = -(v0.y - v2.y) * 256;
                            const int stepX2 = -(v1.y - v0.y) * 256;

                            const int stepY0 = (v2.x - v1.x) * 256;
                            const int stepY1 = (v0.x - v2.x) * 256;
                            const int stepY2 = (v1.x - v0.x) * 256;

                            [loop]
                            for (int py = minY; py <= maxY; ++py)
                            {
                                int e0 = e0Row;
                                int e1 = e1Row;
                                int e2 = e2Row;

                                [loop]
                                for (int px = minX; px <= maxX; ++px)
                                {
                                    if ((e0 | e1 | e2) >= 0)
                                    {
                                        const float b1 = float(e1 - bias1) * invArea;
                                        const float b2 = float(e2 - bias2) * invArea;
                                        const float depth = z0 + b1 * (z1 - z0) + b2 * (z2 - z0);
                                        if (depth >= 0.0f && depth <= 1.0f)
                                        {
                                            if (SWWritePixel64(uint(px), uint(py), depth, packedVisID))
                                            {
                                                ++localPixelsWritten;
                                                triTouchedPixel = true;
                                            }
                                        }
                                    }
                                    e0 += stepX0;
                                    e1 += stepX1;
                                    e2 += stepX2;
                                }

                                e0Row += stepY0;
                                e1Row += stepY1;
                                e2Row += stepY2;
                            }
                        }
                    }
                    else
                    {
                        const int64_t bias0 = SWIsTopLeftEdge(v1, v2) ? int64_t(0) : int64_t(-1);
                        const int64_t bias1 = SWIsTopLeftEdge(v2, v0) ? int64_t(0) : int64_t(-1);
                        const int64_t bias2 = SWIsTopLeftEdge(v0, v1) ? int64_t(0) : int64_t(-1);

                        const int2 pStart = int2((minX << 8) + 128, (minY << 8) + 128);
                        int64_t e0Row = SWEdgeFunc64(v1, v2, pStart) + bias0;
                        int64_t e1Row = SWEdgeFunc64(v2, v0, pStart) + bias1;
                        int64_t e2Row = SWEdgeFunc64(v0, v1, pStart) + bias2;

                        const int64_t stepX0 = -int64_t(v2.y - v1.y) * int64_t(256);
                        const int64_t stepX1 = -int64_t(v0.y - v2.y) * int64_t(256);
                        const int64_t stepX2 = -int64_t(v1.y - v0.y) * int64_t(256);

                        const int64_t stepY0 = int64_t(v2.x - v1.x) * int64_t(256);
                        const int64_t stepY1 = int64_t(v0.x - v2.x) * int64_t(256);
                        const int64_t stepY2 = int64_t(v1.x - v0.x) * int64_t(256);

                        [loop]
                        for (int py = minY; py <= maxY; ++py)
                        {
                            int64_t e0 = e0Row;
                            int64_t e1 = e1Row;
                            int64_t e2 = e2Row;

                            [loop]
                            for (int px = minX; px <= maxX; ++px)
                            {
                                if ((e0 | e1 | e2) >= int64_t(0))
                                {
                                    const float b1 = float(e1 - bias1) * invArea;
                                    const float b2 = float(e2 - bias2) * invArea;
                                    const float depth = z0 + b1 * (z1 - z0) + b2 * (z2 - z0);
                                    if (depth >= 0.0f && depth <= 1.0f)
                                    {
                                        if (SWWritePixel64(uint(px), uint(py), depth, packedVisID))
                                        {
                                            ++localPixelsWritten;
                                            triTouchedPixel = true;
                                        }
                                    }
                                }
                                e0 += stepX0;
                                e1 += stepX1;
                                e2 += stepX2;
                            }

                            e0Row += stepY0;
                            e1Row += stepY1;
                            e2Row += stepY2;
                        }
                    }

                    if (triTouchedPixel)
                    {
                        localTrisRast = 1u;
                    }
                }
            }
        }
    }

    if ((u_ModeFlags & KITE_SWRASTER_MODE_ENABLE_STATS) != 0u)
    {
        if (localTrisProc != 0u) InterlockedAdd(gs_GroupTrisProc, localTrisProc);
        if (localTrisRast != 0u) InterlockedAdd(gs_GroupTrisRast, localTrisRast);
        if (localPixelsWritten != 0u) InterlockedAdd(gs_GroupPixels, localPixelsWritten);
        GroupMemoryBarrierWithGroupSync();

        if (gtid == 0u)
        {
            InterlockedAdd(g_SWRasterStats[0], 1u);
            if (gs_GroupTrisProc != 0u) InterlockedAdd(g_SWRasterStats[1], gs_GroupTrisProc);
            if (gs_GroupTrisRast != 0u) InterlockedAdd(g_SWRasterStats[2], gs_GroupTrisRast);
            if (gs_GroupPixels != 0u) InterlockedAdd(g_SWRasterStats[3], gs_GroupPixels);
        }
    }
}
