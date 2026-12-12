// VisBufferSWRasterProgrammable.hlsl — M44-C1.2 Programmable 64-bit Compute SW Rasterizer (SM 6.6)
// Rasterizes sub-pixel Cutout / Foliage clusters from g_ProgrammableQueue with early-Z rejection
// prior to bindless space9 SampleLevel alpha testing and deterministic foliage wind bend.

#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"
#include "VisBuffer64Common.hlsli"

#define KITE_SWRASTER_MODE_INDIRECT_QUEUE     1u
#define KITE_SWRASTER_MODE_EXPLICIT_CULL      2u
#define KITE_SWRASTER_MODE_ENABLE_STATS       4u
#define KITE_SWRASTER_MODE_DISABLE_EARLY_Z    8u
#define KITE_SWRASTER_PROG_FLAG_WIND_BEND     1u

#define KITE_SWRASTER_MAX_VERTS               64u
#define KITE_SWRASTER_MAX_TRIS                126u
#define KITE_SWRASTER_HASH_SLOTS              128u

#ifndef KITE_BINDLESS_CUBE_CAPACITY
#define KITE_BINDLESS_CUBE_CAPACITY 64
#endif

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
    uint4    u_Reserved1; // x=asuint(timeSec), y=asuint(windStrength), z=asuint(windFreq), w=progFlags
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

StructuredBuffer<GPUInstanceData>    g_Instances         : register(t0, space8);
StructuredBuffer<GPUSelectedCluster> g_SelectedClusters  : register(t1, space8);
ByteAddressBuffer                    g_GeometryArena     : register(t2, space8);
StructuredBuffer<uint>               g_ProgrammableQueue : register(t3, space8);
ByteAddressBuffer                    g_DeformedArena     : register(t4, space8);
ByteAddressBuffer                    g_VGPagePool        : register(t5, space8);

struct GPUBindlessMaterialRecord {
    float4 BaseColor;
    float4 SecondaryColor;
    float4 PBRParams;
    float4 UVAndCoat;
    float4 ExtraMaterial;
    float4 SheenAndSSS; // w = AlphaCutoff on Cutout materials
    uint4  TextureIndices0;
    uint4  TextureIndices1AndMeta;
};

StructuredBuffer<GPUBindlessMaterialRecord> g_BindlessMaterials    : register(t0, space9);
ByteAddressBuffer                           g_MaterialGraphParamHeap : register(t1, space9);
TextureCube                                 g_BindlessTexturesCube[KITE_BINDLESS_CUBE_CAPACITY] : register(t16, space9);
Texture2D                                   g_BindlessTextures2D[]   : register(t2048, space9);
SamplerState                                g_BindlessSamplers[]     : register(s2600, space9);

groupshared uint   gs_HashKey[KITE_SWRASTER_HASH_SLOTS];
groupshared uint   gs_HashVal[KITE_SWRASTER_HASH_SLOTS];
groupshared uint   gs_UniqueVertGlobalIdx[KITE_SWRASTER_MAX_VERTS];
groupshared uint   gs_UniqueVertCount;
groupshared uint   gs_OverflowFallback;
groupshared uint3  gs_TriLocalIndices[KITE_SWRASTER_MAX_TRIS];
groupshared float4 gs_ClipPos[KITE_SWRASTER_MAX_VERTS];
groupshared float2 gs_UV[KITE_SWRASTER_MAX_VERTS];
groupshared float  gs_InvW[KITE_SWRASTER_MAX_VERTS];
groupshared uint   gs_GroupTrisProc;
groupshared uint   gs_GroupTrisRast;
groupshared uint   gs_GroupPixels;

groupshared uint   gs_MatTexIdx;
groupshared uint   gs_MatSmpIdx;
groupshared uint   gs_MatShadingMode;
groupshared uint   gs_MatTexFlags;
groupshared float  gs_MatBaseAlpha;
groupshared float  gs_MatAlphaCutoff;
groupshared float4 gs_MatUVAndCoat;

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

bool SWPassesEarlyZ(uint px, uint py, uint64_t key)
{
    if ((u_ModeFlags & KITE_SWRASTER_MODE_DISABLE_EARLY_Z) != 0u)
    {
        return true;
    }
#if defined(KITE_VISBUFFER64_USE_BUFFER_FALLBACK)
    const uint swizzleIdx = KiteVisBuffer64SwizzleIndex(px, py, u_TilesX);
    return u_VisBuffer64Buf[swizzleIdx] < key;
#else
    return u_VisBuffer64[uint2(px, py)] < key;
#endif
}

