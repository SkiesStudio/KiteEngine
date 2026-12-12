#define KITE_FORWARD_LOCAL_SHADOWS 1
#define KITE_FORWARD_ENVIRONMENT_IBL 1
#define KITE_LOCAL_SHADOW_DEPTH_REGISTER t9, space2
#define KITE_FROXEL_CONSTANTS_REGISTER b7
#define KITE_REFLECTION_PROBE_CBUFFER_REGISTER b6
#define KITE_DDGI_CBUFFER_REGISTER b8

#include "VisBufferBinningCommon.hlsli"
#include "VisGBufferCommon.hlsli"
#include "GPUInstanceCommon.hlsli"
#include "Occlusion.hlsli"
#include "FroxelFogCommon.hlsli"
#include "ClusteredLightingCommon.hlsli"

// =============================================================================
// space0: Root CBVs (16 DWORDs total) + Static Root Samplers (0 DWORDs)
// =============================================================================
cbuffer VisResolveConstantsBuffer : register(b0, space0) {
    float4x4 u_ResolveViewProjection;
    float4x4 u_ResolvePrevViewProjection;
    float4x4 u_ResolveProjection;
    float4   u_ResolveCameraPosAndHDR;
    float4   u_ResolveViewportParams; // x=width, y=height, z=1/width, w=1/height
    uint4    u_ResolveConfigParams;   // x=drawRecordCount, y=flags, z=frameSeed, w=routeTag
    float4x4 u_ResolveInvViewProjection;
    float4   u_ResolveTimeParams;     // x=time, y=prevTime, z=deltaTime, w=0
    float4x4 u_ResolveUnjitteredViewProjection;
    float4x4 u_ResolvePrevUnjitteredViewProjection;
};

cbuffer SceneConstants : register(b1, space0) {
    float4x4 u_ViewProjection;
    float4x4 u_View;
    float4x4 u_Projection;
    float4   u_CameraPosition;
    float4   u_AmbientLight;
    float4   u_SunDirection;
    float4   u_SunColor;
    float4   u_ViewOriginTile;
    float4   u_ViewOriginFrac;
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
    uint4               u_LightCounts;
    float4              u_CameraPosExposure;
    float4              u_LightReserved[2];
    PointLightData      u_PointLights[16];
    SpotLightData       u_SpotLights[16];
    RectLightData       u_RectLights[2];
    uint4               u_SunLightChannelAndCookie;
    uint4               u_RectLightChannelAndCookie[2];
    uint4               u_ExtendedLightPadding[13];
};

cbuffer CascadeReceiver : register(b4, space0) {
    float4x4 u_CascadeMatrices[4];
    float4   u_CascadeSplits;
    float4   u_CascadeAtlas;
    float4   u_CascadeBias;
};

#if defined(__spirv__)
[[vk::push_constant]]
VisDeferredLightPushConstants u_DefLightPush;
#else
cbuffer VisDeferredLightPushCB : register(b9, space0) {
    VisDeferredLightPushConstants u_DefLightPush;
};
#endif

SamplerState           u_Sampler            : register(s0, space0);
SamplerState           u_EnvironmentSampler : register(s1, space0);
SamplerComparisonState u_ShadowSampler      : register(s2, space0);
SamplerState           u_LinearClampSampler : register(s3, space0);

