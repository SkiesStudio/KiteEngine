// =============================================================================
// Kite Engine - VFXViewPrepareCS.hlsl
// SM 6.0 Per-View GPU Frustum Cull, Compact-Before-Sort & 4-Pass 8-Bit Radix Sort
// Zero Push Constants (256B Root Descriptor CBV at b0, space0)
// Supports up to 131,072 particles with Indirect Dispatch (Dual Pipeline Layout)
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
    uint4    u_SortParams;        // x = SortCapacity (<= 131072), y = DrawIndexCount, z = RadixShift (0,8,16,24), w = PingPong (0: A->B, 1: B->A)
    uint4    u_Reserved[4];
};

RWStructuredBuffer<uint2>              g_SortBufferA       : register(u0, space1);
RWStructuredBuffer<uint2>              g_SortBufferB       : register(u1, space1);
RWStructuredBuffer<uint>               g_ViewCounters      : register(u2, space1); // [0]=rawVisCount, [1]=clampedVisCount, [2]=numBlocks, [3]=0
RWStructuredBuffer<uint>               g_SortedIndices     : register(u3, space1);
RWStructuredBuffer<DrawIndexedCommand> g_ViewIndirectArgs  : register(u4, space1);
RWStructuredBuffer<uint>               g_BlockHist         : register(u5, space1); // 256 buckets * numBlocks
RWStructuredBuffer<uint>               g_BucketTotals      : register(u6, space1); // 256 buckets
RWStructuredBuffer<uint4>              g_RadixDispatchArgs : register(u7, space1); // [0]=(numBlocks,1,1,0), [1]=(scanGroups,1,1,0)

StructuredBuffer<VFXRenderParticle>    g_RenderParticles   : register(t0, space2);
StructuredBuffer<uint>                 g_SimAliveIndices   : register(t1, space2);
StructuredBuffer<uint>                 g_SimCounters       : register(t2, space2);

#if defined(KITE_VFX_NO_WAVE_INTRINSICS)
groupshared uint s_CullScan[256];
groupshared uint s_CullGroupBase;
#endif
groupshared uint s_Hist[256];
groupshared uint s_Scan[512];
groupshared uint s_BucketBase[256];
groupshared uint s_DigitMask[256 * 8];

[numthreads(1, 1, 1)]
void ResetViewCountersCS(uint3 tid : SV_DispatchThreadID) {
    (void)tid;
    g_ViewCounters[0] = 0u;
    g_ViewCounters[1] = 0u;
    g_ViewCounters[2] = 0u;
    g_ViewCounters[3] = 0u;

    DrawIndexedCommand cmd;
    cmd.indexNum = u_SortParams.y;
    cmd.instanceNum = 0u;
    cmd.baseIndex = 0u;
    cmd.baseVertex = 0;
    cmd.baseInstance = 0u;
    g_ViewIndirectArgs[0] = cmd;
}

