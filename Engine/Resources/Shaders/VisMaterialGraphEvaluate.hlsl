#include "VisBufferBinningCommon.hlsli"
#include "VisGBufferCommon.hlsli"
#include "GPUInstanceCommon.hlsli"
#include "VirtualGeometryQuantizedDecode.hlsli"
#include "PBRCommon.hlsli"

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

#define KITE_VIS_MAT_FLAG_DEFORMED_ARENA 4096u
#define KITE_VIS_MAT_FLAG_VPAG_PAGE_POOL 8192u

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
// space9: Persistent Bindless Material, MaterialGraph ParamHeap & Texture Tables
// =============================================================================
struct GPUBindlessMaterialRecord {
    float4 BaseColor;
    float4 SecondaryColor;
    float4 PBRParams;
    float4 UVAndCoat;
    float4 ExtraMaterial;
    float4 SheenAndSSS;
    uint4  TextureIndices0;
    uint4  TextureIndices1AndMeta; // x = ParamByteOffset, y = GraphLayoutHash32, z = PackedMeta, w = MaterialGeneration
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

#include "MaterialCollectionBindless.hlsli"

#define KITE_RELIEF_ENABLE_BINDLESS_HELPERS 1
#include "SurfaceParallaxCommon.hlsli"
#include "SurfaceNormalCommon.hlsli"

// =============================================================================
// MaterialGraph Surface ABI Helpers (Shared with MaterialSurface.hlsl)
// =============================================================================
struct MaterialSurface {
    float3 BaseColor;
    float Metallic;
    float Roughness;
    float3 Normal;
    float3 Emission;
    float AO;
    float Clearcoat;
    float ClearcoatRoughness;
    float Anisotropy;
    float AnisotropyRotation;
    float3 SheenColor;
    float SheenRoughness;
    float3 SubsurfaceColor;
    float SubsurfaceRadius;
    float3 AbsorptionColor;
    float IOR;
    float Dispersion;
    uint FeatureFlags;
    float Opacity;
    float RefractionStrength;
    float Thickness;
    float3 RefractionTint;
    uint SurfaceType;
    float Specular;
    float MicroShadowStrength;
    float SpecularAAStrength;
    float PixelDepthOffset;
};

static float3 g_KiteGraphWorldNormal = float3(0.0, 1.0, 0.0);
static float4 g_KiteGraphWorldTangent = float4(1.0, 0.0, 0.0, 1.0);
static float3 g_KiteGraphViewDir = float3(0.0, 0.0, 1.0);
static float  g_KiteGraphTime = 0.0;
static float3 g_KiteGraphWorldPos = float3(0.0, 0.0, 0.0);
static float3 g_KiteGraphWorldPosDX = float3(0.0, 0.0, 0.0);
static float3 g_KiteGraphWorldPosDY = float3(0.0, 0.0, 0.0);
static float4 g_KiteGraphVertexColor = float4(1.0, 1.0, 1.0, 1.0);
static float2 g_KiteGraphUV1 = float2(0.0, 0.0);
static float3 g_KiteGraphCameraPos = float3(0.0, 0.0, 0.0);
static float3 g_KiteGraphObjectPos = float3(0.0, 0.0, 0.0);
static float4 g_KiteGraphObjectBounds = float4(0.5, 0.5, 0.5, 0.8660254);
static float  g_KiteGraphInstanceRandom = 0.0;
static float4 g_KiteGraphGroundColorTint = float4(1.0, 1.0, 1.0, 1.0);
static float4 g_KiteGraphScreenPos = float4(0.0, 0.0, 0.0, 0.0);
static float  g_KiteGraphSceneDepth = 0.0;
static float  g_KiteGraphPixelDepth = 0.0;
static float  g_KiteGraphIsFrontFace = 1.0;
static float3 g_KiteGraphSunDir = float3(0.45, 0.85, 0.25);

float KiteHashInstanceRandom(uint2 identityXY) {
    uint h = identityXY.x * 0x9E3779B1u ^ identityXY.y * 0x85EBCA77u + 0xC2B2AE3Du;
    h ^= h >> 16u;
    h *= 0x7FEB352Du;
    h ^= h >> 15u;
    return float(h & 0x00FFFFFFu) / 16777216.0;
}

float3 KiteComputeWorldNormalFromInstance(GPUInstanceData inst, float3 localN) {
    float3 aCol = inst.WorldCol0.xyz;
    float3 bCol = inst.WorldCol1.xyz;
    float3 cCol = inst.WorldCol2.xyz;
    float detSign = dot(aCol, cross(bCol, cCol)) < 0.0 ? -1.0 : 1.0;
    float3 nrmWS = (cross(bCol, cCol) * localN.x +
                    cross(cCol, aCol) * localN.y +
                    cross(aCol, bCol) * localN.z) * detSign;
    float lenSq = dot(nrmWS, nrmWS);
    return (lenSq > 1e-12) ? (nrmWS * rsqrt(lenSq)) : float3(0.0, 1.0, 0.0);
}

float3 KiteComputePrevWorldNormalFromInstance(GPUInstanceData inst, float3 localN) {
    float3 aCol = inst.PrevWorldCol0.xyz;
    float3 bCol = inst.PrevWorldCol1.xyz;
    float3 cCol = inst.PrevWorldCol2.xyz;
    float detSign = dot(aCol, cross(bCol, cCol)) < 0.0 ? -1.0 : 1.0;
    float3 nrmWS = (cross(bCol, cCol) * localN.x +
                    cross(cCol, aCol) * localN.y +
                    cross(aCol, bCol) * localN.z) * detSign;
    float lenSq = dot(nrmWS, nrmWS);
    return (lenSq > 1e-12) ? (nrmWS * rsqrt(lenSq)) : float3(0.0, 1.0, 0.0);
}

#ifndef KITE_SAFE_NORMAL_DEFINED
#define KITE_SAFE_NORMAL_DEFINED 1
float3 KiteSafeNormal(float3 value, float3 fallback) {
    return dot(value, value) > 1e-12 ? normalize(value) : fallback;
}
#endif

void KiteComputeOrthonormalTBN(
    float3 worldNormal,
    float4 worldTangent,
    out float3 geometricNormal,
    out float3 tangent,
    out float3 bitangent) {
    geometricNormal = KiteSafeNormal(worldNormal, float3(0, 1, 0));
    float3 fallbackTangent = abs(geometricNormal.z) < 0.99
        ? cross(float3(0, 0, 1), geometricNormal)
        : cross(float3(0, 1, 0), geometricNormal);
    tangent = KiteSafeNormal(worldTangent.xyz - geometricNormal * dot(worldTangent.xyz, geometricNormal),
                             normalize(fallbackTangent));
    bitangent = normalize(cross(geometricNormal, tangent)) * (worldTangent.w < 0.0 ? -1.0 : 1.0);
}

void KiteRotateAnisotropicBasis(
    inout float3 tangent,
    inout float3 bitangent,
    float rotationTurns) {
    float sn, cs;
    sincos(rotationTurns * 2.0 * PI, sn, cs);
    float3 rotatedT = tangent * cs + bitangent * sn;
    bitangent = bitangent * cs - tangent * sn;
    tangent = rotatedT;
}

void KiteBuildShadingBasis(float3 shadedNormal, float4 worldTangent, out float3 tangent, out float3 bitangent) {
    float3 t = worldTangent.xyz - shadedNormal * dot(shadedNormal, worldTangent.xyz);
    if (dot(t, t) < 1e-8) {
        t = cross(abs(shadedNormal.y) < 0.99 ? float3(0, 1, 0) : float3(1, 0, 0), shadedNormal);
    }
    tangent = normalize(t);
    bitangent = normalize(cross(shadedNormal, tangent)) * (worldTangent.w < 0.0 ? -1.0 : 1.0);
}

float3 KiteEvaluateWorldNormalFromTBN(float3 worldNormal, float4 worldTangent, float3 surfaceNormalTS) {
    float3 geometricNormal, tangent, bitangent;
    KiteComputeOrthonormalTBN(worldNormal, worldTangent, geometricNormal, tangent, bitangent);
    return KiteSafeNormal(
        tangent * surfaceNormalTS.x + bitangent * surfaceNormalTS.y + geometricNormal * surfaceNormalTS.z,
        geometricNormal);
}

#include "WindCommon.hlsli"
#include "KiteDepthCommon.hlsli"

// @KITE_GRAPH_DECLARATIONS@
// @KITE_GRAPH_FUNCTION@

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

