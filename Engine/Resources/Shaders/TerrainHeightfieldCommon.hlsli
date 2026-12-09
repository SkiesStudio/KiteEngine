#ifndef KITE_TERRAIN_HEIGHTFIELD_COMMON_HLSLI
#define KITE_TERRAIN_HEIGHTFIELD_COMMON_HLSLI

#include "VisGBufferCommon.hlsli"

// High-bit sentinel VisID distinguishing GPU heightfield terrain from mesh/cluster DrawRecords (<= 0x03FFFFFFu).
#define KITE_VIS_TERRAIN_CLIPMAP_TAG        0x80000000u

#define KITE_TERRAIN_CLIPMAP_FLAG_R32_FLOAT (1u << 0u)
#define KITE_TERRAIN_CLIPMAP_FLAG_HAS_HOLES (1u << 1u)
#define KITE_TERRAIN_CLIPMAP_FLAG_HAS_DEFORM (1u << 2u)
#define KITE_TERRAIN_CLIPMAP_FLAG_HAS_SPLAT (1u << 3u)
#define KITE_TERRAIN_CLIPMAP_FLAG_HAS_ALBEDO_ARR (1u << 4u)
#define KITE_TERRAIN_CLIPMAP_FLAG_HAS_NORMAL_ARR (1u << 5u)
#define KITE_TERRAIN_CLIPMAP_FLAG_HAS_ORM_ARR    (1u << 6u)
#define KITE_TERRAIN_CLIPMAP_FLAG_HAS_SPLAT1     (1u << 7u)
#define KITE_TERRAIN_CLIPMAP_FLAG_HAS_WETNESS    (1u << 8u)

struct TerrainClipmapConstants {
    float4x4 ViewProj;
    float4x4 PrevViewProj;
    float4x4 UnjitteredViewProj;
    float4x4 PrevUnjitteredViewProj;
    float4x4 InvViewProj;

    // xy = Atlas world origin XZ relative to ViewOriginD; zw = 1 / WorldSpanXZ
    float4 AtlasOriginAndInvSpanXZ;
    // xy = WorldSpanXZ; zw = AtlasTexelSize (1/W, 1/H)
    float4 AtlasSpanAndTexelXZ;
    // x = TerrainOriginRelY, y = MinHeightMeters, z = MaxHeightMeters, w = SampleSpacingMeters
    float4 HeightAndSpacing;
    // x = DeformGridOriginRelX, y = DeformGridOriginRelZ, z = 1/DeformSpan, w = DeformTexelInv
    float4 DeformOriginAndInvSpan;
    // xyz = CameraPosRel, w = BaseCellMeters
    float4 CameraPosAndBaseCell;
    // xyz = SunDir, w = SunIntensity
    float4 SunDirAndIntensity;
    // xyz = SunColor, w = AmbientIntensity
    float4 SunColorAndAmbient;
    // x = GeomorphStartRatio, y = GeomorphEndRatio, z = TessMaxFactor, w = ScreenWidth
    float4 GeomorphAndScreen;
    // x = Flags, y = RingCount, z = LayerCount, w = DebugViewMode
    uint4  FlagsAndCounts;
    // x = ScreenWidth, y = ScreenHeight, z = InvWidth, w = InvHeight
    float4 ViewportSize;
    // xyz = PrevOriginDeltaRel (prevViewOriginD - viewOriginD + atlasShift), w = WetnessWaterY
    float4 PrevOriginShiftAndWaterY;
    // x = ShorelineWetnessBand, y = ContentRevisionLow, z = ClipmapSlot, w = WriteReceiverFlag
    float4 WetnessAndMeta;
    // xyzw = per-layer UV tiling scale for layers 0..3 and 4..7
    float4 LayerTiling0;
    float4 LayerTiling1;
    // x = FarTilingScale, y = FarBlendStart, z = FarBlendEnd, w = SceneTimeSeconds
    float4 MaterialParams;
    // xy = ViewOriginD mod 400.0 XZ for jitter-free LWC texture phase; zw = unused
    float4 LWCOriginWrap;
};

struct TerrainRingPushConstants {
    float2 RingOriginRelXZ;
    float  RingCellMeters;
    float  RingExtentMeters;
    float  InnerHoleExtentMeters;
    uint   RingIndex;
    float  GeomorphStartMeters;
    float  GeomorphEndMeters;
};

inline float2 KiteTerrainWorldXZToAtlasUV(float2 relXZ, float4 atlasOriginAndInvSpanXZ, float4 atlasSpanAndTexelXZ) {
    float2 uv01 = (relXZ - atlasOriginAndInvSpanXZ.xy) * atlasOriginAndInvSpanXZ.zw;
    // Center sample over grid vertices so edge clamping maps texels 0..N-1 accurately.
    float2 halfTexel = 0.5 * atlasSpanAndTexelXZ.zw;
    return clamp(uv01 * (1.0 - atlasSpanAndTexelXZ.zw) + halfTexel, halfTexel, 1.0 - halfTexel);
}

inline float2 KiteTerrainWorldXZToDeformUV(float2 relXZ, float4 deformOriginAndInvSpan) {
    return saturate((relXZ - deformOriginAndInvSpan.xy) * deformOriginAndInvSpan.z);
}

