#define AXLE_FORWARD_LOCAL_SHADOWS 1
#define AXLE_FORWARD_ENVIRONMENT_IBL 1
#define AXLE_LOCAL_SHADOW_DEPTH_REGISTER t9, space2
#define AXLE_FROXEL_CONSTANTS_REGISTER b7
#define AXLE_REFLECTION_PROBE_CBUFFER_REGISTER b6
#define AXLE_DDGI_CBUFFER_REGISTER b8

#include "GPUInstanceCommon.hlsli"
#include "Occlusion.hlsli"
#include "FroxelFogCommon.hlsli"
#include "ClusteredLightingCommon.hlsli"

// =============================================================================
// space0: Root CBVs (16 DWORDs total) + Static Root Samplers (0 DWORDs)
// =============================================================================
cbuffer VisResolveConstantsBuffer : register(b0, space0) {
    float4x4 u_ResolveViewProjection;
    float4x4 u_ResolvePrevViewProjection;
    float4x4 u_ResolveProjection;
    float4   u_ResolveCameraPosAndHDR;
    float4   u_ResolveViewportParams; // x=width, y=height, z=1/width, w=1/height
    uint4    u_ResolveConfigParams;   // x=drawRecordCount, y=flags, z=frameSeed, w=routeTag
};

cbuffer SceneConstants : register(b1, space0) {
    float4x4 u_ViewProjection;
    float4x4 u_View;
    float4x4 u_Projection;
    float4   u_CameraPosition;
    float4   u_AmbientLight;
    float4   u_SunDirection;
    float4   u_SunColor;
};

struct DirectionalSunLight {
    float4 DirectionAndIlluminance;
    float4 ColorAndAmbient;
    float4 AmbientColor;
    float4 ShadowParams;
};

struct PointLightData {
    float4 PositionAndRadius;
    float4 ColorAndIntensity;
    float4 Params;
    float4 Reserved;
};

struct SpotLightData {
    float4 PositionAndRange;
    float4 DirectionAndIntensity;
    float4 ColorAndInnerAngle;
    float4 AngleParams;
};

struct RectLightData {
    float4 PositionAndWidth;
    float4 DirectionAndHeight;
    float4 UpAndRange;
    float4 ColorAndIntensity;
};

cbuffer MultiLightBuffer : register(b2, space0) {
    DirectionalSunLight u_SunLight;
    uint4               u_LightCounts;
    float4              u_CameraPosExposure;
    float4              u_LightReserved[2];
    PointLightData      u_PointLights[16];
    SpotLightData       u_SpotLights[16];
    RectLightData       u_RectLights[2];
};

cbuffer CascadeReceiver : register(b4, space0) {
    float4x4 u_CascadeMatrices[4];
    float4   u_CascadeSplits;
    float4   u_CascadeAtlas;
    float4   u_CascadeBias;
};

SamplerState           u_Sampler            : register(s0, space0);
SamplerState           u_EnvironmentSampler : register(s1, space0);
SamplerComparisonState u_ShadowSampler      : register(s2, space0);
SamplerState           u_LinearClampSampler : register(s3, space0);

