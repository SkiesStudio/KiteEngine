#define KITE_FORWARD_LOCAL_SHADOWS 1
#define KITE_FORWARD_ENVIRONMENT_IBL 1
#include "Occlusion.hlsli"
#define KITE_FROXEL_CONSTANTS_REGISTER b7
#include "FroxelFogCommon.hlsli"
#include "LODDitherCommon.hlsli"
#include "FoliageFadeCommon.hlsli"
#include "ClusteredLightingCommon.hlsli"
// =============================================================================
// ForwardPBR.hlsl - Unified D3D12 (DXIL) & Vulkan 1.3 (SPIR-V) PBR Forward+ Pipeline
// Standardized HLSL 2021 Codebase for KiteEngine Multi-Backend 3D Viewport Renderer
// =============================================================================

// -----------------------------------------------------------------------------
// Root Constants / Push Constants (Register b0, Space 0)
// Size: EXACTLY 128 bytes (32 DWORDs) - Guaranteed hardware limit across Vulkan & D3D12
// In Vulkan (SPIR-V), DXC compiles [[vk::push_constant]] to physical push constant range
// -----------------------------------------------------------------------------
#if defined(__spirv__)
struct ObjectConstants_t {
    float4x4 u_Model;               // 64 bytes (Offset 0) - Model matrix
    float4   u_ColorPrimary;        // 16 bytes (Offset 64) - Albedo/BaseColor
    float4   u_ColorSecondary;      // 16 bytes (Offset 80) - Secondary/Pattern tint & Emissive (rgb: tint, w: emission intensity)
    float4   u_Params;              // 16 bytes (Offset 96) - x: TileScale/UVScale, y: ShadingMode, z: Roughness, w: Metallic
    float4   MaterialExtra;         // 16 bytes (Offset 112) - xy: UVOffset, z: AlphaCutoff, w: SurfaceType (0: Opaque, 1: Cutout, 2: Transparent, 3: Additive)
};
[[vk::push_constant]] ObjectConstants_t ObjectConstants;
#define u_Model (ObjectConstants.u_Model)
#define u_ColorPrimary (ObjectConstants.u_ColorPrimary)
#define u_ColorSecondary (ObjectConstants.u_ColorSecondary)
#define u_Params (ObjectConstants.u_Params)
#define u_MaterialExtra (ObjectConstants.MaterialExtra)
#define u_SunDirAndIntensity (ObjectConstants.MaterialExtra)
#define u_UVOffset (ObjectConstants.MaterialExtra.xy)
#define u_AlphaCutoff (ObjectConstants.MaterialExtra.z)
#define u_SurfaceType (ObjectConstants.MaterialExtra.w)
#else
cbuffer ObjectConstants : register(b0, space0) {
    float4x4 u_Model;               // 64 bytes (Offset 0) - Model matrix
    float4   u_ColorPrimary;        // 16 bytes (Offset 64) - Albedo/BaseColor
    float4   u_ColorSecondary;      // 16 bytes (Offset 80) - Secondary/Pattern tint & Emissive
    float4   u_Params;              // 16 bytes (Offset 96) - x: TileScale/UVScale, y: ShadingMode, z: Roughness, w: Metallic
    float4   u_MaterialExtra;       // 16 bytes (Offset 112) - xy: UVOffset, z: AlphaCutoff, w: SurfaceType
};
#define u_SunDirAndIntensity (u_MaterialExtra)
#define u_UVOffset (u_MaterialExtra.xy)
#define u_AlphaCutoff (u_MaterialExtra.z)
#define u_SurfaceType (u_MaterialExtra.w)
#endif

// Dedicated material data, matching RHIMaterialConstants exactly (256 bytes).
cbuffer MaterialConstants : register(b3, space0) {
    float4 u_MaterialUV;       // scale.xy, offset.xy
    float4 u_MaterialSurface;  // normal strength, AO strength, direct specular, environment reflections
    float4 u_CoatAnisotropy;   // clearcoat, coat roughness, anisotropy strength, rotation in turns
    uint4 u_MaterialFlags;     // texture mask, authored material, PackedMaterialReliefMeta, DisplacementMagnitude bits
    float4 u_DetailUV;
    float4 u_DetailParameters; // x: detail normal strength, y: heightScale, z: parallaxRefPlane, w: pomSelfShadowStrength
    float4 u_Refraction;
    float3 u_RefractionTint;
    uint   u_MaterialFidelityParams;
    float4 u_RefractionFrame;  // width, height, color/depth snapshot ready, w: DisplacementCenter
    float4 u_Sheen;            // rgb: sheen color, w: sheen roughness (>= 0 enabled)
    float4 u_Subsurface;       // rgb: subsurface color, w: scatter radius / scale (> 0 enabled)
    float4 u_Absorption;       // rgb: Beer-Lambert absorption coeff, w: Cauchy dispersion
    float4 u_MaterialReserved[4];
};
bool HasMaterialMap(uint slot) { return (u_MaterialFlags.x & (1u << slot)) != 0; }

#ifdef KITE_INDIRECT_ARENA_FORWARD
#include "GPUInstanceCommon.hlsli"
struct GPUForwardIndirectMaterial {
    float4 ColorPrimary;
    float4 ColorSecondary;
    float4 Params;
    float4 MaterialExtra;
};
StructuredBuffer<GPUInstanceData>            g_ForwardInstances         : register(t0, space8);
StructuredBuffer<GPUForwardIndirectMaterial> g_ForwardIndirectMaterials : register(t1, space8);
StructuredBuffer<GPUFoliageInstanceMeta>     g_ForwardFoliageMeta       : register(t2, space8);
#endif

#ifndef KITE_SKINNED_VERTEX
cbuffer BatchInstanceConstants : register(b9, space0) {
    float4x4 u_InstanceModels[64];
    uint4    u_BatchInfo; // x = instanceCount (0 = single-draw u_Model, >0 = instanced transform lookup)
};
#else
#define KITE_SKIN_CONSTANTS_REGISTER b9
#include "SkinningCommon.hlsli"
#endif

// -----------------------------------------------------------------------------
// Scene Uniform Buffer (Register b1, Space 0)
// Size: 256 bytes (Hardware 256-byte CBV alignment)
// -----------------------------------------------------------------------------
cbuffer SceneConstants : register(b1, space0) {
    float4x4 u_ViewProjection; // 64 bytes (Offset 0)
    float4x4 u_View;           // 64 bytes (Offset 64)
    float4x4 u_Projection;     // 64 bytes (Offset 128)
    float4   u_CameraPosition; // 16 bytes (Offset 192) - xyz: Camera World Pos, w: Exposure
    float4   u_AmbientLight;   // 16 bytes (Offset 208) - rgb: Ambient Light Color, w: Ambient Intensity
    float4   u_SunDirection;   // 16 bytes (Offset 224) - xyz: Sun Vector, w: Sun Illuminance
    float4   u_SunColor;       // 16 bytes (Offset 240) - rgb: Sun Light Color, w: Shadow Bias
    float4   u_ViewOriginTile;     // 16 bytes (Offset 256) - xyz: floor(ViewOriginD / tileSize), w: tileSizeMeters
    float4   u_ViewOriginFrac;     // 16 bytes (Offset 272) - xyz: frac inside tile, w: 1 if LWC active
    float4   u_WaterWetnessParams; // 16 bytes (Offset 288) - x: surfaceY, y: wetnessHeight, z: active, w: timeSec
};