inline bool KiteTerrainIsInAtlasBounds(float2 relXZ, float4 atlasOriginAndInvSpanXZ) {
    float2 uv01 = (relXZ - atlasOriginAndInvSpanXZ.xy) * atlasOriginAndInvSpanXZ.zw;
    return uv01.x >= -0.002 && uv01.x <= 1.002 && uv01.y >= -0.002 && uv01.y <= 1.002;
}

inline float KiteSampleTerrainBaseHeight(
    Texture2D<float> heightAtlas,
    SamplerState linearClamp,
    float2 relXZ,
    float4 atlasOriginAndInvSpanXZ,
    float4 atlasSpanAndTexelXZ,
    float4 heightAndSpacing,
    uint flags)
{
    float2 uv = KiteTerrainWorldXZToAtlasUV(relXZ, atlasOriginAndInvSpanXZ, atlasSpanAndTexelXZ);
    float rawVal = heightAtlas.SampleLevel(linearClamp, uv, 0.0).r;
    if ((flags & KITE_TERRAIN_CLIPMAP_FLAG_R32_FLOAT) != 0u) {
        return rawVal;
    }
    return lerp(heightAndSpacing.y, heightAndSpacing.z, rawVal);
}

inline float2 KiteSampleTerrainDeform(
    Texture2D<float2> deformGrid,
    SamplerState linearClamp,
    float2 relXZ,
    float4 deformOriginAndInvSpan,
    uint flags)
{
    if ((flags & KITE_TERRAIN_CLIPMAP_FLAG_HAS_DEFORM) == 0u || deformOriginAndInvSpan.z <= 1e-6) {
        return float2(0.0, 0.0);
    }
    float2 uv01 = (relXZ - deformOriginAndInvSpan.xy) * deformOriginAndInvSpan.z;
    if (uv01.x <= 0.0 || uv01.x >= 1.0 || uv01.y <= 0.0 || uv01.y >= 1.0) {
        return float2(0.0, 0.0);
    }
    float2 edgeFade = smoothstep(0.0, 0.04, uv01) * smoothstep(1.0, 0.96, uv01);
    float2 rg = deformGrid.SampleLevel(linearClamp, uv01, 0.0).rg;
    return rg * (edgeFade.x * edgeFade.y);
}

inline float KiteSampleTerrainWorldY(
    Texture2D<float> heightAtlas,
    Texture2D<float2> deformGrid,
    SamplerState linearClamp,
    float2 relXZ,
    TerrainClipmapConstants cb,
    out float outMudScorch)
{
    float baseH = KiteSampleTerrainBaseHeight(
        heightAtlas, linearClamp, relXZ,
        cb.AtlasOriginAndInvSpanXZ, cb.AtlasSpanAndTexelXZ,
        cb.HeightAndSpacing, cb.FlagsAndCounts.x);
    float2 def = KiteSampleTerrainDeform(
        deformGrid, linearClamp, relXZ, cb.DeformOriginAndInvSpan, cb.FlagsAndCounts.x);
    outMudScorch = saturate(def.y);
    return cb.HeightAndSpacing.x + baseH + def.x;
}

inline float3 KiteComputeTerrainNormalFiniteDiff(
    Texture2D<float> heightAtlas,
    Texture2D<float2> deformGrid,
    SamplerState linearClamp,
    float2 relXZ,
    float stepMeters,
    TerrainClipmapConstants cb)
{
    float eps = max(stepMeters, 0.25);
    float mUnused = 0.0;
    float hL = KiteSampleTerrainWorldY(heightAtlas, deformGrid, linearClamp, relXZ - float2(eps, 0.0), cb, mUnused);
    float hR = KiteSampleTerrainWorldY(heightAtlas, deformGrid, linearClamp, relXZ + float2(eps, 0.0), cb, mUnused);
    float hD = KiteSampleTerrainWorldY(heightAtlas, deformGrid, linearClamp, relXZ - float2(0.0, eps), cb, mUnused);
    float hU = KiteSampleTerrainWorldY(heightAtlas, deformGrid, linearClamp, relXZ + float2(0.0, eps), cb, mUnused);
    float3 n = float3(hL - hR, 2.0 * eps, hD - hU);
    float lenSq = dot(n, n);
    return (lenSq > 1e-12) ? (n * rsqrt(lenSq)) : float3(0.0, 1.0, 0.0);
}

inline uint KiteEncodeTerrainVisID(uint clipmapSlot, uint ringIdx) {
    return KITE_VIS_TERRAIN_CLIPMAP_TAG | ((clipmapSlot & 0xFFu) << 16u) | ((ringIdx & 0xFu) << 12u);
}

inline uint KiteComputeTerrainCorrespondenceID(uint clipmapSlot) {
    uint h = (clipmapSlot + 0x54455252u) * 0x9E3779B1u;
    h ^= (h >> 16u);
    h *= 0x7FEB352Du;
    h ^= (h >> 15u);
    return (h == 0u) ? 1u : h;
}

#endif // KITE_TERRAIN_HEIGHTFIELD_COMMON_HLSLI
