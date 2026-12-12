#ifndef KITE_WIND_COMMON_HLSLI
#define KITE_WIND_COMMON_HLSLI

#define KITE_MAX_RENDER_WIND_ZONES 16
#define KITE_MAX_MATERIAL_COLLECTIONS 4

struct KiteMaterialCollectionGPU
{
    float4 Scalars[8];
    float4 Vectors[32];
};

struct KiteWindZoneGPU
{
    float4 WorldPosAndRadius;
    float4 WorldDirAndStrength;
    float4 HalfExtentsAndTurb;
    float GustFrequency;
    float GustAmplitude;
    uint PackedFlags; // bits 0..1=Shape, 2..3=Mode, 4..5=Falloff
    uint AffectLayerMask;
};

cbuffer EngineWind : register(b12, space0)
{
    float4 g_WindGlobalDirAndSpeed;
    float4 g_WindGlobalGustAndTurb;
    uint   g_WindEnabled;
    uint   g_WindZoneCount;
    float  g_WindSimTime;
    float  g_WindPad0;
    KiteWindZoneGPU g_WindZones[KITE_MAX_RENDER_WIND_ZONES];
    float4 g_GrassBendOriginAndInvCov;
    uint4  g_GrassBendBindlessMeta;
    KiteMaterialCollectionGPU g_MaterialCollections[KITE_MAX_MATERIAL_COLLECTIONS];
};

float3 KiteWindSafeNormalize(float3 v, float3 fallback)
{
    float lenSq = dot(v, v);
    if (lenSq <= 1e-8)
    {
        return fallback;
    }
    return v * rsqrt(lenSq);
}

float KiteComputeAnalyticGust(float tSec, float gustFreq)
{
    if (gustFreq <= 0.0)
    {
        return 0.0;
    }
    float phase = tSec * gustFreq * 6.28318530718;
    float envelope = sin(phase + sin(phase * 0.37) * 0.5);
    return 0.5 + 0.5 * envelope;
}

float3 KiteComputeAnalyticTurbulence(float3 worldPos, float3 dir, float tSec, float freq)
{
    if (freq <= 0.0)
    {
        return float3(0.0, 0.0, 0.0);
    }
    float t = tSec * freq;
    float3 p = worldPos * 0.35 + dir * (t * 1.7);
    return float3(
        sin(p.y * 1.9 + p.z * 1.3 + t * 2.1),
        sin(p.z * 2.3 - p.x * 1.1 + t * 1.7) * 0.25,
        cos(p.x * 1.7 + p.y * 1.5 - t * 2.3)
    );
}

float KiteComputeWindZoneWeight(KiteWindZoneGPU zone, float3 worldPos)
{
    float3 delta = worldPos - zone.WorldPosAndRadius.xyz;
    uint shape = zone.PackedFlags & 3u;
    uint falloff = (zone.PackedFlags >> 4u) & 3u;

    float normalizedDist = 0.0;
    if (shape == 0u) // Directional
    {
        normalizedDist = 0.0;
    }
    else if (shape == 1u) // Spherical
    {
        float r = max(zone.WorldPosAndRadius.w, 1e-3);
        float d = length(delta);
        if (d > r)
        {
            return 0.0;
        }
        normalizedDist = d / r;
    }
    else // Box
    {
        float3 he = max(abs(zone.HalfExtentsAndTurb.xyz), float3(1e-3, 1e-3, 1e-3));
        float3 ad = abs(delta) / he;
        float m = max(ad.x, max(ad.y, ad.z));
        if (m > 1.0)
        {
            return 0.0;
        }
        normalizedDist = m;
    }

    if (falloff == 0u)
    {
        return 1.0;
    }
    if (falloff == 1u)
    {
        return saturate(1.0 - normalizedDist);
    }
    float inv = 1.0 / (1.0 + normalizedDist * normalizedDist * 8.0);
    float edgeTaper = saturate(1.0 - normalizedDist * normalizedDist);
    return inv * edgeTaper;
}

