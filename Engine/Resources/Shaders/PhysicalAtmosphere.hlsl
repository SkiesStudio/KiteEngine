// =============================================================================
// KiteEngine — Hillaire 2020 Physical Sky Atmosphere 4-LUT Compute Pipeline
// Direct3D 12 (DXIL 6.0) & Vulkan 1.3 (SPIR-V) Unified Shader Codebase
// Entry points:
//   - CSTransmittanceLUT      (256x64  RGBA16F)
//   - CSMultiScatteringLUT    (32x32   RGBA16F)
//   - CSSkyViewLUT            (192x108 RGBA16F)
//   - CSAerialPerspectiveLUT  (32x32x32 RGBA16F, compiled with KITE_ATMO_VOLUME_OUT)
// =============================================================================

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#include "KiteDepthCommon.hlsli"
#include "AtmosphereCommon.hlsli"

cbuffer PhysicalAtmosphereConstants : register(b0, space0) {
    float4x4 u_InvViewProjection;       // Offset   0
    float4   u_CameraPosAndAltKm;       // Offset  64: xyz = camPos (m), w = cam altitude above ground (km)
    float4   u_SunDirAndIntensity;      // Offset  80: xyz = normalized dir toward sun, w = sun intensity scale
    float4   u_SunColorAndRadius;       // Offset  96: rgb = sun color, w = angular radius (rad)
    float4   u_RayleighAndScaleH;       // Offset 112: rgb = Rayleigh sigma_s (1/km), w = H_R (km)
    float4   u_MieAndScaleH;            // Offset 128: x = Mie sigma_s (1/km), y = Mie sigma_t (1/km), z = H_M (km), w = g
    float4   u_OzoneAndBounds;          // Offset 144: rgb = Ozone absorption (1/km), w = Ozone center (km)
    float4   u_PlanetAndAerial;         // Offset 160: x = planetRadius (km), y = topRadius (km), z = Ozone width (km), w = aerialMaxDist (km)
    float4   u_GroundAlbedoAndWeather;  // Offset 176: rgb = ground albedo, w = weather turbidity
    float4   u_SkyViewParams;             // Offset 192: x = skyIntensity, y = exposure, zw = SkyView dims
    float4   u_MieScatteringAndStartDist; // Offset 208: rgb = chromatic Mie sigma_s (1/km), w = aerial start (km)
    float4   u_MieExtinctionAndFlags;     // Offset 224: rgb = chromatic Mie sigma_t (1/km), w = ultra quality flag
    float4   u_LowerHemisphereAndSolid;   // Offset 240: rgb = lower hemisphere color, w = isSolidColor (0/1)
    float4   u_CloudDomeParams0;          // Offset 256: x = coverage, y = density, z = bottomKm, w = topKm
    float4   u_CloudDomeParams1;          // Offset 272: rgb = albedo, w = multiScatter
};

Texture2D<float4> u_TransmittanceLUT   : register(t0, space1);
Texture2D<float4> u_MultiScatteringLUT : register(t1, space1);
SamplerState      u_LinearClampSampler : register(s0, space1);

