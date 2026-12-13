#ifndef KITE_SURFACE_PARALLAX_COMMON_INCLUDED
#define KITE_SURFACE_PARALLAX_COMMON_INCLUDED

#include "SurfaceNormalCommon.hlsli"

// M51-B1.1: Unified Parallax Occlusion Mapping, ORM.a height decoding,
// directional self-shadowing, and Terrain/Surface grazing parity helpers.
#define KITE_RELIEF_MODE_NONE                0u
#define KITE_RELIEF_MODE_PARALLAX_OCCLUSION  1u
#define KITE_RELIEF_MODE_NANITE_TESSELLATION 2u
#define KITE_RELIEF_MODE_AUTO                3u

#define KITE_RELIEF_META_FLAG_HAS_HEIGHT_TEX       0x100000u
#define KITE_RELIEF_META_FLAG_USE_ORM_ALPHA_HEIGHT 0x200000u
#define KITE_RELIEF_META_FLAG_POM_SELF_SHADOW      0x400000u
#define KITE_RELIEF_META_FLAG_FLIP_NORMAL_Y        0x800000u
#define KITE_RELIEF_META_FLAG_ENABLE_POM_PDO       0x1000000u
#define KITE_RELIEF_META_FLAG_ENABLE_MICRO_SHADOW  0x2000000u
#define KITE_RELIEF_META_FLAG_ENABLE_SPECULAR_AA   0x4000000u
#define KITE_RELIEF_META_FLAG_TWO_SIDED_FOLIAGE    0x8000000u
#define KITE_RELIEF_META_FLAG_TERRAIN_ATLAS        0x10000000u
#define KITE_RELIEF_META_FLAG_HAS_FIDELITY_PARAMS  0x20000000u

#include "MaterialHeightCommon.hlsli"


float3 KiteParallaxSafeNormalize(float3 v, float3 fallbackDir) {
    float lenSq = dot(v, v);
    return (lenSq > 1e-12) ? (v * rsqrt(lenSq)) : fallbackDir;
}

uint KiteUnpackReliefMode(uint packedMeta) {
    return packedMeta & 0xFu;
}

uint KiteUnpackReliefMinSteps(uint packedMeta) {
    return clamp((packedMeta >> 4u) & 0xFFu, 1u, 64u);
}

uint KiteUnpackReliefMaxSteps(uint packedMeta) {
    uint sMin = KiteUnpackReliefMinSteps(packedMeta);
    return clamp((packedMeta >> 12u) & 0xFFu, sMin, 64u);
}

bool KiteReliefWantsPOM(uint packedMeta) {
    uint mode = KiteUnpackReliefMode(packedMeta);
    return (mode == KITE_RELIEF_MODE_PARALLAX_OCCLUSION) || (mode == KITE_RELIEF_MODE_AUTO);
}

bool KiteReliefWantsTessellation(uint packedMeta) {
    uint mode = KiteUnpackReliefMode(packedMeta);
    return (mode == KITE_RELIEF_MODE_NANITE_TESSELLATION) || (mode == KITE_RELIEF_MODE_AUTO);
}

bool KiteReliefHasExplicitHeightMap(uint packedMeta) {
    return (packedMeta & KITE_RELIEF_META_FLAG_HAS_HEIGHT_TEX) != 0u;
}

bool KiteReliefUseORMAlphaHeight(uint packedMeta) {
    return (packedMeta & KITE_RELIEF_META_FLAG_USE_ORM_ALPHA_HEIGHT) != 0u;
}

bool KiteReliefUsesSelfShadow(uint packedMeta) {
    return (packedMeta & KITE_RELIEF_META_FLAG_POM_SELF_SHADOW) != 0u;
}

bool KiteReliefFlipNormalY(uint packedMeta) {
    return (packedMeta & KITE_RELIEF_META_FLAG_FLIP_NORMAL_Y) != 0u;
}

bool KiteReliefUsesPOMPDO(uint packedMeta) {
    return (packedMeta & KITE_RELIEF_META_FLAG_ENABLE_POM_PDO) != 0u;
}

bool KiteReliefUsesMicroShadow(uint packedMeta) {
    return (packedMeta & KITE_RELIEF_META_FLAG_ENABLE_MICRO_SHADOW) != 0u;
}

bool KiteReliefUsesSpecularAA(uint packedMeta) {
    return (packedMeta & KITE_RELIEF_META_FLAG_ENABLE_SPECULAR_AA) != 0u;
}

bool KiteReliefIsTwoSidedFoliage(uint packedMeta) {
    return (packedMeta & KITE_RELIEF_META_FLAG_TWO_SIDED_FOLIAGE) != 0u;
}

bool KiteReliefUsesTerrainAtlas(uint packedMeta) {
    return (packedMeta & KITE_RELIEF_META_FLAG_TERRAIN_ATLAS) != 0u;
}

float KiteUnpackFidelitySpecular(uint packedMeta, uint packedFidelity) {
    if ((packedMeta & KITE_RELIEF_META_FLAG_HAS_FIDELITY_PARAMS) == 0u) {
        return 0.5;
    }
    return float(packedFidelity & 0xFFu) / 255.0;
}

float KiteUnpackFidelityMicroShadow(uint packedMeta, uint packedFidelity) {
    if ((packedMeta & KITE_RELIEF_META_FLAG_ENABLE_MICRO_SHADOW) == 0u) {
        return 0.0;
    }
    if ((packedMeta & KITE_RELIEF_META_FLAG_HAS_FIDELITY_PARAMS) == 0u) {
        return 0.75;
    }
    return float((packedFidelity >> 8u) & 0xFFu) / 255.0;
}

