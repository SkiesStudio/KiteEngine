// =============================================================================
// MotionBlur.hlsl - Unified D3D12 (DXIL) & Vulkan 1.3 (SPIR-V) Motion Blur
// Reuses M26/M28 RG16_FLOAT Velocity buffers + Camera Reprojection Fallback
// =============================================================================

#include "KiteDepthCommon.hlsli"

cbuffer MotionBlurConstants : register(b0, space0) {
    float4x4 u_InvViewProj;
    float4x4 u_PrevViewProj;
    float4   u_ScreenSize;  // x: Width, y: Height, z: 1/Width, w: 1/Height
    float4   u_BlurParams;  // x: Intensity, y: MaxVelocityPx, z: SampleCount, w: HasVelocityTex (>= 0.5)
    float4   u_DepthParams; // x: SoftZExtent, y: JitterX, z: JitterY, w: FrameIndex
    float4   u_Reserved[5];
};

Texture2D         u_ColorTexture    : register(t0, space1);
Texture2D<float>  u_DepthTexture    : register(t1, space1);
Texture2D<float2> u_VelocityTexture : register(t2, space1);
SamplerState      u_LinearSampler   : register(s0, space1);
SamplerState      u_PointSampler    : register(s1, space1);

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

float InterleavedGradientNoise(float2 pixelPos, float frameIdx) {
    float2 p = pixelPos + float2(frameIdx * 5.588238, frameIdx * 5.588238);
    float3 magic = float3(0.06711056, 0.00583715, 52.9829189);
    return frac(magic.z * frac(dot(p, magic.xy)));
}

float2 ComputeCameraVelocity(float2 uv, float depth) {
    float2 sampleUV = uv - u_DepthParams.yz * float2(-1.0, 1.0);
    float4 clip = float4(sampleUV * float2(2.0, -2.0) + float2(-1.0, 1.0), depth, 1.0);
    float4 world = mul(u_InvViewProj, clip);
    float4 prevClip = mul(u_PrevViewProj, world);
    if (abs(world.w) <= 1e-7 || abs(prevClip.w) <= 1e-7) {
        return float2(0.0, 0.0);
    }
    float2 prevUV = (prevClip.xy / prevClip.w) * float2(0.5, -0.5) + 0.5;
    float2 vel = sampleUV - prevUV;
    return all(isfinite(vel)) ? vel : float2(0.0, 0.0);
}

float2 SampleDilatedVelocity(float2 uv, float centerDepth) {
    if (u_BlurParams.w < 0.5) {
        return ComputeCameraVelocity(uv, centerDepth);
    }

    float2 bestVel = float2(0.0, 0.0);
    float bestMagSq = -1.0;
    float2 texel = u_ScreenSize.zw;
    [unroll]
    for (int oy = -1; oy <= 1; ++oy) {
        [unroll]
        for (int ox = -1; ox <= 1; ++ox) {
            float2 tapUV = clamp(uv + float2((float)ox, (float)oy) * texel, 0.0.xx, 1.0.xx);
            float2 v = u_VelocityTexture.SampleLevel(u_PointSampler, tapUV, 0);
            if (all(isfinite(v))) {
                float magSq = dot(v, v);
                if (magSq > bestMagSq) {
                    bestMagSq = magSq;
                    bestVel = v;
                }
            }
        }
    }
    return (bestMagSq >= 0.0) ? bestVel : float2(0.0, 0.0);
}

float4 PSMain(VSOutput input) : SV_Target {
    float2 uv = input.TexCoord;
    float4 centerSample = u_ColorTexture.SampleLevel(u_LinearSampler, uv, 0);
    float3 centerColor = SanitizeHDR(centerSample.rgb);
    float centerDepth = u_DepthTexture.SampleLevel(u_PointSampler, uv, 0);

    float intensity = clamp(u_BlurParams.x, 0.0, 2.0);
    float maxVelPx = clamp(u_BlurParams.y, 1.0, 64.0);
    int sampleCount = clamp((int)u_BlurParams.z, 0, 24);
    if (intensity <= 1e-3 || sampleCount < 2) {
        return float4(centerColor, centerSample.a);
    }

    float2 rawVel = SampleDilatedVelocity(uv, centerDepth) * intensity;
    float2 velPx = rawVel * u_ScreenSize.xy;
    float velLenPx = length(velPx);
    if (!isfinite(velLenPx) || velLenPx < 0.5) {
        return float4(centerColor, centerSample.a);
    }
    if (velLenPx > maxVelPx) {
        velPx *= (maxVelPx / velLenPx);
        rawVel = velPx * u_ScreenSize.zw;
        velLenPx = maxVelPx;
    }

    float2 centerVelPx = ((u_BlurParams.w >= 0.5)
        ? u_VelocityTexture.SampleLevel(u_PointSampler, uv, 0)
        : ComputeCameraVelocity(uv, centerDepth)) * intensity * u_ScreenSize.xy;
    float centerVelLenPx = all(isfinite(centerVelPx)) ? length(centerVelPx) : 0.0;

    float jitter = InterleavedGradientNoise(input.PositionCS.xy, u_DepthParams.w) - 0.5;
    float softZThresh = max(centerDepth * max(u_DepthParams.x, 1e-4), 1e-5);

    float3 accumColor = centerColor;
    float accumWeight = 1.0;

    [loop]
    for (int i = 0; i < sampleCount; ++i) {
        float t = (((float)i + 0.5 + jitter) / (float)sampleCount) - 0.5;
        float2 tapUV = clamp(uv + rawVel * t, 0.0005.xx, 0.9995.xx);
        float3 tapColor = SanitizeHDR(u_ColorTexture.SampleLevel(u_LinearSampler, tapUV, 0).rgb);
        float tapDepth = u_DepthTexture.SampleLevel(u_PointSampler, tapUV, 0);

        float sampleDistPx = abs(t) * velLenPx;
        float2 tapVelPx = ((u_BlurParams.w >= 0.5)
            ? u_VelocityTexture.SampleLevel(u_PointSampler, tapUV, 0)
            : ComputeCameraVelocity(tapUV, tapDepth)) * intensity * u_ScreenSize.xy;
        float tapVelLenPx = all(isfinite(tapVelPx)) ? length(tapVelPx) : 0.0;

        // Reversed-Z soft-Z weights: larger raw depth is closer to camera
        float fg = (KiteDepthCloser(tapDepth, centerDepth) || abs(tapDepth - centerDepth) <= softZThresh) ? 1.0 : 0.0;
        float bg = saturate(1.0 - max(centerDepth - tapDepth, 0.0) / softZThresh);
        float spreadCenter = saturate(centerVelLenPx - sampleDistPx + 1.0);
        float spreadTap = saturate(tapVelLenPx - sampleDistPx + 1.0);
        float w = max(bg * spreadCenter, fg * spreadTap);
        w = max(w, 0.05 * saturate(1.0 - max(centerDepth - tapDepth, 0.0) / (softZThresh * 4.0)));

        accumColor += tapColor * w;
        accumWeight += w;
    }

    float3 result = accumColor / max(accumWeight, 1e-4);
    return float4(SanitizeHDR(result), centerSample.a);
}
