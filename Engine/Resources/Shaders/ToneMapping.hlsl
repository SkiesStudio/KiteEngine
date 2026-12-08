// =============================================================================
// ToneMapping.hlsl - Unified D3D12 (DXIL) & Vulkan 1.3 (SPIR-V) Post-Processing Pass
// Film-Grade Tone Mapping (ACES, Reinhard, Uncharted 2, Linear, AgX, ACES 2.0),
// Bradford White Balance, Lift/Gamma/Gain, 3D LUT Grading & Exact IEC 61966-2-1 sRGB OETF
// =============================================================================

// -----------------------------------------------------------------------------
// Constant Buffer (b0, space 0) - Hardware 256-byte CBV aligned
// -----------------------------------------------------------------------------
cbuffer ToneMappingConstants : register(b0, space0) {
    float4 u_Params;               // x: Exposure, y: Gamma, z: ToneMappingMode (0..5), w: WhitePoint
    float4 u_ColorGrading;         // x: Contrast, y: Saturation, z: VignetteIntensity, w: ColorLUTIntensity
    float4 u_FlagsAndWhiteBalance; // x: UseAutoExposure, y: AgXPunchy, z: WBTempK, w: WBTint
    float4 u_ColorLift;            // xyz: Lift, w: ExposureCompensationScale
    float4 u_ColorGamma;           // xyz: Gamma, w: LUTDimension
    float4 u_ColorGain;            // xyz: Gain, w: UseExactSRGBOETF (>= 0.5)
    float4 u_Reserved[10];         // 160 bytes padding -> Total: 256 bytes (CBV aligned)
};

// -----------------------------------------------------------------------------
// Descriptor Set (Space 1)
// Texture t0: HDR scene; t1: one-pixel adapted exposure; t2: 32x32x32 3D Color LUT; Sampler s0
// -----------------------------------------------------------------------------
Texture2D         u_HDRTexture           : register(t0, space1);
Texture2D<float4> u_ExposureTexture      : register(t1, space1);
Texture3D<float4> u_ColorLUT             : register(t2, space1);
Texture2D<float4> u_AtmoTransmittanceLUT : register(t3, space1);
Texture2D<float4> u_AtmoSkyViewLUT       : register(t4, space1);
Texture3D<float4> u_AtmoAerialLUT        : register(t5, space1);
TextureCube<float4> u_AtmoDynamicSkyCube : register(t6, space1);
SamplerState      u_LinearSampler        : register(s0, space1);

// -----------------------------------------------------------------------------
// Vertex & Pixel Shader I/O
// -----------------------------------------------------------------------------
struct VSOutput {
    float4 PositionCS : SV_Position;
    float2 TexCoord   : TEXCOORD0;
};

// =============================================================================
// VERTEX SHADER - Fullscreen Triangle via SV_VertexID (Zero Vertex Buffers)
// =============================================================================
VSOutput VSMain(uint vertexID : SV_VertexID) {
    VSOutput output;
    float2 uv = float2((vertexID << 1) & 2, vertexID & 2);
    output.TexCoord = uv;
    output.PositionCS = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return output;
}

// =============================================================================
// WHITE BALANCE (CIE D-Series / Planckian Chromaticity + Bradford LMS)
// =============================================================================
float2 PlanckianXY(float tempK, float tint) {
    float T = clamp(tempK, 2000.0, 12000.0);
    float T2 = T * T;
    float T3 = T2 * T;
    float x = (T <= 4000.0)
        ? (-0.2661239e9 / T3 - 0.2343589e6 / T2 + 0.8776956e3 / T + 0.179910)
        : (-3.0258469e9 / T3 + 2.1070379e6 / T2 + 0.2226347e3 / T + 0.240390);
    float x2 = x * x;
    float x3 = x2 * x;
    float y;
    if (T <= 2222.0) {
        y = -1.1063814 * x3 - 1.34811020 * x2 + 2.18555832 * x - 0.20219683;
    } else if (T <= 4000.0) {
        y = -0.9549476 * x3 - 1.37418593 * x2 + 2.09137015 * x - 0.16748867;
    } else {
        y = 3.0817580 * x3 - 5.87338670 * x2 + 3.75112997 * x - 0.37001483;
    }
    y = clamp(y + tint * 0.05, 0.05, 0.95);
    return float2(x, y);
}

