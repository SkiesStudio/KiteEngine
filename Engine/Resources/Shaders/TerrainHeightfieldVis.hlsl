// TerrainHeightfieldVis.hlsl — M49-B1.1 GPU Heightfield Clipmap Visibility & Material Resolve
// Dual-compiled HLSL 2021 (DXIL SM 6.0 & Vulkan 1.3 SPIR-V).
// Root signatures strictly <= 64 DWORDs (<= 14 DWORDs per stage).

#include "TerrainHeightfieldCommon.hlsli"
#include "SurfaceParallaxCommon.hlsli"

cbuffer TerrainClipmapCB : register(b0, space0) {
    TerrainClipmapConstants u_Terrain;
};

#if defined(__spirv__)
[[vk::push_constant]]
TerrainRingPushConstants u_RingPush;
#else
cbuffer TerrainRingPushCB : register(b1, space0) {
    TerrainRingPushConstants u_RingPush;
};
#endif

SamplerState g_LinearClamp : register(s0, space1);
SamplerState g_PointClamp  : register(s1, space1);
SamplerState g_AnisoWrap   : register(s2, space1);

// space1: Terrain heightmap, hole mask, deform grid & splat/material arrays
Texture2D<float>        g_HeightmapAtlas : register(t0, space1);
Texture2D<float>        g_HoleMask       : register(t1, space1);
Texture2D<float2>       g_DeformGrid     : register(t2, space1);
Texture2D<float4>       g_Splat0Atlas    : register(t3, space1);
Texture2D<float4>       g_Splat1Atlas    : register(t4, space1);
Texture2DArray<float4>  g_AlbedoArray    : register(t5, space1);
Texture2DArray<float4>  g_NormalArray    : register(t6, space1);
Texture2DArray<float4>  g_ORMArray       : register(t7, space1);

// space2: Compute VisBuffer + Depth input and GBuffer0..3 + Receiver outputs for CSTerrainMaterialEval
Texture2D<uint>   g_VisBufferSRV : register(t0, space2);
Texture2D<float>  g_SceneDepthSRV : register(t1, space2);
Texture2D<uint>   g_PrevCorrSRV  : register(t2, space2);

