// =============================================================================
// Kite Engine - VFXParticleUber.hlsl
// SM 6.0 space7 Vertex-Pulling Particle Pipeline (D3D12 DXIL & Vulkan 1.3 SPIR-V)
// Zero Push Constants (256B Dynamic Root CBV at b0, space0)
// Supports Unlit, VolumetricWrap, StandardPBR across all 5 Blend Modes
// =============================================================================

#define KITE_VFX_DRAW_CONSTANTS_REGISTER b0
#include "KiteDepthCommon.hlsli"
#include "VFXVertexPullCommon.hlsli"

#define KITE_FROXEL_CONSTANTS_REGISTER b7
#include "FroxelFogCommon.hlsli"

#define KITE_DDGI_CBUFFER_REGISTER b8
#include "DDGICommon.hlsli"

#include "ClusteredLightingCommon.hlsli"

cbuffer SceneConstants : register(b1, space0) {
    float4x4 u_ViewProjection;
    float4x4 u_View;
    float4x4 u_Projection;
    float4   u_CameraPosition; // xyz = CamPos, w = HDR/ToneMap flag
    float4   u_AmbientLight;
    float4   u_SunDirection;
    float4   u_SunColor;
};

struct DirectionalSunLight {
    float4 DirectionAndIlluminance;
    float4 ColorAndAmbient;
    float4 AmbientColor;
    float4 ShadowParams;
};

struct PointLightData {
    float4 PositionAndRadius;
    float4 ColorAndIntensity;
    float4 Params;
    float4 Reserved;
};

struct SpotLightData {
    float4 PositionAndRange;
    float4 DirectionAndIntensity;
    float4 ColorAndInnerAngle;
    float4 AngleParams;
};

struct RectLightData {
    float4 PositionAndWidth;
    float4 DirectionAndHeight;
    float4 UpAndRange;
    float4 ColorAndIntensity;
};

cbuffer MultiLightBuffer : register(b2, space0) {
    DirectionalSunLight u_SunLight;
    uint4               u_LightCounts;        // x=PointCount, y=SpotCount, z=HasSun, w=UseIBL
    float4              u_CameraPosExposure;
    float4              u_LightReserved[2];   // [0].x=disableLobes, [0].y=envStrength, [1].x=RectCount
    PointLightData      u_PointLights[16];
    SpotLightData       u_SpotLights[16];
    RectLightData       u_RectLights[2];
    uint4               u_SunLightChannelAndCookie;
    uint4               u_RectLightChannelAndCookie[2];
    uint4               u_ExtendedLightPadding[13];
};

// space0 Root Samplers (0 Root Signature DWORDs)
SamplerState u_LinearClampSampler : register(s0, space0);
SamplerState u_LinearWrapSampler  : register(s1, space0);

// space1 Per-Emitter Material Textures
Texture2D u_ParticleTexture   : register(t0, space1);
Texture2D u_ParticleNormalMap : register(t1, space1);
Texture2D u_ParticleFlowMap   : register(t2, space1);

// space2 Scene Shared Snapshots & IBL
TextureCube      u_IrradianceMap     : register(t0, space2);
TextureCube      u_PrefilterMap      : register(t1, space2);
Texture2D        u_BRDFLUT           : register(t2, space2);
Texture2D        u_OpaqueSceneColor  : register(t5, space2);
Texture2D<float> u_OpaqueSceneDepth  : register(t6, space2);

// space5 Volumetric Froxel Fog
Texture3D<float4> u_FroxelIntegrated : register(t0, space5);
Texture3D<float4> u_FroxelMedia      : register(t1, space5);

static const float2 c_QuadCornerPos[4] = {
    float2(-0.5, -0.5),
    float2( 0.5, -0.5),
    float2( 0.5,  0.5),
    float2(-0.5,  0.5)
};

static const float2 c_QuadCornerUV[4] = {
    float2(0.0, 0.0),
    float2(1.0, 0.0),
    float2(1.0, 1.0),
    float2(0.0, 1.0)
};

struct PSInput {
    float4 Position      : SV_Position;
    float2 TexCoord      : TEXCOORD0;
    float2 TexCoordNext  : TEXCOORD1;
    float  SubFrameBlend : BLENDWEIGHT;
    float2 QuadCoord     : QUADCOORD;
    float4 Color         : COLOR;
    float3 WorldPos      : WORLDPOS;
    float3 ViewPos       : VIEWPOS;
    float3 Normal        : NORMAL;
    float3 Tangent       : TEXCOORD2;
    float3 Bitangent     : TEXCOORD3;
};