// -----------------------------------------------------------------------------
// Forward+ Multi-Light GPU Buffer (Register b2, Space 0)
// Size: 2304 bytes (256-byte aligned)
// Supports: 1 Primary Directional Sun Light (Physical Lux illuminance),
//           up to 16 Point Lights (Smooth windowed inverse-square falloff),
//           up to 16 Spot Lights (Inner/outer cone cutoff angles).
// -----------------------------------------------------------------------------
struct DirectionalSunLight {
    float4 DirectionAndIlluminance; // xyz: Normalized Sun Vector, w: Illuminance (Lux)
    float4 ColorAndAmbient;        // xyz: Sun Warm Color, w: Ambient Intensity
    float4 AmbientColor;           // xyz: Ambient Sky/Ground Tint, w: Ground bounce
    float4 ShadowParams;           // x: Shadow Bias, y: Filter Radius, z: solar angular radius (rad), w: Reserved
};

struct PointLightData {
    float4 PositionAndRadius; // xyz: World Pos, w: Radius (m)
    float4 ColorAndIntensity; // xyz: Linear RGB Color, w: Luminous Intensity (Lumens/Candela)
    float4 Params;            // x: Falloff exponent, y: MinRadius, z: Additional directional light, w: Reserved
    float4 Reserved;          // 64 bytes total
};

struct SpotLightData {
    float4 PositionAndRange;      // xyz: World Pos, w: Range (m)
    float4 DirectionAndIntensity; // xyz: Normalized Direction, w: Luminous Intensity
    float4 ColorAndInnerAngle;    // xyz: Linear RGB Color, w: cos(InnerConeAngle)
    float4 AngleParams;           // x: cos(OuterConeAngle), y: Falloff exponent, zw: Reserved
};

struct RectLightData {
    float4 PositionAndWidth;     // xyz: Pos, w: Width
    float4 DirectionAndHeight;   // xyz: Normal/Dir, w: Height
    float4 UpAndRange;           // xyz: Up, w: Range
    float4 ColorAndIntensity;    // xyz: Color, w: Intensity (sign: negative if two-sided)
};

cbuffer MultiLightBuffer : register(b2, space0) {
    DirectionalSunLight u_SunLight;
    uint4               u_LightCounts;        // x: NumPointLights (0..16), y: NumSpotLights (0..16), z: HasSunLight, w: LightingMode
    float4              u_CameraPosExposure;  // xyz: Camera Pos, w: Exposure
    float4              u_LightReserved[2];   // [0]: x disables studio lobes, y is env strength, z diffuse-only, w authored env rotation (rad); [1].x: NumRectLights
    PointLightData      u_PointLights[16];    // 16 * 64 = 1024 bytes
    SpotLightData       u_SpotLights[16];     // 16 * 64 = 1024 bytes
    RectLightData       u_RectLights[2];      // 2 * 64 = 128 bytes
    uint4               u_SunLightChannelAndCookie;     // x: LightChannelMask, y: CookieBindlessIndex, z: asuint(CookieScale), w: Flags
    uint4               u_RectLightChannelAndCookie[2]; // x: LightChannelMask, y: CookieBindlessIndex, z: 0, w: Flags
    uint4               u_ExtendedLightPadding[13];     // 256-byte aligned tail (2560 bytes total)
};

// -----------------------------------------------------------------------------
// Texture & Sampler Bindings (Space 1)
// -----------------------------------------------------------------------------
Texture2D    u_AlbedoMap    : register(t0, space1);
Texture2D    u_NormalMap    : register(t1, space1);
Texture2D    u_RoughnessMap : register(t2, space1);
Texture2D    u_MetallicMap  : register(t3, space1);
Texture2D    u_AOMap        : register(t4, space1);
Texture2D    u_EmissiveMap  : register(t5, space1);
TextureCube  u_IrradianceMap: register(t6, space1);
TextureCube  u_PrefilterMap : register(t7, space1);
Texture2D    u_BRDFLUT      : register(t8, space1);
Texture2D u_ClearcoatMap : register(t9, space1);
Texture2D u_AnisotropyFlowMap : register(t10, space1);
Texture2D u_DetailNormalMap : register(t11, space1);
Texture2D u_DetailMaskMap : register(t12, space1);
Texture2D u_OpaqueSceneColor : register(t13, space1);
Texture2D<float> u_OpaqueSceneDepth : register(t14, space1);
Texture2D u_HeightMap : register(t17, space1);
// C13-01: matrices map world positions into right-handed ZO light clips.
cbuffer CascadeReceiver : register(b4,space0) {
    float4x4 u_CascadeMatrices[4];
    float4 u_CascadeSplits;
    float4 u_CascadeAtlas; // count, reciprocal atlas size, tile resolution, near
    float4 u_CascadeBias; // base, slope, world normal, PCF spacing
};
Texture2D<float> u_CascadeDepth : register(t15,space1);
SamplerComparisonState u_ShadowSampler : register(s2,space0);
#include "LocalShadows.hlsli"
SamplerState u_EnvironmentSampler : register(s3,space0);
SamplerState u_ScreenSampler : register(s1, space0);
SamplerState u_Sampler      : register(s0, space0);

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
#include "DecalCommon.hlsli"

Texture3D<float4> u_FroxelIntegrated       : register(t0, space5);
Texture3D<float4> u_FroxelMedia            : register(t1, space5);
Texture2D<float>  u_CloudShadowMap         : register(t2, space5);
Texture3D<float4> u_AerialPerspectiveLUT   : register(t3, space5);
Texture3D<float4> u_AerialTransmittanceLUT : register(t4, space5);

#define KITE_VSM_ENABLED 1
#define KITE_VSM_FRAGMENT_CALLER 1
#include "VSMCommon.hlsli"

// -----------------------------------------------------------------------------
// Vertex Input Layout (Matches 64-byte RHIVertex3D)
// -----------------------------------------------------------------------------
struct VSInput {
    float3 Position   : POSITION;
    float3 Normal     : NORMAL;
    float4 Tangent    : TANGENT;
    float2 TexCoord   : TEXCOORD0;
    float4 Color      : COLOR0;
};

// -----------------------------------------------------------------------------
// Pixel / Interpolator Input
// -----------------------------------------------------------------------------
struct PSInput {
#ifdef KITE_ENABLE_POM_PDO
    noperspective centroid float4 PositionCS : SV_Position;
#else
    float4 PositionCS  : SV_Position;
#endif
    float3 WorldPos    : POSITION;
    float3 NormalWS    : NORMAL;
    float4 TangentWS   : TANGENT;
    float2 TexCoord    : TEXCOORD0;
    float4 VertexColor : COLOR0;
    float3 LocalPos    : TEXCOORD1;
#ifdef KITE_INDIRECT_ARENA_FORWARD
    nointerpolation uint InstanceIndex    : TEXCOORD2;
    nointerpolation uint ReceiverMask     : TEXCOORD3;
    nointerpolation uint LightChannelMask : TEXCOORD4;
#endif
};