float KiteUnpackFidelitySpecularAA(uint packedMeta, uint packedFidelity) {
    if ((packedMeta & KITE_RELIEF_META_FLAG_ENABLE_SPECULAR_AA) == 0u) {
        return 0.0;
    }
    if ((packedMeta & KITE_RELIEF_META_FLAG_HAS_FIDELITY_PARAMS) == 0u) {
        return 0.5;
    }
    return float((packedFidelity >> 16u) & 0xFFu) / 255.0;
}

float KiteUnpackFidelityPDOScale(uint packedMeta, uint packedFidelity) {
    if ((packedMeta & KITE_RELIEF_META_FLAG_ENABLE_POM_PDO) == 0u) {
        return 0.0;
    }
    if ((packedMeta & KITE_RELIEF_META_FLAG_HAS_FIDELITY_PARAMS) == 0u) {
        return 1.0;
    }
    return (float((packedFidelity >> 24u) & 0xFFu) / 255.0) * 4.0;
}

float KiteDecodeReliefHeightSample(float4 texel, bool decodeOrmAlpha) {
    return decodeOrmAlpha ? KiteDecodeORMAlphaHeight(texel.a) : saturate(texel.r);
}

void KiteBuildParallaxTBN(
    float3 worldNormal,
    float4 worldTangent,
    out float3 outGeomN,
    out float3 outT,
    out float3 outB) {
    outGeomN = KiteParallaxSafeNormalize(worldNormal, float3(0.0, 1.0, 0.0));
    float3 fallbackTangent = abs(outGeomN.z) < 0.99
        ? cross(float3(0.0, 0.0, 1.0), outGeomN)
        : cross(float3(0.0, 1.0, 0.0), outGeomN);
    outT = KiteParallaxSafeNormalize(
        worldTangent.xyz - outGeomN * dot(outGeomN, worldTangent.xyz),
        normalize(fallbackTangent));
    outB = normalize(cross(outGeomN, outT)) * (worldTangent.w < 0.0 ? -1.0 : 1.0);
}

float KiteComputeProjectedParallaxPixels(
    float2 deltaUV,
    float2 uvDX,
    float2 uvDY) {
    float det = uvDX.x * uvDY.y - uvDX.y * uvDY.x;
    if (abs(det) > 1e-10) {
        float px = (deltaUV.x * uvDY.y - deltaUV.y * uvDY.x) / det;
        float py = (-deltaUV.x * uvDX.y + deltaUV.y * uvDX.x) / det;
        return length(float2(px, py));
    }
    float uvFootprint = max(length(uvDX), length(uvDY));
    return (uvFootprint > 1e-6) ? (length(deltaUV) / uvFootprint) : 1e4;
}

uint KiteComputeParallaxShadowTapCount(
    float2 lightDeltaUV,
    float2 uvDX,
    float2 uvDY) {
    float shadowProjPx = KiteComputeProjectedParallaxPixels(lightDeltaUV, uvDX, uvDY);
    if (shadowProjPx < 0.35) {
        return 0u;
    }
    return clamp(uint(ceil(shadowProjPx * 0.75)), 1u, 4u);
}

bool KiteSetupParallaxRay(
    float2 uv0,
    float heightScale,
    float refPlane,
    uint minSteps,
    uint maxSteps,
    float3 viewDirWS,
    float3 geomNWS,
    float4 tangentWS,
    out float2 outBaseUV,
    out float2 outParallaxDir,
    out uint   outSteps,
    out float  outActiveFade,
    out float3 outT,
    out float3 outB,
    out float3 outGeomN) {
    outBaseUV = uv0;
    outParallaxDir = float2(0.0, 0.0);
    outSteps = 2u;
    outActiveFade = 0.0;
    outT = float3(1.0, 0.0, 0.0);
    outB = float3(0.0, 1.0, 0.0);
    outGeomN = float3(0.0, 1.0, 0.0);
    if (heightScale <= 1e-5) {
        return false;
    }
    KiteBuildParallaxTBN(geomNWS, tangentWS, outGeomN, outT, outB);
    float3 safeV = KiteParallaxSafeNormalize(viewDirWS, outGeomN);
    if (dot(outGeomN, safeV) < 0.0) {
        outGeomN = -outGeomN;
    }
    float3 viewTS = KiteParallaxSafeNormalize(
        float3(dot(safeV, outT), dot(safeV, outB), dot(safeV, outGeomN)),
        float3(0.0, 0.0, 1.0));
    outActiveFade = smoothstep(0.015, 0.12, abs(viewTS.z));
    float clampedScale = clamp(heightScale, 0.0, 0.25) * outActiveFade;
    float clampedRef = clamp(refPlane, 0.0, 1.0);
    uint sMin = clamp(minSteps, 2u, 64u);
    uint sMax = clamp(maxSteps, sMin, 64u);
    outSteps = clamp(uint(round(lerp(float(sMax), float(sMin), saturate(abs(viewTS.z))))), 2u, 64u);
    if (clampedScale <= 1e-5 || outActiveFade <= 1e-4) {
        return false;
    }
    float safeViewZ = max(abs(viewTS.z), 0.18);
    outParallaxDir = -viewTS.xy / safeViewZ * clampedScale;
    outBaseUV = uv0 - outParallaxDir * (1.0 - clampedRef);
    return true;
}

