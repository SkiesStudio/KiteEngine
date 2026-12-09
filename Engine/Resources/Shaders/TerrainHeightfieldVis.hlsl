// TerrainHeightfieldVis.hlsl — M49-B1.1 GPU Heightfield Clipmap Visibility & Material Resolve
// Dual-compiled HLSL 2021 (DXIL SM 6.0 & Vulkan 1.3 SPIR-V).
// Root signatures strictly <= 64 DWORDs (<= 14 DWORDs per stage).

#include "TerrainHeightfieldCommon.hlsli"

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
        float2 uv = KiteTerrainWorldXZToAtlasUV(relXZ, u_Terrain.AtlasOriginAndInvSpanXZ, u_Terrain.AtlasSpanAndTexelXZ);
        if (g_HoleMask.SampleLevel(g_PointClamp, uv, 0.0).r > 0.5) {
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
    out float  outRoughness,
    out float  outMetallic,
    out float  outAO)
{
    float normalStep = max(u_Terrain.HeightAndSpacing.w, u_Terrain.CameraPosAndBaseCell.w * exp2(float(ringIdx)));
    outNormalWS = KiteComputeTerrainNormalFiniteDiff(
        g_HeightmapAtlas, g_DeformGrid, g_LinearClamp, relXZ, normalStep, u_Terrain);

    float2 def = KiteSampleTerrainDeform(
        g_DeformGrid, g_LinearClamp, relXZ, u_Terrain.DeformOriginAndInvSpan, u_Terrain.FlagsAndCounts.x);
    float mudScorch = saturate(def.y);

    // Base procedural albedo + normal slope fallback (full splat/ORM layers arrive in Wave 1 Commit 5).
    float slope = 1.0 - saturate(outNormalWS.y);
    float3 grassCol = float3(0.24, 0.34, 0.16);
    float3 rockCol  = float3(0.32, 0.30, 0.28);
    outAlbedo = lerp(grassCol, rockCol, smoothstep(0.18, 0.55, slope));

    if ((u_Terrain.FlagsAndCounts.x & KITE_TERRAIN_CLIPMAP_FLAG_HAS_ALBEDO_ARR) != 0u) {
        float2 texUV = relXZ * 0.25;
        float3 arrSample0 = g_AlbedoArray.SampleLevel(g_AnisoWrap, float3(texUV, 0.0), 0.0).rgb;
        float3 arrSample1 = g_AlbedoArray.SampleLevel(g_AnisoWrap, float3(texUV, min(1.0, max(0.0, float(u_Terrain.FlagsAndCounts.z) - 1.0))), 0.0).rgb;
        outAlbedo = lerp(arrSample0, arrSample1, smoothstep(0.2, 0.6, slope));
    }

    // Apply deformation disturbance (crater scorch / extruded vehicle mud tracks)
    float3 mudScorchCol = (def.x < -0.05) ? float3(0.09, 0.08, 0.07) : float3(0.16, 0.12, 0.08);
    outAlbedo = lerp(outAlbedo, mudScorchCol, mudScorch * 0.78);
    outRoughness = lerp(0.84, 0.42, mudScorch * 0.7);
    outMetallic = 0.0;
    outAO = saturate(1.0 - mudScorch * 0.25);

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
    }
}

float4 PSMainForward(VSOutput input) : SV_Target0 {
    CheckHoleDiscard(input.WorldRelXZ);
    float mudUnused = 0.0;
    float worldY = KiteSampleTerrainWorldY(
        g_HeightmapAtlas, g_DeformGrid, g_LinearClamp, input.WorldRelXZ, u_Terrain, mudUnused);

    float3 albedo, nrmWS;
    float roughness, metallic, ao;
    EvaluateTerrainSurfaceData(input.WorldRelXZ, worldY, input.RingIndex, albedo, nrmWS, roughness, metallic, ao);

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

    float3 albedo, nrmWS;
    float roughness, metallic, ao;
    EvaluateTerrainSurfaceData(worldPos.xz, worldPos.y, ringIdx, albedo, nrmWS, roughness, metallic, ao);

    float3 camPos = u_Terrain.CameraPosAndBaseCell.xyz;
    float3 V = normalize(camPos - worldPos);
    if (dot(nrmWS, V) < 0.0) {
        nrmWS = -nrmWS;
    }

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