// =============================================================================
// VERTEX SHADER ENTRY POINT
// =============================================================================
#ifdef KITE_SKINNED_VERTEX
struct VSInputSkinned {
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

PSInput VSMainSkinned(VSInputSkinned input) {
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

    float4 worldPos    = mul(u_Model, float4(skinnedPos, 1.0));
    output.PositionCS  = mul(u_ViewProjection, worldPos);
    output.WorldPos    = worldPos.xyz;
    // Cofactors implement inverse-transpose without requiring a second matrix.
    float3 a = mul((float3x3)u_Model, float3(1, 0, 0));
    float3 b = mul((float3x3)u_Model, float3(0, 1, 0));
    float3 c = mul((float3x3)u_Model, float3(0, 0, 1));
    float handedness = dot(a, cross(b, c)) < 0.0 ? -1.0 : 1.0;
    float3 transformedNormal = (cross(b, c) * skinnedNormal.x + cross(c, a) * skinnedNormal.y + cross(a, b) * skinnedNormal.z) * handedness;
    output.NormalWS = dot(transformedNormal, transformedNormal) > 1e-12 ? normalize(transformedNormal) : float3(0, 1, 0);
    float3 transformedTangent = mul((float3x3)u_Model, skinnedTangent.xyz);
    transformedTangent = transformedTangent - output.NormalWS * dot(output.NormalWS, transformedTangent);
    output.TangentWS = float4(dot(transformedTangent, transformedTangent) > 1e-12 ? normalize(transformedTangent) : float3(1, 0, 0),
                              skinnedTangent.w * handedness);
    output.TexCoord    = input.TexCoord;
    output.VertexColor = input.Color;
    output.LocalPos    = skinnedPos;
    return output;
}
#elif defined(KITE_INDIRECT_ARENA_FORWARD)
struct VSInputIndirect {
    float3 Position      : POSITION;
    float3 Normal        : NORMAL;
    float4 Tangent       : TANGENT;
    float2 TexCoord      : TEXCOORD0;
    float4 Color         : COLOR0;
    uint   InstanceIndex : TEXCOORD5;
};

PSInput VSMainIndirectArena(VSInputIndirect input) {
    PSInput output;
    GPUInstanceData inst = g_ForwardInstances[input.InstanceIndex];
    float3 localPos = input.Position;
    if ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_INSTANCED_FOLIAGE) != 0u) {
        GPUFoliageInstanceMeta fmeta = g_ForwardFoliageMeta[input.InstanceIndex];
        if ((fmeta.FoliageFlags & KITE_GPU_FOLIAGE_META_FLAG_ACTIVE) != 0u && fmeta.CullDistance > 0.0) {
            float camDist = length(inst.WorldBoundsSphere.xyz - u_CameraPosition.xyz);
            float scaleZero = KiteEvaluateFoliageScaleToZero(camDist, fmeta.ScaleToZeroStart, fmeta.CullDistance);
            localPos *= scaleZero;
        }
    }
    float4 worldPos    = KiteInstanceTransformPoint(inst, localPos);
    output.PositionCS  = mul(u_ViewProjection, worldPos);
    output.WorldPos    = worldPos.xyz;
    // Cofactors implement inverse-transpose without requiring a second matrix.
    float3 a = inst.WorldCol0.xyz;
    float3 b = inst.WorldCol1.xyz;
    float3 c = inst.WorldCol2.xyz;
    float handedness = dot(a, cross(b, c)) < 0.0 ? -1.0 : 1.0;
    float3 transformedNormal = (cross(b, c) * input.Normal.x + cross(c, a) * input.Normal.y + cross(a, b) * input.Normal.z) * handedness;
    output.NormalWS = dot(transformedNormal, transformedNormal) > 1e-12 ? normalize(transformedNormal) : float3(0, 1, 0);
    float3 transformedTangent = a * input.Tangent.x + b * input.Tangent.y + c * input.Tangent.z;
    output.TangentWS = float4(transformedTangent, input.Tangent.w * handedness);
    output.TexCoord      = input.TexCoord;
    output.VertexColor   = input.Color;
    output.LocalPos      = input.Position;
    output.InstanceIndex    = input.InstanceIndex;
    output.ReceiverMask     = inst.ClusterAndReserved.w;
    output.LightChannelMask = ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_LIGHT_CHANNEL_MASK) != 0u)
        ? inst.IdentityAndGeneration.z
        : 0xFFFFFFFFu;
    return output;
}
#else
PSInput VSMain(VSInput input, uint instanceID : SV_InstanceID) {
    PSInput output;
    const float4x4 modelMatrix = (u_BatchInfo.x > 0u && instanceID < u_BatchInfo.x)
        ? u_InstanceModels[instanceID]
        : u_Model;
    float4 worldPos    = mul(modelMatrix, float4(input.Position, 1.0));
    output.PositionCS  = mul(u_ViewProjection, worldPos);
    output.WorldPos    = worldPos.xyz;
    // Cofactors implement inverse-transpose without requiring a second matrix.
    float3 a=mul((float3x3)modelMatrix,float3(1,0,0));
    float3 b=mul((float3x3)modelMatrix,float3(0,1,0));
    float3 c=mul((float3x3)modelMatrix,float3(0,0,1));
    float handedness=dot(a,cross(b,c))<0.0?-1.0:1.0;
    float3 transformedNormal=(cross(b,c)*input.Normal.x+cross(c,a)*input.Normal.y+cross(a,b)*input.Normal.z)*handedness;
    output.NormalWS=dot(transformedNormal,transformedNormal)>1e-12?normalize(transformedNormal):float3(0,1,0);
    float3 transformedTangent=mul((float3x3)modelMatrix,input.Tangent.xyz);
    output.TangentWS=float4(transformedTangent,input.Tangent.w*handedness);
    output.TexCoord    = input.TexCoord;
    output.VertexColor = input.Color;
    output.LocalPos    = input.Position;
    return output;
}
#endif

// =============================================================================
// space9: Persistent Bindless Texture & Sampler Tables (IES Profiles & Light Cookies)
// =============================================================================
#ifndef KITE_BINDLESS_CUBE_CAPACITY
#define KITE_BINDLESS_CUBE_CAPACITY 64
#endif
TextureCube  g_BindlessTexturesCube[KITE_BINDLESS_CUBE_CAPACITY] : register(t16, space9);
Texture2D    g_BindlessTextures2D[] : register(t2048, space9);
SamplerState g_BindlessSamplers[]   : register(s2600, space9);
#define KITE_LIGHT_PROFILES_BINDLESS 1

// =============================================================================
// PHYSICALLY BASED RENDERING (PBR) SHARED LIGHTING KERNEL
// =============================================================================
#include "PBRCommon.hlsli"
#include "ProceduralChecker.hlsli"
#include "SurfaceParallaxCommon.hlsli"
#define KITE_HAS_REFRACTION_RESOURCES 1
#define KITE_HAS_AERIAL_PERSPECTIVE_RESOURCES 1
#define KITE_FOG_SAMPLER u_ScreenSampler
#include "SurfaceLightingCommon.hlsli"

// =============================================================================
// PIXEL SHADER ENTRY POINT
// =============================================================================
// RG normal maps use the +Y convention; reconstruct Z before applying strength.
float3 DecodeMaterialNormal(float2 rg,float strength) {
    float2 xy=rg*2.0-1.0;
    float z=sqrt(saturate(1.0-dot(xy,xy)));
    float3 n=float3(xy*max(0.0,strength),max(z,1e-4));
    return normalize(n);
}

