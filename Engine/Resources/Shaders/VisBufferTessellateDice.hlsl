// VisBufferTessellateDice.hlsl — M44-D1.1 Watertight Adaptive GPU Tessellation & Micropolygon Dicer (SM 6.6)
// Dices eligible clusters into watertight shared-edge barycentric micro-triangles in-register,
// evaluates normal-aligned scalar displacement (SampleLevel or deterministic procedural height),
// and commits Reversed-Z 64-bit Visibility keys directly to VisBuffer64 via InterlockedMax.

#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"
#include "VisBuffer64Common.hlsli"
#include "SurfaceParallaxCommon.hlsli"

#define KITE_SWRASTER_MODE_INDIRECT_QUEUE     1u
#define KITE_SWRASTER_MODE_EXPLICIT_CULL      2u
#define KITE_SWRASTER_MODE_ENABLE_STATS       4u
#define KITE_SWRASTER_MODE_DISABLE_EARLY_Z    8u

#define KITE_TESS_MAX_VERTS                   64u
#define KITE_TESS_MAX_TRIS                    126u
#define KITE_TESS_HASH_SLOTS                  128u

#ifndef KITE_BINDLESS_CUBE_CAPACITY
#define KITE_BINDLESS_CUBE_CAPACITY 64
#endif

cbuffer VisBufferTessDiceCB : register(b0, space0)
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
    // x=asuint(dispMagnitude), y=asuint(dispCenter), z=asuint(targetEdgePx), w=maxSubdiv | (flags << 8)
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
RWStructuredBuffer<uint>     g_TessStats      : register(u1, space2);

StructuredBuffer<GPUInstanceData>    g_Instances         : register(t0, space8);
StructuredBuffer<GPUSelectedCluster> g_SelectedClusters  : register(t1, space8);
ByteAddressBuffer                    g_GeometryArena     : register(t2, space8);
StructuredBuffer<uint>               g_TessClusterQueue  : register(t3, space8);
ByteAddressBuffer                    g_DeformedArena     : register(t4, space8);
ByteAddressBuffer                    g_VGPagePool        : register(t5, space8);

struct GPUBindlessMaterialRecord {
    float4 BaseColor;
    float4 SecondaryColor;
    float4 PBRParams;
    float4 UVAndCoat;
    float4 ExtraMaterial;
    float4 SheenAndSSS;
    uint4  TextureIndices0;
    uint4  TextureIndices1AndMeta;
};

struct GPUMaterialReliefRecord {
    float4 ReliefParams;     // x=HeightScale, y=ParallaxReferencePlane, z=POMSelfShadowStrength, w=DisplacementMagnitude
    uint4  HeightMapAndMeta; // x=HeightMapTexIdx (space9), y=DisplacementCenterBits, z=PackedReliefMeta, w=Reserved
};

StructuredBuffer<GPUBindlessMaterialRecord> g_BindlessMaterials    : register(t0, space9);
ByteAddressBuffer                           g_MaterialGraphParamHeap : register(t1, space9);
StructuredBuffer<GPUMaterialReliefRecord>   g_MaterialReliefRecords  : register(t2, space9);
TextureCube                                 g_BindlessTexturesCube[KITE_BINDLESS_CUBE_CAPACITY] : register(t16, space9);
Texture2D                                   g_BindlessTextures2D[]   : register(t2048, space9);
SamplerState                                g_BindlessSamplers[]     : register(s2600, space9);

groupshared uint   gs_HashKey[KITE_TESS_HASH_SLOTS];
groupshared uint   gs_HashVal[KITE_TESS_HASH_SLOTS];
groupshared uint   gs_UniqueVertGlobalIdx[KITE_TESS_MAX_VERTS];
groupshared uint   gs_UniqueVertCount;
groupshared uint   gs_OverflowFallback;
groupshared uint3  gs_TriLocalIndices[KITE_TESS_MAX_TRIS];
groupshared float3 gs_WorldPos[KITE_TESS_MAX_VERTS];
groupshared float3 gs_WorldNormal[KITE_TESS_MAX_VERTS];
groupshared float2 gs_UV[KITE_TESS_MAX_VERTS];
groupshared uint   gs_GroupMicroGenerated;
groupshared uint   gs_GroupMicroRast;
groupshared uint   gs_GroupPixels;

