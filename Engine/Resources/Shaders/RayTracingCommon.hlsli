#ifndef KITE_RAY_TRACING_COMMON_HLSLI
#define KITE_RAY_TRACING_COMMON_HLSLI

// =============================================================================
// KiteEngine — Hardware Ray Tracing 2.0 Shared RayQuery HLSL Library (M47)
// Compiles cleanly under SM 6.6 DXIL (D3D12) and Vulkan 1.3 SPIR-V (RayQuery).
// Mirrors CPU byte-locked contracts in:
//   - Engine/Renderer/include/Kite/RayTracingData.hpp
//   - Engine/Renderer/include/Kite/VisibilityBufferData.hpp
//   - Engine/Renderer/include/Kite/GeometryVisibilityPolicy.hpp
//   - Engine/RHI/include/Kite/RHI/RHIBindless.hpp
// =============================================================================

#include "AtmosphereCommon.hlsli"
#include "SurfaceParallaxCommon.hlsli"

#ifndef KITE_RT_PI
#define KITE_RT_PI 3.14159265358979323846
#endif

// InstanceFlags bits (match Kite::kRTInstanceFlag*)
#define KITE_RT_INSTANCE_FLAG_CUTOUT             (1u << 0u)
#define KITE_RT_INSTANCE_FLAG_TWO_SIDED          (1u << 1u)
#define KITE_RT_INSTANCE_FLAG_DYNAMIC_SKINNED    (1u << 2u)
#define KITE_RT_INSTANCE_FLAG_ALLOW_CAMERA_DECAL (1u << 3u)
#define KITE_RT_INSTANCE_FLAG_USED_RTPR_PROXY    (1u << 4u)
#define KITE_RT_INSTANCE_FLAG_FOLIAGE            (1u << 5u)

// Hardware TLAS instance inclusion mask bits (match Kite::kRTMask*)
#define KITE_RT_MASK_SHADOW                      (1u << 0u)
#define KITE_RT_MASK_REFLECTION                  (1u << 1u)
#define KITE_RT_MASK_GI                          (1u << 2u)
#define KITE_RT_MASK_DEBUG                       (1u << 3u)

// Material flags packed into GPUBindlessMaterialRecord.TextureIndices1AndMeta.z >> 16
#define KITE_RT_MAT_FLAG_BUILT_IN_OPAQUE         (1u << 0u)
#define KITE_RT_MAT_FLAG_MATERIAL_GRAPH          (1u << 1u)
#define KITE_RT_MAT_FLAG_TWO_SIDED               (1u << 2u)
#define KITE_RT_MAT_FLAG_HAS_ALBEDO              (1u << 3u)
#define KITE_RT_MAT_FLAG_HAS_NORMAL              (1u << 4u)
#define KITE_RT_MAT_FLAG_HAS_ROUGH               (1u << 5u)
#define KITE_RT_MAT_FLAG_HAS_METAL               (1u << 6u)
#define KITE_RT_MAT_FLAG_HAS_AO                  (1u << 7u)
#define KITE_RT_MAT_FLAG_HAS_EMISSIVE            (1u << 8u)
#define KITE_RT_MAT_FLAG_PACKED_ORM              (1u << 9u)
#define KITE_RT_MAT_FLAG_CUTOUT                  (1u << 10u)

// Byte-locked 32-byte match for Kite::GPURayTracingInstanceMeta
struct KiteRTInstanceMeta {
    uint  MaterialIndex;
    uint  InstanceFlags;
    float AlphaCutoff;
    uint  EntityID;

    uint  TriVertexOffset;
    uint  TriIndexOffset;
    uint  VertexCount;
    uint  TriangleCount;
};

// Byte-locked 16-byte match for Kite::GPURayTracingVertexAttr
struct KiteRTVertexAttr {
    float2 TexCoord;
    uint   PackedNormalOct;
    uint   PackedColor;
};

struct KiteRTHitSurface {
    bool   Hit;
    float  HitT;
    uint   InstanceIndex;
    uint   PrimitiveIndex;
    uint   MaterialIndex;
    uint   EntityID;
    uint   InstanceFlags;
    float3 WorldPos;
    float3 WorldNormal;
    float3 GeometricNormal;
    float2 TexCoord;
    float4 Albedo;
    float  Roughness;
    float  Metallic;
    float  AO;
    float3 Emissive;
    bool   UsedRTPRProxy;
    bool   UsedCameraDecal;
};

