// KiteEngine Hi-Z depth reduction. Each dispatch writes one independently
// allocated reduction level so the RHI can expose legal storage views on both
// D3D12 and Vulkan without relying on multi-mip UAV aliasing.

#include "KiteDepthCommon.hlsli"

cbuffer HiZConstants : register(b0, space0) {
    float4 u_SourceSize;       // width, height, 1/width, 1/height
    float4 u_DestinationSize;  // width, height, 1/width, 1/height
    float4 u_Params;           // x: source is hardware depth, y: level, z: reduction mode (0=min nearest SSR, 1=max farthest occlusion)
    float4 u_Reserved[13];
};

Texture2D<float> u_SourceDepth : register(t0, space1);
SamplerState u_PointSampler : register(s0, space1);
RWTexture2D<float> u_Destination : register(u0, space2);

float LoadSource(uint2 pixel) {
    uint2 maxPixel = max(uint2(u_SourceSize.xy), uint2(1u, 1u)) - 1u;
    uint2 clamped = min(pixel, maxPixel);
    return u_SourceDepth.Load(int3(clamped, 0));
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dispatchThreadId : SV_DispatchThreadID) {
    uint2 pixel = dispatchThreadId.xy;
    if (pixel.x >= (uint)u_DestinationSize.x || pixel.y >= (uint)u_DestinationSize.y) return;

    if (u_Params.x > 0.5) {
        u_Destination[pixel] = LoadSource(pixel);
        return;
    }

    uint2 srcSize = max(uint2(u_SourceSize.xy), uint2(1u, 1u));
    uint2 dstSize = max(uint2(u_DestinationSize.xy), uint2(1u, 1u));
    if (srcSize.x == 1u && srcSize.y == 1u) {
        u_Destination[pixel] = LoadSource(uint2(0u, 0u));
        return;
    }

    uint2 base = pixel * 2u;
    float a = LoadSource(base);
    float b = LoadSource(base + uint2(1u, 0u));
    float c = LoadSource(base + uint2(0u, 1u));
    float d = LoadSource(base + uint2(1u, 1u));
    // Reversed-Z depth is [1, 0] (1=near, 0=far). Nearest blocker uses max() (SSR, u_Params.z < 0.5);
    // farthest occlusion uses min() (Hi-Z culling, u_Params.z >= 0.5).
    bool useMax = (u_Params.z < 0.5);
    float reduced = useMax ? max(max(a, b), max(c, d)) : min(min(a, b), min(c, d));

    // Conservative odd-edge reduction: fold the trailing odd border column/row
    // into the last destination texel so neither nearest nor farthest bounds drop edge texels on odd viewports.
    bool includeExtraX = (srcSize.x > 1u) && ((srcSize.x & 1u) != 0u) && (pixel.x + 1u == dstSize.x);
    bool includeExtraY = (srcSize.y > 1u) && ((srcSize.y & 1u) != 0u) && (pixel.y + 1u == dstSize.y);
    if (includeExtraX) {
        float e0 = LoadSource(base + uint2(2u, 0u));
        float e1 = LoadSource(base + uint2(2u, 1u));
        reduced = useMax ? max(reduced, max(e0, e1)) : min(reduced, min(e0, e1));
    }
    if (includeExtraY) {
        float f0 = LoadSource(base + uint2(0u, 2u));
        float f1 = LoadSource(base + uint2(1u, 2u));
        reduced = useMax ? max(reduced, max(f0, f1)) : min(reduced, min(f0, f1));
    }
    if (includeExtraX && includeExtraY) {
        float g0 = LoadSource(base + uint2(2u, 2u));
        reduced = useMax ? max(reduced, g0) : min(reduced, g0);
    }
    u_Destination[pixel] = reduced;
}

// =============================================================================
// Per-Level Hi-Z Debug Visualization (M15-U5-07.1)
// =============================================================================

struct VisualizeVSOutput {
    float4 Position : SV_Position;
    float2 TexCoord : TEXCOORD0;
};

VisualizeVSOutput VisualizeVSMain(uint vertexID : SV_VertexID) {
    VisualizeVSOutput output;
    float2 uv = float2((vertexID << 1) & 2, vertexID & 2);
    output.Position = float4(uv * 2.0f - 1.0f, 0.0f, 1.0f);
    output.TexCoord = float2(uv.x, 1.0f - uv.y);
    return output;
}

float4 VisualizePSMain(VisualizeVSOutput input) : SV_Target {
    uint2 levelSize = max(uint2(u_SourceSize.xy), uint2(1u, 1u));
    uint2 texel = min(uint2(saturate(input.TexCoord) * float2(levelSize)), levelSize - 1u);
    float depth = u_SourceDepth.Load(int3(texel, 0));
    if (!isfinite(depth)) return float4(1.0, 0.0, 1.0, 1.0);
    if (KiteIsSkyDepth(depth)) return float4(0.0, 0.0, 0.0, 1.0);
    float nearTone = pow(saturate(depth), 0.25);
    return float4(nearTone, nearTone, nearTone, 1.0);
}
