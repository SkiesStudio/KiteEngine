// Canonical opaque material surface template. Graphs supply KiteEvaluateMaterial.
#ifdef KITE_MATERIAL_GRAPH_BINDLESS_SPACE9
#if defined(__spirv__)
struct BindlessGraphPushConstants_t {
    uint4 u_BindlessDrawMeta; // x = InstanceRecordBaseByteOffset
};
[[vk::push_constant]] BindlessGraphPushConstants_t BindlessGraphPushConstants;
#define u_BindlessDrawMeta (BindlessGraphPushConstants.u_BindlessDrawMeta)
#else
cbuffer BindlessGraphPushConstants : register(b0, space10) {
    uint4 u_BindlessDrawMeta; // x = InstanceRecordBaseByteOffset
};
#endif
ByteAddressBuffer g_MaterialGraphParamHeap : register(t1, space9);
#define KITE_MATERIAL_SURFACE_PARAM_BASE 1
static uint g_KiteBindlessParamBase = 0u;
float4x4 KiteLoadBindlessModelMatrix(uint byteOffset) {
    float4 c0 = asfloat(g_MaterialGraphParamHeap.Load4(byteOffset + 0u));
    float4 c1 = asfloat(g_MaterialGraphParamHeap.Load4(byteOffset + 16u));
    float4 c2 = asfloat(g_MaterialGraphParamHeap.Load4(byteOffset + 32u));
    float4 c3 = asfloat(g_MaterialGraphParamHeap.Load4(byteOffset + 48u));
    return transpose(float4x4(c0, c1, c2, c3));
}
#else
cbuffer EngineObject : register(b0, space0) {
    column_major float4x4 u_Model;
};
#endif
cbuffer EngineScene : register(b1, space0) {
    column_major float4x4 u_ViewProjection;
    float4 u_CameraPosition;
    float4 u_SunDirection;
    float4 u_SunColor;
    column_major float4x4 u_Projection;
    float u_SubsurfaceObjectKey;
    float u_Time;
    float u_PrevTime;
    float u_DeltaTime;
};

#include "Occlusion.hlsli"
#define KITE_FROXEL_CONSTANTS_REGISTER b7
#include "FroxelFogCommon.hlsli"
Texture3D<float4> u_FroxelIntegrated       : register(t0, space5);
Texture3D<float4> u_FroxelMedia            : register(t1, space5);
Texture2D<float>  u_CloudShadowMap         : register(t2, space5);
#ifndef KITE_PARTICLE_VERTEX
Texture3D<float4> u_AerialPerspectiveLUT   : register(t3, space5);
Texture3D<float4> u_AerialTransmittanceLUT : register(t4, space5);
#endif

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
    uint4 u_SunLightChannelAndCookie;
    uint4 u_RectLightChannelAndCookie[2];
    uint4 u_ExtendedLightPadding[13];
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
#define KITE_LOCAL_SHADOW_DEPTH_REGISTER t4, space2
#include "LocalShadows.hlsli"

#define KITE_REFLECTION_PROBE_CBUFFER_REGISTER b6
TextureCube u_ReflectionProbeCube0 : register(t2, space4);
TextureCube u_ReflectionProbeCube1 : register(t3, space4);
TextureCube u_ReflectionProbeCube2 : register(t4, space4);
TextureCube u_ReflectionProbeCube3 : register(t5, space4);
Texture2D<float4> u_ReflectionProbeOct0 : register(t9, space4);
Texture2D<float4> u_ReflectionProbeOct1 : register(t10, space4);
Texture2D<float4> u_ReflectionProbeOct2 : register(t11, space4);
Texture2D<float4> u_ReflectionProbeOct3 : register(t12, space4);
#include "ReflectionProbeCommon.hlsli"

#define KITE_DDGI_CBUFFER_REGISTER b8
Texture2D<float4> u_DDGIIrradiance : register(t7, space4);
Texture2D<float4> u_DDGIDistance : register(t8, space4);
#include "DDGICommon.hlsli"

#define KITE_DECAL_ENABLE_DBUFFER_READ 1
#define KITE_DECAL_ENABLE_DBUFFER_READ 1
#include "DecalCommon.hlsli"

Texture2D u_OpaqueSceneColor : register(t5, space2);
Texture2D<float> u_OpaqueSceneDepth : register(t6, space2);
SamplerState u_ScreenSampler : register(s2, space2);
#ifdef KITE_STAGE1_RECEIVER_PREP
#ifndef KITE_MATERIAL_GRAPH_BINDLESS_SPACE9
cbuffer EngineDecalReceiver : register(b9, space0) {
    uint4 u_DecalReceiverParams; // x = DecalReceiverMask, y = ReceiverClass (1 = static, 2 = skeletal)
};
#endif
#else
cbuffer EngineRefraction : register(b9, space0) {
    float4 u_GraphRefractionFrame;
};
#endif

#define KITE_HAS_REFRACTION_RESOURCES 1
#ifndef KITE_PARTICLE_VERTEX
#define KITE_HAS_AERIAL_PERSPECTIVE_RESOURCES 1
#endif
#define KITE_FOG_SAMPLER u_EnvironmentSampler
#include "ClusteredLightingCommon.hlsli"
#define KITE_VSM_ENABLED 1
#define KITE_VSM_FRAGMENT_CALLER 1
#include "VSMCommon.hlsli"
#include "SurfaceLightingCommon.hlsli"
#include "WindCommon.hlsli"
#include "FoliageFadeCommon.hlsli"
#include "SurfaceParallaxCommon.hlsli"

// Per-invocation surface context populated before KiteEvaluateMaterial(float2)
// so context-aware nodes keep the 1-arg surface ABI compatible.
static float3 g_KiteGraphWorldNormal = float3(0.0, 1.0, 0.0);
static float4 g_KiteGraphWorldTangent = float4(1.0, 0.0, 0.0, 1.0);
static float3 g_KiteGraphViewDir = float3(0.0, 0.0, 1.0);
static float  g_KiteGraphTime = 0.0;
static float3 g_KiteGraphWorldPos = float3(0.0, 0.0, 0.0);
static float4 g_KiteGraphVertexColor = float4(1.0, 1.0, 1.0, 1.0);
static float2 g_KiteGraphUV1 = float2(0.0, 0.0);
static float3 g_KiteGraphCameraPos = float3(0.0, 0.0, 0.0);
static float3 g_KiteGraphObjectPos = float3(0.0, 0.0, 0.0);
static float4 g_KiteGraphObjectBounds = float4(0.5, 0.5, 0.5, 0.8660254);
static float  g_KiteGraphInstanceRandom = 0.0;
static float4 g_KiteGraphGroundColorTint = float4(1.0, 1.0, 1.0, 1.0);
static float4 g_KiteGraphScreenPos = float4(0.0, 0.0, 0.0, 0.0);
static float  g_KiteGraphSceneDepth = 0.0;
static float  g_KiteGraphPixelDepth = 0.0;
static float  g_KiteGraphIsFrontFace = 1.0;
static float3 g_KiteGraphSunDir = float3(0.45, 0.85, 0.25);