KiteRTHitSurface KiteMakeEmptyRTHitSurface() {
    KiteRTHitSurface s;
    s.Hit = false;
    s.HitT = 0.0;
    s.InstanceIndex = 0u;
    s.PrimitiveIndex = 0u;
    s.MaterialIndex = 0u;
    s.EntityID = 0u;
    s.InstanceFlags = 0u;
    s.WorldPos = float3(0.0, 0.0, 0.0);
    s.WorldNormal = float3(0.0, 1.0, 0.0);
    s.GeometricNormal = float3(0.0, 1.0, 0.0);
    s.TexCoord = float2(0.0, 0.0);
    s.Albedo = float4(0.0, 0.0, 0.0, 1.0);
    s.Roughness = 0.5;
    s.Metallic = 0.0;
    s.AO = 1.0;
    s.Emissive = float3(0.0, 0.0, 0.0);
    s.UsedRTPRProxy = false;
    s.UsedCameraDecal = false;
    return s;
}

float3 KiteRTUnpackOctNormal(uint packedOct) {
    int qx = int(packedOct << 16u) >> 16;
    int qy = int(packedOct) >> 16;
    float ox = clamp(float(qx) / 32767.0, -1.0, 1.0);
    float oy = clamp(float(qy) / 32767.0, -1.0, 1.0);
    float3 n = float3(ox, oy, 1.0 - abs(ox) - abs(oy));
    if (n.z < 0.0) {
        float t = -n.z;
        n.x += (n.x >= 0.0) ? -t : t;
        n.y += (n.y >= 0.0) ? -t : t;
    }
    float lenSq = dot(n, n);
    return (lenSq > 1e-12) ? (n * rsqrt(lenSq)) : float3(0.0, 1.0, 0.0);
}

float4 KiteRTUnpackRGBA8(uint packedRGBA) {
    return float4(
        float((packedRGBA >> 0u) & 0xFFu) / 255.0,
        float((packedRGBA >> 8u) & 0xFFu) / 255.0,
        float((packedRGBA >> 16u) & 0xFFu) / 255.0,
        float((packedRGBA >> 24u) & 0xFFu) / 255.0);
}

float3 KiteRTSafeNormalize(float3 v, float3 fallbackDir) {
    float lenSq = dot(v, v);
    return (lenSq > 1e-12) ? (v * rsqrt(lenSq)) : fallbackDir;
}

float3 KiteRTTransformDirection(float3x4 objToWorld, float3 localDir) {
    float3 d = float3(
        dot(objToWorld[0].xyz, localDir),
        dot(objToWorld[1].xyz, localDir),
        dot(objToWorld[2].xyz, localDir));
    return KiteRTSafeNormalize(d, float3(0.0, 1.0, 0.0));
}

float3 KiteRTNormalOffsetRayOrigin(float3 pos, float3 normal, float bias) {
    return pos + KiteRTSafeNormalize(normal, float3(0.0, 1.0, 0.0)) * max(bias, 1e-4);
}

bool KiteRTHasGeoAttrs(KiteRTInstanceMeta meta, uint primIndex) {
    if (meta.TriangleCount == 0u || primIndex >= meta.TriangleCount) {
        return false;
    }
    bool isSkinned = (meta.InstanceFlags & KITE_RT_INSTANCE_FLAG_DYNAMIC_SKINNED) != 0u;
    if (isSkinned && meta.TriVertexOffset == 0u && meta.TriIndexOffset == 0u) {
        return false;
    }
    return meta.VertexCount > 0u;
}

