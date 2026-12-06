// =============================================================================
// KiteEngine — Volumetric Clouds, M32 Wind Advection & 512x512 CloudShadowMap
// Dual-compiled for Direct3D 12 (DXIL 6.0) & Vulkan 1.3 (SPIR-V)
// Entry points:
//   - VSCloudShadowMap / PSCloudShadowMap (512x512 R8_UNORM directional shadow)
//   - CSVolumetricClouds                  (Half-res RGBA16F AsyncCompute raymarch)
//   - VSCloudComposite / PSCloudComposite (Fullscreen hardware premul-alpha blend)
// =============================================================================

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#include "KiteDepthCommon.hlsli"
#include "WindCommon.hlsli"

cbuffer VolumetricCloudConstants : register(b0, space0) {
    float4x4 u_InvViewProjection;
    float4x4 u_PrevViewProjection;
    float4   u_CameraPosAndTime;       // xyz = camera world pos (m), w = wind/scene time (s)
    float4   u_SunDirAndIntensity;     // xyz = normalized dir toward sun, w = sun intensity scale
    float4   u_SunColorAndDay;         // rgb = sun color, w = day factor [0..1]
    float4   u_CloudAlbedoAndCoverage; // rgb = cloud albedo, w = coverage [0..1]
    float4   u_CloudShapeParams;       // x = bottomKm, y = topKm, z = density, w = detailErosion
    float4   u_CloudOpticalParams;     // x = silverIntensity, y = silverSpread, z = multiScatter, w = windSpeedScale
    float4   u_CloudShadowParams;      // x = originX (m), y = originZ (m), z = invExtent (1/m), w = shadowIntensity
    float4   u_ScreenAndTemporal;      // x = fullWidth, y = fullHeight, z = temporalBlend, w = maxSteps
    float4   u_PlanetAndFlags;         // x = planetRadiusKm, y = hasHistory (0/1), z = frameIndex, w = useAtmoLUT (0/1)
};

#if defined(KITE_CLOUD_PASS_RAYMARCH)
Texture2D<float>  u_SceneDepth       : register(t0, space1);
Texture2D<float4> u_PrevCloudColor   : register(t1, space1);
Texture2D<float4> u_SkyViewLUT       : register(t2, space1);
Texture2D<float4> u_TransmittanceLUT : register(t3, space1);
SamplerState      u_LinearClamp      : register(s0, space0);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> u_OutCloudColor  : register(u0, space2);
#elif defined(KITE_CLOUD_PASS_COMPOSITE)
Texture2D<float4> u_CurrCloudColor   : register(t0, space1);
Texture2D<float>  u_SceneDepth       : register(t1, space1);
SamplerState      u_LinearClamp      : register(s0, space0);
#endif

