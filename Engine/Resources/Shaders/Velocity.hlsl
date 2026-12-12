// =============================================================================
// Velocity.hlsl - Screen-Space Camera & Object Motion Vector Pass (M15-U8-C)
// Unified HLSL 2021 for D3D12 (DXIL 6.0) & Vulkan 1.3 (SPIR-V)
//
// Outputs RG16_FLOAT UV velocity: velocity = currUV - prevUV
// so history sampling computes: prevUV = currUV - velocity.
// Jitter is included in SV_Position (matching Opaque depth buffer), while
// velocity uses UNJITTERED current & previous ViewProjection matrices so
// Static geometry under sub-pixel jitter produces exact (0, 0) velocity.
// =============================================================================

#include "KiteDepthCommon.hlsli"

#if defined(__spirv__)
struct ObjectVelocityConstants_t {
    float4x4 u_CurrModel;
    float4x4 u_PrevModel;
};
[[vk::push_constant]] ObjectVelocityConstants_t VelocityObjectConstants;
#define u_CurrModel (VelocityObjectConstants.u_CurrModel)
#define u_PrevModel (VelocityObjectConstants.u_PrevModel)
#else
cbuffer VelocityObjectConstants : register(b0, space0) {
    float4x4 u_CurrModel;
    float4x4 u_PrevModel;
};
#endif

cbuffer VelocitySceneConstants : register(b1, space0) {
    float4x4 u_CurrJitteredVP;
    float4x4 u_CurrUnjitteredVP;
    float4x4 u_PrevUnjitteredVP;
    float4x4 u_InvCurrUnjitteredVP;
    float4   u_VelocityParams;      // x: historyValid (1/0), y: width, z: height, w: decalCorrCheckEnabled (1/0)
    float4   u_VelocityReserved[15];
};

cbuffer MaterialConstants : register(b3, space0) {
    float4 u_MaterialUV;
    float4 u_MaterialSurface;
    float4 u_CoatAnisotropy;
    uint4  u_MaterialFlags;
    float4 u_DetailUV;
    float4 u_DetailParameters;
    float4 u_Refraction;
    float3 u_RefractionTint;
    uint u_MaterialFidelityParams;
    float4 u_RefractionFrame;
    float4 u_Sheen;
    float4 u_Subsurface;
    float4 u_Absorption;
    float4 u_MaterialReserved[4]; // [2]: (uvOffsetX, uvOffsetY, 0, 0), [3]: (albedoAlpha, alphaCutoff, surfaceType, tileScale)
};

Texture2D u_AlbedoMap : register(t0, space1);
Texture2D<uint> u_CurrDecalCorrespondenceHash : register(t0, space2);
Texture2D<uint> u_PrevDecalCorrespondenceHash : register(t1, space2);
SamplerState u_Sampler : register(s0, space0);

#include "LODDitherCommon.hlsli"

#ifdef KITE_SKINNED_VERTEX
#define KITE_SKIN_CONSTANTS_REGISTER b2
#include "SkinningCommon.hlsli"

