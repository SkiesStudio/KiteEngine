#define AXLE_FORWARD_LOCAL_SHADOWS 1
#define AXLE_FORWARD_ENVIRONMENT_IBL 1
#include "Occlusion.hlsli"
#define AXLE_FROXEL_CONSTANTS_REGISTER b7
#include "FroxelFogCommon.hlsli"
// =============================================================================
// ForwardPBR.hlsl - Unified D3D12 (DXIL) & Vulkan 1.3 (SPIR-V) PBR Forward+ Pipeline
// Standardized HLSL 2021 Codebase for AxleEngine Multi-Backend 3D Viewport Renderer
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
    uint4 u_MaterialFlags;     // texture mask, authored material, reserved, reserved
    float4 u_DetailUV;
    float4 u_DetailParameters;
    float4 u_Refraction;
    float4 u_RefractionTint;
    float4 u_RefractionFrame;
    float4 u_Sheen;            // rgb: sheen color, w: sheen roughness (>= 0 enabled)
    float4 u_Subsurface;       // rgb: subsurface color, w: scatter radius / scale (> 0 enabled)
    float4 u_Absorption;       // rgb: Beer-Lambert absorption coeff, w: Cauchy dispersion
    float4 u_MaterialReserved[4];
};
bool HasMaterialMap(uint slot) { return (u_MaterialFlags.x & (1u << slot)) != 0; }

cbuffer BatchInstanceConstants : register(b9, space0) {
    float4x4 u_InstanceModels[64];
    uint4    u_BatchInfo; // x = instanceCount (0 = single-draw u_Model, >0 = instanced transform lookup)
};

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
    RectLightData       u_RectLights[2];      // 2 * 64 = 128 bytes tail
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

Texture3D<float4> u_FroxelIntegrated : register(t0, space5);
Texture3D<float4> u_FroxelMedia      : register(t1, space5);

float4 ForwardFogAt(float2 uv, float viewDepth) {
    return EvaluateFroxelFogSample(u_FroxelIntegrated, u_FroxelMedia, u_ScreenSampler,
        uv, viewDepth, u_FogInvView, u_FogInvProjection, u_FogParams, u_FogGridParams, u_FogDepthParams);
}

float3 RefractedBackground(float3 background, float2 uv, float viewDepth, float4 frontFog) {
    if (u_FogParams.x <= 0.0) return background;
    // The copy contains the full fogged ray. Remove its near segment so the
    // material tints only transmitted light, then use the actual foreground ray.
    float4 sampledFront = ForwardFogAt(uv, viewDepth);
    if (sampledFront.a <= 1e-4) return float3(0.0, 0.0, 0.0);
    return max(background - sampledFront.rgb, 0.0) * (frontFog.a / sampledFront.a);
}

float NearestRefractedDepth(float2 uv) {
    uint2 size;
    u_OpaqueSceneDepth.GetDimensions(size.x, size.y);
    float2 footprint = uv * float2(size) - 0.5;
    int2 first = int2(floor(footprint));
    // Test every contributing color tap. Filtering depth can hide a foreground silhouette.
    int2 last = first + int2(frac(footprint) > 0.0);
    int2 limit = int2(size) - 1;
    first = clamp(first, 0, limit);
    last = clamp(last, 0, limit);
    float top = min(u_OpaqueSceneDepth.Load(int3(first, 0)),
                    u_OpaqueSceneDepth.Load(int3(last.x, first.y, 0)));
    float bottom = min(u_OpaqueSceneDepth.Load(int3(first.x, last.y, 0)),
                       u_OpaqueSceneDepth.Load(int3(last, 0)));
    return min(top, bottom);
}

float2 RefractionFilterStep(float2 gradient, float2 screenSize) {
    float lengthInTexels = length(gradient * screenSize);
    // Reconstruct subpixel edges from the single-sample source even where
    // refraction magnifies it. Bound the search near grazing and screen edges.
    return gradient * (0.25 * clamp(lengthInTexels, 2.5, 6.0) / max(lengthInTexels, 1e-4));
}