float KiteHashObjectRandom(float3 objPos) {
    uint3 q = asuint(round(objPos * 100.0));
    uint h = q.x * 1664525u + q.y * 1013904223u + q.z * 22695477u + 1u;
    h ^= h >> 16u;
    h *= 0x7FEB352Du;
    h ^= h >> 15u;
    return float(h & 0x00FFFFFFu) / 16777216.0;
}

float4 KiteComputeObjectBoundsFromModel(float4x4 modelMat) {
    float3 center = mul(modelMat, float4(0.0, 0.0, 0.0, 1.0)).xyz;
    float3 ext = float3(
        length(mul((float3x3)modelMat, float3(0.5, 0.0, 0.0))),
        length(mul((float3x3)modelMat, float3(0.0, 0.5, 0.0))),
        length(mul((float3x3)modelMat, float3(0.0, 0.0, 0.5))));
    (void)center;
    return float4(ext, length(ext));
}

struct KiteParticleContext {
    float4 Color;
    float2 Age;
    float4 Velocity;
    float4 Random;
    float4 CustomData;
    float2 FlipbookUV0;
    float2 FlipbookUV1;
    float  SubFrameBlend;
    float  ViewDepth;
    float2 ScreenPos;
    bool   IsParticle;
};

static KiteParticleContext g_KiteParticleContext;

void KiteResetParticleContext(float2 uv) {
    g_KiteParticleContext.Color = float4(1.0, 1.0, 1.0, 1.0);
    g_KiteParticleContext.Age = float2(0.0, 0.0);
    g_KiteParticleContext.Velocity = float4(0.0, 0.0, 0.0, 0.0);
    g_KiteParticleContext.Random = float4(0.0, 0.0, 0.0, 0.0);
    g_KiteParticleContext.CustomData = float4(0.0, 0.0, 0.0, 0.0);
    g_KiteParticleContext.FlipbookUV0 = uv;
    g_KiteParticleContext.FlipbookUV1 = uv;
    g_KiteParticleContext.SubFrameBlend = 0.0;
    g_KiteParticleContext.ViewDepth = 0.0;
    g_KiteParticleContext.ScreenPos = float2(0.0, 0.0);
    g_KiteParticleContext.IsParticle = false;
}

#ifdef KITE_PARTICLE_VERTEX
#define KITE_VFX_DRAW_CONSTANTS_REGISTER b11
#include "VFXVertexPullCommon.hlsli"
#endif

float4 KiteSampleFlipbookLinear(Texture2D tex, SamplerState samp, float2 uv0, float2 uv1, float blend) {
    float4 a = tex.Sample(samp, uv0);
    if (blend <= 0.0) {
        return a;
    }
    float4 b = tex.Sample(samp, uv1);
    return lerp(a, b, saturate(blend));
}

float KiteEvaluateSoftParticleFade(float depthDistance) {
#ifdef KITE_PARTICLE_VERTEX
    if ((u_VFXRenderFlags & 8192u) == 0u) {
        return 1.0;
    }
    float2 screenUV = g_KiteParticleContext.ScreenPos * u_VFXCameraNearFarScreen.zw;
    float sceneDepthRaw = u_OpaqueSceneDepth.SampleLevel(u_ScreenSampler, screenUV, 0).r;
    float nearClip = u_VFXCameraNearFarScreen.x;
    float farClip = u_VFXCameraNearFarScreen.y;
    float sceneLinearZ = KiteLinearizeSceneDepthFromNearFar(sceneDepthRaw, nearClip, farClip, KITE_REVERSED_Z != 0);
    float depthDiff = sceneLinearZ - g_KiteParticleContext.ViewDepth;
    return saturate(depthDiff / max(0.001, depthDistance));
#else
    return 1.0;
#endif
}

float KiteEvaluateCameraDistanceFade(float nearStart, float nearEnd, float farStart, float farEnd) {
#ifdef KITE_PARTICLE_VERTEX
    float camDist = g_KiteParticleContext.ViewDepth;
    float nearFade = (nearEnd > nearStart) ? smoothstep(nearStart, nearEnd, camDist) : 1.0;
    float farFade = (farEnd > farStart) ? (1.0 - smoothstep(farStart, farEnd, camDist)) : 1.0;
    return saturate(nearFade * farFade);
#else
    return 1.0;
#endif
}

// @KITE_GRAPH_DECLARATIONS@

// @KITE_GRAPH_FUNCTION@

struct VSInput {
    float3 Position : POSITION;
    float3 Normal : NORMAL;
    float4 Tangent : TANGENT;
    float2 TexCoord : TEXCOORD0;
    float4 Color : COLOR0;
};
struct PSInput {
#ifdef KITE_GRAPH_WRITES_PDO
    noperspective centroid float4 Position : SV_Position;
#else
    float4 Position : SV_Position;
#endif
    float3 WorldPos : POSITION0;
    float3 Normal : NORMAL0;
    float4 Tangent : TANGENT0;
    float2 TexCoord : TEXCOORD0;
    float4 VertexColor : COLOR1;
    float2 UV1 : TEXCOORD7;
#ifdef KITE_MATERIAL_GRAPH_BINDLESS_SPACE9
    nointerpolation uint4 BindlessDrawMeta : TEXCOORD9; // x=ParamByteOffset, y=DecalReceiverMask, z=ReceiverClass, w=InstanceRecordByteOffset
#endif
#ifdef KITE_PARTICLE_VERTEX
    float4 ParticleColor      : COLOR0;
    float2 ParticleAge        : TEXCOORD1;
    float4 ParticleVelocity   : TEXCOORD2;
    float4 ParticleRandom     : TEXCOORD3;
    float4 ParticleCustomData : TEXCOORD4;
    float4 ParticleFlipbookUV : TEXCOORD5;
    float4 ParticleAux        : TEXCOORD6;
#endif
};

float3 KiteEvaluateWorldNormal(PSInput input, MaterialSurface surface) {
    return KiteEvaluateWorldNormalFromTBN(input.Normal, input.Tangent, surface.Normal);
}