// =============================================================================
// space2: Linear HDR Output (u0, u11..u12), Transient GBuffer SRVs (t0..t3),
//         SceneDepth (t4), and Shared IBL/Shadow SRVs (t5..t9)
// =============================================================================
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_HDRColor               : register(u0, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_ReflectionEnvironment  : register(u11, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_ReflectionResponse     : register(u12, space2);

Texture2D<float4> g_GBuffer0      : register(t1, space2);
Texture2D<float4> g_GBuffer1      : register(t2, space2);
Texture2D<float4> g_GBuffer2      : register(t3, space2);
Texture2D<float4> g_GBuffer3      : register(t4, space2);
TextureCube       u_IrradianceMap : register(t5, space2);
TextureCube       u_PrefilterMap  : register(t6, space2);
Texture2D         u_BRDFLUT       : register(t7, space2);
Texture2D<float>  u_CascadeDepth  : register(t8, space2);
#include "LocalShadows.hlsli"
Texture2D<float>  g_SceneDepth    : register(t10, space2);

// =============================================================================
// space4 & space5: Secondary GI, Probes, LTC, DDGI & Volumetric Froxel Fog
// =============================================================================
TextureCube u_ReflectionProbeCube0 : register(t2, space4);
TextureCube u_ReflectionProbeCube1 : register(t3, space4);
TextureCube u_ReflectionProbeCube2 : register(t4, space4);
TextureCube u_ReflectionProbeCube3 : register(t5, space4);
Texture2D<float4> u_ReflectionProbeOct0 : register(t9, space4);
Texture2D<float4> u_ReflectionProbeOct1 : register(t10, space4);
Texture2D<float4> u_ReflectionProbeOct2 : register(t11, space4);
Texture2D<float4> u_ReflectionProbeOct3 : register(t12, space4);
#include "ReflectionProbeCommon.hlsli"

Texture2D<float4> u_DDGIIrradiance : register(t7, space4);
Texture2D<float4> u_DDGIDistance   : register(t8, space4);
#include "DDGICommon.hlsli"

Texture3D<float4> u_FroxelIntegrated       : register(t0, space5);
Texture3D<float4> u_FroxelMedia            : register(t1, space5);
Texture2D<float>  u_CloudShadowMap         : register(t2, space5);
Texture3D<float4> u_AerialPerspectiveLUT   : register(t3, space5);
Texture3D<float4> u_AerialTransmittanceLUT : register(t4, space5);

// =============================================================================
// space8 & space9: Visibility Buffer / Instances (LightChannelMask) & Bindless Tables
// =============================================================================
struct VisDrawRecord {
    uint InstanceIndex;
    uint ClusterIndex;
    uint BaseIndex;
    int  BaseVertex;
    uint MaterialIndex;
    uint MaterialFlags;
    uint PartitionID;
    uint GeometryGeneration;
};

Texture2D<uint>                   g_VisBuffer             : register(t0, space8);
StructuredBuffer<GPUInstanceData> g_Instances             : register(t4, space8);
StructuredBuffer<VisDrawRecord>   g_VisDrawRecords        : register(t5, space8);
StructuredBuffer<uint>            g_DeferredTileLists     : register(t6, space8);
StructuredBuffer<uint>            g_DeferredTileTelemetry : register(t7, space8);

#if !defined(KITE_VIS_SIMPLE_PBR_FAST_PATH) || (KITE_VIS_SIMPLE_PBR_FAST_PATH == 0)
#ifndef KITE_BINDLESS_CUBE_CAPACITY
#define KITE_BINDLESS_CUBE_CAPACITY 64
#endif
TextureCube  g_BindlessTexturesCube[KITE_BINDLESS_CUBE_CAPACITY] : register(t16, space9);
Texture2D    g_BindlessTextures2D[] : register(t2048, space9);
SamplerState g_BindlessSamplers[]   : register(s2600, space9);
#define KITE_LIGHT_PROFILES_BINDLESS 1
#endif

#include "PBRCommon.hlsli"
#define KITE_VSM_ENABLED 1
#define KITE_VSM_COMPUTE_CALLER 1
#include "VSMCommon.hlsli"
#define KITE_FOG_SAMPLER u_LinearClampSampler
#include "SurfaceLightingCommon.hlsli"

#define KITE_VIS_RESOLVE_FLAG_DEPTH_OWNER_CHECK        1u
#define KITE_VIS_RESOLVE_FLAG_WRITE_SCRATCH_ALPHA_MASK 8u
#define KITE_VIS_RESOLVE_FLAG_WRITE_REFLECTION_OUTPUTS 16u

void EvaluateDeferredPixel(uint2 pixelCoord, uint width, uint height) {
    if (pixelCoord.x >= width || pixelCoord.y >= height) {
        return;
    }

    int2 px = int2(pixelCoord);
    bool depthOwnerCheck = (u_ResolveConfigParams.y & KITE_VIS_RESOLVE_FLAG_DEPTH_OWNER_CHECK) != 0u;
    bool writeScratchMask = (u_ResolveConfigParams.y & KITE_VIS_RESOLVE_FLAG_WRITE_SCRATCH_ALPHA_MASK) != 0u;
    bool writeReflection = (u_ResolveConfigParams.y & KITE_VIS_RESOLVE_FLAG_WRITE_REFLECTION_OUTPUTS) != 0u;

    float4 gb2 = g_GBuffer2.Load(int3(px, 0));
    uint shadingModelID = 0u;
    uint gbFlags = 0u;
    KiteUnpackGBufferShadingMeta(gb2.w, shadingModelID, gbFlags);

    if (shadingModelID == KITE_VIS_SHADING_MODEL_EMPTY_OR_FORWARD) {
        if (writeScratchMask) {
            out_HDRColor[px] = float4(0.0, 0.0, 0.0, 0.0);
        } else if (!depthOwnerCheck) {
            out_HDRColor[px] = float4(0.0, 0.0, 0.0, 1.0);
        }
        if (writeReflection && !depthOwnerCheck) {
            out_ReflectionEnvironment[px] = float4(0.0, 0.0, 0.0, -1.0);
            out_ReflectionResponse[px] = float4(0.0, 0.0, 0.0, 1.0);
        }
        return;
    }

    float4 gb0 = g_GBuffer0.Load(int3(px, 0));
    float4 gb1 = g_GBuffer1.Load(int3(px, 0));
    float depthZO = g_SceneDepth.Load(int3(px, 0));

    float2 pixelCenter = float2(pixelCoord) + 0.5;
    float2 ndc = float2(
        (pixelCenter.x * u_ResolveViewportParams.z) * 2.0 - 1.0,
        1.0 - (pixelCenter.y * u_ResolveViewportParams.w) * 2.0);
    float4 worldH = mul(u_ResolveInvViewProjection, float4(ndc, depthZO, 1.0));
    float3 worldPos = worldH.xyz / ((abs(worldH.w) > 1e-7) ? worldH.w : 1.0);

    float3 N = KiteOctDecodeNormal(gb1.rg);
    float roughness = clamp(gb1.b, 0.04, 1.0);
    float metallic = saturate(gb1.a);
    float ao = saturate(gb0.a);
    float3 albedo = saturate(gb0.rgb);
    float3 emissive = gb2.rgb;

    float3 camPos = (length(u_CameraPosition.xyz) > 0.001) ? u_CameraPosition.xyz : u_ResolveCameraPosAndHDR.xyz;
    float3 V = normalize(camPos - worldPos);

    float3 tangent = float3(1.0, 0.0, 0.0);
    float3 bitangent = float3(0.0, 0.0, 1.0);
    MaterialSurface surface = (MaterialSurface)0;
    surface.SheenRoughness = -1.0;
    surface.BaseColor = albedo;
    surface.Metallic = metallic;
    surface.Roughness = roughness;
    surface.Normal = N;
    surface.Emission = emissive;
    surface.AO = ao;
    const float defaultMicroShadow = ((gbFlags & KITE_VIS_GBUFFER_FLAG_DISABLE_MICRO_SHADOW) != 0u) ? 0.0 : 0.75;
    surface.Specular = 0.5;
    surface.MicroShadowStrength = defaultMicroShadow;
    surface.FeatureFlags = KITE_SURFACE_FLAG_HAS_EXPLICIT_SPECULAR |
                           ((defaultMicroShadow > 1e-4) ? KITE_SURFACE_FLAG_HAS_MICRO_SHADOW : 0u);

    uint lightChannelMask = 0xFFFFFFFFu;
#if !defined(KITE_VIS_SIMPLE_PBR_FAST_PATH) || (KITE_VIS_SIMPLE_PBR_FAST_PATH == 0)
    if (shadingModelID == KITE_VIS_SHADING_MODEL_CLEARCOAT_ANISO) {
        float4 gb3 = g_GBuffer3.Load(int3(px, 0));
        bool negBitangent = (gbFlags & KITE_VIS_GBUFFER_FLAG_ANISO_SIGN_NEG) != 0u;
        KiteDecodeAnisoTangentFrame(N, gb3.w, negBitangent, tangent, bitangent);
        surface.Clearcoat = gb3.x;
        surface.ClearcoatRoughness = clamp(gb3.y, 0.04, 1.0);
        surface.Anisotropy = gb3.z;
    } else {
        KiteBuildCanonicalTangentFrame(N, tangent, bitangent);
        if (shadingModelID == KITE_VIS_SHADING_MODEL_SHEEN) {
            float4 gb3 = g_GBuffer3.Load(int3(px, 0));
            surface.SheenColor = gb3.rgb;
            surface.SheenRoughness = clamp(gb3.w, 0.04, 1.0);
        } else if (shadingModelID == KITE_VIS_SHADING_MODEL_TWO_SIDED_FOLIAGE) {
            float4 gb3 = g_GBuffer3.Load(int3(px, 0));
            surface.SubsurfaceColor = gb3.rgb;
            surface.Specular = saturate(gb3.a);
            surface.FeatureFlags |= KITE_SURFACE_FLAG_TWO_SIDED_FOLIAGE;
        } else if (shadingModelID == KITE_VIS_SHADING_MODEL_EXTENDED_PBR) {
            float4 gb3 = g_GBuffer3.Load(int3(px, 0));
            surface.Specular = saturate(gb3.x);
            surface.MicroShadowStrength = saturate(gb3.y);
            if (surface.MicroShadowStrength > 1e-4) {
                surface.FeatureFlags |= KITE_SURFACE_FLAG_HAS_MICRO_SHADOW;
            } else {
                surface.FeatureFlags &= ~KITE_SURFACE_FLAG_HAS_MICRO_SHADOW;
            }
        }
    }

    uint packedVisID = g_VisBuffer.Load(int3(px, 0));
    uint visDrawPlus1 = packedVisID >> 7u;
    if (visDrawPlus1 > 0u && (visDrawPlus1 - 1u) < u_ResolveConfigParams.x) {
        VisDrawRecord rec = g_VisDrawRecords[visDrawPlus1 - 1u];
        GPUInstanceData inst = g_Instances[rec.InstanceIndex];
        if ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_LIGHT_CHANNEL_MASK) != 0u) {
            lightChannelMask = inst.IdentityAndGeneration.z;
        }
    }
#endif

    float viewDepth = -mul(u_View, float4(worldPos, 1.0)).z;
    KiteSurfaceLightingInput lightInput;
    lightInput.WorldPos = worldPos;
    lightInput.PositionCS = float4(pixelCenter, depthZO, 1.0);
    lightInput.Normal = N;
    lightInput.ViewDir = V;
    lightInput.Tangent = tangent;
    lightInput.Bitangent = bitangent;
    lightInput.SpecularToggle = 1.0;
    lightInput.EnvToggle = 1.0;
    lightInput.ShadowDepth = viewDepth;
    lightInput.FogViewDepth = viewDepth;
    lightInput.Alpha = 1.0;
    lightInput.SubsurfaceObjectKey = 0.0;
    lightInput.IsOpaqueSurface = true;
    lightInput.IsTransparent = false;
    lightInput.IsAdditive = false;
    lightInput.ApplyForwardFog = false;
    lightInput.HasRefractionBackdrop = false;
    lightInput.LegacyLuxThreshold = false;
    lightInput.LightChannelMask = lightChannelMask;

    ForwardSurfaceEval eval = KiteEvaluateSurfaceLighting(surface, lightInput);
    out_HDRColor[px] = writeScratchMask ? float4(eval.Color.rgb, 1.0) : eval.Color;
    if (writeReflection) {
        float packedReflRoughness = clamp(eval.Roughness, 0.04, 1.0);
        out_ReflectionEnvironment[px] = float4(
            clamp(eval.Environment, 0.0, 65000.0),
            eval.ReflectionEnabled > 0.001 ? packedReflRoughness : -packedReflRoughness);
        out_ReflectionResponse[px] = float4(clamp(eval.Response, 0.0, 65000.0), 1.0);
    }
}