[numthreads(256, 1, 1)]
void ViewCullAndKeyCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID) {
    uint idx = tid.x;
    uint sortCap = u_SortParams.x;
    uint aliveCount = min(g_SimCounters[0], sortCap);

    bool visible = false;
    uint key = 0xFFFFFFFFu;
    uint slot = 0u;

    if (idx < aliveCount) {
        slot = g_SimAliveIndices[idx];
        VFXRenderParticle p = g_RenderParticles[slot];
        uint flags = asuint(u_CameraPosAndFlags.w);
        float3 worldPos = ((flags & 1u) != 0u)
            ? mul(u_LocalToWorld, float4(p.Position, 1.0)).xyz
            : p.Position;

        visible = true;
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

        if (visible) {
            float3 diff = worldPos - u_CameraPosAndFlags.xyz;
            float d2 = dot(diff, diff);
            float distSq = isfinite(d2) ? min(max(d2, 0.0), 1e30) : 1e30;
            // Ascending sort puts smaller keys first; smaller key == larger distSq => back-to-front.
            key = 0x7FFFFFFFu - asuint(distSq);
        }
    }

#if defined(KITE_VFX_NO_WAVE_INTRINSICS)
    uint t = gtid.x;
    uint v = visible ? 1u : 0u;
    s_CullScan[t] = v;
    if (t == 0u) {
        s_CullGroupBase = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint offset = 1u; offset < 256u; offset <<= 1u) {
        uint addV = (t >= offset) ? s_CullScan[t - offset] : 0u;
        GroupMemoryBarrierWithGroupSync();
        s_CullScan[t] += addV;
        GroupMemoryBarrierWithGroupSync();
    }

    if (t == 255u && s_CullScan[255u] > 0u) {
        InterlockedAdd(g_ViewCounters[0], s_CullScan[255u], s_CullGroupBase);
    }
    GroupMemoryBarrierWithGroupSync();

    if (visible) {
        uint dst = s_CullGroupBase + (s_CullScan[t] - v);
        if (dst < sortCap) {
            g_SortBufferA[dst] = uint2(key, slot);
        }
    }
#else
    (void)gtid;
    uint waveVisCount = WaveActiveCountBits(visible);
    uint laneOffset = WavePrefixCountBits(visible);
    uint waveBase = 0u;
    if (WaveIsFirstLane() && waveVisCount > 0u) {
        InterlockedAdd(g_ViewCounters[0], waveVisCount, waveBase);
    }
    waveBase = WaveReadLaneFirst(waveBase);

    if (visible) {
        uint dst = waveBase + laneOffset;
        if (dst < sortCap) {
            g_SortBufferA[dst] = uint2(key, slot);
        }
    }
#endif
}

[numthreads(1, 1, 1)]
void BuildRadixArgsCS(uint3 tid : SV_DispatchThreadID) {
    (void)tid;
    uint visCount = min(g_ViewCounters[0], u_SortParams.x);
    uint numBlocks = (visCount + 255u) / 256u;
    uint scanGroups = (numBlocks > 0u) ? 256u : 0u;

    g_ViewCounters[1] = visCount;
    g_ViewCounters[2] = numBlocks;
    g_RadixDispatchArgs[0] = uint4(numBlocks, 1u, 1u, 0u);   // Byte offset 0
    g_RadixDispatchArgs[1] = uint4(scanGroups, 1u, 1u, 0u);  // Byte offset 16

    DrawIndexedCommand cmd;
    cmd.indexNum = u_SortParams.y;
    cmd.instanceNum = visCount;
    cmd.baseIndex = 0u;
    cmd.baseVertex = 0;
    cmd.baseInstance = 0u;
    g_ViewIndirectArgs[0] = cmd;
}

[numthreads(256, 1, 1)]
void RadixHistogramCS(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
    uint t = gtid.x;
    s_Hist[t] = 0u;
    GroupMemoryBarrierWithGroupSync();

    uint visCount = g_ViewCounters[1];
    uint numBlocks = g_ViewCounters[2];
    uint idx = gid.x * 256u + t;

    if (idx < visCount) {
        uint2 entry = (u_SortParams.w == 0u) ? g_SortBufferA[idx] : g_SortBufferB[idx];
        uint digit = (entry.x >> u_SortParams.z) & 0xFFu;
        InterlockedAdd(s_Hist[digit], 1u);
    }
    GroupMemoryBarrierWithGroupSync();

    if (gid.x < numBlocks) {
        g_BlockHist[t * numBlocks + gid.x] = s_Hist[t];
    }
}

