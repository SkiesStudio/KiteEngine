// =============================================================================
// KiteEngine - Physical Water Surface Shader (M48-B2.1)
// Gerstner WPO + Reversed-Z WaterDepth + Beer-Lambert + Turbidity + Wave SSS +
// Snell Refraction (with blocker rejection) + Fresnel Reflection + Depth/Crest Foam +
// Dual-Time WPO Velocity & Calibrated TAA Reactive Mask.
// Dual-compiled HLSL 2021 (DXIL SM 6.0 & Vulkan 1.3 SPIR-V). Root signature <= 64 DWORDs.
// =============================================================================

#include "WaterCommon.hlsli"

Texture2D<float4> u_OpaqueColor          : register(t0, space1);
Texture2D<float>  u_OpaqueDepth          : register(t1, space1);
Texture2D<float4> u_WaterReflection      : register(t2, space1);
Texture2D<float4> u_WaterWakeMap         : register(t3, space1);
Texture2D<float4> u_SkyViewLUT           : register(t4, space1);
Texture2D<float4> u_Transmittance        : register(t5, space1);
Texture3D<float4> u_FroxelIntegrated     : register(t6, space1);
Texture2D<float4> u_WaterFFTDisplacement : register(t7, space1);
Texture2D<float4> u_WaterFFTNormalJacob  : register(t8, space1);
SamplerState      u_LinearClamp          : register(s0, space1);
SamplerState      u_PointClamp           : register(s1, space1);
SamplerState      u_LinearWrap           : register(s2, space1);

struct VSInput {
    float3 Position : POSITION;
    float3 Normal   : NORMAL;
    float4 Tangent  : TANGENT;
    float2 TexCoord : TEXCOORD0;
    float4 Color    : COLOR0;
};

struct VSOutput {
    float4 Position    : SV_POSITION;
    float4 CurrClip    : TEXCOORD0;
    float4 PrevClip    : TEXCOORD1;
    float3 WorldRelPos : TEXCOORD2;
    float3 WaveNormal  : TEXCOORD3;
    float2 WaterUV     : TEXCOORD4;
    float4 VertexColor : TEXCOORD5;
    float3 TangentXZ   : TEXCOORD6;
    float  CrestFactor : TEXCOORD7;
};

VSOutput VSWaterMain(VSInput input) {
    VSOutput output;

    float simTime = u_CameraPosAndTime.w;
    float prevTime = u_WindAndTiming.z;

    // For Lake/River: Color.r carries terrain-sampled normalized depth (tapers wave height along shore).
    // For Ocean (BodyKind == 0): morph smoothly with distance and suppress huge swells in distant skirt.
    float ampScale = (u_WaterFlags.x == 0u)
        ? saturate(1.0 - input.TexCoord.x * 0.65)
        : saturate(max(input.Color.r, 0.10));

    float3 baseCurrPos = mul(u_MeshWorldTransform, float4(input.Position, 1.0)).xyz;
    float3 basePrevPos = mul(u_PrevMeshWorldTransform, float4(input.Position, 1.0)).xyz;

    KiteWaterGerstnerResult gCurr = KiteEvaluateWaterGerstner(baseCurrPos.xz, simTime, ampScale);
    KiteWaterGerstnerResult gPrev = KiteEvaluateWaterGerstner(basePrevPos.xz, prevTime, ampScale);

    // Optional SWE wake height displacement & cascaded FFT ocean displacement
    float sweDispY = 0.0;
    if ((u_WaterFlags.y & KITE_WATER_FLAG_HAS_WAKE_MAP) != 0u) {
        float2 wakeUV = (baseCurrPos.xz - u_WakeGridOriginAndInvSize.xy) * u_WakeGridOriginAndInvSize.z + 0.5;
        if (all(wakeUV > 0.01) && all(wakeUV < 0.99)) {
            sweDispY = u_WaterWakeMap.SampleLevel(u_LinearClamp, wakeUV, 0.0).r * u_WakeGridOriginAndInvSize.w;
        }
    }
    float3 fftDisp = float3(0.0, 0.0, 0.0);
    float fftCrest = 0.0;
    if ((u_WaterFlags.y & KITE_WATER_FLAG_HAS_FFT) != 0u && u_FFTParams.y > 0.001) {
        float invDomain = 1.0 / max(u_FFTParams.x, 4.0);
        float2 fftUV = baseCurrPos.xz * invDomain;
        float4 fftSample = u_WaterFFTDisplacement.SampleLevel(u_LinearWrap, fftUV, 0.0);
        fftDisp = fftSample.xyz * (ampScale * u_FFTParams.y);
        fftCrest = fftSample.w * u_FFTParams.y;
    }

    float3 currWorldRel = baseCurrPos + gCurr.Displacement + fftDisp + float3(0.0, sweDispY, 0.0);
    float3 prevWorldRel = basePrevPos + gPrev.Displacement + fftDisp + float3(0.0, sweDispY, 0.0);

    output.Position = mul(u_ViewProj, float4(currWorldRel, 1.0));
    output.CurrClip = mul(u_UnjitteredViewProj, float4(currWorldRel, 1.0));
    output.PrevClip = mul(u_PrevUnjitteredViewProj, float4(prevWorldRel, 1.0));
    output.WorldRelPos = currWorldRel;
    output.WaveNormal = gCurr.Normal;
    output.WaterUV = input.TexCoord;
    output.VertexColor = input.Color;
    output.TangentXZ = normalize(float3(input.Tangent.x, 0.0, input.Tangent.z) + float3(1e-4, 0.0, 0.0));
    output.CrestFactor = saturate(max(gCurr.CrestFactor, fftCrest));
    return output;
}