void SWCommitPixel64(uint px, uint py, uint64_t key)
{
#if defined(KITE_VISBUFFER64_USE_BUFFER_FALLBACK)
    const uint swizzleIdx = KiteVisBuffer64SwizzleIndex(px, py, u_TilesX);
    InterlockedMax(u_VisBuffer64Buf[swizzleIdx], key);
#else
    InterlockedMax(u_VisBuffer64[uint2(px, py)], key);
#endif
}

float3 ApplyProgrammableWindWPO(float3 localPos, GPUInstanceData inst)
{
    if ((u_Reserved1.w & KITE_SWRASTER_PROG_FLAG_WIND_BEND) == 0u ||
        (inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_INSTANCED_FOLIAGE) == 0u)
    {
        return localPos;
    }
    const float windStrength = asfloat(u_Reserved1.y);
    if (windStrength <= 1e-4f || localPos.y <= 0.0f)
    {
        return localPos;
    }
    const float timeSec = asfloat(u_Reserved1.x);
    const float windFreq = max(asfloat(u_Reserved1.z), 0.1f);
    const float phase = timeSec * windFreq +
                        inst.WorldCol3.x * 0.37f +
                        inst.WorldCol3.z * 0.53f +
                        float(inst.IdentityAndGeneration.z & 255u) * 0.024f;
    const float hWeight = saturate(localPos.y);
    const float sway = sin(phase) * windStrength * hWeight * hWeight * 0.12f;
    return localPos + float3(sway, 0.0f, sway * 0.35f);
}

bool SWEvalCutoutAlpha(
    bool cutoutAlphaActive,
    float b1, float b2,
    float invW0, float invW1, float invW2,
    float2 uv0, float2 uv1, float2 uv2)
{
    if (!cutoutAlphaActive)
    {
        return true;
    }
    const float b0 = max(0.0f, 1.0f - b1 - b2);
    const float w0 = b0 * invW0;
    const float w1 = b1 * invW1;
    const float w2 = b2 * invW2;
    const float wSum = w0 + w1 + w2;
    const float2 rawUV = (wSum > 1e-8f)
        ? ((uv0 * w0 + uv1 * w1 + uv2 * w2) / wSum)
        : (uv0 * b0 + uv1 * b1 + uv2 * b2);
    const float2 uv = (gs_MatShadingMode >= 5u)
        ? (rawUV * gs_MatUVAndCoat.xy + gs_MatUVAndCoat.zw)
        : (rawUV * max(0.01f, gs_MatUVAndCoat.x));

    float alpha = gs_MatBaseAlpha;
    if ((gs_MatTexFlags & 8u) != 0u)
    {
        alpha *= g_BindlessTextures2D[NonUniformResourceIndex(gs_MatTexIdx)].SampleLevel(
            g_BindlessSamplers[NonUniformResourceIndex(gs_MatSmpIdx)], uv, 0.0f).a;
    }
    return alpha >= gs_MatAlphaCutoff;
}