struct SkinnedMeshVSInput {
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
#endif

float2 ComputeUVFromClip(float4 clipPos) {
    float2 ndc = clipPos.xy / max(abs(clipPos.w), 1e-6);
    return float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
}

// -----------------------------------------------------------------------------
// Background / Camera-Only Velocity Pass (Far Plane)
// -----------------------------------------------------------------------------
struct BgVSOutput {
    float4 Position : SV_Position;
    float2 TexCoord : TEXCOORD0;
};

BgVSOutput VSBackground(uint vertexID : SV_VertexID) {
    BgVSOutput output;
    output.TexCoord = float2((vertexID << 1) & 2, vertexID & 2);
    output.Position = float4(output.TexCoord * float2(2.0, -2.0) + float2(-1.0, 1.0), KiteFarDepth, 1.0);
    return output;
}

struct VelocityOutput {
    float2 Velocity : SV_Target0;
    float PreviousDepth : SV_Target1;
};

VelocityOutput MakeVelocity(float2 velocity, float previousDepth) {
    VelocityOutput output;
    output.Velocity = velocity;
    output.PreviousDepth = previousDepth;
    return output;
}

VelocityOutput PSBackground(BgVSOutput input) {
    if (u_VelocityParams.x < 0.5) {
        return MakeVelocity(float2(0.0, 0.0), -1.0);
    }
    float2 ndc = float2(input.TexCoord.x * 2.0 - 1.0, 1.0 - input.TexCoord.y * 2.0);
    float4 worldH = mul(u_InvCurrUnjitteredVP, float4(ndc, KiteFarDepth, 1.0));
    if (abs(worldH.w) < 1e-7) {
        return MakeVelocity(float2(0.0, 0.0), -1.0);
    }
    float3 worldPos = worldH.xyz / worldH.w;
    float4 prevClip = mul(u_PrevUnjitteredVP, float4(worldPos, 1.0));
    if (prevClip.w <= 1e-6) {
        return MakeVelocity(float2(0.0, 0.0), -1.0);
    }
    float2 prevUV = ComputeUVFromClip(prevClip);
    float2 velocity = input.TexCoord - prevUV;
    if (!all(isfinite(velocity))) return MakeVelocity(float2(0.0, 0.0), -1.0);
    return MakeVelocity(velocity, KiteFarDepth);
}

// -----------------------------------------------------------------------------
// Per-Object Opaque & Cutout Velocity Pass
// -----------------------------------------------------------------------------
struct MeshVSInput {
    float3 Position   : POSITION;
    float3 Normal     : NORMAL;
    float4 Tangent    : TANGENT;
    float2 TexCoord   : TEXCOORD0;
    float4 Color      : COLOR0;
};

struct MeshVSOutput {
    float4 PositionCS  : SV_Position;
    float4 CurrClipPos : TEXCOORD0;
    float4 PrevClipPos : TEXCOORD1;
    float2 TexCoord    : TEXCOORD2;
};

MeshVSOutput VSMesh(MeshVSInput input) {
    MeshVSOutput output;
    float4 currWorldPos = mul(u_CurrModel, float4(input.Position, 1.0));
    float4 prevWorldPos = mul(u_PrevModel, float4(input.Position, 1.0));
    output.PositionCS  = mul(u_CurrJitteredVP, currWorldPos);
    output.CurrClipPos = mul(u_CurrUnjitteredVP, currWorldPos);
    output.PrevClipPos = mul(u_PrevUnjitteredVP, prevWorldPos);
    output.TexCoord    = input.TexCoord;
    return output;
}

#ifdef KITE_SKINNED_VERTEX
MeshVSOutput VSMeshSkinned(SkinnedMeshVSInput input) {
    MeshVSOutput output;
    float3 currLocalPos = input.Position;
    KiteApplyMorphPosition(input.MorphAux, false, currLocalPos);
    float3 currSkinnedPos = KiteSkinPosition(u_SkinCurrPaletteOffset, currLocalPos, input.JointIndices, input.JointWeights);
    float3 prevSkinnedPos = currSkinnedPos;
    const bool hasBoneMotion = (u_SkinFlags & 1u) != 0u;
    const bool hasMorphMotion = (u_SkinFlags & 8u) != 0u;
    if (hasBoneMotion || hasMorphMotion) {
        float3 prevLocalPos = input.Position;
        if (hasMorphMotion) {
            KiteApplyMorphPosition(input.MorphAux, true, prevLocalPos);
        } else {
            prevLocalPos = currLocalPos;
        }
        const uint prevPaletteOffset = hasBoneMotion ? u_SkinPrevPaletteOffset : u_SkinCurrPaletteOffset;
        prevSkinnedPos = KiteSkinPosition(prevPaletteOffset, prevLocalPos, input.JointIndices, input.JointWeights);
    }
    float4 currWorldPos = mul(u_CurrModel, float4(currSkinnedPos, 1.0));
    float4 prevWorldPos = mul(u_PrevModel, float4(prevSkinnedPos, 1.0));
    output.PositionCS  = mul(u_CurrJitteredVP, currWorldPos);
    output.CurrClipPos = mul(u_CurrUnjitteredVP, currWorldPos);
    output.PrevClipPos = mul(u_PrevUnjitteredVP, prevWorldPos);
    output.TexCoord    = input.TexCoord;
    return output;
}
#endif

#ifdef KITE_PARTICLE_MESH_VERTEX
#define KITE_VFX_DRAW_CONSTANTS_REGISTER b11
#include "VFXVertexPullCommon.hlsli"

MeshVSOutput VSMeshParticle(MeshVSInput input, uint instanceID : SV_InstanceID) {
    MeshVSOutput output;
    uint pIdx = g_VFXDrawIndices[u_VFXBaseIndexOffset + instanceID];
    VFXRenderParticle p = g_VFXParticles[u_VFXBaseParticleOffset + pIdx];
    VFXEmitterHeader hdr = g_VFXEmitterHeaders[u_VFXEmitterHeaderIdx];

    float3 currWorld;
    float3 worldNormal;
    float4 worldTangent;
    float3 velWS;
    VFXTransformMeshParticle(p, hdr, input.Position, input.Normal, input.Tangent,
                             currWorld, worldNormal, worldTangent, velWS);

    float2 ageBlend = VFXUnpackHalf2(p.AgeAndSubBlend_Half2);
    float nominalLife = f16tof32((hdr.ModeFlags.w >> 16u) & 0xFFFFu);
    if (nominalLife <= 0.0001) nominalLife = 1.0;
    float ageSeconds = ageBlend.x * nominalLife;

    // Newly birthed particles clamp previous position to current to avoid 1-frame velocity spikes
    float dt = max(0.0, u_VFXFrameDeltaSeconds);
    float3 prevWorld = (ageSeconds <= dt + 1e-6) ? currWorld : (currWorld - velWS * dt);

    output.PositionCS  = mul(u_CurrJitteredVP, float4(currWorld, 1.0));
    output.CurrClipPos = mul(u_CurrUnjitteredVP, float4(currWorld, 1.0));
    output.PrevClipPos = mul(u_PrevUnjitteredVP, float4(prevWorld, 1.0));
    output.TexCoord    = input.TexCoord;
    return output;
}
#endif

float SampleSurfaceAlpha(float2 texCoord) {
    float tileScale = max(0.01, u_MaterialReserved[3].w);
    float2 uv = (u_MaterialFlags.y != 0)
        ? (texCoord * u_MaterialUV.xy + u_MaterialUV.zw)
        : (texCoord * tileScale + u_MaterialReserved[2].xy);
    float texAlpha = ((u_MaterialFlags.x & 1u) != 0) ? u_AlbedoMap.Sample(u_Sampler, uv).a : 1.0;
    return texAlpha * u_MaterialReserved[3].x;
}

VelocityOutput PSMesh(MeshVSOutput input) {
    KiteApplyLODDither(input.PositionCS.xy, u_MaterialReserved[0]);

    int surfaceType = (int)(u_MaterialReserved[3].z + 0.5);
    if (surfaceType == 1) {
        float alpha = SampleSurfaceAlpha(input.TexCoord);
        if (alpha < saturate(u_MaterialReserved[3].y)) {
            discard;
        }
    }

    if (u_VelocityParams.x < 0.5 ||
        input.CurrClipPos.w <= 1e-6 || input.PrevClipPos.w <= 1e-6) {
        return MakeVelocity(float2(0.0, 0.0), -1.0);
    }
    float2 currUV = ComputeUVFromClip(input.CurrClipPos);
    float2 prevUV = ComputeUVFromClip(input.PrevClipPos);
    float2 velocity = currUV - prevUV;
    float previousDepth = input.PrevClipPos.z / input.PrevClipPos.w;
    if (!all(isfinite(velocity)) || !isfinite(previousDepth)) return MakeVelocity(float2(0.0, 0.0), -1.0);

    int2 maxTexSize = max(int2(u_VelocityParams.yz + 0.5), int2(1, 1));
    int2 currPx = clamp(int2(floor(input.PositionCS.xy)), int2(0, 0), maxTexSize - 1);
    float2 currScreenUV = input.PositionCS.xy / float2(maxTexSize);
    int2 prevPx = clamp(int2(floor((currScreenUV - velocity) * float2(maxTexSize))), int2(0, 0), maxTexSize - 1);
    uint currDecalHash = u_CurrDecalCorrespondenceHash.Load(int3(currPx, 0));
    uint prevDecalHash = u_PrevDecalCorrespondenceHash.Load(int3(prevPx, 0));
    if (u_VelocityParams.w > 0.5 && currDecalHash != prevDecalHash) {
        previousDepth = -1.0;
    }
    return MakeVelocity(velocity, previousDepth);
}

// Reactive mask pass (M15-U8-14.1 / 14.2):
// Transparent/Additive surfaces and intense HDR emissives write reactivity into R8_UNORM
// without overwriting opaque object velocity vectors.
float4 PSReactive(MeshVSOutput input) : SV_Target0 {
    KiteApplyLODDither(input.PositionCS.xy, u_MaterialReserved[0]);

    int surfaceType = (int)(u_MaterialReserved[3].z + 0.5);
    float alpha = SampleSurfaceAlpha(input.TexCoord);
    if (surfaceType == 1 && alpha < saturate(u_MaterialReserved[3].y)) {
        discard;
    }
    float ditherReactive = (abs(u_MaterialReserved[0].x) > 0.5) ? 0.55 : 0.0;
    if (surfaceType == 3) {
        return float4(max(0.92, ditherReactive), 0.0, 0.0, 1.0);
    }
    if (surfaceType == 2) {
        return float4(max(clamp(max(alpha, 0.65), 0.35, 0.95), ditherReactive), 0.0, 0.0, 1.0);
    }
    float emissiveStrength = max(u_MaterialReserved[2].z, 0.0);
    float reactive = (emissiveStrength > 1.0) ? clamp((emissiveStrength - 1.0) * 0.25, 0.0, 0.90) : 0.0;
    return float4(max(reactive, ditherReactive), 0.0, 0.0, 1.0);
}
