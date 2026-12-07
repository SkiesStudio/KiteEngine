// =============================================================================
// Kite Engine - VFXMergeParticleLights.hlsl
// SM 6.0 Compute Shader: Extract GPU Particle Lights & Merge into Clustered Lights
// Zero Push Constants (256B Root Descriptor CBV at b0, space0)
// =============================================================================

struct VFXRenderParticle {
    float3 Position;         float ScaleX;
    float3 Velocity;         float ScaleY;
    float  ScaleZ;           uint  QuatSnorm16_XY;
    uint   QuatSnorm16_ZW;   uint  ParticleUID;
    uint   ColorRG_Half;     uint  ColorBA_Half;
    uint   FlipbookFrames16; uint  AgeAndSubBlend_Half2;
};

struct VFXGpuParticleLight {
    float4 PositionAndRange;
    float4 ColorAndIntensity;
};

struct ClusterLightHeader {
    float4 ViewCol0;
    float4 ViewCol1;
    float4 ViewCol2;
    float4 ViewCol3;

    float4 InvProjCol0;
    float4 InvProjCol1;
    float4 InvProjCol2;
    float4 InvProjCol3;

    uint4  GridDims;
    float4 ViewportAndDepth;
    float4 DepthSliceParams;
    uint4  LightAndMode;
    uint4  CapacityParams;
    uint4  Reserved[3];
};

struct ClusteredLightRecord {
    float4 PositionAndRange;
    float4 DirectionAndIntensity;
    float4 ColorAndParam0;
    float4 AuxAndParam1;
    float4 ViewPosAndBoundRadius;
    uint4  Meta;
};

cbuffer VFXParticleLightCB : register(b0, space0) {
    float4x4 u_LocalToWorld;
    float4   u_LightParams0;  // x = Range, y = Intensity, z = Ratio, w = Reserved
    float4   u_ColorTint;     // rgb = ColorTint, w = Reserved
    uint4    u_ConfigU32;     // x = MaxLightsForEmitter, y = Flags (bit0=Local, bit1=UseCol, bit2=SizeRange, bit3=AlphaInt), z = MaxTotal(64), w = MergedCap
    uint4    u_Padding[9];
};

StructuredBuffer<VFXRenderParticle> g_RenderParticles : register(t0, space1);
StructuredBuffer<uint>              g_AliveIndices    : register(t1, space1);
StructuredBuffer<uint>              g_PoolCounters    : register(t2, space1);

RWStructuredBuffer<ClusterLightHeader>   g_MergedHeader  : register(u0, space2);
RWStructuredBuffer<ClusteredLightRecord> g_MergedLights  : register(u1, space2);
RWStructuredBuffer<VFXGpuParticleLight>  g_StagingLights : register(u2, space2);
RWStructuredBuffer<uint>                 g_StagingCount  : register(u3, space2);

[numthreads(1, 1, 1)]
void ClearParticleLightStagingCS(uint3 tid : SV_DispatchThreadID) {
    if (tid.x == 0u) {
        g_StagingCount[0] = 0u;
    }
}

[numthreads(64, 1, 1)]
void ExtractGpuParticleLightsCS(uint3 tid : SV_DispatchThreadID) {
    uint aliveCount = g_PoolCounters[0];
    if (aliveCount == 0u || u_ConfigU32.x == 0u || u_LightParams0.z <= 0.0) {
        return;
    }

    uint want = min(u_ConfigU32.x, max(1u, (uint)ceil((float)aliveCount * saturate(u_LightParams0.z))));
    if (tid.x >= want) {
        return;
    }

    uint aliveIdx = min(aliveCount - 1u, (tid.x * aliveCount) / want);
    uint pIdx = g_AliveIndices[aliveIdx];
    VFXRenderParticle p = g_RenderParticles[pIdx];

    bool simLocal = (u_ConfigU32.y & 1u) != 0u;
    bool useParticleColor = (u_ConfigU32.y & 2u) != 0u;
    bool sizeAffectsRange = (u_ConfigU32.y & 4u) != 0u;
    bool alphaAffectsIntensity = (u_ConfigU32.y & 8u) != 0u;

    float2 rg = f16tof32(uint2(p.ColorRG_Half & 0xFFFFu, p.ColorRG_Half >> 16u));
    float2 ba = f16tof32(uint2(p.ColorBA_Half & 0xFFFFu, p.ColorBA_Half >> 16u));

    float3 posWS = simLocal ? mul(u_LocalToWorld, float4(p.Position, 1.0)).xyz : p.Position;
    float maxScale = max(max(abs(p.ScaleX), abs(p.ScaleY)), max(abs(p.ScaleZ), 0.01));
    float range = u_LightParams0.x * (sizeAffectsRange ? maxScale : 1.0);
    float intensity = u_LightParams0.y * (alphaAffectsIntensity ? saturate(ba.y) : 1.0);
    float3 rgb = u_ColorTint.rgb * (useParticleColor ? max(float3(rg.x, rg.y, ba.x), float3(0.0, 0.0, 0.0)) : float3(1.0, 1.0, 1.0));

    if (range <= 1e-4 || intensity <= 1e-4) {
        return;
    }

    uint dst = 0u;
    InterlockedAdd(g_StagingCount[0], 1u, dst);
    if (dst < u_ConfigU32.z) {
        VFXGpuParticleLight pl;
        pl.PositionAndRange = float4(posWS, range);
        pl.ColorAndIntensity = float4(rgb, intensity);
        g_StagingLights[dst] = pl;
    }
}

[numthreads(64, 1, 1)]
void VFXMergeParticleLightsCS(uint3 tid : SV_DispatchThreadID) {
    uint stagingCount = min(g_StagingCount[0], u_ConfigU32.z);
    ClusterLightHeader hdr = g_MergedHeader[0];
    uint baseCount = hdr.LightAndMode.x;
    uint cap = min(hdr.CapacityParams.z, u_ConfigU32.w);
    uint avail = (cap > baseCount) ? (cap - baseCount) : 0u;
    uint appendCount = min(stagingCount, avail);

    if (tid.x < appendCount) {
        VFXGpuParticleLight pl = g_StagingLights[tid.x];
        float3 posWS = pl.PositionAndRange.xyz;
        float range = pl.PositionAndRange.w;
        float3 posVS = hdr.ViewCol0.xyz * posWS.x
                     + hdr.ViewCol1.xyz * posWS.y
                     + hdr.ViewCol2.xyz * posWS.z
                     + hdr.ViewCol3.xyz;
        float scaledIntensity = clamp(pl.ColorAndIntensity.w, 0.0, 100.0) * 1000.0;

        ClusteredLightRecord rec;
        rec.PositionAndRange = float4(posWS, range);
        rec.DirectionAndIntensity = float4(0.0, 0.0, 0.0, scaledIntensity);
        rec.ColorAndParam0 = float4(max(pl.ColorAndIntensity.rgb, float3(0.0, 0.0, 0.0)), 2.0);
        rec.AuxAndParam1 = float4(0.0, 0.0, 0.0, 0.0025);
        rec.ViewPosAndBoundRadius = float4(posVS, range);
        rec.Meta = uint4(1u, 0xFFFFFFFFu, 0u, 0xFFFFFFFFu);

        g_MergedLights[baseCount + tid.x] = rec;
    }

    if (tid.x == 0u && appendCount > 0u) {
        g_MergedHeader[0].LightAndMode.x = baseCount + appendCount;
    }
}