float3 KiteSampleEngineWindWithMask(float3 worldPos, float evalTime, uint layerMask)
{
    float3 totalVel = float3(0.0, 0.0, 0.0);

    if (g_WindEnabled != 0u)
    {
        float3 dir = KiteWindSafeNormalize(g_WindGlobalDirAndSpeed.xyz, float3(1.0, 0.0, 0.0));
        float gust = KiteComputeAnalyticGust(evalTime, g_WindGlobalGustAndTurb.y) * g_WindGlobalGustAndTurb.x;
        float3 turb = KiteComputeAnalyticTurbulence(worldPos, dir, evalTime, g_WindGlobalGustAndTurb.w) * g_WindGlobalGustAndTurb.z;
        totalVel += dir * (g_WindGlobalDirAndSpeed.w + gust) + turb;
    }

    uint zoneCount = min(g_WindZoneCount, (uint)KITE_MAX_RENDER_WIND_ZONES);
    for (uint i = 0u; i < zoneCount; ++i)
    {
        KiteWindZoneGPU zone = g_WindZones[i];
        if ((zone.AffectLayerMask & layerMask) == 0u)
        {
            continue;
        }
        float weight = KiteComputeWindZoneWeight(zone, worldPos);
        if (weight <= 1e-5)
        {
            continue;
        }

        float3 zDir = KiteWindSafeNormalize(zone.WorldDirAndStrength.xyz, float3(1.0, 0.0, 0.0));
        float gust = 1.0 + KiteComputeAnalyticGust(evalTime, zone.GustFrequency) * zone.GustAmplitude;
        float3 turb = KiteComputeAnalyticTurbulence(worldPos, zDir, evalTime, 1.0) * zone.HalfExtentsAndTurb.w;
        uint mode = (zone.PackedFlags >> 2u) & 3u;

        if (mode == 2u) // Vortex
        {
            float3 axis = KiteWindSafeNormalize(zDir, float3(0.0, 1.0, 0.0));
            float3 radial = worldPos - zone.WorldPosAndRadius.xyz;
            float3 axialProj = axis * dot(radial, axis);
            float3 planar = radial - axialProj;
            float3 tangent = KiteWindSafeNormalize(cross(axis, planar), float3(1.0, 0.0, 0.0));
            float3 zoneVel = (tangent * (zone.WorldDirAndStrength.w * gust) + turb) * weight;
            totalVel += zoneVel;
        }
        else
        {
            float3 zoneVel = (zDir * (zone.WorldDirAndStrength.w * gust) + turb) * weight;
            if (mode == 1u) // Override
            {
                totalVel = lerp(totalVel, zoneVel, weight);
            }
            else // Additive
            {
                totalVel += zoneVel;
            }
        }
    }

    return totalVel;
}

float3 KiteSampleEngineWind(float3 worldPos, float evalTime)
{
    return KiteSampleEngineWindWithMask(worldPos, evalTime, 0xFFFFFFFFu);
}

float2 KiteComputeGrassBendUV(float3 worldPos)
{
    return (worldPos.xz - g_GrassBendOriginAndInvCov.xy) * g_GrassBendOriginAndInvCov.z;
}

float2 KiteSampleGrassBendTexture(Texture2D bendTex, SamplerState linearSampler, float3 worldPos)
{
    if (g_GrassBendOriginAndInvCov.w <= 0.5 || g_GrassBendBindlessMeta.x == 0xFFFFFFFFu) {
        return float2(0.0, 0.0);
    }
    const float2 uv = KiteComputeGrassBendUV(worldPos);
    if (any(uv < 0.0) || any(uv > 1.0)) {
        return float2(0.0, 0.0);
    }
    const float2 edgeDist = min(uv, 1.0 - uv);
    const float edgeFade = smoothstep(0.0, 0.05, min(edgeDist.x, edgeDist.y));
    return bendTex.SampleLevel(linearSampler, uv, 0.0).xy * edgeFade;
}

float KiteEvaluateShorelineWetness(float3 worldPos)
{
    uint packed = asuint(g_WindPad0);
    if (packed == 0u) {
        return 0.0;
    }
    float waterY = (float(packed & 0xFFFFu) - 32768.0) * (1.0 / 16.0);
    float wetHeight = float(packed >> 16u) * (1.0 / 256.0);
    float waveRunup = 0.05 * sin(worldPos.x * 0.65 + worldPos.z * 0.45 + g_WindSimTime * 1.9);
    float dy = worldPos.y - waterY - waveRunup;
    if (dy <= 0.0) {
        return 1.0;
    }
    return saturate(1.0 - smoothstep(0.0, max(wetHeight, 0.05), dy));
}

float KiteSampleMaterialCollectionScalar(uint slotIdx, uint paramIdx)
{
    uint safeSlot = min(slotIdx, KITE_MAX_MATERIAL_COLLECTIONS - 1u);
    uint safeParam = min(paramIdx, 31u);
    return g_MaterialCollections[safeSlot].Scalars[safeParam >> 2u][safeParam & 3u];
}

float4 KiteSampleMaterialCollectionVector(uint slotIdx, uint paramIdx)
{
    uint safeSlot = min(slotIdx, KITE_MAX_MATERIAL_COLLECTIONS - 1u);
    uint safeParam = min(paramIdx, 31u);
    return g_MaterialCollections[safeSlot].Vectors[safeParam];
}

#endif
