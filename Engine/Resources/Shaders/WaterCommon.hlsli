#ifndef KITE_WATER_COMMON_HLSLI
#define KITE_WATER_COMMON_HLSLI

#include "KiteDepthCommon.hlsli"
#include "AtmosphereCommon.hlsli"

#ifndef KITE_WATER_PI
#define KITE_WATER_PI 3.14159265358979323846
#endif

// Must match KiteWater::WaterWaveSolver.hpp kSpreadAngles[8] bit-for-bit.
static const float kWaterSpreadAngles[8] = {
    0.0, -0.37, 0.52, -0.81, 0.23, -0.58, 0.94, -0.19
};

// Shared 768-byte (aligned) water surface uniform block for WaterRenderPass & WaterSurface.hlsl.
// Root CBV b0, space0 (2 DWORDs).
#ifndef KITE_WATER_CUSTOM_CBUFFER
cbuffer WaterSurfaceConstants : register(b0, space0) {
    column_major float4x4 u_ViewProj;
    column_major float4x4 u_UnjitteredViewProj;
    column_major float4x4 u_PrevUnjitteredViewProj;
    column_major float4x4 u_Proj;
    column_major float4x4 u_InvViewProj;
    column_major float4x4 u_MeshWorldTransform;
    column_major float4x4 u_PrevMeshWorldTransform;

    float4 u_CameraPosAndTime;          // xyz = camera world pos relative to ViewOriginD, w = SimTime (s)
    float4 u_BodyOriginRelAndDepth;     // xyz = water body world origin relative to ViewOriginD, w = DepthMeters
    float4 u_WaveParams0;               // x = SwellAmp, y = SwellWavelength, z = SwellSteepness, w = Choppiness
    float4 u_WaveParams1;               // x = WindCoupling, y = WindDirDeg, z = float(Octaves), w = FlowSpeed
    float4 u_WindAndTiming;             // x = WindX, y = WindZ, z = PrevSimTime, w = ShorelineWidth
    float4 u_AbsorptionAndTurbidity;    // rgb = AbsorptionRGB, w = Turbidity
    float4 u_ScatterAndSSS;             // rgb = ScatterRGB, w = SubsurfaceStrength
    float4 u_Optics0;                   // x = IOR, y = RefractionDistortion, z = NormalStrength, w = Roughness
    float4 u_Optics1;                   // x = FoamDepthFadeMeters, y = FoamCrestThreshold, z = CausticsIntensity, w = ShorelineWetnessHeight
    float4 u_SunDirAndIntensity;        // xyz = toward sun dir, w = sunIntensity
    float4 u_SunColorAndAmbient;        // rgb = sunColor * intensity, w = ambientScale
    float4 u_ScreenSize;                // x = w, y = h, z = 1/w, w = 1/h
    float4 u_AtmoParams;                // x = camAltKm, y = groundRadiusKm, z = topRadiusKm, w = skyIntensity
    uint4  u_WaterFlags;                // x = BodyKind (0=Ocean,1=Lake,2=River,3=Volume), y = FeatureBits, z = DebugViewMode, w = WaveOctaves
    float4 u_WakeGridOriginAndInvSize;  // xy = SWE wake grid origin XZ (cam-rel), z = 1/gridWorldSize, w = wakeAmpScale
    // LWC double-precision wrapped wave phases per octave: fmod(k * dot(dir, proxyOriginD.xz), 2*PI)
    float4 u_WavePhaseOffset0;          // octaves 0..3
    float4 u_WavePhaseOffset1;          // octaves 4..7
    float4 u_FFTParams;                 // x = fftDomainMeters, y = fftStrength, z = sedimentScale, w = wakeTexelInv
    float4 u_WaterPad[2];
};
#endif