float4 EvaluateForwardBaseAlbedo(PSInput input,
                                 float4 colorPrimary,
                                 float4 colorSecondary,
                                 float tileScale,
                                 int shadingMode,
                                 float4 matExtra,
                                 out float2 outMaterialUV) {
    outMaterialUV = input.TexCoord * tileScale + matExtra.xy;
    float4 albedo = colorPrimary;
    if (shadingMode == 0) {
        float2 coord = (input.WorldPos + u_ViewOriginFrac.xyz).xz * tileScale;
        float pattern = colorPrimary.a == colorSecondary.a ? FilterWorldChecker(coord)
            : glsl_mod(dot(floor(coord), float2(1.0, 1.0)), 2.0);
        albedo = lerp(colorPrimary, colorSecondary, pattern);
    } else if (shadingMode == 1) {
        float3 coord = (input.LocalPos + 0.5) * tileScale + 0.0001;
        float pattern = colorPrimary.a == colorSecondary.a ? FilterLocalChecker(coord)
            : glsl_mod(dot(floor(coord), float3(1.0, 1.0, 1.0)), 2.0);
        albedo = lerp(colorPrimary, colorSecondary, pattern);
    } else if (shadingMode == 2) {
        float3 nLocal = normalize(input.LocalPos);
        float uSph = atan2(nLocal.z, nLocal.x) / (2.0 * PI) + 0.5;
        float vSph = asin(clamp(nLocal.y, -1.0, 1.0)) / PI + 0.5;
        float2 coord = floor(float2(uSph * tileScale, vSph * (tileScale * 0.5)));
        float pattern = glsl_mod(coord.x + coord.y, 2.0);
        albedo = lerp(colorPrimary, colorSecondary, pattern);
    } else if (shadingMode == 4) {
        albedo = colorPrimary * input.VertexColor;
    } else if (shadingMode == 5 || shadingMode == 6) {
        outMaterialUV = (u_MaterialFlags.y != 0 ? input.TexCoord * u_MaterialUV.xy + u_MaterialUV.zw : input.TexCoord * tileScale + matExtra.xy);
        float4 albedoSample = (HasMaterialMap(0) ? u_AlbedoMap.Sample(u_Sampler, outMaterialUV) : float4(1, 1, 1, 1));
        albedo = albedoSample * colorPrimary;
    }
    return albedo;
}

