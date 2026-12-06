// NaniteVisualize.hlsl - M26-F1.1 + M29-E1.1 Fullscreen Nanite & VSM Diagnostic Overlay (SM 6.0)
// Renders Triangles, Clusters, DAGLevels, HWRasterVsSWRaster, OverdrawHeatmap, PageStreaming,
// VirtualShadowPages, VirtualShadowCacheHit, and SkeletalNaniteClusters overlays.

#include "KiteDepthCommon.hlsli"
#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"

#define KITE_NANITE_VIS_MODE_NONE                0u
#define KITE_NANITE_VIS_MODE_TRIANGLES           1u
#define KITE_NANITE_VIS_MODE_CLUSTERS            2u
#define KITE_NANITE_VIS_MODE_DAG_LEVELS          3u
#define KITE_NANITE_VIS_MODE_HW_VS_SW_RASTER     4u
#define KITE_NANITE_VIS_MODE_OVERDRAW_HEATMAP    5u
#define KITE_NANITE_VIS_MODE_PAGE_STREAMING      6u
#define KITE_NANITE_VIS_MODE_VSM_PAGES           7u
#define KITE_NANITE_VIS_MODE_VSM_CACHE_HIT       8u
#define KITE_NANITE_VIS_MODE_SKELETAL_CLUSTERS   9u
#define KITE_NANITE_VIS_MODE_TESSELLATION_PATCHES 10u
#define KITE_NANITE_VIS_MODE_VIRTUAL_SPLAT_PAGES  11u
#define KITE_NANITE_VIS_MODE_STREAMING_RESIDENCY  12u

#define KITE_VIS_MATERIAL_FLAG_HAS_DISPLACEMENT  16384u

#define KITE_NANITE_VIS_FLAG_HAS_ATOMIC_OVERDRAW 1u
#define KITE_NANITE_VIS_FLAG_SHOW_BORDERS        2u
#define KITE_NANITE_VIS_FLAG_LINEAR_OUTPUT       4u
#define KITE_NANITE_VIS_FLAG_HAS_VSM             8u
#define KITE_NANITE_VIS_FLAG_HAS_DEFORMED_ARENA  16u

#define KITE_VIS_VSM_PAGE_FLAG_MAPPED            (1u << 12u)
#define KITE_VIS_VSM_PAGE_FLAG_DIRTY             (1u << 14u)
#define KITE_VIS_VSM_PAGE_FLAG_VALID             (1u << 15u)

struct NaniteVisVSMViewDesc
{
    float4x4 LightViewProjection;
    float4x4 LightView;
    float4   LightPositionOrDir;
    int4     ToroidalPageOffset;
    uint4    TableLayoutAndFlags;
    float4   ProjectionParams;
};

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

    float4x4 u_InvViewProjection;

    uint  u_DeformedArenaTotalBytes;
    uint  u_VSMDirectionalViewCount;
    uint  u_VSMTotalViewCount;
    uint  u_VSMPageTableEntryCount;
};

Texture2D<uint>                         g_VisBuffer        : register(t0, space8);
Texture2D<uint>                         g_OverdrawTex      : register(t1, space8);
StructuredBuffer<VisDrawRecord>         g_VisDrawRecords   : register(t2, space8);
StructuredBuffer<GPUSelectedCluster>    g_SelectedClusters : register(t3, space8);
ByteAddressBuffer                       g_GeometryArena    : register(t4, space8);
StructuredBuffer<GPUInstanceData>       g_Instances        : register(t5, space8);
StructuredBuffer<uint>                  g_PageStates       : register(t6, space8);
ByteAddressBuffer                       g_DeformedArena    : register(t7, space8);
StructuredBuffer<uint>                  g_VSMPageTable     : register(t8, space8);
StructuredBuffer<NaniteVisVSMViewDesc>  g_VSMViews         : register(t9, space8);
Texture2D<float>                        g_SceneDepth       : register(t10, space8);
ByteAddressBuffer                       g_VGPagePool       : register(t11, space8);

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

int PositiveModVis(int value, int modulus)
{
    int m = value % modulus;
    return (m < 0) ? (m + modulus) : m;
}