#ifdef KITE_MATERIAL_GRAPH_BINDLESS_SPACE9
#ifdef KITE_MATERIAL_GRAPH_BINDLESS_INDIRECT_INSTANCE_STREAM
struct VSIndirectInput {
    float3 Position : POSITION;
    float3 Normal : NORMAL;
    float4 Tangent : TANGENT;
    float2 TexCoord : TEXCOORD0;
    float4 Color : COLOR0;
    uint InstanceSlot : TEXCOORD8;
};
PSInput VSMain(VSIndirectInput input) {
    PSInput output;
    const uint instIdx = input.InstanceSlot;
#else
PSInput VSMain(VSInput input, uint instanceID : SV_InstanceID) {
    PSInput output;
    const uint instIdx = instanceID;
#endif
    const uint recBase = u_BindlessDrawMeta.x + instIdx * 80u;
    const float4x4 drawModel = KiteLoadBindlessModelMatrix(recBase);
    const uint4 drawMeta = g_MaterialGraphParamHeap.Load4(recBase + 64u);
    g_KiteBindlessParamBase = drawMeta.x;
    output.BindlessDrawMeta = uint4(drawMeta.x, drawMeta.y, drawMeta.z, recBase);
#else
PSInput VSMain(VSInput input) {
    PSInput output;
    const float4x4 drawModel = u_Model;
#endif
    float4 world = mul(drawModel, float4(input.Position, 1.0));
    float3 a = mul((float3x3)drawModel, float3(1,0,0));
    float3 b = mul((float3x3)drawModel, float3(0,1,0));
    float3 c = mul((float3x3)drawModel, float3(0,0,1));
    float sign = dot(a, cross(b,c)) < 0 ? -1.0 : 1.0;
    float3 normal = (cross(b,c)*input.Normal.x + cross(c,a)*input.Normal.y + cross(a,b)*input.Normal.z)*sign;
    output.Normal = KiteSafeNormal(normal, float3(0,1,0));
    output.VertexColor = input.Color;
    output.UV1 = input.TexCoord;
#ifdef KITE_MATERIAL_GRAPH_HAS_WPO
    KiteWPOInput wpoIn;
    wpoIn.LocalPos = input.Position;
    wpoIn.WorldPos = world.xyz;
    wpoIn.WorldNormal = output.Normal;
    wpoIn.TexCoord = input.TexCoord;
    wpoIn.VertexColor = input.Color;
    wpoIn.UV1 = input.TexCoord;
    wpoIn.ObjectPos = mul(drawModel, float4(0.0, 0.0, 0.0, 1.0)).xyz;
    wpoIn.ObjectBounds = KiteComputeObjectBoundsFromModel(drawModel);
    wpoIn.InstanceRandom = KiteHashObjectRandom(wpoIn.ObjectPos);
    wpoIn.CameraPos = u_CameraPosition.xyz;
    world.xyz += KiteEvaluateWPO(wpoIn, u_Time);
#endif
    output.Position = mul(u_ViewProjection, world);
    output.WorldPos = world.xyz;
    output.Tangent = float4(mul((float3x3)drawModel, input.Tangent.xyz), input.Tangent.w*sign);
    output.TexCoord = input.TexCoord;
    return output;
}

#ifdef KITE_SKINNED_VERTEX
#define KITE_SKIN_CONSTANTS_REGISTER b10
#include "SkinningCommon.hlsli"

struct SkinnedVSInput {
    float3 Position     : POSITION;
    float2 NormalOct    : NORMAL;
    float2 TangentOct   : TANGENT;
    float2 TexCoord     : TEXCOORD0;
    float4 Color        : COLOR0;
    uint4  JointIndices : BLENDINDICES0;
    float4 JointWeights : BLENDWEIGHT0;
    float2 TexCoord1    : TEXCOORD1;
    uint   MorphAux     : TEXCOORD2;
};

PSInput VSMainSkinned(SkinnedVSInput input) {
    PSInput output;
    float3 localPos = input.Position;
    float3 bindNormal = KiteDecodeOctahedral(input.NormalOct);
    float4 bindTangent = KiteDecodeOctahedralTangent(input.TangentOct);
    KiteApplyMorphVertex(input.MorphAux, localPos, bindNormal, bindTangent);
    float3 skinnedPos;
    float3 skinnedNormal;
    float4 skinnedTangent;
    KiteSkinVertex(u_SkinCurrPaletteOffset,
                   localPos, bindNormal, bindTangent,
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
    output.Normal = KiteSafeNormal(normal, float3(0, 1, 0));
    float3 tangent = mul((float3x3)u_Model, skinnedTangent.xyz);
    tangent = tangent - output.Normal * dot(output.Normal, tangent);
    output.Tangent = float4(KiteSafeNormal(tangent, float3(1, 0, 0)), skinnedTangent.w * signDet);
    output.TexCoord = input.TexCoord;
    output.VertexColor = input.Color;
    output.UV1 = input.TexCoord1;
    return output;
}
#endif

void KiteSetGraphSurfaceContext(PSInput input, bool isFrontFace = true) {
#ifdef KITE_MATERIAL_GRAPH_BINDLESS_SPACE9
    g_KiteBindlessParamBase = input.BindlessDrawMeta.x;
#endif
    KiteResetParticleContext(input.TexCoord);
    float3 geomNormal = KiteSafeNormal(input.Normal, float3(0.0, 1.0, 0.0));
    float3 camPos = (length(u_CameraPosition.xyz) > 0.001) ? u_CameraPosition.xyz : float3(0.0, 5.0, 10.0);
    float3 viewDir = KiteSafeNormal(camPos - input.WorldPos, geomNormal);
    if (dot(geomNormal, viewDir) < 0.0) {
        geomNormal = -geomNormal;
    }
    g_KiteGraphWorldNormal = geomNormal;
    g_KiteGraphWorldTangent = input.Tangent;
    g_KiteGraphViewDir = viewDir;
    g_KiteGraphSunDir = (u_LightCounts.z > 0u)
        ? KiteSafeNormal(u_SunLight.DirectionAndIlluminance.xyz, normalize(float3(0.45, 0.85, 0.25)))
        : (length(u_SunDirection.xyz) > 0.01 ? normalize(u_SunDirection.xyz) : normalize(float3(0.45, 0.85, 0.25)));
    g_KiteGraphTime = u_Time;
    g_KiteGraphWorldPos = input.WorldPos;
    g_KiteGraphVertexColor = input.VertexColor;
    g_KiteGraphUV1 = input.UV1;
    g_KiteGraphCameraPos = u_CameraPosition.xyz;
#ifdef KITE_MATERIAL_GRAPH_BINDLESS_SPACE9
    const float4x4 bindlessModel = KiteLoadBindlessModelMatrix(input.BindlessDrawMeta.w);
    g_KiteGraphObjectPos = mul(bindlessModel, float4(0.0, 0.0, 0.0, 1.0)).xyz;
    g_KiteGraphObjectBounds = KiteComputeObjectBoundsFromModel(bindlessModel);
#else
    g_KiteGraphObjectPos = mul(u_Model, float4(0.0, 0.0, 0.0, 1.0)).xyz;
    g_KiteGraphObjectBounds = KiteComputeObjectBoundsFromModel(u_Model);
#endif
    g_KiteGraphInstanceRandom = KiteHashObjectRandom(g_KiteGraphObjectPos);
    float2 rcpScreen = u_FogScreenSize.zw;
    if (rcpScreen.x <= 0.0 || rcpScreen.y <= 0.0) {
#ifdef KITE_GRAPH_USES_SCENE_DEPTH
        uint sdW = 1u, sdH = 1u;
        u_OpaqueSceneDepth.GetDimensions(sdW, sdH);
        rcpScreen = float2(1.0 / float(max(sdW, 1u)), 1.0 / float(max(sdH, 1u)));
#else
        rcpScreen = float2(1.0 / 1280.0, 1.0 / 720.0);
#endif
    }
    g_KiteGraphScreenPos = float4(input.Position.xy * rcpScreen, input.Position.xy);
    g_KiteGraphPixelDepth = KiteLinearizeSceneDepth(input.Position.z, u_Projection);
    g_KiteGraphIsFrontFace = isFrontFace ? 1.0 : 0.0;
#ifdef KITE_GRAPH_USES_SCENE_DEPTH
    {
        uint sdW = 1u, sdH = 1u;
        u_OpaqueSceneDepth.GetDimensions(sdW, sdH);
        int2 depthPx = clamp(int2(input.Position.xy), int2(0, 0), int2(int(max(sdW, 1u)) - 1, int(max(sdH, 1u)) - 1));
        float rawSceneZ = u_OpaqueSceneDepth.Load(int3(depthPx, 0));
        g_KiteGraphSceneDepth = KiteLinearizeSceneDepth(rawSceneZ, u_Projection);
    }
#else
    g_KiteGraphSceneDepth = g_KiteGraphPixelDepth;
#endif
}

uint KiteResolveGraphSurfaceType(MaterialSurface surface) {
#ifdef KITE_MATERIAL_GRAPH_SURFACE
    return surface.SurfaceType;
#elif defined(KITE_STAGE1_RECEIVER_PREP)
    return 0u;
#else
    return uint(max(u_GraphRefractionFrame.w + 0.5, 0.0));
#endif
}

float KiteResolveGraphOpacity(MaterialSurface surface) {
#ifdef KITE_MATERIAL_GRAPH_SURFACE
    return saturate(surface.Opacity);
#else
    return 1.0;
#endif
}

#ifdef KITE_GRAPH_WRITES_PDO
#define KITE_GRAPH_DEPTH_PARAM , out float graphDepth : SV_DepthLessEqual
#define KITE_GRAPH_DEPTH_ARG , graphDepth
#define KITE_GRAPH_DEPTH_OUT , out float graphDepth
#else
#define KITE_GRAPH_DEPTH_PARAM
#define KITE_GRAPH_DEPTH_ARG
#define KITE_GRAPH_DEPTH_OUT
#endif

ForwardSurfaceEval EvaluateForwardSurface(PSInput input, bool isFrontFace KITE_GRAPH_DEPTH_OUT) {
    KiteSetGraphSurfaceContext(input, isFrontFace);
    MaterialSurface surface = KiteEvaluateMaterial(input.TexCoord);
    const uint effectiveSurfaceType = KiteResolveGraphSurfaceType(surface);
    const float alpha = KiteResolveGraphOpacity(surface);
    if (effectiveSurfaceType == 1u && alpha < 0.5) {
        discard;
    }
    float3 normal = KiteEvaluateWorldNormalFromTBN(input.Normal, input.Tangent, surface.Normal);
    if (effectiveSurfaceType < 2u) {
        float3 geomN = KiteSafeNormal(input.Normal, float3(0.0, 1.0, 0.0));
        KiteApplyDecalDBuffer(int2(input.Position.xy), geomN, surface.BaseColor, normal, surface.Roughness, surface.Metallic);
    }
    float3 camPos = (length(u_CameraPosition.xyz) > 0.001) ? u_CameraPosition.xyz : float3(0.0, 5.0, 10.0);
    float3 view = KiteSafeNormal(camPos - input.WorldPos, normal);
    surface.Roughness = KiteApplyAnalyticalSpecularAA(ddx(normal), ddy(normal), surface.Roughness, surface.SpecularAAStrength);
    normal = KiteEvaluateGrazingNormalSoftening(normal, input.Normal, view);
    normal = KiteClampShadingNormalToView(normal, view, input.Normal);
    float3 tangent, bitangent;
    KiteBuildShadingBasis(normal, input.Tangent, tangent, bitangent);
    KiteRotateAnisotropicBasis(tangent, bitangent, surface.AnisotropyRotation);

    float3 cameraForward = mul((float3x3)u_FogInvView, float3(0.0, 0.0, -1.0));
    float fogViewDepth = dot(input.WorldPos - u_CameraPosition.xyz, cameraForward);
#if (!defined(KITE_MATERIAL_GRAPH_SURFACE) || defined(KITE_GRAPH_ALLOW_REFRACTION)) && !defined(KITE_STAGE1_RECEIVER_PREP)
    const bool hasRefractionBackground = (effectiveSurfaceType == 2u && u_GraphRefractionFrame.z > 0.5 &&
        (surface.RefractionStrength > 0.0 || any(surface.AbsorptionColor > 0.0) || surface.Dispersion > 0.0));
#else
    const bool hasRefractionBackground = false;
#endif

    KiteSurfaceLightingInput lightInput;
    lightInput.WorldPos = (surface.PixelDepthOffset > 1e-5)
        ? (input.WorldPos - view * max(surface.PixelDepthOffset, 0.0))
        : input.WorldPos;
#ifdef KITE_GRAPH_WRITES_PDO
    graphDepth = input.Position.z;
    if (surface.PixelDepthOffset > 1e-5) {
        float4 displaced = mul(u_ViewProjection, float4(lightInput.WorldPos, 1.0));
        if (displaced.w > 1e-6) graphDepth = min(graphDepth, saturate(displaced.z / displaced.w));
    }
#endif
    lightInput.PositionCS = input.Position;
    lightInput.Normal = normal;
    lightInput.ViewDir = view;
    lightInput.Tangent = tangent;
    lightInput.Bitangent = bitangent;
    lightInput.SpecularToggle = 1.0;
    lightInput.EnvToggle = 1.0;
    lightInput.ShadowDepth = KiteComputeViewDepthFromClip(input.WorldPos);
    lightInput.FogViewDepth = fogViewDepth;
    lightInput.Alpha = alpha;
    lightInput.SubsurfaceObjectKey = u_SubsurfaceObjectKey;
    lightInput.IsOpaqueSurface = (effectiveSurfaceType < 2u);
    lightInput.IsTransparent = (effectiveSurfaceType == 2u);
    lightInput.IsAdditive = (effectiveSurfaceType == 3u);
    lightInput.ApplyForwardFog = (effectiveSurfaceType == 2u || effectiveSurfaceType == 3u);
    lightInput.HasRefractionBackdrop = hasRefractionBackground;
    lightInput.LegacyLuxThreshold = true;
    lightInput.LightChannelMask = 0xFFFFFFFFu;
    ForwardSurfaceEval eval = KiteEvaluateSurfaceLighting(surface, lightInput);
#if (!defined(KITE_MATERIAL_GRAPH_SURFACE) || defined(KITE_GRAPH_ALLOW_REFRACTION)) && !defined(KITE_STAGE1_RECEIVER_PREP)
    if (hasRefractionBackground) {
        eval = KiteEvaluateScreenRefraction(
            eval, input.Position, input.WorldPos, view, normal, fogViewDepth,
            u_GraphRefractionFrame.xy, surface.RefractionStrength, surface.IOR,
            surface.Thickness, saturate(surface.RefractionTint),
            max(surface.AbsorptionColor, 0.0), max(surface.Dispersion, 0.0));
    }
#endif
    return eval;
}

ReflectionSurfaceOutput EvaluateReflectionSurface(PSInput input, bool isFrontFace KITE_GRAPH_DEPTH_OUT) {
    ForwardSurfaceEval eval = EvaluateForwardSurface(input, isFrontFace KITE_GRAPH_DEPTH_ARG);
    return MakeMaterialReflectionSurfaceOutput(eval.Color, eval.Environment, eval.Response, eval.Roughness, eval.ReflectionEnabled);
}

float4 PSMain(PSInput input, bool isFrontFace : SV_IsFrontFace KITE_GRAPH_DEPTH_PARAM) : SV_Target0 { return EvaluateForwardSurface(input, isFrontFace KITE_GRAPH_DEPTH_ARG).Color; }
ReflectionSurfaceOutput PSReflectionMain(PSInput input, bool isFrontFace : SV_IsFrontFace KITE_GRAPH_DEPTH_PARAM) { return EvaluateReflectionSurface(input, isFrontFace KITE_GRAPH_DEPTH_ARG); }
SubsurfaceSurfaceOutput PSSSSMain(PSInput input, bool isFrontFace : SV_IsFrontFace KITE_GRAPH_DEPTH_PARAM) {
    ForwardSurfaceEval eval = EvaluateForwardSurface(input, isFrontFace KITE_GRAPH_DEPTH_ARG);
    return MakeSubsurfaceSurfaceOutput(eval.Color, eval.DiffuseSSS, eval.ControlSSS,
        eval.CrispSpecularAndEmissive, u_SubsurfaceObjectKey);
}
ReflectionSubsurfaceSurfaceOutput PSReflectionSSSMain(PSInput input, bool isFrontFace : SV_IsFrontFace KITE_GRAPH_DEPTH_PARAM) {
    ForwardSurfaceEval eval = EvaluateForwardSurface(input, isFrontFace KITE_GRAPH_DEPTH_ARG);
    return MakeReflectionSubsurfaceSurfaceOutput(eval.Color, eval.Environment, eval.Response, eval.Roughness,
        eval.ReflectionEnabled, eval.DiffuseSSS, eval.ControlSSS, eval.CrispSpecularAndEmissive, u_SubsurfaceObjectKey);
}

// Material Graphs use this companion entry point for the screen-space normal
// producer. It evaluates the same authored graph function and TBN path as the
// color pass, so GTAO/SSR never silently fall back to the default descriptor.
float4 PSNormalMain(PSInput input, bool isFrontFace : SV_IsFrontFace) : SV_Target0 {
    KiteSetGraphSurfaceContext(input, isFrontFace);
    MaterialSurface surface = KiteEvaluateMaterial(input.TexCoord);
    const uint effectiveSurfaceType = KiteResolveGraphSurfaceType(surface);
    if (effectiveSurfaceType == 1u && KiteResolveGraphOpacity(surface) < 0.5) {
        discard;
    }
    float3 N = KiteEvaluateWorldNormal(input, surface);
    if (effectiveSurfaceType < 2u) {
        float3 geomN = KiteSafeNormal(input.Normal, float3(0.0, 1.0, 0.0));
        KiteApplyDecalDBufferNormal(int2(input.Position.xy), geomN, N);
    }
    return float4(N, 1.0);
}

#ifdef KITE_STAGE1_RECEIVER_PREP
struct Stage1ReceiverOutput {
    float4 GeometricNormal : SV_Target0;
    uint   LayerMask       : SV_Target1;
};

Stage1ReceiverOutput PSReceiverPrepMain(PSInput input, bool isFrontFace : SV_IsFrontFace) {
    KiteSetGraphSurfaceContext(input, isFrontFace);
    MaterialSurface surface = KiteEvaluateMaterial(input.TexCoord);
    if (KiteResolveGraphSurfaceType(surface) == 1u && KiteResolveGraphOpacity(surface) < 0.5) {
        discard;
    }
    Stage1ReceiverOutput outPrep;
#ifdef KITE_MATERIAL_GRAPH_BINDLESS_SPACE9
    const uint decalReceiverMask = input.BindlessDrawMeta.y;
    const uint receiverClassRaw = input.BindlessDrawMeta.z;
#else
    const uint decalReceiverMask = u_DecalReceiverParams.x;
    const uint receiverClassRaw = u_DecalReceiverParams.y;
#endif
    float receiverClass = (receiverClassRaw >= 2u) ? 2.0 : 1.0;
    outPrep.GeometricNormal = float4(KiteSafeNormal(input.Normal, float3(0.0, 1.0, 0.0)), receiverClass);
    outPrep.LayerMask = decalReceiverMask;
    return outPrep;
}
#endif

#ifdef KITE_DEPTH_ONLY_PREPASS
void PSDepthOnlyMain(PSInput input, bool isFrontFace : SV_IsFrontFace) {
    KiteSetGraphSurfaceContext(input, isFrontFace);
    MaterialSurface surface = KiteEvaluateMaterial(input.TexCoord);
    if (KiteResolveGraphSurfaceType(surface) == 1u && KiteResolveGraphOpacity(surface) < 0.5) {
        discard;
    }
}
#endif

#ifdef KITE_PARTICLE_VERTEX
static const float2 c_VFXQuadCornerPos[4] = {
    float2(-0.5, -0.5),
    float2( 0.5, -0.5),
    float2( 0.5,  0.5),
    float2(-0.5,  0.5)
};

static const float2 c_VFXQuadCornerUV[4] = {
    float2(0.0, 0.0),
    float2(1.0, 0.0),
    float2(1.0, 1.0),
    float2(0.0, 1.0)
};

PSInput VSMainParticleBillboard(uint vertexID : SV_VertexID, uint instanceID : SV_InstanceID) {
    PSInput output;

    uint corner = vertexID & 3u;
    float2 quadPos = c_VFXQuadCornerPos[corner];
    float2 quadUV  = c_VFXQuadCornerUV[corner];

    uint pIdx = g_VFXDrawIndices[u_VFXBaseIndexOffset + instanceID];
    VFXRenderParticle p = g_VFXParticles[u_VFXBaseParticleOffset + pIdx];
    VFXEmitterHeader hdr = g_VFXEmitterHeaders[u_VFXEmitterHeaderIdx];

    float4 color = VFXUnpackColor(p);
    float2 ageBlend = VFXUnpackHalf2(p.AgeAndSubBlend_Half2);
    float4 quat = VFXUnpackQuatSnorm16(p.QuatSnorm16_XY, p.QuatSnorm16_ZW);

    float2 uv0, uv1;
    VFXComputeFlipbookUVs(p.FlipbookFrames16, hdr.AtlasAndSoftParams.xy, quadUV, u_VFXAtlasAndRibbonParams.xy, uv0, uv1);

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

    float cosRot = 1.0 - 2.0 * (quat.y * quat.y + quat.z * quat.z);
    float sinRot = 2.0 * (quat.w * quat.z + quat.x * quat.y);
    float2 rotPos = float2(
        quadPos.x * cosRot - quadPos.y * sinRot,
        quadPos.x * sinRot + quadPos.y * cosRot) * scaleFactor;

    float3 camRight = KiteSafeNormal(u_VFXCameraRight.xyz, float3(1.0, 0.0, 0.0));
    float3 camUp    = KiteSafeNormal(u_VFXCameraUp.xyz, float3(0.0, 1.0, 0.0));
    float3 camFwd   = KiteSafeNormal(u_VFXCameraForward.xyz, float3(0.0, 0.0, -1.0));
    float3 worldRight = camRight;
    float3 worldUp    = camUp;

    uint orient = hdr.ModeFlags.x;
    if (orient == 1u) { // AxialY
        worldUp = float3(0.0, 1.0, 0.0);
        float3 toCam = u_VFXCameraPosAndTime.xyz - centerWS;
        toCam.y = 0.0;
        float dCam = length(toCam);
        worldRight = (dCam > 0.0001) ? normalize(cross(worldUp, toCam / dCam)) : float3(1.0, 0.0, 0.0);
    } else if (orient == 2u) { // VelocityAligned
        float speed = length(velWS);
        if (speed > 0.001) {
            float3 dir = velWS / speed;
            float3 toCamVec = u_VFXCameraPosAndTime.xyz - centerWS;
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
        float3 toCamVec = u_VFXCameraPosAndTime.xyz - centerWS;
        float3 perpCam = toCamVec - worldUp * dot(toCamVec, worldUp);
        float dPerp = length(perpCam);
        worldRight = (dPerp > 0.0001) ? normalize(cross(worldUp, perpCam / dPerp)) : camRight;
    }

    float3 worldPos = centerWS + worldRight * rotPos.x + worldUp * rotPos.y;
    output.Position = mul(u_ViewProjection, float4(worldPos, 1.0));
    output.WorldPos = worldPos;

    float3 forward = KiteSafeNormal(cross(worldRight, worldUp), -camFwd);
    output.Normal = forward;
    output.Tangent = float4(worldRight, 1.0);
    output.TexCoord = uv0;

    float nominalLife = f16tof32((hdr.ModeFlags.w >> 16u) & 0xFFFFu);
    if (nominalLife <= 0.0001) nominalLife = 1.0;

    output.ParticleColor = color;
    output.ParticleAge = float2(ageBlend.x, ageBlend.x * nominalLife);
    output.ParticleVelocity = float4(velWS, length(velWS));
    output.ParticleRandom = VFXHashRandom4(p.ParticleUID);

    float4 customData = float4(0.0, 0.0, 0.0, 0.0);
    if (u_VFXCustomDataStride > 0u) {
        customData = g_VFXCustomData[u_VFXCustomDataInfo.x + pIdx];
    }
    output.ParticleCustomData = customData;
    output.ParticleFlipbookUV = float4(uv0, uv1);
    output.ParticleAux = float4(ageBlend.y, dot(worldPos - u_VFXCameraPosAndTime.xyz, camFwd), quadUV.x, quadUV.y);
    output.VertexColor = color;
    output.UV1 = uv0;
    return output;
}

#ifdef KITE_PARTICLE_RIBBON_VERTEX
PSInput VSMainParticleRibbon(uint vertexID : SV_VertexID) {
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
    tanWS = KiteSafeNormal(tanWS, float3(0.0, 1.0, 0.0));

    float3 camPos = (length(u_VFXCameraPosAndTime.xyz) > 0.001) ? u_VFXCameraPosAndTime.xyz : u_CameraPosition.xyz;
    float3 camRight = KiteSafeNormal(u_VFXCameraRight.xyz, float3(1.0, 0.0, 0.0));
    float3 camFwd = KiteSafeNormal(u_VFXCameraForward.xyz, float3(0.0, 0.0, -1.0));
    float3 viewDir = KiteSafeNormal(camPos - posWS, float3(0.0, 0.0, 1.0));
    float3 sideRaw = ((node.SegmentFlags & 4u) != 0u)
        ? cross(KiteSafeNormal(u_VFXCustomAxisAndSoft.xyz, float3(0.0, 1.0, 0.0)), tanWS)
        : cross(viewDir, tanWS);
    float3 sideDir = KiteSafeNormal(sideRaw, camRight);

    float sideSign = (sideBit == 0u) ? -1.0 : 1.0;
    float3 worldPos = posWS + sideDir * (sideSign * halfW);
    float3 normalWS = KiteSafeNormal(cross(sideDir, tanWS), viewDir);
    if (dot(normalWS, viewDir) < 0.0) {
        normalWS = -normalWS;
    }

    float2 ribbonUV = float2(float(sideBit), node.VCoord);
    float2 ageFade = VFXUnpackHalf2(node.AgeAndFade_Half2);
    float4 col = VFXUnpackRibbonColor(node);
    col.a *= saturate(ageFade.y);
    float nominalLife = f16tof32((hdr.ModeFlags.w >> 16u) & 0xFFFFu);
    if (nominalLife <= 0.0001) nominalLife = 1.0;

    output.Position = mul(u_ViewProjection, float4(worldPos, 1.0));
    output.WorldPos = worldPos;
    output.Normal = normalWS;
    output.Tangent = float4(sideDir, 1.0);
    output.TexCoord = ribbonUV;
    output.ParticleColor = col;
    output.ParticleAge = float2(ageFade.x, ageFade.x * nominalLife);
    output.ParticleVelocity = float4(tanWS, 1.0);
    output.ParticleRandom = float4(0.5, 0.5, 0.5, 0.5);
    output.ParticleCustomData = float4(0.0, 0.0, 0.0, 0.0);
    output.ParticleFlipbookUV = float4(ribbonUV, ribbonUV);
    output.ParticleAux = float4(0.0, dot(worldPos - camPos, camFwd), float(sideBit), node.VCoord);
    output.VertexColor = col;
    output.UV1 = ribbonUV;
    return output;
}
#endif

#ifdef KITE_PARTICLE_MESH_VERTEX
struct ParticleMeshVSInput {
    float3 Position : POSITION;
    float3 Normal   : NORMAL;
    float4 Tangent  : TANGENT;
    float2 TexCoord : TEXCOORD0;
    float4 Color    : COLOR0;
};

PSInput VSMainParticleMesh(ParticleMeshVSInput input, uint instanceID : SV_InstanceID) {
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

    float nominalLife = f16tof32((hdr.ModeFlags.w >> 16u) & 0xFFFFu);
    if (nominalLife <= 0.0001) nominalLife = 1.0;

    float3 camPos = (length(u_VFXCameraPosAndTime.xyz) > 0.001) ? u_VFXCameraPosAndTime.xyz : u_CameraPosition.xyz;
    float3 camFwd = KiteSafeNormal(u_VFXCameraForward.xyz, float3(0.0, 0.0, -1.0));

    float4 customData = float4(0.0, 0.0, 0.0, 0.0);
    if (u_VFXCustomDataStride > 0u) {
        customData = g_VFXCustomData[u_VFXCustomDataInfo.x + pIdx];
    }

    output.Position = mul(u_ViewProjection, float4(worldPos, 1.0));
    output.WorldPos = worldPos;
    output.Normal = worldNormal;
    output.Tangent = worldTangent;
    output.TexCoord = uv0;
    output.ParticleColor = color;
    output.ParticleAge = float2(ageBlend.x, ageBlend.x * nominalLife);
    output.ParticleVelocity = float4(velWS, length(velWS));
    output.ParticleRandom = VFXHashRandom4(p.ParticleUID);
    output.ParticleCustomData = customData;
    output.ParticleFlipbookUV = float4(uv0, uv1);
    output.ParticleAux = float4(ageBlend.y, dot(worldPos - camPos, camFwd), input.TexCoord.x, input.TexCoord.y);
    output.VertexColor = color;
    output.UV1 = uv0;
    return output;
}
#endif

float3 KiteResolveParticleVertexNormal(PSInput input) {
    float3 geomNormal = KiteSafeNormal(input.Normal, float3(0.0, 1.0, 0.0));
    if ((u_VFXRenderFlags & 16384u) != 0u) {
        float2 d = (input.ParticleAux.zw - float2(0.5, 0.5)) * 2.0;
        float r2 = dot(d, d);
        float3 baseN, baseT, baseB;
        KiteComputeOrthonormalTBN(geomNormal, input.Tangent, baseN, baseT, baseB);
        float3 sphereLocal = float3(d.x, d.y, sqrt(max(0.0, 1.0 - r2)));
        return KiteSafeNormal(baseT * sphereLocal.x + baseB * sphereLocal.y + baseN * sphereLocal.z, baseN);
    }
    return geomNormal;
}

void KiteSetParticleGraphContext(PSInput input, bool isFrontFace = true) {
    float3 geomNormal = KiteResolveParticleVertexNormal(input);
    float3 camPos = (length(u_VFXCameraPosAndTime.xyz) > 0.001) ? u_VFXCameraPosAndTime.xyz : u_CameraPosition.xyz;
    float3 viewDir = KiteSafeNormal(camPos - input.WorldPos, geomNormal);
    g_KiteGraphWorldNormal = geomNormal;
    g_KiteGraphWorldTangent = input.Tangent;
    g_KiteGraphViewDir = viewDir;
    g_KiteGraphSunDir = (u_LightCounts.z > 0u)
        ? KiteSafeNormal(u_SunLight.DirectionAndIlluminance.xyz, normalize(float3(0.45, 0.85, 0.25)))
        : (length(u_SunDirection.xyz) > 0.01 ? normalize(u_SunDirection.xyz) : normalize(float3(0.45, 0.85, 0.25)));
    g_KiteGraphTime = u_Time;
    g_KiteGraphWorldPos = input.WorldPos;
    g_KiteGraphVertexColor = input.ParticleColor;
    g_KiteGraphUV1 = input.UV1;
    g_KiteGraphCameraPos = camPos;
#ifdef KITE_MATERIAL_GRAPH_BINDLESS_SPACE9
    const float4x4 bindlessModel = KiteLoadBindlessModelMatrix(input.BindlessDrawMeta.w);
    g_KiteGraphObjectPos = mul(bindlessModel, float4(0.0, 0.0, 0.0, 1.0)).xyz;
    g_KiteGraphObjectBounds = KiteComputeObjectBoundsFromModel(bindlessModel);
#else
    g_KiteGraphObjectPos = mul(u_Model, float4(0.0, 0.0, 0.0, 1.0)).xyz;
    g_KiteGraphObjectBounds = KiteComputeObjectBoundsFromModel(u_Model);
#endif
    g_KiteGraphInstanceRandom = input.ParticleRandom.x;
    float2 partRcp = (u_VFXCameraNearFarScreen.z > 0.0 && u_VFXCameraNearFarScreen.w > 0.0)
        ? u_VFXCameraNearFarScreen.zw
        : float2(1.0 / 1280.0, 1.0 / 720.0);
    g_KiteGraphScreenPos = float4(input.Position.xy * partRcp, input.Position.xy);
    g_KiteGraphPixelDepth = KiteLinearizeSceneDepth(input.Position.z, u_Projection);
    g_KiteGraphSceneDepth = g_KiteGraphPixelDepth;
    g_KiteGraphIsFrontFace = isFrontFace ? 1.0 : 0.0;

    g_KiteParticleContext.Color = input.ParticleColor;
    g_KiteParticleContext.Age = input.ParticleAge;
    g_KiteParticleContext.Velocity = input.ParticleVelocity;
    g_KiteParticleContext.Random = input.ParticleRandom;
    g_KiteParticleContext.CustomData = input.ParticleCustomData;
    g_KiteParticleContext.FlipbookUV0 = input.ParticleFlipbookUV.xy;
    g_KiteParticleContext.FlipbookUV1 = input.ParticleFlipbookUV.zw;
    g_KiteParticleContext.SubFrameBlend = input.ParticleAux.x;
    g_KiteParticleContext.ViewDepth = input.ParticleAux.y;
    g_KiteParticleContext.ScreenPos = input.Position.xy;
    g_KiteParticleContext.IsParticle = true;
}

float3 KiteEvaluateParticleVolumetricWrap(PSInput input, VFXEmitterHeader hdr, MaterialSurface surface) {
    float3 N = KiteEvaluateWorldNormalFromTBN(input.Normal, input.Tangent, surface.Normal);
    float3 camPos = (length(u_VFXCameraPosAndTime.xyz) > 0.001) ? u_VFXCameraPosAndTime.xyz : u_CameraPosition.xyz;
    float3 viewDir = KiteSafeNormal(camPos - input.WorldPos, N);
    float3 sunDir = KiteSafeNormal(u_SunLight.DirectionAndIlluminance.xyz, float3(0.0, 1.0, 0.0));
    float cloudVis = KiteSampleCloudShadow(u_CloudShadowMap, KITE_FOG_SAMPLER, input.WorldPos, u_FogCloudShadowParams);
    float3 sunRadiance = u_SunLight.ColorAndAmbient.rgb * (u_SunLight.DirectionAndIlluminance.w * DIRECT_LUX_TO_RADIANCE) * cloudVis;
    float3 ambientLight = u_SunLight.AmbientColor.rgb * u_SunLight.ColorAndAmbient.w;

    float wrap = max(0.0, hdr.LightingAndStretch.x);
    float wrappedDiff = saturate((dot(N, sunDir) + wrap) / (1.0 + wrap));
    float VdotL = max(0.0, dot(-viewDir, sunDir));
    float forwardScatter = pow(VdotL, 4.0) * hdr.LightingAndStretch.y;

    float3 totalLight = ambientLight + sunRadiance * (wrappedDiff + forwardScatter);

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

    return max(surface.BaseColor, 0.0) * totalLight + max(surface.Emission, 0.0);
}

float4 PSMainParticle(PSInput input) : SV_Target0 {
    KiteSetParticleGraphContext(input);
    VFXEmitterHeader hdr = g_VFXEmitterHeaders[u_VFXEmitterHeaderIdx];
    MaterialSurface surface = KiteEvaluateMaterial(input.TexCoord);

    uint blendMode = (u_VFXRenderFlags >> 9u) & 7u; // 0=Add, 1=Alpha, 2=Mul, 3=Cutout, 4=PremulAlpha
    uint shadingModel = (u_VFXRenderFlags >> 7u) & 3u;
    bool lightingEnabled = ((u_VFXRenderFlags & 8u) != 0u);

    float alpha = saturate(surface.Opacity);
    float3 baseColor = max(surface.BaseColor, 0.0);
    float3 emission = max(surface.Emission, 0.0);

    if (blendMode == 3u) {
        if (alpha < u_VFXMaterialPBR.w) {
            discard;
        }
    } else if (blendMode == 4u) {
        float3 probeRGB = baseColor + emission;
        float lumMax = max(probeRGB.r, max(probeRGB.g, probeRGB.b));
        if (alpha <= 0.001 && lumMax <= 0.001) {
            discard;
        }
    } else if (alpha <= 0.001) {
        discard;
    }

    float3 shadedRGB = baseColor + emission;
    if (lightingEnabled && shadingModel == 1u) {
        shadedRGB = KiteEvaluateParticleVolumetricWrap(input, hdr, surface);
    } else if (lightingEnabled && shadingModel == 2u) {
        float3 normal = KiteEvaluateWorldNormalFromTBN(KiteResolveParticleVertexNormal(input), input.Tangent, surface.Normal);
        float3 camPos = (length(u_VFXCameraPosAndTime.xyz) > 0.001) ? u_VFXCameraPosAndTime.xyz : u_CameraPosition.xyz;
        float3 view = KiteSafeNormal(camPos - input.WorldPos, normal);
        normal = KiteClampShadingNormalToView(normal, view, KiteResolveParticleVertexNormal(input));
        float3 tangent, bitangent;
        KiteBuildShadingBasis(normal, input.Tangent, tangent, bitangent);
        KiteRotateAnisotropicBasis(tangent, bitangent, surface.AnisotropyRotation);

        KiteSurfaceLightingInput lightInput;
        lightInput.WorldPos = input.WorldPos;
        lightInput.PositionCS = input.Position;
        lightInput.Normal = normal;
        lightInput.ViewDir = view;
        lightInput.Tangent = tangent;
        lightInput.Bitangent = bitangent;
        lightInput.SpecularToggle = 1.0;
        lightInput.EnvToggle = 1.0;
        lightInput.ShadowDepth = KiteComputeViewDepthFromClip(input.WorldPos);
        lightInput.FogViewDepth = input.ParticleAux.y;
        lightInput.Alpha = alpha;
        lightInput.SubsurfaceObjectKey = 0.0;
        lightInput.IsOpaqueSurface = (blendMode == 3u);
        lightInput.IsTransparent = (blendMode == 1u || blendMode == 4u || blendMode == 2u);
        lightInput.IsAdditive = (blendMode == 0u);
        lightInput.ApplyForwardFog = false;
        lightInput.HasRefractionBackdrop = false;
        lightInput.LegacyLuxThreshold = true;
        lightInput.LightChannelMask = 0xFFFFFFFFu;
        shadedRGB = KiteEvaluateSurfaceLighting(surface, lightInput).Color.rgb;
    }

    if (u_FogParams.x > 0.0) {
        float2 fogUV = input.Position.xy * u_FogScreenSize.zw;
        float4 fogSample = EvaluateFroxelFogSample(
            u_FroxelIntegrated,
            u_FroxelMedia,
            u_ScreenSampler,
            fogUV,
            input.ParticleAux.y,
            u_FogInvView,
            u_FogInvProjection,
            u_FogParams,
            u_FogGridParams,
            u_FogDepthParams);
        if (blendMode == 0u) {
            shadedRGB = min(shadedRGB * fogSample.a, 65504.0);
        } else if (blendMode == 2u) {
            shadedRGB = lerp(float3(1.0, 1.0, 1.0), shadedRGB, fogSample.a);
        } else if (blendMode == 4u) {
            shadedRGB = min(shadedRGB * fogSample.a + fogSample.rgb * alpha, 65504.0);
        } else {
            shadedRGB = min(shadedRGB * fogSample.a + fogSample.rgb, 65504.0);
        }
    }

    return float4(shadedRGB, alpha);
}

float4 PSParticleReactiveMain(PSInput input) : SV_Target0 {
    KiteSetParticleGraphContext(input);
    MaterialSurface surface = KiteEvaluateMaterial(input.TexCoord);
    uint blendMode = (u_VFXRenderFlags >> 9u) & 7u;
    float alpha = saturate(surface.Opacity);
    float3 rgb = max(surface.BaseColor, 0.0) + max(surface.Emission, 0.0);

    if (blendMode == 3u) {
        if (alpha < u_VFXMaterialPBR.w) {
            discard;
        }
    } else if (blendMode == 4u) {
        float lumMax = max(rgb.r, max(rgb.g, rgb.b));
        if (alpha <= 0.001 && lumMax <= 0.001) {
            discard;
        }
    } else if (alpha <= 0.001) {
        discard;
    }

    float baseAlpha = (blendMode == 4u)
        ? max(alpha, max(rgb.r, max(rgb.g, rgb.b)))
        : alpha;
    float reactiveScale = (blendMode == 0u) ? 0.95 : 0.85;
    return float4(saturate(max(baseAlpha, 0.35) * reactiveScale), 0.0, 0.0, 1.0);
}

float4 PSParticleNormalMain(PSInput input) : SV_Target0 {
    KiteSetParticleGraphContext(input);
    MaterialSurface surface = KiteEvaluateMaterial(input.TexCoord);
    uint blendMode = (u_VFXRenderFlags >> 9u) & 7u;
    if (blendMode == 3u && u_VFXMaterialPBR.w > 0.0) {
        float alpha = saturate(surface.Opacity);
        if (alpha < u_VFXMaterialPBR.w) {
            discard;
        }
    }
    return float4(KiteEvaluateWorldNormalFromTBN(KiteResolveParticleVertexNormal(input), input.Tangent, surface.Normal), 1.0);
}
#endif