PSInput VSMain(uint vertexID : SV_VertexID, uint instanceID : SV_InstanceID) {
    PSInput output;

    uint corner = vertexID & 3u;
    float2 quadPos = c_QuadCornerPos[corner];
    float2 quadUV  = c_QuadCornerUV[corner];

    uint pIdx = g_VFXDrawIndices[u_VFXBaseIndexOffset + instanceID];
    VFXRenderParticle p = g_VFXParticles[u_VFXBaseParticleOffset + pIdx];
    VFXEmitterHeader hdr = g_VFXEmitterHeaders[u_VFXEmitterHeaderIdx];

    float4 color = VFXUnpackColor(p);
    float2 ageBlend = VFXUnpackHalf2(p.AgeAndSubBlend_Half2);
    float4 quat = VFXUnpackQuatSnorm16(p.QuatSnorm16_XY, p.QuatSnorm16_ZW);

    float2 uv0, uv1;
    VFXComputeFlipbookUVs(p.FlipbookFrames16, hdr.AtlasAndSoftParams.xy, quadUV, u_VFXAtlasAndRibbonParams.xy, uv0, uv1);
    output.TexCoord = uv0;
    output.TexCoordNext = uv1;
    output.SubFrameBlend = ageBlend.y;
    output.QuadCoord = quadUV;
    output.Color = color;

    bool isLocal = (hdr.ModeFlags.y == 1u);
    float3 centerWS = p.Position;
    float3 velWS = p.Velocity;
    float scaleFactor = p.ScaleX;
    if (isLocal) {
        centerWS = mul(hdr.LocalToWorld, float4(p.Position, 1.0)).xyz;
        velWS = mul((float3x3)hdr.LocalToWorld, p.Velocity);
        float sx = length(float3(hdr.LocalToWorld[0][0], hdr.LocalToWorld[1][0], hdr.LocalToWorld[2][0]));
        float sy = length(float3(hdr.LocalToWorld[0][1], hdr.LocalToWorld[1][1], hdr.LocalToWorld[2][1]));
        float sz = length(float3(hdr.LocalToWorld[0][2], hdr.LocalToWorld[1][2], hdr.LocalToWorld[2][2]));
        scaleFactor *= max(sx, max(sy, sz));
    }

    // Extract 2D spin cos/sin from unit quaternion around billboard normal
    float cosRot = 1.0 - 2.0 * (quat.y * quat.y + quat.z * quat.z);
    float sinRot = 2.0 * (quat.w * quat.z + quat.x * quat.y);
    float2 rotPos = float2(
        quadPos.x * cosRot - quadPos.y * sinRot,
        quadPos.x * sinRot + quadPos.y * cosRot) * scaleFactor;

    // Camera right & up extracted from view matrix rows
    float3 camRight = normalize(float3(u_View[0][0], u_View[0][1], u_View[0][2]));
    float3 camUp    = normalize(float3(u_View[1][0], u_View[1][1], u_View[1][2]));
    float3 worldRight = camRight;
    float3 worldUp = camUp;

    uint orient = hdr.ModeFlags.x;
    if (orient == 1u) { // AxialY
        worldUp = float3(0.0, 1.0, 0.0);
        float3 toCam = u_CameraPosition.xyz - centerWS;
        toCam.y = 0.0;
        float dCam = length(toCam);
        worldRight = (dCam > 0.0001) ? normalize(cross(worldUp, toCam / dCam)) : float3(1.0, 0.0, 0.0);
    } else if (orient == 2u) { // VelocityAligned
        float speed = length(velWS);
        if (speed > 0.001) {
            float3 dir = velWS / speed;
            float3 toCamVec = u_CameraPosition.xyz - centerWS;
            float toCamLen = length(toCamVec);
            float3 toCam = (toCamLen > 0.0001) ? (toCamVec / toCamLen) : float3(0.0, 0.0, 1.0);
            float3 rightCandidate = cross(dir, toCam);
            worldRight = (dot(rightCandidate, rightCandidate) > 1e-6) ? normalize(rightCandidate) : camRight;
            worldUp = dir;
            rotPos.y *= max(1.0, speed * hdr.LightingAndStretch.w);
        }
    } else if (orient == 3u) { // CustomAxis
        float3 axis = u_VFXCustomAxisAndSoft.xyz;
        float axisLen = length(axis);
        worldUp = (axisLen > 0.0001) ? (axis / axisLen) : float3(0.0, 1.0, 0.0);
        float3 toCamVec = u_CameraPosition.xyz - centerWS;
        float3 perpCam = toCamVec - worldUp * dot(toCamVec, worldUp);
        float dPerp = length(perpCam);
        worldRight = (dPerp > 0.0001) ? normalize(cross(worldUp, perpCam / dPerp)) : camRight;
    }

    float3 worldPos = centerWS + worldRight * rotPos.x + worldUp * rotPos.y;
    output.WorldPos = worldPos;

    float4 viewPos = mul(u_View, float4(worldPos, 1.0));
    output.ViewPos = viewPos.xyz;

    float3 forward = normalize(cross(worldRight, worldUp));
    output.Tangent = worldRight;
    output.Bitangent = worldUp;
    output.Normal = forward;

    output.Position = mul(u_Projection, viewPos);
    return output;
}