void KiteRTInterpolateVertexAttributes(
    StructuredBuffer<KiteRTVertexAttr> geoVertices,
    StructuredBuffer<uint> geoIndices,
    KiteRTInstanceMeta meta,
    uint primIndex,
    float2 barycentrics,
    out float2 outUV,
    out float3 outLocalNormal,
    out float4 outColor) {
    outUV = barycentrics;
    outLocalNormal = float3(0.0, 1.0, 0.0);
    outColor = float4(1.0, 1.0, 1.0, 1.0);

    if (!KiteRTHasGeoAttrs(meta, primIndex)) {
        return;
    }

    uint baseIdx = meta.TriIndexOffset + primIndex * 3u;
    uint maxV = meta.VertexCount - 1u;
    uint i0 = meta.TriVertexOffset + min(geoIndices[baseIdx + 0u], maxV);
    uint i1 = meta.TriVertexOffset + min(geoIndices[baseIdx + 1u], maxV);
    uint i2 = meta.TriVertexOffset + min(geoIndices[baseIdx + 2u], maxV);

    KiteRTVertexAttr a0 = geoVertices[i0];
    KiteRTVertexAttr a1 = geoVertices[i1];
    KiteRTVertexAttr a2 = geoVertices[i2];

    float w0 = saturate(1.0 - barycentrics.x - barycentrics.y);
    float w1 = barycentrics.x;
    float w2 = barycentrics.y;

    outUV = a0.TexCoord * w0 + a1.TexCoord * w1 + a2.TexCoord * w2;
    float3 n0 = KiteRTUnpackOctNormal(a0.PackedNormalOct);
    float3 n1 = KiteRTUnpackOctNormal(a1.PackedNormalOct);
    float3 n2 = KiteRTUnpackOctNormal(a2.PackedNormalOct);
    outLocalNormal = KiteRTSafeNormalize(n0 * w0 + n1 * w1 + n2 * w2, float3(0.0, 1.0, 0.0));
    outColor = KiteRTUnpackRGBA8(a0.PackedColor) * w0 +
               KiteRTUnpackRGBA8(a1.PackedColor) * w1 +
               KiteRTUnpackRGBA8(a2.PackedColor) * w2;
}

// =============================================================================
// M46 SkyAtmosphere Miss Radiance Sampling (SkyViewLUT + TransmittanceLUT)
// =============================================================================
float3 KiteSampleSkyMissRadiance(
    Texture2D<float4> skyViewLUT,
    Texture2D<float4> transmittanceLUT,
    SamplerState linearClampSampler,
    float3 rayDir,
    float3 sunDir,
    float3 sunColor,
    float camAltKm,
    float groundRadiusKm,
    float topRadiusKm,
    float dayFactor,
    float skyIntensity,
    float sunAngularRadius) {
    float3 dir = KiteRTSafeNormalize(rayDir, float3(0.0, 1.0, 0.0));
    float3 sDir = KiteRTSafeNormalize(sunDir, float3(0.0, 1.0, 0.0));
    float groundR = max(groundRadiusKm, 100.0);
    float topR = max(topRadiusKm, groundR + 5.0);
    float r = groundR + max(camAltKm, 0.0);

    uint skyW = 192u;
    uint skyH = 108u;
    skyViewLUT.GetDimensions(skyW, skyH);
    float lat = 0.0;
    float horizonLat = 0.0;
    float2 skyUV = AtmoSkyViewDirToUVDims(dir, r, groundR, float2(max(skyW, 2u), max(skyH, 2u)), lat, horizonLat);
    float3 skyRadiance = max(skyViewLUT.SampleLevel(linearClampSampler, skyUV, 0.0).rgb, 0.0);

    float cosTheta = dot(dir, sDir);
    if (cosTheta > 0.0 && dot(sunColor, sunColor) > 0.0 && lat >= horizonLat - 0.05) {
        float2 transUV = AtmoTransmittanceTexelUV(r, sDir.y, groundR, topR);
        float3 sunT = max(transmittanceLUT.SampleLevel(linearClampSampler, transUV, 0.0).rgb, 0.0);
        float sunRadius = clamp(sunAngularRadius > 0.0 ? sunAngularRadius : 0.00465, 0.001, 0.25);
        float sunAngle = acos(clamp(cosTheta, -1.0, 1.0));
        float disk = 1.0 - smoothstep(sunRadius * 0.85, sunRadius * 1.15, sunAngle);
        float horizonMask = smoothstep(horizonLat - sunRadius, horizonLat + sunRadius * 0.25, lat);
        skyRadiance += sunColor * sunT * disk * horizonMask * max(dayFactor, 0.0) * 6.0;
    }

    return clamp(skyRadiance * max(skyIntensity, 0.0), 0.0, 65000.0);
}

#ifndef KITE_RT_NO_SPACE9
#ifndef KITE_BINDLESS_SPACE9_DECLARED
#define KITE_BINDLESS_SPACE9_DECLARED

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

#endif // KITE_BINDLESS_SPACE9_DECLARED

#include "MaterialCollectionBindless.hlsli"