    if (pixelCoord.x >= width || pixelCoord.y >= height) {
        return;
    }

    int2 px = int2(pixelCoord);
    bool writeReceivers = (u_ResolveConfigParams.y & KITE_VIS_RESOLVE_FLAG_WRITE_RECEIVER_OUTPUTS) != 0u;
    bool depthOwnerCheck = (u_ResolveConfigParams.y & KITE_VIS_RESOLVE_FLAG_DEPTH_OWNER_CHECK) != 0u;

    uint packedVisID = g_VisBuffer.Load(int3(px, 0));
    uint visDrawPlus1 = packedVisID >> 7u;
    uint visPrimID = packedVisID & 0x7Fu;
    if (visDrawPlus1 == 0u || (visDrawPlus1 - 1u) >= u_ResolveConfigParams.x) {
        return;
    }

    VisDrawRecord rec = g_VisDrawRecords[visDrawPlus1 - 1u];
    // Preserve built-in material pixels written by VisMaterialEvaluate
    if ((rec.MaterialFlags & 2u) == 0u) {
        return;
    }

    GPUBindlessMaterialRecord mat = g_BindlessMaterials[rec.MaterialIndex];
    // Preserve pixels belonging to other compiled MaterialGraph layouts
    if (mat.TextureIndices1AndMeta.y != u_ResolveBinPush.FamilySlot) {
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
            uint safeTri = min(visPrimID, max(qCluster.TriangleCount, 1u) - 1u);
            uint3 lIdx = KiteLoadClusterLocalTriangleIndices(g_VGPagePool, rec.BaseIndex, qCluster, safeTri);
            KiteDecodedClusterVertex qv0 = KiteDecodeQuantizedClusterVertex(g_VGPagePool, rec.BaseIndex, qCluster, lIdx.x);
            KiteDecodedClusterVertex qv1 = KiteDecodeQuantizedClusterVertex(g_VGPagePool, rec.BaseIndex, qCluster, lIdx.y);
            KiteDecodedClusterVertex qv2 = KiteDecodeQuantizedClusterVertex(g_VGPagePool, rec.BaseIndex, qCluster, lIdx.z);
            v0.Position = qv0.Position; v0.Normal = qv0.Normal; v0.Tangent = qv0.Tangent; v0.TexCoord = qv0.UV0; v0.Color = float4(1.0, 1.0, 1.0, 1.0);
            v1.Position = qv1.Position; v1.Normal = qv1.Normal; v1.Tangent = qv1.Tangent; v1.TexCoord = qv1.UV0; v1.Color = float4(1.0, 1.0, 1.0, 1.0);
            v2.Position = qv2.Position; v2.Normal = qv2.Normal; v2.Tangent = qv2.Tangent; v2.TexCoord = qv2.UV0; v2.Color = float4(1.0, 1.0, 1.0, 1.0);
        } else {
            return;
        }
    } else {
        uint iByte0 = (rec.BaseIndex + visPrimID * 3u) * 4u;
        triIdx = isDeformed ? g_DeformedArena.Load3(iByte0) : g_GeometryArena.Load3(iByte0);
        v0 = LoadArenaVertex(rec.BaseVertex + int(triIdx.x), isDeformed);
        v1 = LoadArenaVertex(rec.BaseVertex + int(triIdx.y), isDeformed);
        v2 = LoadArenaVertex(rec.BaseVertex + int(triIdx.z), isDeformed);
    }

    float4 wPos0 = KiteInstanceTransformPoint(inst, v0.Position);
    float4 wPos1 = KiteInstanceTransformPoint(inst, v1.Position);
    float4 wPos2 = KiteInstanceTransformPoint(inst, v2.Position);
