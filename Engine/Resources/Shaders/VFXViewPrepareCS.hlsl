// =============================================================================
// Axle Engine - VFXViewPrepareCS.hlsl
// SM 6.0 Per-View GPU Frustum Cull + Back-to-Front Bitonic Sort (up to 131,072)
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

struct DrawIndexedCommand {
    uint indexNum;
    uint instanceNum;
    uint baseIndex;
    int  baseVertex;
    uint baseInstance;
};

cbuffer VFXViewPrepareParams : register(b0, space0) {
    float4x4 u_LocalToWorld;
    float4   u_CameraPosAndFlags; // xyz = CameraPos, w = asfloat(Flags: bit0=SimLocal, bit1=FrustumCull)
    float4   u_FrustumPlanes[6];
    uint4    u_SortParams;        // x = SortCapacity (pow2 >= 512), y = DrawIndexCount, z = StageK, w = StepJ
    uint4    u_Reserved[4];
};

RWStructuredBuffer<uint2>              g_SortBuffer      : register(u0, space1);
RWStructuredBuffer<uint>               g_ViewCounters    : register(u1, space1);
RWStructuredBuffer<uint>               g_SortedIndices   : register(u2, space1);
RWStructuredBuffer<DrawIndexedCommand> g_ViewIndirectArgs: register(u3, space1);

StructuredBuffer<VFXRenderParticle>    g_RenderParticles : register(t0, space2);
StructuredBuffer<uint>                 g_SimAliveIndices : register(t1, space2);
StructuredBuffer<uint>                 g_SimCounters     : register(t2, space2);

groupshared uint2 s_SortTile[512];

bool IsLessEntry(uint2 a, uint2 b) {
    return (a.x < b.x) || (a.x == b.x && a.y < b.y);
}

[numthreads(1, 1, 1)]
void ResetViewCountersCS(uint3 tid : SV_DispatchThreadID) {
    g_ViewCounters[0] = 0u;
    DrawIndexedCommand cmd;
    cmd.indexNum = u_SortParams.y;
    cmd.instanceNum = 0u;
    cmd.baseIndex = 0u;
    cmd.baseVertex = 0;
    cmd.baseInstance = 0u;
    g_ViewIndirectArgs[0] = cmd;
}

[numthreads(256, 1, 1)]
void ViewCullAndKeyCS(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    uint sortCap = u_SortParams.x;
    if (idx >= sortCap) return;

    uint aliveCount = min(g_SimCounters[0], sortCap);
    if (idx >= aliveCount) {
        g_SortBuffer[idx] = uint2(0xFFFFFFFFu, 0xFFFFFFFFu);
        return;
    }

    uint slot = g_SimAliveIndices[idx];
    VFXRenderParticle p = g_RenderParticles[slot];
    uint flags = asuint(u_CameraPosAndFlags.w);
    float3 worldPos = ((flags & 1u) != 0u)
        ? mul(u_LocalToWorld, float4(p.Position, 1.0)).xyz
        : p.Position;

    bool visible = true;
    if ((flags & 2u) != 0u) {
        float radius = max(max(abs(p.ScaleX), abs(p.ScaleY)), abs(p.ScaleZ)) * 1.5;
        [unroll]
        for (uint pi = 0u; pi < 6u; ++pi) {
            float4 pl = u_FrustumPlanes[pi];
            if (dot(pl.xyz, worldPos) + pl.w < -radius) {
                visible = false;
            }
        }
    }

    if (!visible) {
        g_SortBuffer[idx] = uint2(0xFFFFFFFFu, 0xFFFFFFFFu);
        return;
    }

    float3 diff = worldPos - u_CameraPosAndFlags.xyz;
    float distSq = min(dot(diff, diff), 1e30);
    // Ascending bitonic sort puts smaller key first; smaller key == larger distSq => strict back-to-front order.
    uint key = 0x7FFFFFFFu - asuint(distSq);

    uint dummy = 0u;
    InterlockedAdd(g_ViewCounters[0], 1u, dummy);
    g_SortBuffer[idx] = uint2(key, slot);
}