PSInput VSMainRibbon(uint vertexID : SV_VertexID) {
    PSInput output;

    uint nodeIdx = u_VFXBaseParticleOffset + (vertexID >> 1u);
    uint sideBit = vertexID & 1u;
    VFXRibbonNode node = g_VFXRibbonNodes[nodeIdx];
    VFXEmitterHeader hdr = g_VFXEmitterHeaders[u_VFXEmitterHeaderIdx];

    float3 posWS = node.Position;
    float3 tanWS = node.Tangent;
    float halfW = node.HalfWidth;
    if (hdr.ModeFlags.y == 1u) {
        posWS = mul(hdr.LocalToWorld, float4(node.Position, 1.0)).xyz;
        tanWS = mul((float3x3)hdr.LocalToWorld, node.Tangent);
        float sx = length(float3(hdr.LocalToWorld[0][0], hdr.LocalToWorld[1][0], hdr.LocalToWorld[2][0]));
        float sy = length(float3(hdr.LocalToWorld[0][1], hdr.LocalToWorld[1][1], hdr.LocalToWorld[2][1]));
        float sz = length(float3(hdr.LocalToWorld[0][2], hdr.LocalToWorld[1][2], hdr.LocalToWorld[2][2]));
        halfW *= max(sx, max(sy, sz));
    }
    float tanLenSq = dot(tanWS, tanWS);
    tanWS = (tanLenSq > 1e-8) ? (tanWS * rsqrt(tanLenSq)) : float3(0.0, 1.0, 0.0);

    float3 viewVec = u_CameraPosition.xyz - posWS;
    float viewLenSq = dot(viewVec, viewVec);
    float3 viewDir = (viewLenSq > 1e-8) ? (viewVec * rsqrt(viewLenSq)) : float3(0.0, 0.0, 1.0);
    float3 camRight = normalize(float3(u_View[0][0], u_View[0][1], u_View[0][2]));

    float3 sideRaw = ((node.SegmentFlags & 4u) != 0u)
        ? cross(normalize(length(u_VFXCustomAxisAndSoft.xyz) > 1e-4 ? u_VFXCustomAxisAndSoft.xyz : float3(0.0, 1.0, 0.0)), tanWS)
        : cross(viewDir, tanWS);
    float sideLenSq = dot(sideRaw, sideRaw);
    float3 sideDir = (sideLenSq > 1e-8) ? (sideRaw * rsqrt(sideLenSq)) : camRight;

    float sideSign = (sideBit == 0u) ? -1.0 : 1.0;
    float3 worldPos = posWS + sideDir * (sideSign * halfW);
    float3 normalWS = normalize(cross(sideDir, tanWS));
    if (dot(normalWS, viewDir) < 0.0) {
        normalWS = -normalWS;
    }

    float2 ribbonUV = float2(float(sideBit), node.VCoord);
    output.Position = mul(u_ViewProjection, float4(worldPos, 1.0));
    output.WorldPos = worldPos;
    output.ViewPos = mul(u_View, float4(worldPos, 1.0)).xyz;
    output.TexCoord = ribbonUV;
    output.TexCoordNext = ribbonUV;
    output.SubFrameBlend = 0.0;
    output.QuadCoord = float2(0.5, 0.5);
    float2 ageFade = VFXUnpackHalf2(node.AgeAndFade_Half2);
    float4 col = VFXUnpackRibbonColor(node);
    col.a *= saturate(ageFade.y);
    output.Color = col;
    output.Tangent = sideDir;
    output.Bitangent = tanWS;
    output.Normal = normalWS;
    return output;
}

struct VFXMeshVSInput {
    float3 Position : POSITION;
    float3 Normal   : NORMAL;
    float4 Tangent  : TANGENT;
    float2 TexCoord : TEXCOORD0;
    float4 Color    : COLOR0;
};

PSInput VSMainMesh(VFXMeshVSInput input, uint instanceID : SV_InstanceID) {
    PSInput output;

    uint pIdx = g_VFXDrawIndices[u_VFXBaseIndexOffset + instanceID];
    VFXRenderParticle p = g_VFXParticles[u_VFXBaseParticleOffset + pIdx];
    VFXEmitterHeader hdr = g_VFXEmitterHeaders[u_VFXEmitterHeaderIdx];

    float3 worldPos;
    float3 worldNormal;
    float4 worldTangent;
    float3 velWS;
    VFXTransformMeshParticle(p, hdr, input.Position, input.Normal, input.Tangent,
                             worldPos, worldNormal, worldTangent, velWS);

    float4 color = VFXUnpackColor(p) * input.Color;
    float2 ageBlend = VFXUnpackHalf2(p.AgeAndSubBlend_Half2);
    float2 uv0, uv1;
    if (hdr.AtlasAndSoftParams.x > 1.5 || hdr.AtlasAndSoftParams.y > 1.5) {
        VFXComputeFlipbookUVs(p.FlipbookFrames16, hdr.AtlasAndSoftParams.xy, input.TexCoord, u_VFXAtlasAndRibbonParams.xy, uv0, uv1);
    } else {
        uv0 = input.TexCoord;
        uv1 = input.TexCoord;
    }

    output.Position = mul(u_ViewProjection, float4(worldPos, 1.0));
    output.WorldPos = worldPos;
    output.ViewPos = mul(u_View, float4(worldPos, 1.0)).xyz;
    output.TexCoord = uv0;
    output.TexCoordNext = uv1;
    output.SubFrameBlend = ageBlend.y;
    output.QuadCoord = float2(0.5, 0.5);
    output.Color = color;
    output.Normal = worldNormal;
    output.Tangent = worldTangent.xyz;
    output.Bitangent = normalize(cross(worldNormal, worldTangent.xyz) * (worldTangent.w < 0.0 ? -1.0 : 1.0));
    return output;
}

