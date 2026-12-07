// =============================================================================
// Kite Engine - VFXSimParityCommon.hlsli
// Exact CPU-parity helpers for 3D Simplex CurlNoise and Bounded ForceFields.
// Matches ThirdParty/glm/glm/gtc/noise.inl, CurlNoise.cpp, and ParticleForceField.cpp.
// =============================================================================

#ifndef KITE_VFX_SIM_PARITY_COMMON_HLSLI
#define KITE_VFX_SIM_PARITY_COMMON_HLSLI

struct VFXGpuForceField {
    float4 PositionAndRadius;    // xyz = Position, w = Radius (<= 0 = infinite)
    float4 DirectionAndStrength; // xyz = normalized Direction, w = Strength
    float4 Params0;              // x = WindInfluence, y = GustFreq, z = GustAmp, w = RadialSuction
    uint   Type;                 // 0 = DirectionalWind, 1 = Buoyancy, 2 = PointAttractor, 3 = Vortex
    uint   Falloff;              // 0 = None, 1 = Linear, 2 = InverseSquare
    float  AxialLift;
    float  Pad;
};

float3 VFXMod289_3(float3 x) {
    return x - floor(x * (1.0 / 289.0)) * 289.0;
}

float4 VFXMod289_4(float4 x) {
    return x - floor(x * (1.0 / 289.0)) * 289.0;
}

float4 VFXPermute4(float4 x) {
    return VFXMod289_4(((x * 34.0) + 1.0) * x);
}

float4 VFXTaylorInvSqrt4(float4 r) {
    return 1.79284291400159 - 0.85373472095314 * r;
}

float VFXSimplexNoise3D(float3 v) {
    const float2 C = float2(1.0 / 6.0, 1.0 / 3.0);
    const float4 D = float4(0.0, 0.5, 1.0, 2.0);

    float3 i  = floor(v + dot(v, C.yyy));
    float3 x0 = v - i + dot(i, C.xxx);

    float3 g  = step(x0.yzx, x0.xyz);
    float3 l  = 1.0 - g;
    float3 i1 = min(g.xyz, l.zxy);
    float3 i2 = max(g.xyz, l.zxy);

    float3 x1 = x0 - i1 + C.xxx;
    float3 x2 = x0 - i2 + C.yyy;
    float3 x3 = x0 - D.yyy;

    i = VFXMod289_3(i);
    float4 p = VFXPermute4(
        VFXPermute4(
            VFXPermute4(i.z + float4(0.0, i1.z, i2.z, 1.0)) +
            i.y + float4(0.0, i1.y, i2.y, 1.0)) +
        i.x + float4(0.0, i1.x, i2.x, 1.0));

    const float n_ = 0.142857142857;
    const float3 ns = n_ * D.wyz - D.xzx;

    float4 j = p - 49.0 * floor(p * ns.z * ns.z);

    float4 x_ = floor(j * ns.z);
    float4 y_ = floor(j - 7.0 * x_);

    float4 x = x_ * ns.x + ns.yyyy;
    float4 y = y_ * ns.x + ns.yyyy;
    float4 h = 1.0 - abs(x) - abs(y);

    float4 b0 = float4(x.xy, y.xy);
    float4 b1 = float4(x.zw, y.zw);

    float4 s0 = floor(b0) * 2.0 + 1.0;
    float4 s1 = floor(b1) * 2.0 + 1.0;
    float4 sh = -step(h, float4(0.0, 0.0, 0.0, 0.0));

    float4 a0 = b0.xzyw + s0.xzyw * sh.xxyy;
    float4 a1 = b1.xzyw + s1.xzyw * sh.zzww;

    float3 p0 = float3(a0.xy, h.x);
    float3 p1 = float3(a0.zw, h.y);
    float3 p2 = float3(a1.xy, h.z);
    float3 p3 = float3(a1.zw, h.w);

    float4 norm = VFXTaylorInvSqrt4(float4(dot(p0, p0), dot(p1, p1), dot(p2, p2), dot(p3, p3)));
    p0 *= norm.x;
    p1 *= norm.y;
    p2 *= norm.z;
    p3 *= norm.w;

    float4 m = max(0.6 - float4(dot(x0, x0), dot(x1, x1), dot(x2, x2), dot(x3, x3)), 0.0);
    m = m * m;
    return 42.0 * dot(m * m, float4(dot(p0, x0), dot(p1, x1), dot(p2, x2), dot(p3, x3)));
}

float VFXCurlFBM(float3 p, uint octaves, float lacunarity, float persistence) {
    if (octaves <= 1u) {
        return VFXSimplexNoise3D(p);
    }
    float total = 0.0;
    float amplitude = 1.0;
    float maxAmplitude = 0.0;
    float3 freqPos = p;
    uint cap = min(octaves, 8u);
    [loop]
    for (uint i = 0u; i < cap; ++i) {
        total += VFXSimplexNoise3D(freqPos) * amplitude;
        maxAmplitude += amplitude;
        amplitude *= persistence;
        freqPos *= lacunarity;
    }
    return (maxAmplitude > 0.0) ? (total / maxAmplitude) : 0.0;
}

float3 VFXCurlVectorPotential(float3 p, uint octaves, float lacunarity, float persistence) {
    const float3 offsetY = float3(31.4159265, -47.8530718, 12.9876543);
    const float3 offsetZ = float3(-61.1234567, 73.4567891, -89.0123456);
    if (octaves <= 1u) {
        return float3(
            VFXSimplexNoise3D(p),
            VFXSimplexNoise3D(p + offsetY),
            VFXSimplexNoise3D(p + offsetZ));
    }
    return float3(
        VFXCurlFBM(p, octaves, lacunarity, persistence),
        VFXCurlFBM(p + offsetY, octaves, lacunarity, persistence),
        VFXCurlFBM(p + offsetZ, octaves, lacunarity, persistence));
}