// =============================================================================
// space2: Pass-Local Compute UAV Outputs (u0..u4) & Shared IBL/Shadow SRVs (t5..t9)
// =============================================================================
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_HDRColor               : register(u0, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_ReceiverNormal         : register(u1, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_ReceiverMaterial       : register(u2, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_ReceiverMotionValidity : register(u3, space2);
#if defined(__spirv__)
[[vk::image_format("r32ui")]]
#endif
RWTexture2D<uint>   out_CorrespondenceID       : register(u4, space2);

TextureCube      u_IrradianceMap : register(t5, space2);
TextureCube      u_PrefilterMap  : register(t6, space2);
Texture2D        u_BRDFLUT       : register(t7, space2);
Texture2D<float> u_CascadeDepth  : register(t8, space2);
#include "LocalShadows.hlsli"

// =============================================================================
// space4 & space5: Secondary GI, Probes, LTC, DDGI & Volumetric Froxel Fog
// =============================================================================
TextureCube u_ReflectionProbeCube0 : register(t2, space4);
TextureCube u_ReflectionProbeCube1 : register(t3, space4);
TextureCube u_ReflectionProbeCube2 : register(t4, space4);
TextureCube u_ReflectionProbeCube3 : register(t5, space4);
#include "ReflectionProbeCommon.hlsli"

Texture2D<float4> u_DDGIIrradiance : register(t7, space4);
Texture2D<float4> u_DDGIDistance   : register(t8, space4);
#include "DDGICommon.hlsli"

Texture3D<float4> u_FroxelIntegrated : register(t0, space5);
Texture3D<float4> u_FroxelMedia      : register(t1, space5);

#include "PBRCommon.hlsli"
#include "ProceduralChecker.hlsli"
#define AXLE_FOG_SAMPLER u_LinearClampSampler
#include "SurfaceLightingCommon.hlsli"

// =============================================================================
// space8: Visibility Buffer, Shared Depth, Arena, Instances & Draw Records
// =============================================================================
#define AXLE_VIS_RESOLVE_FLAG_DEPTH_OWNER_CHECK       1u
#define AXLE_VIS_RESOLVE_FLAG_WRITE_RECEIVER_OUTPUTS  2u
#define AXLE_VIS_RESOLVE_FLAG_HAS_PREV_CORRESPONDENCE 4u
#define AXLE_VIS_RESOLVE_FLAG_WRITE_SCRATCH_ALPHA_MASK 8u

#define AXLE_VIS_MAT_FLAG_TWO_SIDED    4u
#define AXLE_VIS_MAT_FLAG_HAS_ALBEDO   8u
#define AXLE_VIS_MAT_FLAG_HAS_NORMAL   16u
#define AXLE_VIS_MAT_FLAG_HAS_ROUGH    32u
#define AXLE_VIS_MAT_FLAG_HAS_METAL    64u
#define AXLE_VIS_MAT_FLAG_HAS_AO       128u
#define AXLE_VIS_MAT_FLAG_HAS_EMISSIVE 256u
#define AXLE_VIS_MAT_FLAG_PACKED_ORM   512u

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

Texture2D<uint2>                  g_VisBuffer          : register(t0, space8);
Texture2D<float>                  g_SceneDepth         : register(t1, space8);
Texture2D<uint>                   g_PrevCorrespondence : register(t2, space8);
ByteAddressBuffer                 g_GeometryArena      : register(t3, space8);
StructuredBuffer<GPUInstanceData> g_Instances          : register(t4, space8);
StructuredBuffer<VisDrawRecord>   g_VisDrawRecords     : register(t5, space8);

// =============================================================================
// space9: Generation-Safe Typed Bindless Resource & Material Heap Tables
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

#ifndef AXLE_BINDLESS_CUBE_CAPACITY
#define AXLE_BINDLESS_CUBE_CAPACITY 64
#endif

StructuredBuffer<GPUBindlessMaterialRecord> g_BindlessMaterials      : register(t0, space9);
TextureCube                                 g_BindlessTexturesCube[AXLE_BINDLESS_CUBE_CAPACITY] : register(t16, space9);
Texture2D                                   g_BindlessTextures2D[]   : register(t2048, space9);
SamplerState                                g_BindlessSamplers[]     : register(s2600, space9);

struct ArenaVertex {
    float3 Position;
    float3 Normal;
    float4 Tangent;
    float2 TexCoord;
    float4 Color;
};

ArenaVertex LoadArenaVertex(int vertexIndex) {
    uint byteAddr = uint(max(vertexIndex, 0)) * 64u;
    float4 w0 = asfloat(g_GeometryArena.Load4(byteAddr + 0u));
    float4 w1 = asfloat(g_GeometryArena.Load4(byteAddr + 16u));
    float4 w2 = asfloat(g_GeometryArena.Load4(byteAddr + 32u));
    float4 w3 = asfloat(g_GeometryArena.Load4(byteAddr + 48u));
    ArenaVertex v;
    v.Position = w0.xyz;
    v.Normal   = float3(w0.w, w1.x, w1.y);
    v.Tangent  = float4(w1.z, w1.w, w2.x, w2.y);
    v.TexCoord = w2.zw;
    v.Color    = w3;
    return v;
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

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    uint width = uint(u_ResolveViewportParams.x);
    uint height = uint(u_ResolveViewportParams.y);
    if (dtid.x >= width || dtid.y >= height) {
        return;
    }

    int2 px = int2(dtid.xy);
    bool writeReceivers = (u_ResolveConfigParams.y & AXLE_VIS_RESOLVE_FLAG_WRITE_RECEIVER_OUTPUTS) != 0u;
    bool writeScratchMask = (u_ResolveConfigParams.y & AXLE_VIS_RESOLVE_FLAG_WRITE_SCRATCH_ALPHA_MASK) != 0u;
    uint2 visID = g_VisBuffer.Load(int3(px, 0));
    if (visID.x == 0u) {
        if (writeScratchMask) {
            out_HDRColor[px] = float4(0.0, 0.0, 0.0, 0.0);
        } else if ((u_ResolveConfigParams.y & AXLE_VIS_RESOLVE_FLAG_DEPTH_OWNER_CHECK) == 0u) {
            out_HDRColor[px] = float4(0.0, 0.0, 0.0, 1.0);
        }
        if (writeReceivers) {
            out_ReceiverNormal[px] = float4(0.0, 0.0, 0.0, 0.0);
            out_ReceiverMaterial[px] = float4(0.0, 0.0, 0.0, 0.0);
            out_ReceiverMotionValidity[px] = float4(0.0, 0.0, 0.0, 0.0);
            out_CorrespondenceID[px] = 0u;
        }
        return;
    }

    uint drawIdx = visID.x - 1u;
    uint primID = visID.y;
    if (drawIdx >= u_ResolveConfigParams.x) {
        return;
    }

    VisDrawRecord rec = g_VisDrawRecords[drawIdx];
    GPUInstanceData inst = g_Instances[rec.InstanceIndex];

    uint iByte0 = (rec.BaseIndex + primID * 3u) * 4u;
    uint3 triIdx = g_GeometryArena.Load3(iByte0);
    ArenaVertex v0 = LoadArenaVertex(rec.BaseVertex + int(triIdx.x));
    ArenaVertex v1 = LoadArenaVertex(rec.BaseVertex + int(triIdx.y));
    ArenaVertex v2 = LoadArenaVertex(rec.BaseVertex + int(triIdx.z));

    float4 wPos0 = AxleInstanceTransformPoint(inst, v0.Position);
    float4 wPos1 = AxleInstanceTransformPoint(inst, v1.Position);
    float4 wPos2 = AxleInstanceTransformPoint(inst, v2.Position);

    float4 c0 = mul(u_ResolveViewProjection, wPos0);
    float4 c1 = mul(u_ResolveViewProjection, wPos1);
    float4 c2 = mul(u_ResolveViewProjection, wPos2);

    float2 pixelCenter = float2(dtid.xy) + 0.5;
    float3 lambda, dLambdaDX, dLambdaDY;
    float visDepthZO;
    if (!ComputeHomogeneousBarycentrics(c0, c1, c2, pixelCenter, float2(width, height),
                                        lambda, dLambdaDX, dLambdaDY, visDepthZO)) {
        if (writeScratchMask) {
            out_HDRColor[px] = float4(0.0, 0.0, 0.0, 0.0);
        }
        return;
    }

    // Shared Depth Ownership Arbitration (`C23-08.2`):
    // Preserve pixels overwritten closer by Forward/Skeletal(space6)/Cutout passes.
    if ((u_ResolveConfigParams.y & AXLE_VIS_RESOLVE_FLAG_DEPTH_OWNER_CHECK) != 0u) {
        float sceneDepth = g_SceneDepth.Load(int3(px, 0));
        if (visDepthZO > sceneDepth + 5e-4) {
            if (writeScratchMask) {
                out_HDRColor[px] = float4(0.0, 0.0, 0.0, 0.0);
            }
            if (writeReceivers) {
                out_CorrespondenceID[px] = 0u;
                out_ReceiverNormal[px] = float4(0.0, 0.0, 0.0, 0.0);
                out_ReceiverMaterial[px] = float4(0.0, 0.0, 0.0, 0.0);
                out_ReceiverMotionValidity[px] = float4(0.0, 0.0, 0.0, 0.0);
            }
            return;
        }
    }

    float3 worldPos = lambda.x * wPos0.xyz + lambda.y * wPos1.xyz + lambda.z * wPos2.xyz;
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
    nrmWS = AxleSafeNormal(nrmWS, float3(0.0, 1.0, 0.0));
    float3 tanWS3 = aCol * localTan.x + bCol * localTan.y + cCol * localTan.z;
    float4 tangentWS = float4(tanWS3, tanSign * handedness);

    GPUBindlessMaterialRecord mat = g_BindlessMaterials[rec.MaterialIndex];
    uint packedMeta = mat.TextureIndices1AndMeta.z;
    uint samplerIdx = min(packedMeta & 0xFFu, 15u);
    uint shadingMode = (packedMeta >> 8u) & 0xFFu;
    uint texFlags = ((packedMeta >> 16u) & 0xFFFFu) | rec.MaterialFlags;

    float2 uv = rawUV * mat.UVAndCoat.xy + mat.UVAndCoat.zw;
    float2 uvDX = dUVdx * mat.UVAndCoat.xy;
    float2 uvDY = dUVdy * mat.UVAndCoat.xy;

    float4 albedo = mat.BaseColor;
    float roughness = clamp(mat.PBRParams.x, 0.04, 1.0);
    float metallic  = clamp(mat.PBRParams.y, 0.0, 1.0);
    float ao = 1.0;
    float3 emissive = float3(0.0, 0.0, 0.0);

    if (shadingMode == 0u) {
        float tileScale = max(0.01, mat.UVAndCoat.x);
        float3 dWPosDX = dLambdaDX.x * wPos0.xyz + dLambdaDX.y * wPos1.xyz + dLambdaDX.z * wPos2.xyz;
        float3 dWPosDY = dLambdaDY.x * wPos0.xyz + dLambdaDY.y * wPos1.xyz + dLambdaDY.z * wPos2.xyz;
        float2 coord = worldPos.xz * tileScale;
        float2 widthXZ = (abs(dWPosDX.xz) + abs(dWPosDY.xz)) * tileScale;
        float pattern = mat.BaseColor.a == mat.SecondaryColor.a
            ? (0.5 - 0.5 * CheckerStripeAverage(coord.x, widthXZ.x) * CheckerStripeAverage(coord.y, widthXZ.y))
            : glsl_mod(dot(floor(coord), float2(1.0, 1.0)), 2.0);
        albedo = lerp(mat.BaseColor, mat.SecondaryColor, pattern);
    } else if (shadingMode == 1u) {
        float tileScale = max(0.01, mat.UVAndCoat.x);
        float3 dLPosDX = dLambdaDX.x * v0.Position + dLambdaDX.y * v1.Position + dLambdaDX.z * v2.Position;
        float3 dLPosDY = dLambdaDY.x * v0.Position + dLambdaDY.y * v1.Position + dLambdaDY.z * v2.Position;
        float3 coord = (localPos + 0.5) * tileScale + 0.0001;
        float3 widthXYZ = (abs(dLPosDX) + abs(dLPosDY)) * tileScale;
        float pattern = mat.BaseColor.a == mat.SecondaryColor.a
            ? (0.5 - 0.5 * CheckerStripeAverage(coord.x, widthXYZ.x) *
                             CheckerStripeAverage(coord.y, widthXYZ.y) *
                             CheckerStripeAverage(coord.z, widthXYZ.z))
            : glsl_mod(dot(floor(coord), float3(1.0, 1.0, 1.0)), 2.0);
        albedo = lerp(mat.BaseColor, mat.SecondaryColor, pattern);
    } else if (shadingMode == 2u) {
        float tileScale = max(0.01, mat.UVAndCoat.x);
        float3 nLocal = normalize(localPos);
        float uSph = atan2(nLocal.z, nLocal.x) / (2.0 * PI) + 0.5;
        float vSph = asin(clamp(nLocal.y, -1.0, 1.0)) / PI + 0.5;
        float2 coord = floor(float2(uSph * tileScale, vSph * (tileScale * 0.5)));
        float pattern = glsl_mod(coord.x + coord.y, 2.0);
        albedo = lerp(mat.BaseColor, mat.SecondaryColor, pattern);
    } else if (shadingMode == 3u) {
        albedo = mat.BaseColor;
        if (mat.SecondaryColor.w > 0.0) {
            emissive = mat.SecondaryColor.rgb * mat.SecondaryColor.w;
        }
    } else if (shadingMode == 4u) {
        albedo = mat.BaseColor * vertCol;
    } else if (shadingMode == 5u) {
        if ((texFlags & AXLE_VIS_MAT_FLAG_HAS_ALBEDO) != 0u) {
            albedo = g_BindlessTextures2D[NonUniformResourceIndex(mat.TextureIndices0.x)].SampleGrad(
                g_BindlessSamplers[NonUniformResourceIndex(samplerIdx)], uv, uvDX, uvDY) * mat.BaseColor;
        }
        if ((texFlags & AXLE_VIS_MAT_FLAG_HAS_ROUGH) != 0u) {
            roughness *= g_BindlessTextures2D[NonUniformResourceIndex(mat.TextureIndices0.z)].SampleGrad(
                g_BindlessSamplers[NonUniformResourceIndex(samplerIdx)], uv, uvDX, uvDY).r;
        }
        roughness = clamp(roughness, 0.04, 1.0);
        if ((texFlags & AXLE_VIS_MAT_FLAG_HAS_METAL) != 0u) {
            metallic *= g_BindlessTextures2D[NonUniformResourceIndex(mat.TextureIndices0.w)].SampleGrad(
                g_BindlessSamplers[NonUniformResourceIndex(samplerIdx)], uv, uvDX, uvDY).r;
        }
        metallic = clamp(metallic, 0.0, 1.0);
        if ((texFlags & AXLE_VIS_MAT_FLAG_HAS_AO) != 0u) {
            ao = g_BindlessTextures2D[NonUniformResourceIndex(mat.TextureIndices1AndMeta.x)].SampleGrad(
                g_BindlessSamplers[NonUniformResourceIndex(samplerIdx)], uv, uvDX, uvDY).r;
        }
        if ((texFlags & AXLE_VIS_MAT_FLAG_HAS_EMISSIVE) != 0u) {
            float3 emSample = g_BindlessTextures2D[NonUniformResourceIndex(mat.TextureIndices1AndMeta.y)].SampleGrad(
                g_BindlessSamplers[NonUniformResourceIndex(samplerIdx)], uv, uvDX, uvDY).rgb;
            emissive = emSample * mat.SecondaryColor.rgb * max(0.0, mat.SecondaryColor.w);
        } else if (mat.SecondaryColor.w > 0.0) {
            emissive = mat.SecondaryColor.rgb * mat.SecondaryColor.w;
        }
    } else {
        // Mode 6: Packed ORM (R=AO, G=Roughness, B=Metallic)
        if ((texFlags & AXLE_VIS_MAT_FLAG_HAS_ALBEDO) != 0u) {
            albedo = g_BindlessTextures2D[NonUniformResourceIndex(mat.TextureIndices0.x)].SampleGrad(
                g_BindlessSamplers[NonUniformResourceIndex(samplerIdx)], uv, uvDX, uvDY) * mat.BaseColor;
        }
        if ((texFlags & (AXLE_VIS_MAT_FLAG_HAS_ROUGH | AXLE_VIS_MAT_FLAG_PACKED_ORM)) != 0u) {
            float3 orm = g_BindlessTextures2D[NonUniformResourceIndex(mat.TextureIndices0.z)].SampleGrad(
                g_BindlessSamplers[NonUniformResourceIndex(samplerIdx)], uv, uvDX, uvDY).rgb;
            ao = orm.r;
            roughness = clamp(orm.g * roughness, 0.04, 1.0);
            metallic = clamp(orm.b * metallic, 0.0, 1.0);
        }
        if ((texFlags & AXLE_VIS_MAT_FLAG_HAS_EMISSIVE) != 0u) {
            float3 emSample = g_BindlessTextures2D[NonUniformResourceIndex(mat.TextureIndices1AndMeta.y)].SampleGrad(
                g_BindlessSamplers[NonUniformResourceIndex(samplerIdx)], uv, uvDX, uvDY).rgb;
            emissive = emSample * mat.SecondaryColor.rgb * max(0.0, mat.SecondaryColor.w);
        } else if (mat.SecondaryColor.w > 0.0) {
            emissive = mat.SecondaryColor.rgb * mat.SecondaryColor.w;
        }
    }

    ao = lerp(1.0, ao, saturate(mat.PBRParams.z));

    float3 N = nrmWS;
    if ((texFlags & AXLE_VIS_MAT_FLAG_HAS_NORMAL) != 0u && abs(tangentWS.w) > 0.1) {
        float3 T = tangentWS.xyz - N * dot(N, tangentWS.xyz);
        float3 fallbackTangent = abs(N.z) < 0.99 ? cross(float3(0.0, 0.0, 1.0), N) : cross(float3(0.0, 1.0, 0.0), N);
        T = dot(T, T) > 1e-12 ? normalize(T) : normalize(fallbackTangent);
        float3 B = cross(N, T) * (tangentWS.w < 0.0 ? -1.0 : 1.0);
        float2 nmRG = g_BindlessTextures2D[NonUniformResourceIndex(mat.TextureIndices0.y)].SampleGrad(
            g_BindlessSamplers[NonUniformResourceIndex(samplerIdx)], uv, uvDX, uvDY).rg;
        float3 baseNormal = DecodeVisMaterialNormal(nmRG, mat.PBRParams.w);
        N = normalize(mul(baseNormal, float3x3(T, B, N)));
    }

    float3 camPos = (length(u_CameraPosition.xyz) > 0.001) ? u_CameraPosition.xyz : u_ResolveCameraPosAndHDR.xyz;
    float3 V = normalize(camPos - worldPos);
    if (dot(N, V) < 0.0) {
        N = -N;
    }

    float3 tangent = tangentWS.xyz - N * dot(N, tangentWS.xyz);
    if (dot(tangent, tangent) < 1e-8) {
        tangent = cross(abs(N.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0), N);
    }
    tangent = normalize(tangent);
    float3 bitangent = normalize(cross(N, tangent)) * (tangentWS.w < 0.0 ? -1.0 : 1.0);
    AxleRotateAnisotropicBasis(tangent, bitangent, 0.0);

    MaterialSurface surface = (MaterialSurface)0;
    surface.BaseColor = albedo.rgb;
    surface.Metallic = metallic;
    surface.Roughness = roughness;
    surface.Normal = N;
    surface.Emission = emissive;
    surface.AO = ao;
    surface.Clearcoat = mat.ExtraMaterial.x;
    surface.ClearcoatRoughness = mat.ExtraMaterial.y;
    surface.Anisotropy = mat.ExtraMaterial.z;
    surface.SheenColor = mat.SheenAndSSS.rgb;
    surface.SheenRoughness = mat.ExtraMaterial.w;
    surface.SubsurfaceColor = mat.SheenAndSSS.rgb;
    surface.SubsurfaceRadius = mat.SheenAndSSS.w;

    float viewDepth = -mul(u_View, float4(worldPos, 1.0)).z;
    AxleSurfaceLightingInput lightInput;
    lightInput.WorldPos = worldPos;
    lightInput.PositionCS = float4(pixelCenter, visDepthZO, 1.0);
    lightInput.Normal = N;
    lightInput.ViewDir = V;
    lightInput.Tangent = tangent;
    lightInput.Bitangent = bitangent;
    lightInput.SpecularToggle = 1.0;
    lightInput.EnvToggle = 1.0;
    lightInput.ShadowDepth = viewDepth;
    lightInput.FogViewDepth = viewDepth;
    lightInput.Alpha = albedo.a;
    lightInput.SubsurfaceObjectKey = 0.0;
    lightInput.IsOpaqueSurface = true;
    lightInput.IsTransparent = false;
    lightInput.IsAdditive = false;
    lightInput.ApplyForwardFog = false;
    lightInput.HasRefractionBackdrop = false;
    lightInput.LegacyLuxThreshold = false;

    ForwardSurfaceEval eval = AxleEvaluateSurfaceLighting(surface, lightInput);
    out_HDRColor[px] = writeScratchMask ? float4(eval.Color.rgb, 1.0) : eval.Color;

    if (writeReceivers) {
        out_ReceiverNormal[px] = float4(N, 1.0);
        out_ReceiverMaterial[px] = float4(roughness, metallic, ao, eval.ReflectionEnabled);

        uint corrID = ComputeVisCorrespondenceID(inst.IdentityAndGeneration.x, rec.GeometryGeneration, u_ResolveConfigParams.w);
        out_CorrespondenceID[px] = corrID;

        float4 prevW0 = AxleInstanceTransformPrevPoint(inst, v0.Position);
        float4 prevW1 = AxleInstanceTransformPrevPoint(inst, v1.Position);
        float4 prevW2 = AxleInstanceTransformPrevPoint(inst, v2.Position);
        float3 prevWorldPos = lambda.x * prevW0.xyz + lambda.y * prevW1.xyz + lambda.z * prevW2.xyz;
        float4 currClip = mul(u_ResolveViewProjection, float4(worldPos, 1.0));
        float4 prevClip = mul(u_ResolvePrevViewProjection, float4(prevWorldPos, 1.0));
        float2 currUV = float2((currClip.x / max(currClip.w, 1e-6)) * 0.5 + 0.5,
                               0.5 - (currClip.y / max(currClip.w, 1e-6)) * 0.5);
        float2 prevUV = float2((prevClip.x / max(prevClip.w, 1e-6)) * 0.5 + 0.5,
                               0.5 - (prevClip.y / max(prevClip.w, 1e-6)) * 0.5);
        float2 motion = prevUV - currUV;
        float validity = 1.0;
        if ((u_ResolveConfigParams.y & AXLE_VIS_RESOLVE_FLAG_HAS_PREV_CORRESPONDENCE) != 0u) {
            int2 prevPx = clamp(int2(floor(prevUV * float2(width, height))), int2(0, 0), int2(int(width) - 1, int(height) - 1));
            uint prevCorr = g_PrevCorrespondence.Load(int3(prevPx, 0));
            validity = (prevCorr == corrID) ? 1.0 : 0.0;
        }
        out_ReceiverMotionValidity[px] = float4(motion, validity, eval.Roughness);
    }
}
