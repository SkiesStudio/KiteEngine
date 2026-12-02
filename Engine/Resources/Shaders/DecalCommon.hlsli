#ifndef KITE_DECAL_COMMON_HLSLI
#define KITE_DECAL_COMMON_HLSLI

// Byte-locked M24 Scene Rendering decal ABI shared with Engine/Renderer/include/Kite/DecalData.hpp.

#define KITE_MAX_DECALS_PER_VIEW          256u
#define KITE_MAX_DECALS_PER_TILE          32u
#define KITE_DECAL_TILE_SIZE_PX           16u
#define KITE_INVALID_DECAL_MATERIAL_INDEX 0xFFFFFFFFu

#define KITE_DECAL_CHANNEL_NONE       0u
#define KITE_DECAL_CHANNEL_BASE_COLOR 1u
#define KITE_DECAL_CHANNEL_NORMAL     2u
#define KITE_DECAL_CHANNEL_ROUGHNESS  4u
#define KITE_DECAL_CHANNEL_ALL        7u

#define KITE_DECAL_NORMAL_BLEND_RNM    0u
#define KITE_DECAL_NORMAL_BLEND_LINEAR 1u

#define KITE_DECAL_MAT_FLAG_TWO_SIDED    4u
#define KITE_DECAL_MAT_FLAG_HAS_ALBEDO   8u
#define KITE_DECAL_MAT_FLAG_HAS_NORMAL   16u
#define KITE_DECAL_MAT_FLAG_HAS_ROUGH    32u
#define KITE_DECAL_MAT_FLAG_HAS_METAL    64u
#define KITE_DECAL_MAT_FLAG_HAS_AO       128u
#define KITE_DECAL_MAT_FLAG_HAS_EMISSIVE 256u
#define KITE_DECAL_MAT_FLAG_PACKED_ORM   512u

// Byte-locked 160-byte GPU decal volume descriptor.
struct GPUDecalVolume {
    float4 WorldToLocalRow0;      // xyz + translation column, transforms WS -> [-0.5, 0.5]^3 local OBB
    float4 WorldToLocalRow1;
    float4 WorldToLocalRow2;
    float4 WorldToLocalRow3;
    float4 BoundsSphere;          // xyz = world center, w = bounding sphere radius
    float4 AlbedoTintAndOpacity;  // rgb = linear tint, w = scalar opacity
    float4 MaterialAndFadeParams; // x = scalar roughness, y = scalar metallic, z = normal strength, w = cos(angleCutoff)
    uint4  TextureHandlesAndFlags;// x = albedoBindlessIdx, y = normalBindlessIdx, z = roughBindlessIdx, w = packedFlags
    uint4  MaskAndCorrespondence; // x = ReceiverMask, y = DecalIDHash, z = SortOrderAndSampler, w = EntityID
    float4 UVScaleOffset;         // xy = uvScale, zw = uvOffset
};

// Byte-locked 256-byte decal cull/project view constants.
struct DecalPassConstants {
    float4x4 InvViewProjection;
    float4x4 ViewProjection;
    float4   CameraPosAndFade;      // xyz = camera position, w = distance fade scale
    float4   ViewportAndTileParams; // x = width, y = height, z = 1/width, w = 1/height
    uint4    TileGridAndCounts;     // x = tileCountX, y = tileCountY, z = activeDecalCount, w = flags
    float4   ViewForwardAndBias;    // xyz = camera forward, w = receiver depth bias
    float4   Reserved0;
    float4   Reserved1;
    float4   Reserved2;
    float4   Reserved3;
};

#ifdef KITE_DECAL_ENABLE_DBUFFER_READ
Texture2D<float4> u_DecalDBufferBaseColor        : register(t13, space4); // RGBA16_FLOAT: rgb = color, a = coverage
Texture2D<float4> u_DecalDBufferNormal           : register(t14, space4); // RGBA16_FLOAT: rgb = encoded/delta normal, a = coverage
Texture2D<float4> u_DecalDBufferRoughMetalWeight : register(t15, space4); // RGBA8_UNORM: r=roughness, g=metallic, b=normalBlendReplaceWeight, a=rmWeight
#endif

uint KitePackDecalFlags(uint channelMask, uint normalBlendMode, uint sortOrder) {
    return (channelMask & 0x7u) |
           ((normalBlendMode & 0x1u) << 3u) |
           ((sortOrder & 0xFFFFu) << 16u);
}

uint KiteDecalChannelMask(GPUDecalVolume d) {
    return d.TextureHandlesAndFlags.w & 0x7u;
}

uint KiteDecalNormalBlendMode(GPUDecalVolume d) {
    return (d.TextureHandlesAndFlags.w >> 3u) & 0x1u;
}