float3 VFXEvaluateCurlNoise(float3 pos, float frequency, float strength,
                            uint octaves, float lacunarity, float persistence) {
    if (strength == 0.0) {
        return float3(0.0, 0.0, 0.0);
    }
    float3 p = pos * frequency;
    const float eps = 0.001;
    const float inv2Eps = 1.0 / (2.0 * eps);

    float3 pxPlus  = VFXCurlVectorPotential(p + float3(eps, 0.0, 0.0), octaves, lacunarity, persistence);
    float3 pxMinus = VFXCurlVectorPotential(p - float3(eps, 0.0, 0.0), octaves, lacunarity, persistence);
    float3 pyPlus  = VFXCurlVectorPotential(p + float3(0.0, eps, 0.0), octaves, lacunarity, persistence);
    float3 pyMinus = VFXCurlVectorPotential(p - float3(0.0, eps, 0.0), octaves, lacunarity, persistence);
    float3 pzPlus  = VFXCurlVectorPotential(p + float3(0.0, 0.0, eps), octaves, lacunarity, persistence);
    float3 pzMinus = VFXCurlVectorPotential(p - float3(0.0, 0.0, eps), octaves, lacunarity, persistence);

    float dPsi_z_dy = (pyPlus.z - pyMinus.z) * inv2Eps;
    float dPsi_y_dz = (pzPlus.y - pzMinus.y) * inv2Eps;
    float dPsi_x_dz = (pzPlus.x - pzMinus.x) * inv2Eps;
    float dPsi_z_dx = (pxPlus.z - pxMinus.z) * inv2Eps;
    float dPsi_y_dx = (pxPlus.y - pxMinus.y) * inv2Eps;
    float dPsi_x_dy = (pyPlus.x - pyMinus.x) * inv2Eps;

    return float3(dPsi_z_dy - dPsi_y_dz, dPsi_x_dz - dPsi_z_dx, dPsi_y_dx - dPsi_x_dy) * strength;
}

float3 VFXEvaluateCurlNoiseAnimated(float3 pos, float time, float frequency, float strength,
                                    float3 scrollSpeed, uint octaves, float lacunarity, float persistence) {
    if (strength == 0.0) {
        return float3(0.0, 0.0, 0.0);
    }
    return VFXEvaluateCurlNoise(pos + scrollSpeed * time, frequency, strength, octaves, lacunarity, persistence);
}

float3 VFXSampleCurlNoise3D(float3 p) {
    return VFXEvaluateCurlNoise(p, 1.0, 1.0, 1u, 2.0, 0.5);
}

float3 KiteEvalForceField(VFXGpuForceField f, float3 p, float3 v, float time) {
    if (f.Type == 0u) {
        float effectiveSpeed = f.DirectionAndStrength.w;
        if (f.Params0.y > 0.0 && f.Params0.z > 0.0) {
            effectiveSpeed *= (1.0 + f.Params0.z * sin(f.Params0.y * time));
        }
        float3 windVelocity = f.DirectionAndStrength.xyz * effectiveSpeed;
        return (windVelocity - v) * f.Params0.x;
    }
    if (f.Type == 1u) {
        return float3(0.0, f.DirectionAndStrength.w, 0.0);
    }
    if (f.Type == 2u) {
        float3 delta = f.PositionAndRadius.xyz - p;
        float dist = length(delta);
        float radius = f.PositionAndRadius.w;
        if (dist < 1e-4 || (radius > 0.0 && dist > radius)) {
            return float3(0.0, 0.0, 0.0);
        }
        float falloffFactor = 1.0;
        if (radius > 0.0) {
            if (f.Falloff == 1u) {
                falloffFactor = 1.0 - (dist / radius);
            } else if (f.Falloff == 2u) {
                falloffFactor = 1.0 / (1.0 + dist * dist);
            }
        }
        return (delta / dist) * (f.DirectionAndStrength.w * falloffFactor);
    }
    if (f.Type == 3u) {
        float axLen = length(f.DirectionAndStrength.xyz);
        float3 axis = (axLen > 1e-5) ? (f.DirectionAndStrength.xyz / axLen) : float3(0.0, 1.0, 0.0);
        float3 delta = p - f.PositionAndRadius.xyz;
        float axialProj = dot(delta, axis);
        float3 radialVec = delta - axis * axialProj;
        float r = length(radialVec);
        float radius = f.PositionAndRadius.w;
        if (r < 1e-4 || (radius > 0.0 && r > radius)) {
            return float3(0.0, 0.0, 0.0);
        }
        float3 radialDir = radialVec / r;
        float3 tangentRaw = cross(axis, radialDir);
        float tLen = length(tangentRaw);
        float3 tangentDir = (tLen > 1e-5) ? (tangentRaw / tLen) : float3(1.0, 0.0, 0.0);
        float falloffFactor = (radius > 0.0) ? (1.0 - (r / radius)) : 1.0;
        float3 tangentialForce = tangentDir * f.DirectionAndStrength.w;
        float3 suctionForce = -radialDir * f.Params0.w;
        float3 liftForce = axis * f.AxialLift;
        return (tangentialForce + suctionForce + liftForce) * falloffFactor;
    }
    return float3(0.0, 0.0, 0.0);
}

#endif // KITE_VFX_SIM_PARITY_COMMON_HLSLI
