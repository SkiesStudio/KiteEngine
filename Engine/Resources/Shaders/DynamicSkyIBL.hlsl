// =============================================================================
// KiteEngine — Amortized Dynamic Sky IBL Compute Pipeline (M37-A0.2)
// Direct3D 12 (DXIL 6.0) & Vulkan 1.3 (SPIR-V) Unified Shader Codebase
// Entry points:
//   - CSCaptureSkyFace           (64x64x6 SkyCube face capture from SkyViewLUT)
//   - CSConvolveIrradianceFace   (32x32x6 cosine-weighted diffuse irradiance)
//   - CSPrefilterSpecularFaceMip (64x64x6 5-mip GGX specular prefilter)
// =============================================================================

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#include "AtmosphereCommon.hlsli"

cbuffer PhysicalAtmosphereConstants : register(b0, space0) {
    float4x4 u_InvViewProjection;
    float4   u_CameraPosAndAltKm;       // xyz = camPos (m), w = cam altitude above ground (km)
    float4   u_SunDirAndIntensity;      // xyz = normalized dir toward sun, w = sun intensity scale
    float4   u_SunColorAndRadius;       // rgb = sun color, w = angular radius (rad)
    float4   u_RayleighAndScaleH;
    float4   u_MieAndScaleH;
    float4   u_OzoneAndBounds;
    float4   u_PlanetAndAerial;         // x = planetRadius (km), y = topRadius (km), z = Ozone width, w = aerialMaxDist
    float4   u_GroundAlbedoAndWeather;
    float4   u_SkyViewParams;             // x = skyIntensity, y = exposure, zw = activeSkyViewDims
    float4   u_MieScatteringAndStartDist;
    float4   u_MieExtinctionAndFlags;
    float4   u_LowerHemisphereAndSolid;
    float4   u_CloudDomeParams0;          // x = coverage, y = density, z = bottomKm, w = topKm
    float4   u_CloudDomeParams1;          // rgb = cloudAlbedo, w = multiScatter
};

struct DynamicSkyIBLPush {
    uint  DstSize;
    uint  FaceIndex;
    uint  MipIndex;
    float Roughness;
};
#if defined(__spirv__)
[[vk::push_constant]]
#endif
ConstantBuffer<DynamicSkyIBLPush> u_Push : register(b1, space0);

Texture2D<float4>   u_SkyViewLUT       : register(t0, space1);
Texture2D<float4>   u_TransmittanceLUT : register(t1, space1);
TextureCube<float4> u_SrcSkyCube       : register(t2, space1);
SamplerState        u_LinearClamp      : register(s0, space1);

#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2DArray<float4> u_DstCubeMipFaces : register(u0, space2);

float3 CubeFaceTexelDirection(uint face, float2 uv) {
    float2 xy = uv * 2.0 - 1.0;
    switch (face) {
        case 0u: return normalize(float3( 1.0,  -xy.y, -xy.x)); // +X
        case 1u: return normalize(float3(-1.0,  -xy.y,  xy.x)); // -X
        case 2u: return normalize(float3( xy.x,  1.0,   xy.y)); // +Y
        case 3u: return normalize(float3( xy.x, -1.0,  -xy.y)); // -Y
        case 4u: return normalize(float3( xy.x, -xy.y,  1.0));  // +Z
        default: return normalize(float3(-xy.x, -xy.y, -1.0));  // -Z
    }
}

float3 SanitizeIBLRadiance(float3 c) {
    if (any(isnan(c)) || any(isinf(c))) {
        return float3(0.0, 0.0, 0.0);
    }
    return clamp(c, float3(0.0, 0.0, 0.0), float3(65000.0, 65000.0, 65000.0));
}

float2 IBLTransmittanceUV(float r, float mu, float groundR, float topR) {
    return AtmoTransmittanceTexelUV(r, mu, groundR, topR);
}