#ifdef KITE_ATMO_VOLUME_OUT
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture3D<float4> u_DstAerialLUT      : register(u0, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture3D<float4> u_DstAerialTransLUT : register(u1, space2);
#else
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> u_DstLUT : register(u0, space2);
#endif

struct AtmoMediumSample {
    float3 RayleighScatter;
    float3 MieScatter;
    float3 Extinction;
};

float2 AtmoRaySphereIntersect(float3 ro, float3 rd, float rad) {
    float b = dot(ro, rd);
    float c = dot(ro, ro) - rad * rad;
    float disc = b * b - c;
    if (disc < 0.0) {
        return float2(-1.0, -1.0);
    }
    float s = sqrt(disc);
    return float2(-b - s, -b + s);
}

float AtmoRayToTopAtmosphere(float r, float mu, float topRadius) {
    float disc = r * r * (mu * mu - 1.0) + topRadius * topRadius;
    return max(-r * mu + sqrt(max(disc, 0.0)), 0.0);
}

float AtmoRayToNearestSurface(float3 pos, float3 dir, float groundRadius, float topRadius) {
    float2 groundHit = AtmoRaySphereIntersect(pos, dir, groundRadius);
    float2 topHit = AtmoRaySphereIntersect(pos, dir, topRadius);
    if (groundHit.x > 0.0) {
        return groundHit.x;
    }
    return max(topHit.y, 0.0);
}

AtmoMediumSample AtmoSampleMedium(float altitudeKm) {
    float h = max(altitudeKm, 0.0);
    float turb = max(u_GroundAlbedoAndWeather.w, 0.05);

    float densityR = exp(-h / max(u_RayleighAndScaleH.w, 0.05));
    float densityM = exp(-h / max(u_MieAndScaleH.z, 0.05)) * turb;
    float densityO = AtmoSampleOzoneDensity(h, u_OzoneAndBounds.w, u_PlanetAndAerial.z);

    AtmoMediumSample s;
    s.RayleighScatter = max(u_RayleighAndScaleH.rgb, 0.0) * densityR;
    float3 mieScatterCoeff = max(u_MieScatteringAndStartDist.rgb, 0.0);
    float3 mieExtCoeff = max(u_MieExtinctionAndFlags.rgb, mieScatterCoeff);
    s.MieScatter = mieScatterCoeff * densityM;
    float3 mieExt = mieExtCoeff * densityM;
    float3 ozoneAbs = max(u_OzoneAndBounds.rgb, 0.0) * densityO;
    s.Extinction = s.RayleighScatter + mieExt + ozoneAbs;
    return s;
}

float AtmoRayleighPhase(float cosTheta) {
    return (3.0 / (16.0 * float(M_PI))) * (1.0 + cosTheta * cosTheta);
}

float AtmoMiePhaseHGCS(float cosTheta, float g) {
    float cg = clamp(g, -0.95, 0.95);
    float g2 = cg * cg;
    float num = 3.0 * (1.0 - g2) * (1.0 + cosTheta * cosTheta);
    float denom = 8.0 * float(M_PI) * (2.0 + g2) * pow(max(1.0 + g2 - 2.0 * cg * cosTheta, 1e-4), 1.5);
    return num / max(denom, 1e-5);
}

float2 AtmoTransmittanceUV(float r, float mu, float groundRadius, float topRadius) {
    return AtmoTransmittanceRawUV(r, mu, groundRadius, topRadius);
}

float3 AtmoLookupTransmittance(float r, float mu, float groundRadius, float topRadius) {
    float2 uv = AtmoTransmittanceTexelUV(r, mu, groundRadius, topRadius);
    return max(u_TransmittanceLUT.SampleLevel(u_LinearClampSampler, uv, 0.0).rgb, 0.0);
}

float3 AtmoLookupMultiScattering(float r, float muSun, float groundRadius, float topRadius) {
    float2 uv;
    uv.x = clamp(muSun * 0.5 + 0.5, 0.0, 1.0);
    uv.y = clamp((r - groundRadius) / max(topRadius - groundRadius, 1e-3), 0.0, 1.0);
    uv = (uv * 31.0 + 0.5) / 32.0;
    return max(u_MultiScatteringLUT.SampleLevel(u_LinearClampSampler, uv, 0.0).rgb, 0.0);
}

bool AtmoRayHitsGround(float r, float mu, float groundRadius) {
    float2 hit = AtmoRaySphereIntersect(float3(0.0, r, 0.0), float3(sqrt(max(0.0, 1.0 - mu * mu)), mu, 0.0), groundRadius);
    return hit.x > 0.0;
}

float3 AtmoFibonacciDirection(uint idx, uint total) {
    float fi = float(idx) + 0.5;
    float y = 1.0 - 2.0 * (fi / float(total));
    float r = sqrt(max(0.0, 1.0 - y * y));
    float goldenAngle = 2.399963229728653;
    float phi = fi * goldenAngle;
    return float3(cos(phi) * r, y, sin(phi) * r);
}

// Evaluates sky scattering + transmittance from eye pos along unit rayDir.
void AtmoIntegrateScattering(
    float3 rayOriginKm,
    float3 rayDir,
    float maxDistKm,
    uint stepCount,
    bool allowGroundHit,
    out float3 outLuminance,
    out float3 outTransmittance) {
    outLuminance = float3(0.0, 0.0, 0.0);
    outTransmittance = float3(1.0, 1.0, 1.0);

    float groundR = max(u_PlanetAndAerial.x, 100.0);
    float topR = groundR + max(u_PlanetAndAerial.y, 1.0);

    float2 atmoHit = AtmoRaySphereIntersect(rayOriginKm, rayDir, topR);
    if (atmoHit.y <= 0.0) {
        return;
    }

    float tStart = max(0.0, atmoHit.x);
    float tEnd = atmoHit.y;
    if (maxDistKm > 0.0) {
        tEnd = min(tEnd, maxDistKm);
    }

    float2 groundHit = AtmoRaySphereIntersect(rayOriginKm, rayDir, groundR);
    bool hitGround = allowGroundHit && (groundHit.x > tStart);
    if (hitGround) {
        tEnd = min(tEnd, groundHit.x);
    }
    if (tEnd <= tStart) {
        return;
    }

    float3 sunDir = normalize(u_SunDirAndIntensity.xyz);
    float3 sunIlluminance = max(u_SunColorAndRadius.rgb, 0.0) * max(u_SunDirAndIntensity.w, 0.0) * 6.0;
    float cosTheta = dot(rayDir, sunDir);
    float phaseR = AtmoRayleighPhase(cosTheta);
    float phaseM = AtmoMiePhaseHGCS(cosTheta, u_MieAndScaleH.w);

    float dt = (tEnd - tStart) / float(stepCount);
    float3 T = float3(1.0, 1.0, 1.0);
    float3 L = float3(0.0, 0.0, 0.0);

    [loop]
    for (uint i = 0u; i < stepCount; ++i) {
        float t = tStart + (float(i) + 0.5) * dt;
        float3 p = rayOriginKm + rayDir * t;
        float r = length(p);
        float alt = r - groundR;
        AtmoMediumSample med = AtmoSampleMedium(alt);

        float3 stepTau = med.Extinction * dt;
        float3 stepT = exp(-stepTau);

        float3 up = p / max(r, 1e-4);
        float muSun = dot(up, sunDir);
        float3 sunT = AtmoLookupTransmittance(r, muSun, groundR, topR);
        float earthShadow = AtmoRayHitsGround(r, muSun, groundR) ? 0.0 : 1.0;

        float3 ms = AtmoLookupMultiScattering(r, muSun, groundR, topR);
        float3 S = (med.RayleighScatter * phaseR + med.MieScatter * phaseM) * (sunT * earthShadow)
                 + (med.RayleighScatter + med.MieScatter) * ms;

        // Analytical segment integration: S * (1 - stepT) / max(extinction, eps)
        float3 safeExt = max(med.Extinction, 1e-7);
        float3 integ = select(stepTau > 1e-4, (1.0 - stepT) / safeExt, float3(dt, dt, dt));
        L += T * S * sunIlluminance * integ;
        T *= stepT;
    }

    if (hitGround && tEnd >= groundHit.x - 1e-3) {
        float3 groundPos = rayOriginKm + rayDir * tEnd;
        float rG = length(groundPos);
        float3 nG = groundPos / max(rG, 1e-4);
        float muSunG = dot(nG, sunDir);
        float3 sunTG = AtmoLookupTransmittance(rG, muSunG, groundR, topR);
        float3 earthFloor = max(u_LowerHemisphereAndSolid.rgb, 0.0) * (0.15 + 0.85 * max(muSunG, 0.0));
        float3 groundAlbedoRad = max(u_GroundAlbedoAndWeather.rgb, 0.0) * (1.0 / float(M_PI)) *
                                 max(muSunG, 0.0) * sunTG * sunIlluminance * 0.25;
        float horizonGrazing = saturate(abs(rayDir.y - (-sqrt(max(0.0, 1.0 - pow(clamp(groundR / max(length(rayOriginKm), groundR), 0.0, 1.0), 2.0))))) * 14.0);
        if (u_LowerHemisphereAndSolid.w > 0.5) {
            // Smoothly blend horizon atmospheric haze into authored LowerHemisphereColor without harsh cutoffs.
            L = lerp(L, L * 0.35 + u_LowerHemisphereAndSolid.rgb, horizonGrazing);
        } else {
            // Smooth down-angled terrain radiance blend keeping horizon misty while attenuating steep downward wall.
            float3 softGround = lerp(earthFloor, groundAlbedoRad + earthFloor * 0.35, 0.65);
            L += T * softGround * smoothstep(0.0, 0.12, tEnd / 20.0);
        }
    }

    // Subtle twilight/night airglow floor so deep night remains faint blue-black rather than pure 0
    L += float3(0.0025, 0.0040, 0.0085) * (1.0 - saturate(dot(T, float3(0.3333, 0.3333, 0.3334)))) * 0.35;

    outLuminance = max(L, 0.0);
    outTransmittance = saturate(T);
}

#ifndef KITE_ATMO_VOLUME_OUT
// =============================================================================
// Pass 1: Transmittance LUT (256 x 64)
// =============================================================================
[numthreads(8, 8, 1)]
void CSTransmittanceLUT(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= 256u || dtid.y >= 64u) return;

    float2 uv = float2(dtid.xy) / float2(255.0, 63.0);
    float groundR = max(u_PlanetAndAerial.x, 100.0);
    float topR = groundR + max(u_PlanetAndAerial.y, 1.0);

    float H = sqrt(max(topR * topR - groundR * groundR, 1e-4));
    float rho = H * uv.y;
    float r = sqrt(rho * rho + groundR * groundR);
    float dMin = topR - r;
    float dMax = rho + H;
    float d = dMin + uv.x * (dMax - dMin);
    float mu = (d <= 1e-5) ? 1.0 : clamp((H * H - rho * rho - d * d) / max(2.0 * r * d, 1e-5), -1.0, 1.0);

    float3 pos = float3(0.0, r, 0.0);
    float3 dir = float3(sqrt(max(0.0, 1.0 - mu * mu)), mu, 0.0);
    float pathLen = AtmoRayToTopAtmosphere(r, mu, topR);

    const uint kSteps = 40u;
    float dt = pathLen / float(kSteps);
    float3 opticalDepth = float3(0.0, 0.0, 0.0);
    [loop]
    for (uint i = 0u; i < kSteps; ++i) {
        float t = (float(i) + 0.5) * dt;
        float rSample = length(pos + dir * t);
        AtmoMediumSample med = AtmoSampleMedium(rSample - groundR);
        opticalDepth += med.Extinction * dt;
    }

    float3 transmittance = exp(-opticalDepth);
    u_DstLUT[dtid.xy] = float4(transmittance, 1.0);
}