float3 ApplyWhiteBalance(float3 color, float temperatureK, float tint) {
    if (abs(temperatureK - 6500.0) <= 1.0 && abs(tint) <= 1e-4) {
        return color;
    }

    static const float3x3 kRec709ToXYZ = float3x3(
        0.4124564, 0.3575761, 0.1804375,
        0.2126729, 0.7151522, 0.0721750,
        0.0193339, 0.1191920, 0.9503041
    );
    static const float3x3 kXYZToRec709 = float3x3(
         3.2404542, -1.5371385, -0.4985314,
        -0.9692660,  1.8760108,  0.0415560,
         0.0556434, -0.2040259,  1.0572252
    );
    static const float3x3 kXYZToLMS = float3x3(
         0.8951000,  0.2664000, -0.1614000,
        -0.7502000,  1.7135000,  0.0367000,
         0.0389000, -0.0685000,  1.0296000
    );
    static const float3x3 kLMSToXYZ = float3x3(
         0.9869929, -0.1470543,  0.1599627,
         0.4323053,  0.5183603,  0.0492912,
        -0.0085287,  0.0400428,  0.9684867
    );

    float2 refXY = PlanckianXY(6500.0, 0.0);
    float2 curXY = PlanckianXY(temperatureK, tint);
    float3 refXYZ = float3(refXY.x / refXY.y, 1.0, (1.0 - refXY.x - refXY.y) / refXY.y);
    float3 curXYZ = float3(curXY.x / curXY.y, 1.0, (1.0 - curXY.x - curXY.y) / curXY.y);

    float3 refLMS = mul(kXYZToLMS, refXYZ);
    float3 curLMS = max(mul(kXYZToLMS, curXYZ), float3(1e-4, 1e-4, 1e-4));
    float3 adaptScale = refLMS / curLMS;

    float3 xyz = mul(kRec709ToXYZ, max(color, 0.0.xxx));
    float3 lms = mul(kXYZToLMS, xyz) * adaptScale;
    float3 adaptedRec709 = mul(kXYZToRec709, mul(kLMSToXYZ, lms));
    return max(adaptedRec709, 0.0.xxx);
}

// =============================================================================
// FILM-GRADE TONE MAPPING CURVES
// =============================================================================