// =============================================================================
// Procedural 3D Gradient / Worley-inspired FBM Noise for Clouds
// =============================================================================
float CloudHash31(float3 p) {
    p = frac(p * float3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return frac((p.x + p.y) * p.z);
}

float CloudValueNoise3D(float3 x) {
    float3 i = floor(x);
    float3 f = frac(x);
    float3 u = f * f * (3.0 - 2.0 * f);

    float n000 = CloudHash31(i + float3(0.0, 0.0, 0.0));
    float n100 = CloudHash31(i + float3(1.0, 0.0, 0.0));
    float n010 = CloudHash31(i + float3(0.0, 1.0, 0.0));
    float n110 = CloudHash31(i + float3(1.0, 1.0, 0.0));
    float n001 = CloudHash31(i + float3(0.0, 0.0, 1.0));
    float n101 = CloudHash31(i + float3(1.0, 0.0, 1.0));
    float n011 = CloudHash31(i + float3(0.0, 1.0, 1.0));
    float n111 = CloudHash31(i + float3(1.0, 1.0, 1.0));

    float nx00 = lerp(n000, n100, u.x);
    float nx10 = lerp(n010, n110, u.x);
    float nx01 = lerp(n001, n101, u.x);
    float nx11 = lerp(n011, n111, u.x);

    float nxy0 = lerp(nx00, nx10, u.y);
    float nxy1 = lerp(nx01, nx11, u.y);
    return lerp(nxy0, nxy1, u.z);
}

float CloudWorleyCell(float3 x) {
    float3 i = floor(x);
    float3 f = frac(x);
    float minDist = 1.0;
    for (int z = -1; z <= 1; ++z) {
        for (int y = -1; y <= 1; ++y) {
            for (int x0 = -1; x0 <= 1; ++x0) {
                float3 o = float3(x0, y, z);
                float3 cellPos = o + float3(
                    CloudHash31(i + o + float3(0.0, 0.0, 0.0)),
                    CloudHash31(i + o + float3(17.1, 31.7, 7.3)),
                    CloudHash31(i + o + float3(53.3, 11.9, 41.1)));
                float3 diff = cellPos - f;
                minDist = min(minDist, dot(diff, diff));
            }
        }
    }
    return saturate(1.0 - sqrt(minDist));
}

float CloudFBM3(float3 p) {
    float a = 0.5;
    float s = 0.0;
    s += a * CloudValueNoise3D(p); p *= 2.03; a *= 0.5;
    s += a * CloudValueNoise3D(p); p *= 2.01; a *= 0.5;
    s += a * CloudValueNoise3D(p);
    return s;
}

float SampleCloudDensity(float3 worldPosM, bool includeDetail) {
    float bottomM = u_CloudShapeParams.x * 1000.0;
    float topM = max(u_CloudShapeParams.y * 1000.0, bottomM + 200.0);
    float h = saturate((worldPosM.y - bottomM) / (topM - bottomM));
    if (worldPosM.y <= bottomM || worldPosM.y >= topM) {
        return 0.0;
    }

    // M32 Wind field drift (wind velocity in m/s advecting cloud coordinates)
    float3 windVel = KiteSampleEngineWind(float3(worldPosM.x, 0.0, worldPosM.z), u_CameraPosAndTime.w);
    float3 fallbackDrift = float3(8.0, 0.0, 3.0);
    float3 driftVel = (dot(windVel, windVel) > 1e-4) ? windVel : fallbackDrift;
    float3 windOffset = driftVel * (u_CameraPosAndTime.w * u_CloudOpticalParams.w * 20.0);

    float3 sampleCoord = (worldPosM + windOffset) * 0.00045;
    float baseShape = CloudFBM3(sampleCoord);
    float billow = CloudWorleyCell(sampleCoord * 1.35 + float3(2.3, 0.7, 5.1));
    float baseCombined = saturate(lerp(baseShape, billow, 0.42));

    // Classic anvil-cumulus height gradient (rounded base + softer tapered top)
    float heightGrad = smoothstep(0.0, 0.16, h) * smoothstep(1.0, 0.72, h);
    float coverage = saturate(u_CloudAlbedoAndCoverage.w);
    float cloud = saturate(baseCombined * heightGrad - (1.0 - coverage) * 0.78);
    cloud = saturate(cloud / max(coverage * 0.65, 0.12));

    if (includeDetail && cloud > 0.005 && u_CloudShapeParams.w > 0.0) {
        float detail = CloudFBM3((worldPosM + windOffset * 1.4) * 0.0022);
        cloud = max(0.0, cloud - detail * u_CloudShapeParams.w * (1.0 - cloud) * 0.45);
    }

    return cloud * max(u_CloudShapeParams.z, 0.0);
}

float CloudPhaseHG(float cosTheta, float g) {
    float cg = clamp(g, -0.92, 0.92);
    float g2 = cg * cg;
    return (1.0 - g2) / max(4.0 * float(M_PI) * pow(max(1.0 + g2 - 2.0 * cg * cosTheta, 1e-4), 1.5), 1e-5);
}

float CloudDualLobePhase(float cosTheta) {
    float forwardG = clamp(0.45 + 0.40 * u_CloudOpticalParams.y, 0.35, 0.92);
    float backG = -0.25;
    float silverBoost = u_CloudOpticalParams.x * 0.35;
    return lerp(CloudPhaseHG(cosTheta, backG), CloudPhaseHG(cosTheta, forwardG), 0.72)
         + CloudPhaseHG(cosTheta, min(forwardG + 0.06, 0.94)) * silverBoost;
}

float CloudHashScreen(int2 px, uint frameIndex) {
    float2 p = float2(px) + float2(float(frameIndex & 63u) * 5.588238, float((frameIndex >> 2u) & 63u) * 7.13241);
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

// =============================================================================
// Fullscreen Triangle Vertex Shader
// =============================================================================
struct CloudVSOut {
    float4 Position : SV_Position;
    float2 UV       : TEXCOORD0;
};

CloudVSOut FullscreenCloudVS(uint vertexID : SV_VertexID) {
    CloudVSOut o;
    float2 uv = float2((vertexID << 1) & 2, vertexID & 2);
    o.Position = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    o.UV = float2(uv.x, 1.0 - uv.y);
    return o;
}

CloudVSOut VSCloudShadowMap(uint vertexID : SV_VertexID) {
    return FullscreenCloudVS(vertexID);
}

CloudVSOut VSCloudComposite(uint vertexID : SV_VertexID) {
    return FullscreenCloudVS(vertexID);
}

// =============================================================================
// Pass 1: 512x512 R8_UNORM Cloud Shadow Map (Directional Sun Transmittance)
// =============================================================================
float4 PSCloudShadowMap(CloudVSOut input) : SV_Target {
    if (u_CloudAlbedoAndCoverage.w <= 0.001 || u_CloudShapeParams.z <= 0.0001 || u_CloudShadowParams.w <= 0.001) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }

    float extent = 1.0 / max(u_CloudShadowParams.z, 1e-6);
    float2 worldXZ = u_CloudShadowParams.xy + input.UV * extent;
    float3 sunDir = normalize(u_SunDirAndIntensity.xyz);
    if (sunDir.y <= 0.02) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }

    float bottomM = u_CloudShapeParams.x * 1000.0;
    float topM = max(u_CloudShapeParams.y * 1000.0, bottomM + 200.0);
    float3 rayDir = normalize(float3(sunDir.x, max(sunDir.y, 0.14), sunDir.z));
    float t0 = bottomM / rayDir.y;
    float t1 = topM / rayDir.y;
    const uint kShadowSteps = 8u;
    float dt = (t1 - t0) / float(kShadowSteps);
    float3 ro = float3(worldXZ.x, 0.0, worldXZ.y);

    float tau = 0.0;
    for (uint i = 0u; i < kShadowSteps; ++i) {
        float t = t0 + (float(i) + 0.5) * dt;
        float d = SampleCloudDensity(ro + rayDir * t, false);
        tau += d * dt;
    }

    float rawTrans = exp(-tau * 0.85);
    float vis = lerp(1.0, saturate(rawTrans), saturate(u_CloudShadowParams.w));
    return float4(vis, vis, vis, 1.0);
}

