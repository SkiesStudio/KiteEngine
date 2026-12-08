// =============================================================================
// KiteEngine - Inline RayQuery Specular Reflections + Fullscreen Apply (M47-C1.2)
// Compiles CSTrace under SM 6.6 (D3D12 DXIL & Vulkan 1.3 SPV_KHR_ray_query),
// and VSApply / PSApply under SM 6.0 for HDR/SDR energy-preserving composite.
// =============================================================================

#include "KiteDepthCommon.hlsli"

#ifdef KITE_RT_REFLECTION_TRACE

#include "RayTracingCommon.hlsli"

cbuffer RTReflTraceConstants : register(b0, space0) {
    float4x4 u_InvViewProj;
    float4   u_ScreenSize;              // (w, h, 1/w, 1/h)
    float4   u_CamPosAndMaxRough;       // xyz = camera LWC TLAS pos, w = maxRoughness
    float4   u_TLASOriginAndMaxDist;    // xyz = tlas origin subtract offset, w = maxRayDistance
    float4   u_SunDirAndAngle;          // xyz = toward sun dir, w = solarAngularRadius
    float4   u_SunColorAndDayFactor;    // rgb = sunColor * sunIntensity, w = dayFactor
    float4   u_AtmoParams;              // x = camAltKm, y = groundRadiusKm, z = topRadiusKm, w = skyIntensity
    float4   u_AmbientAndStrength;      // rgb = ambient * intensity, w = ssrStrength
    uint4    u_TraceParams;             // x = frameIndex, y = hasAtmoSky, z = hasTLAS, w = normalBiasU32(asfloat)
    float4   u_FallbackEnvColor;        // rgb = fallback sky tint, w = normalBias
    float4   u_TraceReserved[16];       // 512-byte CBV alignment
};

Texture2D<float>                       u_SceneDepth            : register(t0, space1);
Texture2D<float4>                      u_SceneNormal           : register(t1, space1);
Texture2D<float4>                      u_ReflectionEnvironment : register(t2, space1);
Texture2D<float4>                      u_ReflectionResponse    : register(t3, space1);
Texture2D<float4>                      u_SkyViewLUT            : register(t4, space1);
Texture2D<float4>                      u_TransmittanceLUT      : register(t5, space1);
TextureCube<float4>                    u_FallbackEnvCube       : register(t6, space1);
RaytracingAccelerationStructure        g_SceneTLAS             : register(t7, space1);
StructuredBuffer<KiteRTInstanceMeta>   g_InstanceMeta          : register(t8, space1);
StructuredBuffer<KiteRTVertexAttr>     g_GeoVertices           : register(t9, space1);
StructuredBuffer<uint>                 g_GeoIndices            : register(t10, space1);
SamplerState                           u_LinearClampSampler    : register(s0, space1);

#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> u_RawReflOut : register(u0, space2);

float2 RTReflR2Noise(uint2 px, uint frameIdx) {
    uint h = (px.x * 1664525u + px.y * 1013904223u) ^ (frameIdx * 747796405u + 2891336453u);
    h = ((h >> 16u) ^ h) * 0x45d9f3bu;
    h = ((h >> 16u) ^ h) * 0x45d9f3bu;
    h = (h >> 16u) ^ h;
    float u = float(h & 0xFFFFu) / 65536.0;
    float v = float((h >> 16u) & 0xFFFFu) / 65536.0;
    float2 r2 = float2(0.7548776662466927, 0.5698402909980532) * float(frameIdx & 255u);
    return frac(float2(u, v) + r2);
}