#if defined(__spirv__)
[[vk::image_format("rgba8")]]
#endif
RWTexture2D<float4> out_GBuffer0               : register(u3, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_GBuffer1               : register(u4, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_GBuffer2               : register(u5, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_GBuffer3               : register(u6, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_ReceiverNormal         : register(u7, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_ReceiverMaterial       : register(u8, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_ReceiverMotionValidity : register(u9, space2);
#if defined(__spirv__)
[[vk::image_format("r32ui")]]
#endif
RWTexture2D<uint>   out_CorrespondenceID       : register(u10, space2);

struct VSInput {
    float3 Position : POSITION;
    float3 Normal   : NORMAL;
    float4 Tangent  : TANGENT;
    float2 TexCoord : TEXCOORD0;
    float4 Color    : COLOR0;
};

struct VSOutput {
    float4 PositionCS : SV_Position;
    float2 WorldRelXZ : TEXCOORD0;
    float  Geomorph   : TEXCOORD1;
    nointerpolation uint RingIndex : TEXCOORD2;
};

VSOutput VSMain(VSInput input) {
    // input.Position.xz is ring-local unit coordinates [-1, 1] scaled in ring units.
    // input.Normal.y > 0 flags outer-edge downward skirt vertices to close ring LOD transitions.
    float2 worldRelXZ = u_RingPush.RingOriginRelXZ + input.Position.xz * u_RingPush.RingExtentMeters;
    float2 clampedRelXZ = clamp(
        worldRelXZ,
        u_Terrain.AtlasOriginAndInvSpanXZ.xy,
        u_Terrain.AtlasOriginAndInvSpanXZ.xy + u_Terrain.AtlasSpanAndTexelXZ.xy);

    // Distance to ring center for smooth L_inf geomorphing into outer ring grid.
    float2 dCam = abs(clampedRelXZ - u_Terrain.CameraPosAndBaseCell.xy);
    float dMax = max(dCam.x, dCam.y);
    float morph = smoothstep(
        u_RingPush.GeomorphStartMeters,
        max(u_RingPush.GeomorphStartMeters + 0.01, u_RingPush.GeomorphEndMeters),
        dMax);

    float mudUnused = 0.0;
    float hFine = KiteSampleTerrainWorldY(
        g_HeightmapAtlas, g_DeformGrid, g_LinearClamp, clampedRelXZ, u_Terrain, mudUnused);

    // Coarse grid vertex snap for seamless ring transition morph
    float coarseStep = u_RingPush.RingCellMeters * 2.0;
    float2 coarseXZ = floor((clampedRelXZ - u_RingPush.RingOriginRelXZ) / coarseStep + 0.5) * coarseStep
                    + u_RingPush.RingOriginRelXZ;
    float hCoarse = KiteSampleTerrainWorldY(
        g_HeightmapAtlas, g_DeformGrid, g_LinearClamp, coarseXZ, u_Terrain, mudUnused);

    float worldY = lerp(hFine, hCoarse, morph * saturate(input.Color.r));
    if (input.Normal.y < -0.5) {
        worldY -= max(2.0, u_RingPush.RingCellMeters * 1.5);
    }

    float3 relWorldPos = float3(clampedRelXZ.x, worldY, clampedRelXZ.y);
    VSOutput o;
    o.PositionCS = mul(u_Terrain.ViewProj, float4(relWorldPos, 1.0));
    o.WorldRelXZ = clampedRelXZ;
    o.Geomorph   = morph;
    o.RingIndex  = u_RingPush.RingIndex;
    return o;
}

void CheckHoleDiscard(float2 relXZ) {
    if ((u_Terrain.FlagsAndCounts.x & KITE_TERRAIN_CLIPMAP_FLAG_HAS_HOLES) != 0u) {
        float2 uv01 = saturate((relXZ - u_Terrain.AtlasOriginAndInvSpanXZ.xy) * u_Terrain.AtlasOriginAndInvSpanXZ.zw);
        float2 atlasDims = 1.0 / max(u_Terrain.AtlasSpanAndTexelXZ.zw, float2(1e-6, 1e-6));
        float2 quadMax = max(float2(0.0, 0.0), atlasDims - 2.0);
        float2 quadCoord = min(floor(uv01 * max(float2(1.0, 1.0), atlasDims - 1.0)), quadMax);
        float2 holeUV = (quadCoord + 0.5) * u_Terrain.AtlasSpanAndTexelXZ.zw;
        if (g_HoleMask.SampleLevel(g_PointClamp, holeUV, 0.0).r > 0.5) {
            discard;
        }
    }
}

uint PSMainVis(VSOutput input) : SV_Target0 {
    CheckHoleDiscard(input.WorldRelXZ);
    return KiteEncodeTerrainVisID(uint(u_Terrain.WetnessAndMeta.z), input.RingIndex);
}

void EvaluateTerrainSurfaceData(
    float2 relXZ,
    float worldY,
    uint ringIdx,
    out float3 outAlbedo,
    out float3 outNormalWS,
    out float3 outGeomN,
    out float  outRoughness,
    out float  outMetallic,
    out float  outAO)
{
    uint flags = u_Terrain.FlagsAndCounts.x;
    uint layerCount = clamp(u_Terrain.FlagsAndCounts.z, 1u, 8u);
    float normalStep = max(u_Terrain.HeightAndSpacing.w, u_Terrain.CameraPosAndBaseCell.w * exp2(float(ringIdx)));
    float3 geomN = KiteComputeTerrainNormalFiniteDiff(
        g_HeightmapAtlas, g_DeformGrid, g_LinearClamp, relXZ, normalStep, u_Terrain);
    outGeomN = geomN;

    float2 def = KiteSampleTerrainDeform(
        g_DeformGrid, g_LinearClamp, relXZ, u_Terrain.DeformOriginAndInvSpan, flags);
    float mudScorch = saturate(def.y);

    float2 atlasUV = KiteTerrainWorldXZToAtlasUV(relXZ, u_Terrain.AtlasOriginAndInvSpanXZ, u_Terrain.AtlasSpanAndTexelXZ);
    float slope = 1.0 - saturate(geomN.y);

    // 1. Sample 8-layer splat weights (with slope procedural fallback when no splatmap uploaded)
    float w[8];
    if ((flags & KITE_TERRAIN_CLIPMAP_FLAG_HAS_SPLAT) != 0u) {
        float4 sw0 = g_Splat0Atlas.SampleLevel(g_LinearClamp, atlasUV, 0.0);
        float4 sw1 = ((flags & KITE_TERRAIN_CLIPMAP_FLAG_HAS_SPLAT1) != 0u)
            ? g_Splat1Atlas.SampleLevel(g_LinearClamp, atlasUV, 0.0)
            : float4(0.0, 0.0, 0.0, 0.0);
        w[0] = sw0.x;
        w[1] = (layerCount > 1u) ? sw0.y : 0.0;
        w[2] = (layerCount > 2u) ? sw0.z : 0.0;
        w[3] = (layerCount > 3u) ? sw0.w : 0.0;
        w[4] = (layerCount > 4u) ? sw1.x : 0.0;
        w[5] = (layerCount > 5u) ? sw1.y : 0.0;
        w[6] = (layerCount > 6u) ? sw1.z : 0.0;
        w[7] = (layerCount > 7u) ? sw1.w : 0.0;
    } else {
        [unroll] for (uint bi = 0u; bi < 8u; ++bi) {
            w[bi] = 0.0;
        }
        float steepW = smoothstep(0.18, 0.55, slope);
        if (layerCount >= 3u) {
            float midW = smoothstep(0.08, 0.25, slope) * (1.0 - steepW);
            w[0] = max(0.0, 1.0 - midW - steepW);
            w[1] = midW;
            w[2] = steepW;
        } else if (layerCount == 2u) {
            w[0] = 1.0 - steepW;
            w[1] = steepW;
        } else {
            w[0] = 1.0;
        }
    }

    // 2. Top-4 sparse active layer selection & normalization (matches TerrainSplatBlend)
    uint topIdx[4] = { 0u, 0u, 0u, 0u };
    float topW[4] = { 0.0, 0.0, 0.0, 0.0 };
    [unroll] for (uint li = 0u; li < 8u; ++li) {
        float wi = w[li];
        if (wi > topW[0]) {
            topW[3] = topW[2]; topIdx[3] = topIdx[2];
            topW[2] = topW[1]; topIdx[2] = topIdx[1];
            topW[1] = topW[0]; topIdx[1] = topIdx[0];
            topW[0] = wi;      topIdx[0] = li;
        } else if (wi > topW[1]) {
            topW[3] = topW[2]; topIdx[3] = topIdx[2];
            topW[2] = topW[1]; topIdx[2] = topIdx[1];
            topW[1] = wi;      topIdx[1] = li;
        } else if (wi > topW[2]) {
            topW[3] = topW[2]; topIdx[3] = topIdx[2];
            topW[2] = wi;      topIdx[2] = li;
        } else if (wi > topW[3]) {
            topW[3] = wi;      topIdx[3] = li;
        }
    }
    float wSum = topW[0] + topW[1] + topW[2] + topW[3];
    if (wSum <= 1e-5) {
        topIdx[0] = 0u;
        topW[0] = 1.0;
        wSum = 1.0;
    }
    float invSum = 1.0 / wSum;
    topW[0] *= invSum;
    topW[1] *= invSum;
    topW[2] *= invSum;
    topW[3] *= invSum;

    // Intersect neighboring view rays with the local tangent plane. This also works
    // in the compute path at primitive edges where a neighbor may belong to a rock.
    float3 surface = float3(relXZ.x, worldY, relXZ.y);
    float4 clip = mul(u_Terrain.ViewProj, float4(surface, 1.0));
    float4 stepX = mul(u_Terrain.InvViewProj, float4(2.0 * u_Terrain.ViewportSize.z * clip.w, 0, 0, 0));
    float4 stepY = mul(u_Terrain.InvViewProj, float4(0, -2.0 * u_Terrain.ViewportSize.w * clip.w, 0, 0));
    float3 dX = stepX.xyz - surface * stepX.w;
    float3 dY = stepY.xyz - surface * stepY.w;
    float3 toEye = KiteParallaxSafeNormalize(u_Terrain.CameraPosAndBaseCell.xyz - surface, geomN);
    float cosView = dot(geomN, toEye);
    float3 ray = toEye / (cosView < 0 ? min(cosView, -0.025) : max(cosView, 0.025));
    dX -= ray * dot(dX, geomN);
    dY -= ray * dot(dY, geomN);

    // 3. LWC-stable world tiling + far macro blend + slope triplanar weights
    float ltile[8] = {
        u_Terrain.LayerTiling0.x, u_Terrain.LayerTiling0.y, u_Terrain.LayerTiling0.z, u_Terrain.LayerTiling0.w,
        u_Terrain.LayerTiling1.x, u_Terrain.LayerTiling1.y, u_Terrain.LayerTiling1.z, u_Terrain.LayerTiling1.w
    };
    float2 lwcXZ = relXZ + u_Terrain.LWCOriginWrap.xy;
    float3 worldRel3 = surface;
    float3 worldLwc3 = float3(lwcXZ.x, worldY, lwcXZ.y);
    float camDist = length(u_Terrain.CameraPosAndBaseCell.xyz - worldRel3);
    float farBlend = saturate((camDist - u_Terrain.MaterialParams.y) / max(1.0, u_Terrain.MaterialParams.z - u_Terrain.MaterialParams.y));
    float3 absN = abs(geomN);
    bool useTri = ((1.0 - absN.y) > 0.28);
    float3 triW = pow(max(absN, float3(1e-4, 1e-4, 1e-4)), 4.0);
    triW /= max(1e-5, triW.x + triW.y + triW.z);

    static const float3 kFallbackPalette[8] = {
        float3(0.24, 0.34, 0.16), // 0 Grass
        float3(0.30, 0.23, 0.16), // 1 Dirt
        float3(0.32, 0.30, 0.28), // 2 Rock
        float3(0.84, 0.87, 0.91), // 3 Snow
        float3(0.36, 0.35, 0.33), // 4 Gravel
        float3(0.58, 0.50, 0.36), // 5 Sand
        float3(0.25, 0.23, 0.22), // 6 Cliff
        float3(0.18, 0.29, 0.14)  // 7 Moss
    };

    float3 albL[4];
    float3 nrmL[4];
    float4 ormL[4];
    float maxH = -1e6;
    const bool hasAlbArr = (flags & KITE_TERRAIN_CLIPMAP_FLAG_HAS_ALBEDO_ARR) != 0u;
    const bool hasNrmArr = (flags & KITE_TERRAIN_CLIPMAP_FLAG_HAS_NORMAL_ARR) != 0u;
    const bool hasOrmArr = (flags & KITE_TERRAIN_CLIPMAP_FLAG_HAS_ORM_ARR) != 0u;

    float3 sunDirWS = KiteParallaxSafeNormalize(u_Terrain.SunDirAndIntensity.xyz, float3(0.45, 0.85, 0.25));
    float3 viewW = toEye;

    [unroll] for (int k = 0; k < 4; ++k) {
        albL[k] = float3(0.0, 0.0, 0.0);
        nrmL[k] = float3(0.0, 0.0, 1.0);
        ormL[k] = float4(1.0, 0.80, 0.0, 0.5);
        if (topW[k] <= 0.001) continue;

        uint li2 = topIdx[k];
        float layerF = float(li2);
        float ts = max(1e-4, ltile[li2]);
        float fs = max(1e-4, u_Terrain.MaterialParams.x);
        float2 uvNear = worldLwc3.xz * ts;
        float2 uvFar  = worldLwc3.xz * fs;
        float2 uvTriX = worldLwc3.zy * ts;
        float2 uvTriZ = worldLwc3.xy * ts;

        float2 layerPomDeltaUV = float2(0.0, 0.0);
        float layerPomFade = 0.0;
        float grazingNormMul = 1.0;
        KiteComputeTerrainLayerPOMSetup(
            worldRel3, u_Terrain.CameraPosAndBaseCell.xyz, geomN, ts,
            layerPomDeltaUV, layerPomFade, grazingNormMul);

        float2 pomUVOffset = float2(0.0, 0.0);
        float layerHitH = 0.5;
        float layerShadow = 1.0;
        bool layerPomOk = false;
        if (hasOrmArr && topW[k] > 0.05 && layerPomFade > 0.01) {
            layerPomOk = KiteEvaluateTerrainArrayLayerPOMBounded(
                g_ORMArray, g_AnisoWrap, uvNear, dX.xz * ts, dY.xz * ts, layerF,
                layerPomDeltaUV, layerPomFade, geomN, sunDirWS, 0.65,
                pomUVOffset, layerHitH, layerShadow);
            if (layerPomOk) {
                uvNear += pomUVOffset;
            }
        }

        float3 aS = hasAlbArr
            ? g_AlbedoArray.SampleGrad(g_AnisoWrap, float3(uvNear, layerF), dX.xz * ts, dY.xz * ts).rgb
            : kFallbackPalette[li2 & 7u];
        float3 nTS = float3(0.0, 0.0, 1.0);
        if (hasNrmArr) {
            float2 nXY = (g_NormalArray.SampleGrad(g_AnisoWrap, float3(uvNear, layerF), dX.xz * ts, dY.xz * ts).xy * 2.0 - 1.0) * grazingNormMul;
            float nz = sqrt(saturate(1.0 - dot(nXY, nXY)));
            nTS = normalize(float3(nXY, max(nz, 1e-4)));
        }
        float4 oS = hasOrmArr
            ? g_ORMArray.SampleGrad(g_AnisoWrap, float3(uvNear, layerF), dX.xz * ts, dY.xz * ts)
            : float4(1.0, 0.80, 0.0, 0.5);
        if (layerPomOk) {
            // The trace already applies strength and distance fade.
            oS.r *= layerShadow;
        }

        if (hasAlbArr && farBlend > 0.01) {
            float3 aF = g_AlbedoArray.SampleGrad(g_AnisoWrap, float3(uvFar, layerF), dX.xz * fs, dY.xz * fs).rgb;
            aS = lerp(aS, aF, farBlend * 0.65);
            if (hasNrmArr) {
                float2 nFxy = g_NormalArray.SampleGrad(g_AnisoWrap, float3(uvFar, layerF), dX.xz * fs, dY.xz * fs).xy * 2.0 - 1.0;
                float nFz = sqrt(saturate(1.0 - dot(nFxy, nFxy)));
                float3 nTF = normalize(float3(nFxy, max(nFz, 1e-4)));
                nTS = normalize(lerp(nTS, nTF, farBlend * 0.65));
            }
            if (hasOrmArr) {
                float4 oF = g_ORMArray.SampleGrad(g_AnisoWrap, float3(uvFar, layerF), dX.xz * fs, dY.xz * fs);
                oS = lerp(oS, oF, farBlend * 0.65);
            }
        }

        if (hasAlbArr && useTri) {
            float3 ax = g_AlbedoArray.SampleGrad(g_AnisoWrap, float3(uvTriX, layerF), dX.zy * ts, dY.zy * ts).rgb;
            float3 az = g_AlbedoArray.SampleGrad(g_AnisoWrap, float3(uvTriZ, layerF), dX.xy * ts, dY.xy * ts).rgb;
            aS = ax * triW.x + aS * triW.y + az * triW.z;
            if (hasNrmArr) {
                float2 nxRaw = g_NormalArray.SampleGrad(g_AnisoWrap, float3(uvTriX, layerF), dX.zy * ts, dY.zy * ts).xy * 2.0 - 1.0;
                float2 nzRaw = g_NormalArray.SampleGrad(g_AnisoWrap, float3(uvTriZ, layerF), dX.xy * ts, dY.xy * ts).xy * 2.0 - 1.0;
                float3 nxN = normalize(float3(nxRaw, max(sqrt(saturate(1.0 - dot(nxRaw, nxRaw))), 1e-4)));
                float3 nzN = normalize(float3(nzRaw, max(sqrt(saturate(1.0 - dot(nzRaw, nzRaw))), 1e-4)));
                float3 rnmT = nTS + float3(0.0, 0.0, 1.0);
                float3 rnmSide = normalize(lerp(nxN, nzN, triW.z / max(1e-4, triW.x + triW.z)));
                float3 rnmU = rnmSide * float3(-1.0, -1.0, 1.0);
                float3 rnmRes = normalize(rnmT * dot(rnmT, rnmU) / max(rnmT.z, 1e-4) - rnmU);
                nTS = normalize(lerp(rnmRes, nTS, triW.y));
            }
            if (hasOrmArr) {
                float4 ox = g_ORMArray.SampleGrad(g_AnisoWrap, float3(uvTriX, layerF), dX.zy * ts, dY.zy * ts);
                float4 oz = g_ORMArray.SampleGrad(g_AnisoWrap, float3(uvTriZ, layerF), dX.xy * ts, dY.xy * ts);
                oS = ox * triW.x + oS * triW.y + oz * triW.z;
            }
        }

        albL[k] = aS;
        nrmL[k] = nTS;
        ormL[k] = oS;
        maxH = max(maxH, oS.a);
    }

    // 4. Height-contrast final blend matching TerrainSplatBlend
    float hb[4];
    float hbSum = 0.0;
    const float hc = 0.25;
    [unroll] for (int j = 0; j < 4; ++j) {
        hb[j] = (topW[j] > 0.001)
            ? max(topW[j] + (ormL[j].a - maxH) * hc, 1e-4 * topW[j])
            : 0.0;
        hbSum += hb[j];
    }
    float invHb = (hbSum > 1e-6) ? (1.0 / hbSum) : 1.0;
    float3 blendedAlbedo = float3(0.0, 0.0, 0.0);
    float3 blendedNrmTS  = float3(0.0, 0.0, 0.0);
    float  blendedAO     = 0.0;
    float  blendedRough  = 0.0;
    float  blendedMetal  = 0.0;
    [unroll] for (int m = 0; m < 4; ++m) {
        float bw = hb[m] * invHb;
        blendedAlbedo += albL[m] * bw;
        blendedNrmTS  += nrmL[m] * bw;
        blendedAO     += ormL[m].r * bw;
        blendedRough  += ormL[m].g * bw;
        blendedMetal  += ormL[m].b * bw;
    }
    float nLenSq = dot(blendedNrmTS, blendedNrmTS);
    blendedNrmTS = (nLenSq > 1e-8) ? (blendedNrmTS * rsqrt(nLenSq)) : float3(0.0, 0.0, 1.0);

    // 5. Transform tangent-space normal into world space via terrain TBN frame
    float3 rawT = float3(geomN.y, -geomN.x, 0.0);
    float3 T = (dot(rawT, rawT) > 1e-8) ? normalize(rawT) : float3(1.0, 0.0, 0.0);
    float3 B = cross(geomN, T);
    outNormalWS = normalize(mul(blendedNrmTS, float3x3(T, B, geomN)));

    // 6. Apply real-time deformation disturbance (crater scorch / extruded vehicle mud tracks)
    float isDepressed = saturate(-def.x * 3.0);
    float3 scorchCol = lerp(float3(0.14, 0.11, 0.075), float3(0.055, 0.052, 0.048), isDepressed);
    float3 mudCol = float3(0.10, 0.078, 0.055);
    float3 deformAlbedo = lerp(scorchCol, mudCol, saturate(1.0 - isDepressed * 0.5));
    outAlbedo    = lerp(blendedAlbedo, deformAlbedo, mudScorch * 0.78);
    float targetDeformRough = lerp(0.86, 0.24, isDepressed * 0.65);
    outRoughness = lerp(clamp(blendedRough, 0.04, 1.0), targetDeformRough, mudScorch * 0.72);
    outMetallic  = saturate(blendedMetal);
    outAO        = saturate(blendedAO * (1.0 - mudScorch * 0.28));
    outNormalWS  = KiteEvaluateGrazingNormalSoftening(outNormalWS, geomN, viewW);

    // 7. MF_WetnessPuddle + ForwardPBR shoreline & below-waterline crater pooling parity
    if ((flags & KITE_TERRAIN_CLIPMAP_FLAG_HAS_WETNESS) != 0u && u_Terrain.WetnessAndMeta.x > 0.001) {
        float waterY = u_Terrain.PrevOriginShiftAndWaterY.w;
        float wetBand = max(u_Terrain.WetnessAndMeta.x, 0.05);
        float timeSec = u_Terrain.MaterialParams.w;
        float runupWave = 0.06 * sin(lwcXZ.x * 0.65 + lwcXZ.y * 0.45 + timeSec * 1.9);
        float wetBandTop = waterY + wetBand + runupWave;
        if (worldY <= wetBandTop) {
            float heightAbove = max(0.0, worldY - waterY);
            float craterPoolBoost = (def.x < -0.15 && worldY <= waterY)
                ? smoothstep(-0.15, -0.45, def.x) : 0.0;
            float wetMask = max(1.0 - smoothstep(0.0, wetBand, heightAbove), craterPoolBoost);
            outAlbedo *= lerp(1.0, 0.45, wetMask * saturate(1.0 - outMetallic));
            float poolRough = (craterPoolBoost > 0.25) ? 0.035 : 0.06;
            outRoughness = lerp(outRoughness, min(outRoughness, poolRough), wetMask * 0.92);
            outNormalWS = normalize(lerp(outNormalWS, geomN, max(wetMask * 0.45, craterPoolBoost * 0.75)));
        }
    }

    // Debug visualizations if requested
    if (u_Terrain.FlagsAndCounts.w == 1u) {
        // HeightmapAtlas heat ramp
        float hNorm = saturate((worldY - u_Terrain.HeightAndSpacing.x - u_Terrain.HeightAndSpacing.y) /
                               max(1e-3, u_Terrain.HeightAndSpacing.z - u_Terrain.HeightAndSpacing.y));
        outAlbedo = float3(hNorm, 0.35 + 0.5 * (1.0 - hNorm), 1.0 - hNorm);
    } else if (u_Terrain.FlagsAndCounts.w == 2u) {
        // Clipmap LOD ring colors
        static const float3 kRingColors[8] = {
            float3(0.15, 0.85, 0.20), float3(0.45, 0.90, 0.15), float3(0.95, 0.85, 0.15), float3(0.95, 0.50, 0.12),
            float3(0.92, 0.20, 0.20), float3(0.75, 0.20, 0.88), float3(0.22, 0.45, 0.95), float3(0.20, 0.85, 0.90)
        };
        outAlbedo = kRingColors[ringIdx & 7u];
    } else if (u_Terrain.FlagsAndCounts.w == 3u) {
        // DeformDelta heatmap
        float dNeg = saturate(-def.x * 2.0);
        float dPos = saturate(def.x * 4.0);
        outAlbedo = float3(dNeg, 0.15 + dPos * 0.75, 0.2 + mudScorch * 0.6);
    } else if (u_Terrain.FlagsAndCounts.w == 4u) {
        outAlbedo = lerp(float3(0.15, 0.20, 0.25), float3(0.90, 0.42, 0.08), mudScorch);
    } else if (u_Terrain.FlagsAndCounts.w == 5u) {
        // StagingRingUtilization heat ramp + atlas tile page boundaries
        float util = saturate(u_Terrain.LWCOriginWrap.z);
        float2 uvAtlas = KiteTerrainWorldXZToAtlasUV(relXZ, u_Terrain.AtlasOriginAndInvSpanXZ, u_Terrain.AtlasSpanAndTexelXZ);
        float2 pageCell = abs(frac(uvAtlas * 8.0) - 0.5);
        float border = smoothstep(0.46, 0.495, max(pageCell.x, pageCell.y));
        float3 baseRamp = lerp(float3(0.10, 0.62, 0.28), float3(0.95, 0.58, 0.10), saturate(util * 2.0));
        baseRamp = lerp(baseRamp, float3(0.95, 0.14, 0.12), saturate((util - 0.5) * 2.0));
        outAlbedo = lerp(baseRamp, float3(0.92, 0.94, 0.98), border * 0.65);
    }
}

float4 PSMainForward(VSOutput input) : SV_Target0 {
    CheckHoleDiscard(input.WorldRelXZ);
    float mudUnused = 0.0;
    float worldY = KiteSampleTerrainWorldY(
        g_HeightmapAtlas, g_DeformGrid, g_LinearClamp, input.WorldRelXZ, u_Terrain, mudUnused);

    float3 albedo, nrmWS, geomN;
    float roughness, metallic, ao;
    EvaluateTerrainSurfaceData(input.WorldRelXZ, worldY, input.RingIndex, albedo, nrmWS, geomN, roughness, metallic, ao);
    float3 V = KiteParallaxSafeNormalize(u_Terrain.CameraPosAndBaseCell.xyz - float3(input.WorldRelXZ.x, worldY, input.WorldRelXZ.y), geomN);
    nrmWS = KiteClampShadingNormalToView(nrmWS, V, geomN);

    float3 sunDir = normalize(max(abs(u_Terrain.SunDirAndIntensity.xyz), float3(0.0, 0.001, 0.0)) *
                              sign(u_Terrain.SunDirAndIntensity.xyz + float3(0.0, 1e-5, 0.0)));
    float nDotL = saturate(dot(nrmWS, sunDir));
    float3 direct = albedo * (u_Terrain.SunColorAndAmbient.rgb * (nDotL * u_Terrain.SunDirAndIntensity.w / 3.14159265));
    float3 skyAmb = albedo * (u_Terrain.SunColorAndAmbient.w * ao * (0.65 + 0.35 * saturate(nrmWS.y)));
    return float4(direct + skyAmb, 1.0);
}

[numthreads(8, 8, 1)]
void CSTerrainMaterialEval(uint3 dtid : SV_DispatchThreadID) {
    uint width = uint(u_Terrain.ViewportSize.x);
    uint height = uint(u_Terrain.ViewportSize.y);
    if (dtid.x >= width || dtid.y >= height) {
        return;
    }

    int2 px = int2(dtid.xy);
    uint packedVisID = g_VisBufferSRV.Load(int3(px, 0));
    if ((packedVisID & KITE_VIS_TERRAIN_CLIPMAP_TAG) == 0u) {
        return;
    }

    float depthZO = g_SceneDepthSRV.Load(int3(px, 0));
    if (depthZO <= 0.0 || depthZO >= 1.0) {
        return;
    }

    float2 uv = (float2(px) + 0.5) * u_Terrain.ViewportSize.zw;
    float2 ndcXY = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 worldH = mul(u_Terrain.InvViewProj, float4(ndcXY, depthZO, 1.0));
    float3 worldPos = worldH.xyz / (abs(worldH.w) > 1e-6 ? worldH.w : 1e-6);

    uint clipSlot = (packedVisID >> 16u) & 0xFFu;
    uint ringIdx  = (packedVisID >> 12u) & 0xFu;

    float3 albedo, nrmWS, geomN;
    float roughness, metallic, ao;
    EvaluateTerrainSurfaceData(worldPos.xz, worldPos.y, ringIdx, albedo, nrmWS, geomN, roughness, metallic, ao);

    float3 camPos = u_Terrain.CameraPosAndBaseCell.xyz;
    float3 V = normalize(camPos - worldPos);
    nrmWS = KiteClampShadingNormalToView(nrmWS, V, geomN);

    out_GBuffer0[px] = float4(saturate(albedo), saturate(ao));
    out_GBuffer1[px] = float4(KiteOctEncodeNormal(nrmWS), clamp(roughness, 0.04, 1.0), saturate(metallic));
    out_GBuffer2[px] = float4(0.0, 0.0, 0.0, KitePackGBufferShadingMeta(KITE_VIS_SHADING_MODEL_STANDARD_PBR, KITE_VIS_GBUFFER_FLAG_HAS_REFLECTION));
    out_GBuffer3[px] = float4(0.0, 0.0, 0.0, 0.0);

    if (u_Terrain.WetnessAndMeta.w > 0.5) {
        out_ReceiverNormal[px] = float4(nrmWS, 1.0);
        out_ReceiverMaterial[px] = float4(roughness, metallic, ao, 1.0);
        uint corrID = KiteComputeTerrainCorrespondenceID(clipSlot);
        out_CorrespondenceID[px] = corrID;

        float3 prevRelWorldPos = worldPos + u_Terrain.PrevOriginShiftAndWaterY.xyz;
        float4 currClip = mul(u_Terrain.UnjitteredViewProj, float4(worldPos, 1.0));
        float4 prevClip = mul(u_Terrain.PrevUnjitteredViewProj, float4(prevRelWorldPos, 1.0));
        float2 currUV = float2((currClip.x / max(currClip.w, 1e-6)) * 0.5 + 0.5,
                               0.5 - (currClip.y / max(currClip.w, 1e-6)) * 0.5);
        float2 prevUV = float2((prevClip.x / max(prevClip.w, 1e-6)) * 0.5 + 0.5,
                               0.5 - (prevClip.y / max(prevClip.w, 1e-6)) * 0.5);
        float2 motion = prevUV - currUV;
        int2 prevPx = clamp(int2(floor(prevUV * float2(width, height))), int2(0, 0), int2(int(width) - 1, int(height) - 1));
        uint prevCorr = g_PrevCorrSRV.Load(int3(prevPx, 0));
        float validity = (prevCorr == corrID) ? 1.0 : 0.0;
        float prevDepth = (prevClip.w > 1e-6) ? saturate(prevClip.z / prevClip.w) : -1.0;
        out_ReceiverMotionValidity[px] = float4(motion, validity, (prevDepth >= 0.0) ? prevDepth : -0.5);
    }
}
