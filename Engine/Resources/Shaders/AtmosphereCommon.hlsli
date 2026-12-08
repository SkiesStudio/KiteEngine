#ifndef KITE_ATMOSPHERE_COMMON_HLSLI
#define KITE_ATMOSPHERE_COMMON_HLSLI

// Shared Hillaire 2020 LUT UV & Horizon Parameterization Helpers
// Direct3D 12 (DXIL 6.0) & Vulkan 1.3 (SPIR-V) Unified Include

#ifndef KITE_ATMO_PI
#define KITE_ATMO_PI 3.14159265358979323846
#endif

float AtmoRayToTopAtmosphereHelper(float r, float mu, float topRadius) {
    float disc = r * r * (mu * mu - 1.0) + topRadius * topRadius;
    return max(-r * mu + sqrt(max(disc, 0.0)), 0.0);
}

// Compute the horizon latitude angle (negative, below local horizontal) from sphere radius r >= groundR.
// Geometric identity: cos(dipAngle) = groundR / r  =>  horizonLat = -acos(groundR / r).
float AtmoHorizonLatitude(float r, float groundR) {
    float safeGround = max(groundR, 100.0);
    float safeR = max(r, safeGround);
    float cosHorizon = clamp(safeGround / safeR, 0.0, 1.0);
    return -acos(cosHorizon);
}

float2 AtmoTransmittanceRawUV(float r, float mu, float groundR, float topR) {
    float safeGround = max(groundR, 100.0);
    float safeTop = max(topR, safeGround + 1.0);
    float safeR = max(r, safeGround);
    float H = sqrt(max(safeTop * safeTop - safeGround * safeGround, 1e-4));
    float rho = sqrt(max(safeR * safeR - safeGround * safeGround, 0.0));
    float d = AtmoRayToTopAtmosphereHelper(safeR, mu, safeTop);
    float dMin = safeTop - safeR;
    float dMax = rho + H;
    float xMu = (d - dMin) / max(dMax - dMin, 1e-5);
    float xR = rho / max(H, 1e-5);
    return saturate(float2(xMu, xR));
}

float2 AtmoTransmittanceTexelUV(float r, float mu, float groundR, float topR) {
    float2 uv = AtmoTransmittanceRawUV(r, mu, groundR, topR);
    return (uv * float2(255.0, 63.0) + 0.5) / float2(256.0, 64.0);
}

float AtmoSkyViewLatFromV(float vCentered, float r, float groundR) {
    float horizonLat = AtmoHorizonLatitude(r, groundR);
    float halfPi = KITE_ATMO_PI * 0.5;
    if (vCentered < 0.5) {
        float coord = 1.0 - 2.0 * vCentered;
        return horizonLat - coord * coord * (horizonLat + halfPi);
    }
    float coord = 2.0 * vCentered - 1.0;
    return horizonLat + coord * coord * (halfPi - horizonLat);
}

// Dual-linear Bruneton 2017 / Hillaire 2020 ozone tent profile.
float AtmoSampleOzoneDensity(float altitudeKm, float ozoneCenterKm, float ozoneWidthKm) {
    float h = max(altitudeKm, 0.0);
    float center = max(ozoneCenterKm, 1.0);
    float width = max(ozoneWidthKm, 0.5);
    float ramp = (h < center)
        ? (h - (center - width)) / width
        : ((center + width) - h) / width;
    return saturate(ramp);
}

float2 AtmoSkyViewDirToUVDims(float3 dir, float r, float groundR, float2 lutDims, out float outLat, out float outHorizonLat) {
    float2 dims = max(lutDims, float2(2.0, 2.0));
    float phi = atan2(dir.z, dir.x);
    float uNorm = saturate((phi + KITE_ATMO_PI) / (2.0 * KITE_ATMO_PI));
    float lutU = (uNorm * (dims.x - 1.0) + 0.5) / dims.x;

    outLat = asin(clamp(dir.y, -1.0, 1.0));
    outHorizonLat = AtmoHorizonLatitude(r, groundR);
    float halfPi = KITE_ATMO_PI * 0.5;
    float lutV;
    if (outLat >= outHorizonLat) {
        float coord = sqrt(saturate((outLat - outHorizonLat) / max(halfPi - outHorizonLat, 1e-4)));
        lutV = 0.5 + 0.5 * coord;
    } else {
        float coord = sqrt(saturate((outHorizonLat - outLat) / max(outHorizonLat + halfPi, 1e-4)));
        lutV = 0.5 - 0.5 * coord;
    }
    lutV = clamp(lutV, 0.5 / dims.y, (dims.y - 0.5) / dims.y);
    return float2(lutU, lutV);
}

float2 AtmoSkyViewDirToUV(float3 dir, float r, float groundR, out float outLat, out float outHorizonLat) {
    return AtmoSkyViewDirToUVDims(dir, r, groundR, float2(192.0, 108.0), outLat, outHorizonLat);
}

#endif