// Eric Heitz (2018) Sampling the GGX Distribution of Visible Normals
float3 RTReflSampleGGXVNDF(float3 V, float3 N, float roughness, float2 u) {
    float alpha = max(roughness * roughness, 1e-4);
    float3 up = (abs(N.z) < 0.999) ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 T = normalize(cross(up, N));
    float3 B = cross(N, T);

    float3 Ve = normalize(float3(dot(V, T), dot(V, B), max(dot(V, N), 1e-4)));
    float3 Vh = normalize(float3(alpha * Ve.x, alpha * Ve.y, Ve.z));
    float lensq = Vh.x * Vh.x + Vh.y * Vh.y;
    float3 T1 = lensq > 1e-7 ? float3(-Vh.y, Vh.x, 0.0) * rsqrt(lensq) : float3(1.0, 0.0, 0.0);
    float3 T2 = cross(Vh, T1);

    float r = sqrt(saturate(u.x));
    float phi = 6.28318530718 * u.y;
    float t1 = r * cos(phi);
    float t2 = r * sin(phi);
    float s = 0.5 * (1.0 + Vh.z);
    t2 = (1.0 - s) * sqrt(saturate(1.0 - t1 * t1)) + s * t2;

    float3 Nh = t1 * T1 + t2 * T2 + sqrt(saturate(1.0 - t1 * t1 - t2 * t2)) * Vh;
    float3 Ne = normalize(float3(alpha * Nh.x, alpha * Nh.y, max(0.0, Nh.z)));
    return normalize(T * Ne.x + B * Ne.y + N * Ne.z);
}

float3 RTReflSampleMiss(float3 rayDir, float roughness, float3 envSpecular) {
    if (u_TraceParams.y > 0u) {
        return KiteSampleSkyMissRadiance(
            u_SkyViewLUT,
            u_TransmittanceLUT,
            u_LinearClampSampler,
            rayDir,
            u_SunDirAndAngle.xyz,
            u_SunColorAndDayFactor.rgb,
            u_AtmoParams.x,
            u_AtmoParams.y,
            u_AtmoParams.z,
            u_SunColorAndDayFactor.w,
            u_AtmoParams.w,
            u_SunDirAndAngle.w);
    }
    float mip = clamp(roughness * 4.0, 0.0, 4.0);
    float3 cubeCol = u_FallbackEnvCube.SampleLevel(u_LinearClampSampler, rayDir, mip).rgb * max(u_AtmoParams.w, 0.0);
    return max(cubeCol, envSpecular);
}

float3 RTReflEvaluateHit(KiteRTHitSurface hit, float3 rayOrigin, float3 viewDirFromHit, float maxDist) {
    float3 sunDir = normalize(u_SunDirAndAngle.xyz);
    float sunVis = 1.0;
    if (dot(hit.WorldNormal, sunDir) > 0.0 && dot(u_SunColorAndDayFactor.rgb, u_SunColorAndDayFactor.rgb) > 0.0) {
        float3 shadowOrg = KiteRTNormalOffsetRayOrigin(hit.WorldPos, hit.WorldNormal, 0.025);
        sunVis = KiteTraceVisibilityRay(
            g_SceneTLAS, g_InstanceMeta, g_GeoVertices, g_GeoIndices,
            shadowOrg, sunDir, 0.005, maxDist, KITE_RT_MASK_SHADOW, 0.5) ? 1.0 : 0.0;
    }

    float3 albedo = max(hit.Albedo.rgb, 0.0);
    float3 diffuseColor = albedo * (1.0 - saturate(hit.Metallic));
    float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, saturate(hit.Metallic));
    float NdotL = saturate(dot(hit.WorldNormal, sunDir));

    float3 directDiff = diffuseColor * (1.0 / KITE_RT_PI) * u_SunColorAndDayFactor.rgb * (NdotL * sunVis);
    float3 H = hit.WorldNormal + sunDir + viewDirFromHit;
    float hLenSq = dot(H, H);
    float3 directSpec = float3(0.0, 0.0, 0.0);
    if (NdotL > 0.0 && sunVis > 0.0 && hLenSq > 1e-6) {
        H = H * rsqrt(hLenSq);
        float a = clamp(hit.Roughness * hit.Roughness, 0.02, 1.0);
        float NdotH = saturate(dot(hit.WorldNormal, H));
        float denom = NdotH * NdotH * (a * a - 1.0) + 1.0;
        float D = (a * a) / max(KITE_RT_PI * denom * denom, 1e-4);
        float VdotH = saturate(dot(viewDirFromHit, H));
        float3 F = F0 + (1.0 - F0) * pow(saturate(1.0 - VdotH), 5.0);
        directSpec = min(F * D * 0.25, float3(16.0, 16.0, 16.0)) * u_SunColorAndDayFactor.rgb * NdotL;
    }

    float3 ambient = diffuseColor * u_AmbientAndStrength.rgb * hit.AO + F0 * u_AmbientAndStrength.rgb * 0.35 * hit.AO;
    return clamp(directDiff + directSpec + ambient + max(hit.Emissive, 0.0), 0.0, 65000.0);
}