float4 SampleParticleFlipbook(PSInput input, VFXEmitterHeader hdr) {
    if ((u_VFXRenderFlags & 1u) == 0u) {
        float2 centerCoord = (input.QuadCoord - float2(0.5, 0.5)) * 2.0;
        float distSq = dot(centerCoord, centerCoord);
        if (distSq > 1.0) {
            discard;
        }
        float alphaMask = smoothstep(1.0, 0.15, distSq);
        return float4(1.0, 1.0, 1.0, alphaMask);
    }

    float2 uv0 = input.TexCoord * u_VFXUVTransform.xy + u_VFXUVTransform.zw;
    float2 uv1 = input.TexCoordNext * u_VFXUVTransform.xy + u_VFXUVTransform.zw;

    if ((u_VFXRenderFlags & 2u) != 0u && input.SubFrameBlend > 0.0) {
        if ((u_VFXRenderFlags & 32768u) != 0u && u_VFXFlowMapParams.x > 0.0) {
            float blend = saturate(input.SubFrameBlend);
            float strength = u_VFXFlowMapParams.x;
            float2 cellSize = max(u_VFXFlowMapParams.yz, float2(1e-4, 1e-4));
            float2 pad = (cellSize.x < 0.99 || cellSize.y < 0.99)
                ? min(0.5 * max(u_VFXAtlasAndRibbonParams.xy, float2(0.0, 0.0)), cellSize * 0.45)
                : float2(0.0, 0.0);
            uint2 cellIdx0 = uint2(floor(clamp(uv0, 0.0, 0.99999) / cellSize));
            uint2 cellIdx1 = uint2(floor(clamp(uv1, 0.0, 0.99999) / cellSize));
            float2 cellMin0 = float2(cellIdx0) * cellSize + pad;
            float2 cellMax0 = (float2(cellIdx0) + 1.0) * cellSize - pad;
            float2 cellMin1 = float2(cellIdx1) * cellSize + pad;
            float2 cellMax1 = (float2(cellIdx1) + 1.0) * cellSize - pad;

            float2 flowA = u_ParticleFlowMap.Sample(u_LinearClampSampler, clamp(uv0, cellMin0, cellMax0)).rg * 2.0 - 1.0;
            float2 flowB = u_ParticleFlowMap.Sample(u_LinearClampSampler, clamp(uv1, cellMin1, cellMax1)).rg * 2.0 - 1.0;
            float2 advUV0 = clamp(uv0 - flowA * (blend * strength) * cellSize, cellMin0, cellMax0);
            float2 advUV1 = clamp(uv1 + flowB * ((1.0 - blend) * strength) * cellSize, cellMin1, cellMax1);
            float4 colA = u_ParticleTexture.Sample(u_LinearClampSampler, advUV0);
            float4 colB = u_ParticleTexture.Sample(u_LinearClampSampler, advUV1);
            return lerp(colA, colB, blend);
        }
        float4 colA = u_ParticleTexture.Sample(u_LinearClampSampler, uv0);
        float4 colB = u_ParticleTexture.Sample(u_LinearClampSampler, uv1);
        return lerp(colA, colB, input.SubFrameBlend);
    }
    return u_ParticleTexture.Sample(u_LinearClampSampler, uv0);
}

float ApplyParticleDistanceFade(PSInput input, VFXEmitterHeader hdr, float alpha) {
    float camDist = -input.ViewPos.z;
    if ((u_VFXRenderFlags & 16u) != 0u) {
        alpha *= smoothstep(hdr.FadeParams.x, hdr.FadeParams.y, camDist);
    }
    if ((u_VFXRenderFlags & 32u) != 0u) {
        alpha *= (1.0 - smoothstep(hdr.FadeParams.z, hdr.FadeParams.w, camDist));
    }
    if ((u_VFXRenderFlags & 64u) != 0u) {
        float2 screenUV = input.Position.xy * u_VFXCameraNearFarScreen.zw;
        float sceneDepthRaw = u_OpaqueSceneDepth.SampleLevel(u_LinearClampSampler, screenUV, 0).r;
        float nearClip = u_VFXCameraNearFarScreen.x;
        float farClip = u_VFXCameraNearFarScreen.y;
        float sceneLinearZ = KiteLinearizeSceneDepthFromNearFar(sceneDepthRaw, nearClip, farClip, KITE_REVERSED_Z != 0);
        float depthDiff = sceneLinearZ - camDist;
        float fadeDist = max(0.001, u_VFXCustomAxisAndSoft.w);
        alpha *= saturate(depthDiff / fadeDist);
    }
    return alpha;
}

float3 ResolveParticleSurfaceNormal(PSInput input) {
    float nLenSq = dot(input.Normal, input.Normal);
    float3 baseN = (nLenSq > 1e-12) ? (input.Normal * rsqrt(nLenSq)) : float3(0.0, 0.0, 1.0);
    if ((u_VFXRenderFlags & 16384u) != 0u) {
        float2 d = (input.QuadCoord - float2(0.5, 0.5)) * 2.0;
        float r2 = dot(d, d);
        float3 sphereLocal = float3(d.x, d.y, sqrt(max(0.0, 1.0 - r2)));
        float3 n = input.Tangent * sphereLocal.x + input.Bitangent * sphereLocal.y + baseN * sphereLocal.z;
        float sLenSq = dot(n, n);
        return (sLenSq > 1e-12) ? (n * rsqrt(sLenSq)) : baseN;
    }
    return baseN;
}

