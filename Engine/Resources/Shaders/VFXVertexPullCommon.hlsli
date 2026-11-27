#ifndef AXLE_VFX_VERTEX_PULL_COMMON_HLSLI
#define AXLE_VFX_VERTEX_PULL_COMMON_HLSLI

// =============================================================================
// Axle Engine - VFXVertexPullCommon.hlsli
// SM 6.0 space7 Binary Draw ABI (Matches Engine/Renderer/include/Axle/VFXRenderTypes.hpp)
// =============================================================================

struct VFXRenderParticle {
    float3 Position;         float ScaleX;
    float3 Velocity;         float ScaleY;
    float  ScaleZ;           uint  QuatSnorm16_XY;
    uint   QuatSnorm16_ZW;   uint  ParticleUID;
    uint   ColorRG_Half;     uint  ColorBA_Half;
    uint   FlipbookFrames16; uint  AgeAndSubBlend_Half2;
};

struct VFXRibbonNode {
    float3 Position;         float HalfWidth;
    float3 Tangent;          float VCoord;
    uint   ColorRG_Half;     uint  ColorBA_Half;
    uint   AgeAndFade_Half2; uint  SegmentFlags;
};

struct VFXEmitterHeader {
    float4x4 LocalToWorld;
    float4   AtlasAndSoftParams; // x=Cols, y=Rows, z=InvSoftnessDist, w=AlphaCutoff
    float4   FadeParams;         // NearStart, NearEnd, FarStart, FarEnd
    float4   LightingAndStretch; // Wrap, Scatter, NormalStrength, VelocityStretch
    uint4    ModeFlags;          // x=Orientation, y=SimSpace, z=BlendMode, w=ShadingModel
};

#ifndef AXLE_VFX_DRAW_CONSTANTS_REGISTER
#define AXLE_VFX_DRAW_CONSTANTS_REGISTER b0
#endif

cbuffer VFXDrawConstantsBuffer : register(AXLE_VFX_DRAW_CONSTANTS_REGISTER, space0) {
    uint   u_VFXEmitterHeaderIdx;
    uint   u_VFXBaseParticleOffset;
    uint   u_VFXBaseIndexOffset;
    uint   u_VFXRenderFlags;
    float  u_VFXFrameDeltaSeconds;
    uint   u_VFXMaterialFlags;
    uint   u_VFXInstanceFlags;
    uint   u_VFXCustomDataStride;
    float4 u_VFXMaterialTint;
    float4 u_VFXMaterialEmission;
    float4 u_VFXUVTransform;
    float4 u_VFXMaterialPBR;          // Roughness, Metallic, AO, AlphaCutoff
    float4 u_VFXCustomAxisAndSoft;    // CustomAxis.xyz, SoftnessDist
    float4 u_VFXCameraNearFarScreen;  // Near, Far, InvScreenW, InvScreenH
    uint4  u_VFXReserved[8];
};

StructuredBuffer<VFXRenderParticle> g_VFXParticles      : register(t0, space7);
StructuredBuffer<uint>              g_VFXDrawIndices    : register(t1, space7);
StructuredBuffer<VFXRibbonNode>     g_VFXRibbonNodes    : register(t2, space7);
StructuredBuffer<VFXEmitterHeader>  g_VFXEmitterHeaders : register(t3, space7);
StructuredBuffer<float4>            g_VFXCustomData     : register(t4, space7);

float2 VFXUnpackHalf2(uint packed) {
    return float2(f16tof32(packed & 0xFFFFu), f16tof32((packed >> 16u) & 0xFFFFu));
}

float4 VFXUnpackColor(VFXRenderParticle p) {
    float2 rg = VFXUnpackHalf2(p.ColorRG_Half);
    float2 ba = VFXUnpackHalf2(p.ColorBA_Half);
    return float4(rg.x, rg.y, ba.x, ba.y);
}

float VFXUnpackSnorm16(uint bits16) {
    uint masked = bits16 & 0xFFFFu;
    int signedVal = (masked >= 0x8000u) ? (int(masked) - 65536) : int(masked);
    return max(-1.0, float(signedVal) / 32767.0);
}

float4 VFXUnpackQuatSnorm16(uint xy, uint zw) {
    float4 q = float4(
        VFXUnpackSnorm16(xy & 0xFFFFu),
        VFXUnpackSnorm16((xy >> 16u) & 0xFFFFu),
        VFXUnpackSnorm16(zw & 0xFFFFu),
        VFXUnpackSnorm16((zw >> 16u) & 0xFFFFu));
    float l2 = dot(q, q);
    return (l2 > 1e-8) ? (q * rsqrt(l2)) : float4(0.0, 0.0, 0.0, 1.0);
}

float3 VFXRotateByQuat(float3 v, float4 q) {
    float3 t = 2.0 * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

void VFXComputeFlipbookUVs(uint frames16, float2 colsRows, float2 quadUV, out float2 uv0, out float2 uv1) {
    float cols = max(colsRows.x, 1.0);
    float rows = max(colsRows.y, 1.0);
    uint uCols = max(uint(cols), 1u);
    uint f0 = frames16 & 0xFFFFu;
    uint f1 = (frames16 >> 16u) & 0xFFFFu;
    float2 cellSize = float2(1.0 / cols, 1.0 / rows);
    float2 o0 = float2(float(f0 % uCols), float(f0 / uCols)) * cellSize;
    float2 o1 = float2(float(f1 % uCols), float(f1 / uCols)) * cellSize;
    uv0 = o0 + quadUV * cellSize;
    uv1 = o1 + quadUV * cellSize;
}

#endif // AXLE_VFX_VERTEX_PULL_COMMON_HLSLI