float4 KiteRTSampleBindless2DMip(uint texIdx, uint samplerIdx, float2 uv, float mipLevel) {
    uint safeSampler = min(samplerIdx, 15u);
    return g_BindlessTextures2D[NonUniformResourceIndex(texIdx)].SampleLevel(
        g_BindlessSamplers[NonUniformResourceIndex(safeSampler)], uv, mipLevel);
}

bool KiteEvaluateCutoutAlphaCandidate(
    StructuredBuffer<KiteRTInstanceMeta> instanceMeta,
    StructuredBuffer<KiteRTVertexAttr> geoVertices,
    StructuredBuffer<uint> geoIndices,
    uint instanceID,
    uint primIndex,
    float2 barycentrics,
    float mipLevel) {
    KiteRTInstanceMeta meta = instanceMeta[instanceID];
    if ((meta.InstanceFlags & KITE_RT_INSTANCE_FLAG_CUTOUT) == 0u) {
        return true;
    }

    float2 rawUV = barycentrics;
    float3 localNormal = float3(0.0, 1.0, 0.0);
    float4 vertColor = float4(1.0, 1.0, 1.0, 1.0);
    KiteRTInterpolateVertexAttributes(geoVertices, geoIndices, meta, primIndex, barycentrics, rawUV, localNormal, vertColor);

    GPUBindlessMaterialRecord mat = g_BindlessMaterials[NonUniformResourceIndex(meta.MaterialIndex)];
    uint packedMeta = mat.TextureIndices1AndMeta.z;
    uint samplerIdx = min(packedMeta & 0xFFu, 15u);
    uint texFlags = (packedMeta >> 16u) & 0xFFFFu;
    float2 uv = rawUV * mat.UVAndCoat.xy + mat.UVAndCoat.zw;

    float alpha = mat.BaseColor.a * vertColor.a;
    if ((texFlags & KITE_RT_MAT_FLAG_HAS_ALBEDO) != 0u) {
        alpha = KiteRTSampleBindless2DMip(mat.TextureIndices0.x, samplerIdx, uv, mipLevel).a * mat.BaseColor.a * vertColor.a;
    }
    return alpha >= meta.AlphaCutoff;
}