bool LookupVSMVisPage(int2 px,
                      out uint outViewIdx,
                      out uint2 outPageXY,
                      out uint outEntry,
                      out float2 outPageFrac)
{
    outViewIdx = 0u;
    outPageXY = uint2(0u, 0u);
    outEntry = 0u;
    outPageFrac = float2(0.5f, 0.5f);

    if ((u_Flags & KITE_NANITE_VIS_FLAG_HAS_VSM) == 0u ||
        u_VSMTotalViewCount == 0u || u_VSMPageTableEntryCount == 0u)
    {
        return false;
    }

    const float depth = g_SceneDepth.Load(int3(px, 0));
    if (!KiteIsValidSceneDepth(depth))
    {
        return false;
    }

    const float ndcX = ((float(px.x) + 0.5f) / max(float(u_Width), 1.0f)) * 2.0f - 1.0f;
    const float ndcY = 1.0f - ((float(px.y) + 0.5f) / max(float(u_Height), 1.0f)) * 2.0f;
    const float4 clipH = mul(u_InvViewProjection, float4(ndcX, ndcY, depth, 1.0f));
    if (abs(clipH.w) <= 1e-6f)
    {
        return false;
    }
    const float3 worldPos = clipH.xyz / clipH.w;

    const uint viewCount = min(u_VSMTotalViewCount, 54u);
    [loop]
    for (uint vi = 0u; vi < viewCount; ++vi)
    {
        const NaniteVisVSMViewDesc view = g_VSMViews[vi];
        if ((view.TableLayoutAndFlags.w & 1u) == 0u || view.TableLayoutAndFlags.y == 0u)
        {
            continue;
        }
        const float4 lClip = mul(view.LightViewProjection, float4(worldPos, 1.0f));
        if (lClip.w <= 1e-5f)
        {
            continue;
        }
        const float3 lNdc = lClip.xyz / lClip.w;
        if (lNdc.z < 0.0f || lNdc.z > 1.0f)
        {
            continue;
        }
        const float2 lUv = float2(lNdc.x * 0.5f + 0.5f, 0.5f - lNdc.y * 0.5f);
        if (lUv.x < 0.0f || lUv.x >= 1.0f || lUv.y < 0.0f || lUv.y >= 1.0f)
        {
            continue;
        }

        const uint dim = view.TableLayoutAndFlags.y;
        const float2 pageF = lUv * float(dim);
        const int2 vPageXY = clamp(int2(floor(pageF)), int2(0, 0), int2(int(dim) - 1, int(dim) - 1));
        const int2 wPageXY = int2(
            PositiveModVis(vPageXY.x + view.ToroidalPageOffset.x, int(dim)),
            PositiveModVis(vPageXY.y + view.ToroidalPageOffset.y, int(dim)));
        const uint entryIdx = view.TableLayoutAndFlags.x + uint(wPageXY.y) * dim + uint(wPageXY.x);
        if (entryIdx >= u_VSMPageTableEntryCount)
        {
            continue;
        }

        const uint entry = g_VSMPageTable[entryIdx];
        if ((entry & KITE_VIS_VSM_PAGE_FLAG_MAPPED) != 0u || vi + 1u == viewCount)
        {
            outViewIdx = vi;
            outPageXY = uint2(wPageXY);
            outEntry = entry;
            outPageFrac = frac(pageF);
            return true;
        }
    }
    return false;
}

