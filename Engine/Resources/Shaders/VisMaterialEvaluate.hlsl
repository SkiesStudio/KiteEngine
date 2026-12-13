#include "VisBufferBinningCommon.hlsli"
#include "VisGBufferCommon.hlsli"
#include "GPUInstanceCommon.hlsli"
#include "VirtualGeometryQuantizedDecode.hlsli"
#include "PBRCommon.hlsli"
#include "ProceduralChecker.hlsli"

#define KITE_DECAL_ENABLE_DBUFFER_READ 1
#include "DecalCommon.hlsli"

// =============================================================================
// space0: Minimal Root CBVs + Push Constants + Static Samplers (10 DWORDs)
// =============================================================================
cbuffer VisResolveConstantsBuffer : register(b0, space0) {
    float4x4 u_ResolveViewProjection;
    float4x4 u_ResolvePrevViewProjection;
    float4x4 u_ResolveProjection;
    float4   u_ResolveCameraPosAndHDR;
    float4   u_ResolveViewportParams; // x=width, y=height, z=1/width, w=1/height
    uint4    u_ResolveConfigParams;   // x=drawRecordCount, y=flags, z=frameSeed, w=routeTag
    float4x4 u_ResolveInvViewProjection;
    float4   u_ResolveTimeParams;     // x=time, y=prevTime, z=deltaTime, w=0
    float4x4 u_ResolveUnjitteredViewProjection;
    float4x4 u_ResolvePrevUnjitteredViewProjection;
};

cbuffer SceneConstants : register(b1, space0) {
    float4x4 u_ViewProjection;
    float4x4 u_View;
    float4x4 u_Projection;
    float4   u_CameraPosition;
    float4   u_AmbientLight;
    float4   u_SunDirection;
    float4   u_SunColor;
    float4   u_ViewOriginTile;
    float4   u_ViewOriginFrac;
};

#if defined(__spirv__)
[[vk::push_constant]]
VisResolveBinPushConstants u_ResolveBinPush;
#else
cbuffer VisResolveBinPushBuffer : register(b9, space0) {
    VisResolveBinPushConstants u_ResolveBinPush;
};
#endif

SamplerState           u_Sampler            : register(s0, space0);
SamplerState           u_EnvironmentSampler : register(s1, space0);
SamplerComparisonState u_ShadowSampler      : register(s2, space0);
SamplerState           u_LinearClampSampler : register(s3, space0);