KiteRTHitSurface KiteEvaluateRTHitSurface(
    StructuredBuffer<KiteRTInstanceMeta> instanceMeta,
    StructuredBuffer<KiteRTVertexAttr> geoVertices,
    StructuredBuffer<uint> geoIndices,
    uint instanceID,
    uint primIndex,
    float2 barycentrics,
    float3 rayOrigin,
    float3 rayDir,
    float hitT,
    float3x4 objToWorld,
    bool frontFace,
    float mipLevel,
    bool allowCameraDBuffer) {
    KiteRTHitSurface s = KiteMakeEmptyRTHitSurface();
    s.Hit = true;
    s.HitT = hitT;
    s.InstanceIndex = instanceID;
    s.PrimitiveIndex = primIndex;
    s.WorldPos = rayOrigin + rayDir * hitT;

    KiteRTInstanceMeta meta = instanceMeta[instanceID];
    s.MaterialIndex = meta.MaterialIndex;
    s.EntityID = meta.EntityID;
    s.InstanceFlags = meta.InstanceFlags;
    s.UsedRTPRProxy = (meta.InstanceFlags & KITE_RT_INSTANCE_FLAG_USED_RTPR_PROXY) != 0u;
    // Enforce DecalRayTracingHitPolicy: secondary RT hits evaluate hit geometry's own material directly.
    s.UsedCameraDecal = allowCameraDBuffer && ((meta.InstanceFlags & KITE_RT_INSTANCE_FLAG_ALLOW_CAMERA_DECAL) != 0u);

    float2 rawUV = barycentrics;
    float3 localNormal = float3(0.0, 1.0, 0.0);
    float4 vertColor = float4(1.0, 1.0, 1.0, 1.0);
    KiteRTInterpolateVertexAttributes(geoVertices, geoIndices, meta, primIndex, barycentrics, rawUV, localNormal, vertColor);
    s.TexCoord = rawUV;

    float3 worldN = KiteRTTransformDirection(objToWorld, localNormal);
    if (!frontFace && ((meta.InstanceFlags & KITE_RT_INSTANCE_FLAG_TWO_SIDED) != 0u)) {
        worldN = -worldN;
    }
    if (dot(worldN, -rayDir) < 0.0 && ((meta.InstanceFlags & KITE_RT_INSTANCE_FLAG_DYNAMIC_SKINNED) != 0u)) {
        worldN = -worldN;
    }
    s.GeometricNormal = worldN;
    s.WorldNormal = worldN;

    GPUBindlessMaterialRecord mat = g_BindlessMaterials[NonUniformResourceIndex(meta.MaterialIndex)];
    uint packedMeta = mat.TextureIndices1AndMeta.z;
    uint samplerIdx = min(packedMeta & 0xFFu, 15u);
    uint shadingMode = (packedMeta >> 8u) & 0xFFu;
    uint texFlags = (packedMeta >> 16u) & 0xFFFFu;
    float2 uv = rawUV * mat.UVAndCoat.xy + mat.UVAndCoat.zw;

    float4 albedo = mat.BaseColor;
    float roughness = clamp(mat.PBRParams.x, 0.04, 1.0);
    float metallic = clamp(mat.PBRParams.y, 0.0, 1.0);
    float ao = 1.0;
    float3 emissive = float3(0.0, 0.0, 0.0);

    if ((texFlags & KITE_RT_MAT_FLAG_HAS_ALBEDO) != 0u) {
        albedo = KiteRTSampleBindless2DMip(mat.TextureIndices0.x, samplerIdx, uv, mipLevel) * mat.BaseColor;
    } else if (shadingMode == 4u) {
        albedo = mat.BaseColor * vertColor;
    }

    if ((texFlags & KITE_RT_MAT_FLAG_PACKED_ORM) != 0u) {
        float3 orm = KiteRTSampleBindless2DMip(mat.TextureIndices0.z, samplerIdx, uv, mipLevel).rgb;
        ao = orm.r;
        roughness = clamp(orm.g * roughness, 0.04, 1.0);
        metallic = clamp(orm.b * metallic, 0.0, 1.0);
    } else {
        if ((texFlags & KITE_RT_MAT_FLAG_HAS_ROUGH) != 0u) {
            roughness = clamp(roughness * KiteRTSampleBindless2DMip(mat.TextureIndices0.z, samplerIdx, uv, mipLevel).r, 0.04, 1.0);
        }
        if ((texFlags & KITE_RT_MAT_FLAG_HAS_METAL) != 0u) {
            metallic = clamp(metallic * KiteRTSampleBindless2DMip(mat.TextureIndices0.w, samplerIdx, uv, mipLevel).r, 0.0, 1.0);
        }
        if ((texFlags & KITE_RT_MAT_FLAG_HAS_AO) != 0u) {
            ao = KiteRTSampleBindless2DMip(mat.TextureIndices1AndMeta.x, samplerIdx, uv, mipLevel).r;
        }
    }

    if ((texFlags & KITE_RT_MAT_FLAG_HAS_EMISSIVE) != 0u) {
        float3 emTex = KiteRTSampleBindless2DMip(mat.TextureIndices1AndMeta.y, samplerIdx, uv, mipLevel).rgb;
        emissive = emTex * mat.SecondaryColor.rgb * max(0.0, mat.SecondaryColor.w);
    } else if (mat.SecondaryColor.w > 0.0) {
        emissive = mat.SecondaryColor.rgb * mat.SecondaryColor.w;
    }

    GPUMaterialReliefRecord relief = g_MaterialReliefRecords[NonUniformResourceIndex(meta.MaterialIndex)];
    uint reliefMeta = relief.HeightMapAndMeta.z;
    float reliefCavity = 1.0;
    if (((texFlags & KITE_RT_MAT_FLAG_CUTOUT) == 0u) &&
        (shadingMode == 5u || shadingMode == 6u) &&
        KiteReliefWantsPOM(reliefMeta)) {
        bool hasExplicitH = KiteReliefHasExplicitHeightMap(reliefMeta);
        bool useOrmH = !hasExplicitH && (shadingMode == 6u) && KiteReliefUseORMAlphaHeight(reliefMeta) &&
                       ((texFlags & (KITE_RT_MAT_FLAG_HAS_ROUGH | KITE_RT_MAT_FLAG_PACKED_ORM)) != 0u);
        if (hasExplicitH) {
            float h = saturate(KiteRTSampleBindless2DMip(relief.HeightMapAndMeta.x, samplerIdx, uv, mipLevel).r);
            reliefCavity = lerp(0.75, 1.0, h);
        } else if (useOrmH) {
            float rawAlpha = KiteRTSampleBindless2DMip(mat.TextureIndices0.z, samplerIdx, uv, mipLevel).a;
            if (rawAlpha < KITE_ORM_ALPHA_HEIGHT_SENTINEL) {
                reliefCavity = lerp(0.75, 1.0, KiteDecodeORMAlphaHeight(rawAlpha));
            }
        }
    }

    s.WorldNormal = KiteClampShadingNormalToView(worldN, -rayDir, worldN);
    s.Albedo = float4(albedo.rgb * lerp(1.0, reliefCavity, 0.5), albedo.a);
    s.Roughness = roughness;
    s.Metallic = metallic;
    s.AO = lerp(1.0, ao, saturate(mat.PBRParams.z)) * reliefCavity;
    s.Emissive = emissive;
    return s;
}