float3 DecodeParticleNormal(float2 rg, float strength) {
    float2 xy = rg * 2.0 - 1.0;
    float z = sqrt(saturate(1.0 - dot(xy, xy)));
    return normalize(float3(xy * max(0.0, strength), max(z, 1e-4)));
}

void AccumulateVFXStandardPBRClusteredLight(
    ClusteredLightRecord rec,
    float3 worldPos,
    float3 N,
    float3 viewDir,
    float3 baseColor,
    float3 F0,
    float3 kD,
    float roughness,
    inout float3 total) {
    uint lType = rec.Meta.x;
    if (lType == KITE_CLUSTER_LIGHT_TYPE_POINT) {
        float3 lvec = rec.PositionAndRange.xyz - worldPos;
        float dist = length(lvec);
        float radius = rec.PositionAndRange.w;
        if (dist < radius && dist > 1e-4) {
            float3 L = lvec / dist;
            float atten = saturate(1.0 - dist / radius);
            atten *= atten;
            float NdotL = max(dot(N, L), 0.0);
            float3 H = normalize(viewDir + L);
            float spec = pow(max(dot(N, H), 0.0), lerp(128.0, 4.0, roughness)) * (1.0 - roughness * 0.7);
            total += (kD * baseColor / 3.14159265 + F0 * spec) *
                     (rec.ColorAndParam0.rgb * (rec.DirectionAndIntensity.w * 0.05 * atten * NdotL));
        }
    } else if (lType == KITE_CLUSTER_LIGHT_TYPE_SPOT) {
        float3 lvec = rec.PositionAndRange.xyz - worldPos;
        float dist = length(lvec);
        float range = rec.PositionAndRange.w;
        if (dist < range && dist > 1e-4) {
            float3 L = lvec / dist;
            float spotCos = dot(-L, normalize(rec.DirectionAndIntensity.xyz));
            float spotFade = smoothstep(rec.AuxAndParam1.w, rec.ColorAndParam0.w, spotCos);
            float atten = saturate(1.0 - dist / range);
            atten = atten * atten * spotFade;
            float NdotL = max(dot(N, L), 0.0);
            total += (kD * baseColor / 3.14159265) *
                     (rec.ColorAndParam0.rgb * (rec.DirectionAndIntensity.w * 0.05 * atten * NdotL));
        }
    }
}

void AccumulateVFXVolumetricWrapClusteredLight(
    ClusteredLightRecord rec,
    float3 worldPos,
    float3 N,
    float wrap,
    inout float3 totalLight) {
    uint lType = rec.Meta.x;
    if (lType == KITE_CLUSTER_LIGHT_TYPE_POINT) {
        float3 lightVec = rec.PositionAndRange.xyz - worldPos;
        float dist = length(lightVec);
        float radius = rec.PositionAndRange.w;
        if (dist < radius) {
            float3 L = lightVec / max(0.0001, dist);
            float atten = saturate(1.0 - (dist / radius));
            atten *= atten;
            float pDiff = saturate((dot(N, L) + wrap) / (1.0 + wrap));
            totalLight += rec.ColorAndParam0.rgb * (pDiff * atten * rec.DirectionAndIntensity.w);
        }
    } else if (lType == KITE_CLUSTER_LIGHT_TYPE_SPOT) {
        float3 lightVec = rec.PositionAndRange.xyz - worldPos;
        float dist = length(lightVec);
        float range = rec.PositionAndRange.w;
        if (dist < range) {
            float3 L = lightVec / max(0.0001, dist);
            float spotCos = dot(-L, normalize(rec.DirectionAndIntensity.xyz));
            float spotFade = smoothstep(rec.AuxAndParam1.w, rec.ColorAndParam0.w, spotCos);
            float atten = saturate(1.0 - (dist / range));
            atten = atten * atten * spotFade;
            float sDiff = saturate((dot(N, L) + wrap) / (1.0 + wrap));
            totalLight += rec.ColorAndParam0.rgb * (sDiff * atten * rec.DirectionAndIntensity.w);
        }
    }
}