groupshared uint   gs_MatTexIdx;
groupshared uint   gs_MatSmpIdx;
groupshared uint   gs_MatShadingMode;
groupshared uint   gs_MatTexFlags;
groupshared float4 gs_MatUVAndCoat;
groupshared uint   gs_ORMHeightTexIdx;
groupshared uint   gs_Splat1TexIdx;
groupshared uint   gs_ReliefHeightTexIdx;
groupshared uint   gs_ReliefMeta;
groupshared uint   gs_ReliefExtra;
groupshared float  gs_ReliefDispMag;
groupshared float  gs_ReliefDispCenter;
groupshared float4 gs_TerrainTiling0;
groupshared float4 gs_TerrainTiling1;
groupshared float4 gs_TerrainChunkRect;
groupshared uint   gs_TerrainLayerCount;

uint TessInsertUniqueVertex(uint globalVertIdx)
{
    uint h = (globalVertIdx * 2654435761u) & (KITE_TESS_HASH_SLOTS - 1u);
    [loop]
    for (uint step = 0u; step < KITE_TESS_HASH_SLOTS; ++step)
    {
        uint slot = (h + step) & (KITE_TESS_HASH_SLOTS - 1u);
        uint prev = 0xFFFFFFFFu;
        InterlockedCompareExchange(gs_HashKey[slot], 0xFFFFFFFFu, globalVertIdx, prev);
        if (prev == 0xFFFFFFFFu || prev == globalVertIdx)
        {
            return slot;
        }
    }
    return 0u;
}

uint TessLookupLocalVertex(uint globalVertIdx)
{
    uint h = (globalVertIdx * 2654435761u) & (KITE_TESS_HASH_SLOTS - 1u);
    [loop]
    for (uint step = 0u; step < KITE_TESS_HASH_SLOTS; ++step)
    {
        uint slot = (h + step) & (KITE_TESS_HASH_SLOTS - 1u);
        if (gs_HashKey[slot] == globalVertIdx)
        {
            uint localV = gs_HashVal[slot];
            return (localV < KITE_TESS_MAX_VERTS) ? localV : 0u;
        }
    }
    return 0u;
}

bool TessIsTopLeftEdge(int2 a, int2 b)
{
    return (b.y < a.y) || (b.y == a.y && b.x > a.x);
}

int TessEdgeFunc32(int2 a, int2 b, int2 p)
{
    return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
}

int64_t TessEdgeFunc64(int2 a, int2 b, int2 p)
{
    return int64_t(b.x - a.x) * int64_t(p.y - a.y) - int64_t(b.y - a.y) * int64_t(p.x - a.x);
}

bool TessPassesEarlyZ(uint px, uint py, uint64_t key)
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

void TessCommitPixel64(uint px, uint py, uint64_t key)
{
#if defined(KITE_VISBUFFER64_USE_BUFFER_FALLBACK)
    const uint swizzleIdx = KiteVisBuffer64SwizzleIndex(px, py, u_TilesX);
    InterlockedMax(u_VisBuffer64Buf[swizzleIdx], key);
#else
    InterlockedMax(u_VisBuffer64[uint2(px, py)], key);
#endif
}

float3 TessTransformNormalWorld(GPUInstanceData inst, float3 localNormal)
{
    float3 wn =
        inst.WorldCol0.xyz * localNormal.x +
        inst.WorldCol1.xyz * localNormal.y +
        inst.WorldCol2.xyz * localNormal.z;
    float len2 = dot(wn, wn);
    return (len2 > 1e-12f) ? (wn * rsqrt(len2)) : float3(0.0f, 1.0f, 0.0f);
}

bool TessPosLess(float3 a, float3 b)
{
    if (a.x != b.x) return a.x < b.x;
    if (a.y != b.y) return a.y < b.y;
    return a.z < b.z;
}

uint TessComputeEdgeFactor(
    float3 pA,
    float3 pB,
    float2 vpSize,
    float targetEdgePx,
    uint maxSubdiv)
{
    // Canonicalize endpoint ordering so adjacent triangles compute bit-identical edge factors.
    float3 lo = pA;
    float3 hi = pB;
    if (TessPosLess(pB, pA))
    {
        lo = pB;
        hi = pA;
    }
    const float4 cLo = mul(u_ViewProjection, float4(lo, 1.0f));
    const float4 cHi = mul(u_ViewProjection, float4(hi, 1.0f));
    const float wLo = max(abs(cLo.w), 0.05f);
    const float wHi = max(abs(cHi.w), 0.05f);
    const float2 ndcLo = cLo.xy / wLo;
    const float2 ndcHi = cHi.xy / wHi;
    const float2 sLo = float2(ndcLo.x * 0.5f + 0.5f, 0.5f - ndcLo.y * 0.5f) * vpSize;
    const float2 sHi = float2(ndcHi.x * 0.5f + 0.5f, 0.5f - ndcHi.y * 0.5f) * vpSize;
    const float lenPx = length(sHi - sLo);
    const uint rawSubdiv = uint(ceil(lenPx / max(targetEdgePx, 0.5f)));
    return clamp(rawSubdiv, 1u, maxSubdiv);
}

