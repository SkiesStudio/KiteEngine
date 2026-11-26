// Canonical opaque material surface template. Graphs supply AxleEvaluateMaterial.
cbuffer EngineObject : register(b0, space0) {
    column_major float4x4 u_Model;
};
cbuffer EngineScene : register(b1, space0) {
    column_major float4x4 u_ViewProjection;
    float4 u_CameraPosition;
    float4 u_SunDirection;
    float4 u_SunColor;
    column_major float4x4 u_Projection;
    float u_SubsurfaceObjectKey;
};

#include "Occlusion.hlsli"
#define AXLE_FROXEL_CONSTANTS_REGISTER b7
#include "FroxelFogCommon.hlsli"
Texture3D<float4> u_FroxelIntegrated : register(t0, space5);
Texture3D<float4> u_FroxelMedia : register(t1, space5);

// Shared lighting contract with ForwardPBR.  Graph materials use the same
// uploaded light buffer and shadow receiver data as the built-in path; they do
// not silently fall back to a hard-coded single-light approximation.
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
// The graph parameter ABI owns b2/space0.  Keep the shared engine light
// contract in a reserved space so authored graph parameters cannot collide.
cbuffer MultiLightBuffer : register(b0, space3) {
    DirectionalSunLight u_SunLight;
    uint4 u_LightCounts;
    float4 u_CameraPosExposure;
    float4 u_LightReserved[2];
    PointLightData u_PointLights[16];
    SpotLightData u_SpotLights[16];
    RectLightData u_RectLights[2];
};
cbuffer CascadeReceiver : register(b4, space0) {
    float4x4 u_CascadeMatrices[4];
    float4 u_CascadeSplits;
    float4 u_CascadeAtlas;
    float4 u_CascadeBias;
};
TextureCube u_IrradianceMap : register(t0, space2);
TextureCube u_PrefilterMap : register(t1, space2);
Texture2D u_BRDFLUT : register(t2, space2);
Texture2D<float> u_CascadeDepth : register(t3, space2);
SamplerState u_EnvironmentSampler : register(s0, space2);
SamplerComparisonState u_ShadowSampler : register(s1, space2);
#define AXLE_LOCAL_SHADOW_DEPTH_REGISTER t4, space2
#include "LocalShadows.hlsli"

#define AXLE_REFLECTION_PROBE_CBUFFER_REGISTER b6
TextureCube u_ReflectionProbeCube0 : register(t2, space4);
TextureCube u_ReflectionProbeCube1 : register(t3, space4);
TextureCube u_ReflectionProbeCube2 : register(t4, space4);
TextureCube u_ReflectionProbeCube3 : register(t5, space4);
#include "ReflectionProbeCommon.hlsli"

#define AXLE_DDGI_CBUFFER_REGISTER b8
Texture2D<float4> u_DDGIIrradiance : register(t7, space4);
Texture2D<float4> u_DDGIDistance : register(t8, space4);
#include "DDGICommon.hlsli"

Texture2D u_OpaqueSceneColor : register(t5, space2);
Texture2D<float> u_OpaqueSceneDepth : register(t6, space2);
SamplerState u_ScreenSampler : register(s2, space2);
cbuffer EngineRefraction : register(b9, space0) {
    float4 u_GraphRefractionFrame;
};

#define AXLE_HAS_REFRACTION_RESOURCES 1
#define AXLE_FOG_SAMPLER u_EnvironmentSampler
#include "SurfaceLightingCommon.hlsli"

// Per-invocation surface context populated before AxleEvaluateMaterial(float2)
// so context-aware nodes such as Fresnel keep the 1-arg surface ABI compatible.
static float3 g_AxleGraphWorldNormal = float3(0.0, 1.0, 0.0);
static float4 g_AxleGraphWorldTangent = float4(1.0, 0.0, 0.0, 1.0);
static float3 g_AxleGraphViewDir = float3(0.0, 0.0, 1.0);

// @AXLE_GRAPH_DECLARATIONS@

// @AXLE_GRAPH_FUNCTION@

struct VSInput {
    float3 Position : POSITION;
    float3 Normal : NORMAL;
    float4 Tangent : TANGENT;
    float2 TexCoord : TEXCOORD0;
};
struct PSInput {
    float4 Position : SV_Position;
    float3 WorldPos : POSITION0;
    float3 Normal : NORMAL0;
    float4 Tangent : TANGENT0;
    float2 TexCoord : TEXCOORD0;
};

float3 AxleEvaluateWorldNormal(PSInput input, MaterialSurface surface) {
    return AxleEvaluateWorldNormalFromTBN(input.Normal, input.Tangent, surface.Normal);
}