[numthreads(256, 1, 1)]
void RadixPrefixScanCS(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
    uint b = gid.x;
    uint t = gtid.x;
    uint numBlocks = g_ViewCounters[2];

    uint i0 = t;
    uint i1 = t + 256u;
    s_Scan[i0] = (i0 < numBlocks) ? g_BlockHist[b * numBlocks + i0] : 0u;
    s_Scan[i1] = (i1 < numBlocks) ? g_BlockHist[b * numBlocks + i1] : 0u;

    uint offset = 1u;
    [unroll]
    for (uint d = 256u; d > 0u; d >>= 1u) {
        GroupMemoryBarrierWithGroupSync();
        if (t < d) {
            uint ai = offset * (2u * t + 1u) - 1u;
            uint bi = offset * (2u * t + 2u) - 1u;
            s_Scan[bi] += s_Scan[ai];
        }
        offset <<= 1u;
    }

    GroupMemoryBarrierWithGroupSync();
    if (t == 0u) {
        g_BucketTotals[b] = s_Scan[511u];
        s_Scan[511u] = 0u;
    }

    [unroll]
    for (uint d2 = 1u; d2 <= 256u; d2 <<= 1u) {
        offset >>= 1u;
        GroupMemoryBarrierWithGroupSync();
        if (t < d2) {
            uint ai = offset * (2u * t + 1u) - 1u;
            uint bi = offset * (2u * t + 2u) - 1u;
            uint tmp = s_Scan[ai];
            s_Scan[ai] = s_Scan[bi];
            s_Scan[bi] += tmp;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (i0 < numBlocks) {
        g_BlockHist[b * numBlocks + i0] = s_Scan[i0];
    }
    if (i1 < numBlocks) {
        g_BlockHist[b * numBlocks + i1] = s_Scan[i1];
    }
}

[numthreads(256, 1, 1)]
void RadixScatterCS(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
    uint t = gtid.x;

    // 256-thread Blelloch exclusive scan over g_BucketTotals[0..255]
    s_BucketBase[t] = g_BucketTotals[t];
    uint offset = 1u;
    [unroll]
    for (uint d = 128u; d > 0u; d >>= 1u) {
        GroupMemoryBarrierWithGroupSync();
        if (t < d) {
            uint ai = offset * (2u * t + 1u) - 1u;
            uint bi = offset * (2u * t + 2u) - 1u;
            s_BucketBase[bi] += s_BucketBase[ai];
        }
        offset <<= 1u;
    }

    GroupMemoryBarrierWithGroupSync();
    if (t == 0u) {
        s_BucketBase[255u] = 0u;
    }

    [unroll]
    for (uint d2 = 1u; d2 <= 128u; d2 <<= 1u) {
        offset >>= 1u;
        GroupMemoryBarrierWithGroupSync();
        if (t < d2) {
            uint ai = offset * (2u * t + 1u) - 1u;
            uint bi = offset * (2u * t + 2u) - 1u;
            uint tmp = s_BucketBase[ai];
            s_BucketBase[ai] = s_BucketBase[bi];
            s_BucketBase[bi] += tmp;
        }
    }

    [unroll]
    for (uint w = 0u; w < 8u; ++w) {
        s_DigitMask[t * 8u + w] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    uint visCount = g_ViewCounters[1];
    uint numBlocks = g_ViewCounters[2];
    uint idx = gid.x * 256u + t;
    bool valid = (idx < visCount);

    uint2 entry = uint2(0u, 0u);
    uint digit = 0u;
    uint wordIdx = t >> 5u;
    uint bitMask = 1u << (t & 31u);

    if (valid) {
        entry = (u_SortParams.w == 0u) ? g_SortBufferA[idx] : g_SortBufferB[idx];
        digit = (entry.x >> u_SortParams.z) & 0xFFu;
        InterlockedOr(s_DigitMask[digit * 8u + wordIdx], bitMask);
    }
    GroupMemoryBarrierWithGroupSync();

    if (valid && gid.x < numBlocks) {
        uint localRank = 0u;
        [unroll]
        for (uint w2 = 0u; w2 < 8u; ++w2) {
            uint m = s_DigitMask[digit * 8u + w2];
            if (w2 < wordIdx) {
                localRank += countbits(m);
            } else if (w2 == wordIdx) {
                localRank += countbits(m & (bitMask - 1u));
            }
        }
        uint dst = s_BucketBase[digit] + g_BlockHist[digit * numBlocks + gid.x] + localRank;
        if (u_SortParams.w == 0u) {
            g_SortBufferB[dst] = entry;
        } else {
            g_SortBufferA[dst] = entry;
        }
    }
}

[numthreads(256, 1, 1)]
void EmitSortedIndirectCS(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    uint sortCap = u_SortParams.x;
    uint visCount = min(g_ViewCounters[1], sortCap);

    if (idx < visCount) {
        g_SortedIndices[idx] = g_SortBufferA[idx].y;
    } else if (idx < sortCap) {
        g_SortedIndices[idx] = 0u;
    }
}