struct RefractionFootprint {
    float2 Center;
    float2 StepX;
    float2 StepY;
};

RefractionFootprint MakeRefractionFootprint(float2 uv, float2 screenSize) {
    RefractionFootprint footprint;
    footprint.Center = uv;
    footprint.StepX = RefractionFilterStep(ddx_fine(uv), screenSize);
    footprint.StepY = RefractionFilterStep(ddy_fine(uv), screenSize);
    return footprint;
}

struct RefractionSampling {
    float2 HalfPixel;
    float ForegroundDepth;
    float ViewDepth;
    float4 FrontFog;
    bool Filter;
};

float4 ReadRefractionTap(float2 uv, RefractionSampling sampling) {
    float4 tap = u_OpaqueSceneColor.SampleLevel(u_ScreenSampler, uv, 0.0);
    tap.rgb = RefractedBackground(tap.rgb, uv, sampling.ViewDepth, sampling.FrontFog);
    return tap;
}

float4 FilterRefractedRay(RefractionFootprint footprint, RefractionSampling sampling) {
    float4 center = ReadRefractionTap(footprint.Center, sampling);
    if (!sampling.Filter || center.a <= 0.001) return center;

    // Filter each ray over the output pixel's projected footprint. Keep the
    // central contribution and reject taps that include opaque foreground.
    float3 color = center.rgb;
    float weight = 1.0;
    [unroll] for (int y = -1; y <= 1; y += 2) {
        [unroll] for (int x = -1; x <= 1; x += 2) {
            float2 uv = clamp(footprint.Center + x * footprint.StepX + y * footprint.StepY,
                              sampling.HalfPixel, 1.0 - sampling.HalfPixel);
            if (NearestRefractedDepth(uv) >= sampling.ForegroundDepth) {
                float4 tap = ReadRefractionTap(uv, sampling);
                if (tap.a > 0.001) {
                    color += tap.rgb;
                    weight += 1.0;
                }
            }
        }
    }
    return float4(color / weight, center.a);
}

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
    float4 PositionCS  : SV_Position;
    float3 WorldPos    : POSITION;
    float3 NormalWS    : NORMAL;
    float4 TangentWS   : TANGENT;
    float2 TexCoord    : TEXCOORD0;
    float4 VertexColor : COLOR0;
    float3 LocalPos    : TEXCOORD1;
};

// =============================================================================
// VERTEX SHADER ENTRY POINT
// =============================================================================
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

// =============================================================================
// PHYSICALLY BASED RENDERING (PBR) SHARED LIGHTING KERNEL
// =============================================================================
#include "PBRCommon.hlsli"
#include "ProceduralChecker.hlsli"
#define AXLE_FOG_SAMPLER u_ScreenSampler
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