bool KiteSetupParallaxRayBounded(
    float2 uv0,
    float2 uvDX,
    float2 uvDY,
    float heightScale,
    float refPlane,
    uint minSteps,
    uint maxSteps,
    float3 viewDirWS,
    float3 geomNWS,
    float4 tangentWS,
    out float2 outBaseUV,
    out float2 outParallaxDir,
    out uint   outSteps,
    out float  outActiveFade,
    out float3 outT,
    out float3 outB,
    out float3 outGeomN) {
    if (!KiteSetupParallaxRay(
            uv0, heightScale, refPlane, minSteps, maxSteps, viewDirWS, geomNWS, tangentWS,
            outBaseUV, outParallaxDir, outSteps, outActiveFade, outT, outB, outGeomN)) {
        return false;
    }
    float projPx = KiteComputeProjectedParallaxPixels(outParallaxDir, uvDX, uvDY);
    if (projPx < 0.25) {
        outBaseUV = uv0;
        outParallaxDir = float2(0.0, 0.0);
        outActiveFade = 0.0;
        return false;
    }
    float projFade = smoothstep(0.25, 1.0, projPx);
    outActiveFade *= projFade;
    outParallaxDir *= projFade;
    outBaseUV = uv0 - outParallaxDir * (1.0 - clamp(refPlane, 0.0, 1.0));
    uint sMax = clamp(maxSteps, clamp(minSteps, 2u, 64u), 64u);
    uint projSteps = clamp(uint(ceil(projPx * 2.0)), 2u, sMax);
    outSteps = min(outSteps, projSteps);
    return outActiveFade > 1e-4;
}

void KiteFinalizeParallaxHit(
    float2 curUV,
    float2 deltaUV,
    float curRayD,
    float curMapD,
    float prevMapD,
    float layerDepth,
    out float2 outUV,
    out float outParallaxDepth) {
    float2 prevUV = curUV - deltaUV;
    float afterD = curMapD - curRayD;
    float prevRayD = curRayD - layerDepth;
    float beforeD = prevMapD - prevRayD;
    float denom = afterD - beforeD;
    float weight = (abs(denom) > 1e-5) ? saturate(afterD / denom) : 0.0;
    outUV = lerp(curUV, prevUV, weight);
    outParallaxDepth = saturate(lerp(curRayD, prevRayD, weight));
}

bool KiteSetupParallaxShadowRay(
    float hitDepth,
    float heightScale,
    float selfShadowStrength,
    float activeFade,
    float3 lightDirWS,
    float3 T,
    float3 B,
    float3 geomN,
    out float2 outLightDeltaUV,
    out float outStartHeight,
    out float outEffectiveStrength) {
    outLightDeltaUV = float2(0.0, 0.0);
    outStartHeight = saturate(1.0 - hitDepth);
    outEffectiveStrength = saturate(selfShadowStrength) * activeFade;
    if (outEffectiveStrength <= 1e-4 || heightScale <= 1e-5 || outStartHeight >= 0.998 || dot(lightDirWS, geomN) <= 0.0) {
        return false;
    }
    float3 safeL = KiteParallaxSafeNormalize(lightDirWS, float3(0.0, 1.0, 0.0));
    float3 lightTS = float3(dot(safeL, T), dot(safeL, B), dot(safeL, geomN));
    float upFade = smoothstep(0.02, 0.18, lightTS.z);
    outEffectiveStrength *= upFade;
    if (outEffectiveStrength <= 1e-4) {
        return false;
    }
    float safeLightZ = max(lightTS.z, 0.10);
    float clampedScale = clamp(heightScale, 0.0, 0.25) * activeFade;
    float remain = max(1.0 - outStartHeight, 0.05);
    outLightDeltaUV = (lightTS.xy / safeLightZ) * (clampedScale * remain);
    return true;
}

// Computes conservative world-space Pixel Depth Offset push-back along -V for POM crevices.
float KiteComputePOMWorldDepthOffset(
    float parallaxDepth,
    float heightScale,
    float pdoScale,
    float NdotV,
    float worldPerUV) {
    float effScale = max(pdoScale, 0.0);
    float effHeight = clamp(heightScale, 0.0, 0.25);
    if (effScale <= 1e-4 || effHeight <= 1e-5 || parallaxDepth <= 1e-5) {
        return 0.0;
    }
    float safeCos = max(abs(NdotV), 0.18);
    float safeWpu = clamp(worldPerUV, 0.05, 50.0);
    return clamp((saturate(parallaxDepth) * effHeight * safeWpu * effScale) / safeCos, 0.0, 2.0);
}

bool KiteEvaluateParallaxOcclusionTex2D(
    Texture2D heightOrOrmTex,
    SamplerState smp,
    bool decodeOrmAlpha,
    uint minSteps,
    uint maxSteps,
    float heightScale,
    float refPlane,
    float2 uv0,
    float2 uvDX,
    float2 uvDY,
    float3 viewDirWS,
    float3 geomNWS,
    float4 tangentWS,
    float3 sunDirWS,
    float selfShadowStrength,
    out float2 outUV,
    out float outParallaxDepth,
    out float outShadowFactor) {
    outUV = uv0;
    outParallaxDepth = 0.0;
    outShadowFactor = 1.0;

    float2 baseUV, parallaxDir;
    uint steps;
    float activeFade;
    float3 T, B, geomN;
    if (!KiteSetupParallaxRayBounded(
            uv0, uvDX, uvDY, heightScale, refPlane, minSteps, maxSteps, viewDirWS, geomNWS, tangentWS,
            baseUV, parallaxDir, steps, activeFade, T, B, geomN)) {
        return false;
    }

    if (decodeOrmAlpha) {
        float a0 = heightOrOrmTex.SampleGrad(smp, baseUV, uvDX, uvDY).a;
        float a1 = heightOrOrmTex.SampleGrad(smp, baseUV + parallaxDir, uvDX, uvDY).a;
        if (max(a0, a1) >= KITE_ORM_ALPHA_HEIGHT_SENTINEL) {
            return false;
        }
    }

    float layerDepth = 1.0 / float(steps);
    float2 deltaUV = parallaxDir * layerDepth;
    float2 curUV = baseUV;
    float curRayD = 0.0;
    float curMapD = 1.0 - KiteDecodeReliefHeightSample(heightOrOrmTex.SampleGrad(smp, curUV, uvDX, uvDY), decodeOrmAlpha);
    float prevMapD = curMapD;

    [loop] for (uint i = 0u; i < steps; ++i) {
        if (curRayD >= curMapD) break;
        prevMapD = curMapD;
        curUV += deltaUV;
        curRayD += layerDepth;
        curMapD = 1.0 - KiteDecodeReliefHeightSample(heightOrOrmTex.SampleGrad(smp, curUV, uvDX, uvDY), decodeOrmAlpha);
    }

    KiteFinalizeParallaxHit(curUV, deltaUV, curRayD, curMapD, prevMapD, layerDepth, outUV, outParallaxDepth);

    float2 lightDeltaUV;
    float startHeight, effShadowStr;
    if (KiteSetupParallaxShadowRay(
            outParallaxDepth, heightScale, selfShadowStrength, activeFade, sunDirWS, T, B, geomN,
            lightDeltaUV, startHeight, effShadowStr)) {
        uint shadowTaps = KiteComputeParallaxShadowTapCount(lightDeltaUV, uvDX, uvDY);
        if (shadowTaps > 0u) {
            float maxOcc = 0.0;
            float invTaps = 1.0 / float(shadowTaps);
            [loop] for (uint sk = 1u; sk <= shadowTaps; ++sk) {
                float fracStep = float(sk) * invTaps;
                float tapH = KiteDecodeReliefHeightSample(
                    heightOrOrmTex.SampleGrad(smp, outUV + lightDeltaUV * fracStep, uvDX, uvDY), decodeOrmAlpha);
                float rayH = lerp(startHeight, 1.0, fracStep);
                maxOcc = max(maxOcc, saturate((tapH - rayH) * 3.5) * saturate(1.15 - fracStep * 0.6));
            }
            outShadowFactor = lerp(1.0, 1.0 - maxOcc, effShadowStr);
        }
    }
    return true;
}