[numthreads(8, 8, 1)]
void CSTrace(uint3 dtid : SV_DispatchThreadID) {
    uint2 size = max(uint2(u_ScreenSize.xy), uint2(1u, 1u));
    if (dtid.x >= size.x || dtid.y >= size.y) return;
    uint2 px = dtid.xy;

    float depth = u_SceneDepth.Load(int3(px, 0));
    if (!KiteIsValidSceneDepth(depth)) {
        u_RawReflOut[px] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float4 envSample = u_ReflectionEnvironment.Load(int3(px, 0));
    float4 respSample = u_ReflectionResponse.Load(int3(px, 0));
    float signedRoughness = envSample.a;
    float maxResp = max(respSample.r, max(respSample.g, respSample.b));
    if (signedRoughness <= 0.0 || maxResp <= 1e-6) {
        u_RawReflOut[px] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float maxRoughness = clamp(u_CamPosAndMaxRough.w, 0.04, 0.95);
    float roughness = clamp(abs(signedRoughness), 0.04, 1.0);
    float roughnessFade = 1.0 - smoothstep(maxRoughness * 0.85, maxRoughness + 0.02, roughness);
    if (roughnessFade <= 1e-4) {
        u_RawReflOut[px] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float4 normSample = u_SceneNormal.Load(int3(px, 0));
    if (dot(normSample.xyz, normSample.xyz) <= 0.01) {
        u_RawReflOut[px] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }
    float3 N = normalize(normSample.xyz);

    float2 uv = (float2(px) + 0.5) * u_ScreenSize.zw;
    float4 worldH = mul(u_InvViewProj, float4(uv.x * 2.0 - 1.0, (1.0 - uv.y) * 2.0 - 1.0, depth, 1.0));
    float3 tlasPos = worldH.xyz / max(abs(worldH.w), 1e-6) - u_TLASOriginAndMaxDist.xyz;
    float3 V = KiteRTSafeNormalize(u_CamPosAndMaxRough.xyz - tlasPos, N);

    float3 R;
    if (roughness <= 0.06) {
        R = reflect(-V, N);
    } else {
        float2 xi = RTReflR2Noise(px, u_TraceParams.x);
        float3 H = RTReflSampleGGXVNDF(V, N, roughness, xi);
        R = reflect(-V, H);
    }
    if (dot(R, N) <= 0.001) {
        R = reflect(-V, N);
        if (dot(R, N) <= 0.001) R = N;
    }
    R = normalize(R);

    float camDist = length(u_CamPosAndMaxRough.xyz - tlasPos);
    float maxDist = max(u_TLASOriginAndMaxDist.w, 5.0);
    float normalBias = max(u_FallbackEnvColor.w, 0.015) * (1.0 + camDist * 0.02);
    float3 rayOrigin = KiteRTNormalOffsetRayOrigin(tlasPos, N, normalBias);

    float3 radiance = float3(0.0, 0.0, 0.0);
    if (u_TraceParams.z > 0u) {
        float mipLevel = clamp(roughness * 3.0, 0.0, 4.0);
        KiteRTHitSurface hit = KiteTraceClosestHitSurface(
            g_SceneTLAS, g_InstanceMeta, g_GeoVertices, g_GeoIndices,
            rayOrigin, R, 0.01, maxDist, KITE_RT_MASK_REFLECTION, mipLevel, false);
        if (hit.Hit) {
            radiance = RTReflEvaluateHit(hit, rayOrigin, -R, maxDist);
        } else {
            radiance = RTReflSampleMiss(R, roughness, envSample.rgb / max(respSample.rgb, 1e-4));
        }
    } else {
        radiance = RTReflSampleMiss(R, roughness, envSample.rgb / max(respSample.rgb, 1e-4));
    }

    u_RawReflOut[px] = float4(clamp(radiance, 0.0, 65000.0), roughnessFade);
}

#else

cbuffer RTReflApplyConstants : register(b0, space0) {
    float4 u_ApplyParams;   // x = maxRoughness, y = intensity, z = active(1/0), w = reserved
    float4 u_Reserved[15];  // 256-byte CBV
};

Texture2D<float>  u_SceneDepth            : register(t0, space1);
Texture2D<float4> u_ResolvedRefl          : register(t1, space1);
Texture2D<float4> u_SceneColor            : register(t2, space1);
Texture2D<float4> u_ReflectionEnvironment : register(t3, space1);
Texture2D<float4> u_ReflectionResponse    : register(t4, space1);
Texture2D<float4> u_ResolvedMoments       : register(t5, space1);
Texture2D<float4> u_SceneNormal           : register(t6, space1);
SamplerState      u_LinearSampler         : register(s0, space1);

struct VSOutput {
    float4 Position : SV_Position;
    float2 TexCoord : TEXCOORD0;
};

VSOutput VSApply(uint vertexID : SV_VertexID) {
    VSOutput output;
    float2 uv = float2((vertexID << 1) & 2, vertexID & 2);
    output.Position = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    output.TexCoord = float2(uv.x, 1.0 - uv.y);
    return output;
}

float4 PSApply(VSOutput input) : SV_Target {
    uint2 size;
    u_SceneColor.GetDimensions(size.x, size.y);
    uint2 px = min(uint2(input.Position.xy), max(size, uint2(1u, 1u)) - 1u);
    float4 sceneColor = u_SceneColor.Load(int3(px, 0));
    if (u_ApplyParams.z < 0.5) return sceneColor;

    float depth = u_SceneDepth.Load(int3(px, 0));
    if (!KiteIsValidSceneDepth(depth)) return sceneColor;

    float4 envSample = u_ReflectionEnvironment.Load(int3(px, 0));
    float4 respSample = u_ReflectionResponse.Load(int3(px, 0));
    float signedRoughness = envSample.a;
    float3 response = respSample.rgb;
    if (signedRoughness <= 0.0 || max(response.r, max(response.g, response.b)) <= 1e-6) {
        return sceneColor;
    }

    float maxRoughness = clamp(u_ApplyParams.x, 0.04, 0.95);
    float roughness = clamp(abs(signedRoughness), 0.04, 1.0);
    float roughnessFade = 1.0 - smoothstep(maxRoughness * 0.85, maxRoughness + 0.02, roughness);
    float scale = saturate(u_ApplyParams.y) * roughnessFade;
    if (scale <= 1e-4) return sceneColor;

    float4 rtSample = u_ResolvedRefl.Load(int3(px, 0));
    float3 rad = any(isnan(rtSample.rgb) | isinf(rtSample.rgb)) ? float3(0.0, 0.0, 0.0) : max(rtSample.rgb, 0.0);
    float conf = saturate(rtSample.a) * scale;
    if (conf <= 1e-4) return sceneColor;

    float3 previous = envSample.rgb;
    float3 replacement = rad * response;
    float3 outRGB = sceneColor.rgb + conf * (replacement - previous);
    return float4(clamp(outRGB, 0.0, 65000.0), sceneColor.a);
}

#endif