PSInput VSMain(VSInput input) {
    PSInput output;
    float4 world = mul(u_Model, float4(input.Position, 1.0));
    output.Position = mul(u_ViewProjection, world);
    output.WorldPos = world.xyz;
    float3 a = mul((float3x3)u_Model, float3(1,0,0));
    float3 b = mul((float3x3)u_Model, float3(0,1,0));
    float3 c = mul((float3x3)u_Model, float3(0,0,1));
    float sign = dot(a, cross(b,c)) < 0 ? -1.0 : 1.0;
    float3 normal = (cross(b,c)*input.Normal.x + cross(c,a)*input.Normal.y + cross(a,b)*input.Normal.z)*sign;
    output.Normal = AxleSafeNormal(normal, float3(0,1,0));
    output.Tangent = float4(mul((float3x3)u_Model, input.Tangent.xyz), input.Tangent.w*sign);
    output.TexCoord = input.TexCoord;
    return output;
}

#ifdef AXLE_SKINNED_VERTEX
#define AXLE_SKIN_CONSTANTS_REGISTER b10
#include "SkinningCommon.hlsli"

struct SkinnedVSInput {
    float3 Position     : POSITION;
    float3 Normal       : NORMAL;
    float4 Tangent      : TANGENT;
    float2 TexCoord     : TEXCOORD0;
    float4 Color        : COLOR0;
    uint4  JointIndices : BLENDINDICES0;
    float4 JointWeights : BLENDWEIGHT0;
};

PSInput VSMainSkinned(SkinnedVSInput input) {
    PSInput output;
    float3 skinnedPos;
    float3 skinnedNormal;
    float4 skinnedTangent;
    AxleSkinVertex(u_SkinCurrPaletteOffset,
                   input.Position, input.Normal, input.Tangent,
                   input.JointIndices, input.JointWeights,
                   skinnedPos, skinnedNormal, skinnedTangent);
    float4 world = mul(u_Model, float4(skinnedPos, 1.0));
    output.Position = mul(u_ViewProjection, world);
    output.WorldPos = world.xyz;
    float3 a = mul((float3x3)u_Model, float3(1, 0, 0));
    float3 b = mul((float3x3)u_Model, float3(0, 1, 0));
    float3 c = mul((float3x3)u_Model, float3(0, 0, 1));
    float signDet = dot(a, cross(b, c)) < 0 ? -1.0 : 1.0;
    float3 normal = (cross(b, c) * skinnedNormal.x + cross(c, a) * skinnedNormal.y + cross(a, b) * skinnedNormal.z) * signDet;
    output.Normal = AxleSafeNormal(normal, float3(0, 1, 0));
    float3 tangent = mul((float3x3)u_Model, skinnedTangent.xyz);
    tangent = tangent - output.Normal * dot(output.Normal, tangent);
    output.Tangent = float4(AxleSafeNormal(tangent, float3(1, 0, 0)), skinnedTangent.w * signDet);
    output.TexCoord = input.TexCoord;
    return output;
}
#endif

void AxleSetGraphSurfaceContext(PSInput input) {
    float3 geomNormal = AxleSafeNormal(input.Normal, float3(0.0, 1.0, 0.0));
    float3 camPos = (length(u_CameraPosition.xyz) > 0.001) ? u_CameraPosition.xyz : float3(0.0, 5.0, 10.0);
    float3 viewDir = AxleSafeNormal(camPos - input.WorldPos, geomNormal);
    if (dot(geomNormal, viewDir) < 0.0) {
        geomNormal = -geomNormal;
    }
    g_AxleGraphWorldNormal = geomNormal;
    g_AxleGraphWorldTangent = input.Tangent;
    g_AxleGraphViewDir = viewDir;
}

uint AxleResolveGraphSurfaceType(MaterialSurface surface) {
#ifdef AXLE_MATERIAL_GRAPH_SURFACE
    return surface.SurfaceType;
#else
    return uint(max(u_GraphRefractionFrame.w + 0.5, 0.0));
#endif
}

float AxleResolveGraphOpacity(MaterialSurface surface) {
#ifdef AXLE_MATERIAL_GRAPH_SURFACE
    return saturate(surface.Opacity);
#else
    return 1.0;
#endif
}