[numthreads(256, 1, 1)]
void BitonicSortLocalCS(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
    uint tileBase = gid.x * 512u;
    uint t = gtid.x;
    uint sortCap = u_SortParams.x;

    s_SortTile[t] = ((tileBase + t) < sortCap)
        ? g_SortBuffer[tileBase + t]
        : uint2(0xFFFFFFFFu, 0xFFFFFFFFu);
    s_SortTile[t + 256u] = ((tileBase + t + 256u) < sortCap)
        ? g_SortBuffer[tileBase + t + 256u]
        : uint2(0xFFFFFFFFu, 0xFFFFFFFFu);
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint k = 2u; k <= 512u; k <<= 1u) {
        for (uint j = k >> 1u; j >= 1u; j >>= 1u) {
            uint low = t & (j - 1u);
            uint i = ((t - low) << 1u) + low;
            uint partner = i + j;
            uint2 a = s_SortTile[i];
            uint2 b = s_SortTile[partner];
            bool ascending = (((tileBase + i) & k) == 0u);
            bool swapPair = ascending ? IsLessEntry(b, a) : IsLessEntry(a, b);
            if (swapPair) {
                s_SortTile[i] = b;
                s_SortTile[partner] = a;
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }

    if ((tileBase + t) < sortCap) {
        g_SortBuffer[tileBase + t] = s_SortTile[t];
    }
    if ((tileBase + t + 256u) < sortCap) {
        g_SortBuffer[tileBase + t + 256u] = s_SortTile[t + 256u];
    }
}

[numthreads(256, 1, 1)]
void BitonicSortGlobalStepCS(uint3 tid : SV_DispatchThreadID) {
    uint t = tid.x;
    uint sortCap = u_SortParams.x;
    if (t >= (sortCap >> 1u)) return;

    uint k = u_SortParams.z;
    uint j = u_SortParams.w;
    uint low = t & (j - 1u);
    uint i = ((t - low) << 1u) + low;
    uint partner = i + j;
    if (partner >= sortCap) return;

    uint2 a = g_SortBuffer[i];
    uint2 b = g_SortBuffer[partner];
    bool ascending = ((i & k) == 0u);
    bool swapPair = ascending ? IsLessEntry(b, a) : IsLessEntry(a, b);
    if (swapPair) {
        g_SortBuffer[i] = b;
        g_SortBuffer[partner] = a;
    }
}

[numthreads(256, 1, 1)]
void BitonicSortLocalMergeCS(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
    uint tileBase = gid.x * 512u;
    uint t = gtid.x;
    uint sortCap = u_SortParams.x;
    uint k = u_SortParams.z;

    s_SortTile[t] = ((tileBase + t) < sortCap)
        ? g_SortBuffer[tileBase + t]
        : uint2(0xFFFFFFFFu, 0xFFFFFFFFu);
    s_SortTile[t + 256u] = ((tileBase + t + 256u) < sortCap)
        ? g_SortBuffer[tileBase + t + 256u]
        : uint2(0xFFFFFFFFu, 0xFFFFFFFFu);
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint j = 256u; j >= 1u; j >>= 1u) {
        uint low = t & (j - 1u);
        uint i = ((t - low) << 1u) + low;
        uint partner = i + j;
        uint2 a = s_SortTile[i];
        uint2 b = s_SortTile[partner];
        bool ascending = (((tileBase + i) & k) == 0u);
        bool swapPair = ascending ? IsLessEntry(b, a) : IsLessEntry(a, b);
        if (swapPair) {
            s_SortTile[i] = b;
            s_SortTile[partner] = a;
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if ((tileBase + t) < sortCap) {
        g_SortBuffer[tileBase + t] = s_SortTile[t];
    }
    if ((tileBase + t + 256u) < sortCap) {
        g_SortBuffer[tileBase + t + 256u] = s_SortTile[t + 256u];
    }
}

[numthreads(256, 1, 1)]
void EmitSortedIndirectCS(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    uint sortCap = u_SortParams.x;
    uint visCount = min(g_ViewCounters[0], sortCap);

    if (idx < visCount) {
        g_SortedIndices[idx] = g_SortBuffer[idx].y;
    } else if (idx < sortCap) {
        g_SortedIndices[idx] = 0u;
    }

    if (idx == 0u) {
        DrawIndexedCommand cmd;
        cmd.indexNum = u_SortParams.y;
        cmd.instanceNum = visCount;
        cmd.baseIndex = 0u;
        cmd.baseVertex = 0;
        cmd.baseInstance = 0u;
        g_ViewIndirectArgs[0] = cmd;
    }
}