#define KITE_WATER_FLAG_HAS_BACKDROP     (1u << 0u)
#define KITE_WATER_FLAG_HAS_REFLECTION   (1u << 1u)
#define KITE_WATER_FLAG_HAS_ATMO_SKY     (1u << 2u)
#define KITE_WATER_FLAG_HAS_WAKE_MAP     (1u << 3u)
#define KITE_WATER_FLAG_HAS_FROXEL_FOG   (1u << 4u)
#define KITE_WATER_FLAG_DEPTH_WRITE      (1u << 5u)
#define KITE_WATER_FLAG_HAS_FFT          (1u << 6u)
#define KITE_WATER_FLAG_HAS_CAUSTICS     (1u << 7u)

struct KiteWaterGerstnerResult {
    float3 Displacement;
    float3 Normal;
    float  CrestFactor;
};

float KiteWaterGetWrappedPhaseFrom(uint octaveIdx, float4 p0, float4 p1) {
    if (octaveIdx == 0u) return p0.x;
    if (octaveIdx == 1u) return p0.y;
    if (octaveIdx == 2u) return p0.z;
    if (octaveIdx == 3u) return p0.w;
    if (octaveIdx == 4u) return p1.x;
    if (octaveIdx == 5u) return p1.y;
    if (octaveIdx == 6u) return p1.z;
    return p1.w;
}

KiteWaterGerstnerResult KiteEvaluateWaterGerstnerExplicit(
    float4 waveParams0,
    float4 waveParams1,
    float2 windXZ,
    uint   octaveCount,
    float4 wavePhase0,
    float4 wavePhase1,
    float2 localPosXZ,
    float  simTime,
    float  amplitudeScale) {
    KiteWaterGerstnerResult res;
    res.Displacement = float3(0.0, 0.0, 0.0);
    res.Normal = float3(0.0, 1.0, 0.0);
    res.CrestFactor = 0.0;

    uint count = clamp(octaveCount, 1u, 8u);
    float windLen = length(windXZ);
    float2 baseDir = float2(1.0, 0.0);
    if (windLen > 0.05) {
        baseDir = windXZ / windLen;
    } else {
        float rad = waveParams1.y * (KITE_WATER_PI / 180.0);
        baseDir = float2(cos(rad), sin(rad));
    }

    float clampedWindSpeed = min(windLen, 25.0);
    float windAmpScale = 1.0 + 0.08 * max(0.0, waveParams1.x) * clampedWindSpeed;
    float effAmp = max(0.0, waveParams0.x * windAmpScale) * saturate(amplitudeScale);
    if (effAmp <= 1e-6) {
        return res;
    }

    float baseWL = max(0.5, waveParams0.y);
    float maxSteepnessSum = clamp(waveParams0.z * max(waveParams0.w, 0.25), 0.0, 0.92);
    float spreadScale = 0.5 + 0.5 * clamp(waveParams0.w, 0.0, 1.0);

    float weights[8];
    float weightSum = 0.0;
    [unroll]
    for (uint i = 0u; i < 8u; ++i) {
        if (i < count) {
            weights[i] = pow(0.56, float(i) * 0.95);
            weightSum += weights[i];
        } else {
            weights[i] = 0.0;
        }
    }
    float invWeightSum = (weightSum > 1e-8) ? (1.0 / weightSum) : 1.0;

    float3 disp = float3(0.0, 0.0, 0.0);
    float3 T = float3(1.0, 0.0, 0.0);
    float3 B = float3(0.0, 0.0, 1.0);

    for (uint oi = 0u; oi < count; ++oi) {
        float ang = kWaterSpreadAngles[oi] * spreadScale;
        float ca = cos(ang);
        float sa = sin(ang);
        float2 dir = float2(baseDir.x * ca - baseDir.y * sa, baseDir.x * sa + baseDir.y * ca);
        float wl = max(0.5, baseWL * pow(0.56, float(oi)));
        float amp = effAmp * (weights[oi] * invWeightSum);
        float k = (2.0 * KITE_WATER_PI) / wl;
        float omega = sqrt(9.81 * k);
        float kA = k * max(amp, 1e-6);
        float q = maxSteepnessSum / (float(count) * kA);
        float qA = q * amp;
        float QkA = q * k * amp;

        float phase = k * dot(dir, localPosXZ) + KiteWaterGetWrappedPhaseFrom(oi, wavePhase0, wavePhase1) - omega * simTime;
        float c = cos(phase);
        float s = sin(phase);

        disp.x += qA * dir.x * c;
        disp.z += qA * dir.y * c;
        disp.y += amp * s;

        T.x -= dir.x * dir.x * QkA * s;
        T.y += dir.x * (k * amp) * c;
        T.z -= dir.x * dir.y * QkA * s;

        B.x -= dir.x * dir.y * QkA * s;
        B.y += dir.y * (k * amp) * c;
        B.z -= dir.y * dir.y * QkA * s;
    }

    res.Displacement = disp;
    float3 n = cross(B, T);
    float nLen = length(n);
    res.Normal = (nLen > 1e-6) ? (n / nLen) : float3(0.0, 1.0, 0.0);
    if (res.Normal.y < 0.0) res.Normal = -res.Normal;

    // Folding Jacobian crest indicator (> 0 at pinched sharp wave peaks)
    float jacobianDet = T.x * B.z - T.z * B.x;
    res.CrestFactor = saturate(1.0 - jacobianDet + saturate(disp.y / max(effAmp, 0.1)) * 0.35);
    return res;
}