#ifdef KITE_RELIEF_ENABLE_BINDLESS_HELPERS
float4 KiteSampleReliefBindless2DGrad(
    uint texIdx,
    uint samplerIdx,
    float2 uv,
    float2 uvDX,
    float2 uvDY,
    bool uniformHandles) {
    uint safeSmp = min(samplerIdx, 15u);
    if (uniformHandles) {
        return g_BindlessTextures2D[texIdx].SampleGrad(g_BindlessSamplers[safeSmp], uv, uvDX, uvDY);
    }
    return g_BindlessTextures2D[NonUniformResourceIndex(texIdx)].SampleGrad(
        g_BindlessSamplers[NonUniformResourceIndex(safeSmp)], uv, uvDX, uvDY);
}

float4 KiteSampleReliefBindless2DLevel0(
    uint texIdx,
    uint samplerIdx,
    float2 uv,
    bool uniformHandles) {
    uint safeSmp = min(samplerIdx, 15u);
    if (uniformHandles) {
        return g_BindlessTextures2D[texIdx].SampleLevel(g_BindlessSamplers[safeSmp], uv, 0.0);
    }
    return g_BindlessTextures2D[NonUniformResourceIndex(texIdx)].SampleLevel(
        g_BindlessSamplers[NonUniformResourceIndex(safeSmp)], uv, 0.0);
}

bool KiteEvaluateParallaxOcclusionBindless(
    uint texIdx,
    uint samplerIdx,
    bool uniformHandles,
    bool decodeOrmAlpha,
    uint minSteps,
    uint maxSteps,
    float heightScale,
    float refPlane,
    float2 uv0,
    float2 uvDX,
    float2 uvDY,
    float3 viewDirWS,
    float3 geomNWS,
    float4 tangentWS,
    float3 sunDirWS,
    float selfShadowStrength,
    out float2 outUV,
    out float outParallaxDepth,
    out float outShadowFactor) {
    outUV = uv0;
    outParallaxDepth = 0.0;
    outShadowFactor = 1.0;

    float2 baseUV, parallaxDir;
    uint steps;
    float activeFade;
    float3 T, B, geomN;
    if (!KiteSetupParallaxRayBounded(
            uv0, uvDX, uvDY, heightScale, refPlane, minSteps, maxSteps, viewDirWS, geomNWS, tangentWS,
            baseUV, parallaxDir, steps, activeFade, T, B, geomN)) {
        return false;
    }

    if (decodeOrmAlpha) {
        float a0 = KiteSampleReliefBindless2DGrad(texIdx, samplerIdx, baseUV, uvDX, uvDY, uniformHandles).a;
        float a1 = KiteSampleReliefBindless2DGrad(texIdx, samplerIdx, baseUV + parallaxDir, uvDX, uvDY, uniformHandles).a;
        if (max(a0, a1) >= KITE_ORM_ALPHA_HEIGHT_SENTINEL) {
            return false;
        }
    }

    float layerDepth = 1.0 / float(steps);
    float2 deltaUV = parallaxDir * layerDepth;
    float2 curUV = baseUV;
    float curRayD = 0.0;
    float curMapD = 1.0 - KiteDecodeReliefHeightSample(
        KiteSampleReliefBindless2DGrad(texIdx, samplerIdx, curUV, uvDX, uvDY, uniformHandles), decodeOrmAlpha);
    float prevMapD = curMapD;

    [loop] for (uint i = 0u; i < steps; ++i) {
        if (curRayD >= curMapD) break;
        prevMapD = curMapD;
        curUV += deltaUV;
        curRayD += layerDepth;
        curMapD = 1.0 - KiteDecodeReliefHeightSample(
            KiteSampleReliefBindless2DGrad(texIdx, samplerIdx, curUV, uvDX, uvDY, uniformHandles), decodeOrmAlpha);
    }

    KiteFinalizeParallaxHit(curUV, deltaUV, curRayD, curMapD, prevMapD, layerDepth, outUV, outParallaxDepth);

    float2 lightDeltaUV;
    float startHeight, effShadowStr;
    if (KiteSetupParallaxShadowRay(
            outParallaxDepth, heightScale, selfShadowStrength, activeFade, sunDirWS, T, B, geomN,
            lightDeltaUV, startHeight, effShadowStr)) {
        uint shadowTaps = KiteComputeParallaxShadowTapCount(lightDeltaUV, uvDX, uvDY);
        if (shadowTaps > 0u) {
            float maxOcc = 0.0;
            float invTaps = 1.0 / float(shadowTaps);
            [loop] for (uint sk = 1u; sk <= shadowTaps; ++sk) {
                float fracStep = float(sk) * invTaps;
                float tapH = KiteDecodeReliefHeightSample(
                    KiteSampleReliefBindless2DGrad(texIdx, samplerIdx, outUV + lightDeltaUV * fracStep, uvDX, uvDY, uniformHandles),
                    decodeOrmAlpha);
                float rayH = lerp(startHeight, 1.0, fracStep);
                maxOcc = max(maxOcc, saturate((tapH - rayH) * 3.5) * saturate(1.15 - fracStep * 0.6));
            }
            outShadowFactor = lerp(1.0, 1.0 - maxOcc, effShadowStr);
        }
    }
    return true;
}
#endif // KITE_RELIEF_ENABLE_BINDLESS_HELPERS