float4 PSMain(NaniteVisVSOut input) : SV_Target0
{
    const int2 px = int2(input.PositionCS.xy);
    if (px.x < 0 || px.y < 0 || uint(px.x) >= u_Width || uint(px.y) >= u_Height)
    {
        discard;
    }

    const bool showBorders = (u_Flags & KITE_NANITE_VIS_FLAG_SHOW_BORDERS) != 0u;
    const uint packedVisID = g_VisBuffer.Load(int3(px, 0));
    if (packedVisID == 0u)
    {
        if (u_Mode == KITE_NANITE_VIS_MODE_VSM_PAGES || u_Mode == KITE_NANITE_VIS_MODE_VSM_CACHE_HIT)
        {
            uint vsmViewIdx = 0u;
            uint2 vsmPageXY = uint2(0u, 0u);
            uint vsmEntry = 0u;
            float2 vsmFrac = float2(0.5f, 0.5f);
            if (LookupVSMVisPage(px, vsmViewIdx, vsmPageXY, vsmEntry, vsmFrac))
            {
                float3 vsmRgb = float3(0.0f, 0.0f, 0.0f);
                if (u_Mode == KITE_NANITE_VIS_MODE_VSM_PAGES)
                {
                    vsmRgb = IDToBrightColor(vsmViewIdx * 16384u + vsmPageXY.y * 128u + vsmPageXY.x + 11u, 0.80f, 0.92f);
                    if (showBorders && (vsmFrac.x < 0.04f || vsmFrac.x > 0.96f || vsmFrac.y < 0.04f || vsmFrac.y > 0.96f))
                    {
                        vsmRgb *= 0.35f;
                    }
                }
                else
                {
                    const bool mapped = (vsmEntry & KITE_VIS_VSM_PAGE_FLAG_MAPPED) != 0u;
                    const bool dirty  = (vsmEntry & KITE_VIS_VSM_PAGE_FLAG_DIRTY) != 0u;
                    const bool valid  = (vsmEntry & KITE_VIS_VSM_PAGE_FLAG_VALID) != 0u;
                    if (mapped && valid && !dirty)      vsmRgb = float3(0.10f, 0.88f, 0.32f);
                    else if (mapped && dirty)           vsmRgb = float3(0.96f, 0.24f, 0.14f);
                    else if (mapped)                    vsmRgb = float3(0.96f, 0.72f, 0.12f);
                    else                                vsmRgb = float3(0.20f, 0.22f, 0.86f);
                    if (showBorders && (vsmFrac.x < 0.04f || vsmFrac.x > 0.96f || vsmFrac.y < 0.04f || vsmFrac.y > 0.96f))
                    {
                        vsmRgb *= 0.60f;
                    }
                }
                if ((u_Flags & KITE_NANITE_VIS_FLAG_LINEAR_OUTPUT) != 0u)
                {
                    vsmRgb = pow(max(vsmRgb, 0.0f), 2.2f);
                }
                return float4(saturate(vsmRgb), 1.0f);
            }
        }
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

    const bool isDeformed =
        ((rec.MaterialFlags & KITE_VIS_MATERIAL_FLAG_DEFORMED_ARENA) != 0u) ||
        ((sc.Flags & KITE_SELECTED_CLUSTER_DEFORMED_ARENA) != 0u) ||
        ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_DEFORMED_ARENA) != 0u);
    const bool readFromDeformed = isDeformed && ((u_Flags & KITE_NANITE_VIS_FLAG_HAS_DEFORMED_ARENA) != 0u);
    const uint activeArenaBytes = readFromDeformed ? u_DeformedArenaTotalBytes : u_ArenaTotalBytes;

    uint dagLevel = 0xFFFFFFFFu;
    uint parentGroup = 0u;
    const bool isVPAG =
        ((rec.MaterialFlags & KITE_VIS_MATERIAL_FLAG_VPAG_PAGE_POOL) != 0u) ||
        ((sc.Flags & KITE_SELECTED_CLUSTER_VPAG_PAGE_POOL) != 0u);
    const uint hierOff = inst.ClusterAndReserved.y;
    const uint effectiveClusterIdx = isVPAG
        ? uint(rec.BaseVertex)
        : ((sc.ClusterIndex != KITE_CDAG_INVALID_INDEX)
            ? sc.ClusterIndex
            : rec.ClusterIndex);
    if (effectiveClusterIdx != KITE_CDAG_INVALID_INDEX &&
        hierOff != 0xFFFFFFFFu &&
        (hierOff & 3u) == 0u &&
        hierOff + 64u <= activeArenaBytes)
    {
        const uint magic = readFromDeformed ? g_DeformedArena.Load(hierOff) : g_GeometryArena.Load(hierOff);
        if (magic == KITE_CBVH_MAGIC)
        {
            const uint totalNodes = readFromDeformed ? g_DeformedArena.Load(hierOff + 24u) : g_GeometryArena.Load(hierOff + 24u);
            const uint dagNodesOff = readFromDeformed ? g_DeformedArena.Load(hierOff + 40u) : g_GeometryArena.Load(hierOff + 40u);
            if (effectiveClusterIdx < totalNodes &&
                (dagNodesOff & 3u) == 0u &&
                hierOff + dagNodesOff + (effectiveClusterIdx + 1u) * 96u <= activeArenaBytes)
            {
                GPUClusterDAGNode node = (GPUClusterDAGNode)0;
                if (readFromDeformed)
                {
                    node = KiteLoadDAGNode(g_DeformedArena, hierOff, dagNodesOff, effectiveClusterIdx);
                }
                else
                {
                    node = KiteLoadDAGNode(g_GeometryArena, hierOff, dagNodesOff, effectiveClusterIdx);
                }
                dagLevel = node.IndexRangeAndMeta.z;
                parentGroup = node.LinksAndFlags.y;
            }
        }
        else if (magic == KITE_CDAG_MAGIC && !readFromDeformed)
        {
            const GPUClusterDAGHeader hdr = KiteLoadDAGHeader(g_GeometryArena, hierOff);
            if (effectiveClusterIdx < hdr.NodeCount &&
                (hdr.NodesByteOffset & 3u) == 0u &&
                hierOff + hdr.NodesByteOffset + (effectiveClusterIdx + 1u) * 96u <= activeArenaBytes)
            {
                const GPUClusterDAGNode node = KiteLoadDAGNode(g_GeometryArena, hierOff, hdr.NodesByteOffset, effectiveClusterIdx);
                dagLevel = node.IndexRangeAndMeta.z;
                parentGroup = node.LinksAndFlags.y;
            }
        }
    }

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
            else if (isVPAG ||
                     (sc.Flags & KITE_SELECTED_CLUSTER_QUANTIZED_CDAG) != 0u ||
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
    else if (u_Mode == KITE_NANITE_VIS_MODE_VSM_PAGES)
    {
        uint vsmViewIdx = 0u;
        uint2 vsmPageXY = uint2(0u, 0u);
        uint vsmEntry = 0u;
        float2 vsmFrac = float2(0.5f, 0.5f);
        if (LookupVSMVisPage(px, vsmViewIdx, vsmPageXY, vsmEntry, vsmFrac))
        {
            rgb = IDToBrightColor(vsmViewIdx * 16384u + vsmPageXY.y * 128u + vsmPageXY.x + 11u, 0.80f, 0.92f);
            if (showBorders && (vsmFrac.x < 0.04f || vsmFrac.x > 0.96f || vsmFrac.y < 0.04f || vsmFrac.y > 0.96f))
            {
                rgb *= 0.35f;
            }
        }
        else
        {
            const float clusterShade = 0.86f + 0.14f * float(HashUint32(drawIdx + 17u) & 0xFFu) / 255.0f;
            rgb = float3(0.45f, 0.18f, 0.72f) * clusterShade;
        }
    }
    else if (u_Mode == KITE_NANITE_VIS_MODE_VSM_CACHE_HIT)
    {
        uint vsmViewIdx = 0u;
        uint2 vsmPageXY = uint2(0u, 0u);
        uint vsmEntry = 0u;
        float2 vsmFrac = float2(0.5f, 0.5f);
        if (LookupVSMVisPage(px, vsmViewIdx, vsmPageXY, vsmEntry, vsmFrac))
        {
            const bool mapped = (vsmEntry & KITE_VIS_VSM_PAGE_FLAG_MAPPED) != 0u;
            const bool dirty  = (vsmEntry & KITE_VIS_VSM_PAGE_FLAG_DIRTY) != 0u;
            const bool valid  = (vsmEntry & KITE_VIS_VSM_PAGE_FLAG_VALID) != 0u;
            if (mapped && valid && !dirty)      rgb = float3(0.10f, 0.88f, 0.32f);
            else if (mapped && dirty)           rgb = float3(0.96f, 0.24f, 0.14f);
            else if (mapped)                    rgb = float3(0.96f, 0.72f, 0.12f);
            else                                rgb = float3(0.20f, 0.22f, 0.86f);
            if (showBorders && (vsmFrac.x < 0.04f || vsmFrac.x > 0.96f || vsmFrac.y < 0.04f || vsmFrac.y > 0.96f))
            {
                rgb *= 0.60f;
            }
        }
        else
        {
            const float clusterShade = 0.86f + 0.14f * float(HashUint32(drawIdx + 29u) & 0xFFu) / 255.0f;
            rgb = float3(0.08f, 0.45f, 0.52f) * clusterShade;
        }
    }
    else if (u_Mode == KITE_NANITE_VIS_MODE_SKELETAL_CLUSTERS)
    {
        const uint clusterSeed = instIdx * 4099u +
            ((effectiveClusterIdx != KITE_CDAG_INVALID_INDEX) ? effectiveClusterIdx : drawIdx) + 19u;
        if (isDeformed)
        {
            rgb = IDToBrightColor(clusterSeed, 0.92f, 0.98f);
        }
        else
        {
            rgb = float3(0.16f, 0.20f, 0.28f);
        }
        if (showBorders)
        {
            const uint myDraw = packedVisID >> 7u;
            const uint lDraw = LoadVisIDClamped(px + int2(-1, 0)) >> 7u;
            const uint rDraw = LoadVisIDClamped(px + int2( 1, 0)) >> 7u;
            const uint uDraw = LoadVisIDClamped(px + int2( 0,-1)) >> 7u;
            const uint dDraw = LoadVisIDClamped(px + int2( 0, 1)) >> 7u;
            if (lDraw != myDraw || rDraw != myDraw || uDraw != myDraw || dDraw != myDraw)
            {
                rgb *= (isDeformed ? 0.30f : 0.70f);
            }
        }
    }
    else if (u_Mode == KITE_NANITE_VIS_MODE_TESSELLATION_PATCHES)
    {
        const bool isTessCluster = (sc.Flags & KITE_SELECTED_CLUSTER_TESSELLATED) != 0u;
        const bool isDisplaced =
            ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_DISPLACEMENT) != 0u) ||
            ((rec.MaterialFlags & KITE_VIS_MATERIAL_FLAG_HAS_DISPLACEMENT) != 0u);
        const uint patchSeed = instIdx * 8191u +
            ((effectiveClusterIdx != KITE_CDAG_INVALID_INDEX) ? effectiveClusterIdx : drawIdx) * 31u + 3u;
        if (isTessCluster)
        {
            const float triTint = 0.84f + 0.16f * float(HashUint32(localTri * 19u + drawIdx) & 0xFFu) / 255.0f;
            rgb = IDToBrightColor(patchSeed, 0.90f, 0.96f) * triTint;
        }
        else if (isDisplaced)
        {
            rgb = float3(0.96f, 0.62f, 0.14f);
        }
        else
        {
            const float clusterShade = 0.86f + 0.14f * float(HashUint32(drawIdx + 13u) & 0xFFu) / 255.0f;
            rgb = float3(0.14f, 0.44f, 0.56f) * clusterShade;
        }
        if (showBorders)
        {
            const uint lVis = LoadVisIDClamped(px + int2(-1, 0));
            const uint rVis = LoadVisIDClamped(px + int2( 1, 0));
            const uint uVis = LoadVisIDClamped(px + int2( 0,-1));
            const uint dVis = LoadVisIDClamped(px + int2( 0, 1));
            if (isTessCluster && (lVis != packedVisID || rVis != packedVisID || uVis != packedVisID || dVis != packedVisID))
            {
                rgb *= 0.45f;
            }
            else if ((lVis >> 7u) != (packedVisID >> 7u) || (rVis >> 7u) != (packedVisID >> 7u) ||
                     (uVis >> 7u) != (packedVisID >> 7u) || (dVis >> 7u) != (packedVisID >> 7u))
            {
                rgb *= 0.65f;
            }
        }
    }
    else if (u_Mode == KITE_NANITE_VIS_MODE_VIRTUAL_SPLAT_PAGES)
    {
        const float depth = g_SceneDepth.Load(int3(px, 0));
        if (KiteIsValidSceneDepth(depth))
        {
            const float ndcX = ((float(px.x) + 0.5f) / max(float(u_Width), 1.0f)) * 2.0f - 1.0f;
            const float ndcY = 1.0f - ((float(px.y) + 0.5f) / max(float(u_Height), 1.0f)) * 2.0f;
            const float4 clipH = mul(u_InvViewProjection, float4(ndcX, ndcY, depth, 1.0f));
            const float3 worldPos = (abs(clipH.w) > 1e-6f) ? (clipH.xyz / clipH.w) : float3(0.0f, 0.0f, 0.0f);
            const float2 splatCoord = worldPos.xz / 16.0f;
            const int2 pageCoord = int2(floor(splatCoord));
            const float2 pageFrac = frac(splatCoord);
            const uint pageHash = (asuint(pageCoord.x) * 73856093u) ^ (asuint(pageCoord.y) * 19349663u) ^ 0x5Au;
            rgb = IDToBrightColor(pageHash, 0.80f, 0.90f);
            if ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_INSTANCED_FOLIAGE) != 0u)
            {
                rgb = lerp(rgb, float3(0.24f, 0.92f, 0.36f), 0.35f);
            }
            if (showBorders && (pageFrac.x < 0.035f || pageFrac.x > 0.965f || pageFrac.y < 0.035f || pageFrac.y > 0.965f))
            {
                rgb *= 0.32f;
            }
        }
        else
        {
            rgb = IDToBrightColor(instIdx * 131u + 5u, 0.70f, 0.82f);
        }
    }
    else if (u_Mode == KITE_NANITE_VIS_MODE_STREAMING_RESIDENCY)
    {
        const bool hasVPAGInst = (inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_VPAG_STREAMING) != 0u;
        const bool isCoarser = (sc.Flags & KITE_SELECTED_CLUSTER_COARSER_CUT) != 0u;
        const float shade = 0.84f + 0.16f * float(HashUint32(parentGroup ^ (effectiveClusterIdx >> 4u)) & 0xFFu) / 255.0f;
        if (u_PageStateCount > 0u)
        {
            const uint clIdx = (effectiveClusterIdx != KITE_CDAG_INVALID_INDEX) ? effectiveClusterIdx : 0u;
            const uint pageIdx = min(clIdx / max(u_ClustersPerPage, 1u), u_PageStateCount - 1u);
            const uint st = g_PageStates[pageIdx];
            if (st == 0u)      rgb = float3(0.95f, 0.14f, 0.14f);
            else if (st == 1u) rgb = float3(0.98f, 0.56f, 0.10f);
            else if (st == 2u) rgb = float3(0.10f, 0.80f, 0.72f) * shade;
            else               rgb = float3(0.18f, 0.92f, 0.36f) * shade;
        }
        else if (isCoarser)
        {
            rgb = float3(0.98f, 0.56f, 0.10f) * shade;
        }
        else if (isVPAG)
        {
            rgb = float3(0.14f, 0.90f, 0.44f) * shade;
        }
        else if (hasVPAGInst)
        {
            rgb = float3(0.14f, 0.72f, 0.94f) * shade;
        }
        else if (isDeformed)
        {
            rgb = float3(0.62f, 0.34f, 0.92f) * shade;
        }
        else
        {
            rgb = float3(0.24f, 0.30f, 0.38f);
        }
        if (showBorders)
        {
            const uint myDraw = packedVisID >> 7u;
            if ((LoadVisIDClamped(px + int2(-1, 0)) >> 7u) != myDraw ||
                (LoadVisIDClamped(px + int2( 1, 0)) >> 7u) != myDraw ||
                (LoadVisIDClamped(px + int2( 0,-1)) >> 7u) != myDraw ||
                (LoadVisIDClamped(px + int2( 0, 1)) >> 7u) != myDraw)
            {
                rgb *= 0.40f;
            }
        }
    }

    if ((u_Flags & KITE_NANITE_VIS_FLAG_LINEAR_OUTPUT) != 0u)
    {
        rgb = pow(max(rgb, 0.0f), 2.2f);
    }
    return float4(saturate(rgb), 1.0f);
}
