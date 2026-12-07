// =============================================================================
// Kite Engine - VFXSimParityCommon.hlsli
// Exact CPU-parity helpers for 3D Simplex CurlNoise and Bounded ForceFields.
// Matches ThirdParty/glm/glm/gtc/noise.inl, CurlNoise.cpp, and ParticleForceField.cpp.
// =============================================================================

#ifndef KITE_VFX_SIM_PARITY_COMMON_HLSLI
#define KITE_VFX_SIM_PARITY_COMMON_HLSLI

#include "KiteDepthCommon.hlsli"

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

struct VFXGpuCollider {
    float4 Data0;
    float4 Data1;
    float4 Material; // Restitution, Friction, MinBounceSpeed, CollideInside
    uint   Type;     // 0=Plane, 1=Box, 2=Sphere
    uint   Flags;    // bit0=KillOnCollision, bit1=LocalSpace
    float  Pad0;
    float  Pad1;
};

struct VFXGpuEventRecord {
    float3 Position;
    float  Scale;
    float3 Velocity;
    uint   SeedSalt;
    float4 Color;
};

void VFXBounceVelocity(float3 normal, float effRest, float effFric, float minBounceSpeed, inout float3 vel) {
    float vn = dot(vel, normal);
    if (vn < 0.0) {
        float bounceSpeed = -vn * effRest;
        if (bounceSpeed < minBounceSpeed) bounceSpeed = 0.0;
        float3 vt = vel - (vn * normal);
        vt *= clamp(1.0 - effFric, 0.0, 1.0);
        vel = (normal * bounceSpeed) + vt;
    }
}

bool VFXResolveFloorCollision(float floorY, float radius, float effRest, float effFric, float minBounceSpeed,
                              inout float3 pos, inout float3 vel, out float3 outNormal) {
    outNormal = float3(0.0, 1.0, 0.0);
    if (pos.y - radius < floorY) {
        pos.y = floorY + radius;
        VFXBounceVelocity(outNormal, effRest, effFric, minBounceSpeed, vel);
        return true;
    }
    return false;
}