ForwardSurfaceEval EvaluateForwardSurface(PSInput input, bool ddgiCapture, out float outWorldDepthOffset, out float3 outViewDir) {
    outWorldDepthOffset = 0.0;
    outViewDir = float3(0.0, 0.0, 1.0);
    // 1. Unpack Shading Controls from Object Push Constants / Per-Instance Material Table
#ifdef KITE_INDIRECT_ARENA_FORWARD
    const GPUForwardIndirectMaterial fwdMat = g_ForwardIndirectMaterials[input.InstanceIndex];
    const float4 colorPrimary   = fwdMat.ColorPrimary;
    const float4 colorSecondary = fwdMat.ColorSecondary;
    const float4 matParams      = fwdMat.Params;
    const float4 matExtra       = fwdMat.MaterialExtra;
    float tileScale = max(0.01, matParams.x);
    int shadingMode = (int)matParams.y;
    float roughness = clamp(matParams.z, 0.04, 1.0);
    float metallic  = clamp(matParams.w, 0.0, 1.0);
#else
    const float4 colorPrimary   = u_ColorPrimary;
    const float4 colorSecondary = u_ColorSecondary;
    const float4 matExtra       = u_MaterialExtra;
    float tileScale = max(0.01, u_Params.x);
    int shadingMode = (int)u_Params.y;
    float roughness = clamp(u_Params.z, 0.04, 1.0);
    float metallic  = clamp(u_Params.w, 0.0, 1.0);
#endif

    // 2. View Vector, UV Evaluation & M51 Unified POM
    float3 camPos = (length(u_CameraPosition.xyz) > 0.001) ? u_CameraPosition.xyz : float3(0.0, 5.0, 10.0);
    float3 V = normalize(camPos - input.WorldPos);

    float2 uv0 = (u_MaterialFlags.y != 0 ? input.TexCoord * u_MaterialUV.xy + u_MaterialUV.zw : input.TexCoord * tileScale + matExtra.xy);
    float2 uvDX = ddx(uv0);
    float2 uvDY = ddy(uv0);
    int surfaceType = (int)(matExtra.w + 0.5);
    float alphaCutoff = saturate(matExtra.z);

    uint reliefMeta = u_MaterialFlags.z;
    const bool flipNormalY = KiteReliefFlipNormalY(reliefMeta);
    float pomShadowFactor = 1.0;
    float pomDepth = 0.0;
    bool pomApplied = false;
    float2 pomUV = uv0;
    if (!ddgiCapture && (surfaceType != 1) && (shadingMode == 5 || shadingMode == 6) &&
        (u_DetailParameters.y > 1e-5) && KiteReliefWantsPOM(reliefMeta)) {
        bool hasExplicitHeight = KiteReliefHasExplicitHeightMap(reliefMeta) && HasMaterialMap(10);
        bool useOrmHeight = !hasExplicitHeight && (shadingMode == 6) && KiteReliefUseORMAlphaHeight(reliefMeta) && HasMaterialMap(2);
        if (hasExplicitHeight || useOrmHeight) {
            float3 sunDirWS = (length(u_SunDirection.xyz) > 0.01) ? normalize(u_SunDirection.xyz) : normalize(float3(0.45, 0.85, 0.25));
            if (hasExplicitHeight) {
                pomApplied = KiteEvaluateParallaxOcclusionTex2D(
                    u_HeightMap, u_Sampler, false,
                    KiteUnpackReliefMinSteps(reliefMeta), KiteUnpackReliefMaxSteps(reliefMeta),
                    u_DetailParameters.y, u_DetailParameters.z,
                    uv0, uvDX, uvDY, V, input.NormalWS, input.TangentWS,
                    sunDirWS, u_DetailParameters.w,
                    pomUV, pomDepth, pomShadowFactor);
            } else {
                pomApplied = KiteEvaluateParallaxOcclusionTex2D(
                    u_RoughnessMap, u_Sampler, true,
                    KiteUnpackReliefMinSteps(reliefMeta), KiteUnpackReliefMaxSteps(reliefMeta),
                    u_DetailParameters.y, u_DetailParameters.z,
                    uv0, uvDX, uvDY, V, input.NormalWS, input.TangentWS,
                    sunDirWS, u_DetailParameters.w,
                    pomUV, pomDepth, pomShadowFactor);
            }
        }
    }

    float2 uv = float2(0.0, 0.0);
    float4 albedo = EvaluateForwardBaseAlbedo(input, colorPrimary, colorSecondary, tileScale, shadingMode, matExtra, uv);
    if (pomApplied) {
        uv = pomUV;
        if (HasMaterialMap(0)) {
            albedo = u_AlbedoMap.SampleGrad(u_Sampler, uv, uvDX, uvDY) * colorPrimary;
        }
    }
    float ao = 1.0;
    float3 emissive = float3(0.0, 0.0, 0.0);

    if (shadingMode == 3) {
        if (colorSecondary.w > 0.0) {
            emissive = colorSecondary.rgb * colorSecondary.w;
        }
    } else if (shadingMode == 5) {
        roughness = (HasMaterialMap(2) ? (pomApplied ? u_RoughnessMap.SampleGrad(u_Sampler, uv, uvDX, uvDY).r : u_RoughnessMap.Sample(u_Sampler, uv).r) : 1.0) * roughness;
        roughness = clamp(roughness, 0.04, 1.0);

        metallic = (HasMaterialMap(3) ? (pomApplied ? u_MetallicMap.SampleGrad(u_Sampler, uv, uvDX, uvDY).r : u_MetallicMap.Sample(u_Sampler, uv).r) : 1.0) * metallic;
        metallic = clamp(metallic, 0.0, 1.0);

        ao = (HasMaterialMap(4) ? (pomApplied ? u_AOMap.SampleGrad(u_Sampler, uv, uvDX, uvDY).r : u_AOMap.Sample(u_Sampler, uv).r) : 1.0);
        float3 emissiveSample = (HasMaterialMap(5) ? (pomApplied ? u_EmissiveMap.SampleGrad(u_Sampler, uv, uvDX, uvDY).rgb : u_EmissiveMap.Sample(u_Sampler, uv).rgb) : float3(1, 1, 1));
        emissive = emissiveSample * colorSecondary.rgb * max(0.0, colorSecondary.w);
    } else if (shadingMode == 6) {
        // Sample Packed ORM from slot t2 (u_RoughnessMap)
        float3 orm = HasMaterialMap(2) ? (pomApplied ? u_RoughnessMap.SampleGrad(u_Sampler, uv, uvDX, uvDY).rgb : u_RoughnessMap.Sample(u_Sampler, uv).rgb) : float3(1, 1, 1);
        ao = orm.r;
        roughness = clamp(orm.g * roughness, 0.04, 1.0);
        metallic = clamp(orm.b * metallic, 0.0, 1.0);

        float3 emissiveSample = (HasMaterialMap(5) ? (pomApplied ? u_EmissiveMap.SampleGrad(u_Sampler, uv, uvDX, uvDY).rgb : u_EmissiveMap.Sample(u_Sampler, uv).rgb) : float3(1, 1, 1));
        emissive = emissiveSample * colorSecondary.rgb * max(0.0, colorSecondary.w);
    }

    float4 coatAnisotropy=u_CoatAnisotropy;
    if (HasMaterialMap(6)) {
        float2 coatUV=(shadingMode == 5 || shadingMode == 6) ? uv : (input.TexCoord*u_MaterialUV.xy+u_MaterialUV.zw);
        float2 coatMap=pomApplied ? u_ClearcoatMap.SampleGrad(u_Sampler,coatUV,uvDX,uvDY).rg : u_ClearcoatMap.Sample(u_Sampler,coatUV).rg;
        coatAnisotropy.x*=saturate(coatMap.r);
        coatAnisotropy.y*=1.0-saturate(coatMap.g); // Godot-compatible green glossiness.
    }

    if (!ddgiCapture) {
        KiteApplyLODDither(input.PositionCS.xy, u_MaterialReserved[0]);
    }

#ifdef KITE_INDIRECT_ARENA_FORWARD
    {
        const GPUInstanceData fInst = g_ForwardInstances[input.InstanceIndex];
        if ((fInst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_INSTANCED_FOLIAGE) != 0u) {
            const GPUFoliageInstanceMeta fmeta = g_ForwardFoliageMeta[input.InstanceIndex];
            if ((fmeta.FoliageFlags & KITE_GPU_FOLIAGE_META_FLAG_ACTIVE) != 0u) {
                if (!ddgiCapture && fmeta.CullDistance > 0.0 && fmeta.DitherTransitionWidth > 1e-3) {
                    const float camDist = length(fInst.WorldBoundsSphere.xyz - u_CameraPosition.xyz);
                    const float fadeCov = KiteEvaluateFoliageDitherCrossFade(
                        camDist, fmeta.CullDistance - 0.5 * fmeta.DitherTransitionWidth,
                        fmeta.DitherTransitionWidth, true);
                    if (KiteShouldDiscardFoliageDither(uint2(input.PositionCS.xy), fadeCov)) {
                        discard;
                    }
                }
                const float4 groundTint = KiteUnpackRGBA8(fmeta.GroundColorTintRGBA8);
                if (groundTint.a > 0.0) {
                    const float rootWeight = saturate(1.0 - input.VertexColor.b) * 0.5 + 0.25;
                    albedo.rgb *= lerp(float3(1.0, 1.0, 1.0), groundTint.rgb, rootWeight * groundTint.a);
                }
                albedo.rgb *= lerp(0.92, 1.08, saturate(fmeta.PerInstanceRandom));
            }
        }
    }
#endif

    // Cutout alpha test (SurfaceType == 1): discard fragment if alpha < cutoff
    ao = lerp(1.0, ao, saturate(u_MaterialSurface.y));
    if (pomApplied && pomShadowFactor < 0.9999) {
        ao *= pomShadowFactor; // Match the graph master. Keep base color independent of occlusion.
    }
    if (surfaceType == 1 && albedo.a < alphaCutoff) {
        discard;
    }

    // 3. Normal Vector & Tangent Space Perturbation
    float3 N = normalize(input.NormalWS);
    if ((HasMaterialMap(1)||HasMaterialMap(8)) && abs(input.TangentWS.w)>0.1) {
        float3 T=input.TangentWS.xyz-N*dot(N,input.TangentWS.xyz);
        float3 fallbackTangent = abs(N.z) < 0.99 ? cross(float3(0,0,1), N) : cross(float3(0,1,0), N);
        T=dot(T,T)>1e-12?normalize(T):normalize(fallbackTangent);
        float3 B=cross(N,T)*(input.TangentWS.w<0.0?-1.0:1.0);
        float2 normalUV=(shadingMode == 5 || shadingMode == 6) ? uv : (input.TexCoord*u_MaterialUV.xy+u_MaterialUV.zw);
        float3 baseNormal=float3(0,0,1);
        if (HasMaterialMap(1)) {
            float2 nmRG=pomApplied ? u_NormalMap.SampleGrad(u_Sampler,normalUV,uvDX,uvDY).rg : u_NormalMap.Sample(u_Sampler,normalUV).rg;
            baseNormal=KiteDecodeTangentNormal(nmRG,u_MaterialSurface.x,flipNormalY);
        }
        if (HasMaterialMap(8)) {
            float2 detailUV=input.TexCoord*u_DetailUV.xy+u_DetailUV.zw;
            float mask=HasMaterialMap(9)?u_DetailMaskMap.Sample(u_Sampler,detailUV).r:1.0;
            float3 detail=KiteDecodeTangentNormal(u_DetailNormalMap.Sample(u_Sampler,detailUV).rg,u_DetailParameters.x*saturate(mask),flipNormalY);
            // Reoriented normal mapping: either flat input preserves the other layer.
            float3 t=baseNormal+float3(0,0,1);
            float3 u=detail*float3(-1,-1,1);
            baseNormal=normalize(t*dot(t,u)/max(t.z,1e-5)-u);
        }
        N=normalize(mul(baseNormal,float3x3(T,B,N)));
    } else if (abs(input.TangentWS.w) > 0.1) {
        uint reliefMetaH = reliefMeta;
        bool wantsH = (KiteUnpackReliefMode(reliefMetaH) == 2u) || KiteReliefWantsPOM(reliefMetaH);
        bool hasExplicitH = KiteReliefHasExplicitHeightMap(reliefMetaH);
        bool useOrmH = !hasExplicitH && (shadingMode == 6) && KiteReliefUseORMAlphaHeight(reliefMetaH) && HasMaterialMap(2);
        if (wantsH && (hasExplicitH || useOrmH)) {
            float3 T = input.TangentWS.xyz - N * dot(N, input.TangentWS.xyz);
            float3 fallbackT = abs(N.z) < 0.99 ? cross(float3(0,0,1), N) : cross(float3(0,1,0), N);
            T = dot(T, T) > 1e-12 ? normalize(T) : normalize(fallbackT);
            float3 B = cross(N, T) * (input.TangentWS.w < 0.0 ? -1.0 : 1.0);
            float dispMag = max(asfloat(u_MaterialFlags.w), 0.0);
            float slopeScale = (KiteUnpackReliefMode(reliefMetaH) == 2u) ? max(dispMag, 0.02) : max(u_DetailParameters.y, 0.02);
            float3 hNormTS = hasExplicitH
                ? KiteComputeHeightDerivedNormalTS_Tex2D(u_HeightMap, u_Sampler, uv, false, slopeScale * u_MaterialSurface.x)
                : KiteComputeHeightDerivedNormalTS_Tex2D(u_RoughnessMap, u_Sampler, uv, true, slopeScale * u_MaterialSurface.x);
            N = normalize(mul(hNormTS, float3x3(T, B, N)));
        }
    }

    if (!ddgiCapture && surfaceType < 2) {
        float3 geomN = dot(input.NormalWS, input.NormalWS) > 1e-12
            ? normalize(input.NormalWS)
            : float3(0.0, 1.0, 0.0);
        KiteApplyDecalDBuffer(int2(input.PositionCS.xy), geomN, albedo.rgb, N, roughness, metallic);
    }

    // 4. Grazing Normal Softening, Hemisphere Clamping & Specular AA
    N = KiteEvaluateGrazingNormalSoftening(N, input.NormalWS, V);
    N = KiteClampShadingNormalToView(N, V, input.NormalWS);
    float NdotV = max(dot(N, V), 0.001);
    const float specAAStr = KiteUnpackFidelitySpecularAA(reliefMeta, u_MaterialFidelityParams);
    roughness = KiteApplyAnalyticalSpecularAA(ddx(N), ddy(N), roughness, specAAStr);

    float3 tangent = input.TangentWS.xyz - N * dot(N, input.TangentWS.xyz);
    if (dot(tangent, tangent) < 1e-8) tangent = cross(abs(N.y) < 0.99 ? float3(0,1,0) : float3(1,0,0), N);
    tangent = normalize(tangent);
    float3 bitangent = normalize(cross(N, tangent)) * (input.TangentWS.w < 0.0 ? -1.0 : 1.0);
    float sn, cs;
    sincos(coatAnisotropy.w * 2.0 * PI, sn, cs);
    if (HasMaterialMap(7)) {
        float2 flowUV=(shadingMode == 5 || shadingMode == 6) ? uv : (input.TexCoord*u_MaterialUV.xy+u_MaterialUV.zw);
        float4 flowMap=pomApplied ? u_AnisotropyFlowMap.SampleGrad(u_Sampler,flowUV,uvDX,uvDY) : u_AnisotropyFlowMap.Sample(u_Sampler,flowUV);
        float2 flow=flowMap.rg*2.0-1.0;
        if (dot(flow,flow)>1e-6) {
            flow=normalize(flow);
            float rotatedSin=sn*flow.x+cs*flow.y;
            cs=cs*flow.x-sn*flow.y;
            sn=rotatedSin;
        }
        coatAnisotropy.z*=saturate(flowMap.a);
    }
    float3 rotatedT = tangent * cs + bitangent * sn;
    bitangent = bitangent * cs - tangent * sn;
    tangent = rotatedT;

    // Shoreline & submerged surface wetness from active M48 water plane
    if (u_WaterWetnessParams.z > 0.5) {
        float runupWave = 0.06 * sin(input.WorldPos.x * 0.65 + input.WorldPos.z * 0.45 + u_WaterWetnessParams.w * 1.9);
        float wetBandTop = u_WaterWetnessParams.x + max(u_WaterWetnessParams.y, 0.05) + runupWave;
        if (input.WorldPos.y <= wetBandTop) {
            float heightAbove = max(0.0, input.WorldPos.y - u_WaterWetnessParams.x);
            float wetMask = 1.0 - smoothstep(0.0, max(u_WaterWetnessParams.y, 0.05), heightAbove);
            albedo.rgb *= lerp(1.0, 0.48, wetMask * saturate(1.0 - metallic));
            roughness = lerp(roughness, min(roughness, 0.08), wetMask * 0.88);
        }
    }

    // 5. Populate shared MaterialSurface and forward lighting context directly (no runtime graph synthesis).
    MaterialSurface surface = (MaterialSurface)0;
    surface.BaseColor = albedo.rgb;
    surface.Metallic = metallic;
    surface.Roughness = roughness;
    surface.Normal = N;
    surface.Emission = emissive;
    surface.AO = ao;
    surface.Clearcoat = coatAnisotropy.x;
    surface.ClearcoatRoughness = coatAnisotropy.y;
    surface.Anisotropy = coatAnisotropy.z;
    surface.AnisotropyRotation = coatAnisotropy.w;
    surface.SheenColor = u_Sheen.rgb;
    surface.SheenRoughness = u_Sheen.w;
    surface.SubsurfaceColor = u_Subsurface.rgb;
    surface.SubsurfaceRadius = u_Subsurface.w;
    surface.Specular = KiteUnpackFidelitySpecular(reliefMeta, u_MaterialFidelityParams);
    surface.MicroShadowStrength = KiteUnpackFidelityMicroShadow(reliefMeta, u_MaterialFidelityParams);
    surface.FeatureFlags = KITE_SURFACE_FLAG_HAS_EXPLICIT_SPECULAR |
                           ((surface.MicroShadowStrength > 1e-4) ? KITE_SURFACE_FLAG_HAS_MICRO_SHADOW : 0u) |
                           (KiteReliefIsTwoSidedFoliage(reliefMeta) ? KITE_SURFACE_FLAG_TWO_SIDED_FOLIAGE : 0u);

    float3 dPdx = ddx(input.WorldPos);
    float3 dPdy = ddy(input.WorldPos);
    float worldSpan = sqrt(max(dot(dPdx, dPdx), dot(dPdy, dPdy)));
    float uvSpan = sqrt(max(dot(uvDX, uvDX), dot(uvDY, uvDY)));
    float worldPerUV = (uvSpan > 1e-5) ? clamp(worldSpan / uvSpan, 0.05, 50.0) : 1.0;
    if (!ddgiCapture && pomApplied && KiteReliefUsesPOMPDO(reliefMeta)) {
        const float pdoScale = KiteUnpackFidelityPDOScale(reliefMeta, u_MaterialFidelityParams);
        outWorldDepthOffset = KiteComputePOMWorldDepthOffset(
            pomDepth, u_DetailParameters.y, pdoScale, dot(normalize(input.NormalWS), V), worldPerUV);
    }
    outViewDir = V;

    float viewDepth = -mul(u_View, float4(input.WorldPos, 1.0)).z;
    const bool hasRefractionBackground = (surfaceType == 2 && u_Refraction.w > 0.5 && u_RefractionFrame.z > 0.5);

    KiteSurfaceLightingInput lightInput;
    lightInput.WorldPos = (outWorldDepthOffset > 1e-5) ? (input.WorldPos - V * outWorldDepthOffset) : input.WorldPos;
    lightInput.PositionCS = input.PositionCS;
    lightInput.Normal = N;
    lightInput.ViewDir = V;
    lightInput.Tangent = tangent;
    lightInput.Bitangent = bitangent;
    lightInput.SpecularToggle = u_MaterialSurface.z;
    lightInput.EnvToggle = u_MaterialSurface.w;
    lightInput.ShadowDepth = ddgiCapture ? dot(u_DDGICaptureShadowDepth, float4(input.WorldPos, 1.0)) : viewDepth;
    lightInput.FogViewDepth = viewDepth;
    lightInput.Alpha = albedo.a;
    lightInput.SubsurfaceObjectKey = u_MaterialReserved[2].w;
    lightInput.IsOpaqueSurface = (surfaceType < 2);
    lightInput.IsTransparent = (surfaceType == 2);
    lightInput.IsAdditive = (surfaceType == 3);
    lightInput.ApplyForwardFog = (surfaceType == 2 || surfaceType == 3);
    lightInput.HasRefractionBackdrop = hasRefractionBackground;
    lightInput.LegacyLuxThreshold = false;
#ifdef KITE_INDIRECT_ARENA_FORWARD
    lightInput.LightChannelMask = input.LightChannelMask;
#else
    lightInput.LightChannelMask = (u_MaterialReserved[1].w > 0.5)
        ? asuint(u_MaterialReserved[1].z)
        : 0xFFFFFFFFu;
#endif

    ForwardSurfaceEval eval = KiteEvaluateSurfaceLighting(surface, lightInput);

    if (hasRefractionBackground) {
        eval = KiteEvaluateScreenRefraction(
            eval, input.PositionCS, input.WorldPos, V, N, viewDepth,
            u_RefractionFrame.xy, u_Refraction.x, u_Refraction.y, u_Refraction.z,
            saturate(u_RefractionTint), u_Absorption.rgb, u_Absorption.w);
    }
    return eval;
}