#ifndef KITE_WATER_CUSTOM_CBUFFER
float KiteWaterGetWrappedPhaseOffset(uint octaveIdx) {
    return KiteWaterGetWrappedPhaseFrom(octaveIdx, u_WavePhaseOffset0, u_WavePhaseOffset1);
}

KiteWaterGerstnerResult KiteEvaluateWaterGerstner(
    float2 localPosXZ,
    float simTime,
    float amplitudeScale) {
    return KiteEvaluateWaterGerstnerExplicit(
        u_WaveParams0, u_WaveParams1, u_WindAndTiming.xy, u_WaterFlags.w,
        u_WavePhaseOffset0, u_WavePhaseOffset1, localPosXZ, simTime, amplitudeScale);
}
#endif

float KiteWaterFresnelSchlick(float cosTheta, float ior) {
    float r0 = (1.0 - ior) / max(1.0 + ior, 1e-4);
    float f0 = clamp(r0 * r0, 0.02, 0.25);
    float x = saturate(1.0 - saturate(cosTheta));
    return f0 + (1.0 - f0) * (x * x * x * x * x);
}

// High-frequency dual-phase procedural micro-ripple / river flow normal without tiling seams.
float3 KiteWaterFlowCapillaryNormal(float2 worldXZ, float2 flowDirXZ, float flowSpeed, float simTime, float normalStrength) {
    float phase0 = frac(simTime * 0.22);
    float phase1 = frac(phase0 + 0.5);
    float blend = abs(phase0 * 2.0 - 1.0);

    float2 flowOffset0 = flowDirXZ * (flowSpeed * phase0 * 1.4);
    float2 flowOffset1 = flowDirXZ * (flowSpeed * phase1 * 1.4);

    float2 p0 = worldXZ * 0.85 - flowOffset0;
    float2 p1 = worldXZ * 1.35 - flowOffset1 + float2(17.3, 9.1);

    float dx0 = cos(p0.x * 2.3 + p0.y * 1.1 + simTime * 1.8) * 0.55 +
                sin(p0.x * 5.7 - p0.y * 4.2 - simTime * 2.9) * 0.25;
    float dz0 = sin(p0.y * 2.7 - p0.x * 1.4 - simTime * 1.6) * 0.55 +
                cos(p0.y * 6.1 + p0.x * 3.8 + simTime * 2.4) * 0.25;

    float dx1 = cos(p1.x * 3.1 - p1.y * 1.9 - simTime * 2.1) * 0.50 +
                sin(p1.x * 6.9 + p1.y * 5.1 + simTime * 3.2) * 0.20;
    float dz1 = sin(p1.y * 3.3 + p1.x * 1.7 + simTime * 1.9) * 0.50 +
                cos(p1.y * 7.2 - p1.x * 4.4 - simTime * 2.7) * 0.20;

    float2 grad = lerp(float2(dx0, dz0), float2(dx1, dz1), blend) * (0.08 * normalStrength);
    return normalize(float3(-grad.x, 1.0, -grad.y));
}