float IBLHash31(float3 p) {
    p = frac(p * float3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return frac((p.x + p.y) * p.z);
}

float IBLValueNoise3D(float3 x) {
    float3 i = floor(x);
    float3 f = frac(x);
    float3 u = f * f * (3.0 - 2.0 * f);
    float n000 = IBLHash31(i + float3(0.0, 0.0, 0.0));
    float n100 = IBLHash31(i + float3(1.0, 0.0, 0.0));
    float n010 = IBLHash31(i + float3(0.0, 1.0, 0.0));
    float n110 = IBLHash31(i + float3(1.0, 1.0, 0.0));
    float n001 = IBLHash31(i + float3(0.0, 0.0, 1.0));
    float n101 = IBLHash31(i + float3(1.0, 0.0, 1.0));
    float n011 = IBLHash31(i + float3(0.0, 1.0, 1.0));
    float n111 = IBLHash31(i + float3(1.0, 1.0, 1.0));
    return lerp(lerp(lerp(n000, n100, u.x), lerp(n010, n110, u.x), u.y),
                lerp(lerp(n001, n101, u.x), lerp(n011, n111, u.x), u.y), u.z);
}

// =============================================================================
// Pass A: Capture single cubemap face (64x64) from SkyViewLUT + attenuated sun + cloud dome
// =============================================================================
[numthreads(8, 8, 1)]
void CSCaptureSkyFace(uint3 dtid : SV_DispatchThreadID) {
    uint dstSize = max(u_Push.DstSize, 1u);
    uint face = u_Push.FaceIndex;
    if (face >= 6u || dtid.x >= dstSize || dtid.y >= dstSize) {
        return;
    }

    float2 uv = (float2(dtid.xy) + 0.5) / float(dstSize);
    float3 dir = CubeFaceTexelDirection(face, uv);
    float3 sunDir = normalize(u_SunDirAndIntensity.xyz);

    float groundR = max(u_PlanetAndAerial.x, 100.0);
    float topR = groundR + max(u_PlanetAndAerial.y, 5.0);
    float camAltKm = clamp(u_CameraPosAndAltKm.w, 0.002, max(u_PlanetAndAerial.y - 0.5, 1.0));
    float r = groundR + camAltKm;

    float lat = 0.0;
    float horizonLat = 0.0;
    uint skyW = 192u;
    uint skyH = 108u;
    u_SkyViewLUT.GetDimensions(skyW, skyH);
    float2 skyUV = AtmoSkyViewDirToUVDims(dir, r, groundR, float2(skyW, skyH), lat, horizonLat);

    float3 skyColor = max(u_SkyViewLUT.SampleLevel(u_LinearClamp, skyUV, 0.0).rgb, 0.0);
    float2 transUV = IBLTransmittanceUV(r, sunDir.y, groundR, topR);
    float3 sunT = max(u_TransmittanceLUT.SampleLevel(u_LinearClamp, transUV, 0.0).rgb, 0.0);

    // Subtle solar contribution in captured sky cubemap (broadened so low-res 64x64 captures sun lobes stably)
    float cosTheta = dot(dir, sunDir);
    float dayFactor = saturate(sunDir.y * 3.0 + 0.5);
    if (cosTheta > 0.0 && lat >= horizonLat - 0.02) {
        float sunGlow = pow(cosTheta, 128.0) * dayFactor;
        float3 sunBase = max(u_SunColorAndRadius.rgb, 0.0) * max(u_SunDirAndIntensity.w, 0.0);
        skyColor += sunBase * sunT * sunGlow * 3.0;
    }

    // Weather-accurate cloud dome attenuation + radiance integration into IBL capture
    if (u_CloudDomeParams0.x > 0.001 && u_CloudDomeParams0.y > 0.0001 && dir.y > 0.015) {
        float bottomM = u_CloudDomeParams0.z * 1000.0;
        float topM = max(u_CloudDomeParams0.w * 1000.0, bottomM + 200.0);
        float tEnter = max((bottomM - camAltKm * 1000.0) / dir.y, 0.0);
        float tExit = min(max((topM - camAltKm * 1000.0) / dir.y, tEnter), tEnter + 32000.0);
        if (tExit > tEnter + 1.0) {
            const uint kCloudIBLSteps = 8u;
            float dt = (tExit - tEnter) / float(kCloudIBLSteps);
            float covThresh = 1.0 - saturate(u_CloudDomeParams0.x);
            float cloudTrans = 1.0;
            float3 cloudScatter = float3(0.0, 0.0, 0.0);
            float phase = lerp(0.25, 1.35, pow(saturate(cosTheta * 0.5 + 0.5), 3.0));
            float3 sunIrrad = max(u_SunColorAndRadius.rgb, 0.0) * max(u_SunDirAndIntensity.w, 0.0) * sunT * 4.0;
            float3 skyAmb = lerp(float3(0.015, 0.025, 0.05), float3(0.24, 0.34, 0.52), dayFactor);
            [loop]
            for (uint s = 0u; s < kCloudIBLSteps; ++s) {
                float t = tEnter + (float(s) + 0.5) * dt;
                float3 wp = float3(0.0, camAltKm * 1000.0, 0.0) + dir * t;
                float hFrac = saturate((wp.y - bottomM) / (topM - bottomM));
                float hWeight = smoothstep(0.0, 0.25, hFrac) * smoothstep(1.0, 0.72, hFrac);
                float n = IBLValueNoise3D(wp * 0.00035) * 0.68 + IBLValueNoise3D(wp * 0.00095) * 0.32;
                float d = saturate((n * hWeight - covThresh) / max(1.0 - covThresh, 0.08)) * u_CloudDomeParams0.y;
                if (d > 0.0002) {
                    float stepT = exp(-d * dt);
                    float lightVis = lerp(0.35, 1.0, hFrac * 0.7 + 0.3 * u_CloudDomeParams1.w);
                    float3 scatter = max(u_CloudDomeParams1.rgb, 0.0) * (sunIrrad * phase * lightVis + skyAmb * 0.65);
                    cloudScatter += cloudTrans * scatter * (1.0 - stepT);
                    cloudTrans *= stepT;
                }
            }
            float distFade = exp(-max(tEnter - 12000.0, 0.0) * 0.000045);
            float effTrans = lerp(1.0, saturate(cloudTrans), distFade);
            skyColor = skyColor * effTrans + cloudScatter * distFade;
        }
    }

    float expVal = (u_SkyViewParams.y > 0.0) ? u_SkyViewParams.y : 1.0;
    u_DstCubeMipFaces[uint3(dtid.xy, face)] = float4(SanitizeIBLRadiance(skyColor * expVal), 1.0);
}

// =============================================================================
// Pass B: Convolve diffuse irradiance on one face (32x32)
// =============================================================================
[numthreads(8, 8, 1)]
void CSConvolveIrradianceFace(uint3 dtid : SV_DispatchThreadID) {
    uint dstSize = max(u_Push.DstSize, 1u);
    uint face = u_Push.FaceIndex;
    if (face >= 6u || dtid.x >= dstSize || dtid.y >= dstSize) {
        return;
    }

    float2 uv = (float2(dtid.xy) + 0.5) / float(dstSize);
    float3 N = CubeFaceTexelDirection(face, uv);
    float3 up = abs(N.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 tangent = normalize(cross(up, N));
    float3 bitangent = cross(N, tangent);

    // Cosine-weighted Fibonacci hemisphere integration (64 stratified samples)
    // E(N)/PI = (1/N) * sum L_i
    const uint kSampleCount = 64u;
    const float kGoldenAngle = 2.399963229728653;
    float3 accum = float3(0.0, 0.0, 0.0);

    [loop]
    for (uint i = 0u; i < kSampleCount; ++i) {
        float fi = float(i) + 0.5;
        float u = fi / float(kSampleCount);
        float r = sqrt(u);
        float phi = fi * kGoldenAngle;
        float z = sqrt(max(0.0, 1.0 - u));
        float3 Llocal = float3(r * cos(phi), r * sin(phi), z);
        float3 L = normalize(tangent * Llocal.x + bitangent * Llocal.y + N * Llocal.z);
        accum += SanitizeIBLRadiance(u_SrcSkyCube.SampleLevel(u_LinearClamp, L, 0.0).rgb);
    }

    float3 irradiance = accum / float(kSampleCount);
    u_DstCubeMipFaces[uint3(dtid.xy, face)] = float4(SanitizeIBLRadiance(irradiance), 1.0);
}

// =============================================================================
// Pass C: GGX Specular Prefilter on one face + mip (64x64 down to 4x4)
// =============================================================================
float RadicalInverseVdC(uint bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

[numthreads(8, 8, 1)]
void CSPrefilterSpecularFaceMip(uint3 dtid : SV_DispatchThreadID) {
    uint dstSize = max(u_Push.DstSize, 1u);
    uint face = u_Push.FaceIndex;
    if (face >= 6u || dtid.x >= dstSize || dtid.y >= dstSize) {
        return;
    }

    float2 uv = (float2(dtid.xy) + 0.5) / float(dstSize);
    float3 N = CubeFaceTexelDirection(face, uv);
    float roughness = saturate(u_Push.Roughness);

    if (u_Push.MipIndex == 0u || roughness <= 1e-4) {
        float3 sharp = SanitizeIBLRadiance(u_SrcSkyCube.SampleLevel(u_LinearClamp, N, 0.0).rgb);
        u_DstCubeMipFaces[uint3(dtid.xy, face)] = float4(sharp, 1.0);
        return;
    }

    float3 up = abs(N.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 tangent = normalize(cross(up, N));
    float3 bitangent = cross(N, tangent);

    const uint kSampleCount = 32u;
    float a = roughness * roughness;
    float a2 = a * a;

    float3 prefiltered = float3(0.0, 0.0, 0.0);
    float totalWeight = 0.0;

    [loop]
    for (uint i = 0u; i < kSampleCount; ++i) {
        float2 Xi = float2(float(i) / float(kSampleCount), RadicalInverseVdC(i));
        float phi = 2.0 * float(M_PI) * Xi.x;
        float cosTheta = sqrt((1.0 - Xi.y) / max(1.0 + (a2 - 1.0) * Xi.y, 1e-6));
        float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
        float3 Hlocal = float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
        float3 H = normalize(tangent * Hlocal.x + bitangent * Hlocal.y + N * Hlocal.z);
        float3 L = normalize(2.0 * dot(N, H) * H - N);
        float NdotL = dot(N, L);
        if (NdotL > 0.0) {
            prefiltered += SanitizeIBLRadiance(u_SrcSkyCube.SampleLevel(u_LinearClamp, L, 0.0).rgb) * NdotL;
            totalWeight += NdotL;
        }
    }

    float3 result = (totalWeight > 1e-5)
        ? (prefiltered / totalWeight)
        : SanitizeIBLRadiance(u_SrcSkyCube.SampleLevel(u_LinearClamp, N, 0.0).rgb);
    u_DstCubeMipFaces[uint3(dtid.xy, face)] = float4(SanitizeIBLRadiance(result), 1.0);
}