ForwardSurfaceEval EvaluateForwardSurface(PSInput input, bool ddgiCapture = false) {
    float unusedPdo = 0.0;
    float3 unusedV = float3(0.0, 0.0, 1.0);
    return EvaluateForwardSurface(input, ddgiCapture, unusedPdo, unusedV);
}

float KiteComputeForwardPDODepth(PSInput input, float3 V, float worldDepthOffset) {
    if (worldDepthOffset <= 1e-5) {
        return input.PositionCS.z;
    }
    float4 clipPDO = mul(u_ViewProjection, float4(input.WorldPos - V * worldDepthOffset, 1.0));
    float pdoDepthZO = (clipPDO.w > 1e-6) ? saturate(clipPDO.z / clipPDO.w) : input.PositionCS.z;
    return min(input.PositionCS.z, pdoDepthZO);
}

#ifdef KITE_ENABLE_POM_PDO
struct ForwardPDOColorOutput {
    float4 Color : SV_Target0;
    float Depth : SV_DepthLessEqual;
};
struct ForwardPDOReflectionOutput {
    float4 Color : SV_Target0;
    float4 Environment : SV_Target1;
    float4 Response : SV_Target2;
    float Depth : SV_DepthLessEqual;
};
struct ForwardPDOSubsurfaceOutput {
    float4 Color : SV_Target0;
    float4 SubsurfaceDiffuse : SV_Target1;
    float4 SubsurfaceControl : SV_Target2;
    float4 SubsurfaceCrisp : SV_Target3;
    float Depth : SV_DepthLessEqual;
};
struct ForwardPDOReflectionSubsurfaceOutput {
    float4 Color : SV_Target0;
    float4 Environment : SV_Target1;
    float4 Response : SV_Target2;
    float4 SubsurfaceDiffuse : SV_Target3;
    float4 SubsurfaceControl : SV_Target4;
    float4 SubsurfaceCrisp : SV_Target5;
    float Depth : SV_DepthLessEqual;
};

