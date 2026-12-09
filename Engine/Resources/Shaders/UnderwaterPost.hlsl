// Half-Submerged Lens Meniscus Split-Line, Underwater Volumetric Absorption, God-Rays & Snell's Window
#define KITE_WATER_CUSTOM_CBUFFER 1
#include "WaterCommon.hlsli"

cbuffer UnderwaterPostConstants : register(b0, space0)
{
    float4x4 u_UWInvViewProj;
    float4   u_UWCameraPosAndWaterY;     // xyz = relCamPos, w = primaryWaterY
    float4   u_UWWaveParams0;            // x = swellAmp, y = swellWavelength, z = steepness, w = choppiness
    float4   u_UWWaveParams1;            // x = windCoupling, y = windDirDeg, z = octaves, w = flowSpeed
    float4   u_UWWindAndTiming;          // xy = windXZ, z = timeSec, w = submergedMode (0=auto split, 1=force full underwater)
    float4   u_UWAbsorptionAndTurbidity; // rgb = absorptionRGB, w = turbidity
    float4   u_UWScatterAndGodRay;       // rgb = scatterRGB, w = godRayStrength
    float4   u_UWSunDirAndIntensity;     // xyz = sunDir, w = sunIntensity
    float4   u_UWSunColorAndIOR;         // rgb = sunColor, w = IOR (1.333)
    float4   u_UWScreenSize;             // xy = width, height, zw = 1/width, 1/height
    float4   u_UWWavePhase0;
    float4   u_UWWavePhase1;
    float4   u_UWPad0;                   // x = DebugViewMode (6 = UnderwaterMask)
};

Texture2D<float4> g_SceneColorInput : register(t0, space1);
Texture2D<float>  g_SceneDepthInput : register(t1, space1);
Texture2D<float4> g_WaterFFTDisp    : register(t2, space1);
Texture2D<float4> g_SkyViewLUT      : register(t3, space1);
SamplerState      g_LinearClamp     : register(s0, space1);
SamplerState      g_PointClamp      : register(s1, space1);

struct VSUnderwaterOut
{
    float4 PosCS : SV_Position;
    float2 UV    : TEXCOORD0;
};