// Shared Terrain World-XZ Parallax & Grazing Softening Setup
void KiteComputeTerrainLayerPOMSetup(
    float3 worldPos,
    float3 camPos,
    float3 geomNWS,
    float tilingScale,
    out float2 outPomDeltaUV,
    out float outPomFade,
    out float outGrazingNormMul) {
    float3 geomN = KiteParallaxSafeNormalize(geomNWS, float3(0.0, 1.0, 0.0));
    float3 viewW = KiteParallaxSafeNormalize(camPos - worldPos, geomN);
    float camDist = length(camPos - worldPos);
    float3 pomT = KiteParallaxSafeNormalize(float3(1.0, 0.0, 0.0) - geomN * geomN.x, float3(1.0, 0.0, 0.0));
    float3 pomB = KiteParallaxSafeNormalize(float3(0.0, 0.0, 1.0) - geomN * geomN.z, float3(0.0, 0.0, 1.0));
    float geomNdotV = saturate(dot(geomN, viewW));
    outGrazingNormMul = KiteComputeGrazingNormalMul(geomN, viewW);
    outPomFade = (1.0 - smoothstep(10.0, 22.0, camDist)) * smoothstep(0.03, 0.22, geomNdotV);
    float2 pomRayUV = -float2(dot(viewW, pomT), dot(viewW, pomB)) / max(geomNdotV, 0.26);
    float safeScale = max(1e-4, tilingScale);
    outPomDeltaUV = pomRayUV * (min(0.068, 0.048 * (safeScale / 0.25)) * outPomFade);
}

// Unified Terrain Texture2DArray POM + Self-Shadow trace (compute-safe SampleLevel)
bool KiteEvaluateTerrainArrayLayerPOMBounded(
    Texture2DArray<float4> ormArray,
    SamplerState smp,
    float2 uvBase,
    float2 uvDX,
    float2 uvDY,
    float layerF,
    float2 pomDeltaUV,
    float pomFade,
    float3 geomNWS,
    float3 sunDirWS,
    float selfShadowStrength,
    out float2 outUVOffset,
    out float outSurfaceHeight,
    out float outShadowFactor) {
    outUVOffset = float2(0.0, 0.0);
    outSurfaceHeight = 0.5;
    outShadowFactor = 1.0;

    if (pomFade <= 0.01 || dot(pomDeltaUV, pomDeltaUV) <= 1e-8) {
        return false;
    }

    float projPx = KiteComputeProjectedParallaxPixels(pomDeltaUV, uvDX, uvDY);
    if (projPx < 0.25) {
        return false;
    }
    float projFade = smoothstep(0.25, 1.0, projPx);
    pomDeltaUV *= projFade;
    pomFade *= projFade;
    uint maxSteps = clamp(uint(ceil(projPx * 1.5)), 2u, 8u);

    float2 tapStart = uvBase - pomDeltaUV * 0.5;
    float a0 = ormArray.SampleLevel(smp, float3(tapStart, layerF), 0.0).a;
    float a1 = ormArray.SampleLevel(smp, float3(tapStart + pomDeltaUV, layerF), 0.0).a;
    if (max(a0, a1) >= KITE_ORM_ALPHA_HEIGHT_SENTINEL) {
        return false;
    }

    float prevH = KiteDecodeORMAlphaHeight(a0);
    float prevT = 0.0;
    float curT = 0.0;
    float curRayH = 1.0;
    float curSurfH = prevH;
    float invSteps = 1.0 / float(maxSteps);
    if (prevH < 0.999) {
        [loop] for (uint stepIdx = 1u; stepIdx <= maxSteps; ++stepIdx) {
            curT = float(stepIdx) * invSteps;
            curRayH = 1.0 - curT;
            curSurfH = KiteDecodeORMAlphaHeight(
                ormArray.SampleLevel(smp, float3(tapStart + pomDeltaUV * curT, layerF), 0.0).a);
            if (curSurfH >= curRayH) break;
            prevT = curT;
            prevH = curSurfH;
        }
    }
    float prevRayH = 1.0 - prevT;
    float afterD = curSurfH - curRayH;
    float beforeD = prevH - prevRayH;
    float denom = afterD - beforeD;
    float fracHit = (abs(denom) > 1e-5) ? saturate(afterD / denom) : 0.5;
    float hitT = lerp(curT, prevT, fracHit);
    outUVOffset = pomDeltaUV * (hitT - 0.5);
    outSurfaceHeight = saturate(1.0 - hitT);

    float effShadow = saturate(selfShadowStrength) * pomFade;
    if (effShadow > 1e-4 && outSurfaceHeight < 0.995 && dot(sunDirWS, geomNWS) > 0.0) {
        float3 geomN = KiteParallaxSafeNormalize(geomNWS, float3(0.0, 1.0, 0.0));
        float3 pomT = KiteParallaxSafeNormalize(float3(1.0, 0.0, 0.0) - geomN * geomN.x, float3(1.0, 0.0, 0.0));
        float3 pomB = KiteParallaxSafeNormalize(float3(0.0, 0.0, 1.0) - geomN * geomN.z, float3(0.0, 0.0, 1.0));
        float3 safeL = KiteParallaxSafeNormalize(sunDirWS, float3(0.0, 1.0, 0.0));
        float3 lightTS = float3(dot(safeL, pomT), dot(safeL, pomB), dot(safeL, geomN));
        effShadow *= smoothstep(0.02, 0.18, lightTS.z);
        if (effShadow > 1e-4) {
            float pomMag = length(pomDeltaUV);
            float2 lightUVDelta = (lightTS.xy / max(lightTS.z, 0.10)) * pomMag * max(1.0 - outSurfaceHeight, 0.10);
            uint shadowTaps = KiteComputeParallaxShadowTapCount(lightUVDelta, uvDX, uvDY);
            if (shadowTaps > 0u) {
                float2 hitUV = uvBase + outUVOffset;
                float maxOcc = 0.0;
                float invShadow = 1.0 / float(shadowTaps);
                [loop] for (uint sk = 1u; sk <= shadowTaps; ++sk) {
                    float f = float(sk) * invShadow;
                    float sH = KiteDecodeORMAlphaHeight(
                        ormArray.SampleLevel(smp, float3(hitUV + lightUVDelta * f, layerF), 0.0).a);
                    float rayH = lerp(outSurfaceHeight, 1.0, f);
                    maxOcc = max(maxOcc, saturate((sH - rayH) * 3.5) * saturate(1.15 - f * 0.6));
                }
                outShadowFactor = lerp(1.0, 1.0 - maxOcc, effShadow);
            }
        }
    }
    return true;
}