ForwardPDOColorOutput PSMain(PSInput input) {
    float pdo = 0.0; float3 V = float3(0.0, 0.0, 1.0);
    ForwardSurfaceEval eval = EvaluateForwardSurface(input, false, pdo, V);
    ForwardPDOColorOutput outPdo;
    outPdo.Color = eval.Color;
    outPdo.Depth = KiteComputeForwardPDODepth(input, V, pdo);
    return outPdo;
}
ForwardPDOReflectionOutput PSReflectionMain(PSInput input) {
    float pdo = 0.0; float3 V = float3(0.0, 0.0, 1.0);
    ForwardSurfaceEval eval = EvaluateForwardSurface(input, false, pdo, V);
    ReflectionSurfaceOutput r = MakeMaterialReflectionSurfaceOutput(eval.Color, eval.Environment, eval.Response, eval.Roughness, eval.ReflectionEnabled);
    ForwardPDOReflectionOutput outPdo;
    outPdo.Color = r.Color;
    outPdo.Environment = r.Environment;
    outPdo.Response = r.Response;
    outPdo.Depth = KiteComputeForwardPDODepth(input, V, pdo);
    return outPdo;
}
ForwardPDOSubsurfaceOutput PSSSSMain(PSInput input) {
    float pdo = 0.0; float3 V = float3(0.0, 0.0, 1.0);
    ForwardSurfaceEval eval = EvaluateForwardSurface(input, false, pdo, V);
    SubsurfaceSurfaceOutput s = MakeSubsurfaceSurfaceOutput(eval.Color, eval.DiffuseSSS, eval.ControlSSS,
        eval.CrispSpecularAndEmissive, u_MaterialReserved[2].w);
    ForwardPDOSubsurfaceOutput outPdo;
    outPdo.Color = s.Color;
    outPdo.SubsurfaceDiffuse = s.SubsurfaceDiffuse;
    outPdo.SubsurfaceControl = s.SubsurfaceControl;
    outPdo.SubsurfaceCrisp = s.SubsurfaceCrisp;
    outPdo.Depth = KiteComputeForwardPDODepth(input, V, pdo);
    return outPdo;
}
ForwardPDOReflectionSubsurfaceOutput PSReflectionSSSMain(PSInput input) {
    float pdo = 0.0; float3 V = float3(0.0, 0.0, 1.0);
    ForwardSurfaceEval eval = EvaluateForwardSurface(input, false, pdo, V);
    ReflectionSubsurfaceSurfaceOutput rs = MakeReflectionSubsurfaceSurfaceOutput(eval.Color, eval.Environment, eval.Response, eval.Roughness,
        eval.ReflectionEnabled, eval.DiffuseSSS, eval.ControlSSS, eval.CrispSpecularAndEmissive, u_MaterialReserved[2].w);
    ForwardPDOReflectionSubsurfaceOutput outPdo;
    outPdo.Color = rs.Color;
    outPdo.Environment = rs.Environment;
    outPdo.Response = rs.Response;
    outPdo.SubsurfaceDiffuse = rs.SubsurfaceDiffuse;
    outPdo.SubsurfaceControl = rs.SubsurfaceControl;
    outPdo.SubsurfaceCrisp = rs.SubsurfaceCrisp;
    outPdo.Depth = KiteComputeForwardPDODepth(input, V, pdo);
    return outPdo;
}
#else
float4 PSMain(PSInput input) : SV_Target0 { return EvaluateForwardSurface(input).Color; }
ReflectionSurfaceOutput PSReflectionMain(PSInput input) {
    ForwardSurfaceEval eval = EvaluateForwardSurface(input);
    return MakeMaterialReflectionSurfaceOutput(eval.Color, eval.Environment, eval.Response, eval.Roughness, eval.ReflectionEnabled);
}
SubsurfaceSurfaceOutput PSSSSMain(PSInput input) {
    ForwardSurfaceEval eval = EvaluateForwardSurface(input);
    return MakeSubsurfaceSurfaceOutput(eval.Color, eval.DiffuseSSS, eval.ControlSSS,
        eval.CrispSpecularAndEmissive, u_MaterialReserved[2].w);
}
ReflectionSubsurfaceSurfaceOutput PSReflectionSSSMain(PSInput input) {
    ForwardSurfaceEval eval = EvaluateForwardSurface(input);
    return MakeReflectionSubsurfaceSurfaceOutput(eval.Color, eval.Environment, eval.Response, eval.Roughness,
        eval.ReflectionEnabled, eval.DiffuseSSS, eval.ControlSSS, eval.CrispSpecularAndEmissive, u_MaterialReserved[2].w);
}
#endif
float4 PSDDGICapture(PSInput input, bool isFrontFace : SV_IsFrontFace) : SV_Target0 {
    const bool cutout = (int)(u_SurfaceType + 0.5) == 1;
    if (!isFrontFace && !cutout) return 0.0;
    // Cutout discard must run for both sides before a fragment can write probe depth.
    const float3 radiance = EvaluateForwardSurface(input, true).Color.rgb;
    return isFrontFace ? float4(radiance, 1.0) : 0.0;
}