struct TessMicroVertex
{
    float4 ClipPos;
};

float TessEvaluateReliefDisplacement(float2 rawUV, float3 worldPos, float effDispCenter)
{
    if (KiteReliefUsesTerrainAtlas(gs_ReliefMeta))
    {
        const float2 splatUV = saturate(rawUV) * gs_TerrainChunkRect.zw + gs_TerrainChunkRect.xy;
        const float4 sw0 = g_BindlessTextures2D[NonUniformResourceIndex(gs_MatTexIdx)].SampleLevel(
            g_BindlessSamplers[NonUniformResourceIndex(gs_MatSmpIdx)], splatUV, 0.0f);
        const float4 sw1 = (gs_TerrainLayerCount > 4u && gs_Splat1TexIdx != 0u)
            ? g_BindlessTextures2D[NonUniformResourceIndex(gs_Splat1TexIdx)].SampleLevel(
                g_BindlessSamplers[NonUniformResourceIndex(gs_MatSmpIdx)], splatUV, 0.0f)
            : float4(0.0f, 0.0f, 0.0f, 0.0f);

        float w[8];
        w[0] = sw0.x;
        w[1] = (gs_TerrainLayerCount > 1u) ? sw0.y : 0.0f;
        w[2] = (gs_TerrainLayerCount > 2u) ? sw0.z : 0.0f;
        w[3] = (gs_TerrainLayerCount > 3u) ? sw0.w : 0.0f;
        w[4] = (gs_TerrainLayerCount > 4u) ? sw1.x : 0.0f;
        w[5] = (gs_TerrainLayerCount > 5u) ? sw1.y : 0.0f;
        w[6] = (gs_TerrainLayerCount > 6u) ? sw1.z : 0.0f;
        w[7] = (gs_TerrainLayerCount > 7u) ? sw1.w : 0.0f;

        float lTile[8];
        lTile[0] = gs_TerrainTiling0.x; lTile[1] = gs_TerrainTiling0.y;
        lTile[2] = gs_TerrainTiling0.z; lTile[3] = gs_TerrainTiling0.w;
        lTile[4] = gs_TerrainTiling1.x; lTile[5] = gs_TerrainTiling1.y;
        lTile[6] = gs_TerrainTiling1.z; lTile[7] = gs_TerrainTiling1.w;

        float hAccum = 0.0f;
        float wAccum = 0.0f;
        const float2 cellScale = float2(0.25f, 0.5f);
        [unroll] for (uint i = 0u; i < 8u; ++i)
        {
            if (w[i] > 0.01f)
            {
                const float ts = max(1e-4f, lTile[i]);
                const float2 cellOff = float2(float(i & 3u), float(i >> 2u));
                const float2 atlasUV = (cellOff + clamp(frac(worldPos.xz * ts), 0.004f, 0.996f)) * cellScale;
                const float lh = g_BindlessTextures2D[NonUniformResourceIndex(gs_ReliefHeightTexIdx)].SampleLevel(
                    g_BindlessSamplers[NonUniformResourceIndex(gs_MatSmpIdx)], atlasUV, 0.0f).r;
                hAccum += lh * w[i];
                wAccum += w[i];
            }
        }
        return (wAccum > 1e-5f) ? (hAccum / wAccum) : effDispCenter;
    }

    const float2 uv = (gs_MatShadingMode >= 5u)
        ? (rawUV * gs_MatUVAndCoat.xy + gs_MatUVAndCoat.zw)
        : (rawUV * max(0.01f, gs_MatUVAndCoat.x));

    if ((gs_ReliefMeta & KITE_RELIEF_META_FLAG_HAS_HEIGHT_TEX) != 0u && gs_ReliefHeightTexIdx != 0u)
    {
        return saturate(g_BindlessTextures2D[NonUniformResourceIndex(gs_ReliefHeightTexIdx)].SampleLevel(
            g_BindlessSamplers[NonUniformResourceIndex(gs_MatSmpIdx)], uv, 0.0f).r);
    }
    if ((gs_ReliefMeta & KITE_RELIEF_META_FLAG_USE_ORM_ALPHA_HEIGHT) != 0u && gs_ORMHeightTexIdx != 0u)
    {
        const float4 ormSample = g_BindlessTextures2D[NonUniformResourceIndex(gs_ORMHeightTexIdx)].SampleLevel(
            g_BindlessSamplers[NonUniformResourceIndex(gs_MatSmpIdx)], uv, 0.0f);
        return KiteEvaluateTessellationHeightSample(ormSample, true, effDispCenter);
    }
    if ((gs_MatTexFlags & 8u) != 0u)
    {
        return g_BindlessTextures2D[NonUniformResourceIndex(gs_MatTexIdx)].SampleLevel(
            g_BindlessSamplers[NonUniformResourceIndex(gs_MatSmpIdx)], uv, 0.0f).r;
    }
    return 0.5f + 0.5f * sin(uv.x * 6.2831853f) * cos(uv.y * 6.2831853f);
}