float3 EvaluateParticleLighting(PSInput input, VFXEmitterHeader hdr, float3 baseColor) {
    uint shadingModel = (u_VFXRenderFlags >> 7u) & 3u;
    if ((u_VFXRenderFlags & 8u) == 0u || shadingModel == 0u) {
        return baseColor;
    }

    float3 N = ResolveParticleSurfaceNormal(input);
    if ((u_VFXRenderFlags & 4u) != 0u) {
        float str = max(0.0, hdr.LightingAndStretch.z);
        float3 normalTex = DecodeParticleNormal(
            u_ParticleNormalMap.Sample(u_LinearClampSampler, input.TexCoord * u_VFXUVTransform.xy + u_VFXUVTransform.zw).rg,
            str);
        float3 fwd = normalize(cross(input.Tangent, input.Bitangent));
        float3 mappedNormal = normalize(input.Tangent * normalTex.x + input.Bitangent * normalTex.y + fwd * normalTex.z);
        N = normalize(lerp(N, mappedNormal, saturate(str)));
    }

    float3 viewDir = normalize(u_CameraPosition.xyz - input.WorldPos);
    float3 sunDir = normalize(u_SunLight.DirectionAndIlluminance.xyz);
    float3 sunRadiance = u_SunLight.ColorAndAmbient.rgb * (u_SunLight.DirectionAndIlluminance.w * 0.000035);
    float3 ambientLight = u_SunLight.AmbientColor.rgb * u_SunLight.ColorAndAmbient.w;

    if (shadingModel == 2u) {
        // StandardPBR approximation using MultiLightBuffer
        float roughness = clamp(u_VFXMaterialPBR.x, 0.04, 1.0);
        float metallic = saturate(u_VFXMaterialPBR.y);
        float3 F0 = lerp(float3(0.04, 0.04, 0.04), baseColor, metallic);
        float3 kD = (1.0 - metallic);
        float3 total = ambientLight * baseColor * u_VFXMaterialPBR.z;

        // Sun light
        {
            float NdotL = max(dot(N, sunDir), 0.0);
            float3 H = normalize(viewDir + sunDir);
            float spec = pow(max(dot(N, H), 0.0), lerp(128.0, 4.0, roughness)) * (1.0 - roughness * 0.7);
            total += (kD * baseColor / 3.14159265 + F0 * spec) * sunRadiance * NdotL;
        }
        // Local lights: space3 Clustered Forward+ when enabled; b2 legacy loops otherwise
        if (KiteClusteredLightingEnabled()) {
            ClusterLightHeader clHdr = g_ClusterLightHeader[0];
            uint clusterIdx = KiteComputeClusterIndexFromFragment(input.Position.xy, input.WorldPos);
            uint4 clCell = g_ClusterGrid[clusterIdx];
            uint listCount = clCell.y;
            [loop]
            for (uint ci = 0u; ci < listCount; ++ci) {
                uint lightIdx = g_ClusterLightIndices[clCell.x + ci];
                AccumulateVFXStandardPBRClusteredLight(
                    g_ClusteredLights[lightIdx], input.WorldPos, N, viewDir, baseColor, F0, kD, roughness, total);
            }
            if (clCell.z != KITE_CLUSTER_NO_OVERFLOW &&
                (clHdr.LightAndMode.y & KITE_CLUSTER_MODE_OVERFLOW_FALLBACK) != 0u) {
                uint tailEnd = min(clHdr.LightAndMode.x, clHdr.CapacityParams.z);
                [loop]
                for (uint fi = clCell.z; fi < tailEnd; ++fi) {
                    AccumulateVFXStandardPBRClusteredLight(
                        g_ClusteredLights[fi], input.WorldPos, N, viewDir, baseColor, F0, kD, roughness, total);
                }
            }
        } else {
            // Point lights (up to 16)
            uint pCount = min(u_LightCounts.x, 16u);
            for (uint i = 0u; i < pCount; ++i) {
                if (u_PointLights[i].Params.z > 0.5) continue;
                float3 lvec = u_PointLights[i].PositionAndRadius.xyz - input.WorldPos;
                float dist = length(lvec);
                float radius = u_PointLights[i].PositionAndRadius.w;
                if (dist < radius && dist > 1e-4) {
                    float3 L = lvec / dist;
                    float atten = saturate(1.0 - dist / radius);
                    atten *= atten;
                    float NdotL = max(dot(N, L), 0.0);
                    float3 H = normalize(viewDir + L);
                    float spec = pow(max(dot(N, H), 0.0), lerp(128.0, 4.0, roughness)) * (1.0 - roughness * 0.7);
                    total += (kD * baseColor / 3.14159265 + F0 * spec) *
                             (u_PointLights[i].ColorAndIntensity.rgb * (u_PointLights[i].ColorAndIntensity.w * 0.05 * atten * NdotL));
                }
            }
            // Spot lights (up to 16)
            uint sCount = min(u_LightCounts.y, 16u);
            for (uint j = 0u; j < sCount; ++j) {
                float3 lvec = u_SpotLights[j].PositionAndRange.xyz - input.WorldPos;
                float dist = length(lvec);
                float range = u_SpotLights[j].PositionAndRange.w;
                if (dist < range && dist > 1e-4) {
                    float3 L = lvec / dist;
                    float spotCos = dot(-L, normalize(u_SpotLights[j].DirectionAndIntensity.xyz));
                    float spotFade = smoothstep(u_SpotLights[j].AngleParams.x, u_SpotLights[j].ColorAndInnerAngle.w, spotCos);
                    float atten = saturate(1.0 - dist / range);
                    atten = atten * atten * spotFade;
                    float NdotL = max(dot(N, L), 0.0);
                    total += (kD * baseColor / 3.14159265) *
                             (u_SpotLights[j].ColorAndInnerAngle.rgb * (u_SpotLights[j].DirectionAndIntensity.w * 0.05 * atten * NdotL));
                }
            }
        }
        if (u_LightCounts.w > 0u) {
            float envStr = max(0.0, u_LightReserved[0].y);
            float3 irr = u_IrradianceMap.Sample(u_LinearClampSampler, N).rgb;
            total += irr * baseColor * (kD * envStr * u_VFXMaterialPBR.z);
        }
        return total;
    }

    // VolumetricWrap
    float wrap = max(0.0, hdr.LightingAndStretch.x);
    float wrappedDiff = saturate((dot(N, sunDir) + wrap) / (1.0 + wrap));
    float VdotL = max(0.0, dot(-viewDir, sunDir));
    float forwardScatter = pow(VdotL, 4.0) * hdr.LightingAndStretch.y;

    float3 totalLight = ambientLight + sunRadiance * (wrappedDiff + forwardScatter);

    if (KiteClusteredLightingEnabled()) {
        ClusterLightHeader clHdr = g_ClusterLightHeader[0];
        uint clusterIdx = KiteComputeClusterIndexFromFragment(input.Position.xy, input.WorldPos);
        uint4 clCell = g_ClusterGrid[clusterIdx];
        uint listCount = clCell.y;
        [loop]
        for (uint ci = 0u; ci < listCount; ++ci) {
            uint lightIdx = g_ClusterLightIndices[clCell.x + ci];
            AccumulateVFXVolumetricWrapClusteredLight(
                g_ClusteredLights[lightIdx], input.WorldPos, N, wrap, totalLight);
        }
        if (clCell.z != KITE_CLUSTER_NO_OVERFLOW &&
            (clHdr.LightAndMode.y & KITE_CLUSTER_MODE_OVERFLOW_FALLBACK) != 0u) {
            uint tailEnd = min(clHdr.LightAndMode.x, clHdr.CapacityParams.z);
            [loop]
            for (uint fi = clCell.z; fi < tailEnd; ++fi) {
                AccumulateVFXVolumetricWrapClusteredLight(
                    g_ClusteredLights[fi], input.WorldPos, N, wrap, totalLight);
            }
        }
    } else {
        uint pointLightCount = min(u_LightCounts.x, 16u);
        for (uint i = 0u; i < pointLightCount; ++i) {
            if (u_PointLights[i].Params.z > 0.5) continue;
            float3 lightVec = u_PointLights[i].PositionAndRadius.xyz - input.WorldPos;
            float dist = length(lightVec);
            float radius = u_PointLights[i].PositionAndRadius.w;
            if (dist < radius) {
                float3 L = lightVec / max(0.0001, dist);
                float atten = saturate(1.0 - (dist / radius));
                atten *= atten;
                float pDiff = saturate((dot(N, L) + wrap) / (1.0 + wrap));
                totalLight += u_PointLights[i].ColorAndIntensity.rgb * (pDiff * atten * u_PointLights[i].ColorAndIntensity.w);
            }
        }

        uint spotLightCount = min(u_LightCounts.y, 16u);
        for (uint j = 0u; j < spotLightCount; ++j) {
            float3 lightVec = u_SpotLights[j].PositionAndRange.xyz - input.WorldPos;
            float dist = length(lightVec);
            float range = u_SpotLights[j].PositionAndRange.w;
            if (dist < range) {
                float3 L = lightVec / max(0.0001, dist);
                float spotCos = dot(-L, normalize(u_SpotLights[j].DirectionAndIntensity.xyz));
                float spotFade = smoothstep(u_SpotLights[j].AngleParams.x, u_SpotLights[j].ColorAndInnerAngle.w, spotCos);
                float atten = saturate(1.0 - (dist / range));
                atten = atten * atten * spotFade;
                float sDiff = saturate((dot(N, L) + wrap) / (1.0 + wrap));
                totalLight += u_SpotLights[j].ColorAndInnerAngle.rgb * (sDiff * atten * u_SpotLights[j].DirectionAndIntensity.w);
            }
        }
    }

    return baseColor * totalLight;
}