float3 KiteTransformWorldToDecalLocal(GPUDecalVolume d, float3 worldPos) {
    float4 wp = float4(worldPos, 1.0);
    return float3(
        dot(d.WorldToLocalRow0, wp),
        dot(d.WorldToLocalRow1, wp),
        dot(d.WorldToLocalRow2, wp));
}

float3 KiteReorientDecalNormal(float3 baseNormalWS, float3 decalNormalWS, float weight, float linearReplaceWeight) {
    float3 baseN = normalize(baseNormalWS);
    float3 decN = normalize(decalNormalWS);
    float w = saturate(weight);
    if (w <= 1e-4) {
        return baseN;
    }
    // Linear replacement vs reoriented normal blending controlled by .b replace weight.
    float3 linearMixed = normalize(lerp(baseN, decN, w));
    float3 n1 = baseN + float3(0.0, 0.0, 1.0);
    float3 n2 = decN * float3(-1.0, -1.0, 1.0);
    float3 rnmMixed = normalize(lerp(baseN, n1 * dot(n1, n2) / max(n1.z, 1e-4) - n2, w));
    return normalize(lerp(rnmMixed, linearMixed, saturate(linearReplaceWeight)));
}

// Surface-frame rotationally invariant world-space RNM + LinearBlend helper.
float3 KiteReorientDecalNormalOnSurface(
    float3 geomNormalWS,
    float3 baseNormalWS,
    float3 decalNormalWS,
    float weight,
    float linearReplaceWeight) {
    float3 geomN = normalize(geomNormalWS);
    float3 baseN = normalize(baseNormalWS);
    float3 decN = normalize(decalNormalWS);
    float w = saturate(weight);
    if (w <= 1e-4) {
        return baseN;
    }
    float3 linearMixed = normalize(lerp(baseN, decN, w));
    // Basis-free RNM relative to receiver geometric normal: rotates decal tilt around geomN onto baseN.
    float3 n1 = baseN + geomN;
    float3 n2 = geomN * (2.0 * dot(decN, geomN)) - decN;
    float denom = dot(baseN, geomN) + 1.0;
    float3 rnmTarget = (denom > 1e-4) ? normalize(n1 * (dot(n1, n2) / denom) - n2) : decN;
    float3 rnmMixed = normalize(lerp(baseN, rnmTarget, w));
    return normalize(lerp(rnmMixed, linearMixed, saturate(linearReplaceWeight)));
}

#ifdef KITE_DECAL_ENABLE_DBUFFER_READ
void KiteApplyDecalDBufferNormal(
    int2 pixelCoord,
    float3 geomNormalWS,
    inout float3 shadingNormalWS) {
    float4 dbNorm = u_DecalDBufferNormal.Load(int3(pixelCoord, 0));
    if (dbNorm.a > 1e-4 && dot(dbNorm.xyz, dbNorm.xyz) > 1e-8) {
        float replaceWeight = u_DecalDBufferRoughMetalWeight.Load(int3(pixelCoord, 0)).b;
        shadingNormalWS = KiteReorientDecalNormalOnSurface(
            geomNormalWS,
            shadingNormalWS,
            dbNorm.xyz,
            saturate(dbNorm.a),
            saturate(replaceWeight));
    }
}

void KiteApplyDecalDBuffer(
    int2 pixelCoord,
    float3 geomNormalWS,
    inout float3 baseColor,
    inout float3 shadingNormalWS,
    inout float roughness,
    inout float metallic) {
    float4 dbCol  = u_DecalDBufferBaseColor.Load(int3(pixelCoord, 0));
    float4 dbNorm = u_DecalDBufferNormal.Load(int3(pixelCoord, 0));
    float4 dbRM   = u_DecalDBufferRoughMetalWeight.Load(int3(pixelCoord, 0));

    if (dbCol.a > 1e-4) {
        float w = saturate(dbCol.a);
        float3 decalAlbedo = max(dbCol.rgb / max(dbCol.a, 1e-4), 0.0);
        baseColor = lerp(baseColor, decalAlbedo, w);
    }
    if (dbRM.a > 1e-4) {
        float rmW = saturate(dbRM.a);
        float decalRough = clamp(dbRM.r / max(dbRM.a, 1e-4), 0.04, 1.0);
        float decalMetal = saturate(dbRM.g / max(dbRM.a, 1e-4));
        roughness = clamp(lerp(roughness, decalRough, rmW), 0.04, 1.0);
        metallic = saturate(lerp(metallic, decalMetal, rmW));
    }
    if (dbNorm.a > 1e-4 && dot(dbNorm.xyz, dbNorm.xyz) > 1e-8) {
        shadingNormalWS = KiteReorientDecalNormalOnSurface(
            geomNormalWS,
            shadingNormalWS,
            dbNorm.xyz,
            saturate(dbNorm.a),
            saturate(dbRM.b));
    }
}
#endif

#endif // KITE_DECAL_COMMON_HLSLI
