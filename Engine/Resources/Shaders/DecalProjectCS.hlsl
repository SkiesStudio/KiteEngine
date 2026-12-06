// =============================================================================
// DecalProjectCS.hlsl - Stage 2 Clustered DBuffer Projection Pass
// Dual-compiled HLSL 2021 (DXIL 6.0 & SPIR-V 1.3) for M24-C1.2 (`C24-05.2`).
// Projects tile-culled OBB decals against Stage 1 SceneDepth, ReceiverGeomNormal,
// and ReceiverLayerMask using space9 GPUBindlessMaterialRecord/Texture2D sampling
// with analytic depth-ray SampleGrad UV derivatives, Gram-Schmidt TBN, grazing &
// distance fade, partial-channel passthrough, and ordered premultiplied Over.
// =============================================================================

#include "KiteDepthCommon.hlsli"
#include "DecalCommon.hlsli"

cbuffer DecalPassConstantsCB : register(b0, space0) {
    DecalPassConstants u_DecalPass;
};

// space2: DBuffer & Correspondence outputs (u0..u3) + Stage 1 inputs (t4..t7)
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_DecalDBufferBaseColor        : register(u0, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_DecalDBufferNormal           : register(u1, space2);
#if defined(__spirv__)
[[vk::image_format("rgba8")]]
#endif
RWTexture2D<float4> out_DecalDBufferRoughMetalWeight : register(u2, space2);
#if defined(__spirv__)
[[vk::image_format("r32ui")]]
#endif
RWTexture2D<uint>   out_DecalCorrespondenceHash      : register(u3, space2);

Texture2D<float>    g_SceneDepth           : register(t4, space2);
Texture2D<float4>   g_Stage1GeomNormal     : register(t5, space2);
Texture2D<uint>     g_Stage1LayerMask      : register(t6, space2);
Texture2D<float4>   g_ReservedDecalInput   : register(t7, space2);

// space8: Culled view decals, tile lists, and per-decal fade metadata
StructuredBuffer<GPUDecalVolume> g_DecalVolumes     : register(t0, space8);
StructuredBuffer<uint>           g_TileDecalCounts  : register(t1, space8);
StructuredBuffer<uint>           g_TileDecalIndices : register(t2, space8);
StructuredBuffer<float4>         g_DecalFadeParams  : register(t3, space8); // x=AngleFadeStart, y=AngleFadeEnd, z=FadeDistance, w=FadeRange

// space9: Generation-Safe Typed Bindless Material & Texture Heap Tables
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

#ifndef KITE_BINDLESS_CUBE_CAPACITY
#define KITE_BINDLESS_CUBE_CAPACITY 64
#endif

StructuredBuffer<GPUBindlessMaterialRecord> g_BindlessMaterials : register(t0, space9);
TextureCube                                 g_BindlessTexturesCube[KITE_BINDLESS_CUBE_CAPACITY] : register(t16, space9);
Texture2D                                   g_BindlessTextures2D[] : register(t2048, space9);
SamplerState                                g_BindlessSamplers[]   : register(s2600, space9);

float4 SampleDecalBindless2D(uint texIdx, uint samplerIdx, float2 uv, float2 uvDX, float2 uvDY) {
    uint safeSamp = min(samplerIdx, 15u);
    return g_BindlessTextures2D[NonUniformResourceIndex(texIdx)].SampleGrad(
        g_BindlessSamplers[NonUniformResourceIndex(safeSamp)], uv, uvDX, uvDY);
}

float3 SafeNormalizeDecalVec(float3 v, float3 fallbackN) {
    float lenSq = dot(v, v);
    return (lenSq > 1e-12 && all(isfinite(v))) ? (v * rsqrt(lenSq)) : fallbackN;
}

uint HashDecalUint(uint x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

uint HashQuantizedFloat4(float4 v) {
    float4 c = clamp(v, -16384.0, 16384.0) * 1024.0;
    int4 q = int4(floor(c + 0.5));
    uint h = asuint(q.x);
    h = HashDecalUint(h ^ asuint(q.y));
    h = HashDecalUint(h ^ asuint(q.z));
    h = HashDecalUint(h ^ asuint(q.w));
    return h;
}

float3 UnprojectDecalWorld(float ndcX, float ndcY, float depthZ) {
    float4 clipH = mul(u_DecalPass.InvViewProjection, float4(ndcX, ndcY, depthZ, 1.0));
    float invW = (abs(clipH.w) > 1e-6) ? (1.0 / clipH.w) : 1.0;
    return clipH.xyz * invW;
}

float3 ComputeAnalyticPlanePixelDelta(
    float  ndcXStep,
    float  ndcYStep,
    float  depth,
    float  zProbe,
    float3 worldPos,
    float3 geomNormal) {
    float3 rA = UnprojectDecalWorld(ndcXStep, ndcYStep, depth);
    float3 rB = UnprojectDecalWorld(ndcXStep, ndcYStep, zProbe);
    float3 perpDelta = rA - worldPos;
    float  perpLen = length(perpDelta);
    float3 rayDir = rB - rA;
    float  rayLen = length(rayDir);
    if (rayLen <= 1e-6) {
        return perpDelta;
    }
    float denom = dot(rayDir, geomNormal);
    if (abs(denom) <= 1e-4 * rayLen) {
        return perpDelta;
    }
    float3 planeDelta = (rA + rayDir * (dot(worldPos - rA, geomNormal) / denom)) - worldPos;
    float maxLen = max(perpLen * 8.0, 1e-4);
    float planeLen = length(planeDelta);
    return (planeLen > maxLen) ? (planeDelta * (maxLen / planeLen)) : planeDelta;
}

[numthreads(16, 16, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID, uint3 groupId : SV_GroupID) {
    uint width = max(uint(u_DecalPass.ViewportAndTileParams.x + 0.5), 1u);
    uint height = max(uint(u_DecalPass.ViewportAndTileParams.y + 0.5), 1u);
    if (dtid.x >= width || dtid.y >= height) {
        return;
    }

    int2 px = int2(dtid.xy);
    uint tileCountX = max(u_DecalPass.TileGridAndCounts.x, 1u);
    uint tileIdx = groupId.y * tileCountX + groupId.x;
    uint tileCount = min(g_TileDecalCounts[tileIdx], KITE_MAX_DECALS_PER_TILE);

    uint receiverMask = g_Stage1LayerMask.Load(int3(px, 0));
    float depth = g_SceneDepth.Load(int3(px, 0));
    float4 geomSample = g_Stage1GeomNormal.Load(int3(px, 0));
    if (receiverMask == 0u || !KiteIsValidSceneDepth(depth) ||
        geomSample.w <= 1e-4 || tileCount == 0u) {
        out_DecalDBufferBaseColor[px] = float4(0.0, 0.0, 0.0, 0.0);
        out_DecalDBufferNormal[px] = float4(0.0, 0.0, 0.0, 0.0);
        out_DecalDBufferRoughMetalWeight[px] = float4(0.0, 0.0, 0.0, 0.0);
        out_DecalCorrespondenceHash[px] = 0u;
        return;
    }

    float3 geomN = SafeNormalizeDecalVec(geomSample.xyz, float3(0.0, 1.0, 0.0));
    bool isSkeletalReceiver = (geomSample.w > 1.5);
    float rcpW = u_DecalPass.ViewportAndTileParams.z;
    float rcpH = u_DecalPass.ViewportAndTileParams.w;
    float2 pxCenter = float2(dtid.xy) + 0.5;
    float ndcX = (pxCenter.x * rcpW) * 2.0 - 1.0;
    float ndcY = 1.0 - (pxCenter.y * rcpH) * 2.0;

    float3 worldPos = UnprojectDecalWorld(ndcX, ndcY, depth);
    float zProbe = clamp(depth + ((depth < 0.5) ? 0.05 : -0.05), 1e-5, 1.0);

    float3 dPdx = ComputeAnalyticPlanePixelDelta(ndcX + 2.0 * rcpW, ndcY, depth, zProbe, worldPos, geomN);
    float3 dPdy = ComputeAnalyticPlanePixelDelta(ndcX, ndcY - 2.0 * rcpH, depth, zProbe, worldPos, geomN);
    float2 unjitDeltaPx = float2(
        -u_DecalPass.Reserved0.x * float(width),
        u_DecalPass.Reserved0.y * float(height));
    float3 corrWorldPos = worldPos + dPdx * unjitDeltaPx.x + dPdy * unjitDeltaPx.y;

    uint activeDecalCount = min(u_DecalPass.TileGridAndCounts.z, KITE_MAX_DECALS_PER_VIEW);
    uint tileBase = tileIdx * KITE_MAX_DECALS_PER_TILE;

    float3 accumColor = float3(0.0, 0.0, 0.0);
    float  accumAlbedoA = 0.0;
    float3 accumNormal = float3(0.0, 0.0, 0.0);
    float  accumNormalA = 0.0;
    float  accumReplaceNumerator = 0.0;
    float  accumRough = 0.0;
    float  accumRoughA = 0.0;
    float  accumMetal = 0.0;
    float  accumMetalA = 0.0;
    uint   correspondenceHash = 0u;

    [loop]
    for (uint ti = 0u; ti < tileCount; ++ti) {
        uint decalIdx = g_TileDecalIndices[tileBase + ti];
        if (decalIdx >= activeDecalCount) {
            continue;
        }
        GPUDecalVolume d = g_DecalVolumes[decalIdx];
        if ((receiverMask & d.MaskAndCorrespondence.x) == 0u) {
            continue;
        }
        if ((isSkeletalReceiver && !KiteDecalAffectsSkeletal(d)) ||
            (!isSkeletalReceiver && !KiteDecalAffectsStatic(d))) {
            continue;
        }
        uint matIdx = d.MaskAndCorrespondence.z;
        if (matIdx == KITE_INVALID_DECAL_MATERIAL_INDEX) {
            continue;
        }

        float3 localPos = KiteTransformWorldToDecalLocal(d, worldPos);
        if (any(abs(localPos) > 0.5)) {
            continue;
        }

        float4 fadeP = g_DecalFadeParams[decalIdx];
        float3 projAxisWS = SafeNormalizeDecalVec(-d.WorldToLocalRow2.xyz, geomN);
        float cosTheta = abs(dot(geomN, projAxisWS));
        float angleLo = min(fadeP.x, fadeP.y);
        float angleHi = max(fadeP.x, fadeP.y);
        float angleFade = (angleHi - angleLo > 1e-5)
            ? smoothstep(angleLo, angleHi, cosTheta)
            : ((angleHi > 1e-5) ? step(angleHi, cosTheta) : 1.0);

        float distFade = 1.0;
        if (fadeP.z > 0.0) {
            float camDist = length(worldPos - u_DecalPass.CameraPosAndFade.xyz);
            if (fadeP.w > 1e-5) {
                distFade = 1.0 - smoothstep(fadeP.z, fadeP.z + fadeP.w, camDist);
            } else {
                distFade = (camDist <= fadeP.z) ? 1.0 : 0.0;
            }
        }

        float masterFade = saturate(angleFade * distFade * d.AlbedoTintAndOpacity.w);
        if (masterFade <= 1e-5) {
            continue;
        }

        GPUBindlessMaterialRecord mat = g_BindlessMaterials[NonUniformResourceIndex(matIdx)];
        uint packedMeta = mat.TextureIndices1AndMeta.z;
        uint samplerIdx = packedMeta & 0xFFu;
        uint texFlags = (packedMeta >> 16u) & 0xFFFFu;

        float2 uv = (localPos.xy + 0.5) * d.UVScaleOffset.xy + d.UVScaleOffset.zw;
        float2 duvdx = float2(
            dot(d.WorldToLocalRow0.xyz, dPdx) * d.UVScaleOffset.x,
            dot(d.WorldToLocalRow1.xyz, dPdx) * d.UVScaleOffset.y);
        float2 duvdy = float2(
            dot(d.WorldToLocalRow0.xyz, dPdy) * d.UVScaleOffset.x,
            dot(d.WorldToLocalRow1.xyz, dPdy) * d.UVScaleOffset.y);

        float4 matBase = mat.BaseColor;
        if ((texFlags & KITE_DECAL_MAT_FLAG_HAS_ALBEDO) != 0u) {
            matBase *= SampleDecalBindless2D(mat.TextureIndices0.x, samplerIdx, uv, duvdx, duvdy);
        }

        float alpha = saturate(matBase.a * masterFade);
        if (alpha <= 1e-4) {
            continue;
        }

        uint chMask = KiteDecalChannelMask(d);
        if (chMask == KITE_DECAL_CHANNEL_NONE) {
            continue;
        }

        float3 decalColor = max(matBase.rgb * d.AlbedoTintAndOpacity.rgb, 0.0);
        if ((chMask & KITE_DECAL_CHANNEL_BASE_COLOR) != 0u) {
            accumColor = decalColor * alpha + accumColor * (1.0 - alpha);
            accumAlbedoA = alpha + accumAlbedoA * (1.0 - alpha);
        }

        bool needRoughChannel = (chMask & KITE_DECAL_CHANNEL_ROUGHNESS) != 0u;
        bool needMetalChannel = (chMask & KITE_DECAL_CHANNEL_METALLIC) != 0u;
        if (needRoughChannel || needMetalChannel) {
            bool usePackedORM = (texFlags & KITE_DECAL_MAT_FLAG_PACKED_ORM) != 0u;
            bool sampleRoughTex = needRoughChannel && !KiteDecalOverridesRoughness(d) &&
                                  ((texFlags & KITE_DECAL_MAT_FLAG_HAS_ROUGH) != 0u);
            bool sampleMetalFromORM = needMetalChannel && !KiteDecalOverridesMetallic(d) &&
                                      usePackedORM && ((texFlags & KITE_DECAL_MAT_FLAG_HAS_ROUGH) != 0u);
            float4 ormSample = (sampleRoughTex || sampleMetalFromORM)
                ? SampleDecalBindless2D(mat.TextureIndices0.z, samplerIdx, uv, duvdx, duvdy)
                : float4(1.0, 1.0, 1.0, 1.0);

            if (needRoughChannel) {
                float roughVal = KiteDecalOverridesRoughness(d)
                    ? clamp(d.MaterialAndFadeParams.x, 0.04, 1.0)
                    : clamp(mat.PBRParams.x, 0.04, 1.0);
                if (!KiteDecalOverridesRoughness(d) && ((texFlags & KITE_DECAL_MAT_FLAG_HAS_ROUGH) != 0u)) {
                    roughVal = clamp((usePackedORM ? ormSample.g : ormSample.r) * roughVal, 0.04, 1.0);
                }
                accumRough = roughVal * alpha + accumRough * (1.0 - alpha);
                accumRoughA = alpha + accumRoughA * (1.0 - alpha);
            }

            if (needMetalChannel) {
                float metalVal = KiteDecalOverridesMetallic(d)
                    ? saturate(d.MaterialAndFadeParams.y)
                    : saturate(mat.PBRParams.y);
                if (!KiteDecalOverridesMetallic(d)) {
                    if (usePackedORM && ((texFlags & KITE_DECAL_MAT_FLAG_HAS_ROUGH) != 0u)) {
                        metalVal = saturate(ormSample.b * metalVal);
                    } else if (!usePackedORM && ((texFlags & KITE_DECAL_MAT_FLAG_HAS_METAL) != 0u)) {
                        float4 mSample = SampleDecalBindless2D(mat.TextureIndices0.w, samplerIdx, uv, duvdx, duvdy);
                        metalVal = saturate(mSample.r * metalVal);
                    }
                }
                accumMetal = metalVal * alpha + accumMetal * (1.0 - alpha);
                accumMetalA = alpha + accumMetalA * (1.0 - alpha);
            }
        }

        float effNormalStrength = mat.PBRParams.w * max(d.MaterialAndFadeParams.z, 0.0);
        if ((chMask & KITE_DECAL_CHANNEL_NORMAL) != 0u &&
            (texFlags & KITE_DECAL_MAT_FLAG_HAS_NORMAL) != 0u &&
            effNormalStrength > 1e-4) {
            float3 decT = SafeNormalizeDecalVec(d.WorldToLocalRow0.xyz, float3(1.0, 0.0, 0.0));
            float3 decB = SafeNormalizeDecalVec(d.WorldToLocalRow1.xyz, float3(0.0, 1.0, 0.0));

            // Gram-Schmidt orthonormalization of DecalTangent / DecalBitangent onto receiver geomN.
            float3 T = decT - geomN * dot(decT, geomN);
            if (dot(T, T) > 1e-6) {
                T = normalize(T);
            } else {
                float3 altB = decB - geomN * dot(decB, geomN);
                if (dot(altB, altB) > 1e-6) {
                    T = normalize(cross(altB, geomN));
                } else {
                    float3 up = (abs(geomN.y) < 0.999) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
                    T = normalize(cross(up, geomN));
                }
            }
            float3 B = SafeNormalizeDecalVec(cross(geomN, T), decB);
            if (dot(B, decB) < 0.0) {
                B = -B;
            }

            float3 tsN = SampleDecalBindless2D(mat.TextureIndices0.y, samplerIdx, uv, duvdx, duvdy).xyz * 2.0 - 1.0;
            tsN.xy *= effNormalStrength;
            tsN = SafeNormalizeDecalVec(tsN, float3(0.0, 0.0, 1.0));
            float3 decNrmWS = SafeNormalizeDecalVec(T * tsN.x + B * tsN.y + geomN * tsN.z, geomN);

            accumNormal = decNrmWS * alpha + accumNormal * (1.0 - alpha);
            accumNormalA = alpha + accumNormalA * (1.0 - alpha);
            float isLin = (KiteDecalNormalBlendMode(d) == KITE_DECAL_NORMAL_BLEND_LINEAR) ? 1.0 : 0.0;
            accumReplaceNumerator = isLin * alpha + accumReplaceNumerator * (1.0 - alpha);
        }

        float3 corrLocalPos = KiteTransformWorldToDecalLocal(d, corrWorldPos);
        uint2 qUV = uint2(clamp(floor((corrLocalPos.xy + 0.5) * 64.0), 0.0, 64.0));
        uint matGen = max(d.TextureHandlesAndFlags.y, 1u);
        uint w2lHash = HashQuantizedFloat4(d.WorldToLocalRow0);
        w2lHash = HashDecalUint(w2lHash ^ HashQuantizedFloat4(d.WorldToLocalRow1));
        w2lHash = HashDecalUint(w2lHash ^ HashQuantizedFloat4(d.WorldToLocalRow2));
        w2lHash = HashDecalUint(w2lHash ^ HashQuantizedFloat4(d.WorldToLocalRow3));
        uint layerSeed = HashDecalUint(
            d.MaskAndCorrespondence.y ^
            (matGen * 0x9E3779B9u) ^
            w2lHash ^
            d.TextureHandlesAndFlags.w ^
            ((qUV.x + 1u) * 73856093u) ^
            ((qUV.y + 1u) * 19349663u));
        correspondenceHash = HashDecalUint(correspondenceHash ^ layerSeed);
        if (correspondenceHash == 0u) {
            correspondenceHash = 1u;
        }
    }

    out_DecalDBufferBaseColor[px] = float4(accumColor, saturate(accumAlbedoA));
    float replaceWeight = (accumNormalA > 1e-4) ? saturate(accumReplaceNumerator / accumNormalA) : 0.0;
    if (accumNormalA > 1e-4 && dot(accumNormal, accumNormal) > 1e-8) {
        out_DecalDBufferNormal[px] = float4(KiteOctEncodeNormal(normalize(accumNormal)), replaceWeight, saturate(accumNormalA));
    } else {
        out_DecalDBufferNormal[px] = float4(0.0, 0.0, 0.0, 0.0);
    }
    out_DecalDBufferRoughMetalWeight[px] = float4(
        saturate(accumRough),
        saturate(accumRoughA),
        saturate(accumMetal),
        saturate(accumMetalA));
    out_DecalCorrespondenceHash[px] = correspondenceHash;
}