bool KiteEvaluateTerrainArrayLayerPOM(
    Texture2DArray<float4> ormArray,
    SamplerState smp,
    float2 uvBase,
    float layerF,
    float2 pomDeltaUV,
    float pomFade,
    float3 geomNWS,
    float3 sunDirWS,
    float selfShadowStrength,
    out float2 outUVOffset,
    out float outSurfaceHeight,
    out float outShadowFactor) {
    outUVOffset = float2(0.0, 0.0);
    outSurfaceHeight = 0.5;
    outShadowFactor = 1.0;

    if (pomFade <= 0.01 || dot(pomDeltaUV, pomDeltaUV) <= 1e-8) {
        return false;
    }

    float2 tapStart = uvBase - pomDeltaUV * 0.5;
    float a0 = ormArray.SampleLevel(smp, float3(tapStart, layerF), 0.0).a;
    float a1 = ormArray.SampleLevel(smp, float3(tapStart + pomDeltaUV, layerF), 0.0).a;
    if (max(a0, a1) >= KITE_ORM_ALPHA_HEIGHT_SENTINEL) {
        return false;
    }

    float prevH = KiteDecodeORMAlphaHeight(a0);
    float prevT = 0.0;
    float curT = 0.0;
    float curRayH = 1.0;
    float curSurfH = prevH;
    if (prevH < 0.999) {
        [loop] for (uint stepIdx = 1u; stepIdx <= 8u; ++stepIdx) {
            curT = float(stepIdx) * 0.125;
            curRayH = 1.0 - curT;
            curSurfH = KiteDecodeORMAlphaHeight(
                ormArray.SampleLevel(smp, float3(tapStart + pomDeltaUV * curT, layerF), 0.0).a);
            if (curSurfH >= curRayH) break;
            prevT = curT;
            prevH = curSurfH;
        }
    }
    float prevRayH = 1.0 - prevT;
    float afterD = curSurfH - curRayH;
    float beforeD = prevH - prevRayH;
    float denom = afterD - beforeD;
    float fracHit = (abs(denom) > 1e-5) ? saturate(afterD / denom) : 0.5;
    float hitT = lerp(curT, prevT, fracHit);
    outUVOffset = pomDeltaUV * (hitT - 0.5);
    outSurfaceHeight = saturate(1.0 - hitT);

    float effShadow = saturate(selfShadowStrength) * pomFade;
    if (effShadow > 1e-4 && outSurfaceHeight < 0.995) {
        float3 geomN = KiteParallaxSafeNormalize(geomNWS, float3(0.0, 1.0, 0.0));
        float3 pomT = KiteParallaxSafeNormalize(float3(1.0, 0.0, 0.0) - geomN * geomN.x, float3(1.0, 0.0, 0.0));
        float3 pomB = KiteParallaxSafeNormalize(float3(0.0, 0.0, 1.0) - geomN * geomN.z, float3(0.0, 0.0, 1.0));
        float3 safeL = KiteParallaxSafeNormalize(sunDirWS, float3(0.0, 1.0, 0.0));
        float3 lightTS = float3(dot(safeL, pomT), dot(safeL, pomB), dot(safeL, geomN));
        effShadow *= smoothstep(0.02, 0.18, lightTS.z);
        if (effShadow > 1e-4) {
            float pomMag = length(pomDeltaUV);
            float2 lightUVDelta = (lightTS.xy / max(lightTS.z, 0.10)) * pomMag * max(1.0 - outSurfaceHeight, 0.10);
            float2 hitUV = uvBase + outUVOffset;
            float maxOcc = 0.0;
            [unroll] for (uint sk = 1u; sk <= 4u; ++sk) {
                float f = float(sk) * 0.25;
                float sH = KiteDecodeORMAlphaHeight(
                    ormArray.SampleLevel(smp, float3(hitUV + lightUVDelta * f, layerF), 0.0).a);
                float rayH = lerp(outSurfaceHeight, 1.0, f);
                maxOcc = max(maxOcc, saturate((sH - rayH) * 3.5) * (1.0 - float(sk - 1u) * 0.15));
            }
            outShadowFactor = lerp(1.0, 1.0 - maxOcc, effShadow);
        }
    }
    return true;
}