float4 PSWaterMain(VSOutput input) : SV_TARGET0 {
    float2 screenUV = clamp(input.Position.xy * u_ScreenSize.zw, float2(0.0, 0.0), float2(1.0, 1.0));
    float3 viewVec = u_CameraPosAndTime.xyz - input.WorldRelPos;
    float viewDist = max(length(viewVec), 1e-4);
    float3 V = viewVec / viewDist;
    float3 sunDir = normalize(u_SunDirAndIntensity.xyz);

    // 1. Dual-phase micro capillary + river flow advection normal
    float2 flowDirXZ = (u_WaterFlags.x == 2u)
        ? float2(input.VertexColor.g * 2.0 - 1.0, input.VertexColor.b * 2.0 - 1.0)
        : normalize(u_WindAndTiming.xy + float2(1e-4, 0.0));
    float flowLen = length(flowDirXZ);
    flowDirXZ = (flowLen > 1e-4) ? (flowDirXZ / flowLen) : float2(1.0, 0.0);

    float3 microN = KiteWaterFlowCapillaryNormal(
        input.WorldRelPos.xz, flowDirXZ, u_WaveParams1.w, u_CameraPosAndTime.w, u_Optics0.z);

    // SWE wake normal gradient (5-point finite diff), sediment turbidity trail & cascaded FFT normals
    float sweFoamBoost = 0.0;
    float sweSediment = 0.0;
    if ((u_WaterFlags.y & KITE_WATER_FLAG_HAS_WAKE_MAP) != 0u) {
        float2 wakeUV = (input.WorldRelPos.xz - u_WakeGridOriginAndInvSize.xy) * u_WakeGridOriginAndInvSize.z + 0.5;
        if (all(wakeUV > 0.01) && all(wakeUV < 0.99)) {
            float texelInv = max(u_FFTParams.w, 1.0 / 512.0);
            float4 wakeData = u_WaterWakeMap.SampleLevel(u_LinearClamp, wakeUV, 0.0);
            float hL = u_WaterWakeMap.SampleLevel(u_LinearClamp, wakeUV - float2(texelInv, 0.0), 0.0).r;
            float hR = u_WaterWakeMap.SampleLevel(u_LinearClamp, wakeUV + float2(texelInv, 0.0), 0.0).r;
            float hD = u_WaterWakeMap.SampleLevel(u_LinearClamp, wakeUV - float2(0.0, texelInv), 0.0).r;
            float hU = u_WaterWakeMap.SampleLevel(u_LinearClamp, wakeUV + float2(0.0, texelInv), 0.0).r;
            float gradScale = clamp(u_WakeGridOriginAndInvSize.w, 0.25, 3.0) * 1.8;
            microN = normalize(microN + float3(-(hR - hL) * gradScale, 0.0, -(hU - hD) * gradScale));
            sweSediment = saturate(wakeData.b * max(u_FFTParams.z, 0.5));
            sweFoamBoost = saturate(abs(wakeData.r) * 1.8 + wakeData.a);
        }
    }
    if ((u_WaterFlags.y & KITE_WATER_FLAG_HAS_FFT) != 0u && u_FFTParams.y > 0.001) {
        float invDomain = 1.0 / max(u_FFTParams.x, 4.0);
        float4 fftN = u_WaterFFTNormalJacob.SampleLevel(u_LinearWrap, input.WorldRelPos.xz * invDomain, 0.0);
        microN = normalize(lerp(microN, float3(fftN.x, fftN.z, fftN.y), saturate(u_FFTParams.y * 0.65)));
    }

    float3 N = normalize(float3(
        input.WaveNormal.x + microN.x * 0.55,
        max(0.25, input.WaveNormal.y),
        input.WaveNormal.z + microN.z * 0.55));

    // 2. Reversed-Z true optical water column depth (terrain/mesh below vs water pixel depth)
    bool hasBackdrop = (u_WaterFlags.y & KITE_WATER_FLAG_HAS_BACKDROP) != 0u;
    float verticalDepthMeters = max(u_BodyOriginRelAndDepth.w * max(input.VertexColor.r, 0.05), 0.15);
    float opticalPathMeters = verticalDepthMeters / max(abs(V.y), 0.25);
    float rawWaterNDCZ = clamp(input.Position.z, 0.0, 1.0);
    float waterLinZ = KiteLinearizeSceneDepth(rawWaterNDCZ, u_Proj);
    float2 refractUV = screenUV;

    if (hasBackdrop) {
        float rawOpaqueDepth = u_OpaqueDepth.SampleLevel(u_PointClamp, screenUV, 0.0);
        float2 candidateUV = clamp(
            screenUV + N.xz * (u_Optics0.y * 0.04 * saturate(1.0 / max(waterLinZ * 0.05, 0.25))),
            float2(0.002, 0.002), float2(0.998, 0.998));
        float refrDepth = u_OpaqueDepth.SampleLevel(u_PointClamp, candidateUV, 0.0);

        // Reject foreground blockers whose depth is CLOSER than the water surface (Reversed-Z: closer => higher NDC Z).
        if (KiteIsValidSceneDepth(refrDepth) && KiteDepthCloser(refrDepth, rawWaterNDCZ + 1e-5)) {
            candidateUV = screenUV;
            refrDepth = rawOpaqueDepth;
        }
        refractUV = candidateUV;

        if (KiteIsValidSceneDepth(refrDepth)) {
            float sceneLinZ = KiteLinearizeSceneDepth(refrDepth, u_Proj);
            float rayGap = max(0.0, sceneLinZ - waterLinZ);
            opticalPathMeters = rayGap;
            verticalDepthMeters = rayGap * max(abs(V.y), 0.25);
        } else {
            verticalDepthMeters = max(u_BodyOriginRelAndDepth.w, 25.0);
            opticalPathMeters = verticalDepthMeters;
        }
    }

    float3 refractedBg = hasBackdrop
        ? u_OpaqueColor.SampleLevel(u_LinearClamp, refractUV, 0.0).rgb
        : KiteWaterSampleSkyRadiance(
              u_SkyViewLUT, u_Transmittance, u_LinearClamp,
              float3(V.x, abs(V.y), V.z), sunDir, u_SunColorAndAmbient.rgb,
              u_AtmoParams, (u_WaterFlags.y & KITE_WATER_FLAG_HAS_ATMO_SKY) != 0u) * 0.18;

    // 3. Spectral Beer-Lambert absorption + Turbidity scattering + Wave Subsurface Scattering
    float3 skyAmb = u_SunColorAndAmbient.rgb * 0.25 + float3(0.18, 0.28, 0.42) * u_SunColorAndAmbient.w;
    float effTurbidity = saturate(u_AbsorptionAndTurbidity.w + sweSediment * 0.9);
    float3 effScatter = lerp(u_ScatterAndSSS.rgb, float3(0.24, 0.19, 0.12), sweSediment * 0.65);
    float3 underwaterLit = KiteWaterEvaluateVolumeLighting(
        refractedBg, skyAmb, u_SunColorAndAmbient.rgb, sunDir, V, N,
        opticalPathMeters, input.CrestFactor,
        u_AbsorptionAndTurbidity.rgb, effScatter,
        effTurbidity, u_ScatterAndSSS.w);

    // 4. Specular reflection (Planar / Hi-Z SSR / RT WaterReflectionTex + Sky LUT fallback) + GGX Sun lobe
    float3 reflDir = reflect(-V, N);
    if (reflDir.y < 0.01) reflDir.y = 0.01;
    reflDir = normalize(reflDir);

    float3 reflectionCol = KiteWaterSampleSkyRadiance(
        u_SkyViewLUT, u_Transmittance, u_LinearClamp,
        reflDir, sunDir, u_SunColorAndAmbient.rgb,
        u_AtmoParams, (u_WaterFlags.y & KITE_WATER_FLAG_HAS_ATMO_SKY) != 0u);
    if ((u_WaterFlags.y & KITE_WATER_FLAG_HAS_REFLECTION) != 0u) {
        float2 reflUV = clamp(screenUV + N.xz * (u_Optics0.y * 0.08), float2(0.002, 0.002), float2(0.998, 0.998));
        float4 sampledRefl = u_WaterReflection.SampleLevel(u_LinearClamp, reflUV, 0.0);
        reflectionCol = lerp(reflectionCol, sampledRefl.rgb, saturate(sampledRefl.a + 0.35));
    }

    // Cook-Torrance GGX sun highlight
    float3 H = normalize(V + sunDir);
    float ndoth = saturate(dot(N, H));
    float ndotl = saturate(dot(N, sunDir));
    float rough = clamp(u_Optics0.w, 0.015, 0.65);
    float a2 = rough * rough * rough * rough;
    float denom = (ndoth * ndoth * (a2 - 1.0) + 1.0);
    float D = a2 / max(KITE_WATER_PI * denom * denom, 1e-5);
    float3 sunSpecular = u_SunColorAndAmbient.rgb * (D * ndotl * 0.25);

    float ndotv = saturate(dot(N, V));
    float fresnel = KiteWaterFresnelSchlick(ndotv, u_Optics0.x);

    float3 waterRadiance = lerp(underwaterLit, reflectionCol, fresnel) + sunSpecular * (0.25 + 0.75 * fresnel);

    // 5. Shoreline contact foam + wave crest foam
    float foamFadeDist = max(0.05, u_Optics1.x);
    float shoreFoam = (hasBackdrop ? (1.0 - smoothstep(0.0, foamFadeDist, verticalDepthMeters)) : 0.0) * 0.85;
    float crestFoam = smoothstep(u_Optics1.y, min(u_Optics1.y + 0.25, 1.25), input.CrestFactor) * 0.90;
    float wavePattern = 0.55 + 0.45 * sin(input.WorldRelPos.x * 3.1 + input.WorldRelPos.z * 2.7 + u_CameraPosAndTime.w * 2.2);
    float totalFoam = saturate(max(shoreFoam, crestFoam * wavePattern) + sweFoamBoost * 0.65);
    float3 foamColor = (u_SunColorAndAmbient.rgb * (0.2 + 0.8 * ndotl) + skyAmb * 0.45) * 0.92;
    waterRadiance = lerp(waterRadiance, foamColor, totalFoam);

    // Smooth shoreline feathering against underlying terrain (prevents jagged near-0 Z clipping line)
    float depthFeather = hasBackdrop ? saturate(verticalDepthMeters / max(0.06, foamFadeDist * 0.15)) : 1.0;
    float vertexShore = (u_WaterFlags.x == 0u) ? 1.0 : saturate(input.VertexColor.a * 2.0 + 0.15);
    float shoreFeather = min(depthFeather, vertexShore);
    waterRadiance = lerp(refractedBg, waterRadiance, shoreFeather);

    // 6. Water Debug Views (M48-D1.1 visualization contract)
    if (u_WaterFlags.z == 1u) { // WaterDepth
        waterRadiance = lerp(float3(0.9, 0.2, 0.1), float3(0.05, 0.25, 0.85), saturate(verticalDepthMeters / 12.0));
    } else if (u_WaterFlags.z == 2u) { // FlowVelocity
        waterRadiance = float3(flowDirXZ * 0.5 + 0.5, saturate(u_WaveParams1.w * 0.2));
    } else if (u_WaterFlags.z == 3u) { // WakeGrid
        waterRadiance = float3(sweFoamBoost, crestFoam, shoreFoam);
    } else if (u_WaterFlags.z == 4u) { // WaterReflection
        waterRadiance = reflectionCol;
    } else if (u_WaterFlags.z == 5u) { // WaveNormals
        waterRadiance = N * 0.5 + 0.5;
    }

    return float4(clamp(waterRadiance, 0.0, 65000.0), 1.0);
}

struct PSWaterMotionOutput {
    float2 Velocity : SV_Target0;
    float  Reactive : SV_Target1;
};

PSWaterMotionOutput PSWaterVelocityReactive(VSOutput input) {
    PSWaterMotionOutput outM;
    float2 currNdc = input.CurrClip.xy / max(abs(input.CurrClip.w), 1e-5);
    float2 prevNdc = input.PrevClip.xy / max(abs(input.PrevClip.w), 1e-5);
    float2 currUV = float2(currNdc.x * 0.5 + 0.5, 0.5 - currNdc.y * 0.5);
    float2 prevUV = float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);
    outM.Velocity = prevUV - currUV;

    // Calibrated TAA reactive alpha: keep calm reflections sharp (0.12), raise over churning foam/crests (<= 0.48).
    float churn = saturate(input.CrestFactor * 0.65);
    outM.Reactive = lerp(0.12, 0.48, churn);
    return outM;
}
