// =============================================================================
// ObjectID.hlsl - GPU Object ID Picking Shader (HLSL 2021)
// Standardized single-source cross-API shader for KiteEngine
// Compiles to Direct3D 12 DXIL and Vulkan 1.3 SPIR-V via RHIShaderCompiler
// Renders Entity ID (uint) to R32_UINT offscreen render target
// =============================================================================

// -----------------------------------------------------------------------------
// Root Constants (Register b0, Space 0)
// Size: EXACTLY 128 bytes (32 DWORDs)
// In Vulkan (SPIR-V), DXC compiles [[vk::push_constant]] to physical push constant range
// -----------------------------------------------------------------------------
#if defined(__spirv__)
struct ObjectConstants_t {
    float4x4 u_ModelViewProjection; // 64 bytes (Offset 0)
    uint     u_EntityID;            // 4 bytes  (Offset 64)
    uint     u_Flags;               // 4 bytes  (Offset 68: bit0=cutout, bit1=hasAlbedoMap, bit2=authoredUVTransform)
    float    u_AlphaCutoff;         // 4 bytes  (Offset 72)
    float    u_BaseAlpha;           // 4 bytes  (Offset 76)
    float4   u_UVScaleOffset;       // 16 bytes (Offset 80..95)
    float4   u_TileOffset;          // 16 bytes (Offset 96..111: tileScale, 0, uvOffsetX, uvOffsetY)
    float4   u_Reserved;            // 16 bytes (Offset 112..127)
};
[[vk::push_constant]] ObjectConstants_t ObjectConstants;
#define u_ModelViewProjection (ObjectConstants.u_ModelViewProjection)
#define u_EntityID            (ObjectConstants.u_EntityID)
#define u_Flags               (ObjectConstants.u_Flags)
#define u_AlphaCutoff         (ObjectConstants.u_AlphaCutoff)
#define u_BaseAlpha           (ObjectConstants.u_BaseAlpha)
#define u_UVScaleOffset       (ObjectConstants.u_UVScaleOffset)
#define u_TileOffset          (ObjectConstants.u_TileOffset)
#define u_Reserved            (ObjectConstants.u_Reserved)
#else
cbuffer ObjectConstants : register(b0, space0) {
    float4x4 u_ModelViewProjection; // 64 bytes (Offset 0)
    uint     u_EntityID;            // 4 bytes  (Offset 64)
    uint     u_Flags;               // 4 bytes  (Offset 68)
    float    u_AlphaCutoff;         // 4 bytes  (Offset 72)
    float    u_BaseAlpha;           // 4 bytes  (Offset 76)
    float4   u_UVScaleOffset;       // 16 bytes (Offset 80..95)
    float4   u_TileOffset;          // 16 bytes (Offset 96..111)
    float4   u_Reserved;            // 16 bytes (Offset 112..127)
};
#endif

Texture2D u_AlbedoMap : register(t0, space1);
SamplerState u_Sampler : register(s0, space0);

#include "LODDitherCommon.hlsli"

#ifdef KITE_SKINNED_VERTEX
#define KITE_SKIN_CONSTANTS_REGISTER b1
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
#endif

// -----------------------------------------------------------------------------
// Vertex Input: Standard 64-byte RHIVertex3D compatible layout
// -----------------------------------------------------------------------------
struct VSInput {
    float3 Position : POSITION;
    float3 Normal   : NORMAL;
    float4 Tangent  : TANGENT;
    float2 TexCoord : TEXCOORD0;
    float4 Color    : COLOR;
};

struct VSOutput {
    float4 Position : SV_Position;
    float2 TexCoord : TEXCOORD0;
};

// -----------------------------------------------------------------------------
// Vertex Shaders: Transform Static or Skinned Position to Clip-Space
// -----------------------------------------------------------------------------
VSOutput VSMain(VSInput input) {
    VSOutput output;
    output.Position = mul(u_ModelViewProjection, float4(input.Position, 1.0f));
    output.TexCoord = input.TexCoord;
    return output;
}

#ifdef KITE_SKINNED_VERTEX
VSOutput VSMainSkinned(SkinnedVSInput input) {
    VSOutput output;
    float3 localPos = input.Position;
    KiteApplyMorphPosition(input.MorphAux, false, localPos);
    float3 skinnedPos = KiteSkinPosition(u_SkinCurrPaletteOffset, localPos, input.JointIndices, input.JointWeights);
    output.Position = mul(u_ModelViewProjection, float4(skinnedPos, 1.0f));
    output.TexCoord = input.TexCoord;
    return output;
}
#endif

#ifdef KITE_PARTICLE_MESH_VERTEX
#define KITE_VFX_DRAW_CONSTANTS_REGISTER b11
#include "VFXVertexPullCommon.hlsli"

VSOutput VSMainParticleMesh(VSInput input, uint instanceID : SV_InstanceID) {
    VSOutput output;
    uint pIdx = g_VFXDrawIndices[u_VFXBaseIndexOffset + instanceID];
    VFXRenderParticle p = g_VFXParticles[u_VFXBaseParticleOffset + pIdx];
    VFXEmitterHeader hdr = g_VFXEmitterHeaders[u_VFXEmitterHeaderIdx];

    float3 worldPos;
    float3 worldNormal;
    float4 worldTangent;
    float3 velWS;
    VFXTransformMeshParticle(p, hdr, input.Position, input.Normal, input.Tangent,
                             worldPos, worldNormal, worldTangent, velWS);

    output.Position = mul(u_ModelViewProjection, float4(worldPos, 1.0f));
    output.TexCoord = input.TexCoord;
    return output;
}
#endif

// -----------------------------------------------------------------------------
// Pixel Shader: Apply alpha-cutout discard when enabled, then emit picking slot
// -----------------------------------------------------------------------------
uint PSMain(VSOutput input) : SV_Target0 {
    KiteApplyLODDither(input.Position.xy, u_Reserved);
    if ((u_Flags & 1u) != 0u) {
        float2 uv = ((u_Flags & 4u) != 0u)
            ? (input.TexCoord * u_UVScaleOffset.xy + u_UVScaleOffset.zw)
            : (input.TexCoord * max(0.01f, u_TileOffset.x) + u_TileOffset.zw);
        float texAlpha = ((u_Flags & 2u) != 0u) ? u_AlbedoMap.Sample(u_Sampler, uv).a : 1.0f;
        if (texAlpha * u_BaseAlpha < saturate(u_AlphaCutoff)) {
            discard;
        }
    }
    return u_EntityID;
}
