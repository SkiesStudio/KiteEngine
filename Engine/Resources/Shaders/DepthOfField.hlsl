// =============================================================================
// DepthOfField.hlsl - Unified D3D12 (DXIL) & Vulkan 1.3 (SPIR-V) Bokeh DOF
// Thin-lens physically parameterized Circle of Confusion (near/far field gather)
// =============================================================================

#include "KiteDepthCommon.hlsli"

cbuffer DOFConstants : register(b0, space0) {
    float4x4 u_Projection;
    float4   u_ScreenSize; // x: Width, y: Height, z: 1/Width, w: 1/Height
    float4   u_DOFParams;  // x: FocusDistM, y: FocalLengthM, z: Aperture, w: SensorHeightM
    float4   u_BlurParams; // x: MaxBlurRadiusPx, y: SampleCount, z: NearPlane, w: FarPlane
    float4   u_Reserved[9];
};

Texture2D        u_ColorTexture  : register(t0, space1);
Texture2D<float> u_DepthTexture  : register(t1, space1);
SamplerState     u_LinearSampler : register(s0, space1);
SamplerState     u_PointSampler  : register(s1, space1);

struct VSOutput {
    float4 PositionCS : SV_Position;
    float2 TexCoord   : TEXCOORD0;
};

VSOutput VSMain(uint vertexID : SV_VertexID) {
    VSOutput output;
    float2 uv = float2((vertexID << 1) & 2, vertexID & 2);
    output.TexCoord = uv;
    output.PositionCS = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return output;
}

float3 SanitizeHDR(float3 c) {
    return (any(isnan(c)) || any(isinf(c))) ? float3(0.0, 0.0, 0.0) : min(max(c, 0.0.xxx), 65000.0.xxx);
}

float ComputeLinearDepthMeters(float rawDepth) {
    if (KiteIsSkyDepth(rawDepth)) {
        return max(u_BlurParams.w, 1000.0);
    }
    float dist = KiteLinearizeSceneDepth(rawDepth, u_Projection);
    if (!isfinite(dist) || dist <= 0.0) {
        return max(u_BlurParams.z, 0.05);
    }
    return clamp(dist, max(u_BlurParams.z, 0.05), max(u_BlurParams.w, 1000.0));
}

// Signed thin-lens Circle of Confusion in pixels (<0 near-field, >0 far-field, 0 in focus)
float ComputeSignedCoCPixels(float rawDepth) {
    float D = ComputeLinearDepthMeters(rawDepth);
    float focusDist = max(u_DOFParams.x, 0.1);
    float focalLen = clamp(u_DOFParams.y, 0.005, 0.5);
    float aperture = max(u_DOFParams.z, 0.7);
    float sensorHeight = max(u_DOFParams.w, 0.004);
    float maxRadiusPx = clamp(u_BlurParams.x, 0.0, 32.0);
    if (maxRadiusPx <= 0.25) {
        return 0.0;
    }

    float lensScale = (focalLen * focalLen) / max(aperture * max(focusDist - focalLen, 0.01) * sensorHeight, 1e-6);
    float cocNormalized = ((D - focusDist) / max(D, 0.05)) * lensScale;
    float cocPx = cocNormalized * u_ScreenSize.y * 0.5;
    return clamp(cocPx, -maxRadiusPx, maxRadiusPx);
}

float InterleavedGradientNoise(float2 pixelPos) {
    float3 magic = float3(0.06711056, 0.00583715, 52.9829189);
    return frac(magic.z * frac(dot(pixelPos, magic.xy)));
}

float4 PSMain(VSOutput input) : SV_Target {
    float2 uv = input.TexCoord;
    float4 centerSample = u_ColorTexture.SampleLevel(u_LinearSampler, uv, 0);
    float3 centerColor = SanitizeHDR(centerSample.rgb);
    float centerDepth = u_DepthTexture.SampleLevel(u_PointSampler, uv, 0);
    float centerCoC = ComputeSignedCoCPixels(centerDepth);

    int sampleCount = clamp((int)u_BlurParams.y, 0, 48);
    float maxRadiusPx = clamp(u_BlurParams.x, 0.0, 32.0);
    if (sampleCount < 4 || maxRadiusPx <= 0.5) {
        return float4(centerColor, centerSample.a);
    }

    static const float kGoldenAngle = 2.39996323;
    float angleJitter = InterleavedGradientNoise(input.PositionCS.xy) * 6.2831853;
    float gatherRadius = max(abs(centerCoC), maxRadiusPx * 0.65);

    float3 farAccum = float3(0.0, 0.0, 0.0);
    float  farWeight = 0.0;
    float3 nearAccum = float3(0.0, 0.0, 0.0);
    float  nearWeight = 0.0;
    float  nearCoverageAccum = 0.0;

    [loop]
    for (int i = 0; i < sampleCount; ++i) {
        float fi = (float)i + 0.5;
        float rNorm = sqrt(fi / (float)sampleCount);
        float radiusPx = rNorm * gatherRadius;
        float theta = fi * kGoldenAngle + angleJitter;
        float2 offsetUV = float2(cos(theta), sin(theta)) * radiusPx * u_ScreenSize.zw;
        float2 tapUV = clamp(uv + offsetUV, 0.0005.xx, 0.9995.xx);

        float3 tapColor = SanitizeHDR(u_ColorTexture.SampleLevel(u_LinearSampler, tapUV, 0).rgb);
        float tapDepth = u_DepthTexture.SampleLevel(u_PointSampler, tapUV, 0);
        float tapCoC = ComputeSignedCoCPixels(tapDepth);

        // Far-field gather: suppress sharp foreground leaking onto blurred background
        if (centerCoC > 0.25 && tapCoC > 0.25) {
            float effCoC = min(centerCoC, tapCoC);
            if (radiusPx <= effCoC + 0.75) {
                float w = smoothstep(effCoC + 0.75, max(effCoC - 0.5, 0.0), radiusPx);
                farAccum += tapColor * w;
                farWeight += w;
            }
        }

        // Near-field gather: defocused foreground spreads softly across sharper background
        if (tapCoC < -0.25) {
            float fgCoC = -tapCoC;
            if (radiusPx <= fgCoC + 0.75) {
                float w = smoothstep(fgCoC + 0.75, max(fgCoC - 0.5, 0.0), radiusPx);
                nearAccum += tapColor * w;
                nearWeight += w;
                nearCoverageAccum += smoothstep(0.25, 2.0, fgCoC) * w;
            }
        }
    }

    float3 result = centerColor;
    if (centerCoC > 0.25 && farWeight > 1e-4) {
        float3 farColor = farAccum / farWeight;
        float farAlpha = smoothstep(0.25, 1.5, centerCoC);
        result = lerp(result, farColor, farAlpha);
    }
    if (nearWeight > 1e-4) {
        float3 nearColor = nearAccum / nearWeight;
        float nearAlpha = saturate((nearCoverageAccum / max((float)sampleCount * 0.35, 1.0)));
        if (centerCoC < -0.25) {
            nearAlpha = max(nearAlpha, smoothstep(0.25, 1.5, -centerCoC));
        }
        result = lerp(result, nearColor, nearAlpha);
    }

    return float4(SanitizeHDR(result), centerSample.a);
}