void TessEvalCanonicalEdgeVertex(
    float3 pA, float3 nA, float2 uA,
    float3 pB, float3 nB, float2 uB,
    uint edgeSubdiv,
    uint gridCoordFromA,
    uint N,
    out float3 outPos,
    out float3 outNrm,
    out float2 outUV)
{
    const bool swapped = TessPosLess(pB, pA);
    const float3 pLo = swapped ? pB : pA;
    const float3 pHi = swapped ? pA : pB;
    const float3 nLo = swapped ? nB : nA;
    const float3 nHi = swapped ? nA : nB;
    const float2 uLo = swapped ? uB : uA;
    const float2 uHi = swapped ? uA : uB;
    const uint gridFromLo = swapped ? (N - gridCoordFromA) : gridCoordFromA;

    const float tRaw = float(gridFromLo) / float(N);
    const float k = round(tRaw * float(edgeSubdiv));
    const float t = saturate(k / float(edgeSubdiv));
    outPos = lerp(pLo, pHi, t);
    outNrm = normalize(lerp(nLo, nHi, t));
    outUV  = lerp(uLo, uHi, t);
}

TessMicroVertex TessEvalGridVertex(
    uint iu, uint iv, uint N,
    uint e01, uint e12, uint e20,
    float3 p0, float3 n0, float2 u0,
    float3 p1, float3 n1, float2 u1,
    float3 p2, float3 n2, float2 u2,
    float dispMag, float dispCenter)
{
    const uint iw = N - iu - iv;
    float3 wp;
    float3 wn;
    float2 uv;
    if (iv == 0u)
    {
        TessEvalCanonicalEdgeVertex(p0, n0, u0, p1, n1, u1, e01, iu, N, wp, wn, uv);
    }
    else if (iw == 0u)
    {
        TessEvalCanonicalEdgeVertex(p1, n1, u1, p2, n2, u2, e12, iv, N, wp, wn, uv);
    }
    else if (iu == 0u)
    {
        TessEvalCanonicalEdgeVertex(p2, n2, u2, p0, n0, u0, e20, iw, N, wp, wn, uv);
    }
    else
    {
        const float b0 = float(iw) / float(N);
        const float b1 = float(iu) / float(N);
        const float b2 = float(iv) / float(N);
        wp = p0 * b0 + p1 * b1 + p2 * b2;
        wn = normalize(n0 * b0 + n1 * b1 + n2 * b2);
        uv = u0 * b0 + u1 * b1 + u2 * b2;
    }

    const float effDispMag = (gs_ReliefDispMag > 1e-6f) ? gs_ReliefDispMag : dispMag;
    const float effDispCenter = (gs_ReliefDispMag > 1e-6f) ? gs_ReliefDispCenter : dispCenter;
    const float h = TessEvaluateReliefDisplacement(uv, wp, effDispCenter);
    const float fadeWeight = KiteComputeTessellationFadeWeight(wp, u_CameraPosAndNear.xyz, u_Reserved0);
    const bool isCurved = (min(dot(n0, n1), min(dot(n1, n2), dot(n2, n0))) < 0.9999f);
    const float poleWeight = (!KiteReliefUsesTerrainAtlas(gs_ReliefMeta) && isCurved)
        ? smoothstep(0.0f, 0.035f, min(uv.y, 1.0f - uv.y))
        : 1.0f;
    const float offset = (h - effDispCenter) * effDispMag * fadeWeight * poleWeight;
    wp += wn * offset;

    TessMicroVertex mv;
    mv.ClipPos = mul(u_ViewProjection, float4(wp, 1.0f));
    return mv;
}