// =============================================================================
// Pass 2: Multi-Scattering LUT (32 x 32)
// =============================================================================
[numthreads(8, 8, 1)]
void CSMultiScatteringLUT(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= 32u || dtid.y >= 32u) return;

    float2 uv = float2(dtid.xy) / 31.0;
    float muSun = uv.x * 2.0 - 1.0;
    float groundR = max(u_PlanetAndAerial.x, 100.0);
    float topR = groundR + max(u_PlanetAndAerial.y, 1.0);
    float r = lerp(groundR + 0.02, topR - 0.02, uv.y);

    float3 pos = float3(0.0, r, 0.0);
    float3 sunDir = float3(sqrt(max(0.0, 1.0 - muSun * muSun)), muSun, 0.0);

    const uint kDirCount = 64u;
    const uint kSteps = 20u;
    float isoPhase = 1.0 / (4.0 * float(M_PI));
    float sphereWeight = 1.0 / float(kDirCount);

    float3 lTotal = float3(0.0, 0.0, 0.0);
    float3 fMsTotal = float3(0.0, 0.0, 0.0);

    [loop]
    for (uint dIdx = 0u; dIdx < kDirCount; ++dIdx) {
        float3 dir = AtmoFibonacciDirection(dIdx, kDirCount);
        float maxT = AtmoRayToNearestSurface(pos, dir, groundR, topR);
        float2 groundHit = AtmoRaySphereIntersect(pos, dir, groundR);
        bool hitGround = (groundHit.x > 0.0);

        float dt = maxT / float(kSteps);
        float3 T = float3(1.0, 1.0, 1.0);
        float3 L2nd = float3(0.0, 0.0, 0.0);
        float3 fMs = float3(0.0, 0.0, 0.0);

        [loop]
        for (uint sIdx = 0u; sIdx < kSteps; ++sIdx) {
            float t = (float(sIdx) + 0.5) * dt;
            float3 p = pos + dir * t;
            float rS = length(p);
            AtmoMediumSample med = AtmoSampleMedium(rS - groundR);
            float3 stepTau = med.Extinction * dt;
            float3 stepT = exp(-stepTau);
            float3 safeExt = max(med.Extinction, 1e-7);
            float3 integ = select(stepTau > 1e-4, (1.0 - stepT) / safeExt, float3(dt, dt, dt));

            float3 up = p / max(rS, 1e-4);
            float sampleMuSun = dot(up, sunDir);
            float3 sunT = AtmoLookupTransmittance(rS, sampleMuSun, groundR, topR);
            float earthVis = AtmoRayHitsGround(rS, sampleMuSun, groundR) ? 0.0 : 1.0;

            float3 scatterTotal = med.RayleighScatter + med.MieScatter;
            L2nd += T * scatterTotal * isoPhase * sunT * earthVis * integ;
            fMs += T * scatterTotal * integ;
            T *= stepT;
        }

        if (hitGround) {
            float3 gp = pos + dir * maxT;
            float gR = length(gp);
            float3 gUp = gp / max(gR, 1e-4);
            float gMu = dot(gUp, sunDir);
            float3 sunTG = AtmoLookupTransmittance(gR, gMu, groundR, topR);
            L2nd += T * max(u_GroundAlbedoAndWeather.rgb, 0.0) * saturate(gMu) * sunTG * isoPhase;
        }

        lTotal += L2nd * sphereWeight;
        fMsTotal += fMs * sphereWeight;
    }

    float3 psi = lTotal / max(float3(1.0, 1.0, 1.0) - min(fMsTotal, 0.95), 0.05);
    u_DstLUT[dtid.xy] = float4(max(psi, 0.0), 1.0);
}

