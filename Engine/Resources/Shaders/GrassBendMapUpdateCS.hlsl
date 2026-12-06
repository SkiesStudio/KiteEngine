#if defined(__spirv__)
struct GrassBendUpdatePushConstants_t {
    float2 NewOriginXZ;
    float  CoverageMeters;
    uint   Resolution;
    int2   ShiftTexels;
    float  DecayFactor;
    uint   StampCount;
    uint   FullClear;
    uint   Pad0;
    uint   Pad1;
    uint   Pad2;
};
[[vk::push_constant]] GrassBendUpdatePushConstants_t GrassBendUpdatePushConstants;
#define u_NewOriginXZ    (GrassBendUpdatePushConstants.NewOriginXZ)
#define u_CoverageMeters (GrassBendUpdatePushConstants.CoverageMeters)
#define u_Resolution     (GrassBendUpdatePushConstants.Resolution)
#define u_ShiftTexels    (GrassBendUpdatePushConstants.ShiftTexels)
#define u_DecayFactor    (GrassBendUpdatePushConstants.DecayFactor)
#define u_StampCount     (GrassBendUpdatePushConstants.StampCount)
#define u_FullClear      (GrassBendUpdatePushConstants.FullClear)
#else
cbuffer GrassBendUpdatePushConstants : register(b0, space0) {
    float2 u_NewOriginXZ;
    float  u_CoverageMeters;
    uint   u_Resolution;
    int2   u_ShiftTexels;
    float  u_DecayFactor;
    uint   u_StampCount;
    uint   u_FullClear;
    uint   u_Pad0;
    uint   u_Pad1;
    uint   u_Pad2;
};
#endif

struct GrassBendStampGPU {
    float3 Position;
    float  Radius;
    float3 Velocity;
    float  Strength;
};

Texture2D<float2>                   g_PrevBendMap : register(t0, space1);
StructuredBuffer<GrassBendStampGPU> g_Stamps      : register(t1, space1);
#if defined(__spirv__)
[[vk::image_format("rg16f")]]
#endif
RWTexture2D<float2>                 g_OutBendMap  : register(u2, space1);

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= u_Resolution || dtid.y >= u_Resolution) {
        return;
    }

    float2 cell = float2(0.0, 0.0);
    if (u_FullClear == 0u) {
        const int2 oldCoord = int2(dtid.xy) + u_ShiftTexels;
        const int res = int(u_Resolution);
        if (oldCoord.x >= 0 && oldCoord.x < res && oldCoord.y >= 0 && oldCoord.y < res) {
            cell = g_PrevBendMap.Load(int3(oldCoord, 0));
        }
    }

    if (u_DecayFactor != 1.0) {
        cell *= u_DecayFactor;
        if (dot(cell, cell) < 1e-8) {
            cell = float2(0.0, 0.0);
        }
    }

    const float texelSize = u_CoverageMeters / max(1.0, float(u_Resolution));
    const float2 worldXZ = u_NewOriginXZ + (float2(dtid.xy) + 0.5) * texelSize;

    for (uint i = 0u; i < u_StampCount; ++i) {
        const GrassBendStampGPU stamp = g_Stamps[i];
        if (stamp.Radius <= 0.01 || stamp.Strength <= 0.0) {
            continue;
        }
        const float2 radial = worldXZ - stamp.Position.xz;
        const float dist = length(radial);
        if (dist >= stamp.Radius) {
            continue;
        }
        const float falloff = (1.0 - (dist / stamp.Radius)) * clamp(stamp.Strength, 0.0, 4.0);
        float2 dir = (dist > 1e-4) ? (radial / dist) : float2(1.0, 0.0);
        const float2 velXZ = stamp.Velocity.xz;
        const float velLen = length(velXZ);
        if (velLen > 0.05) {
            dir = normalize(dir * 0.45 + (velXZ / velLen) * 0.55);
        }
        const float2 candidate = dir * min(1.0, falloff);
        if (dot(candidate, candidate) >= dot(cell, cell)) {
            cell = candidate;
        } else {
            cell = clamp(cell + candidate * 0.35, float2(-1.0, -1.0), float2(1.0, 1.0));
        }
    }

    g_OutBendMap[dtid.xy] = cell;
}