// 0. ACES Filmic Tone Mapping (Krzysztof Narkowicz analytical approximation)
float3 ToneMapACES(float3 x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

// 1. Extended Reinhard Operator with Configurable White Point W
float3 ToneMapReinhardExtended(float3 x, float whitePoint) {
    float w2 = max(whitePoint * whitePoint, 0.01);
    return saturate((x * (1.0 + x / w2)) / (1.0 + x));
}

// 2. Uncharted 2 Filmic Curve (John Hable / Naughty Dog)
float3 Uncharted2Tonemap(float3 x) {
    const float A = 0.15;
    const float B = 0.50;
    const float C = 0.10;
    const float D = 0.20;
    const float E = 0.02;
    const float F = 0.30;
    return ((x * (A * x + C * B) + D * E) / (x * (A * x + B) + D * F)) - (E / F);
}

float3 ToneMapUncharted2(float3 x, float whitePoint) {
    const float exposureBias = 2.0;
    float3 curr = Uncharted2Tonemap(x * exposureBias);
    float W = (whitePoint > 0.01) ? whitePoint : 11.2;
    float3 whiteScale = 1.0 / Uncharted2Tonemap(W.xxx);
    return saturate(curr * whiteScale);
}

// 4. AgX Tone Mapper (Troy Sobotka AgX with inset/outset & optional Punchy look)
float3 AgXDefaultContrastApprox(float3 x) {
    float3 x2 = x * x;
    float3 x4 = x2 * x2;
    return + 15.5     * x4 * x2
           - 40.14    * x4 * x
           + 31.96    * x4
           - 6.868    * x2 * x
           + 0.4298   * x2
           + 0.1191   * x
           - 0.00232;
}

float3 ToneMapAgX(float3 color, bool punchy) {
    static const float3x3 agxInset = float3x3(
        0.842479062253094,  0.0784335999999992, 0.0792237451477643,
        0.0423282422610123, 0.878468636469772,  0.0791661274605434,
        0.0423756549057051, 0.0784336,          0.879142973793104
    );
    static const float3x3 agxOutset = float3x3(
         1.19687900512017,  -0.0980208811401368, -0.0990297440797205,
        -0.0528968517574562, 1.15190312990417,   -0.0989611768448433,
        -0.0529716355144438,-0.0980434501171241,  1.15107367264116
    );
    static const float minEv = -12.47393;
    static const float maxEv =  4.026069;

    float3 val = mul(agxInset, max(color, 0.0.xxx));
    val = clamp(log2(max(val, 1e-10.xxx)), minEv, maxEv);
    val = (val - minEv) / (maxEv - minEv);
    val = AgXDefaultContrastApprox(val);

    if (punchy) {
        const float3 lw = float3(0.2126, 0.7152, 0.0722);
        float luma = dot(val, lw);
        float3 power = float3(1.35, 1.35, 1.35);
        val = pow(max(val, 0.0.xxx), power);
        val = luma.xxx + 1.4 * (val - luma.xxx);
    }

    val = mul(agxOutset, val);
    return pow(saturate(val), 2.2);
}

// 5. ACES 2.0 Filmic Tone Mapper (AP1 Gamut Compression + Smooth Path-to-White Tonescale)
float3 ApplyACESReferenceGamutCompressAP1(float3 ap1) {
    float ach = max(ap1.r, max(ap1.g, ap1.b));
    if (ach <= 1e-6) {
        return max(ap1, 0.0.xxx);
    }
    float3 dist = (ach.xxx - ap1) / ach;
    static const float3 lim = float3(1.147, 1.264, 1.312);
    static const float3 thr = float3(0.815, 0.803, 0.880);
    static const float power = 1.2;

    float3 cd = dist;
    [unroll]
    for (int i = 0; i < 3; ++i) {
        if (dist[i] > thr[i]) {
            float t = (dist[i] - thr[i]) / max(lim[i] - thr[i], 1e-4);
            float scale = (lim[i] - thr[i]) / pow(1.0 + pow(max(t, 0.0), power), 1.0 / power);
            cd[i] = thr[i] + scale;
        }
    }
    return max(ach.xxx - cd * ach, 0.0.xxx);
}

float3 ToneMapACES2(float3 color) {
    static const float3x3 kRec709ToAP1 = float3x3(
        0.61319, 0.33951, 0.04737,
        0.07021, 0.91634, 0.01345,
        0.02062, 0.10957, 0.86961
    );
    static const float3x3 kAP1ToRec709 = float3x3(
         1.70505, -0.62179, -0.08326,
        -0.13026,  1.14080, -0.01055,
        -0.02400, -0.12897,  1.15297
    );
    static const float3 kAP1LumaWeights = float3(0.2722287, 0.6740818, 0.0536895);

    float3 ap1 = mul(kRec709ToAP1, max(color, 0.0.xxx));
    ap1 = ApplyACESReferenceGamutCompressAP1(ap1);

    // ACES 2.0 Daniele-Siragusano Michaelis-Menten achromatic tonescale with highlight path-to-white
    float Y = max(dot(ap1, kAP1LumaWeights), 0.0);
    float f = 1.01 * pow(Y / (Y + 0.82), 1.15);
    float mappedY = (f * f) / (f + 0.01);

    float3 normAP1 = (Y > 1e-6) ? (ap1 / Y) : 1.0.xxx;
    float desat = saturate(pow(mappedY, 2.2) * 0.65);
    float3 compressedAP1 = lerp(normAP1, 1.0.xxx, desat) * mappedY;

    float3 rec709 = mul(kAP1ToRec709, compressedAP1);
    float recLuma = max(dot(rec709, float3(0.2126, 0.7152, 0.0722)), 0.0);
    float minChan = min(rec709.r, min(rec709.g, rec709.b));
    if (minChan < 0.0 && recLuma > 1e-5) {
        float t = recLuma / max(recLuma - minChan, 1e-5);
        rec709 = lerp(recLuma.xxx, rec709, t);
    }
    return saturate(rec709);
}

// =============================================================================
// LIFT / GAMMA / GAIN, GRADING, LUT & EXACT IEC 61966-2-1 sRGB OETF
// =============================================================================
float3 ApplyLiftGammaGain(float3 color, float3 lift, float3 gammaVec, float3 gain) {
    if (all(abs(lift) <= 1e-4) && all(abs(gammaVec - 1.0) <= 1e-4) && all(abs(gain - 1.0) <= 1e-4)) {
        return color;
    }
    float3 graded = saturate(color * gain + lift);
    float3 safeGamma = max(gammaVec, float3(0.05, 0.05, 0.05));
    return pow(max(graded, 0.0.xxx), 1.0 / safeGamma);
}

float3 ApplyColorGrading(float3 color, float2 uv, float contrast, float saturation, float vignette) {
    if (abs(contrast - 1.0) > 0.001) {
        color = saturate((color - 0.5) * contrast + 0.5);
    }
    if (abs(saturation - 1.0) > 0.001) {
        float luma = dot(color, float3(0.2126, 0.7152, 0.0722));
        color = saturate(lerp(luma.xxx, color, saturation));
    }
    if (vignette > 0.001) {
        float2 coord = (uv - 0.5) * 2.0;
        float dist = length(coord);
        float vig = smoothstep(0.8, 0.8 - vignette * 0.45, dist);
        color *= vig;
    }
    return color;
}

float3 LinearToSRGBExact(float3 c) {
    float3 clamped = saturate(c);
    float3 lo = clamped * 12.92;
    float3 hi = 1.055 * pow(max(clamped, 1e-7.xxx), 1.0 / 2.4) - 0.055;
    return select(clamped <= 0.0031308.xxx, lo, hi);
}

// =============================================================================
// PIXEL SHADER - Photometric Exposure, Cinema Grading & sRGB Display Transfer
// =============================================================================
float4 PSMain(VSOutput input) : SV_Target {
    int atmoDebugMode = (int)(u_Reserved[0].x + 0.5);
    if (atmoDebugMode > 0 && atmoDebugMode <= 4) {
        float2 debugUV = clamp(input.TexCoord, float2(0.0, 0.0), float2(1.0, 1.0));
        float3 debugLinear = float3(0.0, 0.0, 0.0);
        if (atmoDebugMode == 1) {
            debugLinear = saturate(u_AtmoTransmittanceLUT.SampleLevel(u_LinearSampler, debugUV, 0.0).rgb);
            return float4(LinearToSRGBExact(debugLinear), 1.0);
        } else if (atmoDebugMode == 2) {
            debugLinear = max(u_AtmoSkyViewLUT.SampleLevel(u_LinearSampler, debugUV, 0.0).rgb, 0.0.xxx);
            float debugExp = (u_Params.x > 0.0) ? u_Params.x : 1.0;
            return float4(LinearToSRGBExact(ToneMapACES(debugLinear * debugExp)), 1.0);
        } else if (atmoDebugMode == 3) {
            float4 apSample = u_AtmoAerialLUT.SampleLevel(u_LinearSampler, float3(debugUV.x, debugUV.y, 0.5), 0.0);
            if (debugUV.y > 0.88) {
                float4 apSliceTrans = u_AtmoAerialLUT.SampleLevel(u_LinearSampler, float3(0.5, 0.5, debugUV.x), 0.0);
                float tVal = saturate(apSliceTrans.a);
                return float4(LinearToSRGBExact(tVal.xxx), 1.0);
            }
            float debugExp = (u_Params.x > 0.0) ? u_Params.x : 1.0;
            return float4(LinearToSRGBExact(ToneMapACES(max(apSample.rgb, 0.0.xxx) * debugExp * 2.0)), 1.0);
        } else {
            float phi = debugUV.x * 6.283185307 - 3.141592654;
            float theta = (1.0 - debugUV.y) * 3.141592654;
            float sinT = sin(theta);
            float3 dir = float3(sinT * cos(phi), cos(theta), sinT * sin(phi));
            debugLinear = max(u_AtmoDynamicSkyCube.SampleLevel(u_LinearSampler, dir, 0.0).rgb, 0.0.xxx);
            float debugExp = (u_Params.x > 0.0) ? u_Params.x : 1.0;
            return float4(LinearToSRGBExact(ToneMapACES(debugLinear * debugExp)), 1.0);
        }
    }

    float4 hdrSample = u_HDRTexture.Sample(u_LinearSampler, input.TexCoord);
    float3 hdrColor = hdrSample.rgb;

    // 1. Photometric / EV100 Exposure + Compensation
    float exposure = (u_Params.x > 0.0) ? u_Params.x : 1.0;
    if (u_FlagsAndWhiteBalance.x > 0.5) {
        float adapted = u_ExposureTexture.Load(int3(0, 0, 0)).r;
        exposure = (isfinite(adapted) && adapted > 0.0) ? adapted : exposure;
    }
    float evCompScale = (u_ColorLift.w > 0.0) ? u_ColorLift.w : 1.0;
    float3 exposed = hdrColor * (exposure * evCompScale);

    // 2. Bradford White Balance in Scene-Linear Space
    exposed = ApplyWhiteBalance(exposed, u_FlagsAndWhiteBalance.z, u_FlagsAndWhiteBalance.w);

    // 3. Film-Grade Tone Mapping Operator Selection
    int mode = (int)u_Params.z;
    float whitePoint = (u_Params.w > 0.0) ? u_Params.w : 4.0;
    float3 mappedColor;

    if (mode == 0) {
        mappedColor = ToneMapACES(exposed);
    } else if (mode == 1) {
        mappedColor = ToneMapReinhardExtended(exposed, whitePoint);
    } else if (mode == 2) {
        mappedColor = ToneMapUncharted2(exposed, whitePoint);
    } else if (mode == 4) {
        mappedColor = ToneMapAgX(exposed, u_FlagsAndWhiteBalance.y > 0.5);
    } else if (mode == 5) {
        mappedColor = ToneMapACES2(exposed);
    } else {
        mappedColor = saturate(exposed);
    }

    // 4. Primary Lift/Gamma/Gain & Contrast/Saturation/Vignette Grading
    mappedColor = ApplyLiftGammaGain(mappedColor, u_ColorLift.xyz, u_ColorGamma.xyz, u_ColorGain.xyz);
    float contrast = (u_ColorGrading.x > 0.0) ? u_ColorGrading.x : 1.0;
    float saturation = (u_ColorGrading.y > 0.0) ? u_ColorGrading.y : 1.0;
    float vignette = u_ColorGrading.z;
    mappedColor = ApplyColorGrading(mappedColor, input.TexCoord, contrast, saturation, vignette);

    // 5. Display OETF (Exact IEC 61966-2-1 sRGB by default at Gamma 2.2)
    float gamma = (u_Params.y > 0.0) ? u_Params.y : 2.2;
    float3 displayColor;
    if (u_ColorGain.w >= 0.5 && abs(gamma - 2.2) <= 0.01) {
        displayColor = LinearToSRGBExact(mappedColor);
    } else {
        displayColor = pow(max(mappedColor, float3(0.0, 0.0, 0.0)), 1.0 / gamma);
    }

    // 6. 32x32x32 3D LUT Color Grading in sRGB Space
    float lutIntensity = saturate(u_ColorGrading.w);
    if (lutIntensity > 0.001) {
        float lutDim = max(u_ColorGamma.w, 2.0);
        float3 lutUVW = saturate(displayColor) * ((lutDim - 1.0) / lutDim) + (0.5 / lutDim);
        float3 lutSample = u_ColorLUT.SampleLevel(u_LinearSampler, lutUVW, 0.0).rgb;
        displayColor = lerp(displayColor, saturate(lutSample), lutIntensity);
    }

    // 7. Interleaved Gradient Noise (IGN) 1-LSB dithering to suppress 8-bit sky/gradient contours
    float ign = frac(52.9829189 * frac(dot(floor(input.PositionCS.xy), float2(0.06711056, 0.00583715))));
    float triDither = (ign - 0.5) / 255.0;
    float3 ditherMask = step(1e-4.xxx, displayColor) * step(displayColor, (1.0 - 1e-4).xxx);
    displayColor = saturate(displayColor + triDither * ditherMask);

    return float4(displayColor, hdrSample.a);
}
