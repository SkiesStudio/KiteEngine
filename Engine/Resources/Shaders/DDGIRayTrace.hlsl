// =============================================================================
// KiteEngine - Hardware Inline RayQuery RT-DDGI Probe Update (M47-C2.1)
// Compiles CSTraceProbes under SM 6.6 (D3D12 DXIL & Vulkan 1.3 SPV_KHR_ray_query),
// and CSRTUpdateIrradiance / CSRTUpdateDistanceMoments / CSRTRelocateAndClassifyProbes
// under SM 6.0 consuming the traced DDGIRayPayload buffer.
// =============================================================================

#define KITE_DDGI_CBUFFER_REGISTER b0
#include "DDGICommon.hlsli"

struct DDGIRayPayload {
    float4 RadianceAndFront; // rgb = radiance, w = frontFlag (1.0 front/sky, 0.0 backface)
    float4 DirAndDist;       // xyz = unit world ray direction, w = clamped hit distance
};

static const uint KITE_DDGI_MAX_RAYS_PER_PROBE = 256u;

#ifdef KITE_DDGI_RT_TRACE

#include "RayTracingCommon.hlsli"

cbuffer DDGIRTFrameConstants : register(b1, space0) {
    float4 u_RTLWCTLASOrigin;        // xyz = TLAS origin subtract offset, w = reserved
    float4 u_RTSunDirAndAngle;       // xyz = normalized sun direction, w = solarAngularRadius
    float4 u_RTSunColorAndDayFactor; // rgb = sunColor * intensity, w = dayFactor
    float4 u_RTAtmoParams;           // x = camAltKm, y = groundRadiusKm, z = topRadiusKm, w = skyIntensity
    float4 u_RTAmbientAndControl;    // rgb = ambient * intensity, w = raysPerProbe
    uint4  u_RTTraceParams;          // x = frameIndex, y = hasAtmoSky, z = hasTLAS, w = hasHistoryMultiBounce
    float4 u_RTReserved[10];
};

Texture2D<float4>                      u_IrradianceAtlasSRV : register(t0, space1);
Texture2D<float4>                      u_DistanceAtlasSRV   : register(t1, space1);
Texture2D<float4>                      u_SkyViewLUT         : register(t2, space1);
Texture2D<float4>                      u_TransmittanceLUT   : register(t3, space1);
TextureCube<float4>                    u_FallbackEnvCube    : register(t4, space1);
RaytracingAccelerationStructure        g_SceneTLAS          : register(t5, space1);
StructuredBuffer<KiteRTInstanceMeta>   g_InstanceMeta       : register(t6, space1);
StructuredBuffer<KiteRTVertexAttr>     g_GeoVertices        : register(t7, space1);
StructuredBuffer<uint>                 g_GeoIndices         : register(t8, space1);
SamplerState                           u_LinearClampSampler : register(s0, space1);

RWStructuredBuffer<DDGIRayPayload>   u_RayResultsUAV      : register(u0, space2);

float3 DDGIBuildRayDirection(uint rayIdx, uint rayCount, uint frameIndex, uint probeIdx) {
    float n = max(float(rayCount), 1.0);
    float z = 1.0 - (2.0 * float(rayIdx) + 1.0) / n;
    float r = sqrt(max(0.0, 1.0 - z * z));
    float phi = float(rayIdx) * 2.39996322972865332;
    float3 d = float3(r * cos(phi), z, r * sin(phi));

    // Deterministic quasi-random per-frame unit quaternion rotation to remove coherent angular bias.
    uint seed = (frameIndex * 747796405u + probeIdx * 2891336453u + 1013904223u);
    seed = ((seed >> 16u) ^ seed) * 0x45d9f3bu;
    seed = ((seed >> 16u) ^ seed) * 0x45d9f3bu;
    seed = (seed >> 16u) ^ seed;
    float u1 = float(seed & 0xFFFFu) / 65536.0;
    float u2 = float((seed >> 16u) & 0xFFFFu) / 65536.0;
    float u3 = frac(float(frameIndex & 1023u) * 0.7548776662466927 + float(probeIdx) * 0.5698402909980532);

    float s1 = sqrt(max(0.0, 1.0 - u1));
    float s2 = sqrt(max(0.0, u1));
    float a2 = 6.28318530718 * u2;
    float a3 = 6.28318530718 * u3;
    float4 q = float4(s1 * sin(a2), s1 * cos(a2), s2 * sin(a3), s2 * cos(a3));

    float3 t = 2.0 * cross(q.xyz, d);
    return normalize(d + q.w * t + cross(q.xyz, t));
}