// Spectral Beer-Lambert absorption combined with suspended sediment scattering & wave crest SSS.
float3 KiteWaterEvaluateVolumeLighting(
    float3 refractedBg,
    float3 skyIrradiance,
    float3 sunColor,
    float3 sunDir,
    float3 viewDir,
    float3 waveNormal,
    float waterColumnMeters,
    float crestFactor,
    float3 absorptionRGB,
    float3 scatterRGB,
    float turbidity,
    float sssStrength) {
    float opticalDist = max(waterColumnMeters, 0.0);
    float3 sigma = max(absorptionRGB, float3(0.01, 0.01, 0.01)) * (1.0 + turbidity * 2.2);
    float3 transmittance = exp(-sigma * opticalDist);

    float3 volumeAlbedo = scatterRGB * (1.0 + turbidity * 1.6);
    float sunWrap = saturate(dot(waveNormal, sunDir) * 0.5 + 0.5);
    float3 inscatter = volumeAlbedo * (skyIrradiance * 0.35 + sunColor * sunWrap * 0.45);

    // Subsurface scattering through backlit thin wave crests toward viewer
    float backScatter = pow(saturate(dot(viewDir, -sunDir + waveNormal * 0.45)), 3.0);
    float3 sssRadiance = scatterRGB * sunColor * (backScatter * sssStrength * saturate(0.25 + crestFactor));

    return refractedBg * transmittance + inscatter * (1.0 - transmittance) + sssRadiance;
}

// Reconstruct world-space sky reflection radiance using M46 SkyViewLUT or horizon fallback.
float3 KiteWaterSampleSkyRadiance(
    Texture2D<float4> skyViewLUT,
    Texture2D<float4> transmittanceLUT,
    SamplerState linearClamp,
    float3 rayDir,
    float3 sunDir,
    float3 sunColor,
    float4 atmoParams,
    bool hasAtmoLUT) {
    float3 dir = normalize(float3(rayDir.x, max(rayDir.y, 0.005), rayDir.z));
    if (hasAtmoLUT) {
        float groundR = max(atmoParams.y, 100.0);
        float topR = max(atmoParams.z, groundR + 5.0);
        float r = groundR + max(atmoParams.x, 0.0);
        uint w = 192u, h = 108u;
        skyViewLUT.GetDimensions(w, h);
        float lat = 0.0, horizonLat = 0.0;
        float2 skyUV = AtmoSkyViewDirToUVDims(dir, r, groundR, float2(max(w, 2u), max(h, 2u)), lat, horizonLat);
        float3 sky = max(skyViewLUT.SampleLevel(linearClamp, skyUV, 0.0).rgb, 0.0);
        float cosTheta = dot(dir, sunDir);
        if (cosTheta > 0.99) {
            float2 transUV = AtmoTransmittanceTexelUV(r, sunDir.y, groundR, topR);
            float3 sunT = max(transmittanceLUT.SampleLevel(linearClamp, transUV, 0.0).rgb, 0.0);
            float sunGlint = pow(saturate(cosTheta), 512.0);
            sky += sunColor * sunT * sunGlint * 12.0;
        }
        return max(sky * max(atmoParams.w, 1.0), 0.0);
    }

    float horizonT = pow(saturate(1.0 - dir.y), 3.0);
    float3 zenithCol = float3(0.14, 0.34, 0.68);
    float3 horizonCol = float3(0.56, 0.72, 0.88);
    float3 grad = lerp(zenithCol, horizonCol, horizonT) * max(atmoParams.w, 0.75);
    float sunSpec = pow(saturate(dot(dir, sunDir)), 256.0);
    return grad + sunColor * sunSpec * 4.0;
}

#endif // KITE_WATER_COMMON_HLSLI
