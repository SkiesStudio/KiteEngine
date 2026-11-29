#ifndef AXLE_LOD_DITHER_COMMON_HLSLI
#define AXLE_LOD_DITHER_COMMON_HLSLI

// Shared complementary screen-space temporal LOD dither test (M23-C2.1).
// Params layout:
//   x: mode (0 = disabled, +1 = incoming LOD keeps noise < threshold, -1 = outgoing LOD keeps noise >= threshold)
//   y: transition progress threshold in (0, 1)
//   z: stable per-object seed in [0, 255]
//   w: temporal phase in [0, 15] (0 when TAA disabled or MSAA active)

float AxleLODDitherNoise(float2 pixelPos, float seed, float temporalPhase) {
    float sx = fmod(seed, 16.0);
    float sy = floor(seed * (1.0 / 16.0));
    float phase = fmod(max(temporalPhase, 0.0), 16.0);
    float2 p = floor(pixelPos) + 0.5 + float2(sx, sy) * 1.6180339 + phase * float2(5.588238, 5.588238);
    float d = dot(p, float2(0.06711056, 0.00583715));
    return frac(52.9829189 * frac(d));
}

bool AxleShouldDiscardLODDither(float2 pixelPos, float4 lodDitherParams) {
    if (abs(lodDitherParams.x) < 0.5) {
        return false;
    }
    float threshold = clamp(lodDitherParams.y, 0.001, 0.999);
    float noise = AxleLODDitherNoise(pixelPos, lodDitherParams.z, lodDitherParams.w);
    return (lodDitherParams.x > 0.0) ? (noise >= threshold) : (noise < threshold);
}

void AxleApplyLODDither(float2 pixelPos, float4 lodDitherParams) {
    if (AxleShouldDiscardLODDither(pixelPos, lodDitherParams)) {
        discard;
    }
}

#endif // AXLE_LOD_DITHER_COMMON_HLSLI