float4 PSMain(PSInput input) : SV_Target0 {
    VFXEmitterHeader hdr = g_VFXEmitterHeaders[u_VFXEmitterHeaderIdx];
    float4 texColor = SampleParticleFlipbook(input, hdr);

    float4 finalColor = input.Color * texColor * u_VFXMaterialTint;
    uint blendMode = (u_VFXRenderFlags >> 9u) & 7u; // 0=Add, 1=Alpha, 2=Mul, 3=Cutout, 4=PremulAlpha

    if (blendMode == 3u) {
        if (finalColor.a < u_VFXMaterialPBR.w) {
            discard;
        }
    } else if (blendMode == 4u) {
        float lumMax = max(finalColor.r, max(finalColor.g, finalColor.b));
        if (finalColor.a <= 0.001 && lumMax <= 0.001) {
            discard;
        }
    } else if (finalColor.a <= 0.001) {
        discard;
    }

    finalColor.rgb = EvaluateParticleLighting(input, hdr, finalColor.rgb);
    finalColor.rgb += u_VFXMaterialEmission.rgb * u_VFXMaterialEmission.w;

    float camDist = -input.ViewPos.z;
    float fade = ApplyParticleDistanceFade(input, hdr, 1.0);
    if (blendMode == 4u) {
        finalColor.rgb *= fade;
        finalColor.a *= fade;
    } else {
        finalColor.a *= fade;
    }

    if (u_FogParams.x > 0.0) {
        float2 fogUV = input.Position.xy * u_FogScreenSize.zw;
        float4 fogSample = EvaluateFroxelFogSample(
            u_FroxelIntegrated,
            u_FroxelMedia,
            u_LinearClampSampler,
            fogUV,
            camDist,
            u_FogInvView,
            u_FogInvProjection,
            u_FogParams,
            u_FogGridParams,
            u_FogDepthParams);
        if (blendMode == 0u) {
            // Additive: attenuate emission by foreground fog transmittance only
            finalColor.rgb = min(finalColor.rgb * fogSample.a, 65504.0);
        } else if (blendMode == 2u) {
            // Multiply: attenuate toward identity (1,1,1)
            finalColor.rgb = lerp(float3(1.0, 1.0, 1.0), finalColor.rgb, fogSample.a);
        } else if (blendMode == 4u) {
            // PremultipliedAlpha: attenuate premultiplied radiance and add alpha-weighted fog scatter
            finalColor.rgb = min(finalColor.rgb * fogSample.a + fogSample.rgb * finalColor.a, 65504.0);
        } else {
            // AlphaBlend or Cutout
            finalColor.rgb = min(finalColor.rgb * fogSample.a + fogSample.rgb, 65504.0);
        }
    }

    return finalColor;
}