// Traces an occlusion / visibility ray using inline RayQuery (SM 6.6 + Vulkan RayQuery).
// Returns true if UNOCCLUDED (visibility = 1.0), false if occluded before tMax.
bool KiteTraceVisibilityRay(
    RaytracingAccelerationStructure tlas,
    StructuredBuffer<KiteRTInstanceMeta> instanceMeta,
    StructuredBuffer<KiteRTVertexAttr> geoVertices,
    StructuredBuffer<uint> geoIndices,
    float3 origin,
    float3 dir,
    float tMin,
    float tMax,
    uint instanceMask,
    float cutoutMipLevel) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = KiteRTSafeNormalize(dir, float3(0.0, 1.0, 0.0));
    ray.TMin = max(tMin, 1e-4);
    ray.TMax = max(tMax, ray.TMin + 1e-3);

    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(tlas, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, instanceMask, ray);
    while (q.Proceed()) {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            if (KiteEvaluateCutoutAlphaCandidate(
                    instanceMeta,
                    geoVertices,
                    geoIndices,
                    q.CandidateInstanceID(),
                    q.CandidatePrimitiveIndex(),
                    q.CandidateTriangleBarycentrics(),
                    cutoutMipLevel)) {
                q.CommitNonOpaqueTriangleHit();
            }
        }
    }
    return (q.CommittedStatus() == COMMITTED_NOTHING);
}

// Traces a closest-hit surface ray (supports opaque + Cutout alpha test) and
// resolves space9 material attributes cleanly on hit.
KiteRTHitSurface KiteTraceClosestHitSurface(
    RaytracingAccelerationStructure tlas,
    StructuredBuffer<KiteRTInstanceMeta> instanceMeta,
    StructuredBuffer<KiteRTVertexAttr> geoVertices,
    StructuredBuffer<uint> geoIndices,
    float3 origin,
    float3 dir,
    float tMin,
    float tMax,
    uint instanceMask,
    float mipLevel,
    bool allowCameraDBuffer) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = KiteRTSafeNormalize(dir, float3(0.0, 1.0, 0.0));
    ray.TMin = max(tMin, 1e-4);
    ray.TMax = max(tMax, ray.TMin + 1e-3);

    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(tlas, RAY_FLAG_NONE, instanceMask, ray);
    while (q.Proceed()) {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            if (KiteEvaluateCutoutAlphaCandidate(
                    instanceMeta,
                    geoVertices,
                    geoIndices,
                    q.CandidateInstanceID(),
                    q.CandidatePrimitiveIndex(),
                    q.CandidateTriangleBarycentrics(),
                    mipLevel)) {
                q.CommitNonOpaqueTriangleHit();
            }
        }
    }

    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
        return KiteMakeEmptyRTHitSurface();
    }

    return KiteEvaluateRTHitSurface(
        instanceMeta,
        geoVertices,
        geoIndices,
        q.CommittedInstanceID(),
        q.CommittedPrimitiveIndex(),
        q.CommittedTriangleBarycentrics(),
        ray.Origin,
        ray.Direction,
        q.CommittedRayT(),
        q.CommittedObjectToWorld3x4(),
        q.CommittedTriangleFrontFace(),
        mipLevel,
        allowCameraDBuffer);
}

#endif // KITE_RT_NO_SPACE9

#endif // KITE_RAY_TRACING_COMMON_HLSLI