// =============================================================================
// Pass 3: Sky-View LUT (192x108 Standard / 256x144 Ultra)
// =============================================================================
[numthreads(8, 8, 1)]
void CSSkyViewLUT(uint3 dtid : SV_DispatchThreadID) {
    uint lutW = 192u;
    uint lutH = 108u;
    u_DstLUT.GetDimensions(lutW, lutH);
    if (dtid.x >= lutW || dtid.y >= lutH) return;

    float groundR = max(u_PlanetAndAerial.x, 100.0);
    float camAltKm = clamp(u_CameraPosAndAltKm.w, 0.002, max(u_PlanetAndAerial.y - 0.5, 1.0));
    float r = groundR + camAltKm;
    float3 eyePosKm = float3(0.0, r, 0.0);

    // Periodic azimuth in [-PI, PI] across texels 0..(lutW-1) so ends match cleanly
    float uNorm = float(dtid.x) / max(float(lutW) - 1.0, 1.0);
    float phi = (uNorm * 2.0 - 1.0) * float(M_PI);

    // Non-linear latitude concentrating resolution near the horizon
    float v = (float(dtid.y) + 0.5) / max(float(lutH), 1.0);
    float lat = AtmoSkyViewLatFromV(v, r, groundR);

    float cosLat = cos(lat);
    float3 rayDir = normalize(float3(cosLat * cos(phi), sin(lat), cosLat * sin(phi)));

    float3 L, T;
    uint raySteps = (u_MieExtinctionAndFlags.w > 0.5) ? 40u : 32u;
    AtmoIntegrateScattering(eyePosKm, rayDir, -1.0, raySteps, true, L, T);
    u_DstLUT[dtid.xy] = float4(min(L * max(u_SkyViewParams.x, 0.0), 65000.0), 1.0);
}
#endif // !KITE_ATMO_VOLUME_OUT