bool VFXResolveAnalyticCollider(VFXGpuCollider c, inout float3 pos, inout float3 vel,
                                float radius, float defRest, float defFric, float minBounceSpeed,
                                out float3 outNormal) {
    outNormal = float3(0.0, 1.0, 0.0);
    float effRest = (c.Material.x >= 0.0) ? c.Material.x : defRest;
    float effFric = (c.Material.y >= 0.0) ? c.Material.y : defFric;
    bool collideInside = (c.Material.w > 0.5);

    if (c.Type == 0u) {
        float nLen = length(c.Data0.xyz);
        float3 n = (nLen > 1e-5) ? (c.Data0.xyz / nLen) : float3(0.0, 1.0, 0.0);
        float dist = dot(n, pos) + c.Data0.w;
        if (dist >= radius) return false;
        pos += n * (radius - dist);
        VFXBounceVelocity(n, effRest, effFric, minBounceSpeed, vel);
        outNormal = n;
        return true;
    }

    if (c.Type == 1u) {
        if (collideInside) {
            float3 effMin = c.Data0.xyz + float3(radius, radius, radius);
            float3 effMax = c.Data1.xyz - float3(radius, radius, radius);
            bool hit = false;
            if (pos.x < effMin.x) {
                pos.x = effMin.x;
                if (vel.x < 0.0) {
                    float b = -vel.x * effRest;
                    vel.x = (b < minBounceSpeed) ? 0.0 : b;
                    vel.yz *= clamp(1.0 - effFric, 0.0, 1.0);
                }
                outNormal = float3(1.0, 0.0, 0.0);
                hit = true;
            } else if (pos.x > effMax.x) {
                pos.x = effMax.x;
                if (vel.x > 0.0) {
                    float b = -vel.x * effRest;
                    vel.x = (-b < minBounceSpeed) ? 0.0 : b;
                    vel.yz *= clamp(1.0 - effFric, 0.0, 1.0);
                }
                outNormal = float3(-1.0, 0.0, 0.0);
                hit = true;
            }
            if (pos.y < effMin.y) {
                pos.y = effMin.y;
                if (vel.y < 0.0) {
                    float b = -vel.y * effRest;
                    vel.y = (b < minBounceSpeed) ? 0.0 : b;
                    vel.xz *= clamp(1.0 - effFric, 0.0, 1.0);
                }
                outNormal = float3(0.0, 1.0, 0.0);
                hit = true;
            } else if (pos.y > effMax.y) {
                pos.y = effMax.y;
                if (vel.y > 0.0) {
                    float b = -vel.y * effRest;
                    vel.y = (-b < minBounceSpeed) ? 0.0 : b;
                    vel.xz *= clamp(1.0 - effFric, 0.0, 1.0);
                }
                outNormal = float3(0.0, -1.0, 0.0);
                hit = true;
            }
            if (pos.z < effMin.z) {
                pos.z = effMin.z;
                if (vel.z < 0.0) {
                    float b = -vel.z * effRest;
                    vel.z = (b < minBounceSpeed) ? 0.0 : b;
                    vel.xy *= clamp(1.0 - effFric, 0.0, 1.0);
                }
                outNormal = float3(0.0, 0.0, 1.0);
                hit = true;
            } else if (pos.z > effMax.z) {
                pos.z = effMax.z;
                if (vel.z > 0.0) {
                    float b = -vel.z * effRest;
                    vel.z = (-b < minBounceSpeed) ? 0.0 : b;
                    vel.xy *= clamp(1.0 - effFric, 0.0, 1.0);
                }
                outNormal = float3(0.0, 0.0, -1.0);
                hit = true;
            }
            return hit;
        } else {
            float3 expMin = c.Data0.xyz - float3(radius, radius, radius);
            float3 expMax = c.Data1.xyz + float3(radius, radius, radius);
            if (pos.x >= expMin.x && pos.x <= expMax.x &&
                pos.y >= expMin.y && pos.y <= expMax.y &&
                pos.z >= expMin.z && pos.z <= expMax.z) {
                float dMinX = pos.x - expMin.x;
                float dMaxX = expMax.x - pos.x;
                float dMinY = pos.y - expMin.y;
                float dMaxY = expMax.y - pos.y;
                float dMinZ = pos.z - expMin.z;
                float dMaxZ = expMax.z - pos.z;
                float minD = min(min(dMinX, dMaxX), min(min(dMinY, dMaxY), min(dMinZ, dMaxZ)));
                if (minD == dMinX) { outNormal = float3(-1.0, 0.0, 0.0); pos.x = expMin.x; }
                else if (minD == dMaxX) { outNormal = float3(1.0, 0.0, 0.0); pos.x = expMax.x; }
                else if (minD == dMinY) { outNormal = float3(0.0, -1.0, 0.0); pos.y = expMin.y; }
                else if (minD == dMaxY) { outNormal = float3(0.0, 1.0, 0.0); pos.y = expMax.y; }
                else if (minD == dMinZ) { outNormal = float3(0.0, 0.0, -1.0); pos.z = expMin.z; }
                else { outNormal = float3(0.0, 0.0, 1.0); pos.z = expMax.z; }
                VFXBounceVelocity(outNormal, effRest, effFric, minBounceSpeed, vel);
                return true;
            }
            return false;
        }
    }

    if (c.Type == 2u) {
        float sRad = c.Data0.w;
        if (sRad <= 0.0) return false;
        float3 rel = pos - c.Data0.xyz;
        float dist = length(rel);
        if (collideInside) {
            float limit = max(0.0, sRad - radius);
            if (dist <= limit) return false;
            float3 n = (dist > 1e-6) ? (-rel / dist) : float3(0.0, 1.0, 0.0);
            pos = c.Data0.xyz - n * limit;
            VFXBounceVelocity(n, effRest, effFric, minBounceSpeed, vel);
            outNormal = n;
            return true;
        } else {
            float minAllowed = sRad + radius;
            if (dist >= minAllowed) return false;
            float3 n = (dist > 1e-6) ? (rel / dist) : float3(0.0, 1.0, 0.0);
            pos = c.Data0.xyz + n * minAllowed;
            VFXBounceVelocity(n, effRest, effFric, minBounceSpeed, vel);
            outNormal = n;
            return true;
        }
    }
    return false;
}

float3 VFXReconstructWorldFromDepth(float2 uvCoord, float rawD, float4x4 invVP) {
    float2 ndc = float2(uvCoord.x * 2.0 - 1.0, 1.0 - uvCoord.y * 2.0);
    float4 h = mul(invVP, float4(ndc, rawD, 1.0));
    float safeW = (abs(h.w) > 1e-6) ? h.w : (h.w < 0.0 ? -1e-6 : 1e-6);
    return h.xyz / safeW;
}