[numthreads(128, 1, 1)]
void CSVisBufferSWRasterProgrammable(uint3 gid : SV_GroupID, uint gtid : SV_GroupThreadID)
{
    uint cluster = gid.x + gid.y * 64u;
    if (cluster >= u_ClusterCount || u_ViewportWidth == 0u || u_ViewportHeight == 0u)
    {
        return;
    }

    const uint selectedIdx = ((u_ModeFlags & KITE_SWRASTER_MODE_INDIRECT_QUEUE) != 0u)
        ? g_ProgrammableQueue[cluster]
        : (u_ClusterBaseOffset + cluster);
    if (selectedIdx == 0xFFFFFFFFu) return;

    const GPUSelectedCluster sc = g_SelectedClusters[selectedIdx];
    if ((u_ModeFlags & KITE_SWRASTER_MODE_INDIRECT_QUEUE) != 0u &&
        (sc.Flags & KITE_SELECTED_CLUSTER_TESSELLATED) != 0u)
    {
        return;
    }
    const GPUInstanceData inst = g_Instances[sc.InstanceIndex];

    gs_HashKey[gtid] = 0xFFFFFFFFu;
    gs_HashVal[gtid] = 0xFFFFFFFFu;
    if (gtid == 0u)
    {
        gs_UniqueVertCount = 0u;
        gs_OverflowFallback = 0u;
        gs_GroupTrisProc = 0u;
        gs_GroupTrisRast = 0u;
        gs_GroupPixels = 0u;

        const GPUBindlessMaterialRecord mat = g_BindlessMaterials[sc.MaterialIndex];
        const uint packedMeta = mat.TextureIndices1AndMeta.z;
        gs_MatTexIdx = mat.TextureIndices0.x;
        gs_MatSmpIdx = packedMeta & 0xFFu;
        gs_MatShadingMode = (packedMeta >> 8u) & 0xFFu;
        gs_MatTexFlags = (packedMeta >> 16u) & 0xFFFFu;
        gs_MatBaseAlpha = mat.BaseColor.a;
        gs_MatAlphaCutoff = saturate(mat.SheenAndSSS.w);
        gs_MatUVAndCoat = mat.UVAndCoat;
    }
    GroupMemoryBarrierWithGroupSync();

    const bool isDeformed = ((sc.Flags & KITE_SELECTED_CLUSTER_DEFORMED_ARENA) != 0u) ||
                            ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_DEFORMED_ARENA) != 0u);
    const bool isVPAG = ((sc.Flags & KITE_SELECTED_CLUSTER_VPAG_PAGE_POOL) != 0u) && !isDeformed;
    const bool useQuantizedCDAG = ((sc.Flags & KITE_SELECTED_CLUSTER_QUANTIZED_CDAG) != 0u) && !isDeformed && !isVPAG;
    const bool cutoutAlphaActive =
        ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_CUTOUT) != 0u) ||
        ((gs_MatTexFlags & KITE_VIS_MATERIAL_FLAG_CUTOUT) != 0u);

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
                const KiteDecodedClusterVertex qv = KiteDecodeQuantizedClusterVertex(
                    g_VGPagePool, sc.FirstIndex, qCluster, gtid);
                const float3 displacedLocal = ApplyProgrammableWindWPO(qv.Position, inst);
                const float4 cp = mul(u_ViewProjection, KiteInstanceTransformPoint(inst, displacedLocal));
                gs_ClipPos[gtid] = cp;
                gs_UV[gtid] = qv.UV0;
                gs_InvW[gtid] = (abs(cp.w) > 1e-6f) ? (1.0f / cp.w) : 0.0f;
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
                const KiteDecodedClusterVertex qv = KiteDecodeQuantizedClusterVertex(
                    g_GeometryArena, sc.FirstIndex, qCluster, gtid);
                const float3 displacedLocal = ApplyProgrammableWindWPO(qv.Position, inst);
                const float4 cp = mul(u_ViewProjection, KiteInstanceTransformPoint(inst, displacedLocal));
                gs_ClipPos[gtid] = cp;
                gs_UV[gtid] = qv.UV0;
                gs_InvW[gtid] = (abs(cp.w) > 1e-6f) ? (1.0f / cp.w) : 0.0f;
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
            const float2 uv = asfloat(isDeformed ? g_DeformedArena.Load2(posByte + 40u) : g_GeometryArena.Load2(posByte + 40u));
            const float3 displacedLocal = ApplyProgrammableWindWPO(localPos, inst);
            const float4 cp = mul(u_ViewProjection, KiteInstanceTransformPoint(inst, displacedLocal));
            gs_ClipPos[gtid] = cp;
            gs_UV[gtid] = uv;
            gs_InvW[gtid] = (abs(cp.w) > 1e-6f) ? (1.0f / cp.w) : 0.0f;
        }
        GroupMemoryBarrierWithGroupSync();
    }

    uint cullMode = 0u;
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

        float4 c0, c1, c2;
        float2 uv0, uv1, uv2;
        float  invW0, invW1, invW2;
        if (gs_OverflowFallback == 0u)
        {
            const uint3 l = gs_TriLocalIndices[gtid];
            c0 = gs_ClipPos[l.x]; c1 = gs_ClipPos[l.y]; c2 = gs_ClipPos[l.z];
            uv0 = gs_UV[l.x];     uv1 = gs_UV[l.y];     uv2 = gs_UV[l.z];
            invW0 = gs_InvW[l.x]; invW1 = gs_InvW[l.y]; invW2 = gs_InvW[l.z];
        }
        else
        {
            const uint b0 = triGlobalVerts.x * 64u;
            const uint b1 = triGlobalVerts.y * 64u;
            const uint b2 = triGlobalVerts.z * 64u;
            const float3 lp0 = ApplyProgrammableWindWPO(asfloat(isDeformed ? g_DeformedArena.Load3(b0) : g_GeometryArena.Load3(b0)), inst);
            const float3 lp1 = ApplyProgrammableWindWPO(asfloat(isDeformed ? g_DeformedArena.Load3(b1) : g_GeometryArena.Load3(b1)), inst);
            const float3 lp2 = ApplyProgrammableWindWPO(asfloat(isDeformed ? g_DeformedArena.Load3(b2) : g_GeometryArena.Load3(b2)), inst);
            c0 = mul(u_ViewProjection, KiteInstanceTransformPoint(inst, lp0));
            c1 = mul(u_ViewProjection, KiteInstanceTransformPoint(inst, lp1));
            c2 = mul(u_ViewProjection, KiteInstanceTransformPoint(inst, lp2));
            uv0 = asfloat(isDeformed ? g_DeformedArena.Load2(b0 + 40u) : g_GeometryArena.Load2(b0 + 40u));
            uv1 = asfloat(isDeformed ? g_DeformedArena.Load2(b1 + 40u) : g_GeometryArena.Load2(b1 + 40u));
            uv2 = asfloat(isDeformed ? g_DeformedArena.Load2(b2 + 40u) : g_GeometryArena.Load2(b2 + 40u));
            invW0 = (abs(c0.w) > 1e-6f) ? (1.0f / c0.w) : 0.0f;
            invW1 = (abs(c1.w) > 1e-6f) ? (1.0f / c1.w) : 0.0f;
            invW2 = (abs(c2.w) > 1e-6f) ? (1.0f / c2.w) : 0.0f;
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
            const float2 p0 = float2(ndc0.x * 0.5f + 0.5f, 0.5f - ndc0.y * 0.5f) * vpSize;
            const float2 p1 = float2(ndc1.x * 0.5f + 0.5f, 0.5f - ndc1.y * 0.5f) * vpSize;
            const float2 p2 = float2(ndc2.x * 0.5f + 0.5f, 0.5f - ndc2.y * 0.5f) * vpSize;

            int2 v0 = int2(floor(clamp(p0 * 256.0f + 0.5f, -2147483000.0f, 2147483000.0f)));
            int2 v1 = int2(floor(clamp(p1 * 256.0f + 0.5f, -2147483000.0f, 2147483000.0f)));
            int2 v2 = int2(floor(clamp(p2 * 256.0f + 0.5f, -2147483000.0f, 2147483000.0f)));
            float z0 = ndc0.z;
            float z1 = ndc1.z;
            float z2 = ndc2.z;

            int64_t area2 = int64_t(v1.x - v0.x) * int64_t(v2.y - v0.y) -
                            int64_t(v1.y - v0.y) * int64_t(v2.x - v0.x);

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
                    const float2 tmpUV = uv1; uv1 = uv2; uv2 = tmpUV;
                    const float tmpIW = invW1; invW1 = invW2; invW2 = tmpIW;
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
                                    const uint64_t key = KitePackVisBuffer64Key(depth, packedVisID);
                                    if (SWPassesEarlyZ(uint(minX), uint(minY), key) &&
                                        SWEvalCutoutAlpha(cutoutAlphaActive, b1, b2, invW0, invW1, invW2, uv0, uv1, uv2))
                                    {
                                        SWCommitPixel64(uint(minX), uint(minY), key);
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
                                            const uint64_t key = KitePackVisBuffer64Key(depth, packedVisID);
                                            if (SWPassesEarlyZ(uint(px), uint(py), key) &&
                                                SWEvalCutoutAlpha(cutoutAlphaActive, b1, b2, invW0, invW1, invW2, uv0, uv1, uv2))
                                            {
                                                SWCommitPixel64(uint(px), uint(py), key);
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
                                        const uint64_t key = KitePackVisBuffer64Key(depth, packedVisID);
                                        if (SWPassesEarlyZ(uint(px), uint(py), key) &&
                                            SWEvalCutoutAlpha(cutoutAlphaActive, b1, b2, invW0, invW1, invW2, uv0, uv1, uv2))
                                        {
                                            SWCommitPixel64(uint(px), uint(py), key);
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