#ifdef KITE_MATERIAL_GRAPH_HAS_WPO
    {
        float3 camPosWPO = (length(u_CameraPosition.xyz) > 0.001) ? u_CameraPosition.xyz : u_ResolveCameraPosAndHDR.xyz;
        float4 instBounds = float4((inst.LocalBoundsMaxAndPad.xyz - inst.LocalBoundsMinAndScale.xyz) * 0.5, max(inst.WorldBoundsSphere.w, 0.001));
        float  instRand = KiteHashInstanceRandom(inst.IdentityAndGeneration.xy);
        if ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_INSTANCED_FOLIAGE) != 0u) {
            const GPUFoliageInstanceMeta fmetaWpo = g_FoliageMeta[rec.InstanceIndex];
            if ((fmetaWpo.FoliageFlags & KITE_GPU_FOLIAGE_META_FLAG_ACTIVE) != 0u) {
                instRand = saturate(fmetaWpo.PerInstanceRandom);
            }
        }
        KiteWPOInput wpoIn0;
        wpoIn0.LocalPos = v0.Position;
        wpoIn0.WorldPos = wPos0.xyz;
        wpoIn0.WorldNormal = KiteComputeWorldNormalFromInstance(inst, v0.Normal);
        wpoIn0.TexCoord = v0.TexCoord;
        wpoIn0.VertexColor = v0.Color;
        wpoIn0.UV1 = v0.TexCoord;
        wpoIn0.ObjectPos = inst.WorldCol3.xyz;
        wpoIn0.ObjectBounds = instBounds;
        wpoIn0.InstanceRandom = instRand;
        wpoIn0.CameraPos = camPosWPO;
        KiteWPOInput wpoIn1;
        wpoIn1.LocalPos = v1.Position;
        wpoIn1.WorldPos = wPos1.xyz;
        wpoIn1.WorldNormal = KiteComputeWorldNormalFromInstance(inst, v1.Normal);
        wpoIn1.TexCoord = v1.TexCoord;
        wpoIn1.VertexColor = v1.Color;
        wpoIn1.UV1 = v1.TexCoord;
        wpoIn1.ObjectPos = inst.WorldCol3.xyz;
        wpoIn1.ObjectBounds = instBounds;
        wpoIn1.InstanceRandom = instRand;
        wpoIn1.CameraPos = camPosWPO;
        KiteWPOInput wpoIn2;
        wpoIn2.LocalPos = v2.Position;
        wpoIn2.WorldPos = wPos2.xyz;
        wpoIn2.WorldNormal = KiteComputeWorldNormalFromInstance(inst, v2.Normal);
        wpoIn2.TexCoord = v2.TexCoord;
        wpoIn2.VertexColor = v2.Color;
        wpoIn2.UV1 = v2.TexCoord;
        wpoIn2.ObjectPos = inst.WorldCol3.xyz;
        wpoIn2.ObjectBounds = instBounds;
        wpoIn2.InstanceRandom = instRand;
        wpoIn2.CameraPos = camPosWPO;
        wPos0.xyz += KiteEvaluateWPO(wpoIn0, u_ResolveTimeParams.x, mat.TextureIndices1AndMeta.x);
        wPos1.xyz += KiteEvaluateWPO(wpoIn1, u_ResolveTimeParams.x, mat.TextureIndices1AndMeta.x);
        wPos2.xyz += KiteEvaluateWPO(wpoIn2, u_ResolveTimeParams.x, mat.TextureIndices1AndMeta.x);
    }
