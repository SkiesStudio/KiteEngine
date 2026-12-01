#ifndef KITE_VFX_HASH_PRNG_HLSLI
#define KITE_VFX_HASH_PRNG_HLSLI

#define VFX_SALT_SHAPE               1u
#define VFX_SALT_INITIAL_SPEED       2u
#define VFX_SALT_LIFETIME            3u
#define VFX_SALT_START_SIZE          4u
#define VFX_SALT_END_SIZE            5u
#define VFX_SALT_START_ROTATION      6u
#define VFX_SALT_ANGULAR_VELOCITY    7u
#define VFX_SALT_SIZE_CURVE_FRAC     8u
#define VFX_SALT_SPEED_CURVE_FRAC    9u
#define VFX_SALT_ALPHA_CURVE_FRAC    10u
#define VFX_SALT_COLOR_FRAC          11u
#define VFX_SALT_SUB_EMITTER_PROB    12u
#define VFX_SALT_BURST_COUNT         13u
#define VFX_SALT_BURST_PROB          14u
#define VFX_SALT_CUSTOM_DATA         15u

uint VFXMixU32(uint h, uint k) {
    k *= 0xCC9E2D51u;
    k = (k << 15) | (k >> 17);
    k *= 0x1B873593u;
    h ^= k;
    h = (h << 13) | (h >> 19);
    h = h * 5u + 0xE6546B64u;
    return h;
}

uint VFXFinalizeU32(uint h) {
    h ^= h >> 16;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    h *= 0xC2B2AE35u;
    h ^= h >> 16;
    return h;
}

uint VFXHash5(uint instanceSeed, uint emitterSalt, uint particleUID, uint paramSalt, uint subStream) {
    uint h = 0x9E3779B9u;
    h = VFXMixU32(h, instanceSeed);
    h = VFXMixU32(h, emitterSalt);
    h = VFXMixU32(h, particleUID);
    h = VFXMixU32(h, paramSalt);
    h = VFXMixU32(h, subStream);
    return VFXFinalizeU32(h);
}

float VFXRandFloat01(uint instanceSeed, uint emitterSalt, uint particleUID, uint paramSalt, uint subStream) {
    uint bits = VFXHash5(instanceSeed, emitterSalt, particleUID, paramSalt, subStream);
    return float(bits >> 8) * (1.0 / 16777216.0);
}

float VFXRandRange(float minVal, float maxVal, uint instanceSeed, uint emitterSalt, uint particleUID, uint paramSalt, uint subStream) {
    if (minVal >= maxVal) return minVal;
    float u = VFXRandFloat01(instanceSeed, emitterSalt, particleUID, paramSalt, subStream);
    return minVal + u * (maxVal - minVal);
}

float3 VFXRandUnitVector(uint instanceSeed, uint emitterSalt, uint particleUID, uint paramSalt, uint subStreamBase) {
    float z = VFXRandRange(-1.0, 1.0, instanceSeed, emitterSalt, particleUID, paramSalt, subStreamBase);
    float phi = VFXRandRange(0.0, 6.28318530718, instanceSeed, emitterSalt, particleUID, paramSalt, subStreamBase + 1u);
    float r = sqrt(max(0.0, 1.0 - z * z));
    return float3(r * cos(phi), r * sin(phi), z);
}

float3 VFXRandInUnitSphere(uint instanceSeed, uint emitterSalt, uint particleUID, uint paramSalt, uint subStreamBase) {
    float3 dir = VFXRandUnitVector(instanceSeed, emitterSalt, particleUID, paramSalt, subStreamBase);
    float u = VFXRandFloat01(instanceSeed, emitterSalt, particleUID, paramSalt, subStreamBase + 2u);
    float rad = pow(max(u, 0.0), 1.0 / 3.0);
    return dir * rad;
}

#endif // KITE_VFX_HASH_PRNG_HLSLI