// =============================================================================
// Pass 2: Half-Resolution Temporal Volumetric Cloud Raymarch (AsyncCompute)
// =============================================================================
#if defined(KITE_CLOUD_PASS_RAYMARCH)
float2 CloudSkyTransmittanceUV(float r, float mu, float groundR, float topR) {
    float H = sqrt(max(topR * topR - groundR * groundR, 1e-4));
    float rho = sqrt(max(r * r - groundR * groundR, 0.0));
    float disc = r * r * (mu * mu - 1.0) + topR * topR;
    float d = max(-r * mu + sqrt(max(disc, 0.0)), 0.0);
    float dMin = topR - r;
    float dMax = rho + H;
    float2 uv = saturate(float2((d - dMin) / max(dMax - dMin, 1e-5), rho / max(H, 1e-5)));
    return (uv * float2(255.0, 63.0) + 0.5) / float2(256.0, 64.0);
}

float ComputeCloudLightEnergy(float3 samplePosM, float3 sunDir, float phaseVal) {
    float3 stepDir = normalize(float3(sunDir.x, max(sunDir.y, 0.08), sunDir.z));
    float lightTau = 0.0;
    float stepDists[4] = { 45.0, 120.0, 260.0, 520.0 };
    [unroll]
    for (uint i = 0u; i < 4u; ++i) {
        float d = SampleCloudDensity(samplePosM + stepDir * stepDists[i], false);
        lightTau += d * (i == 0u ? 45.0 : (stepDists[i] - stepDists[i - 1u]));
    }
    float primaryAtten = exp(-lightTau);
    float multiScatter = exp(-lightTau * 0.25) * u_CloudOpticalParams.z * 0.55;
    float powder = 1.0 - exp(-lightTau * 2.0) * 0.4;
    return max((primaryAtten * phaseVal + multiScatter * (1.0 / (4.0 * float(M_PI)))) * (0.65 + 0.35 * powder), 0.0);
}