VSUnderwaterOut VSUnderwaterMain(uint vertexId : SV_VertexID)
{
    VSUnderwaterOut o;
    float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    o.UV = uv;
    o.PosCS = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

float EvaluateUnderwaterGodRays(float3 camPos, float3 rayDir, float maxDist, float waterY, float3 sunDir, float timeSec)
{
    float sunFactor = smoothstep(-0.05, 0.35, sunDir.y);
    if (sunFactor <= 0.001) return 0.0;

    float accum = 0.0;
    float stepDist = min(maxDist, 32.0) * (1.0 / 8.0);
    float3 p = camPos + rayDir * (stepDist * 0.5);
    [unroll]
    for (int s = 0; s < 8; ++s)
    {
        float dWater = max(0.0, waterY - p.y);
        float2 causticXZ = p.xz - (sunDir.xz / max(sunDir.y, 0.25)) * dWater;
        float shaft = sin(causticXZ.x * 0.95 + timeSec * 1.1) * cos(causticXZ.y * 0.85 - timeSec * 0.85);
        float beam = pow(saturate(shaft * 0.5 + 0.5), 2.5);
        float atten = exp(-dWater * 0.14);
        accum += beam * atten * (1.0 / 8.0);
        p += rayDir * stepDist;
    }
    float forwardScatter = pow(saturate(dot(rayDir, sunDir)), 4.0);
    return accum * sunFactor * (0.45 + 1.35 * forwardScatter);
}

float4 PSUnderwaterMain(VSUnderwaterOut i) : SV_Target
{
    float4 baseCol = g_SceneColorInput.SampleLevel(g_LinearClamp, i.UV, 0.0);

    // Reconstruct near-plane world position (Reversed-Z near plane is z_ndc = 1.0)
    float2 ndcXY = i.UV * float2(2.0, -2.0) + float2(-1.0, 1.0);
    float4 nearWpH = mul(u_UWInvViewProj, float4(ndcXY, 1.0, 1.0));
    float3 nearWorld = nearWpH.xyz / max(nearWpH.w, 1e-6);

    float4 farWpH = mul(u_UWInvViewProj, float4(ndcXY, 0.001, 1.0));
    float3 farWorld = farWpH.xyz / max(farWpH.w, 1e-6);
    float3 rayDir = normalize(farWorld - nearWorld);

    float simTime = u_UWWindAndTiming.z;
    KiteWaterGerstnerResult gNear = KiteEvaluateWaterGerstnerExplicit(
        u_UWWaveParams0, u_UWWaveParams1, u_UWWindAndTiming.xy,
        uint(clamp(u_UWWaveParams1.z, 1.0, 8.0)),
        u_UWWavePhase0, u_UWWavePhase1, nearWorld.xz, simTime, 1.0);
    float waterHeightNear = u_UWCameraPosAndWaterY.w + gNear.Displacement.y;

    float signedH = (u_UWWindAndTiming.w > 0.5) ? -1.0 : (nearWorld.y - waterHeightNear);
    float meniscusHalfBand = 0.018;

    // Debug view 6: Underwater Mask & Snell TIR Cone overlay
    if (u_UWPad0.x > 5.5)
    {
        float isSubmerged = (signedH <= meniscusHalfBand) ? 1.0 : 0.0;
        float isMeniscus = (abs(signedH) <= meniscusHalfBand) ? 1.0 : 0.0;
        float ior = max(u_UWSunColorAndIOR.w, 1.333);
        float cosCrit = sqrt(max(0.0, 1.0 - 1.0 / (ior * ior)));
        float cosTheta = saturate(dot(rayDir, float3(0.0, 1.0, 0.0)));
        float tirCone = (rayDir.y > 0.02 && cosTheta < cosCrit) ? 1.0 : 0.0;
        float3 maskCol = isSubmerged * float3(0.05, 0.45, 0.92) + tirCone * float3(0.85, 0.35, 0.05);
        maskCol = lerp(maskCol, float3(0.1, 0.95, 0.85), isMeniscus);
        return float4(lerp(baseCol.rgb, maskCol, 0.72), baseCol.a);
    }

    // Early out above meniscus split line
    if (signedH > meniscusHalfBand && u_UWCameraPosAndWaterY.y > waterHeightNear + 0.02)
    {
        return baseCol;
    }

    if (signedH > meniscusHalfBand)
    {
        return baseCol;
    }

    // Read scene depth and reconstruct world travel distance inside water
    float rawDepth = g_SceneDepthInput.SampleLevel(g_PointClamp, i.UV, 0.0);
    float sceneDist = 140.0;
    if (rawDepth > 1e-6)
    {
        float4 hitH = mul(u_UWInvViewProj, float4(ndcXY, rawDepth, 1.0));
        float3 hitW = hitH.xyz / max(hitH.w, 1e-6);
        sceneDist = clamp(length(hitW - nearWorld), 0.15, 160.0);
    }

    // Subtle underwater optical wobble
    float2 wobble = float2(
        sin(i.UV.y * 28.0 + simTime * 2.6),
        cos(i.UV.x * 24.0 - simTime * 2.1)
    ) * (0.0022 * smoothstep(0.0, meniscusHalfBand * 2.5, -signedH + meniscusHalfBand));
    float3 uwScene = g_SceneColorInput.SampleLevel(g_LinearClamp, saturate(i.UV + wobble), 0.0).rgb;

    // Exponential Beer-Lambert absorption + turbidity inscattering
    float3 absorb = max(u_UWAbsorptionAndTurbidity.rgb, float3(0.04, 0.02, 0.01));
    float turb = max(u_UWAbsorptionAndTurbidity.w, 0.05);
    float3 atten = exp(-sceneDist * (absorb * (0.45 + turb * 0.5) + float3(0.02, 0.01, 0.01)));
    float fogFactor = saturate(1.0 - exp(-sceneDist * (0.045 + turb * 0.11)));

    float3 scatterTint = max(u_UWScatterAndGodRay.rgb, float3(0.02, 0.14, 0.18)) *
        max(0.25, u_UWSunDirAndIntensity.w * smoothstep(-0.15, 0.45, u_UWSunDirAndIntensity.y) * 0.55 + 0.25) *
        u_UWSunColorAndIOR.rgb;

    float godRay = EvaluateUnderwaterGodRays(
        nearWorld, rayDir, sceneDist, waterHeightNear, normalize(u_UWSunDirAndIntensity.xyz), simTime);
    float3 rayGlow = u_UWSunColorAndIOR.rgb * godRay * u_UWScatterAndGodRay.w * 0.55;

    float3 underwaterColor = uwScene * atten + scatterTint * fogFactor + rayGlow;

    // Snell's Window total internal reflection when looking upward toward the surface
    if (rayDir.y > 0.02 && rawDepth <= 1e-4)
    {
        float ior = max(u_UWSunColorAndIOR.w, 1.333);
        float cosCrit = sqrt(max(0.0, 1.0 - 1.0 / (ior * ior))); // ~0.661 (~48.6 deg)
        float cosTheta = saturate(dot(rayDir, float3(0.0, 1.0, 0.0)));
        // Smooth transition from transmitted sky window (cosTheta > cosCrit) to TIR dark benthic reflection
        float snellTrans = smoothstep(cosCrit - 0.06, cosCrit + 0.06, cosTheta);
        float3 tirDark = scatterTint * 0.35 + absorb * 0.04;
        underwaterColor = lerp(tirDark, underwaterColor, snellTrans);
    }

    // Crisp half-submerged lens meniscus highlight band right along the surface split-line
    if (abs(signedH) <= meniscusHalfBand)
    {
        float bandT = 1.0 - saturate(abs(signedH) / meniscusHalfBand);
        float3 meniscusHighlight = scatterTint * 0.75 + u_UWSunColorAndIOR.rgb * (0.18 * bandT);
        underwaterColor = lerp(baseCol.rgb, underwaterColor, smoothstep(meniscusHalfBand, -meniscusHalfBand, signedH));
        underwaterColor += meniscusHighlight * (bandT * bandT * 0.65);
    }

    return float4(max(underwaterColor, 0.0), baseCol.a);
}