// Legacy alias retained only for compatibility; packed terrain-atlas flag now lives in PackedReliefMeta bit 28.
#define KITE_RELIEF_EXTRA_TERRAIN_ATLAS_BIT 1u

// Unpack TessellationFadeStart / FadeEnd encoded as 16-bit 4-fractional-bit meters (`* 16`).
// `0u` defaults to 12.0 m -> 24.0 m; `0xFFFFu` disables distance fade.
inline void KiteUnpackTessellationFade(uint packedFade, out float outStart, out float outEnd) {
    if (packedFade == 0u) {
        outStart = 12.0;
        outEnd = 24.0;
        return;
    }
    const uint lo = packedFade & 0xFFFFu;
    const uint hi = (packedFade >> 16u) & 0xFFFFu;
    if (hi == 0xFFFFu) {
        outStart = 1e6;
        outEnd = 1e6;
        return;
    }
    outStart = float(lo) * (1.0 / 16.0);
    outEnd = max(outStart, float(hi) * (1.0 / 16.0));
}

inline float KiteComputeTessellationFadeWeight(float3 wp, float3 camPos, uint packedFade) {
    float fadeStart, fadeEnd;
    KiteUnpackTessellationFade(packedFade, fadeStart, fadeEnd);
    if (fadeEnd <= 1e-4 || fadeStart >= 1e5) {
        return 1.0;
    }
    const float dist = length(wp - camPos);
    if (dist <= fadeStart) return 1.0;
    if (dist >= fadeEnd) return 0.0;
    return 1.0 - smoothstep(fadeStart, fadeEnd, dist);
}

inline float KiteEvaluateTessellationHeightSample(float4 sampleVal, bool decodeOrmAlpha, float dispCenter) {
    if (!decodeOrmAlpha) {
        return saturate(sampleVal.r);
    }
    return KiteDecodeORMAlphaHeightOr(sampleVal.a, dispCenter);
}

inline float3 KiteComputeHeightDerivedNormalTS_Tex2D(
    Texture2D tex,
    SamplerState smp,
    float2 uv,
    bool decodeOrmAlpha,
    float slopeScale) {
    uint w = 0u, h = 0u;
    tex.GetDimensions(w, h);
    const float texW = max(float(w), 64.0);
    const float texH = max(float(h), 64.0);
    const float du = 1.0 / texW;
    const float dv = 1.0 / texH;
    const float hR = KiteEvaluateTessellationHeightSample(tex.SampleLevel(smp, uv + float2(du, 0.0), 0.0), decodeOrmAlpha, 0.5);
    const float hL = KiteEvaluateTessellationHeightSample(tex.SampleLevel(smp, uv - float2(du, 0.0), 0.0), decodeOrmAlpha, 0.5);
    const float hU = KiteEvaluateTessellationHeightSample(tex.SampleLevel(smp, uv + float2(0.0, dv), 0.0), decodeOrmAlpha, 0.5);
    const float hD = KiteEvaluateTessellationHeightSample(tex.SampleLevel(smp, uv - float2(0.0, dv), 0.0), decodeOrmAlpha, 0.5);
    const float scale = clamp(slopeScale, 0.05, 8.0) * 6.0;
    return normalize(float3(-(hR - hL) * scale, -(hU - hD) * scale, 1.0));
}

#ifdef KITE_RELIEF_ENABLE_BINDLESS_HELPERS
inline float3 KiteComputeHeightDerivedNormalTS_Bindless(
    uint texIdx,
    uint samplerIdx,
    bool uniformHandles,
    float2 uv,
    bool decodeOrmAlpha,
    float slopeScale) {
    uint w = 0u, h = 0u;
    if (uniformHandles) {
        g_BindlessTextures2D[texIdx].GetDimensions(w, h);
    } else {
        g_BindlessTextures2D[NonUniformResourceIndex(texIdx)].GetDimensions(w, h);
    }
    const float texW = max(float(w), 64.0);
    const float texH = max(float(h), 64.0);
    const float du = 1.0 / texW;
    const float dv = 1.0 / texH;
    const float hR = KiteEvaluateTessellationHeightSample(
        KiteSampleReliefBindless2DLevel0(texIdx, samplerIdx, uv + float2(du, 0.0), uniformHandles), decodeOrmAlpha, 0.5);
    const float hL = KiteEvaluateTessellationHeightSample(
        KiteSampleReliefBindless2DLevel0(texIdx, samplerIdx, uv - float2(du, 0.0), uniformHandles), decodeOrmAlpha, 0.5);
    const float hU = KiteEvaluateTessellationHeightSample(
        KiteSampleReliefBindless2DLevel0(texIdx, samplerIdx, uv + float2(0.0, dv), uniformHandles), decodeOrmAlpha, 0.5);
    const float hD = KiteEvaluateTessellationHeightSample(
        KiteSampleReliefBindless2DLevel0(texIdx, samplerIdx, uv - float2(0.0, dv), uniformHandles), decodeOrmAlpha, 0.5);
    const float scale = clamp(slopeScale, 0.05, 8.0) * 6.0;
    return normalize(float3(-(hR - hL) * scale, -(hU - hD) * scale, 1.0));
}
#endif