ForwardSurfaceEval EvaluateForwardSurface(PSInput input) {
    AxleSetGraphSurfaceContext(input);
    MaterialSurface surface = AxleEvaluateMaterial(input.TexCoord);
    const uint effectiveSurfaceType = AxleResolveGraphSurfaceType(surface);
    const float alpha = AxleResolveGraphOpacity(surface);
    if (effectiveSurfaceType == 1u && alpha < 0.5) {
        discard;
    }
    float3 normal = AxleEvaluateWorldNormalFromTBN(input.Normal, input.Tangent, surface.Normal);
    float3 camPos = (length(u_CameraPosition.xyz) > 0.001) ? u_CameraPosition.xyz : float3(0.0, 5.0, 10.0);
    float3 view = AxleSafeNormal(camPos - input.WorldPos, normal);
    if (dot(normal, view) < 0.0) {
        normal = -normal;
    }
    float3 tangent, bitangent;
    AxleBuildShadingBasis(normal, input.Tangent, tangent, bitangent);
    AxleRotateAnisotropicBasis(tangent, bitangent, surface.AnisotropyRotation);

    float3 cameraForward = mul((float3x3)u_FogInvView, float3(0.0, 0.0, -1.0));
    float fogViewDepth = dot(input.WorldPos - u_CameraPosition.xyz, cameraForward);
#if !defined(AXLE_MATERIAL_GRAPH_SURFACE) || defined(AXLE_GRAPH_ALLOW_REFRACTION)
    const bool hasRefractionBackground = (effectiveSurfaceType == 2u && u_GraphRefractionFrame.z > 0.5 &&
        (surface.RefractionStrength > 0.0 || any(surface.AbsorptionColor > 0.0) || surface.Dispersion > 0.0));
#else
    const bool hasRefractionBackground = false;
#endif

    AxleSurfaceLightingInput lightInput;
    lightInput.WorldPos = input.WorldPos;
    lightInput.PositionCS = input.Position;
    lightInput.Normal = normal;
    lightInput.ViewDir = view;
    lightInput.Tangent = tangent;
    lightInput.Bitangent = bitangent;
    lightInput.SpecularToggle = 1.0;
    lightInput.EnvToggle = 1.0;
    lightInput.ShadowDepth = AxleComputeViewDepthFromClip(input.WorldPos);
    lightInput.FogViewDepth = fogViewDepth;
    lightInput.Alpha = alpha;
    lightInput.SubsurfaceObjectKey = u_SubsurfaceObjectKey;
    lightInput.IsOpaqueSurface = (effectiveSurfaceType < 2u);
    lightInput.IsTransparent = (effectiveSurfaceType == 2u);
    lightInput.IsAdditive = (effectiveSurfaceType == 3u);
    lightInput.ApplyForwardFog = true;
    lightInput.HasRefractionBackdrop = hasRefractionBackground;
    lightInput.LegacyLuxThreshold = true;
    ForwardSurfaceEval eval = AxleEvaluateSurfaceLighting(surface, lightInput);
#if !defined(AXLE_MATERIAL_GRAPH_SURFACE) || defined(AXLE_GRAPH_ALLOW_REFRACTION)
    if (hasRefractionBackground) {
        eval = AxleEvaluateScreenRefraction(
            eval, input.Position, input.WorldPos, view, normal, fogViewDepth,
            u_GraphRefractionFrame.xy, surface.RefractionStrength, surface.IOR,
            surface.Thickness, saturate(surface.RefractionTint),
            max(surface.AbsorptionColor, 0.0), max(surface.Dispersion, 0.0));
    }
#endif
    return eval;
}

ReflectionSurfaceOutput EvaluateReflectionSurface(PSInput input) {
    ForwardSurfaceEval eval = EvaluateForwardSurface(input);
    return MakeMaterialReflectionSurfaceOutput(eval.Color, eval.Environment, eval.Response, eval.Roughness, eval.ReflectionEnabled);
}

float4 PSMain(PSInput input) : SV_Target0 { return EvaluateForwardSurface(input).Color; }
ReflectionSurfaceOutput PSReflectionMain(PSInput input) { return EvaluateReflectionSurface(input); }
SubsurfaceSurfaceOutput PSSSSMain(PSInput input) {
    ForwardSurfaceEval eval = EvaluateForwardSurface(input);
    return MakeSubsurfaceSurfaceOutput(eval.Color, eval.DiffuseSSS, eval.ControlSSS,
        eval.CrispSpecularAndEmissive, u_SubsurfaceObjectKey);
}
ReflectionSubsurfaceSurfaceOutput PSReflectionSSSMain(PSInput input) {
    ForwardSurfaceEval eval = EvaluateForwardSurface(input);
    return MakeReflectionSubsurfaceSurfaceOutput(eval.Color, eval.Environment, eval.Response, eval.Roughness,
        eval.ReflectionEnabled, eval.DiffuseSSS, eval.ControlSSS, eval.CrispSpecularAndEmissive, u_SubsurfaceObjectKey);
}

// Material Graphs use this companion entry point for the screen-space normal
// producer. It evaluates the same authored graph function and TBN path as the
// color pass, so GTAO/SSR never silently fall back to the default descriptor.
float4 PSNormalMain(PSInput input) : SV_Target0 {
    AxleSetGraphSurfaceContext(input);
    MaterialSurface surface = AxleEvaluateMaterial(input.TexCoord);
    if (AxleResolveGraphSurfaceType(surface) == 1u && AxleResolveGraphOpacity(surface) < 0.5) {
        discard;
    }
    return float4(AxleEvaluateWorldNormal(input, surface), 1.0);
}
