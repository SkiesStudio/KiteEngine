// =============================================================================
// Kite Engine - VFXOffscreenComposite.hlsl
// SM 6.0 Half/Quarter-Res Depth Downsample & Bilateral Edge-Aware Upsampling
// Zero Push Constants (256B Root Descriptor CBV at b0, space0)
// =============================================================================

#include "KiteDepthCommon.hlsli"

cbuffer VFXOffscreenCompositeCB : register(b0, space0) {
    float4x4 u_Projection;
    float4   u_FullExtentAndInv; // xy = fullW, fullH; zw = 1/fullW, 1/fullH
    float4   u_OffExtentAndInv;  // xy = offW, offH;   zw = 1/offW, 1/offH
    float4   u_BilateralParams;  // x = scale (2 or 4), y = depthSensitivity, zw = reserved
    uint4    u_Padding[10];
};

Texture2D<float4> g_OffscreenColor       : register(t0, space1);
Texture2D<float>  g_FullDepth            : register(t1, space1);
Texture2D<float4> g_OffscreenLinearDepth : register(t2, space1);

struct FullscreenVSOutput {
    float4 Position : SV_Position;
    float2 TexCoord : TEXCOORD0;
};

FullscreenVSOutput VSMainFullscreen(uint vertexID : SV_VertexID) {
    FullscreenVSOutput o;
    float2 uv = float2((vertexID << 1u) & 2u, vertexID & 2u);
    o.TexCoord = uv;
    o.Position = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    return o;
}

struct DepthDownsamplePSOutput {
    float4 LinearMinMax : SV_Target0;
    float  Depth        : SV_Depth;
};

DepthDownsamplePSOutput PSDownsampleDepth(FullscreenVSOutput input) {
    int2 fullMax = max(int2(0, 0), int2(u_FullExtentAndInv.xy) - int2(1, 1));
    int scale = max(2, int(u_BilateralParams.x + 0.5));
    int2 basePx = int2(floor(input.Position.xy)) * scale;

    float maxRaw = 0.0; // Closest depth under Reversed-Z (Near=1, Far=0)
    float minLin = 100000.0;
    float maxLin = 0.0;
    bool anyValid = false;

    [unroll]
    for (int dy = 0; dy < 4; ++dy) {
        if (dy >= scale) break;
        [unroll]
        for (int dx = 0; dx < 4; ++dx) {
            if (dx >= scale) break;
            int2 spx = clamp(basePx + int2(dx, dy), int2(0, 0), fullMax);
            float d = g_FullDepth.Load(int3(spx, 0));
            maxRaw = max(maxRaw, d);
            if (KiteIsValidSceneDepth(d)) {
                float lz = KiteLinearizeSceneDepth(d, u_Projection);
                minLin = min(minLin, lz);
                maxLin = max(maxLin, lz);
                anyValid = true;
            }
        }
    }

    DepthDownsamplePSOutput outp;
    outp.LinearMinMax = anyValid
        ? float4(clamp(minLin, 0.0, 65000.0), clamp(maxLin, 0.0, 65000.0), 0.0, 1.0)
        : float4(65000.0, 65000.0, 0.0, 1.0);
    outp.Depth = maxRaw;
    return outp;
}

float4 PSBilateralComposite(FullscreenVSOutput input) : SV_Target0 {
    int2 fullMax = max(int2(0, 0), int2(u_FullExtentAndInv.xy) - int2(1, 1));
    int2 offMax  = max(int2(0, 0), int2(u_OffExtentAndInv.xy) - int2(1, 1));
    int2 fullPx  = clamp(int2(floor(input.Position.xy)), int2(0, 0), fullMax);

    float fullRaw = g_FullDepth.Load(int3(fullPx, 0));
    float fullLin = KiteIsValidSceneDepth(fullRaw)
        ? clamp(KiteLinearizeSceneDepth(fullRaw, u_Projection), 0.0, 65000.0)
        : 65000.0;

    float2 offPos = (float2(fullPx) + 0.5) * u_FullExtentAndInv.zw * u_OffExtentAndInv.xy - 0.5;
    int2 p0 = int2(floor(offPos));
    float2 f = saturate(offPos - float2(p0));

    int2 offsets[4] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };
    float wSpatials[4] = {
        (1.0 - f.x) * (1.0 - f.y),
        f.x * (1.0 - f.y),
        (1.0 - f.x) * f.y,
        f.x * f.y
    };

    float sens = max(0.05, u_BilateralParams.y);
    float4 accum = float4(0.0, 0.0, 0.0, 0.0);
    float totalW = 0.0;
    float4 fallbackCol = g_OffscreenColor.Load(int3(clamp(p0, int2(0, 0), offMax), 0));

    [unroll]
    for (int i = 0; i < 4; ++i) {
        int2 tp = clamp(p0 + offsets[i], int2(0, 0), offMax);
        float4 offCol = g_OffscreenColor.Load(int3(tp, 0));
        float2 minMax = g_OffscreenLinearDepth.Load(int3(tp, 0)).rg;
        float dDelta = (fullLin >= minMax.x && fullLin <= minMax.y)
            ? 0.0
            : min(abs(fullLin - minMax.x), abs(fullLin - minMax.y));
        float wDepth = 1.0 / (1e-4 + dDelta * sens);
        float w = wSpatials[i] * wDepth;
        accum += offCol * w;
        totalW += w;
    }

    float4 result = (totalW > 1e-6) ? (accum / totalW) : fallbackCol;
    return float4(result.rgb, saturate(result.a));
}