[numthreads(8, 8, 1)]
void CSVolumetricClouds(uint3 dtid : SV_DispatchThreadID) {
    uint fullW = max((uint)u_ScreenAndTemporal.x, 1u);
    uint fullH = max((uint)u_ScreenAndTemporal.y, 1u);
    uint halfW = max((fullW + 1u) / 2u, 1u);
    uint halfH = max((fullH + 1u) / 2u, 1u);
    if (dtid.x >= halfW || dtid.y >= halfH) {
        return;
    }

    if (u_CloudAlbedoAndCoverage.w <= 0.001 || u_CloudShapeParams.z <= 0.0001) {
        u_OutCloudColor[dtid.xy] = float4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    float2 uv = (float2(dtid.xy) + 0.5) / float2(halfW, halfH);
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 nearPosH = mul(u_InvViewProjection, float4(ndc, KiteNearDepth, 1.0));
    float4 midPosH  = mul(u_InvViewProjection, float4(ndc, 0.5, 1.0));
    float3 nearPos  = nearPosH.xyz / (abs(nearPosH.w) > 1e-6 ? nearPosH.w : 1.0);
    float3 midPos   = midPosH.xyz  / (abs(midPosH.w)  > 1e-6 ? midPosH.w  : 1.0);
    float3 rayDir   = normalize(midPos - nearPos);
    float3 camPos   = u_CameraPosAndTime.xyz;

    int2 fullPx = clamp(int2(dtid.xy * 2u), int2(0, 0), int2(fullW - 1u, fullH - 1u));
    float sceneDepth = u_SceneDepth.Load(int3(fullPx, 0));
    float maxSceneDistM = 1e6;
    if (!KiteIsSkyDepth(sceneDepth)) {
        float4 sceneH = mul(u_InvViewProjection, float4(ndc, sceneDepth, 1.0));
        float3 sceneWP = sceneH.xyz / (abs(sceneH.w) > 1e-6 ? sceneH.w : 1.0);
        maxSceneDistM = length(sceneWP - camPos);
    }

    float bottomM = u_CloudShapeParams.x * 1000.0;
    float topM = max(u_CloudShapeParams.y * 1000.0, bottomM + 200.0);

    // Ray-plane intersection with horizontal cloud slab (robust near horizon with dist clamp)
    float tEnter = 0.0;
    float tExit = 0.0;
    if (camPos.y < bottomM) {
        if (rayDir.y <= 0.005) {
            u_OutCloudColor[dtid.xy] = float4(0.0, 0.0, 0.0, 1.0);
            return;
        }
        tEnter = (bottomM - camPos.y) / rayDir.y;
        tExit = (topM - camPos.y) / rayDir.y;
    } else if (camPos.y > topM) {
        if (rayDir.y >= -0.005) {
            u_OutCloudColor[dtid.xy] = float4(0.0, 0.0, 0.0, 1.0);
            return;
        }
        tEnter = (topM - camPos.y) / rayDir.y;
        tExit = (bottomM - camPos.y) / rayDir.y;
    } else {
        tEnter = 0.0;
        if (rayDir.y > 0.005) tExit = (topM - camPos.y) / rayDir.y;
        else if (rayDir.y < -0.005) tExit = (bottomM - camPos.y) / rayDir.y;
        else tExit = 45000.0;
    }

    tEnter = max(tEnter, 0.0);
    tExit = min(tExit, min(tEnter + 55000.0, maxSceneDistM));
    if (tExit <= tEnter + 1.0) {
        u_OutCloudColor[dtid.xy] = float4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    uint steps = clamp((uint)u_ScreenAndTemporal.w, 16u, 96u);
    float dt = (tExit - tEnter) / float(steps);
    float jitter = CloudHashScreen(int2(dtid.xy), (uint)u_PlanetAndFlags.z);

    float3 sunDir = normalize(u_SunDirAndIntensity.xyz);
    float cosTheta = dot(rayDir, sunDir);
    float phase = CloudDualLobePhase(cosTheta);

    float3 sunIrradiance = max(u_SunColorAndDay.rgb, 0.0) * max(u_SunDirAndIntensity.w, 0.0) * 6.0;
    if (u_PlanetAndFlags.w > 0.5) {
        float groundR = max(u_PlanetAndFlags.x, 100.0);
        float topR = groundR + 100.0;
        float r = groundR + max(camPos.y * 0.001 + 0.05, 0.05);
        float2 transUV = CloudSkyTransmittanceUV(r, sunDir.y, groundR, topR);
        sunIrradiance *= max(u_TransmittanceLUT.SampleLevel(u_LinearClamp, transUV, 0.0).rgb, 0.0);
    }
    float dayFactor = saturate(u_SunColorAndDay.w);
    float3 ambientTop = lerp(float3(0.015, 0.025, 0.05), float3(0.32, 0.46, 0.72), dayFactor);
    float3 ambientBot = lerp(float3(0.008, 0.012, 0.025), float3(0.14, 0.16, 0.22), dayFactor);

    float3 accumL = float3(0.0, 0.0, 0.0);
    float transmittance = 1.0;
    float weightSum = 0.0;
    float weightedDist = 0.5 * (tEnter + tExit);

    [loop]
    for (uint s = 0u; s < steps; ++s) {
        if (transmittance < 0.015) break;
        float t = tEnter + (float(s) + jitter) * dt;
        float3 sampleWP = camPos + rayDir * t;
        float density = SampleCloudDensity(sampleWP, true);
        if (density > 0.0005) {
            float stepT = exp(-density * dt);
            float hFrac = saturate((sampleWP.y - bottomM) / (topM - bottomM));
            float lightE = ComputeCloudLightEnergy(sampleWP, sunDir, phase);
            float3 amb = lerp(ambientBot, ambientTop, hFrac) * (0.4 + 0.6 * u_CloudOpticalParams.z);
            float3 scatter = u_CloudAlbedoAndCoverage.rgb * (sunIrradiance * lightE + amb);
            float integ = (1.0 - stepT);
            accumL += transmittance * scatter * integ;
            weightSum += transmittance * integ;
            weightedDist = (weightSum > 1e-4) ? lerp(weightedDist, t, (transmittance * integ) / weightSum) : t;
            transmittance *= stepT;
        }
    }

    // Distance aerial fade beyond horizon
    float distFade = exp(-max(tEnter - 12000.0, 0.0) * 0.000045);
    float4 currCloud = float4(min(accumL * distFade, 65000.0), lerp(1.0, saturate(transmittance), distFade));

    if (u_PlanetAndFlags.y > 0.5 && u_ScreenAndTemporal.z > 0.01) {
        float3 hitWP = camPos + rayDir * clamp(weightedDist, tEnter, tExit);
        float4 prevClip = mul(u_PrevViewProjection, float4(hitWP, 1.0));
        if (prevClip.w > 1e-4) {
            float2 prevNDC = prevClip.xy / prevClip.w;
            float2 prevUV = float2(prevNDC.x * 0.5 + 0.5, 0.5 - prevNDC.y * 0.5);
            if (all(prevUV >= float2(0.0, 0.0)) && all(prevUV <= float2(1.0, 1.0))) {
                float4 prevCloud = u_PrevCloudColor.SampleLevel(u_LinearClamp, prevUV, 0.0);
                float blend = clamp(u_ScreenAndTemporal.z, 0.0, 0.96);
                currCloud = lerp(currCloud, prevCloud, blend);
            }
        }
    }

    u_OutCloudColor[dtid.xy] = float4(max(currCloud.rgb, 0.0), saturate(currCloud.a));
}
#endif

// =============================================================================
// Pass 3: Hardware Premultiplied-Alpha Composite (Src = One, Dst = SrcAlpha)
// =============================================================================
#if defined(KITE_CLOUD_PASS_COMPOSITE)
float4 PSCloudComposite(CloudVSOut input) : SV_Target {
    if (u_CloudAlbedoAndCoverage.w <= 0.001 || u_CloudShapeParams.z <= 0.0001) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    int2 fullMax = max(int2(u_ScreenAndTemporal.xy) - int2(1, 1), int2(0, 0));
    int2 px = clamp(int2(input.Position.xy), int2(0, 0), fullMax);
    float depth = u_SceneDepth.Load(int3(px, 0));
    if (!KiteIsSkyDepth(depth)) {
        float2 ndc = float2(input.UV.x * 2.0 - 1.0, 1.0 - input.UV.y * 2.0);
        float4 sceneH = mul(u_InvViewProjection, float4(ndc, depth, 1.0));
        float3 sceneWP = sceneH.xyz / (abs(sceneH.w) > 1e-6 ? sceneH.w : 1.0);
        float bottomM = u_CloudShapeParams.x * 1000.0;
        if (u_CameraPosAndTime.y < bottomM && sceneWP.y < bottomM - 5.0) {
            return float4(0.0, 0.0, 0.0, 1.0);
        }
    }
    float4 cloud = u_CurrCloudColor.SampleLevel(u_LinearClamp, input.UV, 0.0);
    return float4(min(max(cloud.rgb, 0.0), 65000.0), saturate(cloud.a));
}
#endif