// Reversed Z contracts with distance. A fixed 5e-4 bias can allow a
// background triangle to overwrite a closer forward surface. Keep the
// conservative displaced bound only for reconstructed micro-triangles.
inline bool KiteBehindDepthOwner(float referenceZ, float sceneZ, bool displaced) {
    const float epsilon = displaced ? 5e-4 : max(1e-6, abs(sceneZ) * 1e-4);
    return referenceZ < sceneZ - epsilon;
}

// M51-C1: Displaced Nanite tessellation micro-triangles write true displaced reversed-Z
// depths into SceneDepth while Visibility evaluate computes depth on the un-displaced base
// triangle; bound the closest possible displaced position toward the camera before rejecting.
inline float KiteAdjustDepthOwnerRefForTessellation(
    float baseDepthZO,
    float3 approxWorldPos,
    float3 cameraPos,
    float4x4 viewProj,
    uint reliefMeta,
    float dispMag) {
    if (!KiteReliefWantsTessellation(reliefMeta) || dispMag <= 1e-6) {
        return baseDepthZO;
    }
    const float3 toCam = cameraPos - approxWorldPos;
    const float lenSq = dot(toCam, toCam);
    const float3 dir = (lenSq > 1e-10) ? (toCam * rsqrt(lenSq)) : float3(0.0, 1.0, 0.0);
    const float4 clipNear = mul(viewProj, float4(approxWorldPos + dir * (dispMag * 1.35), 1.0));
    if (clipNear.w > 1e-6) {
        return max(baseDepthZO, saturate(clipNear.z / clipNear.w));
    }
    return 1.0;
}

// Reconstructs the displaced world position from SceneDepth + InvViewProj and projects it
// orthogonally onto the undisplaced triangle plane with [0, 1] simplex barycentric clamping
// so grazing/displaced Nanite silhouette pixels shade cleanly without NaN or UV blowup.
inline void KiteProjectDisplacedPointOntoTriangle(
    float2 pixelCenter,
    float2 viewportSize,
    float sceneDepth,
    float4x4 invViewProj,
    float3 wPos0,
    float3 wPos1,
    float3 wPos2,
    out float3 outWorldPos,
    out float3 outLambda,
    out float3 outDLambdaDX,
    out float3 outDLambdaDY) {
    float2 invVP = 1.0 / max(viewportSize, float2(1.0, 1.0));
    float2 ndc = float2(pixelCenter.x * invVP.x * 2.0 - 1.0, 1.0 - pixelCenter.y * invVP.y * 2.0);
    float4 wpClip = mul(invViewProj, float4(ndc, sceneDepth, 1.0));
    float wpW = (abs(wpClip.w) > 1e-6) ? wpClip.w : (wpClip.w < 0.0 ? -1e-6 : 1e-6);
    outWorldPos = wpClip.xyz / wpW;

    float3 e1 = wPos1 - wPos0;
    float3 e2 = wPos2 - wPos0;
    float d11 = dot(e1, e1);
    float d12 = dot(e1, e2);
    float d22 = dot(e2, e2);
    float det = d11 * d22 - d12 * d12;
    if (abs(det) <= 1e-10) {
        outLambda = float3(1.0, 0.0, 0.0);
        outDLambdaDX = float3(0.0, 0.0, 0.0);
        outDLambdaDY = float3(0.0, 0.0, 0.0);
        return;
    }
    float invDet = 1.0 / det;
    float3 rel = outWorldPos - wPos0;
    float r1 = dot(rel, e1);
    float r2 = dot(rel, e2);
    float l1 = (r1 * d22 - r2 * d12) * invDet;
    float l2 = (d11 * r2 - d12 * r1) * invDet;
    float3 rawL = float3(1.0 - l1 - l2, l1, l2);
    float3 cL = max(rawL, 0.0);
    float cSum = cL.x + cL.y + cL.z;
    outLambda = (cSum > 1e-6) ? (cL / cSum) : float3(1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0);

    float2 ndcX = float2((pixelCenter.x + 1.0) * invVP.x * 2.0 - 1.0, ndc.y);
    float2 ndcY = float2(ndc.x, 1.0 - (pixelCenter.y + 1.0) * invVP.y * 2.0);
    float4 wpClipX = mul(invViewProj, float4(ndcX, sceneDepth, 1.0));
    float4 wpClipY = mul(invViewProj, float4(ndcY, sceneDepth, 1.0));
    float wpWX = (abs(wpClipX.w) > 1e-6) ? wpClipX.w : (wpClipX.w < 0.0 ? -1e-6 : 1e-6);
    float wpWY = (abs(wpClipY.w) > 1e-6) ? wpClipY.w : (wpClipY.w < 0.0 ? -1e-6 : 1e-6);
    float3 dpDx = (wpClipX.xyz / wpWX) - outWorldPos;
    float3 dpDy = (wpClipY.xyz / wpWY) - outWorldPos;

    float rx1 = dot(dpDx, e1);
    float rx2 = dot(dpDx, e2);
    float dx1 = (rx1 * d22 - rx2 * d12) * invDet;
    float dx2 = (d11 * rx2 - d12 * rx1) * invDet;
    outDLambdaDX = clamp(float3(-dx1 - dx2, dx1, dx2), float3(-1.0, -1.0, -1.0), float3(1.0, 1.0, 1.0));

    float ry1 = dot(dpDy, e1);
    float ry2 = dot(dpDy, e2);
    float dy1 = (ry1 * d22 - ry2 * d12) * invDet;
    float dy2 = (d11 * ry2 - d12 * ry1) * invDet;
    outDLambdaDY = clamp(float3(-dy1 - dy2, dy1, dy2), float3(-1.0, -1.0, -1.0), float3(1.0, 1.0, 1.0));
}

#endif // KITE_SURFACE_PARALLAX_COMMON_INCLUDED
