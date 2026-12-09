// Submerged Optical Sun Caustics Pass (Fullscreen Additive Pre-Backdrop)
#define KITE_WATER_CUSTOM_CBUFFER 1
#include "WaterCommon.hlsli"

cbuffer WaterCausticsConstants : register(b0, space0)
{
    float4x4 u_CausticsInvViewProj;
    float4   u_CausticsSunDirAndInt;      // xyz = sunDir to sun, w = sunIntensity
    float4   u_CausticsSunColorAndTime;   // rgb = sunColor, w = timeSec
    float4   u_CausticsWaterBounds;       // x = waterSurfaceY, y = causticsIntensity, z = turbidity, w = waveAmp
    float4   u_CausticsAbsorptionAndFade; // rgb = absorption, w = wavelength
    float4   u_CausticsWavePhase0;
    float4   u_CausticsWavePhase1;
};

Texture2D<float> g_OpaqueSceneDepth : register(t0, space1);
SamplerState     g_PointSampler     : register(s0, space1);

struct VSCausticsOut
{
    float4 PosCS : SV_Position;
    float2 UV    : TEXCOORD0;
};

VSCausticsOut VSCausticsMain(uint vertexId : SV_VertexID)
{
    VSCausticsOut o;
    float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    o.UV = uv;
    o.PosCS = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

float CausticFilamentPattern(float2 p, float t)
{
    float2 q1 = p * 1.15 + float2(t * 0.27, -t * 0.19);
    float2 q2 = p * 1.65 + float2(-t * 0.21, t * 0.31);
    float v1 = sin(q1.x * 2.1 + cos(q1.y * 1.9 + t * 0.7)) * cos(q1.y * 2.3 + sin(q1.x * 1.7 - t * 0.5));
    float v2 = sin(q2.x * 2.7 - sin(q2.y * 2.2 - t * 0.9)) * cos(q2.y * 2.5 + cos(q2.x * 2.4 + t * 0.6));
    float ridge1 = 1.0 - abs(v1);
    float ridge2 = 1.0 - abs(v2);
    float c = pow(saturate(ridge1 * 0.65 + ridge2 * 0.55), 5.0);
    return c;
}

float4 PSCausticsMain(VSCausticsOut i) : SV_Target
{
    float rawDepth = g_OpaqueSceneDepth.SampleLevel(g_PointSampler, i.UV, 0.0);
    if (rawDepth <= 1e-6)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float2 ndcXY = i.UV * float2(2.0, -2.0) + float2(-1.0, 1.0);
    float4 wpH = mul(u_CausticsInvViewProj, float4(ndcXY, rawDepth, 1.0));
    float3 worldPos = wpH.xyz / max(wpH.w, 1e-6);

    float depthBelowWater = u_CausticsWaterBounds.x - worldPos.y;
    if (depthBelowWater <= 0.005 || depthBelowWater > 45.0)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float3 sunDir = normalize(u_CausticsSunDirAndInt.xyz);
    float sunVis = smoothstep(-0.02, 0.22, sunDir.y);
    if (sunVis <= 0.001)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    // Refract world position back along sun ray to water plane
    float2 refractXZ = worldPos.xz - (sunDir.xz / max(sunDir.y, 0.15)) * min(depthBelowWater, 16.0);
    float t = u_CausticsSunColorAndTime.w;

    // Chromatic dispersion across RGB caustic bands
    float cR = CausticFilamentPattern(refractXZ * 0.72 + float2(0.014, 0.0), t);
    float cG = CausticFilamentPattern(refractXZ * 0.72, t);
    float cB = CausticFilamentPattern(refractXZ * 0.72 - float2(0.014, 0.008), t);
    float3 caustics = float3(cR, cG, cB);

    float focusBand = smoothstep(0.02, 0.45, depthBelowWater) * exp(-depthBelowWater * (0.09 + u_CausticsWaterBounds.z * 0.35));
    float3 beerAtten = exp(-depthBelowWater * (u_CausticsAbsorptionAndFade.rgb * 0.7 + u_CausticsWaterBounds.z * 0.25));
    float intensity = u_CausticsWaterBounds.y * u_CausticsSunDirAndInt.w * sunVis * focusBand;

    return float4(caustics * u_CausticsSunColorAndTime.rgb * beerAtten * intensity * 0.85, 0.0);
}