// =============================================================================
// Pass 4: Aerial Perspective Volume LUT (32 x 32 x 32)
// =============================================================================
#ifdef KITE_ATMO_VOLUME_OUT
[numthreads(4, 4, 4)]
void CSAerialPerspectiveLUT(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= 32u || dtid.y >= 32u || dtid.z >= 32u) return;

    float2 uv = (float2(dtid.xy) + 0.5) / 32.0;
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 nearPosH = mul(u_InvViewProjection, float4(ndc, KiteNearDepth, 1.0));
    float4 midPosH  = mul(u_InvViewProjection, float4(ndc, 0.5, 1.0));
    float3 nearPos  = nearPosH.xyz / (abs(nearPosH.w) > 1e-6 ? nearPosH.w : 1.0);
    float3 midPos   = midPosH.xyz  / (abs(midPosH.w)  > 1e-6 ? midPosH.w  : 1.0);
    float3 rayDir   = normalize(midPos - nearPos);

    float sliceT = (float(dtid.z) + 0.5) / 32.0;
    float maxAerialKm = max(u_PlanetAndAerial.w, 0.25);
    float startAerialKm = clamp(u_MieScatteringAndStartDist.w, 0.0, maxAerialKm * 0.9);
    float distKm = startAerialKm + (sliceT * sliceT) * max(maxAerialKm - startAerialKm, 0.1);

    float groundR = max(u_PlanetAndAerial.x, 100.0);
    float camAltKm = clamp(u_CameraPosAndAltKm.w, 0.002, max(u_PlanetAndAerial.y - 0.5, 1.0));
    float3 eyePosKm = float3(0.0, groundR + camAltKm, 0.0);

    float3 L, T;
    AtmoIntegrateScattering(eyePosKm, rayDir, distKm, 16u, false, L, T);
    float meanT = saturate((T.r + T.g + T.b) * (1.0 / 3.0));
    u_DstAerialLUT[dtid] = float4(min(L * max(u_SkyViewParams.x, 0.0), 65000.0), meanT);
    u_DstAerialTransLUT[dtid] = float4(saturate(T), 1.0);
}
#endif