struct Stage1ReceiverOutput {
    float4 GeometricNormal : SV_Target0;
    uint   LayerMask       : SV_Target1;
};

Stage1ReceiverOutput PSReceiverPrepMain(PSInput input) {
    KiteApplyLODDither(input.PositionCS.xy, u_MaterialReserved[0]);

#ifdef KITE_INDIRECT_ARENA_FORWARD
    const GPUInstanceData fInst = g_ForwardInstances[input.InstanceIndex];
    if ((fInst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_INSTANCED_FOLIAGE) != 0u) {
        const GPUFoliageInstanceMeta fmeta = g_ForwardFoliageMeta[input.InstanceIndex];
        if ((fmeta.FoliageFlags & KITE_GPU_FOLIAGE_META_FLAG_ACTIVE) != 0u &&
            fmeta.CullDistance > 0.0 && fmeta.DitherTransitionWidth > 1e-3) {
            const float camDist = length(fInst.WorldBoundsSphere.xyz - u_CameraPosition.xyz);
            const float fadeCov = KiteEvaluateFoliageDitherCrossFade(
                camDist, fmeta.CullDistance - 0.5 * fmeta.DitherTransitionWidth,
                fmeta.DitherTransitionWidth, true);
            if (KiteShouldDiscardFoliageDither(uint2(input.PositionCS.xy), fadeCov)) {
                discard;
            }
        }
    }
    const GPUForwardIndirectMaterial fwdMat = g_ForwardIndirectMaterials[input.InstanceIndex];
    const float4 colorPrimary   = fwdMat.ColorPrimary;
    const float4 colorSecondary = fwdMat.ColorSecondary;
    const float4 matExtra       = fwdMat.MaterialExtra;
    const float tileScale = max(0.01, fwdMat.Params.x);
    const int shadingMode = (int)fwdMat.Params.y;
    const uint receiverMask = input.ReceiverMask;
#else
    const float4 colorPrimary   = u_ColorPrimary;
    const float4 colorSecondary = u_ColorSecondary;
    const float4 matExtra       = u_MaterialExtra;
    const float tileScale = max(0.01, u_Params.x);
    const int shadingMode = (int)u_Params.y;
    const uint receiverMask = asuint(u_MaterialReserved[1].x);
#endif

    const int surfaceType = (int)(matExtra.w + 0.5);
    if (surfaceType == 1) {
        float2 uv = float2(0.0, 0.0);
        float4 albedo = EvaluateForwardBaseAlbedo(input, colorPrimary, colorSecondary, tileScale, shadingMode, matExtra, uv);
        if (albedo.a < saturate(matExtra.z)) {
            discard;
        }
    }

    float3 geomN = dot(input.NormalWS, input.NormalWS) > 1e-12
        ? normalize(input.NormalWS)
        : float3(0.0, 1.0, 0.0);

#ifdef KITE_INDIRECT_ARENA_FORWARD
    float receiverClass = 1.0;
#else
    float receiverClass = (u_MaterialReserved[1].y > 1.5) ? 2.0 : 1.0;
#endif

    Stage1ReceiverOutput outPrep;
    outPrep.GeometricNormal = float4(geomN, receiverClass);
    outPrep.LayerMask = receiverMask;
    return outPrep;
}

void PSDepthOnlyMain(PSInput input) {
    KiteApplyLODDither(input.PositionCS.xy, u_MaterialReserved[0]);

#ifdef KITE_INDIRECT_ARENA_FORWARD
    const GPUInstanceData fInst = g_ForwardInstances[input.InstanceIndex];
    if ((fInst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_INSTANCED_FOLIAGE) != 0u) {
        const GPUFoliageInstanceMeta fmeta = g_ForwardFoliageMeta[input.InstanceIndex];
        if ((fmeta.FoliageFlags & KITE_GPU_FOLIAGE_META_FLAG_ACTIVE) != 0u &&
            fmeta.CullDistance > 0.0 && fmeta.DitherTransitionWidth > 1e-3) {
            const float camDist = length(fInst.WorldBoundsSphere.xyz - u_CameraPosition.xyz);
            const float fadeCov = KiteEvaluateFoliageDitherCrossFade(
                camDist, fmeta.CullDistance - 0.5 * fmeta.DitherTransitionWidth,
                fmeta.DitherTransitionWidth, true);
            if (KiteShouldDiscardFoliageDither(uint2(input.PositionCS.xy), fadeCov)) {
                discard;
            }
        }
    }
    const GPUForwardIndirectMaterial fwdMat = g_ForwardIndirectMaterials[input.InstanceIndex];
    const float4 colorPrimary   = fwdMat.ColorPrimary;
    const float4 colorSecondary = fwdMat.ColorSecondary;
    const float4 matExtra       = fwdMat.MaterialExtra;
    const float tileScale = max(0.01, fwdMat.Params.x);
    const int shadingMode = (int)fwdMat.Params.y;
#else
    const float4 colorPrimary   = u_ColorPrimary;
    const float4 colorSecondary = u_ColorSecondary;
    const float4 matExtra       = u_MaterialExtra;
    const float tileScale = max(0.01, u_Params.x);
    const int shadingMode = (int)u_Params.y;
#endif

    const int surfaceType = (int)(matExtra.w + 0.5);
    if (surfaceType == 1) {
        float2 uv = float2(0.0, 0.0);
        float4 albedo = EvaluateForwardBaseAlbedo(input, colorPrimary, colorSecondary, tileScale, shadingMode, matExtra, uv);
        if (albedo.a < saturate(matExtra.z)) {
            discard;
        }
    }
}
