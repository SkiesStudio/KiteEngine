// NaniteVisualize.hlsl - M26-F1.1 Fullscreen Nanite Virtual Geometry Diagnostic Overlay (SM 6.0)
// Renders Triangles, Clusters, DAGLevels, HWRasterVsSWRaster, OverdrawHeatmap, and PageStreaming overlays.

#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"

#define KITE_NANITE_VIS_MODE_NONE                0u
#define KITE_NANITE_VIS_MODE_TRIANGLES           1u
#define KITE_NANITE_VIS_MODE_CLUSTERS            2u
#define KITE_NANITE_VIS_MODE_DAG_LEVELS          3u
#define KITE_NANITE_VIS_MODE_HW_VS_SW_RASTER     4u
#define KITE_NANITE_VIS_MODE_OVERDRAW_HEATMAP    5u
#define KITE_NANITE_VIS_MODE_PAGE_STREAMING      6u

#define KITE_NANITE_VIS_FLAG_HAS_ATOMIC_OVERDRAW 1u
#define KITE_NANITE_VIS_FLAG_SHOW_BORDERS        2u
#define KITE_NANITE_VIS_FLAG_LINEAR_OUTPUT       4u

cbuffer NaniteVisualizeCB : register(b0, space0)
{
    uint  u_Width;
    uint  u_Height;
    uint  u_Mode;
    uint  u_Flags;

    uint  u_DrawRecordCount;
    uint  u_SelectedClusterCount;
    uint  u_InstanceCount;
    uint  u_ArenaTotalBytes;

    uint  u_PageStateCount;
    uint  u_ClustersPerPage;
    float u_OverdrawScale;
    float u_BackgroundDim;
};

Texture2D<uint>                      g_VisBuffer        : register(t0, space8);
Texture2D<uint>                      g_OverdrawTex      : register(t1, space8);
StructuredBuffer<VisDrawRecord>      g_VisDrawRecords   : register(t2, space8);
StructuredBuffer<GPUSelectedCluster> g_SelectedClusters : register(t3, space8);
ByteAddressBuffer                    g_GeometryArena    : register(t4, space8);
StructuredBuffer<GPUInstanceData>    g_Instances        : register(t5, space8);
StructuredBuffer<uint>               g_PageStates       : register(t6, space8);

struct NaniteVisVSOut
{
    float4 PositionCS : SV_Position;
};