float4 PSReactive(PSInput input) : SV_Target0 {
    VFXEmitterHeader hdr = g_VFXEmitterHeaders[u_VFXEmitterHeaderIdx];
    float4 texColor = SampleParticleFlipbook(input, hdr);
    float4 finalColor = input.Color * texColor * u_VFXMaterialTint;
    uint blendMode = (u_VFXRenderFlags >> 9u) & 7u;
    if (blendMode == 3u) {
        if (finalColor.a < u_VFXMaterialPBR.w) {
            discard;
        }
    } else if (blendMode == 4u) {
        float lumMax = max(finalColor.r, max(finalColor.g, finalColor.b));
        if (finalColor.a <= 0.001 && lumMax <= 0.001) {
            discard;
        }
    } else if (finalColor.a <= 0.001) {
        discard;
    }
    float baseAlpha = (blendMode == 4u)
        ? max(finalColor.a, max(finalColor.r, max(finalColor.g, finalColor.b)))
        : finalColor.a;
    float alpha = ApplyParticleDistanceFade(input, hdr, baseAlpha);
    float reactiveScale = (blendMode == 0u) ? 0.95 : 0.85;
    return float4(saturate(max(alpha, 0.35) * reactiveScale), 0.0, 0.0, 1.0);
}

float4 PSNormal(PSInput input) : SV_Target0 {
    VFXEmitterHeader hdr = g_VFXEmitterHeaders[u_VFXEmitterHeaderIdx];
    uint blendMode = (u_VFXRenderFlags >> 9u) & 7u;
    if (blendMode == 3u && u_VFXMaterialPBR.w > 0.0) {
        float4 texColor = SampleParticleFlipbook(input, hdr);
        float alpha = (input.Color * texColor * u_VFXMaterialTint).a;
        if (alpha < u_VFXMaterialPBR.w) {
            discard;
        }
    }
    float3 N = ResolveParticleSurfaceNormal(input);
    if ((u_VFXRenderFlags & 4u) != 0u) {
        float str = max(0.0, hdr.LightingAndStretch.z);
        float3 normalTex = DecodeParticleNormal(
            u_ParticleNormalMap.Sample(u_LinearClampSampler, input.TexCoord * u_VFXUVTransform.xy + u_VFXUVTransform.zw).rg,
            str);
        float3 fwd = normalize(cross(input.Tangent, input.Bitangent));
        float3 mappedNormal = normalize(input.Tangent * normalTex.x + input.Bitangent * normalTex.y + fwd * normalTex.z);
        N = normalize(lerp(N, mappedNormal, saturate(str)));
    }
    return float4(N, 1.0);
}

struct Stage1VFXReceiverOutput {
    float4 GeometricNormal : SV_Target0;
    uint   LayerMask       : SV_Target1;
};

Stage1VFXReceiverOutput PSReceiverPrep(PSInput input) {
    VFXEmitterHeader hdr = g_VFXEmitterHeaders[u_VFXEmitterHeaderIdx];
    uint blendMode = (u_VFXRenderFlags >> 9u) & 7u;
    if (blendMode == 3u && u_VFXMaterialPBR.w > 0.0) {
        float4 texColor = SampleParticleFlipbook(input, hdr);
        float alpha = (input.Color * texColor * u_VFXMaterialTint).a;
        if (alpha < u_VFXMaterialPBR.w) {
            discard;
        }
    }
    float3 N = dot(input.Normal, input.Normal) > 1e-12
        ? ResolveParticleSurfaceNormal(input)
        : float3(0.0, 1.0, 0.0);
    Stage1VFXReceiverOutput outPrep;
    outPrep.GeometricNormal = float4(N, 1.0);
    // Transient VFX mesh particles opt out of static decal projection while contributing Stage 1 depth/normal.
    outPrep.LayerMask = 0u;
    return outPrep;
}