#endif

    float4 c0 = mul(u_ResolveViewProjection, wPos0);
    float4 c1 = mul(u_ResolveViewProjection, wPos1);
    float4 c2 = mul(u_ResolveViewProjection, wPos2);

    float2 pixelCenter = float2(pixelCoord) + 0.5;
    float3 lambda, dLambdaDX, dLambdaDY;
    float visDepthZO;
    const GPUMaterialReliefRecord graphRelief = g_MaterialReliefRecords[rec.MaterialIndex];
    const uint graphReliefMeta = graphRelief.HeightMapAndMeta.z;
    const uint graphFidelityPacked = graphRelief.HeightMapAndMeta.w;
    const bool isTessDisplaced = KiteReliefWantsTessellation(graphReliefMeta) &&
                                 (graphRelief.ReliefParams.w > 1e-5) &&
                                 !KiteReliefUsesTerrainAtlas(graphReliefMeta);
    const bool baryOk = ComputeHomogeneousBarycentrics(c0, c1, c2, pixelCenter, float2(width, height),
                                                       lambda, dLambdaDX, dLambdaDY, visDepthZO);
    if (!baryOk && !isTessDisplaced) {
        WriteEmptyOrSkippedPixel(px, writeReceivers);
        return;
    }

    float rawSceneZ = g_SceneDepth.Load(int3(px, 0));
    if (!baryOk && rawSceneZ <= 1e-6) {
        WriteEmptyOrSkippedPixel(px, writeReceivers);
        return;
    }

    float3 dispWorldPos = float3(0.0, 0.0, 0.0);
    float3 projLambda = lambda;
    float3 projDLambdaDX = dLambdaDX;
    float3 projDLambdaDY = dLambdaDY;
    if (isTessDisplaced) {
        KiteProjectDisplacedPointOntoTriangle(
            pixelCenter, float2(width, height), rawSceneZ, u_ResolveInvViewProjection,
            wPos0.xyz, wPos1.xyz, wPos2.xyz,
            dispWorldPos, projLambda, projDLambdaDX, projDLambdaDY);
    }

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
            graphReliefMeta, graphRelief.ReliefParams.w * 1.2);
        if (KiteBehindDepthOwner(ownerRefDepthZO, rawSceneZ, isTessDisplaced || KiteReliefUsesTerrainAtlas(graphReliefMeta))) {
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
    float3 localNrm = lambda.x * v0.Normal + lambda.y * v1.Normal + lambda.z * v2.Normal;
    float3 localTan = lambda.x * v0.Tangent.xyz + lambda.y * v1.Tangent.xyz + lambda.z * v2.Tangent.xyz;
    float  tanSign  = v0.Tangent.w;
    float2 rawUV    = lambda.x * v0.TexCoord + lambda.y * v1.TexCoord + lambda.z * v2.TexCoord;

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

    float3 geomN = KiteSafeNormal(nrmWS, float3(0.0, 1.0, 0.0));
    float3 camPos = (length(u_CameraPosition.xyz) > 0.001) ? u_CameraPosition.xyz : u_ResolveCameraPosAndHDR.xyz;
    float3 V = KiteSafeNormal(camPos - worldPos, geomN);
    bool frontFacing = dot(geomN, V) >= 0.0;
    if (!frontFacing) {
        geomN = -geomN;
    }
    g_KiteGraphWorldNormal = geomN;
    g_KiteGraphWorldTangent = tangentWS;
    g_KiteGraphViewDir = V;
    g_KiteGraphSunDir = (length(u_SunDirection.xyz) > 0.01)
        ? normalize(u_SunDirection.xyz)
        : normalize(float3(0.45, 0.85, 0.25));
    g_KiteGraphTime = u_ResolveTimeParams.x;
    g_KiteGraphWorldPos = worldPos;
    g_KiteGraphWorldPosDX = dLambdaDX.x * wPos0.xyz + dLambdaDX.y * wPos1.xyz + dLambdaDX.z * wPos2.xyz;
    g_KiteGraphWorldPosDY = dLambdaDY.x * wPos0.xyz + dLambdaDY.y * wPos1.xyz + dLambdaDY.z * wPos2.xyz;
    g_KiteGraphVertexColor = lambda.x * v0.Color + lambda.y * v1.Color + lambda.z * v2.Color;
    g_KiteGraphUV1 = rawUV;
    g_KiteGraphCameraPos = camPos;
    g_KiteGraphObjectPos = inst.WorldCol3.xyz;
    g_KiteGraphObjectBounds = float4(
        (inst.LocalBoundsMaxAndPad.xyz - inst.LocalBoundsMinAndScale.xyz) * 0.5,
        max(inst.WorldBoundsSphere.w, 0.001));
    g_KiteGraphInstanceRandom = KiteHashInstanceRandom(inst.IdentityAndGeneration.xy);
    g_KiteGraphGroundColorTint = float4(1.0, 1.0, 1.0, 1.0);
    bool isActiveInstancedFoliage = false;
    GPUFoliageInstanceMeta fmeta = (GPUFoliageInstanceMeta)0;
    if ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_INSTANCED_FOLIAGE) != 0u) {
        fmeta = g_FoliageMeta[rec.InstanceIndex];
        if ((fmeta.FoliageFlags & KITE_GPU_FOLIAGE_META_FLAG_ACTIVE) != 0u) {
            isActiveInstancedFoliage = true;
            g_KiteGraphInstanceRandom = saturate(fmeta.PerInstanceRandom);
            g_KiteGraphGroundColorTint = KiteUnpackRGBA8(fmeta.GroundColorTintRGBA8);
        }
    }
    g_KiteGraphScreenPos = float4(pixelCenter * u_ResolveViewportParams.zw, pixelCenter);
    g_KiteGraphSceneDepth = KiteLinearizeSceneDepth(rawSceneZ, u_ResolveProjection);
    g_KiteGraphPixelDepth = KiteLinearizeSceneDepth(baryOk ? visDepthZO : rawSceneZ, u_ResolveProjection);
    g_KiteGraphIsFrontFace = frontFacing ? 1.0 : 0.0;

    MaterialSurface surf = KiteEvaluateMaterialCompute(rawUV, dUVdx, dUVdy, mat.TextureIndices1AndMeta.x);
    if (surf.PixelDepthOffset > 1e-5) {
        worldPos -= V * max(surf.PixelDepthOffset, 0.0);
    }

    float3 surfaceNormalTS = KiteSafeNormal(surf.Normal, float3(0.0, 0.0, 1.0));
    if (isTessDisplaced) {
        const bool hasExplicitH = KiteReliefHasExplicitHeightMap(graphReliefMeta) && (graphRelief.HeightMapAndMeta.x != 0u);
        const bool useOrmH = !hasExplicitH && KiteReliefUseORMAlphaHeight(graphReliefMeta) && (mat.TextureIndices0.z != 0u);
        if (hasExplicitH || useOrmH) {
            const uint heightTexIdx = hasExplicitH ? graphRelief.HeightMapAndMeta.x : mat.TextureIndices0.z;
            const uint graphSmpIdx = min(mat.TextureIndices1AndMeta.z & 0xFFu, 15u);
            const float2 uvMacro = rawUV * mat.UVAndCoat.xy + mat.UVAndCoat.zw;
            float3 macroN_TS = KiteComputeHeightDerivedNormalTS_Bindless(
                heightTexIdx, graphSmpIdx, false, uvMacro, !hasExplicitH, max(graphRelief.ReliefParams.w * 2.0, 0.05));
            const float macroFade = KiteComputeTessellationFadeWeight(worldPos, camPos, asuint(u_ResolveTimeParams.w));
            macroN_TS = normalize(lerp(float3(0.0, 0.0, 1.0), macroN_TS, macroFade));
            surfaceNormalTS = KiteBlendNormalsRNM(macroN_TS, surfaceNormalTS);
        }
    }

    float3 N = KiteEvaluateWorldNormalFromTBN(nrmWS, tangentWS, surfaceNormalTS);
    float3 albedo = surf.BaseColor;
    if (isActiveInstancedFoliage) {
        if (g_KiteGraphGroundColorTint.a > 0.0) {
            const float rootWeight = saturate(1.0 - g_KiteGraphVertexColor.b) * 0.5 + 0.25;
            albedo *= lerp(float3(1.0, 1.0, 1.0), g_KiteGraphGroundColorTint.rgb, rootWeight * g_KiteGraphGroundColorTint.a);
        }
        albedo *= lerp(0.92, 1.08, saturate(fmeta.PerInstanceRandom));
    }
    float roughness = clamp(surf.Roughness, 0.04, 1.0);
    if (surf.SpecularAAStrength > 1e-4) {
        float3 dLocalNdx = dLambdaDX.x * v0.Normal + dLambdaDX.y * v1.Normal + dLambdaDX.z * v2.Normal;
        float3 dLocalNdy = dLambdaDY.x * v0.Normal + dLambdaDY.y * v1.Normal + dLambdaDY.z * v2.Normal;
        float3 dGeomNdx = (cross(bCol, cCol) * dLocalNdx.x + cross(cCol, aCol) * dLocalNdx.y + cross(aCol, bCol) * dLocalNdx.z) * handedness;
        float3 dGeomNdy = (cross(bCol, cCol) * dLocalNdy.x + cross(cCol, aCol) * dLocalNdy.y + cross(aCol, bCol) * dLocalNdy.z) * handedness;
        roughness = KiteApplyAnalyticalSpecularAA(dGeomNdx, dGeomNdy, roughness, surf.SpecularAAStrength);
    }
    float metallic = saturate(surf.Metallic);
    float ao = saturate(surf.AO);
    KiteApplyDecalDBuffer(px, nrmWS, albedo, N, roughness, metallic);
    N = KiteEvaluateGrazingNormalSoftening(N, nrmWS, V);
    N = KiteClampShadingNormalToView(N, V, nrmWS);

    float3 tangent, bitangent;
    KiteBuildShadingBasis(N, tangentWS, tangent, bitangent);
    KiteRotateAnisotropicBasis(tangent, bitangent, surf.AnisotropyRotation);
    bool negBitangent = (dot(cross(N, tangent), bitangent) < 0.0);

    bool hasCoatOrAniso = (surf.Clearcoat > 0.001) || (abs(surf.Anisotropy) > 0.001);
    bool hasSheen = (surf.SheenRoughness >= 0.0) && any(surf.SheenColor > 1e-4);

    const float graphSpecular = ((surf.FeatureFlags & KITE_SURFACE_FLAG_HAS_EXPLICIT_SPECULAR) != 0u)
        ? saturate(surf.Specular)
        : KiteUnpackFidelitySpecular(graphReliefMeta, graphFidelityPacked);
    const float graphMicroShadow = ((surf.FeatureFlags & KITE_SURFACE_FLAG_HAS_MICRO_SHADOW) != 0u)
        ? saturate(surf.MicroShadowStrength)
        : KiteUnpackFidelityMicroShadow(graphReliefMeta, graphFidelityPacked);
    const bool isTwoSidedFoliage = ((surf.FeatureFlags & KITE_SURFACE_FLAG_TWO_SIDED_FOLIAGE) != 0u) ||
                                   KiteReliefIsTwoSidedFoliage(graphReliefMeta);
    const bool hasCustomSpecular = (abs(graphSpecular - 0.5) >= 0.01);
    const bool hasCustomMicroShadow = (graphMicroShadow > 1e-4) && (abs(graphMicroShadow - 0.75) >= 0.015);

    uint shadingModelID = KITE_VIS_SHADING_MODEL_STANDARD_PBR;
    uint gbufferFlags = KITE_VIS_GBUFFER_FLAG_HAS_REFLECTION | (negBitangent ? KITE_VIS_GBUFFER_FLAG_ANISO_SIGN_NEG : 0u);
    float4 gb3 = float4(0.0, 0.0, 0.0, 0.0);
    if (hasCoatOrAniso) {
        shadingModelID = KITE_VIS_SHADING_MODEL_CLEARCOAT_ANISO;
        gb3 = float4(
            surf.Clearcoat,
            clamp(surf.ClearcoatRoughness, 0.04, 1.0),
            surf.Anisotropy,
            KiteEncodeAnisoTangentAngle(N, tangent));
    } else if (hasSheen) {
        shadingModelID = KITE_VIS_SHADING_MODEL_SHEEN;
        gb3 = float4(
            surf.SheenColor,
            clamp(surf.SheenRoughness, 0.04, 1.0));
    } else if (isTwoSidedFoliage) {
        shadingModelID = KITE_VIS_SHADING_MODEL_TWO_SIDED_FOLIAGE;
        gb3 = float4(surf.SubsurfaceColor, saturate(graphSpecular));
        if (graphMicroShadow <= 1e-4) {
            gbufferFlags |= KITE_VIS_GBUFFER_FLAG_DISABLE_MICRO_SHADOW;
        }
    } else if (hasCustomSpecular || hasCustomMicroShadow) {
        shadingModelID = KITE_VIS_SHADING_MODEL_EXTENDED_PBR;
        gb3 = float4(saturate(graphSpecular), saturate(graphMicroShadow), 0.0, 0.0);
    } else if (graphMicroShadow <= 1e-4) {
        gbufferFlags |= KITE_VIS_GBUFFER_FLAG_DISABLE_MICRO_SHADOW;
    }

    out_GBuffer0[px] = float4(saturate(albedo), ao);
    out_GBuffer1[px] = float4(KiteOctEncodeNormal(N), clamp(roughness, 0.04, 1.0), metallic);
    out_GBuffer2[px] = float4(clamp(surf.Emission, 0.0, 65000.0), KitePackGBufferShadingMeta(shadingModelID, gbufferFlags));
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
#ifdef KITE_MATERIAL_GRAPH_HAS_WPO
        {
            float3 prevCamPosWPO = (length(u_CameraPosition.xyz) > 0.001) ? u_CameraPosition.xyz : u_ResolveCameraPosAndHDR.xyz;
            float4 prevInstBounds = float4((inst.LocalBoundsMaxAndPad.xyz - inst.LocalBoundsMinAndScale.xyz) * 0.5, max(inst.WorldBoundsSphere.w, 0.001));
            float  prevInstRand = KiteHashInstanceRandom(inst.IdentityAndGeneration.xy);
            KiteWPOInput prevWpoIn0;
            prevWpoIn0.LocalPos = v0.Position;
            prevWpoIn0.WorldPos = prevW0.xyz;
            prevWpoIn0.WorldNormal = KiteComputePrevWorldNormalFromInstance(inst, v0.Normal);
            prevWpoIn0.TexCoord = v0.TexCoord;
            prevWpoIn0.VertexColor = v0.Color;
            prevWpoIn0.UV1 = v0.TexCoord;
            prevWpoIn0.ObjectPos = inst.PrevWorldCol3.xyz;
            prevWpoIn0.ObjectBounds = prevInstBounds;
            prevWpoIn0.InstanceRandom = prevInstRand;
            prevWpoIn0.CameraPos = prevCamPosWPO;
            KiteWPOInput prevWpoIn1;
            prevWpoIn1.LocalPos = v1.Position;
            prevWpoIn1.WorldPos = prevW1.xyz;
            prevWpoIn1.WorldNormal = KiteComputePrevWorldNormalFromInstance(inst, v1.Normal);
            prevWpoIn1.TexCoord = v1.TexCoord;
            prevWpoIn1.VertexColor = v1.Color;
            prevWpoIn1.UV1 = v1.TexCoord;
            prevWpoIn1.ObjectPos = inst.PrevWorldCol3.xyz;
            prevWpoIn1.ObjectBounds = prevInstBounds;
            prevWpoIn1.InstanceRandom = prevInstRand;
            prevWpoIn1.CameraPos = prevCamPosWPO;
            KiteWPOInput prevWpoIn2;
            prevWpoIn2.LocalPos = v2.Position;
            prevWpoIn2.WorldPos = prevW2.xyz;
            prevWpoIn2.WorldNormal = KiteComputePrevWorldNormalFromInstance(inst, v2.Normal);
            prevWpoIn2.TexCoord = v2.TexCoord;
            prevWpoIn2.VertexColor = v2.Color;
            prevWpoIn2.UV1 = v2.TexCoord;
            prevWpoIn2.ObjectPos = inst.PrevWorldCol3.xyz;
            prevWpoIn2.ObjectBounds = prevInstBounds;
            prevWpoIn2.InstanceRandom = prevInstRand;
            prevWpoIn2.CameraPos = prevCamPosWPO;
            prevW0.xyz += KiteEvaluateWPO(prevWpoIn0, u_ResolveTimeParams.y, mat.TextureIndices1AndMeta.x);
            prevW1.xyz += KiteEvaluateWPO(prevWpoIn1, u_ResolveTimeParams.y, mat.TextureIndices1AndMeta.x);
            prevW2.xyz += KiteEvaluateWPO(prevWpoIn2, u_ResolveTimeParams.y, mat.TextureIndices1AndMeta.x);
        }
#endif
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