[numthreads(KITE_VIS_BIN_TILE_SIZE, KITE_VIS_BIN_TILE_SIZE, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    EvaluateDeferredPixel(dtid.xy, uint(u_ResolveViewportParams.x), uint(u_ResolveViewportParams.y));
}

[numthreads(KITE_VIS_BIN_TILE_SIZE, KITE_VIS_BIN_TILE_SIZE, 1)]
void CSMainSimplePBR(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
    uint telemFlags = g_DeferredTileTelemetry[7];
    if ((telemFlags & KITE_VIS_DEFERRED_TELEM_FLAG_GLOBAL_FALLBACK) != 0u) {
        return;
    }
    uint packedTile = g_DeferredTileLists[u_DefLightPush.TileListOffset + gid.x];
    uint2 tileCoord = uint2(packedTile & 0xFFFFu, packedTile >> 16u);
    uint2 px = tileCoord * KITE_VIS_BIN_TILE_SIZE + gtid.xy;
    EvaluateDeferredPixel(px, uint(u_ResolveViewportParams.x), uint(u_ResolveViewportParams.y));
}

[numthreads(KITE_VIS_BIN_TILE_SIZE, KITE_VIS_BIN_TILE_SIZE, 1)]
void CSMainFullExtended(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
    uint telemFlags = g_DeferredTileTelemetry[7];
    uint2 tileCoord = ((telemFlags & KITE_VIS_DEFERRED_TELEM_FLAG_GLOBAL_FALLBACK) != 0u)
        ? gid.xy
        : uint2(g_DeferredTileLists[u_DefLightPush.TileListOffset + gid.x] & 0xFFFFu,
                g_DeferredTileLists[u_DefLightPush.TileListOffset + gid.x] >> 16u);
    uint2 px = tileCoord * KITE_VIS_BIN_TILE_SIZE + gtid.xy;
    EvaluateDeferredPixel(px, uint(u_ResolveViewportParams.x), uint(u_ResolveViewportParams.y));
}