NaniteVisVSOut VSMain(uint vertexID : SV_VertexID)
{
    const float2 uv = float2((vertexID << 1u) & 2u, vertexID & 2u);
    NaniteVisVSOut outV;
    outV.PositionCS = float4(uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
    return outV;
}

uint HashUint32(uint x)
{
    x ^= x >> 16u;
    x *= 0x7FEB352Du;
    x ^= x >> 15u;
    x *= 0x846CA68Bu;
    x ^= x >> 16u;
    return x;
}

float3 HSVToRGB(float h, float s, float v)
{
    const float3 k = float3(1.0f, 2.0f / 3.0f, 1.0f / 3.0f);
    const float3 p = abs(frac(h.xxx + k) * 6.0f - 3.0f);
    return v * lerp(k.xxx, saturate(p - 1.0f), s);
}

float3 IDToBrightColor(uint id, float sat, float val)
{
    const uint h = HashUint32(id + 1u);
    const float hue = float(h & 0xFFFFu) / 65536.0f;
    const float vJitter = 0.85f + 0.15f * (float((h >> 16u) & 0xFFu) / 255.0f);
    return HSVToRGB(hue, sat, val * vJitter);
}

float3 EvaluateOverdrawRamp(float t)
{
    const float x = saturate(t);
    const float3 c0 = float3(0.05f, 0.12f, 0.55f);
    const float3 c1 = float3(0.05f, 0.72f, 0.82f);
    const float3 c2 = float3(0.62f, 0.95f, 0.18f);
    const float3 c3 = float3(0.98f, 0.30f, 0.06f);
    const float3 c4 = float3(1.00f, 0.96f, 0.88f);
    if (x < 0.25f) return lerp(c0, c1, x / 0.25f);
    if (x < 0.50f) return lerp(c1, c2, (x - 0.25f) / 0.25f);
    if (x < 0.75f) return lerp(c2, c3, (x - 0.50f) / 0.25f);
    return lerp(c3, c4, (x - 0.75f) / 0.25f);
}

uint LoadVisIDClamped(int2 px)
{
    const int2 clamped = int2(
        clamp(px.x, 0, int(max(u_Width, 1u) - 1u)),
        clamp(px.y, 0, int(max(u_Height, 1u) - 1u)));
    return g_VisBuffer.Load(int3(clamped, 0));
}

float4 PSMain(NaniteVisVSOut input) : SV_Target0
{
    const int2 px = int2(input.PositionCS.xy);
    if (px.x < 0 || px.y < 0 || uint(px.x) >= u_Width || uint(px.y) >= u_Height)
    {
        discard;
    }

    const uint packedVisID = g_VisBuffer.Load(int3(px, 0));
    if (packedVisID == 0u)
    {
        return float4(0.03f, 0.04f, 0.06f, saturate(u_BackgroundDim));
    }

    const uint drawIdx = (packedVisID >> 7u) - 1u;
    const uint localTri = packedVisID & 0x7Fu;

    VisDrawRecord rec = (VisDrawRecord)0;
    if (drawIdx < u_DrawRecordCount)
    {
        rec = g_VisDrawRecords[drawIdx];
    }

    GPUSelectedCluster sc = (GPUSelectedCluster)0;
    sc.ClusterIndex = KITE_CDAG_INVALID_INDEX;
    if (drawIdx < u_SelectedClusterCount)
    {
        sc = g_SelectedClusters[drawIdx];
    }
    else if (drawIdx < u_DrawRecordCount)
    {
        sc.InstanceIndex = rec.InstanceIndex;
        sc.ClusterIndex = rec.ClusterIndex;
        sc.MaterialIndex = rec.MaterialIndex;
    }

    GPUInstanceData inst = (GPUInstanceData)0;
    const uint instIdx = (drawIdx < u_DrawRecordCount) ? rec.InstanceIndex : sc.InstanceIndex;
    if (instIdx < u_InstanceCount)
    {
        inst = g_Instances[instIdx];
    }

    uint dagLevel = 0xFFFFFFFFu;
    uint parentGroup = 0u;
    const uint hierOff = inst.ClusterAndReserved.y;
    const uint effectiveClusterIdx = (sc.ClusterIndex != KITE_CDAG_INVALID_INDEX)
        ? sc.ClusterIndex
        : rec.ClusterIndex;
    if (effectiveClusterIdx != KITE_CDAG_INVALID_INDEX &&
        hierOff != 0xFFFFFFFFu &&
        (hierOff & 3u) == 0u &&
        hierOff + 64u <= u_ArenaTotalBytes)
    {
        const uint magic = g_GeometryArena.Load(hierOff);
        if (magic == KITE_CBVH_MAGIC)
        {
            const uint totalNodes = g_GeometryArena.Load(hierOff + 24u);
            const uint dagNodesOff = g_GeometryArena.Load(hierOff + 40u);
            if (effectiveClusterIdx < totalNodes &&
                (dagNodesOff & 3u) == 0u &&
                hierOff + dagNodesOff + (effectiveClusterIdx + 1u) * 96u <= u_ArenaTotalBytes)
            {
                const GPUClusterDAGNode node = KiteLoadDAGNode(g_GeometryArena, hierOff, dagNodesOff, effectiveClusterIdx);
                dagLevel = node.IndexRangeAndMeta.z;
                parentGroup = node.LinksAndFlags.y;
            }
        }
        else if (magic == KITE_CDAG_MAGIC)
        {
            const GPUClusterDAGHeader hdr = KiteLoadDAGHeader(g_GeometryArena, hierOff);
            if (effectiveClusterIdx < hdr.NodeCount &&
                (hdr.NodesByteOffset & 3u) == 0u &&
                hierOff + hdr.NodesByteOffset + (effectiveClusterIdx + 1u) * 96u <= u_ArenaTotalBytes)
            {
                const GPUClusterDAGNode node = KiteLoadDAGNode(g_GeometryArena, hierOff, hdr.NodesByteOffset, effectiveClusterIdx);
                dagLevel = node.IndexRangeAndMeta.z;
                parentGroup = node.LinksAndFlags.y;
            }
        }
    }

    const bool showBorders = (u_Flags & KITE_NANITE_VIS_FLAG_SHOW_BORDERS) != 0u;
    float3 rgb = float3(0.5f, 0.5f, 0.5f);

    if (u_Mode == KITE_NANITE_VIS_MODE_TRIANGLES)
    {
        rgb = IDToBrightColor(drawIdx * 131u + localTri * 17u + 1u, 0.78f, 0.92f);
        if (showBorders)
        {
            const uint lVis = LoadVisIDClamped(px + int2(-1, 0));
            const uint rVis = LoadVisIDClamped(px + int2( 1, 0));
            const uint uVis = LoadVisIDClamped(px + int2( 0,-1));
            const uint dVis = LoadVisIDClamped(px + int2( 0, 1));
            if (lVis != packedVisID || rVis != packedVisID || uVis != packedVisID || dVis != packedVisID)
            {
                rgb *= 0.78f;
            }
        }
    }
    else if (u_Mode == KITE_NANITE_VIS_MODE_CLUSTERS)
    {
        const uint clusterSeed = instIdx * 4099u +
            ((effectiveClusterIdx != KITE_CDAG_INVALID_INDEX) ? effectiveClusterIdx : drawIdx) + 7u;
        rgb = IDToBrightColor(clusterSeed, 0.80f, 0.90f);
        if (showBorders)
        {
            const uint myDraw = packedVisID >> 7u;
            const uint lDraw = LoadVisIDClamped(px + int2(-1, 0)) >> 7u;
            const uint rDraw = LoadVisIDClamped(px + int2( 1, 0)) >> 7u;
            const uint uDraw = LoadVisIDClamped(px + int2( 0,-1)) >> 7u;
            const uint dDraw = LoadVisIDClamped(px + int2( 0, 1)) >> 7u;
            if (lDraw != myDraw || rDraw != myDraw || uDraw != myDraw || dDraw != myDraw)
            {
                rgb *= 0.35f;
            }
        }
    }
    else if (u_Mode == KITE_NANITE_VIS_MODE_DAG_LEVELS)
    {
        if (dagLevel == 0u)      rgb = float3(0.12f, 0.88f, 0.25f);
        else if (dagLevel == 1u) rgb = float3(0.10f, 0.82f, 0.92f);
        else if (dagLevel == 2u) rgb = float3(0.98f, 0.86f, 0.14f);
        else if (dagLevel == 3u) rgb = float3(0.98f, 0.48f, 0.10f);
        else if (dagLevel == 4u) rgb = float3(0.92f, 0.14f, 0.18f);
        else if (dagLevel == 5u) rgb = float3(0.86f, 0.20f, 0.92f);
        else if (dagLevel != 0xFFFFFFFFu) rgb = float3(0.88f, 0.82f, 1.00f);
        else rgb = float3(0.42f, 0.32f, 0.65f);
    }
    else if (u_Mode == KITE_NANITE_VIS_MODE_HW_VS_SW_RASTER)
    {
        const bool isSW = (sc.Flags & KITE_SELECTED_CLUSTER_SW_RASTER) != 0u;
        const bool isProgrammable = (rec.MaterialFlags & KITE_VIS_MATERIAL_FLAG_CUTOUT) != 0u ||
                                    (inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_WPO) != 0u;
        const float triTint = 0.96f + 0.08f * float(HashUint32(localTri) & 0xFFu) / 255.0f;
        if (isSW)
        {
            rgb = float3(0.08f, 0.92f, 0.96f) * triTint;
        }
        else if (isProgrammable)
        {
            rgb = float3(0.98f, 0.68f, 0.10f) * triTint;
        }
        else
        {
            rgb = float3(0.92f, 0.16f, 0.48f) * triTint;
        }
    }
    else if (u_Mode == KITE_NANITE_VIS_MODE_OVERDRAW_HEATMAP)
    {
        float heat = 0.0f;
        if ((u_Flags & KITE_NANITE_VIS_FLAG_HAS_ATOMIC_OVERDRAW) != 0u)
        {
            const uint od = g_OverdrawTex.Load(int3(px, 0));
            heat = saturate(float(od) / max(u_OverdrawScale, 1.0f));
        }
        else
        {
            uint triEdges = 0u;
            uint clusterEdges = 0u;
            const uint myCluster = packedVisID >> 7u;
            [unroll]
            for (int dy = -2; dy <= 2; ++dy)
            {
                [unroll]
                for (int dx = -2; dx <= 2; ++dx)
                {
                    if (dx == 0 && dy == 0) continue;
                    const uint nVis = LoadVisIDClamped(px + int2(dx, dy));
                    if (nVis != packedVisID) triEdges += 1u;
                    if ((nVis >> 7u) != myCluster) clusterEdges += 1u;
                }
            }
            const float swBoost = ((sc.Flags & KITE_SELECTED_CLUSTER_SW_RASTER) != 0u) ? 0.30f : 0.0f;
            heat = saturate(float(triEdges) * 0.055f + float(clusterEdges) * 0.11f + swBoost);
        }
        rgb = EvaluateOverdrawRamp(heat);
    }
    else if (u_Mode == KITE_NANITE_VIS_MODE_PAGE_STREAMING)
    {
        if (u_PageStateCount > 0u)
        {
            const uint clIdx = (effectiveClusterIdx != KITE_CDAG_INVALID_INDEX) ? effectiveClusterIdx : 0u;
            const uint pageIdx = min(clIdx / max(u_ClustersPerPage, 1u), u_PageStateCount - 1u);
            const uint st = g_PageStates[pageIdx];
            const float pageShade = 0.85f + 0.15f * float(HashUint32(pageIdx) & 0xFFu) / 255.0f;
            if (st == 0u)      rgb = float3(0.95f, 0.12f, 0.12f);
            else if (st == 1u) rgb = float3(0.98f, 0.55f, 0.08f);
            else if (st == 2u) rgb = float3(0.08f, 0.78f, 0.62f) * pageShade;
            else               rgb = float3(0.22f, 0.95f, 0.28f) * pageShade;
        }
        else
        {
            const float pageShade = 0.85f + 0.15f * float(HashUint32(parentGroup ^ (effectiveClusterIdx >> 4u)) & 0xFFu) / 255.0f;
            if ((sc.Flags & KITE_SELECTED_CLUSTER_COARSER_CUT) != 0u)
            {
                rgb = float3(0.98f, 0.55f, 0.08f);
            }
            else if ((sc.Flags & KITE_SELECTED_CLUSTER_QUANTIZED_CDAG) != 0u ||
                     (rec.MaterialFlags & KITE_VIS_MATERIAL_FLAG_QUANTIZED_CDAG) != 0u)
            {
                rgb = float3(0.18f, 0.86f, 0.56f) * pageShade;
            }
            else if (effectiveClusterIdx != KITE_CDAG_INVALID_INDEX)
            {
                rgb = float3(0.14f, 0.64f, 0.90f) * pageShade;
            }
            else
            {
                rgb = float3(0.38f, 0.30f, 0.58f);
            }
        }
    }

    if ((u_Flags & KITE_NANITE_VIS_FLAG_LINEAR_OUTPUT) != 0u)
    {
        rgb = pow(max(rgb, 0.0f), 2.2f);
    }
    return float4(saturate(rgb), 1.0f);
}
