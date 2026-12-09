// Cascaded wind-coupled JONSWAP / Phillips Ocean Wave Spectrum Synthesis (Compute)
// Outputs:
//   u0 (space2): RGBA16_FLOAT Displacement (.xyz = world XYZ displacement meters, .w = crest folding foam)
//   u1 (space2): RGBA16_FLOAT Normal & Jacobian (.xy = slopeXZ, .z = normalY, .w = Jacobian J)

cbuffer WaterFFTSimConstants : register(b0, space0)
{
    float4 u_WindDirAndSpeed;   // xy = normalized wind XZ, z = windSpeed m/s, w = timeSec
    float4 u_CascadeParams;     // x = domainMeters (e.g. 64m), y = amplitudeMeters, z = choppiness, w = swellWavelength
    uint4  u_GridDimsAndSeeds;  // x = res (e.g. 256), y = numBandModes, z = cascadeIndex, w = flags
};

[[vk::image_format("rgba16f")]]
RWTexture2D<float4> g_OutFFTDisplacement   : register(u0, space2);
[[vk::image_format("rgba16f")]]
RWTexture2D<float4> g_OutFFTNormalJacobian : register(u1, space2);

static const float kFFTPi = 3.14159265359;
static const float kGravity = 9.81;

float Hash21(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}

[numthreads(8, 8, 1)]
void CSWaterFFT(uint3 dtid : SV_DispatchThreadID)
{
    uint res = max(u_GridDimsAndSeeds.x, 1u);
    if (dtid.x >= res || dtid.y >= res)
    {
        return;
    }

    float2 uv = (float2(dtid.xy) + 0.5) / float(res);
    float domainL = max(u_CascadeParams.x, 4.0);
    float2 worldXZ = uv * domainL;

    float2 windDir = u_WindDirAndSpeed.xy;
    float wdLen = length(windDir);
    windDir = (wdLen > 1e-4) ? (windDir / wdLen) : float2(0.8, 0.6);

    float windSpeed = max(u_WindDirAndSpeed.z, 0.5);
    float simTime = u_WindDirAndSpeed.w;
    float ampScale = max(u_CascadeParams.y, 0.01);
    float chop = clamp(u_CascadeParams.z, 0.0, 1.5);
    float baseWL = max(u_CascadeParams.w, 1.5);

    // Deterministic 16-component directional JONSWAP / Stockham synthesis over integer periodic lattice wavevectors
    float3 disp = float3(0.0, 0.0, 0.0);
    float2 grad = float2(0.0, 0.0);
    float dxdx = 0.0;
    float dzdz = 0.0;
    float dxdz = 0.0;

    static const float2 kLatticeK[16] = {
        float2( 1.0,  0.0), float2( 1.0,  1.0), float2( 2.0, -1.0), float2( 2.0,  1.0),
        float2( 3.0,  1.0), float2( 3.0, -2.0), float2( 4.0,  1.0), float2( 4.0, -3.0),
        float2( 5.0,  2.0), float2( 6.0, -2.0), float2( 7.0,  3.0), float2( 8.0, -3.0),
        float2(10.0,  4.0), float2(12.0, -5.0), float2(14.0,  6.0), float2(17.0, -7.0)
    };

    float windFetchL = (windSpeed * windSpeed) / kGravity;
    float baseScale = domainL / max(baseWL, 2.0);
    float sumWeight = 0.0;

    [unroll]
    for (uint i = 0u; i < 16u; ++i)
    {
        float2 rotK = float2(
            kLatticeK[i].x * windDir.x - kLatticeK[i].y * windDir.y,
            kLatticeK[i].x * windDir.y + kLatticeK[i].y * windDir.x
        );
        // Quantize lattice k onto periodic domain cycles so tile wraps seamlessly
        float2 quantizedCycles = round(rotK * max(1.0, round(baseScale * 0.5)));
        if (dot(quantizedCycles, quantizedCycles) < 0.5)
        {
            quantizedCycles = float2(1.0, 0.0);
        }
        float2 kVec = quantizedCycles * ((2.0 * kFFTPi) / domainL);
        float kMag = max(length(kVec), 1e-4);
        float2 kHat = kVec / kMag;

        // Phillips directional weight aligned with wind vector
        float kDotW = dot(kHat, windDir);
        float dirSpread = max(0.08, kDotW * kDotW);
        if (kDotW < 0.0) dirSpread *= 0.25;

        float kl = kMag * max(windFetchL, 1.0);
        float phillips = exp(-1.0 / max(kl * kl, 0.02)) / pow(kMag * domainL * 0.15 + 1.0, 2.2);
        float modeWeight = sqrt(max(phillips * dirSpread, 1e-6)) * exp(-0.08 * float(i));
        sumWeight += modeWeight;

        float omega = sqrt(kGravity * kMag);
        float phaseSeed = Hash21(float2(float(i) * 3.17 + 1.1, float(u_GridDimsAndSeeds.z) * 5.23));
        float phase = dot(kVec, worldXZ) - omega * simTime + phaseSeed * (2.0 * kFFTPi);

        float s, c;
        sincos(phase, s, c);

        float a = ampScale * modeWeight * 0.32;
        float q = (chop * a) * min(1.0, 0.75 / max(kMag * a * 8.0, 1.0));

        disp.y += a * s;
        disp.x += q * kHat.x * c;
        disp.z += q * kHat.y * c;

        grad.x += a * kVec.x * c;
        grad.y += a * kVec.y * c;

        dxdx -= q * kHat.x * kVec.x * s;
        dzdz -= q * kHat.y * kVec.y * s;
        dxdz -= q * kHat.x * kVec.y * s;
    }

    float normFactor = 1.0 / max(sumWeight, 0.1);
    disp *= clamp(normFactor * 1.4, 0.35, 1.35);
    grad *= clamp(normFactor * 1.4, 0.35, 1.35);

    float jDet = (1.0 + dxdx) * (1.0 + dzdz) - dxdz * dxdz;
    float folding = saturate(1.0 - jDet);

    float3 n = normalize(float3(-grad.x, 1.0, -grad.y));
    g_OutFFTDisplacement[dtid.xy] = float4(disp, folding);
    g_OutFFTNormalJacobian[dtid.xy] = float4(n.x, n.z, n.y, clamp(jDet, -1.0, 2.0));
}