// =============================================================================
// space2: Transient Extended GBuffer (u0..u3), Receivers (u4..u7), Telemetry (u10)
// =============================================================================
#if defined(__spirv__)
[[vk::image_format("rgba8")]]
#endif
RWTexture2D<float4> out_GBuffer0               : register(u0, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_GBuffer1               : register(u1, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_GBuffer2               : register(u2, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_GBuffer3               : register(u3, space2);

#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_ReceiverNormal         : register(u4, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_ReceiverMaterial       : register(u5, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_ReceiverMotionValidity : register(u6, space2);
#if defined(__spirv__)
[[vk::image_format("r32ui")]]
#endif
RWTexture2D<uint>   out_CorrespondenceID       : register(u7, space2);
RWStructuredBuffer<uint> out_WaveTelemetry     : register(u10, space2);

// =============================================================================
// space8: Visibility Buffer, Scene Depth, Arena, Instances & Draw Records
// =============================================================================
#define KITE_VIS_RESOLVE_FLAG_DEPTH_OWNER_CHECK        1u
#define KITE_VIS_RESOLVE_FLAG_WRITE_RECEIVER_OUTPUTS   2u
#define KITE_VIS_RESOLVE_FLAG_HAS_PREV_CORRESPONDENCE  4u

#define KITE_VIS_MAT_FLAG_TWO_SIDED    4u
#define KITE_VIS_MAT_FLAG_HAS_ALBEDO   8u
#define KITE_VIS_MAT_FLAG_HAS_NORMAL   16u
#define KITE_VIS_MAT_FLAG_HAS_ROUGH    32u
#define KITE_VIS_MAT_FLAG_HAS_METAL    64u
#define KITE_VIS_MAT_FLAG_HAS_AO       128u
#define KITE_VIS_MAT_FLAG_HAS_EMISSIVE  256u
#define KITE_VIS_MAT_FLAG_PACKED_ORM    512u
#define KITE_VIS_MAT_FLAG_CUTOUT        1024u
#define KITE_VIS_MAT_FLAG_DEFORMED_ARENA 4096u
#define KITE_VIS_MAT_FLAG_VPAG_PAGE_POOL 8192u

struct VisDrawRecord {
    uint InstanceIndex;
    uint ClusterIndex;
    uint BaseIndex;
    int  BaseVertex;
    uint MaterialIndex;
    uint MaterialFlags;
    uint PartitionID;
    uint GeometryGeneration;
};

Texture2D<uint>                   g_VisBuffer               : register(t0, space8);
Texture2D<float>                  g_SceneDepth              : register(t1, space8);
Texture2D<uint>                   g_PrevCorrespondence      : register(t2, space8);
ByteAddressBuffer                 g_GeometryArena           : register(t3, space8);
StructuredBuffer<GPUInstanceData> g_Instances               : register(t4, space8);
StructuredBuffer<VisDrawRecord>   g_VisDrawRecords          : register(t5, space8);
StructuredBuffer<uint>            g_BinnedTileList          : register(t6, space8);
StructuredBuffer<uint>            g_BinTelemetrySRV         : register(t7, space8);
Texture2D<uint>                   g_DecalCorrespondenceHash : register(t8, space8);
ByteAddressBuffer                 g_DeformedArena           : register(t9, space8);
ByteAddressBuffer                 g_VGPagePool              : register(t10, space8);
StructuredBuffer<GPUFoliageInstanceMeta> g_FoliageMeta      : register(t11, space8);

// =============================================================================
// space9: Persistent Bindless Resource & Material Heap Tables
// =============================================================================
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

#ifndef KITE_BINDLESS_CUBE_CAPACITY
#define KITE_BINDLESS_CUBE_CAPACITY 64
#endif

StructuredBuffer<GPUBindlessMaterialRecord> g_BindlessMaterials      : register(t0, space9);
ByteAddressBuffer                           g_MaterialGraphParamHeap : register(t1, space9);
StructuredBuffer<GPUMaterialReliefRecord>   g_MaterialReliefRecords  : register(t2, space9);
TextureCube                                 g_BindlessTexturesCube[KITE_BINDLESS_CUBE_CAPACITY] : register(t16, space9);
Texture2D                                   g_BindlessTextures2D[]   : register(t2048, space9);
SamplerState                                g_BindlessSamplers[]     : register(s2600, space9);

#define KITE_RELIEF_ENABLE_BINDLESS_HELPERS 1
#include "SurfaceParallaxCommon.hlsli"

struct ArenaVertex {
    float3 Position;
    float3 Normal;
    float4 Tangent;
    float2 TexCoord;
    float4 Color;
};

ArenaVertex LoadArenaVertex(int vertexIndex, bool isDeformed) {
    uint byteAddr = uint(max(vertexIndex, 0)) * 64u;
    float4 w0 = asfloat(isDeformed ? g_DeformedArena.Load4(byteAddr + 0u) : g_GeometryArena.Load4(byteAddr + 0u));
    float4 w1 = asfloat(isDeformed ? g_DeformedArena.Load4(byteAddr + 16u) : g_GeometryArena.Load4(byteAddr + 16u));
    float4 w2 = asfloat(isDeformed ? g_DeformedArena.Load4(byteAddr + 32u) : g_GeometryArena.Load4(byteAddr + 32u));
    float4 w3 = asfloat(isDeformed ? g_DeformedArena.Load4(byteAddr + 48u) : g_GeometryArena.Load4(byteAddr + 48u));
    ArenaVertex v;
    v.Position = w0.xyz;
    v.Normal   = float3(w0.w, w1.x, w1.y);
    v.Tangent  = float4(w1.z, w1.w, w2.x, w2.y);
    v.TexCoord = w2.zw;
    v.Color    = w3;
    return v;
}

float3 KiteSafeNormalizeWS(float3 v, float3 fallbackVal) {
    float lenSq = dot(v, v);
    return (lenSq > 1e-12) ? (v * rsqrt(lenSq)) : fallbackVal;
}

float3 DecodeVisMaterialNormal(float2 rg, float strength) {
    float2 xy = rg * 2.0 - 1.0;
    float z = sqrt(saturate(1.0 - dot(xy, xy)));
    float3 n = float3(xy * max(0.0, strength), max(z, 1e-4));
    return normalize(n);
}

uint ComputeVisCorrespondenceID(uint entityID, uint geometryGeneration, uint routeTag) {
    uint h = entityID * 0x9E3779B1u;
    h ^= geometryGeneration * 0x85EBCA77u;
    h ^= routeTag * 0xC2B2AE3Du;
    h ^= (h >> 16u);
    h *= 0x7FEB352Du;
    h ^= (h >> 15u);
    return (h == 0u) ? 1u : h;
}

bool ComputeHomogeneousBarycentrics(
    float4 c0,
    float4 c1,
    float4 c2,
    float2 pixelCenter,
    float2 viewportSize,
    out float3 lambda,
    out float3 dLambdaDX,
    out float3 dLambdaDY,
    out float  depthZO) {
    lambda = float3(1.0, 0.0, 0.0);
    dLambdaDX = float3(0.0, 0.0, 0.0);
    dLambdaDY = float3(0.0, 0.0, 0.0);
    depthZO = 1.0;

    float ndcX = (pixelCenter.x / viewportSize.x) * 2.0 - 1.0;
    float ndcY = 1.0 - (pixelCenter.y / viewportSize.y) * 2.0;
    float dNdcX = 2.0 / viewportSize.x;
    float dNdcY = -2.0 / viewportSize.y;

    float3 v0 = c0.xyw;
    float3 v1 = c1.xyw;
    float3 v2 = c2.xyw;
    float3 r0 = cross(v1, v2);
    float3 r1 = cross(v2, v0);
    float3 r2 = cross(v0, v1);

    float3 ndcPos = float3(ndcX, ndcY, 1.0);
    float e0 = dot(r0, ndcPos);
    float e1 = dot(r1, ndcPos);
    float e2 = dot(r2, ndcPos);
    float denom = e0 + e1 + e2;
    if (abs(denom) <= 1e-12) {
        return false;
    }

    float invDenom = 1.0 / denom;
    lambda = float3(e0, e1, e2) * invDenom;

    float3 dE_dNdcX = float3(r0.x, r1.x, r2.x);
    float3 dE_dNdcY = float3(r0.y, r1.y, r2.y);
    float dDenomX = dE_dNdcX.x + dE_dNdcX.y + dE_dNdcX.z;
    float dDenomY = dE_dNdcY.x + dE_dNdcY.y + dE_dNdcY.z;

    dLambdaDX = (dE_dNdcX * invDenom - lambda * (dDenomX * invDenom)) * dNdcX;
    dLambdaDY = (dE_dNdcY * invDenom - lambda * (dDenomY * invDenom)) * dNdcY;

    float wInterp = lambda.x * c0.w + lambda.y * c1.w + lambda.z * c2.w;
    float zInterp = lambda.x * c0.z + lambda.y * c1.z + lambda.z * c2.z;
    depthZO = (abs(wInterp) > 1e-6) ? (zInterp / wInterp) : 1.0;
    return all(isfinite(lambda)) && all(isfinite(dLambdaDX)) && all(isfinite(dLambdaDY)) && isfinite(depthZO);
}

float4 SampleVisBindless2D(uint texIdx, uint samplerIdx, float2 uv, float2 uvDX, float2 uvDY, bool uniformHandles) {
    if (uniformHandles) {
        return g_BindlessTextures2D[texIdx].SampleGrad(g_BindlessSamplers[samplerIdx], uv, uvDX, uvDY);
    }
    return g_BindlessTextures2D[NonUniformResourceIndex(texIdx)].SampleGrad(
        g_BindlessSamplers[NonUniformResourceIndex(samplerIdx)], uv, uvDX, uvDY);
}

void EvalVisProceduralPBR(
    GPUBindlessMaterialRecord mat,
    uint shadingMode,
    float3 worldPos,
    float3 localPos,
    float3 v0Pos,
    float3 v1Pos,
    float3 v2Pos,
    float3 wPos0,
    float3 wPos1,
    float3 wPos2,
    float3 dLambdaDX,
    float3 dLambdaDY,
    inout float4 albedo) {
    float tileScale = max(0.01, mat.UVAndCoat.x);
    if (shadingMode == 0u) {
        float3 dWPosDX = dLambdaDX.x * wPos0 + dLambdaDX.y * wPos1 + dLambdaDX.z * wPos2;
        float3 dWPosDY = dLambdaDY.x * wPos0 + dLambdaDY.y * wPos1 + dLambdaDY.z * wPos2;
        float2 coord = KiteLWCToTileLocalPos(worldPos, u_ViewOriginFrac).xz * tileScale;
        float2 widthXZ = (abs(dWPosDX.xz) + abs(dWPosDY.xz)) * tileScale;
        float pattern = mat.BaseColor.a == mat.SecondaryColor.a
            ? (0.5 - 0.5 * CheckerStripeAverage(coord.x, widthXZ.x) * CheckerStripeAverage(coord.y, widthXZ.y))
            : (fmod(floor(coord.x) + floor(coord.y), 2.0));
        albedo = lerp(mat.BaseColor, mat.SecondaryColor, pattern);
    } else if (shadingMode == 1u) {
        float3 dLPosDX = dLambdaDX.x * v0Pos + dLambdaDX.y * v1Pos + dLambdaDX.z * v2Pos;
        float3 dLPosDY = dLambdaDY.x * v0Pos + dLambdaDY.y * v1Pos + dLambdaDY.z * v2Pos;
        float3 coord = (localPos + 0.5) * tileScale + 0.0001;
        float3 widthXYZ = (abs(dLPosDX) + abs(dLPosDY)) * tileScale;
        float pattern = mat.BaseColor.a == mat.SecondaryColor.a
            ? (0.5 - 0.5 * CheckerStripeAverage(coord.x, widthXYZ.x) *
                             CheckerStripeAverage(coord.y, widthXYZ.y) *
                             CheckerStripeAverage(coord.z, widthXYZ.z))
            : fmod(floor(coord.x) + floor(coord.y) + floor(coord.z), 2.0);
        albedo = lerp(mat.BaseColor, mat.SecondaryColor, pattern);
    } else {
        float3 nLocal = normalize(localPos);
        float uSph = atan2(nLocal.z, nLocal.x) / (2.0 * PI) + 0.5;
        float vSph = asin(clamp(nLocal.y, -1.0, 1.0)) / PI + 0.5;
        float2 coord = floor(float2(uSph * tileScale, vSph * (tileScale * 0.5)));
        float pattern = fmod(coord.x + coord.y, 2.0);
        albedo = lerp(mat.BaseColor, mat.SecondaryColor, pattern);
    }
}

void EvalVisSolidPBR(
    GPUBindlessMaterialRecord mat,
    uint shadingMode,
    float4 vertCol,
    inout float4 albedo,
    inout float3 emissive) {
    if (shadingMode == 3u) {
        albedo = mat.BaseColor;
        if (mat.SecondaryColor.w > 0.0) {
            emissive = mat.SecondaryColor.rgb * mat.SecondaryColor.w;
        }
    } else {
        albedo = mat.BaseColor * vertCol;
    }
}

void EvalVisStandardTexturedPBR(
    GPUBindlessMaterialRecord mat,
    uint samplerIdx,
    uint texFlags,
    float2 uv,
    float2 uvDX,
    float2 uvDY,
    bool uniformHandles,
    inout float4 albedo,
    inout float roughness,
    inout float metallic,
    inout float ao,
    inout float3 emissive) {
    if ((texFlags & KITE_VIS_MAT_FLAG_HAS_ALBEDO) != 0u) {
        albedo = SampleVisBindless2D(mat.TextureIndices0.x, samplerIdx, uv, uvDX, uvDY, uniformHandles) * mat.BaseColor;
    }
    if ((texFlags & KITE_VIS_MAT_FLAG_HAS_ROUGH) != 0u) {
        roughness *= SampleVisBindless2D(mat.TextureIndices0.z, samplerIdx, uv, uvDX, uvDY, uniformHandles).r;
    }
    roughness = clamp(roughness, 0.04, 1.0);
    if ((texFlags & KITE_VIS_MAT_FLAG_HAS_METAL) != 0u) {
        metallic *= SampleVisBindless2D(mat.TextureIndices0.w, samplerIdx, uv, uvDX, uvDY, uniformHandles).r;
    }
    metallic = clamp(metallic, 0.0, 1.0);
    if ((texFlags & KITE_VIS_MAT_FLAG_HAS_AO) != 0u) {
        ao = SampleVisBindless2D(mat.TextureIndices1AndMeta.x, samplerIdx, uv, uvDX, uvDY, uniformHandles).r;
    }
    if ((texFlags & KITE_VIS_MAT_FLAG_HAS_EMISSIVE) != 0u) {
        float3 emSample = SampleVisBindless2D(mat.TextureIndices1AndMeta.y, samplerIdx, uv, uvDX, uvDY, uniformHandles).rgb;
        emissive = emSample * mat.SecondaryColor.rgb * max(0.0, mat.SecondaryColor.w);
    } else if (mat.SecondaryColor.w > 0.0) {
        emissive = mat.SecondaryColor.rgb * mat.SecondaryColor.w;
    }
}

void EvalVisPackedORMTexturedPBR(
    GPUBindlessMaterialRecord mat,
    uint samplerIdx,
    uint texFlags,
    float2 uv,
    float2 uvDX,
    float2 uvDY,
    bool uniformHandles,
    inout float4 albedo,
    inout float roughness,
    inout float metallic,
    inout float ao,
    inout float3 emissive) {
    if ((texFlags & KITE_VIS_MAT_FLAG_HAS_ALBEDO) != 0u) {
        albedo = SampleVisBindless2D(mat.TextureIndices0.x, samplerIdx, uv, uvDX, uvDY, uniformHandles) * mat.BaseColor;
    }
    if ((texFlags & (KITE_VIS_MAT_FLAG_HAS_ROUGH | KITE_VIS_MAT_FLAG_PACKED_ORM)) != 0u) {
        float3 orm = SampleVisBindless2D(mat.TextureIndices0.z, samplerIdx, uv, uvDX, uvDY, uniformHandles).rgb;
        ao = orm.r;
        roughness = clamp(orm.g * roughness, 0.04, 1.0);
        metallic = clamp(orm.b * metallic, 0.0, 1.0);
    }
    if ((texFlags & KITE_VIS_MAT_FLAG_HAS_EMISSIVE) != 0u) {
        float3 emSample = SampleVisBindless2D(mat.TextureIndices1AndMeta.y, samplerIdx, uv, uvDX, uvDY, uniformHandles).rgb;
        emissive = emSample * mat.SecondaryColor.rgb * max(0.0, mat.SecondaryColor.w);
    } else if (mat.SecondaryColor.w > 0.0) {
        emissive = mat.SecondaryColor.rgb * mat.SecondaryColor.w;
    }
}

float3 ApplyVisTangentNormal(
    GPUBindlessMaterialRecord mat,
    uint samplerIdx,
    uint texFlags,
    float2 uv,
    float2 uvDX,
    float2 uvDY,
    float3 nrmWS,
    float4 tangentWS,
    bool uniformHandles,
    bool flipNormalY,
    float specAAStr,
    inout float roughness) {
    float3 N = nrmWS;
    if ((texFlags & KITE_VIS_MAT_FLAG_HAS_NORMAL) != 0u && abs(tangentWS.w) > 0.1) {
        float3 T = tangentWS.xyz - N * dot(N, tangentWS.xyz);
        float3 fallbackTangent = abs(N.z) < 0.99 ? cross(float3(0.0, 0.0, 1.0), N) : cross(float3(0.0, 1.0, 0.0), N);
        T = dot(T, T) > 1e-12 ? normalize(T) : normalize(fallbackTangent);
        float3 B = cross(N, T) * (tangentWS.w < 0.0 ? -1.0 : 1.0);
        float3x3 tbn = float3x3(T, B, N);
        float2 nmRG = SampleVisBindless2D(mat.TextureIndices0.y, samplerIdx, uv, uvDX, uvDY, uniformHandles).rg;
        float3 baseNormal = KiteDecodeTangentNormal(nmRG, mat.PBRParams.w, flipNormalY);
        N = normalize(mul(baseNormal, tbn));
        if (specAAStr > 1e-4) {
            float2 nmRGx = SampleVisBindless2D(mat.TextureIndices0.y, samplerIdx, uv + uvDX, uvDX, uvDY, uniformHandles).rg;
            float2 nmRGy = SampleVisBindless2D(mat.TextureIndices0.y, samplerIdx, uv + uvDY, uvDX, uvDY, uniformHandles).rg;
            float3 nx = normalize(mul(KiteDecodeTangentNormal(nmRGx, mat.PBRParams.w, flipNormalY), tbn));
            float3 ny = normalize(mul(KiteDecodeTangentNormal(nmRGy, mat.PBRParams.w, flipNormalY), tbn));
            roughness = KiteApplyAnalyticalSpecularAA(nx - N, ny - N, roughness, specAAStr);
        }
    }
    return N;
}

float3 ApplyVisTangentOrHeightNormal(
    GPUBindlessMaterialRecord mat,
    GPUMaterialReliefRecord relief,
    uint samplerIdx,
    uint shadingMode,
    uint texFlags,
    float2 uv,
    float2 uvDX,
    float2 uvDY,
    float3 nrmWS,
    float4 tangentWS,
    bool uniformHandles,
    float specAAStr,
    float tessFadeWeight,
    inout float roughness) {
    const uint reliefMeta = relief.HeightMapAndMeta.z;
    const bool flipNormalY = KiteReliefFlipNormalY(reliefMeta);
    const bool hasNormalTex = (texFlags & KITE_VIS_MAT_FLAG_HAS_NORMAL) != 0u;
    const bool hasExplicitH = KiteReliefHasExplicitHeightMap(reliefMeta);
    const bool useOrmH = !hasExplicitH && (shadingMode == 6u) && KiteReliefUseORMAlphaHeight(reliefMeta) &&
                         ((texFlags & (KITE_VIS_MAT_FLAG_HAS_ROUGH | KITE_VIS_MAT_FLAG_PACKED_ORM)) != 0u);
    const bool isTessDisplaced = KiteReliefWantsTessellation(reliefMeta) &&
                                 (relief.ReliefParams.w > 1e-5) &&
                                 !KiteReliefUsesTerrainAtlas(reliefMeta) &&
                                 (hasExplicitH || useOrmH);

    if (isTessDisplaced) {
        const uint heightTexIdx = hasExplicitH ? relief.HeightMapAndMeta.x : mat.TextureIndices0.z;
        float3 macroN_TS = KiteComputeHeightDerivedNormalTS_Bindless(
            heightTexIdx, samplerIdx, uniformHandles, uv, !hasExplicitH, max(relief.ReliefParams.w * 2.0, 0.05));
        macroN_TS = normalize(lerp(float3(0.0, 0.0, 1.0), macroN_TS, saturate(tessFadeWeight)));

        float3 N = nrmWS;
        float3 T = tangentWS.xyz - N * dot(N, tangentWS.xyz);
        float3 fallbackTangent = abs(N.z) < 0.99 ? cross(float3(0.0, 0.0, 1.0), N) : cross(float3(0.0, 1.0, 0.0), N);
        T = dot(T, T) > 1e-12 ? normalize(T) : normalize(fallbackTangent);
        float3 B = cross(N, T) * (tangentWS.w < 0.0 ? -1.0 : 1.0);
        float3x3 tbn = float3x3(T, B, N);

        if (hasNormalTex && abs(tangentWS.w) > 0.1) {
            float2 nmRG = SampleVisBindless2D(mat.TextureIndices0.y, samplerIdx, uv, uvDX, uvDY, uniformHandles).rg;
            float3 microN_TS = KiteDecodeTangentNormal(nmRG, mat.PBRParams.w, flipNormalY);
            N = normalize(mul(KiteBlendNormalsRNM(macroN_TS, microN_TS), tbn));
            if (specAAStr > 1e-4) {
                float2 nmRGx = SampleVisBindless2D(mat.TextureIndices0.y, samplerIdx, uv + uvDX, uvDX, uvDY, uniformHandles).rg;
                float2 nmRGy = SampleVisBindless2D(mat.TextureIndices0.y, samplerIdx, uv + uvDY, uvDX, uvDY, uniformHandles).rg;
                float3 nx = normalize(mul(KiteBlendNormalsRNM(macroN_TS, KiteDecodeTangentNormal(nmRGx, mat.PBRParams.w, flipNormalY)), tbn));
                float3 ny = normalize(mul(KiteBlendNormalsRNM(macroN_TS, KiteDecodeTangentNormal(nmRGy, mat.PBRParams.w, flipNormalY)), tbn));
                roughness = KiteApplyAnalyticalSpecularAA(nx - N, ny - N, roughness, specAAStr);
            }
            return N;
        }
        return normalize(mul(macroN_TS, tbn));
    }

    if (hasNormalTex || abs(tangentWS.w) <= 0.1) {
        return ApplyVisTangentNormal(mat, samplerIdx, texFlags, uv, uvDX, uvDY, nrmWS, tangentWS, uniformHandles, flipNormalY, specAAStr, roughness);
    }
    const bool wantsH = (KiteUnpackReliefMode(reliefMeta) == 2u) || KiteReliefWantsPOM(reliefMeta);
    if (!wantsH || (!hasExplicitH && !useOrmH)) {
        return nrmWS;
    }
    float3 N = nrmWS;
    float3 T = tangentWS.xyz - N * dot(N, tangentWS.xyz);
    float3 fallbackTangent = abs(N.z) < 0.99 ? cross(float3(0.0, 0.0, 1.0), N) : cross(float3(0.0, 1.0, 0.0), N);
    T = dot(T, T) > 1e-12 ? normalize(T) : normalize(fallbackTangent);
    float3 B = cross(N, T) * (tangentWS.w < 0.0 ? -1.0 : 1.0);
    const uint heightTexIdx = hasExplicitH ? relief.HeightMapAndMeta.x : mat.TextureIndices0.z;
    const float slopeScale = (KiteUnpackReliefMode(reliefMeta) == 2u) ? max(relief.ReliefParams.w, 0.02) : max(relief.ReliefParams.x, 0.02);
    const float3 hNormTS = KiteComputeHeightDerivedNormalTS_Bindless(
        heightTexIdx, samplerIdx, uniformHandles, uv, !hasExplicitH, slopeScale * mat.PBRParams.w);
    return normalize(mul(hNormTS, float3x3(T, B, N)));
}

void EvalVisMaterialProperties(
    GPUBindlessMaterialRecord mat,
    GPUMaterialReliefRecord relief,
    uint packedMeta,
    uint recMaterialFlags,
    inout float3 worldPos,
    float3 localPos,
    float3 v0Pos,
    float3 v1Pos,
    float3 v2Pos,
    float3 wPos0,
    float3 wPos1,
    float3 wPos2,
    float3 dLambdaDX,
    float3 dLambdaDY,
    float2 rawUV,
    float2 dUVdx,
    float2 dUVdy,
    float4 vertCol,
    float3 nrmWS,
    float4 tangentWS,
    float3 viewDirWS,
    bool uniformHandles,
    float tessFadeWeight,
    out float4 albedo,
    out float roughness,
    out float metallic,
    out float ao,
    out float3 emissive,
    out float3 N) {
    uint samplerIdx = min(packedMeta & 0xFFu, 15u);
    // Keep LOD selection continuous and consistent across APIs on displaced surfaces.
    // Use the dedicated repeat slot for the material and the height normal together.
    if (samplerIdx == 0u && KiteReliefWantsTessellation(relief.HeightMapAndMeta.z) &&
        relief.ReliefParams.w > 1e-5 && KiteReliefHasExplicitHeightMap(relief.HeightMapAndMeta.z))
        samplerIdx = 5u; // RHIBindlessRegistry::SamplerTrilinearRepeatIndex
    uint shadingMode = (packedMeta >> 8u) & 0xFFu;
    uint texFlags = ((packedMeta >> 16u) & 0xFFFFu) | recMaterialFlags;

    float2 uv = rawUV * mat.UVAndCoat.xy + mat.UVAndCoat.zw;
    float2 uvDX = dUVdx * mat.UVAndCoat.xy;
    float2 uvDY = dUVdy * mat.UVAndCoat.xy;

    albedo = mat.BaseColor;
    roughness = clamp(mat.PBRParams.x, 0.04, 1.0);
    metallic = clamp(mat.PBRParams.y, 0.0, 1.0);
    ao = 1.0;
    emissive = float3(0.0, 0.0, 0.0);

    float pomShadowFactor = 1.0;
    bool pomApplied = false;
#if !defined(KITE_VIS_FIXED_FAMILY) || (KITE_VIS_FIXED_FAMILY == 2) || (KITE_VIS_FIXED_FAMILY == 3)
    {
        uint reliefMeta = relief.HeightMapAndMeta.z;
        const bool isTessDisplacedEval = KiteReliefWantsTessellation(reliefMeta) &&
                                         (relief.ReliefParams.w > 1e-5) &&
                                         !KiteReliefUsesTerrainAtlas(reliefMeta) &&
                                         (KiteReliefHasExplicitHeightMap(reliefMeta) ||
                                          ((shadingMode == 6u) && KiteReliefUseORMAlphaHeight(reliefMeta)));
        const float pomHandoff = isTessDisplacedEval ? saturate(1.0 - tessFadeWeight) : 1.0;
        const float effectiveHeightScale = relief.ReliefParams.x * pomHandoff;
        if (((texFlags & KITE_VIS_MAT_FLAG_CUTOUT) == 0u) &&
            (shadingMode == 5u || shadingMode == 6u) &&
            (effectiveHeightScale > 1e-5) &&
            KiteReliefWantsPOM(reliefMeta)) {
            bool hasExplicitHeight = KiteReliefHasExplicitHeightMap(reliefMeta);
            bool useOrmHeight = !hasExplicitHeight && (shadingMode == 6u) && KiteReliefUseORMAlphaHeight(reliefMeta) &&
                                ((texFlags & (KITE_VIS_MAT_FLAG_HAS_ROUGH | KITE_VIS_MAT_FLAG_PACKED_ORM)) != 0u);
            if (hasExplicitHeight || useOrmHeight) {
                float3 sunDirWS = (length(u_SunDirection.xyz) > 0.01) ? normalize(u_SunDirection.xyz) : normalize(float3(0.45, 0.85, 0.25));
                uint heightTexIdx = hasExplicitHeight ? relief.HeightMapAndMeta.x : mat.TextureIndices0.z;
                float2 pomUV = uv;
                float pomDepth = 0.0;
                pomApplied = KiteEvaluateParallaxOcclusionBindless(
                    heightTexIdx, samplerIdx, uniformHandles, !hasExplicitHeight,
                    KiteUnpackReliefMinSteps(reliefMeta), KiteUnpackReliefMaxSteps(reliefMeta),
                    effectiveHeightScale, relief.ReliefParams.y,
                    uv, uvDX, uvDY, viewDirWS, nrmWS, tangentWS,
                    sunDirWS, relief.ReliefParams.z,
                    pomUV, pomDepth, pomShadowFactor);
                if (pomApplied) {
                    uv = pomUV;
                    if (KiteReliefUsesPOMPDO(reliefMeta)) {
                        const float3 dPdx = dLambdaDX.x * wPos0 + dLambdaDX.y * wPos1 + dLambdaDX.z * wPos2;
                        const float3 dPdy = dLambdaDY.x * wPos0 + dLambdaDY.y * wPos1 + dLambdaDY.z * wPos2;
                        const float worldSpan = sqrt(max(dot(dPdx, dPdx), dot(dPdy, dPdy)));
                        const float uvSpan = sqrt(max(dot(uvDX, uvDX), dot(uvDY, uvDY)));
                        const float worldPerUV = (uvSpan > 1e-5) ? clamp(worldSpan / uvSpan, 0.05, 50.0) : 1.0;
                        const float pdoScale = KiteUnpackFidelityPDOScale(reliefMeta, relief.HeightMapAndMeta.w);
                        const float worldDepthOffset = KiteComputePOMWorldDepthOffset(
                            pomDepth, effectiveHeightScale, pdoScale, dot(nrmWS, viewDirWS), worldPerUV);
                        if (worldDepthOffset > 1e-5) {
                            worldPos -= viewDirWS * worldDepthOffset;
                        }
                    }
                }
            }
        }
    }
#endif

#if defined(KITE_VIS_FIXED_FAMILY) && (KITE_VIS_FIXED_FAMILY == 0)
    EvalVisSolidPBR(mat, shadingMode, vertCol, albedo, emissive);
    ao = lerp(1.0, ao, saturate(mat.PBRParams.z));
    N = nrmWS;
#elif defined(KITE_VIS_FIXED_FAMILY) && (KITE_VIS_FIXED_FAMILY == 1)
    EvalVisProceduralPBR(mat, shadingMode, worldPos, localPos, v0Pos, v1Pos, v2Pos,
                         wPos0, wPos1, wPos2, dLambdaDX, dLambdaDY, albedo);
    ao = lerp(1.0, ao, saturate(mat.PBRParams.z));
    N = nrmWS;
#elif defined(KITE_VIS_FIXED_FAMILY) && (KITE_VIS_FIXED_FAMILY == 2)
    EvalVisStandardTexturedPBR(mat, samplerIdx, texFlags, uv, uvDX, uvDY, uniformHandles,
                               albedo, roughness, metallic, ao, emissive);
    ao = lerp(1.0, ao, saturate(mat.PBRParams.z));
    if (pomApplied && pomShadowFactor < 0.9999) {
        ao *= pomShadowFactor; // Match the graph master. Keep base color independent of occlusion.
    }
    const uint reliefMetaBase = relief.HeightMapAndMeta.z;
    const bool flipNormalY = KiteReliefFlipNormalY(reliefMetaBase);
    const float specAAStr = KiteUnpackFidelitySpecularAA(reliefMetaBase, relief.HeightMapAndMeta.w);
    if (KiteReliefWantsTessellation(reliefMetaBase) && (relief.ReliefParams.w > 1e-5)) {
        N = ApplyVisTangentOrHeightNormal(mat, relief, samplerIdx, shadingMode, texFlags, uv, uvDX, uvDY, nrmWS, tangentWS, uniformHandles, specAAStr, tessFadeWeight, roughness);
    } else {
        N = ApplyVisTangentNormal(mat, samplerIdx, texFlags, uv, uvDX, uvDY, nrmWS, tangentWS, uniformHandles, flipNormalY, specAAStr, roughness);
    }
#elif defined(KITE_VIS_FIXED_FAMILY) && (KITE_VIS_FIXED_FAMILY == 3)
    EvalVisPackedORMTexturedPBR(mat, samplerIdx, texFlags, uv, uvDX, uvDY, uniformHandles,
                                albedo, roughness, metallic, ao, emissive);
    ao = lerp(1.0, ao, saturate(mat.PBRParams.z));
    if (pomApplied && pomShadowFactor < 0.9999) {
        ao *= pomShadowFactor; // Match the graph master. Keep base color independent of occlusion.
    }
    const float specAAStr = KiteUnpackFidelitySpecularAA(relief.HeightMapAndMeta.z, relief.HeightMapAndMeta.w);
    N = ApplyVisTangentOrHeightNormal(mat, relief, samplerIdx, shadingMode, texFlags, uv, uvDX, uvDY, nrmWS, tangentWS, uniformHandles, specAAStr, tessFadeWeight, roughness);
#else
    if (shadingMode <= 2u) {
        EvalVisProceduralPBR(mat, shadingMode, worldPos, localPos, v0Pos, v1Pos, v2Pos,
                             wPos0, wPos1, wPos2, dLambdaDX, dLambdaDY, albedo);
    } else if (shadingMode <= 4u) {
        EvalVisSolidPBR(mat, shadingMode, vertCol, albedo, emissive);
    } else if (shadingMode == 5u) {
        EvalVisStandardTexturedPBR(mat, samplerIdx, texFlags, uv, uvDX, uvDY, uniformHandles,
                                   albedo, roughness, metallic, ao, emissive);
    } else {
        EvalVisPackedORMTexturedPBR(mat, samplerIdx, texFlags, uv, uvDX, uvDY, uniformHandles,
                                    albedo, roughness, metallic, ao, emissive);
    }
    ao = lerp(1.0, ao, saturate(mat.PBRParams.z));
    if (pomApplied && pomShadowFactor < 0.9999) {
        ao *= pomShadowFactor; // Match the graph master. Keep base color independent of occlusion.
    }
    const float specAAStr = KiteUnpackFidelitySpecularAA(relief.HeightMapAndMeta.z, relief.HeightMapAndMeta.w);
    N = ApplyVisTangentOrHeightNormal(mat, relief, samplerIdx, shadingMode, texFlags, uv, uvDX, uvDY, nrmWS, tangentWS, uniformHandles, specAAStr, tessFadeWeight, roughness);
#endif
    // See the tagged SheenAndSSS payload in VisibilityBufferScenePass_InstancedAndDeformed.
    if ((packedMeta & 0x80000000u) != 0u && abs(tangentWS.w) > 0.1) {
        uint3 payload = asuint(mat.SheenAndSSS.xyz);
        float2 scale = f16tof32(uint2(payload.y & 65535u, payload.y >> 16));
        float2 offset = f16tof32(uint2(payload.z & 65535u, payload.z >> 16));
        float2 detailUV = rawUV * scale + offset;
        float2 dx = dUVdx * scale, dy = dUVdy * scale;
        float mask = SampleVisBindless2D((payload.x >> 11) & 2047u, samplerIdx, detailUV, dx, dy, false).r;
        float2 rg = SampleVisBindless2D(payload.x & 2047u, samplerIdx, detailUV, dx, dy, false).rg;
        float3 detail = KiteDecodeTangentNormal(rg, (payload.x >> 22) / 128.0 * saturate(mask),
                                                KiteReliefFlipNormalY(relief.HeightMapAndMeta.z));
        float3 axis = tangentWS.xyz - nrmWS * dot(tangentWS.xyz, nrmWS);
        if (dot(axis, axis) > 1e-8) {
            float3 T = normalize(axis);
            float3 B = cross(nrmWS, T) * (tangentWS.w < 0 ? -1 : 1);
            float3x3 basis = float3x3(T, B, nrmWS);
            N = normalize(mul(KiteBlendNormalsRNM(mul(basis, N), detail), basis));
        }
    }
}

void WriteEmptyOrSkippedPixel(int2 px, bool writeReceivers) {
    out_GBuffer0[px] = float4(0.0, 0.0, 0.0, 0.0);
    out_GBuffer1[px] = float4(0.0, 0.0, 0.5, 0.0);
    out_GBuffer2[px] = float4(0.0, 0.0, 0.0, 0.0);
    out_GBuffer3[px] = float4(0.0, 0.0, 0.0, 0.0);
    if (writeReceivers) {
        out_CorrespondenceID[px] = 0u;
        out_ReceiverNormal[px] = float4(0.0, 0.0, 0.0, 0.0);
        out_ReceiverMaterial[px] = float4(0.0, 0.0, 0.0, 0.0);
        out_ReceiverMotionValidity[px] = float4(0.0, 0.0, 0.0, -2.0);
    }
}

[numthreads(KITE_VIS_BIN_TILE_SIZE, KITE_VIS_BIN_TILE_SIZE, 1)]
void CSMain(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint3 dtid : SV_DispatchThreadID) {
    uint width = uint(u_ResolveViewportParams.x);
    uint height = uint(u_ResolveViewportParams.y);

    bool isBinned = (u_ResolveBinPush.ModeFlags & KITE_VIS_RESOLVE_BIN_FLAG_BINNED) != 0u;
    bool isGlobalFallback = isBinned && ((g_BinTelemetrySRV[15] & KITE_VIS_BIN_TELEM_FLAG_GLOBAL_FALLBACK) != 0u);
    uint2 tileCoord = gid.xy;
    if (isBinned && !isGlobalFallback) {
        uint packedTile = g_BinnedTileList[u_ResolveBinPush.TileListOffset + gid.x];
        tileCoord = uint2(packedTile & 0xFFFFu, (packedTile >> 16u) & 0xFFFFu);
    }
    uint2 pixelCoord = tileCoord * KITE_VIS_BIN_TILE_SIZE + gtid.xy;

    bool inBounds = (pixelCoord.x < width && pixelCoord.y < height);
    int2 px = int2(pixelCoord);
    bool writeReceivers = (u_ResolveConfigParams.y & KITE_VIS_RESOLVE_FLAG_WRITE_RECEIVER_OUTPUTS) != 0u;
    bool depthOwnerCheck = (u_ResolveConfigParams.y & KITE_VIS_RESOLVE_FLAG_DEPTH_OWNER_CHECK) != 0u;

    uint packedVisID = 0u;
    if (inBounds) {
        packedVisID = g_VisBuffer.Load(int3(px, 0));
    }
    uint visDrawPlus1 = packedVisID >> 7u;
    uint visPrimID = packedVisID & 0x7Fu;
    bool validVis = inBounds && (visDrawPlus1 != 0u) && ((visDrawPlus1 - 1u) < u_ResolveConfigParams.x);

    VisDrawRecord rec = (VisDrawRecord)0;
    GPUBindlessMaterialRecord mat = (GPUBindlessMaterialRecord)0;
    if (validVis) {
        rec = g_VisDrawRecords[visDrawPlus1 - 1u];
        mat = g_BindlessMaterials[rec.MaterialIndex];
    }

    bool waveSameMat = false;
    uint waveMatIdx = 0u;
    uint wavePackedMeta = 0u;
    uint waveRecFlags = 0u;
#if defined(KITE_VIS_WAVE_FAST_PATH) && (KITE_VIS_WAVE_FAST_PATH == 1)
    bool waveEligible = validVis && ((rec.MaterialFlags & 2u) == 0u);
    bool enableWave = (u_ResolveBinPush.ModeFlags & KITE_VIS_RESOLVE_BIN_FLAG_WAVE) != 0u;
    bool waveAnyFg = WaveActiveAnyTrue(validVis);
    bool allElig = WaveActiveAllTrue(waveEligible);
    bool eqMat   = WaveActiveAllEqual(rec.MaterialIndex);
    bool eqMeta  = WaveActiveAllEqual(mat.TextureIndices1AndMeta.z);
    bool eqFlags = WaveActiveAllEqual(rec.MaterialFlags);
    waveSameMat = enableWave && allElig && eqMat && eqMeta && eqFlags;
    if (waveSameMat) {
        waveMatIdx = WaveReadLaneFirst(rec.MaterialIndex);
        wavePackedMeta = WaveReadLaneFirst(mat.TextureIndices1AndMeta.z);
        waveRecFlags = WaveReadLaneFirst(rec.MaterialFlags);
    }
    if ((u_ResolveBinPush.ModeFlags & KITE_VIS_RESOLVE_BIN_FLAG_WAVE_STATS) != 0u && waveAnyFg && WaveIsFirstLane()) {
        if (waveSameMat) {
            InterlockedAdd(out_WaveTelemetry[0], 1u);
        } else {
            InterlockedAdd(out_WaveTelemetry[1], 1u);
        }
    }
#endif

    if (!inBounds) {
        return;
    }
    if (visDrawPlus1 == 0u) {
        WriteEmptyOrSkippedPixel(px, writeReceivers);
        return;
    }
    // Preserve GPU heightfield terrain pixels evaluated cleanly by TerrainMaterialEvaluate.
    if ((packedVisID & 0x80000000u) != 0u) {
        return;
    }

    uint drawIdx = visDrawPlus1 - 1u;
    uint primID = visPrimID;
    if (drawIdx >= u_ResolveConfigParams.x) {
        WriteEmptyOrSkippedPixel(px, writeReceivers);
        return;
    }
    // Preserve MaterialGraph pixels evaluated by VisMaterialGraphEvaluate_<Hash> dispatches
    if ((rec.MaterialFlags & 2u) != 0u) {
        return;
    }

    GPUInstanceData inst = g_Instances[rec.InstanceIndex];
    bool isDeformed = ((rec.MaterialFlags & KITE_VIS_MAT_FLAG_DEFORMED_ARENA) != 0u) ||
                      ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_DEFORMED_ARENA) != 0u);
    bool isVPAG = ((rec.MaterialFlags & KITE_VIS_MAT_FLAG_VPAG_PAGE_POOL) != 0u) && !isDeformed;

    uint3 triIdx = uint3(0u, 0u, 0u);
    ArenaVertex v0;
    ArenaVertex v1;
    ArenaVertex v2;
    if (isVPAG) {
        KiteVirtualGeometryPageHeader ph = KiteLoadVirtualGeometryPageHeader(g_VGPagePool, rec.BaseIndex);
        if (ph.Magic == KITE_VPAG_MAGIC && rec.ClusterIndex < ph.ClusterCount) {
            KiteQuantizedClusterHeader qCluster = KiteLoadQuantizedClusterHeader(
                g_VGPagePool, rec.BaseIndex, ph.QuantizedHeadersByteOffset, rec.ClusterIndex);
            uint safeTri = min(primID, max(qCluster.TriangleCount, 1u) - 1u);
            uint3 lIdx = KiteLoadClusterLocalTriangleIndices(g_VGPagePool, rec.BaseIndex, qCluster, safeTri);
            KiteDecodedClusterVertex qv0 = KiteDecodeQuantizedClusterVertex(g_VGPagePool, rec.BaseIndex, qCluster, lIdx.x);
            KiteDecodedClusterVertex qv1 = KiteDecodeQuantizedClusterVertex(g_VGPagePool, rec.BaseIndex, qCluster, lIdx.y);
            KiteDecodedClusterVertex qv2 = KiteDecodeQuantizedClusterVertex(g_VGPagePool, rec.BaseIndex, qCluster, lIdx.z);
            v0.Position = qv0.Position; v0.Normal = qv0.Normal; v0.Tangent = qv0.Tangent; v0.TexCoord = qv0.UV0; v0.Color = float4(1.0, 1.0, 1.0, 1.0);
            v1.Position = qv1.Position; v1.Normal = qv1.Normal; v1.Tangent = qv1.Tangent; v1.TexCoord = qv1.UV0; v1.Color = float4(1.0, 1.0, 1.0, 1.0);
            v2.Position = qv2.Position; v2.Normal = qv2.Normal; v2.Tangent = qv2.Tangent; v2.TexCoord = qv2.UV0; v2.Color = float4(1.0, 1.0, 1.0, 1.0);
        } else {
            WriteEmptyOrSkippedPixel(px, writeReceivers);
            return;
        }
    } else {
        uint iByte0 = (rec.BaseIndex + primID * 3u) * 4u;
        triIdx = isDeformed ? g_DeformedArena.Load3(iByte0) : g_GeometryArena.Load3(iByte0);
        v0 = LoadArenaVertex(rec.BaseVertex + int(triIdx.x), isDeformed);
        v1 = LoadArenaVertex(rec.BaseVertex + int(triIdx.y), isDeformed);
        v2 = LoadArenaVertex(rec.BaseVertex + int(triIdx.z), isDeformed);
    }

    float4 wPos0 = KiteInstanceTransformPoint(inst, v0.Position);
    float4 wPos1 = KiteInstanceTransformPoint(inst, v1.Position);
    float4 wPos2 = KiteInstanceTransformPoint(inst, v2.Position);

    float4 c0 = mul(u_ResolveViewProjection, wPos0);
    float4 c1 = mul(u_ResolveViewProjection, wPos1);
    float4 c2 = mul(u_ResolveViewProjection, wPos2);

    float2 pixelCenter = float2(pixelCoord) + 0.5;
    float3 lambda, dLambdaDX, dLambdaDY;
    float visDepthZO;
    const GPUMaterialReliefRecord ownerRelief = g_MaterialReliefRecords[rec.MaterialIndex];
    const bool isTessDisplaced = KiteReliefWantsTessellation(ownerRelief.HeightMapAndMeta.z) &&
                                 (ownerRelief.ReliefParams.w > 1e-5) &&
                                 !KiteReliefUsesTerrainAtlas(ownerRelief.HeightMapAndMeta.z);
    const bool baryOk = ComputeHomogeneousBarycentrics(c0, c1, c2, pixelCenter, float2(width, height),
                                                       lambda, dLambdaDX, dLambdaDY, visDepthZO);
    if (!baryOk && !isTessDisplaced) {
        WriteEmptyOrSkippedPixel(px, writeReceivers);
        return;
    }

    float sceneDepth = 0.0;
    if (depthOwnerCheck || isTessDisplaced) {
        sceneDepth = g_SceneDepth.Load(int3(px, 0));
    }
    if (!baryOk && sceneDepth <= 1e-6) {
        WriteEmptyOrSkippedPixel(px, writeReceivers);
        return;
    }

    float3 dispWorldPos = float3(0.0, 0.0, 0.0);
    float3 projLambda = lambda;
    float3 projDLambdaDX = dLambdaDX;
    float3 projDLambdaDY = dLambdaDY;
    if (isTessDisplaced) {
        KiteProjectDisplacedPointOntoTriangle(
            pixelCenter, float2(width, height), sceneDepth, u_ResolveInvViewProjection,
            wPos0.xyz, wPos1.xyz, wPos2.xyz,
            dispWorldPos, projLambda, projDLambdaDX, projDLambdaDY);
    }

    // Shared Depth Ownership Arbitration (`C23-08.2` + M51-C1 displacement bound):
    // Preserve pixels overwritten closer by Forward/Skeletal(space6)/Cutout passes
    // without rejecting self-displaced Nanite tessellation micro-triangles.
    if (depthOwnerCheck) {
        const float3 ownerApproxWorld = isTessDisplaced
            ? (projLambda.x * wPos0.xyz + projLambda.y * wPos1.xyz + projLambda.z * wPos2.xyz)
            : (lambda.x * wPos0.xyz + lambda.y * wPos1.xyz + lambda.z * wPos2.xyz);
        float baseOwnerDepth = visDepthZO;
        if (isTessDisplaced) {
            const float4 ownerClip = mul(u_ResolveViewProjection, float4(ownerApproxWorld, 1.0));
            baseOwnerDepth = (ownerClip.w > 1e-6) ? saturate(ownerClip.z / ownerClip.w) : 0.0;
        }
        const float3 ownerCamPos = (length(u_CameraPosition.xyz) > 0.001) ? u_CameraPosition.xyz : u_ResolveCameraPosAndHDR.xyz;
        const float ownerRefDepthZO = KiteAdjustDepthOwnerRefForTessellation(
            baseOwnerDepth, ownerApproxWorld, ownerCamPos, u_ResolveViewProjection,
            ownerRelief.HeightMapAndMeta.z, ownerRelief.ReliefParams.w * 1.2);
        if (KiteBehindDepthOwner(ownerRefDepthZO, sceneDepth, isTessDisplaced)) {
            WriteEmptyOrSkippedPixel(px, writeReceivers);
            return;
        }
    }

    float3 worldPos = lambda.x * wPos0.xyz + lambda.y * wPos1.xyz + lambda.z * wPos2.xyz;
    if (isTessDisplaced) {
        const bool grazingOrOutside = !baryOk ||
            (min(lambda.x, min(lambda.y, lambda.z)) < -0.02) ||
            (max(max(abs(dLambdaDX.x), abs(dLambdaDX.y)), max(abs(dLambdaDY.x), abs(dLambdaDY.y))) > 0.5);
        lambda = projLambda;
        worldPos = dispWorldPos;
        if (grazingOrOutside) {
            dLambdaDX = projDLambdaDX;
            dLambdaDY = projDLambdaDY;
        }
    }
    float3 localPos = lambda.x * v0.Position + lambda.y * v1.Position + lambda.z * v2.Position;
    float3 localNrm = lambda.x * v0.Normal + lambda.y * v1.Normal + lambda.z * v2.Normal;
    float3 localTan = lambda.x * v0.Tangent.xyz + lambda.y * v1.Tangent.xyz + lambda.z * v2.Tangent.xyz;
    float  tanSign  = v0.Tangent.w;
    float2 rawUV    = lambda.x * v0.TexCoord + lambda.y * v1.TexCoord + lambda.z * v2.TexCoord;
    float4 vertCol  = lambda.x * v0.Color + lambda.y * v1.Color + lambda.z * v2.Color;

    float2 dUVdx = dLambdaDX.x * v0.TexCoord + dLambdaDX.y * v1.TexCoord + dLambdaDX.z * v2.TexCoord;
    float2 dUVdy = dLambdaDY.x * v0.TexCoord + dLambdaDY.y * v1.TexCoord + dLambdaDY.z * v2.TexCoord;

    float3 aCol = inst.WorldCol0.xyz;
    float3 bCol = inst.WorldCol1.xyz;
    float3 cCol = inst.WorldCol2.xyz;
    float handedness = dot(aCol, cross(bCol, cCol)) < 0.0 ? -1.0 : 1.0;
    float3 nrmWS = (cross(bCol, cCol) * localNrm.x +
                    cross(cCol, aCol) * localNrm.y +
                    cross(aCol, bCol) * localNrm.z) * handedness;
    nrmWS = KiteSafeNormalizeWS(nrmWS, float3(0.0, 1.0, 0.0));
    float3 tanWS3 = aCol * localTan.x + bCol * localTan.y + cCol * localTan.z;
    float4 tangentWS = float4(tanWS3, tanSign * handedness);

    float3 camPos = (length(u_CameraPosition.xyz) > 0.001) ? u_CameraPosition.xyz : u_ResolveCameraPosAndHDR.xyz;
    float3 V = KiteSafeNormalizeWS(camPos - worldPos, nrmWS);
    float tessFadeWeight = isTessDisplaced ? KiteComputeTessellationFadeWeight(worldPos, camPos, asuint(u_ResolveTimeParams.w)) : 0.0;

    float4 albedo;
    float roughness;
    float metallic;
    float ao;
    float3 emissive;
    float3 N;
    GPUBindlessMaterialRecord shadingMat = mat;
    GPUMaterialReliefRecord shadingRelief = (GPUMaterialReliefRecord)0;

#if defined(KITE_VIS_WAVE_FAST_PATH) && (KITE_VIS_WAVE_FAST_PATH == 1)
    if (waveSameMat) {
        shadingMat = g_BindlessMaterials[waveMatIdx];
        shadingRelief = g_MaterialReliefRecords[waveMatIdx];
        EvalVisMaterialProperties(
            shadingMat, shadingRelief, wavePackedMeta, waveRecFlags,
            worldPos, localPos, v0.Position, v1.Position, v2.Position,
            wPos0.xyz, wPos1.xyz, wPos2.xyz, dLambdaDX, dLambdaDY,
            rawUV, dUVdx, dUVdy, vertCol, nrmWS, tangentWS, V, true, tessFadeWeight,
            albedo, roughness, metallic, ao, emissive, N);
    } else
#endif
    {
        shadingRelief = ownerRelief;
        EvalVisMaterialProperties(
            shadingMat, shadingRelief, shadingMat.TextureIndices1AndMeta.z, rec.MaterialFlags,
            worldPos, localPos, v0.Position, v1.Position, v2.Position,
            wPos0.xyz, wPos1.xyz, wPos2.xyz, dLambdaDX, dLambdaDY,
            rawUV, dUVdx, dUVdy, vertCol, nrmWS, tangentWS, V, false, tessFadeWeight,
            albedo, roughness, metallic, ao, emissive, N);
    }

    if ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_INSTANCED_FOLIAGE) != 0u) {
        const GPUFoliageInstanceMeta fmeta = g_FoliageMeta[rec.InstanceIndex];
        if ((fmeta.FoliageFlags & KITE_GPU_FOLIAGE_META_FLAG_ACTIVE) != 0u) {
            const float4 groundTint = KiteUnpackRGBA8(fmeta.GroundColorTintRGBA8);
            if (groundTint.a > 0.0) {
                const float rootWeight = saturate(1.0 - vertCol.b) * 0.5 + 0.25;
                albedo.rgb *= lerp(float3(1.0, 1.0, 1.0), groundTint.rgb, rootWeight * groundTint.a);
            }
            albedo.rgb *= lerp(0.92, 1.08, saturate(fmeta.PerInstanceRandom));
        }
    }

    KiteApplyDecalDBuffer(px, nrmWS, albedo.rgb, N, roughness, metallic);
    N = KiteEvaluateGrazingNormalSoftening(N, nrmWS, V);
    N = KiteClampShadingNormalToView(N, V, nrmWS);

    const uint shadingReliefMeta = shadingRelief.HeightMapAndMeta.z;
    const uint shadingFidelityPacked = shadingRelief.HeightMapAndMeta.w;
    const float specAAGeomStr = KiteUnpackFidelitySpecularAA(shadingReliefMeta, shadingFidelityPacked);
    if (specAAGeomStr > 1e-4) {
        float3 dLocalNdx = dLambdaDX.x * v0.Normal + dLambdaDX.y * v1.Normal + dLambdaDX.z * v2.Normal;
        float3 dLocalNdy = dLambdaDY.x * v0.Normal + dLambdaDY.y * v1.Normal + dLambdaDY.z * v2.Normal;
        float3 dGeomNdx = (cross(bCol, cCol) * dLocalNdx.x + cross(cCol, aCol) * dLocalNdx.y + cross(aCol, bCol) * dLocalNdx.z) * handedness;
        float3 dGeomNdy = (cross(bCol, cCol) * dLocalNdy.x + cross(cCol, aCol) * dLocalNdy.y + cross(aCol, bCol) * dLocalNdy.z) * handedness;
        roughness = KiteApplyAnalyticalSpecularAA(dGeomNdx, dGeomNdy, roughness, specAAGeomStr);
    }

    float3 tangent = tangentWS.xyz - N * dot(N, tangentWS.xyz);
    if (dot(tangent, tangent) < 1e-8) {
        tangent = cross(abs(N.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0), N);
    }
    tangent = normalize(tangent);
    bool negBitangent = (tangentWS.w < 0.0);

    bool hasCoatOrAniso = (shadingMat.ExtraMaterial.x > 0.001) || (abs(shadingMat.ExtraMaterial.z) > 0.001);
    bool hasSheen = (shadingMat.ExtraMaterial.w >= 0.0) && (dot(shadingMat.SheenAndSSS.rgb, shadingMat.SheenAndSSS.rgb) > 1e-6);
    const float matSpecular = KiteUnpackFidelitySpecular(shadingReliefMeta, shadingFidelityPacked);
    const float matMicroShadow = KiteUnpackFidelityMicroShadow(shadingReliefMeta, shadingFidelityPacked);
    const bool isTwoSidedFoliage = KiteReliefIsTwoSidedFoliage(shadingReliefMeta);
    const bool hasCustomSpecular = (abs(matSpecular - 0.5) >= 0.01);
    const bool hasCustomMicroShadow = (matMicroShadow > 1e-4) && (abs(matMicroShadow - 0.75) >= 0.015);

    uint shadingModelID = KITE_VIS_SHADING_MODEL_STANDARD_PBR;
    uint gbufferFlags = KITE_VIS_GBUFFER_FLAG_HAS_REFLECTION | (negBitangent ? KITE_VIS_GBUFFER_FLAG_ANISO_SIGN_NEG : 0u);
    float4 gb3 = float4(0.0, 0.0, 0.0, 0.0);
    if (hasCoatOrAniso) {
        shadingModelID = KITE_VIS_SHADING_MODEL_CLEARCOAT_ANISO;
        gb3 = float4(
            shadingMat.ExtraMaterial.x,
            clamp(shadingMat.ExtraMaterial.y, 0.04, 1.0),
            shadingMat.ExtraMaterial.z,
            KiteEncodeAnisoTangentAngle(N, tangent));
    } else if (hasSheen) {
        shadingModelID = KITE_VIS_SHADING_MODEL_SHEEN;
        gb3 = float4(
            shadingMat.SheenAndSSS.rgb,
            clamp(shadingMat.ExtraMaterial.w, 0.04, 1.0));
    } else if (isTwoSidedFoliage) {
        shadingModelID = KITE_VIS_SHADING_MODEL_TWO_SIDED_FOLIAGE;
        gb3 = float4(shadingMat.SheenAndSSS.rgb, saturate(matSpecular));
        if (matMicroShadow <= 1e-4) {
            gbufferFlags |= KITE_VIS_GBUFFER_FLAG_DISABLE_MICRO_SHADOW;
        }
    } else if (hasCustomSpecular || hasCustomMicroShadow) {
        shadingModelID = KITE_VIS_SHADING_MODEL_EXTENDED_PBR;
        gb3 = float4(saturate(matSpecular), saturate(matMicroShadow), 0.0, 0.0);
    } else if (matMicroShadow <= 1e-4) {
        gbufferFlags |= KITE_VIS_GBUFFER_FLAG_DISABLE_MICRO_SHADOW;
    }

    out_GBuffer0[px] = float4(saturate(albedo.rgb), saturate(ao));
    out_GBuffer1[px] = float4(KiteOctEncodeNormal(N), clamp(roughness, 0.04, 1.0), saturate(metallic));
    out_GBuffer2[px] = float4(clamp(emissive, 0.0, 65000.0), KitePackGBufferShadingMeta(shadingModelID, gbufferFlags));
    out_GBuffer3[px] = gb3;

    if (writeReceivers) {
        out_ReceiverNormal[px] = float4(N, 1.0);
        out_ReceiverMaterial[px] = float4(roughness, metallic, ao, 1.0);

        uint decalCorrHash = g_DecalCorrespondenceHash.Load(int3(px, 0));
        uint corrID = ComputeVisCorrespondenceID(inst.IdentityAndGeneration.x, rec.GeometryGeneration, u_ResolveConfigParams.w);
        if (decalCorrHash != 0u) {
            corrID ^= decalCorrHash;
            corrID *= 0x85EBCA77u;
            corrID ^= (corrID >> 16u);
            if (corrID == 0u) {
                corrID = 1u;
            }
        }
        out_CorrespondenceID[px] = corrID;

        float3 prevLocal0 = isDeformed ? asfloat(g_DeformedArena.Load3(inst.ArenaOffsets.w + triIdx.x * 16u)) : v0.Position;
        float3 prevLocal1 = isDeformed ? asfloat(g_DeformedArena.Load3(inst.ArenaOffsets.w + triIdx.y * 16u)) : v1.Position;
        float3 prevLocal2 = isDeformed ? asfloat(g_DeformedArena.Load3(inst.ArenaOffsets.w + triIdx.z * 16u)) : v2.Position;
        float4 prevW0 = KiteInstanceTransformPrevPoint(inst, prevLocal0);
        float4 prevW1 = KiteInstanceTransformPrevPoint(inst, prevLocal1);
        float4 prevW2 = KiteInstanceTransformPrevPoint(inst, prevLocal2);
        float3 prevWorldPos = lambda.x * prevW0.xyz + lambda.y * prevW1.xyz + lambda.z * prevW2.xyz;
        bool hasUnjittered = (u_ResolveConfigParams.y & 32u) != 0u;
        float4 currClip = mul(hasUnjittered ? u_ResolveUnjitteredViewProjection : u_ResolveViewProjection, float4(worldPos, 1.0));
        float4 prevClip = mul(hasUnjittered ? u_ResolvePrevUnjitteredViewProjection : u_ResolvePrevViewProjection, float4(prevWorldPos, 1.0));
        float2 currUV = float2((currClip.x / max(currClip.w, 1e-6)) * 0.5 + 0.5,
                               0.5 - (currClip.y / max(currClip.w, 1e-6)) * 0.5);
        float2 prevUV = float2((prevClip.x / max(prevClip.w, 1e-6)) * 0.5 + 0.5,
                               0.5 - (prevClip.y / max(prevClip.w, 1e-6)) * 0.5);
        float2 motion = prevUV - currUV;
        float validity = 1.0;
        if ((u_ResolveConfigParams.y & KITE_VIS_RESOLVE_FLAG_HAS_PREV_CORRESPONDENCE) != 0u) {
            int2 prevPx = clamp(int2(floor(prevUV * float2(width, height))), int2(0, 0), int2(int(width) - 1, int(height) - 1));
            uint prevCorr = g_PrevCorrespondence.Load(int3(prevPx, 0));
            validity = (prevCorr == corrID) ? 1.0 : 0.0;
        }
        float prevDepth = (prevClip.w > 1e-6) ? saturate(prevClip.z / prevClip.w) : -1.0;
        float packedPrevDepth = (prevDepth >= 0.0) ? prevDepth : -0.5;
        out_ReceiverMotionValidity[px] = float4(motion, validity, packedPrevDepth);
    }
}
