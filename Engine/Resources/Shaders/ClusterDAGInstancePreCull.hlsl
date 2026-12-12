// Included by BVHTraverseLevel. Only the seed stages interpret SrcQueue as a
// binding mask, LevelPass as the seed mode, and the final three DWORDs as policy.
// Keep the existing 16-word queue routing ABI. Words 16..31 count instance
// outcomes, followed by group totals, per-input ranks and original input IDs.
#define M50_TESTED 16u
#define M50_DISTANCE 17u
#define M50_SIZE 18u
#define M50_FRUSTUM 19u
#define M50_VISIBLE 20u
#define M50_ROOTS 21u
#define M50_DEFERRED 22u
#define M50_RECOVERED 23u
#define M50_HIZ 24u
#define M50_RETEST_OVERFLOW 25u
#define M50_COMPACTED 26u
#define M50_SEED_GROUPS 27u
#define M50_FOLIAGE 28u
#define M50_SEED_THREADS 29u
#define M50_GROUP_BASE 32u
#define M50_INSTANCE_HIZ 1024u
uint KiteDeferredBase(uint n) { return M50_GROUP_BASE + ((n + 63u) >> 6u) + 2u * n; }

uint KiteRankBase(uint n) { return M50_GROUP_BASE + ((n + 63u) >> 6u); }
uint KiteIDBase(uint n) { return KiteRankBase(n) + n; }

// All active lanes in a call must target the same counter. Keep mixed
// reasons in separate calls so divergent waves retain exact totals.
void KiteCountInstances(uint counter) {
    uint lanes = WaveActiveCountBits(true);
    if (WaveIsFirstLane()) InterlockedAdd(g_QueueCounts[counter], lanes);
}

bool KiteAdmitInstance(DAGCutConstants cut, uint idx, DAGInstanceInput inp, GPUInstanceData inst) {
    uint tested = WaveActiveCountBits(true);
    if (WaveIsFirstLane()) InterlockedAdd(g_OutIndirectCounts[1], tested);
    KiteCountInstances(M50_TESTED);
    if ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_INSTANCED_FOLIAGE) != 0u) {
        GPUFoliageInstanceMeta fmeta = g_FoliageMeta[(u_SrcQueue & 1u) ? inp.InstanceIndex : 0u];
        float maxDist = fmeta.NaniteMaxDistance > 0 ? fmeta.NaniteMaxDistance : fmeta.CullDistance;
        if ((fmeta.FoliageFlags & KITE_GPU_FOLIAGE_META_FLAG_ACTIVE) && maxDist > 0 &&
            length(inst.WorldBoundsSphere.xyz - cut.CameraPosAndNear.xyz) >= maxDist) {
            KiteCountInstances(M50_FOLIAGE);
            return false;
        }
    } else if (u_SrcQueue & 2u) {
        float3 policy = asfloat(uint3(u_Pad0, u_Pad1, u_Pad2));
        if (cut.ProjectionParams.w < 0.5f) policy.z = 0;
        uint reason = KiteInstanceReject(inst, g_CullMeta[inp.InstanceIndex], cut.CameraPosAndNear.xyz,
            float2(cut.CullThresholds.w, cut.ProjectionParams.z), policy,
            cut.ViewProjCol0, cut.ViewProjCol1, cut.ViewProjCol2, cut.ViewProjCol3);
        if (reason != 0u) {
            if (reason == 1u) KiteCountInstances(M50_DISTANCE);
            else KiteCountInstances(M50_SIZE);
            return false;
        }
    }
    if (!KiteBVHFrustumTestLocalAABB(cut, inst, inst.LocalBoundsMinAndScale.xyz, inst.LocalBoundsMaxAndPad.xyz)) {
        KiteCountInstances(M50_FRUSTUM);
        return false;
    }
    // The history and current pyramids are different descriptor sets. History
    // can transfer ownership to the retest queue but cannot drop a draw.
    if ((cut.FlagsAndArena.x & M50_INSTANCE_HIZ) && cut.HiZParams.w > 0.5f &&
        (inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_MOTION_HISTORY) &&
        !(inst.MaterialAndFlags.z & (KITE_GPU_INSTANCE_FLAG_DEFORMED_ARENA | KITE_GPU_INSTANCE_FLAG_IS_SKINNED)) &&
        !(g_CullMeta[(u_SrcQueue & 2u) ? inp.InstanceIndex : 0u].CullFlags & GPU_CULL_DISABLE_HIZ) &&
        KiteBVHIsOccludedByHiZ(cut, inst, inst.LocalBoundsMinAndScale.xyz, inst.LocalBoundsMaxAndPad.xyz, true)) {
        uint base = 0u;
        uint lanes = WaveActiveCountBits(true);
        uint rank = WavePrefixCountBits(true);
        if (WaveIsFirstLane()) InterlockedAdd(g_QueueCounts[M50_DEFERRED], lanes, base);
        uint pos = WaveReadLaneFirst(base) + rank;
        if (pos < min(cut.Budgets.x, u_DstQueue)) {
            g_QueueCounts[KiteDeferredBase(cut.Budgets.x) + pos] = idx;
            return false;
        }
        KiteCountInstances(M50_RETEST_OVERFLOW);
    }
    KiteCountInstances(M50_VISIBLE);
    return true;
}