ForwardSurfaceEval EvaluateForwardSurface(PSInput input, bool ddgiCapture = false) {
    // 1. Unpack Shading Controls from Object Push Constants
    float tileScale = max(0.01, u_Params.x);
    int shadingMode = (int)u_Params.y;
    float roughness = clamp(u_Params.z, 0.04, 1.0);
    float metallic  = clamp(u_Params.w, 0.0, 1.0);

    // 2. BaseColor / Albedo & Material Property Evaluation
    float4 albedo = u_ColorPrimary;
    float ao = 1.0;
    float3 emissive = float3(0.0, 0.0, 0.0);

    if (shadingMode == 0) {
        // Mode 0: Procedural World XZ Caro / Checkerboard Pattern (Matches OpenGL Floor)
        float2 coord = input.WorldPos.xz * tileScale;
        float pattern = u_ColorPrimary.a == u_ColorSecondary.a ? FilterWorldChecker(coord)
            : glsl_mod(dot(floor(coord), float2(1.0, 1.0)), 2.0);
        albedo = lerp(u_ColorPrimary, u_ColorSecondary, pattern);
    } else if (shadingMode == 1) {
        // Mode 1: Local 3D Caro / Checkerboard Pattern (Matches OpenGL 3D Mesh default)
        float3 coord = (input.LocalPos + 0.5) * tileScale + 0.0001;
        float pattern = u_ColorPrimary.a == u_ColorSecondary.a ? FilterLocalChecker(coord)
            : glsl_mod(dot(floor(coord), float3(1.0, 1.0, 1.0)), 2.0);
        albedo = lerp(u_ColorPrimary, u_ColorSecondary, pattern);
    } else if (shadingMode == 2) {
        // Mode 2: Spherical Caro Pattern (Matches OpenGL Spheres)
        float3 nLocal = normalize(input.LocalPos);
        float uSph = atan2(nLocal.z, nLocal.x) / (2.0 * PI) + 0.5;
        float vSph = asin(clamp(nLocal.y, -1.0, 1.0)) / PI + 0.5;
        float2 coord = floor(float2(uSph * tileScale, vSph * (tileScale * 0.5)));
        float pattern = glsl_mod(coord.x + coord.y, 2.0);
        albedo = lerp(u_ColorPrimary, u_ColorSecondary, pattern);
    } else if (shadingMode == 3) {
        // Mode 3: Solid Color / Solid PBR Material (Matches OpenGL PatternMode 3)
        albedo = u_ColorPrimary;
        if (u_ColorSecondary.w > 0.0) {
            emissive = u_ColorSecondary.rgb * u_ColorSecondary.w;
        }
    } else if (shadingMode == 4) {
        // Mode 4: Splatmap Terrain Heightfield (Blended with Vertex Color)
        albedo = u_ColorPrimary * input.VertexColor;
    } else if (shadingMode == 5) {
        // Mode 5: Textured PBR Material (Separate Maps: Albedo, Roughness, Metallic, AO)
        float2 uv = (u_MaterialFlags.y != 0 ? input.TexCoord * u_MaterialUV.xy + u_MaterialUV.zw : input.TexCoord * tileScale + u_UVOffset);
        float4 albedoSample = (HasMaterialMap(0) ? u_AlbedoMap.Sample(u_Sampler, uv) : float4(1, 1, 1, 1));
        albedo = albedoSample * u_ColorPrimary;

        roughness = (HasMaterialMap(2) ? u_RoughnessMap.Sample(u_Sampler, uv).r : 1.0) * roughness;
        roughness = clamp(roughness, 0.04, 1.0);

        metallic = (HasMaterialMap(3) ? u_MetallicMap.Sample(u_Sampler, uv).r : 1.0) * metallic;
        metallic = clamp(metallic, 0.0, 1.0);

        ao = (HasMaterialMap(4) ? u_AOMap.Sample(u_Sampler, uv).r : 1.0);
        float3 emissiveSample = (HasMaterialMap(5) ? u_EmissiveMap.Sample(u_Sampler, uv).rgb : float3(1, 1, 1));
        emissive = emissiveSample * u_ColorSecondary.rgb * max(0.0, u_ColorSecondary.w);
    } else if (shadingMode == 6) {
        // Mode 6: Packed ORM Textured PBR (R: Occlusion, G: Roughness, B: Metallic)
        float2 uv = (u_MaterialFlags.y != 0 ? input.TexCoord * u_MaterialUV.xy + u_MaterialUV.zw : input.TexCoord * tileScale + u_UVOffset);
        float4 albedoSample = (HasMaterialMap(0) ? u_AlbedoMap.Sample(u_Sampler, uv) : float4(1, 1, 1, 1));
        albedo = albedoSample * u_ColorPrimary;

        // Sample Packed ORM from slot t2 (u_RoughnessMap)
        float3 orm = HasMaterialMap(2) ? u_RoughnessMap.Sample(u_Sampler, uv).rgb : float3(1, 1, 1);
        ao = orm.r;
        roughness = clamp(orm.g * roughness, 0.04, 1.0);
        metallic = clamp(orm.b * metallic, 0.0, 1.0);

        float3 emissiveSample = (HasMaterialMap(5) ? u_EmissiveMap.Sample(u_Sampler, uv).rgb : float3(1, 1, 1));
        emissive = emissiveSample * u_ColorSecondary.rgb * max(0.0, u_ColorSecondary.w);
    }

    float4 coatAnisotropy=u_CoatAnisotropy;
    if (HasMaterialMap(6)) {
        float2 coatUV=input.TexCoord*u_MaterialUV.xy+u_MaterialUV.zw;
        float2 coatMap=u_ClearcoatMap.Sample(u_Sampler,coatUV).rg;
        coatAnisotropy.x*=saturate(coatMap.r);
        coatAnisotropy.y*=1.0-saturate(coatMap.g); // Godot-compatible green glossiness.
    }

    // Cutout alpha test (SurfaceType == 1): discard fragment if alpha < cutoff
    int surfaceType = (int)(u_SurfaceType + 0.5);
    float alphaCutoff = saturate(u_AlphaCutoff);
    ao = lerp(1.0, ao, saturate(u_MaterialSurface.y));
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
        float2 uv=input.TexCoord*u_MaterialUV.xy+u_MaterialUV.zw;
        float3 baseNormal=float3(0,0,1);
        if (HasMaterialMap(1)) baseNormal=DecodeMaterialNormal(u_NormalMap.Sample(u_Sampler,uv).rg,u_MaterialSurface.x);
        if (HasMaterialMap(8)) {
            float2 detailUV=input.TexCoord*u_DetailUV.xy+u_DetailUV.zw;
            float mask=HasMaterialMap(9)?u_DetailMaskMap.Sample(u_Sampler,detailUV).r:1.0;
            float3 detail=DecodeMaterialNormal(u_DetailNormalMap.Sample(u_Sampler,detailUV).rg,u_DetailParameters.x*saturate(mask));
            // Reoriented normal mapping: either flat input preserves the other layer.
            float3 t=baseNormal+float3(0,0,1);
            float3 u=detail*float3(-1,-1,1);
            baseNormal=normalize(t*dot(t,u)/max(t.z,1e-5)-u);
        }
        N=normalize(mul(baseNormal,float3x3(T,B,N)));
    }

    // 4. View Vector
    float3 camPos = (length(u_CameraPosition.xyz) > 0.001) ? u_CameraPosition.xyz : float3(0.0, 5.0, 10.0);
    float3 V = normalize(camPos - input.WorldPos);
    if (dot(N, V) < 0.0) {
        N = -N;
    }
    float NdotV = max(dot(N, V), 0.001);

    float3 tangent = input.TangentWS.xyz - N * dot(N, input.TangentWS.xyz);
    if (dot(tangent, tangent) < 1e-8) tangent = cross(abs(N.y) < 0.99 ? float3(0,1,0) : float3(1,0,0), N);
    tangent = normalize(tangent);
    float3 bitangent = normalize(cross(N, tangent)) * (input.TangentWS.w < 0.0 ? -1.0 : 1.0);
    float sn, cs;
    sincos(coatAnisotropy.w * 2.0 * PI, sn, cs);
    if (HasMaterialMap(7)) {
        float2 flowUV=input.TexCoord*u_MaterialUV.xy+u_MaterialUV.zw;
        float4 flowMap=u_AnisotropyFlowMap.Sample(u_Sampler,flowUV);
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

    float viewDepth = -mul(u_View, float4(input.WorldPos, 1.0)).z;
    const bool hasRefractionBackground = (surfaceType == 2 && u_Refraction.w > 0.5 && u_RefractionFrame.z > 0.5);

    AxleSurfaceLightingInput lightInput;
    lightInput.WorldPos = input.WorldPos;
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

    ForwardSurfaceEval eval = AxleEvaluateSurfaceLighting(surface, lightInput);

    if (hasRefractionBackground) {
        float3 color = eval.Color.rgb;
        float4 fogSample = float4(0.0, 0.0, 0.0, 1.0);
        if (u_FogParams.x > 0.0) {
            fogSample = ForwardFogAt(input.PositionCS.xy * u_FogScreenSize.zw, viewDepth);
        }
        float2 screenUV = input.PositionCS.xy / u_RefractionFrame.xy;
        float thickness = clamp(u_Refraction.z, 0.0, 100.0);
        float4 startClip = mul(u_ViewProjection, float4(input.WorldPos, 1.0));
        float2 halfPixel = 0.5 / u_RefractionFrame.xy;
        float3 cauchyIOR = EvaluateCauchyIORs(u_Refraction.y, u_Absorption.w);

        RefractionSampling sampling;
        sampling.HalfPixel = halfPixel;
        sampling.ForegroundDepth = input.PositionCS.z - 1e-5;
        sampling.ViewDepth = viewDepth;
        sampling.FrontFog = fogSample;
        sampling.Filter = thickness > 0.0 && u_Refraction.x > 0.0 && cauchyIOR.y > 1.001;
        float2 uvG = ProjectSnellRefractedUV(V, N, cauchyIOR.y, thickness, u_Refraction.x, input.WorldPos, u_ViewProjection, startClip, screenUV, halfPixel);
        RefractionFootprint greenRay = MakeRefractionFootprint(uvG, u_RefractionFrame.xy);
        float4 background = NearestRefractedDepth(uvG) < sampling.ForegroundDepth
            ? ReadRefractionTap(screenUV, sampling) : FilterRefractedRay(greenRay, sampling);

        float3 transmitted = background.rgb;
        if (u_Absorption.w > 0.001 && cauchyIOR.y > 1.001) {
            float2 uvR = ProjectSnellRefractedUV(V, N, cauchyIOR.x, thickness, u_Refraction.x, input.WorldPos, u_ViewProjection, startClip, screenUV, halfPixel);
            float2 uvB = ProjectSnellRefractedUV(V, N, cauchyIOR.z, thickness, u_Refraction.x, input.WorldPos, u_ViewProjection, startClip, screenUV, halfPixel);
            RefractionFootprint redRay = MakeRefractionFootprint(uvR, u_RefractionFrame.xy);
            RefractionFootprint blueRay = MakeRefractionFootprint(uvB, u_RefractionFrame.xy);
            if (NearestRefractedDepth(uvR) >= sampling.ForegroundDepth)
                transmitted.r = FilterRefractedRay(redRay, sampling).r;
            if (NearestRefractedDepth(uvB) >= sampling.ForegroundDepth)
                transmitted.b = FilterRefractedRay(blueRay, sampling).b;
        }

        // Transparent editor clear has no rendered backdrop to refract.
        if (background.a > 0.001) {
            float f0 = (cauchyIOR.y - 1.0) / (cauchyIOR.y + 1.0);
            float fresnel = f0 * f0 + (1.0 - f0 * f0) * pow(1.0 - NdotV, 5.0);
            if (u_CameraPosition.w <= 0.0) {
                transmitted = pow(max(transmitted, 0.0), 2.2);
                color = pow(max(color, 0.0), 2.2);
            }
            // Apply linear Beer-Lambert absorption using Snell optical path policy.
            float3 transmittance = EvaluateBeerLambertTransmittance(u_Absorption.rgb, thickness, NdotV, cauchyIOR.y);
            transmitted *= transmittance;
            color = clamp(fogSample.rgb + transmitted * u_RefractionTint.rgb * (1.0 - fresnel) +
                color * fogSample.a * fresnel, 0.0, 65000.0);
            if (u_CameraPosition.w <= 0.0) color = pow(max(color, 0.0), 1.0 / 2.2);
            return MakeForwardSurfaceEval(float4(color, 1.0), 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, color);
        }
        if (u_FogParams.x > 0.0) {
            color = clamp(color * fogSample.a + fogSample.rgb, 0.0, 65000.0);
            eval.Color.rgb = color;
        }
    }
    return eval;
}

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
float4 PSDDGICapture(PSInput input, bool isFrontFace : SV_IsFrontFace) : SV_Target0 {
    const bool cutout = (int)(u_SurfaceType + 0.5) == 1;
    if (!isFrontFace && !cutout) return 0.0;
    // Cutout discard must run for both sides before a fragment can write probe depth.
    const float3 radiance = EvaluateForwardSurface(input, true).Color.rgb;
    return isFrontFace ? float4(radiance, 1.0) : 0.0;
}