[numthreads(64, 1, 1)]
void CSTraceProbes(uint3 groupID : SV_GroupID, uint3 localID : SV_GroupThreadID) {
    uint updateCount = uint(u_DDGIUpdateParams.y + 0.5);
    uint raysPerProbe = clamp(uint(u_RTAmbientAndControl.w + 0.5), 1u, KITE_DDGI_MAX_RAYS_PER_PROBE);
    uint captureSlot = groupID.y;
    uint rayIdx = groupID.x * 64u + localID.x;
    if (captureSlot >= updateCount || rayIdx >= raysPerProbe) {
        return;
    }

    uint batchPacked = DDGIUnpackBatchSlot(captureSlot);
    uint probeIdx = batchPacked & 0xFFFFu;
    uint cascadeIdx = min((batchPacked >> 16u) & 0x3u, 2u);
    bool slotReset = ((batchPacked >> 18u) & 1u) != 0u;

    int3 dims = max(int3(u_DDGIGridDimensions.xyz + 0.5), int3(1, 1, 1));
    uint probesPerCascade = max(uint(u_DDGIGridDimensions.w + 0.5), 1u);
    uint atlasCols = max(uint(u_DDGIGridOrigin.w + 0.5), 1u);
    uint atlasRows = max(uint(u_DDGIFlags.w + 0.5), 1u);

    uint localStorageIdx = probeIdx % probesPerCascade;
    int3 storageCoord = DDGIProbeIndexToCoord(localStorageIdx, dims);
    int3 scrollOffset = int3(round(u_DDGICascadeScrollOffset[cascadeIdx].xyz));
    int3 localCoord = DDGIPositiveMod3(storageCoord - scrollOffset, dims);
    float3 probeWorldPos = u_DDGICascadeOrigin[cascadeIdx].xyz + float3(localCoord) * u_DDGICascadeSpacing[cascadeIdx].xyz;

    uint featureFlags = uint(u_DDGIClipParams.w + 0.5);
    bool relocEnabled = (featureFlags & 1u) != 0u;
    if (relocEnabled && u_RTTraceParams.w > 0u && !slotReset && (u_DDGIFlags.z < 0.5)) {
        int2 metaTexel = DDGIProbeDataTexel(probeIdx, atlasCols, atlasRows);
        float4 prevData = u_DistanceAtlasSRV.Load(int3(metaTexel, 0));
        if (!any(isnan(prevData.xyz)) && !any(isinf(prevData.xyz))) {
            probeWorldPos += prevData.xyz;
        }
    }

    float3 probePosTLAS = probeWorldPos - u_RTLWCTLASOrigin.xyz;
    float maxDist = max(u_DDGICascadeOrigin[cascadeIdx].w, 1.0);
    float3 rayDir = DDGIBuildRayDirection(rayIdx, raysPerProbe, u_RTTraceParams.x, probeIdx);

    DDGIRayPayload outPayload;
    outPayload.RadianceAndFront = float4(0.0, 0.0, 0.0, 1.0);
    outPayload.DirAndDist = float4(rayDir, maxDist);

    bool miss = true;
    if (u_RTTraceParams.z > 0u) {
        RayDesc ray;
        ray.Origin = probePosTLAS;
        ray.Direction = rayDir;
        ray.TMin = 0.01;
        ray.TMax = maxDist;

        RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
        q.TraceRayInline(g_SceneTLAS, RAY_FLAG_NONE, KITE_RT_MASK_GI, ray);
        while (q.Proceed()) {
            if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
                if (KiteEvaluateCutoutAlphaCandidate(
                        g_InstanceMeta, g_GeoVertices, g_GeoIndices,
                        q.CandidateInstanceID(), q.CandidatePrimitiveIndex(),
                        q.CandidateTriangleBarycentrics(), 2.0)) {
                    q.CommitNonOpaqueTriangleHit();
                }
            }
        }

        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            miss = false;
            uint instID = q.CommittedInstanceID();
            KiteRTInstanceMeta hitMeta = g_InstanceMeta[instID];
            bool isTwoSided = (hitMeta.InstanceFlags & KITE_RT_INSTANCE_FLAG_TWO_SIDED) != 0u;
            bool isFront = q.CommittedTriangleFrontFace() || isTwoSided;
            float hitT = clamp(q.CommittedRayT(), 0.0, maxDist);

            if (!isFront) {
                outPayload.RadianceAndFront = float4(0.0, 0.0, 0.0, 0.0);
                outPayload.DirAndDist = float4(rayDir, hitT);
            } else {
                KiteRTHitSurface hit = KiteEvaluateRTHitSurface(
                    g_InstanceMeta, g_GeoVertices, g_GeoIndices,
                    instID, q.CommittedPrimitiveIndex(), q.CommittedTriangleBarycentrics(),
                    ray.Origin, ray.Direction, hitT, q.CommittedObjectToWorld3x4(),
                    q.CommittedTriangleFrontFace(), 2.0, false);

                float3 diffuseAlbedo = max(hit.Albedo.rgb, 0.0) * (1.0 - saturate(hit.Metallic));
                float3 sunDir = KiteRTSafeNormalize(u_RTSunDirAndAngle.xyz, float3(0.0, 1.0, 0.0));
                float NdotL = saturate(dot(hit.WorldNormal, sunDir));
                float sunVis = 1.0;
                if (NdotL > 0.0 && dot(u_RTSunColorAndDayFactor.rgb, u_RTSunColorAndDayFactor.rgb) > 0.0) {
                    float3 shadowOrigin = KiteRTNormalOffsetRayOrigin(hit.WorldPos, hit.WorldNormal, 0.03);
                    sunVis = KiteTraceVisibilityRay(
                        g_SceneTLAS, g_InstanceMeta, g_GeoVertices, g_GeoIndices,
                        shadowOrigin, sunDir, 0.01, max(maxDist * 4.0, 120.0), 0xFFu, 2.0) ? 1.0 : 0.0;
                }

                float3 bounceIrrad = float3(0.0, 0.0, 0.0);
                if (u_RTTraceParams.w > 0u && u_DDGIFlags.y > 0.5 && u_DDGIFlags.x > 0.5) {
                    float3 hitWorldPos = hit.WorldPos + u_RTLWCTLASOrigin.xyz;
                    float4 sampled = DDGISampleVolumeIrradiance(
                        u_IrradianceAtlasSRV, u_DistanceAtlasSRV, u_LinearClampSampler,
                        hitWorldPos, hit.WorldNormal, -rayDir);
                    float normScale = max(u_DDGIParams.x, 1e-4);
                    bounceIrrad = (max(sampled.rgb, 0.0) / normScale) * sampled.a * 0.85;
                }

                float3 directDiffuse = diffuseAlbedo * (1.0 / DDGI_PI) * u_RTSunColorAndDayFactor.rgb * (NdotL * sunVis);
                float3 multiBounce = diffuseAlbedo * bounceIrrad;
                float3 ambientTerm = diffuseAlbedo * u_RTAmbientAndControl.rgb * hit.AO;
                float3 rad = clamp(directDiffuse + multiBounce + ambientTerm + max(hit.Emissive, 0.0), 0.0, 65000.0);
                outPayload.RadianceAndFront = float4(rad, 1.0);
                outPayload.DirAndDist = float4(rayDir, hitT);
            }
        }
    }

    if (miss) {
        float3 skyRad;
        if (u_RTTraceParams.y > 0u) {
            skyRad = KiteSampleSkyMissRadiance(
                u_SkyViewLUT, u_TransmittanceLUT, u_LinearClampSampler,
                rayDir, u_RTSunDirAndAngle.xyz, u_RTSunColorAndDayFactor.rgb,
                u_RTAtmoParams.x, u_RTAtmoParams.y, u_RTAtmoParams.z,
                u_RTSunColorAndDayFactor.w, u_RTAtmoParams.w, u_RTSunDirAndAngle.w);
        } else {
            skyRad = u_FallbackEnvCube.SampleLevel(u_LinearClampSampler, rayDir, 1.5).rgb * max(u_RTAtmoParams.w, 0.0);
        }
        skyRad = any(isnan(skyRad) | isinf(skyRad)) ? float3(0.0, 0.0, 0.0) : clamp(skyRad, 0.0, 65000.0);
        outPayload.RadianceAndFront = float4(skyRad, 1.0);
        outPayload.DirAndDist = float4(rayDir, maxDist);
    }

    u_RayResultsUAV[captureSlot * KITE_DDGI_MAX_RAYS_PER_PROBE + rayIdx] = outPayload;
}

