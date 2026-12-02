// =============================================================================
// KiteEngine Derived Equal-Area Octahedral Reflection Probe Prefilter Pass
// (M24-B2.1 / C24-04.1)
// Converts raw or already-prefiltered cubemap mips into strictly Power-of-Two
// Texture2D<float4> (Cube N -> Oct 2*N, coarsest mip >= 4x4) with 1-texel
// mirrored octahedral border gutters populated after each mip prefilter.
// Dual-compiled for Direct3D 12 (DXIL 6.0) & Vulkan 1.3 (SPIR-V).
// =============================================================================

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

cbuffer PrefilterConstants : register(b0, space0) {
    uint4  u_Dims;   // x: DstFullSize, y: SrcBaseSize, z: MipIndex, w: SrcMipCount
    float4 u_Params; // x: Roughness [0..1], y: SampleCount, z: CopySourceMipDirectly (>0.5), w: DstInnerSize
    float4 u_Reserved[14];
};

TextureCube<float4> u_SourceCubemap : register(t0, space1);
SamplerState        u_CubeSampler   : register(s0, space1);
[[vk::image_format("rgba16f")]]
RWTexture2D<float4> u_DstOctahedralMip : register(u0, space2);

float2 SignNotZero(float2 v) {
    return float2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
}

// Decodes signed octahedral coordinate oct in [-1, 1]^2 into a unit world-space direction.
float3 OctahedralDecodeDir(float2 octCoord) {
    float3 n = float3(octCoord.x, octCoord.y, 1.0 - abs(octCoord.x) - abs(octCoord.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * SignNotZero(n.xy);
    }
    return normalize(n);
}

float3 SanitizeHDRRadiance(float3 c) {
    if (any(isnan(c)) || any(isinf(c))) {
        return float3(0.0, 0.0, 0.0);
    }
    return clamp(c, float3(0.0, 0.0, 0.0), float3(65000.0, 65000.0, 65000.0));
}

float RadicalInverseVdC(uint bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

float2 Hammersley(uint i, uint N) {
    return float2(float(i) / float(max(N, 1u)), RadicalInverseVdC(i));
}

float3 ImportanceSampleGGX(float2 Xi, float3 N, float roughness) {
    float a = roughness * roughness;
    float phi = 2.0 * M_PI * Xi.x;
    float cosTheta = sqrt((1.0 - Xi.y) / max(1.0 + (a * a - 1.0) * Xi.y, 1e-6));
    float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));

    float3 HLocal = float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
    float3 up = abs(N.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 tangent = normalize(cross(up, N));
    float3 bitangent = cross(N, tangent);
    return normalize(tangent * HLocal.x + bitangent * HLocal.y + N * HLocal.z);
}

float DistributionGGX(float NdotH, float roughness) {
    float a = roughness * roughness;
    float a2 = a * a;
    float denom = (NdotH * NdotH) * (a2 - 1.0) + 1.0;
    return a2 / max(M_PI * denom * denom, 1e-6);
}

[numthreads(8, 8, 1)]
void PrefilterOctahedralMipCS(uint3 dispatchThreadId : SV_DispatchThreadID) {
    uint dstFullSize = max(u_Dims.x, 4u);
    uint innerSize = dstFullSize - 2u;
    uint2 innerPixel = dispatchThreadId.xy;
    if (innerPixel.x >= innerSize || innerPixel.y >= innerSize) {
        return;
    }

    float2 octUV = (float2(innerPixel) + 0.5) / float(innerSize);
    float3 N = OctahedralDecodeDir(octUV * 2.0 - 1.0);
    uint2 dstTexel = innerPixel + uint2(1u, 1u);

    // Authored static probes already provide pre-convolved GGX mips via EnvironmentBake.
    if (u_Params.z > 0.5) {
        float srcLod = clamp(float(u_Dims.z), 0.0, float(max(u_Dims.w, 1u) - 1u));
        float3 copied = SanitizeHDRRadiance(u_SourceCubemap.SampleLevel(u_CubeSampler, N, srcLod).rgb);
        u_DstOctahedralMip[dstTexel] = float4(copied, 1.0);
        return;
    }

    float roughness = saturate(u_Params.x);
    if (u_Dims.z == 0u || roughness <= 1e-4) {
        float3 sharp = SanitizeHDRRadiance(u_SourceCubemap.SampleLevel(u_CubeSampler, N, 0.0).rgb);
        u_DstOctahedralMip[dstTexel] = float4(sharp, 1.0);
        return;
    }

    uint sampleCount = max((uint)u_Params.y, 1u);
    float srcBaseSize = float(max(u_Dims.y, 1u));
    float maxSrcLod = float(max(u_Dims.w, 1u) - 1u);
    float saTexel = 4.0 * M_PI / (6.0 * srcBaseSize * srcBaseSize);

    float3 prefilteredColor = float3(0.0, 0.0, 0.0);
    float totalWeight = 0.0;

    [loop]
    for (uint i = 0u; i < sampleCount; ++i) {
        float2 Xi = Hammersley(i, sampleCount);
        float3 H = ImportanceSampleGGX(Xi, N, roughness);
        float3 L = normalize(2.0 * dot(N, H) * H - N);
        float NdotL = dot(N, L);
        if (NdotL > 0.0) {
            float NdotH = max(dot(N, H), 0.0);
            float D = DistributionGGX(NdotH, roughness);
            float pdf = (D * NdotH) / (4.0 * max(NdotH, 1e-4)) + 1e-4;
            float saSample = 1.0 / (float(sampleCount) * pdf + 1e-4);
            float mipLevel = clamp(0.5 * log2(saSample / max(saTexel, 1e-12)), 0.0, maxSrcLod);

            float3 radiance = SanitizeHDRRadiance(u_SourceCubemap.SampleLevel(u_CubeSampler, L, mipLevel).rgb);
            prefilteredColor += radiance * NdotL;
            totalWeight += NdotL;
        }
    }

    float3 finalColor = totalWeight > 1e-5
        ? (prefilteredColor / totalWeight)
        : SanitizeHDRRadiance(u_SourceCubemap.SampleLevel(u_CubeSampler, N, maxSrcLod).rgb);
    u_DstOctahedralMip[dstTexel] = float4(SanitizeHDRRadiance(finalColor), 1.0);
}

[numthreads(8, 8, 1)]
void FillOctahedralBorderCS(uint3 dispatchThreadId : SV_DispatchThreadID) {
    uint dstFullSize = max(u_Dims.x, 4u);
    uint2 dstPixel = dispatchThreadId.xy;
    if (dstPixel.x >= dstFullSize || dstPixel.y >= dstFullSize) {
        return;
    }

    uint lastIdx = dstFullSize - 1u;
    bool onLeftOrRight = (dstPixel.x == 0u || dstPixel.x == lastIdx);
    bool onTopOrBottom = (dstPixel.y == 0u || dstPixel.y == lastIdx);
    if (!onLeftOrRight && !onTopOrBottom) {
        return;
    }

    uint srcX = dstPixel.x;
    uint srcY = dstPixel.y;
    if (onLeftOrRight && onTopOrBottom) {
        // Corner pixels map to the diagonally opposite inner corner (-Z pole symmetry).
        srcX = (dstPixel.x == 0u) ? (dstFullSize - 2u) : 1u;
        srcY = (dstPixel.y == 0u) ? (dstFullSize - 2u) : 1u;
    } else if (onTopOrBottom) {
        // Horizontal border mirrors across x and samples adjacent inner row.
        srcX = lastIdx - dstPixel.x;
        srcY = (dstPixel.y == 0u) ? 1u : (dstFullSize - 2u);
    } else {
        // Vertical border samples adjacent inner column and mirrors across y.
        srcX = (dstPixel.x == 0u) ? 1u : (dstFullSize - 2u);
        srcY = lastIdx - dstPixel.y;
    }

    u_DstOctahedralMip[dstPixel] = u_DstOctahedralMip[uint2(srcX, srcY)];
}