bool VFXResolveDepthCollision(Texture2D<float> depthTex,
                              SamplerState ptSampler,
                              float4x4 prevVP,
                              float4x4 prevInvVP,
                              float4x4 prevProj,
                              float4 depthDims,
                              float4 camPosAndFlags,
                              float radius,
                              float thickness,
                              float effRest,
                              float effFric,
                              float minBounceSpeed,
                              inout float3 posWS,
                              inout float3 velWS,
                              out float3 outNormal) {
    outNormal = float3(0.0, 1.0, 0.0);
    if (camPosAndFlags.w <= 0.5) return false;

    float4 clip = mul(prevVP, float4(posWS, 1.0));
    if (clip.w <= 1e-4) return false;
    float2 ndc = clip.xy / clip.w;
    float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) return false;

    float pNDCz = clip.z / clip.w;
    if (pNDCz <= 0.0 || pNDCz > 1.0) return false;

    float dC = depthTex.SampleLevel(ptSampler, uv, 0.0);
    if (!KiteIsValidSceneDepth(dC)) return false;

    float sceneLinZ = KiteLinearizeSceneDepth(dC, prevProj);
    float particleLinZ = KiteLinearizeSceneDepth(pNDCz, prevProj);
    float pen = (particleLinZ + radius) - sceneLinZ;
    if (pen <= 0.0 || pen > max(thickness, radius + 0.05)) return false;

    float3 pC = VFXReconstructWorldFromDepth(uv, dC, prevInvVP);
    float2 texel = depthDims.zw;

    float2 uvL = saturate(uv - float2(texel.x, 0.0));
    float2 uvR = saturate(uv + float2(texel.x, 0.0));
    float2 uvU = saturate(uv - float2(0.0, texel.y));
    float2 uvD = saturate(uv + float2(0.0, texel.y));

    float dL = depthTex.SampleLevel(ptSampler, uvL, 0.0);
    float dR = depthTex.SampleLevel(ptSampler, uvR, 0.0);
    float dU = depthTex.SampleLevel(ptSampler, uvU, 0.0);
    float dD = depthTex.SampleLevel(ptSampler, uvD, 0.0);

    bool validL = KiteIsValidSceneDepth(dL);
    bool validR = KiteIsValidSceneDepth(dR);
    bool validU = KiteIsValidSceneDepth(dU);
    bool validD = KiteIsValidSceneDepth(dD);

    float errL = validL ? abs(KiteLinearizeSceneDepth(dL, prevProj) - sceneLinZ) : 1e30;
    float errR = validR ? abs(KiteLinearizeSceneDepth(dR, prevProj) - sceneLinZ) : 1e30;
    float errU = validU ? abs(KiteLinearizeSceneDepth(dU, prevProj) - sceneLinZ) : 1e30;
    float errD = validD ? abs(KiteLinearizeSceneDepth(dD, prevProj) - sceneLinZ) : 1e30;

    float3 dPosX = float3(0.0, 0.0, 0.0);
    if (validR || validL) {
        if (errR <= errL) dPosX = VFXReconstructWorldFromDepth(uvR, dR, prevInvVP) - pC;
        else dPosX = pC - VFXReconstructWorldFromDepth(uvL, dL, prevInvVP);
    }
    float3 dPosY = float3(0.0, 0.0, 0.0);
    if (validD || validU) {
        if (errD <= errU) dPosY = VFXReconstructWorldFromDepth(uvD, dD, prevInvVP) - pC;
        else dPosY = pC - VFXReconstructWorldFromDepth(uvU, dU, prevInvVP);
    }

    float3 viewDir = camPosAndFlags.xyz - pC;
    float viewLen = length(viewDir);
    float3 fallbackN = (viewLen > 1e-5) ? (viewDir / viewLen) : float3(0.0, 1.0, 0.0);

    float3 nRaw = cross(dPosY, dPosX);
    float nLen = length(nRaw);
    float3 normal = (nLen > 1e-5) ? (nRaw / nLen) : fallbackN;
    if (dot(normal, fallbackN) < 0.0) normal = -normal;

    float signedDist = dot(posWS - pC, normal);
    if (signedDist < radius) {
        posWS += normal * (radius - signedDist);
    }
    VFXBounceVelocity(normal, effRest, effFric, minBounceSpeed, velWS);
    outNormal = normal;
    return true;
}

#endif // KITE_VFX_SIM_PARITY_COMMON_HLSLI