#else

StructuredBuffer<DDGIRayPayload> u_RayResultsSRV : register(t0, space1);

#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> u_IrradianceAtlas : register(u0, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> u_DistanceAtlas   : register(u1, space2);
RWStructuredBuffer<float4> u_RelocationFeedback : register(u2, space2);

groupshared float4 gs_RTRadFront[256];
groupshared float4 gs_RTDirDist[256];
groupshared float4 gs_RTIrradTile[64];

[numthreads(8, 8, 1)]
void CSRTUpdateIrradiance(uint3 groupID : SV_GroupID, uint3 localID : SV_GroupThreadID) {
    uint captureSlot = groupID.x;
    uint updateCount = uint(u_DDGIUpdateParams.y + 0.5);
    if (captureSlot >= updateCount) {
        return;
    }

    uint batchPacked = DDGIUnpackBatchSlot(captureSlot);
    uint probeIdx = batchPacked & 0xFFFFu;
    bool slotReset = ((batchPacked >> 18u) & 1u) != 0u;
    uint raysPerProbe = clamp(uint(u_DDGIUpdateParams.w + 0.5), 1u, KITE_DDGI_MAX_RAYS_PER_PROBE);

    uint atlasCols = max(uint(u_DDGIGridOrigin.w + 0.5), 1u);
    uint2 probeTile = DDGIProbeIndexToAtlasTile(probeIdx, atlasCols);
    uint2 tileOrigin = probeTile * DDGI_IRRADIANCE_TILE;
    uint localLinear = localID.y * 8u + localID.x;

    [unroll]
    for (uint s = 0u; s < 4u; ++s) {
        uint idx = localLinear + s * 64u;
        if (idx < raysPerProbe) {
            DDGIRayPayload p = u_RayResultsSRV[captureSlot * KITE_DDGI_MAX_RAYS_PER_PROBE + idx];
            gs_RTRadFront[idx] = p.RadianceAndFront;
            gs_RTDirDist[idx] = p.DirAndDist;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    bool isInterior = (localID.x >= 1u && localID.x <= DDGI_IRRADIANCE_INTERIOR &&
                       localID.y >= 1u && localID.y <= DDGI_IRRADIANCE_INTERIOR);
    if (isInterior) {
        float2 oct = ((float2(localID.xy - 1u) + 0.5) / float(DDGI_IRRADIANCE_INTERIOR)) * 2.0 - 1.0;
        float3 normalDir = DDGIOctDecode(oct);

        float3 irradSum = float3(0.0, 0.0, 0.0);
        float cosWeightSum = 0.0;
        float frontSamples = 0.0;

        for (uint k = 0u; k < raysPerProbe; ++k) {
            float4 radFront = gs_RTRadFront[k];
            float3 rayDir = gs_RTDirDist[k].xyz;
            float frontFlag = radFront.a;
            frontSamples += frontFlag;

            float cosTheta = max(dot(rayDir, normalDir), 0.0);
            irradSum += max(radFront.rgb, 0.0) * (cosTheta * frontFlag);
            cosWeightSum += cosTheta;
        }

        float3 newIrrad = (cosWeightSum > 1e-6) ? (irradSum / cosWeightSum) : float3(0.0, 0.0, 0.0);
        if (any(isnan(newIrrad)) || any(isinf(newIrrad))) {
            newIrrad = float3(0.0, 0.0, 0.0);
        }

        uint2 writeCoord = tileOrigin + localID.xy;
        float4 prev = u_IrradianceAtlas[writeCoord];
        bool valid = (frontSamples / float(raysPerProbe)) > (1.0 - DDGI_BACKFACE_REJECT_RATIO);
        bool resetSeed = slotReset || (u_DDGIFlags.z > 0.5) || (prev.a <= 0.001);
        float hysteresis = resetSeed ? 0.0 : clamp(u_DDGIParams.y, 0.0, 0.99);
        float3 blended = lerp(newIrrad, max(prev.rgb, float3(0.0, 0.0, 0.0)), hysteresis);
        gs_RTIrradTile[localLinear] = valid ? float4(blended, 1.0) : float4(0.0, 0.0, 0.0, 0.0);
    } else {
        gs_RTIrradTile[localLinear] = float4(0.0, 0.0, 0.0, 0.0);
    }
    GroupMemoryBarrierWithGroupSync();

    uint2 srcCoord = DDGIMirrorInteriorCoord(localID.xy, DDGI_IRRADIANCE_INTERIOR);
    u_IrradianceAtlas[tileOrigin + localID.xy] = gs_RTIrradTile[srcCoord.y * 8u + srcCoord.x];
}

groupshared float4 gs_RTDistTile[256];

[numthreads(16, 16, 1)]
void CSRTUpdateDistanceMoments(uint3 groupID : SV_GroupID, uint3 localID : SV_GroupThreadID) {
    uint captureSlot = groupID.x;
    uint updateCount = uint(u_DDGIUpdateParams.y + 0.5);
    if (captureSlot >= updateCount) {
        return;
    }

    uint batchPacked = DDGIUnpackBatchSlot(captureSlot);
    uint probeIdx = batchPacked & 0xFFFFu;
    uint cascadeIdx = min((batchPacked >> 16u) & 0x3u, 2u);
    bool slotReset = ((batchPacked >> 18u) & 1u) != 0u;
    uint raysPerProbe = clamp(uint(u_DDGIUpdateParams.w + 0.5), 1u, KITE_DDGI_MAX_RAYS_PER_PROBE);

    uint atlasCols = max(uint(u_DDGIGridOrigin.w + 0.5), 1u);
    uint2 probeTile = DDGIProbeIndexToAtlasTile(probeIdx, atlasCols);
    uint2 tileOrigin = probeTile * DDGI_DISTANCE_TILE;
    uint localLinear = localID.y * 16u + localID.x;

    if (localLinear < raysPerProbe) {
        DDGIRayPayload p = u_RayResultsSRV[captureSlot * KITE_DDGI_MAX_RAYS_PER_PROBE + localLinear];
        float signedDist = (p.RadianceAndFront.a >= 0.5) ? p.DirAndDist.w : -p.DirAndDist.w;
        gs_RTDirDist[localLinear] = float4(p.DirAndDist.xyz, signedDist);
    }
    GroupMemoryBarrierWithGroupSync();

    bool isInterior = (localID.x >= 1u && localID.x <= DDGI_DISTANCE_INTERIOR &&
                       localID.y >= 1u && localID.y <= DDGI_DISTANCE_INTERIOR);
    if (isInterior) {
        float2 oct = ((float2(localID.xy - 1u) + 0.5) / float(DDGI_DISTANCE_INTERIOR)) * 2.0 - 1.0;
        float3 texelDir = DDGIOctDecode(oct);

        float rSum = 0.0;
        float rSqSum = 0.0;
        float weightSum = 0.0;
        float backfaceCount = 0.0;

        for (uint k = 0u; k < raysPerProbe; ++k) {
            float4 rd = gs_RTDirDist[k];
            if (rd.w < 0.0) {
                backfaceCount += 1.0;
            }
            float cosAlpha = max(dot(rd.xyz, texelDir), 0.0);
            if (cosAlpha > 0.0) {
                float w = pow(cosAlpha, 24.0);
                if (w > 1e-5) {
                    float dist = abs(rd.w);
                    rSum += dist * w;
                    rSqSum += (dist * dist) * w;
                    weightSum += w;
                }
            }
        }

        float maxDist = max(u_DDGICascadeOrigin[cascadeIdx].w, 1.0);
        float newMean = (weightSum > 1e-6) ? clamp(rSum / weightSum, 0.0, maxDist) : maxDist;
        float newMeanSq = (weightSum > 1e-6) ? clamp(rSqSum / weightSum, newMean * newMean, maxDist * maxDist) : (maxDist * maxDist);
        float backfaceRatio = saturate(backfaceCount / float(raysPerProbe));

        uint2 writeCoord = tileOrigin + localID.xy;
        float4 prev = u_DistanceAtlas[writeCoord];
        bool resetSeed = slotReset || (u_DDGIFlags.z > 0.5) || (prev.z <= 0.001) || prev.w >= DDGI_BACKFACE_REJECT_RATIO;
        float hysteresis = resetSeed ? 0.0 : clamp(u_DDGIParams.y, 0.0, 0.99);

        float mean = lerp(newMean, prev.x, hysteresis);
        float meanSq = lerp(newMeanSq, prev.y, hysteresis);
        gs_RTDistTile[localLinear] = float4(mean, meanSq, 1.0, backfaceRatio);
    } else {
        gs_RTDistTile[localLinear] = float4(0.0, 0.0, 0.0, 0.0);
    }
    GroupMemoryBarrierWithGroupSync();

    uint2 srcCoord = DDGIMirrorInteriorCoord(localID.xy, DDGI_DISTANCE_INTERIOR);
    u_DistanceAtlas[tileOrigin + localID.xy] = gs_RTDistTile[srcCoord.y * 16u + srcCoord.x];
}

[numthreads(16, 16, 1)]
void CSRTRelocateAndClassifyProbes(uint3 groupID : SV_GroupID, uint3 localID : SV_GroupThreadID) {
    uint captureSlot = groupID.x;
    uint updateCount = uint(u_DDGIUpdateParams.y + 0.5);
    if (captureSlot >= updateCount) {
        return;
    }

    uint batchPacked = DDGIUnpackBatchSlot(captureSlot);
    uint probeIdx = batchPacked & 0xFFFFu;
    uint cascadeIdx = min((batchPacked >> 16u) & 0x3u, 2u);
    bool slotReset = ((batchPacked >> 18u) & 1u) != 0u;
    uint raysPerProbe = clamp(uint(u_DDGIUpdateParams.w + 0.5), 1u, KITE_DDGI_MAX_RAYS_PER_PROBE);

    uint localLinear = localID.y * 16u + localID.x;
    if (localLinear < raysPerProbe) {
        DDGIRayPayload p = u_RayResultsSRV[captureSlot * KITE_DDGI_MAX_RAYS_PER_PROBE + localLinear];
        float signedDist = (p.RadianceAndFront.a >= 0.5) ? p.DirAndDist.w : -p.DirAndDist.w;
        gs_RTDirDist[localLinear] = float4(p.DirAndDist.xyz, signedDist);
    }
    GroupMemoryBarrierWithGroupSync();

    if (localLinear == 0u) {
        float maxDist = max(u_DDGICascadeOrigin[cascadeIdx].w, 1.0);
        float totalBack = 0.0;
        float cBackDist = maxDist + 1.0;
        float3 cBackDir = float3(0.0, 1.0, 0.0);
        float cFrontDist = maxDist + 1.0;
        float3 cFrontDir = float3(0.0, 1.0, 0.0);
        float fFrontDist = 0.0;

        for (uint k = 0u; k < raysPerProbe; ++k) {
            float4 rd = gs_RTDirDist[k];
            if (rd.w < 0.0) {
                totalBack += 1.0;
                float d = abs(rd.w);
                if (d < cBackDist) {
                    cBackDist = d;
                    cBackDir = rd.xyz;
                }
            } else {
                float d = rd.w;
                if (d < cFrontDist) {
                    cFrontDist = d;
                    cFrontDir = rd.xyz;
                }
                if (d > fFrontDist) {
                    fFrontDist = d;
                }
            }
        }

        uint atlasCols = max(uint(u_DDGIGridOrigin.w + 0.5), 1u);
        uint atlasRows = max(uint(u_DDGIFlags.w + 0.5), 1u);
        int2 metaTexel = DDGIProbeDataTexel(probeIdx, atlasCols, atlasRows);
        bool resetAll = slotReset || (u_DDGIFlags.z > 0.5);
        float4 prevData = resetAll ? float4(0.0, 0.0, 0.0, 0.0) : u_DistanceAtlas[metaTexel];
        float3 prevOffset = prevData.xyz;
        if (any(isnan(prevOffset)) || any(isinf(prevOffset))) {
            prevOffset = float3(0.0, 0.0, 0.0);
        }

        float backfaceRatio = saturate(totalBack / float(raysPerProbe));
        float3 spacing = max(u_DDGICascadeSpacing[cascadeIdx].xyz, float3(0.05, 0.05, 0.05));
        float minSpacing = min(spacing.x, min(spacing.y, spacing.z));
        float minFrontDist = min(max(u_DDGIRelocationParams.x, 0.02), minSpacing * 0.35);
        float3 maxOffset = spacing * clamp(u_DDGIRelocationParams.y, 0.0, 0.45);
        uint featureFlags = uint(u_DDGIClipParams.w + 0.5);

        float3 newOffset = prevOffset;
        if ((featureFlags & 1u) != 0u) {
            float3 delta = float3(0.0, 0.0, 0.0);
            if (backfaceRatio > DDGI_BACKFACE_REJECT_RATIO && cBackDist < maxDist) {
                delta = cBackDir * (cBackDist + minFrontDist * 0.5);
            } else if (cFrontDist < minFrontDist && fFrontDist > minFrontDist) {
                delta = -cFrontDir * (minFrontDist - cFrontDist);
            } else if (cFrontDist > minFrontDist * 2.5 && backfaceRatio < 0.02 && length(prevOffset) > 1e-3) {
                delta = -prevOffset * 0.1;
            }
            newOffset = clamp(prevOffset + delta, -maxOffset, maxOffset);
            if (any(isnan(newOffset)) || any(isinf(newOffset))) {
                newOffset = float3(0.0, 0.0, 0.0);
            }
        } else {
            newOffset = float3(0.0, 0.0, 0.0);
        }

        float state = 1.0;
        if ((featureFlags & 2u) != 0u) {
            if (backfaceRatio >= DDGI_BACKFACE_REJECT_RATIO) {
                state = -1.0;
            } else if (length(newOffset) > 0.01) {
                state = 2.0;
            } else {
                state = 1.0;
            }
        } else if (length(newOffset) > 0.01) {
            state = 2.0;
        }

        float4 packed = float4(newOffset, state);
        u_DistanceAtlas[metaTexel] = packed;
        u_RelocationFeedback[captureSlot] = packed;
    }
}

#endif