#if !defined(KITE_BVH_TRAVERSE_PASS)
groupshared uint s_Rank[64];
[numthreads(64, 1, 1)]
void ClusterDAGInstancePreCullCS(uint3 tid : SV_DispatchThreadID, uint lane : SV_GroupIndex) {
    DAGCutConstants cut = g_CutConstants[0];
    uint n = cut.Budgets.x;
    bool keep = false;
    if (tid.x < n) {
        DAGInstanceInput inp = g_DAGInputs[tid.x];
        keep = KiteAdmitInstance(cut, tid.x, inp, g_Instances[inp.InstanceIndex]);
    }
    s_Rank[lane] = keep ? 1u : 0u;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint offset = 1u; offset < 64u; offset <<= 1u) {
        uint add = lane >= offset ? s_Rank[lane - offset] : 0u;
        GroupMemoryBarrierWithGroupSync();
        s_Rank[lane] += add;
        GroupMemoryBarrierWithGroupSync();
    }
    if (tid.x < n) g_QueueCounts[KiteRankBase(n) + tid.x] = keep ? s_Rank[lane] : 0u;
    if (lane == 63u) g_QueueCounts[M50_GROUP_BASE + (tid.x >> 6u)] = s_Rank[lane];
}

// At most 2048 groups. The prefix is deterministic even with out-of-order waves.
[numthreads(1, 1, 1)]
void CSInstancePrefix() {
    uint count = (g_CutConstants[0].Budgets.x + 63u) >> 6u;
    uint total = 0;
    for (uint i = 0; i < count; ++i) {
        uint blockCount = g_QueueCounts[M50_GROUP_BASE + i];
        g_QueueCounts[M50_GROUP_BASE + i] = total;
        total += blockCount;
    }
    GPUBVHDispatchArg args;
    args.DispatchX = (total + 63u) >> 6u;
    args.DispatchY = args.DispatchZ = 1u;
    args.ActiveCount = total;
    g_BVHDispatchArgs[2] = args; // reused by phase two after the indirect transition
    g_QueueCounts[M50_COMPACTED] = total;
}

[numthreads(64, 1, 1)]
void CSInstanceScatter(uint3 tid : SV_DispatchThreadID) {
    uint n = g_CutConstants[0].Budgets.x;
    if (tid.x >= n) return;
    uint rank = g_QueueCounts[KiteRankBase(n) + tid.x];
    if (rank != 0u) {
        uint base = g_QueueCounts[M50_GROUP_BASE + (tid.x >> 6u)];
        g_QueueCounts[KiteIDBase(n) + base + rank - 1u] = tid.x;
    }
}
#endif