void TessRasterizeMicroTri(
    float4 c0, float4 c1, float4 c2,
    float2 vpSize,
    uint cullMode,
    bool reverseWinding,
    uint packedVisID,
    inout uint localTrisRast,
    inout uint localPixelsWritten)
{
    if (c0.w <= 1e-6f || c1.w <= 1e-6f || c2.w <= 1e-6f) return;
    if ((c0.x < -c0.w && c1.x < -c1.w && c2.x < -c2.w) ||
        (c0.x >  c0.w && c1.x >  c1.w && c2.x >  c2.w) ||
        (c0.y < -c0.w && c1.y < -c1.w && c2.y < -c2.w) ||
        (c0.y >  c0.w && c1.y >  c1.w && c2.y >  c2.w) ||
        (c0.z <  0.0f  && c1.z <  0.0f  && c2.z <  0.0f) ||
        (c0.z >  c0.w && c1.z >  c1.w && c2.z >  c2.w))
    {
        return;
    }

    const float3 ndc0 = c0.xyz / c0.w;
    const float3 ndc1 = c1.xyz / c1.w;
    const float3 ndc2 = c2.xyz / c2.w;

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
    if ((area2 == int64_t(0)) ||
        (cullMode == 0u && frontSign <= int64_t(0)) ||
        (cullMode == 1u && frontSign >= int64_t(0)))
    {
        return;
    }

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
    if (minX > maxX || minY > maxY) return;

    const float invArea = 1.0f / float(area2);
    const int spanX = bbMaxX - bbMinX;
    const int spanY = bbMaxY - bbMinY;
    bool triTouchedPixel = false;

    if (spanX <= 20480 && spanY <= 20480)
    {
        const int bias0 = TessIsTopLeftEdge(v1, v2) ? 0 : -1;
        const int bias1 = TessIsTopLeftEdge(v2, v0) ? 0 : -1;
        const int bias2 = TessIsTopLeftEdge(v0, v1) ? 0 : -1;
        const int2 pStart = int2((minX << 8) + 128, (minY << 8) + 128);
        int e0Row = TessEdgeFunc32(v1, v2, pStart) + bias0;
        int e1Row = TessEdgeFunc32(v2, v0, pStart) + bias1;
        int e2Row = TessEdgeFunc32(v0, v1, pStart) + bias2;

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
                        if (TessPassesEarlyZ(uint(px), uint(py), key))
                        {
                            TessCommitPixel64(uint(px), uint(py), key);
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
    else
    {
        const int64_t bias0 = TessIsTopLeftEdge(v1, v2) ? int64_t(0) : int64_t(-1);
        const int64_t bias1 = TessIsTopLeftEdge(v2, v0) ? int64_t(0) : int64_t(-1);
        const int64_t bias2 = TessIsTopLeftEdge(v0, v1) ? int64_t(0) : int64_t(-1);
        const int2 pStart = int2((minX << 8) + 128, (minY << 8) + 128);
        int64_t e0Row = TessEdgeFunc64(v1, v2, pStart) + bias0;
        int64_t e1Row = TessEdgeFunc64(v2, v0, pStart) + bias1;
        int64_t e2Row = TessEdgeFunc64(v0, v1, pStart) + bias2;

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
                        if (TessPassesEarlyZ(uint(px), uint(py), key))
                        {
                            TessCommitPixel64(uint(px), uint(py), key);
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
        ++localTrisRast;
    }
}

[numthreads(1, 1, 1)]
void CSClearTessStats(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x == 0u)
    {
        g_TessStats[0] = 0u;
        g_TessStats[1] = 0u;
        g_TessStats[2] = 0u;
        g_TessStats[3] = 0u;
    }
}

[numthreads(128, 1, 1)]
void CSVisBufferTessellateDice(uint3 gid : SV_GroupID, uint gtid : SV_GroupThreadID)
{
    uint cluster = gid.x + gid.y * 64u;
    if (cluster >= u_ClusterCount || u_ViewportWidth == 0u || u_ViewportHeight == 0u)
    {
        return;
    }

    const uint selectedIdx = ((u_ModeFlags & KITE_SWRASTER_MODE_INDIRECT_QUEUE) != 0u)
        ? g_TessClusterQueue[cluster]
        : (u_ClusterBaseOffset + cluster);
    if (selectedIdx == 0xFFFFFFFFu) return;

    const GPUSelectedCluster sc = g_SelectedClusters[selectedIdx];
    if ((u_ModeFlags & KITE_SWRASTER_MODE_INDIRECT_QUEUE) != 0u &&
        (sc.Flags & KITE_SELECTED_CLUSTER_TESSELLATED) == 0u)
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
        gs_GroupMicroGenerated = 0u;
        gs_GroupMicroRast = 0u;
        gs_GroupPixels = 0u;

        const GPUBindlessMaterialRecord mat = g_BindlessMaterials[sc.MaterialIndex];
        const GPUMaterialReliefRecord relief = g_MaterialReliefRecords[sc.MaterialIndex];
        const uint packedMeta = mat.TextureIndices1AndMeta.z;
        gs_MatTexIdx = mat.TextureIndices0.x;
        gs_Splat1TexIdx = mat.TextureIndices0.y;
        gs_ORMHeightTexIdx = mat.TextureIndices0.z;
        gs_MatSmpIdx = packedMeta & 0xFFu;
        gs_MatShadingMode = (packedMeta >> 8u) & 0xFFu;
        gs_MatTexFlags = (packedMeta >> 16u) & 0xFFFFu;
        gs_MatUVAndCoat = mat.UVAndCoat;
        gs_ReliefHeightTexIdx = relief.HeightMapAndMeta.x;
        gs_ReliefDispCenter = asfloat(relief.HeightMapAndMeta.y);
        gs_ReliefMeta = relief.HeightMapAndMeta.z;
        gs_ReliefExtra = relief.HeightMapAndMeta.w;
        gs_ReliefDispMag = relief.ReliefParams.w;
        gs_TerrainTiling0 = mat.BaseColor;
        gs_TerrainTiling1 = mat.SecondaryColor;
        gs_TerrainChunkRect = mat.PBRParams;
        gs_TerrainLayerCount = clamp(uint(round(mat.ExtraMaterial.x)), 1u, 8u);
    }
    GroupMemoryBarrierWithGroupSync();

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
            triCount = min(qCluster.TriangleCount, KITE_TESS_MAX_TRIS);
            const uint qVertCount = min(qCluster.VertexCount, KITE_TESS_MAX_VERTS);
            if (gtid < triCount)
            {
                gs_TriLocalIndices[gtid] = KiteLoadClusterLocalTriangleIndices(
                    g_VGPagePool, sc.FirstIndex, qCluster, gtid);
            }
            if (gtid < qVertCount)
            {
                const KiteDecodedClusterVertex qv = KiteDecodeQuantizedClusterVertex(
                    g_VGPagePool, sc.FirstIndex, qCluster, gtid);
                gs_WorldPos[gtid] = KiteInstanceTransformPoint(inst, qv.Position).xyz;
                gs_WorldNormal[gtid] = TessTransformNormalWorld(inst, qv.Normal);
                gs_UV[gtid] = qv.UV0;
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
            triCount = min(qCluster.TriangleCount, KITE_TESS_MAX_TRIS);
            const uint qVertCount = min(qCluster.VertexCount, KITE_TESS_MAX_VERTS);
            if (gtid < triCount)
            {
                gs_TriLocalIndices[gtid] = KiteLoadClusterLocalTriangleIndices(
                    g_GeometryArena, sc.FirstIndex, qCluster, gtid);
            }
            if (gtid < qVertCount)
            {
                const KiteDecodedClusterVertex qv = KiteDecodeQuantizedClusterVertex(
                    g_GeometryArena, sc.FirstIndex, qCluster, gtid);
                gs_WorldPos[gtid] = KiteInstanceTransformPoint(inst, qv.Position).xyz;
                gs_WorldNormal[gtid] = TessTransformNormalWorld(inst, qv.Normal);
                gs_UV[gtid] = qv.UV0;
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }
    else
    {
        triCount = min(sc.IndexCount / 3u, KITE_TESS_MAX_TRIS);
        if (gtid < triCount)
        {
            const uint idxByte = (sc.FirstIndex + gtid * 3u) * 4u;
            const uint3 triIdx = isDeformed ? g_DeformedArena.Load3(idxByte) : g_GeometryArena.Load3(idxByte);
            triGlobalVerts = uint3(
                uint(max(0, sc.BaseVertex + int(triIdx.x))),
                uint(max(0, sc.BaseVertex + int(triIdx.y))),
                uint(max(0, sc.BaseVertex + int(triIdx.z))));
            TessInsertUniqueVertex(triGlobalVerts.x);
            TessInsertUniqueVertex(triGlobalVerts.y);
            TessInsertUniqueVertex(triGlobalVerts.z);
        }
        GroupMemoryBarrierWithGroupSync();

        if (gs_HashKey[gtid] != 0xFFFFFFFFu)
        {
            uint localV = 0u;
            InterlockedAdd(gs_UniqueVertCount, 1u, localV);
            if (localV < KITE_TESS_MAX_VERTS)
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

        const uint uniqueVertCount = min(gs_UniqueVertCount, KITE_TESS_MAX_VERTS);
        if (gtid < triCount && gs_OverflowFallback == 0u)
        {
            gs_TriLocalIndices[gtid] = uint3(
                TessLookupLocalVertex(triGlobalVerts.x),
                TessLookupLocalVertex(triGlobalVerts.y),
                TessLookupLocalVertex(triGlobalVerts.z));
        }

        if (gtid < uniqueVertCount && gs_OverflowFallback == 0u)
        {
            const uint posByte = gs_UniqueVertGlobalIdx[gtid] * 64u;
            const float3 localPos = asfloat(isDeformed ? g_DeformedArena.Load3(posByte) : g_GeometryArena.Load3(posByte));
            const float3 localNrm = asfloat(isDeformed ? g_DeformedArena.Load3(posByte + 12u) : g_GeometryArena.Load3(posByte + 12u));
            const float2 uv = asfloat(isDeformed ? g_DeformedArena.Load2(posByte + 40u) : g_GeometryArena.Load2(posByte + 40u));
            gs_WorldPos[gtid] = KiteInstanceTransformPoint(inst, localPos).xyz;
            gs_WorldNormal[gtid] = TessTransformNormalWorld(inst, localNrm);
            gs_UV[gtid] = uv;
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

    const float dispMag = asfloat(u_Reserved1.x);
    const float dispCenter = asfloat(u_Reserved1.y);
    const float targetEdgePx = max(asfloat(u_Reserved1.z), 0.5f);
    const uint maxSubdiv = clamp(u_Reserved1.w & 0xFFu, 1u, 8u);
    const float2 vpSize = float2(float(u_ViewportWidth), float(u_ViewportHeight));

    uint localMicroGenerated = 0u;
    uint localMicroRast = 0u;
    uint localPixelsWritten = 0u;

    if (gtid < triCount)
    {
        float3 p0, p1, p2;
        float3 n0, n1, n2;
        float2 uv0, uv1, uv2;
        if (gs_OverflowFallback == 0u)
        {
            const uint3 l = gs_TriLocalIndices[gtid];
            p0 = gs_WorldPos[l.x];    p1 = gs_WorldPos[l.y];    p2 = gs_WorldPos[l.z];
            n0 = gs_WorldNormal[l.x]; n1 = gs_WorldNormal[l.y]; n2 = gs_WorldNormal[l.z];
            uv0 = gs_UV[l.x];         uv1 = gs_UV[l.y];         uv2 = gs_UV[l.z];
        }
        else
        {
            const uint b0 = triGlobalVerts.x * 64u;
            const uint b1 = triGlobalVerts.y * 64u;
            const uint b2 = triGlobalVerts.z * 64u;
            p0 = KiteInstanceTransformPoint(inst, asfloat(isDeformed ? g_DeformedArena.Load3(b0) : g_GeometryArena.Load3(b0))).xyz;
            p1 = KiteInstanceTransformPoint(inst, asfloat(isDeformed ? g_DeformedArena.Load3(b1) : g_GeometryArena.Load3(b1))).xyz;
            p2 = KiteInstanceTransformPoint(inst, asfloat(isDeformed ? g_DeformedArena.Load3(b2) : g_GeometryArena.Load3(b2))).xyz;
            n0 = TessTransformNormalWorld(inst, asfloat(isDeformed ? g_DeformedArena.Load3(b0 + 12u) : g_GeometryArena.Load3(b0 + 12u)));
            n1 = TessTransformNormalWorld(inst, asfloat(isDeformed ? g_DeformedArena.Load3(b1 + 12u) : g_GeometryArena.Load3(b1 + 12u)));
            n2 = TessTransformNormalWorld(inst, asfloat(isDeformed ? g_DeformedArena.Load3(b2 + 12u) : g_GeometryArena.Load3(b2 + 12u)));
            uv0 = asfloat(isDeformed ? g_DeformedArena.Load2(b0 + 40u) : g_GeometryArena.Load2(b0 + 40u));
            uv1 = asfloat(isDeformed ? g_DeformedArena.Load2(b1 + 40u) : g_GeometryArena.Load2(b1 + 40u));
            uv2 = asfloat(isDeformed ? g_DeformedArena.Load2(b2 + 40u) : g_GeometryArena.Load2(b2 + 40u));
        }

        const uint e01 = TessComputeEdgeFactor(p0, p1, vpSize, targetEdgePx, maxSubdiv);
        const uint e12 = TessComputeEdgeFactor(p1, p2, vpSize, targetEdgePx, maxSubdiv);
        const uint e20 = TessComputeEdgeFactor(p2, p0, vpSize, targetEdgePx, maxSubdiv);
        const uint N = max(e01, max(e12, e20));
        const uint packedVisID = ((selectedIdx + 1u) << 7u) | (gtid & 0x7Fu);

        // Dice barycentric grid (iu, iv) directly in-register -> zero intermediate VRAM buffers.
        [loop]
        for (uint iv = 0u; iv < N; ++iv)
        {
            const uint rowWidth = N - iv;
            TessMicroVertex prevRow0 = TessEvalGridVertex(
                0u, iv, N, e01, e12, e20, p0, n0, uv0, p1, n1, uv1, p2, n2, uv2, dispMag, dispCenter);
            TessMicroVertex prevRow1 = TessEvalGridVertex(
                0u, iv + 1u, N, e01, e12, e20, p0, n0, uv0, p1, n1, uv1, p2, n2, uv2, dispMag, dispCenter);

            [loop]
            for (uint iu = 0u; iu < rowWidth; ++iu)
            {
                const TessMicroVertex currRow0 = TessEvalGridVertex(
                    iu + 1u, iv, N, e01, e12, e20, p0, n0, uv0, p1, n1, uv1, p2, n2, uv2, dispMag, dispCenter);

                TessRasterizeMicroTri(
                    prevRow0.ClipPos, currRow0.ClipPos, prevRow1.ClipPos,
                    vpSize, cullMode, reverseWinding, packedVisID,
                    localMicroRast, localPixelsWritten);
                ++localMicroGenerated;

                if (iu + 1u < rowWidth)
                {
                    const TessMicroVertex currRow1 = TessEvalGridVertex(
                        iu + 1u, iv + 1u, N, e01, e12, e20, p0, n0, uv0, p1, n1, uv1, p2, n2, uv2, dispMag, dispCenter);

                    TessRasterizeMicroTri(
                        currRow0.ClipPos, currRow1.ClipPos, prevRow1.ClipPos,
                        vpSize, cullMode, reverseWinding, packedVisID,
                        localMicroRast, localPixelsWritten);
                    ++localMicroGenerated;
                    prevRow1 = currRow1;
                }
                prevRow0 = currRow0;
            }
        }
    }

    if ((u_ModeFlags & KITE_SWRASTER_MODE_ENABLE_STATS) != 0u)
    {
        if (localMicroGenerated != 0u) InterlockedAdd(gs_GroupMicroGenerated, localMicroGenerated);
        if (localMicroRast != 0u) InterlockedAdd(gs_GroupMicroRast, localMicroRast);
        if (localPixelsWritten != 0u) InterlockedAdd(gs_GroupPixels, localPixelsWritten);
        GroupMemoryBarrierWithGroupSync();

        if (gtid == 0u)
        {
            InterlockedAdd(g_TessStats[0], 1u);
            if (gs_GroupMicroGenerated != 0u) InterlockedAdd(g_TessStats[1], gs_GroupMicroGenerated);
            if (gs_GroupMicroRast != 0u) InterlockedAdd(g_TessStats[2], gs_GroupMicroRast);
            if (gs_GroupPixels != 0u) InterlockedAdd(g_TessStats[3], gs_GroupPixels);
        }
    }
}
