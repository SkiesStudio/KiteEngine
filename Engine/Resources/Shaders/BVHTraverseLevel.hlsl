#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"

struct GPUBVHQueueNode {
    uint InputIndex;
    uint BVHNodeOrTag;
};

struct GPUBVHDispatchArg {
    uint DispatchX;
    uint DispatchY;
    uint DispatchZ;
    uint ActiveCount;
};

#if defined(__spirv__)
struct BVHTraversePushConstants_t {
    uint SrcQueue;
    uint DstQueue;
    uint LevelPass;
    uint MaxQueueNodes;
};
[[vk::push_constant]] BVHTraversePushConstants_t g_BVHPush;
#define u_SrcQueue      (g_BVHPush.SrcQueue)
#define u_DstQueue      (g_BVHPush.DstQueue)
#define u_LevelPass     (g_BVHPush.LevelPass)
#define u_MaxQueueNodes (g_BVHPush.MaxQueueNodes)
#else
cbuffer BVHTraversePushConstants : register(b0, space0) {
    uint u_SrcQueue;
    uint u_DstQueue;
    uint u_LevelPass;
    uint u_MaxQueueNodes;
};
#endif

RWStructuredBuffer<DrawIndexedCommand>   g_OutIndirectArgs     : register(u0, space2);
RWStructuredBuffer<uint>                 g_OutIndirectCounts   : register(u1, space2);
RWStructuredBuffer<uint>                 g_OutDrawLookup       : register(u2, space2);
RWStructuredBuffer<VisDrawRecord>        g_OutVisDrawRecords   : register(u3, space2);
RWStructuredBuffer<GPUSelectedCluster>   g_OutSelectedClusters : register(u4, space2);
RWStructuredBuffer<DrawMeshTasksCommand> g_OutMeshTaskArg      : register(u5, space2);
RWStructuredBuffer<GPUBVHQueueNode>      g_NodeQueueA          : register(u6, space2);
RWStructuredBuffer<GPUBVHQueueNode>      g_NodeQueueB          : register(u7, space2);
RWStructuredBuffer<uint>                 g_QueueCounts         : register(u8, space2); // [0]=CountA, [1]=CountB, [2]=TruncA, [3]=TruncB
#if !defined(KITE_BVH_TRAVERSE_PASS)
RWStructuredBuffer<GPUBVHDispatchArg>    g_BVHDispatchArgs     : register(u9, space2); // [0]=ArgA, [1]=ArgB
#endif
StructuredBuffer<DAGCutConstants>        g_CutConstants        : register(t10, space2);
StructuredBuffer<DAGInstanceInput>       g_DAGInputs           : register(t11, space2);

StructuredBuffer<GPUInstanceData>        g_Instances           : register(t0, space8);
ByteAddressBuffer                        g_GeometryArena       : register(t1, space8);

uint GetEffectiveArgCapacity(DAGCutConstants cut) {
    return (cut.FlagsAndArena.w > 0u) ? min(cut.FlagsAndArena.w, cut.Budgets.y) : cut.Budgets.y;
}

void PushQueueNode(uint queueIdx, uint inputIdx, uint nodeOrTag, uint maxQueueNodes) {
    uint qSlot = 0u;
    InterlockedAdd(g_QueueCounts[queueIdx], 1u, qSlot);
    if (qSlot >= maxQueueNodes) {
        InterlockedAdd(g_QueueCounts[2u + queueIdx], 1u);
        InterlockedAdd(g_OutIndirectCounts[7], 1u);
        return;
    }
    GPUBVHQueueNode qn;
    qn.InputIndex = inputIdx;
    qn.BVHNodeOrTag = nodeOrTag;
    if (queueIdx == 0u) {
        g_NodeQueueA[qSlot] = qn;
    } else {
        g_NodeQueueB[qSlot] = qn;
    }
}

uint SelectDiscreteLOD(GPUInstanceData inst, DAGInstanceInput inp, DAGCutConstants cut) {
    uint lodCount = clamp(inst.MaterialAndFlags.y & 0xFFu, 1u, 4u);
    if ((inp.Reserved0 & 0x80000000u) != 0u) {
        return min(inp.Reserved0 & 0xFFu, lodCount - 1u);
    }
    if ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_FORCE_LOD0) != 0u || lodCount <= 1u) {
        return 0u;
    }
    if (inst.ArenaOffsets.w + 64u > cut.FlagsAndArena.y) {
        return 0u;
    }
    float dist = max(length(inst.WorldBoundsSphere.xyz - cut.CameraPosAndNear.xyz) - inst.WorldBoundsSphere.w,
                     max(cut.CameraPosAndNear.w, 1e-4));
    float projScalePixels = cut.ProjectionParams.x;
    float errThresholdPx = cut.ProjectionParams.y;
    float axisScale = max(inst.LocalBoundsMinAndScale.w, 1e-6);
    uint chosen = 0u;
    for (uint l = 1u; l < lodCount; ++l) {
        uint4 sl = KiteLoadGeometryLODSlice(g_GeometryArena, inst.ArenaOffsets.w, l);
        if (sl.y == 0u) continue;
        float signedErr = asfloat(sl.w);
        float worldErr = (signedErr >= 0.0)
            ? (signedErr * axisScale)
            : (-signedErr * max(inst.WorldBoundsSphere.w, 0.0));
        float projErr = (cut.ProjectionParams.w > 0.5)
            ? (worldErr * projScalePixels / dist)
            : (worldErr * projScalePixels);
        if (projErr <= errThresholdPx) {
            chosen = l;
        }
    }
    return chosen;
}

void EmitSelectedCluster(
    DAGCutConstants cut,
    DAGInstanceInput inp,
    GPUInstanceData inst,
    uint dagNodeIdx,
    GPUClusterDAGNode node,
    uint indicesBaseOffset,
    bool hasExpandedIndices)
{
    uint argCap = GetEffectiveArgCapacity(cut);
    uint slot = 0u;
    InterlockedAdd(g_OutIndirectCounts[0], 1u, slot);
    if (slot >= cut.Budgets.y) {
        InterlockedAdd(g_OutIndirectCounts[8], 1u);
        return;
    }

    uint firstIndex = hasExpandedIndices
        ? (((inst.ClusterAndReserved.y + indicesBaseOffset) >> 2u) + node.IndexRangeAndMeta.x)
        : node.IndexRangeAndMeta.x;
    uint idxCount = node.IndexRangeAndMeta.y;
    int baseVertex = asint(inst.ArenaOffsets.x >> 6u);
    uint gen = KitePackDAGGeometryGeneration(inst.IdentityAndGeneration.w, node.IndexRangeAndMeta.z, dagNodeIdx);

    if (slot < argCap) {
        DrawIndexedCommand cmd;
        cmd.indexNum = idxCount;
        cmd.instanceNum = 1u;
        cmd.baseIndex = firstIndex;
        cmd.baseVertex = baseVertex;
        cmd.baseInstance = slot;
        g_OutIndirectArgs[slot] = cmd;
        g_OutDrawLookup[slot] = slot;
    }

    VisDrawRecord vr;
    vr.InstanceIndex = inp.InstanceIndex;
    vr.ClusterIndex = dagNodeIdx;
    vr.BaseIndex = firstIndex;
    vr.BaseVertex = baseVertex;
    vr.MaterialIndex = inp.MaterialIndex;
    vr.MaterialFlags = inp.MaterialFlags;
    vr.PartitionID = inp.PartitionBase + slot;
    vr.GeometryGeneration = gen;
    g_OutVisDrawRecords[slot] = vr;

    GPUSelectedCluster sc;
    sc.InstanceIndex = inp.InstanceIndex;
    sc.ClusterIndex = dagNodeIdx;
    sc.FirstIndex = firstIndex;
    sc.IndexCount = idxCount;
    sc.BaseVertex = baseVertex;
    sc.MaterialIndex = inp.MaterialIndex;
    sc.Flags = 0u;
    sc.GeometryGeneration = gen;
    g_OutSelectedClusters[slot] = sc;

    InterlockedAdd(g_OutIndirectCounts[10], 1u);
}

#if !defined(KITE_BVH_TRAVERSE_PASS)

[numthreads(64, 1, 1)]
void CSClear(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    DAGCutConstants cut = g_CutConstants[0];
    if (idx < KITE_CDAG_TELEMETRY_COUNT) {
        g_OutIndirectCounts[idx] = 0u;
    }
    if (idx < 4u) {
        g_QueueCounts[idx] = 0u;
    }
    if (idx < 2u) {
        GPUBVHDispatchArg zeroDisp;
        zeroDisp.DispatchX = 0u;
        zeroDisp.DispatchY = 1u;
        zeroDisp.DispatchZ = 1u;
        zeroDisp.ActiveCount = 0u;
        g_BVHDispatchArgs[idx] = zeroDisp;
    }
    if (idx == 0u) {
        DrawMeshTasksCommand zeroTask;
        zeroTask.DispatchX = 0u;
        zeroTask.DispatchY = 1u;
        zeroTask.DispatchZ = 1u;
        zeroTask.SelectedClusterCount = 0u;
        g_OutMeshTaskArg[0] = zeroTask;
    }
    uint argCap = GetEffectiveArgCapacity(cut);
    if (idx < argCap) {
        DrawIndexedCommand zeroCmd;
        zeroCmd.indexNum = 0u;
        zeroCmd.instanceNum = 0u;
        zeroCmd.baseIndex = 0u;
        zeroCmd.baseVertex = 0;
        zeroCmd.baseInstance = 0u;
        g_OutIndirectArgs[idx] = zeroCmd;
        g_OutDrawLookup[idx] = 0u;
    }
}

[numthreads(64, 1, 1)]
void CSSeedRootQueue(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    DAGCutConstants cut = g_CutConstants[0];
    if (idx >= cut.Budgets.x) {
        return;
    }

    InterlockedAdd(g_OutIndirectCounts[1], 1u);
    DAGInstanceInput inp = g_DAGInputs[idx];
    GPUInstanceData inst = g_Instances[inp.InstanceIndex];

    if (!KiteBVHFrustumTestLocalAABB(cut, inst, inst.LocalBoundsMinAndScale.xyz, inst.LocalBoundsMaxAndPad.xyz)) {
        return;
    }

    uint hierOff = inst.ClusterAndReserved.y;
    uint hierSize = inst.ClusterAndReserved.z;
    bool hasHierFlag = (inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_CLUSTER_DAG) != 0u;
    bool forceDiscrete = (inp.ForceDiscreteLOD != 0u);

    if (!forceDiscrete && hasHierFlag && hierSize >= 64u && hierOff + hierSize <= cut.FlagsAndArena.y) {
        uint magic = g_GeometryArena.Load(hierOff + 0u);
        if (magic == KITE_CBVH_MAGIC) {
            KiteClusterBVHHeader bh = KiteLoadClusterBVHHeader(g_GeometryArena, hierOff);
            bool validBVH =
                (bh.Magic == KITE_CBVH_MAGIC) &&
                (bh.Version == KITE_CBVH_VERSION) &&
                (bh.BVHNodeCount > 0u) &&
                (bh.RootBVHNodeIndex < bh.BVHNodeCount) &&
                (bh.TotalDAGNodeCount > 0u) &&
                (bh.TotalBlobBytes <= hierSize);
            if (validBVH) {
                InterlockedAdd(g_OutIndirectCounts[2], 1u);
                PushQueueNode(0u, idx, bh.RootBVHNodeIndex, u_MaxQueueNodes);
                return;
            }
        } else if (magic == KITE_CDAG_MAGIC && hierSize >= 192u) {
            GPUClusterDAGHeader hdr = KiteLoadDAGHeader(g_GeometryArena, hierOff);
            bool validHier =
                (hdr.Magic == KITE_CDAG_MAGIC) &&
                (hdr.Version == KITE_CDAG_VERSION) &&
                (hdr.NodeCount >= 1u) &&
                (hdr.GroupCount <= KITE_CDAG_MAX_GPU_GROUPS) &&
                (hdr.RootNodeCount >= 1u && hdr.RootNodeCount <= hdr.NodeCount) &&
                (hdr.LevelCount >= 1u && hdr.LevelCount <= KITE_CDAG_MAX_LEVELS) &&
                (hdr.TotalIndexCount > 0u) &&
                (hdr.TotalBlobBytes <= hierSize) &&
                (hdr.IndicesByteOffset + hdr.TotalIndexCount * 4u <= hdr.TotalBlobBytes);
            if (validHier) {
                InterlockedAdd(g_OutIndirectCounts[2], 1u);
                uint chunkCount = (hdr.NodeCount + 3u) >> 2u;
                for (uint c = 0u; c < chunkCount; ++c) {
                    PushQueueNode(0u, idx, KITE_BVH_QUEUE_LEGACY_CDAG_BIT | (c * 4u), u_MaxQueueNodes);
                }
                return;
            }
        }
    }

    if (!forceDiscrete) {
        InterlockedAdd(g_OutIndirectCounts[4], 1u);
    }

    bool filterSubmesh = (inp.Reserved1 & 0x80000000u) != 0u;
    uint filterSlot = inp.Reserved1 & 0x7FFFFFFFu;
    if (filterSubmesh && filterSlot > 0u) {
        return;
    }

    int instBaseVertex = asint(inst.ArenaOffsets.x >> 6u);
    uint lod = SelectDiscreteLOD(inst, inp, cut);
    uint4 sl = uint4(
        inst.PrimaryGeometryAndMatGen.x,
        inst.PrimaryGeometryAndMatGen.y,
        asuint(instBaseVertex),
        0u);
    if (inst.ArenaOffsets.w + 64u <= cut.FlagsAndArena.y) {
        uint4 loaded = KiteLoadGeometryLODSlice(g_GeometryArena, inst.ArenaOffsets.w, lod);
        if (loaded.y > 0u) {
            sl = loaded;
        }
    }

    uint totalTris = sl.y / 3u;
    uint chunkCount = (totalTris + 20u) / 21u;
    if (chunkCount == 0u) {
        return;
    }

    uint argCap = GetEffectiveArgCapacity(cut);
    uint gen = KitePackDAGGeometryGeneration(inst.IdentityAndGeneration.w, lod, KITE_CDAG_INVALID_INDEX);
    int bv = asint(sl.z);
    uint emittedAny = 0u;
    for (uint c = 0u; c < chunkCount; ++c) {
        uint firstTri = c * 21u;
        uint chunkTris = min(21u, totalTris - firstTri);
        uint chunkBaseIndex = sl.x + firstTri * 3u;
        uint chunkIndexCount = chunkTris * 3u;
        if (chunkTris == 0u) continue;

        uint slot = 0u;
        InterlockedAdd(g_OutIndirectCounts[0], 1u, slot);
        if (slot >= cut.Budgets.y) {
            InterlockedAdd(g_OutIndirectCounts[8], 1u);
            break;
        }
        emittedAny = 1u;

        if (slot < argCap) {
            DrawIndexedCommand cmd;
            cmd.indexNum = chunkIndexCount;
            cmd.instanceNum = 1u;
            cmd.baseIndex = chunkBaseIndex;
            cmd.baseVertex = bv;
            cmd.baseInstance = slot;
            g_OutIndirectArgs[slot] = cmd;
            g_OutDrawLookup[slot] = slot;
        }

        VisDrawRecord vr;
        vr.InstanceIndex = inp.InstanceIndex;
        vr.ClusterIndex = KITE_CDAG_INVALID_INDEX;
        vr.BaseIndex = chunkBaseIndex;
        vr.BaseVertex = bv;
        vr.MaterialIndex = inp.MaterialIndex;
        vr.MaterialFlags = inp.MaterialFlags;
        vr.PartitionID = inp.PartitionBase + slot;
        vr.GeometryGeneration = gen;
        g_OutVisDrawRecords[slot] = vr;

        GPUSelectedCluster sc;
        sc.InstanceIndex = inp.InstanceIndex;
        sc.ClusterIndex = KITE_CDAG_INVALID_INDEX;
        sc.FirstIndex = chunkBaseIndex;
        sc.IndexCount = chunkIndexCount;
        sc.BaseVertex = bv;
        sc.MaterialIndex = inp.MaterialIndex;
        sc.Flags = KITE_SELECTED_CLUSTER_DISCRETE_FB;
        sc.GeometryGeneration = gen;
        g_OutSelectedClusters[slot] = sc;
    }
    if (emittedAny != 0u) {
        InterlockedAdd(g_OutIndirectCounts[3], 1u);
    }
}

[numthreads(1, 1, 1)]
void CSPrepareIndirectArgs() {
    uint activeCount = min(g_QueueCounts[u_SrcQueue], u_MaxQueueNodes);
    GPUBVHDispatchArg disp;
    disp.DispatchX = (activeCount > 0u) ? ((activeCount + 63u) >> 6u) : 0u;
    disp.DispatchY = 1u;
    disp.DispatchZ = 1u;
    disp.ActiveCount = activeCount;
    g_BVHDispatchArgs[u_SrcQueue] = disp;
    g_QueueCounts[u_DstQueue] = 0u;
    if (activeCount > 0u) {
        InterlockedAdd(g_OutIndirectCounts[9], activeCount);
    }
}

[numthreads(1, 1, 1)]
void CSFinalizeMeshTaskArg() {
    DAGCutConstants cut = g_CutConstants[0];
    uint count = min(g_OutIndirectCounts[0], cut.Budgets.y);
    g_OutIndirectCounts[0] = count;
    DrawMeshTasksCommand cmd;
    cmd.DispatchX = (count > 0u) ? ((count + 31u) >> 5u) : 0u;
    cmd.DispatchY = 1u;
    cmd.DispatchZ = 1u;
    cmd.SelectedClusterCount = count;
    g_OutMeshTaskArg[0] = cmd;
}

#else // KITE_BVH_TRAVERSE_PASS

[numthreads(64, 1, 1)]
void CSBVHTraverseLevel(uint3 tid : SV_DispatchThreadID) {
    uint activeCount = min(g_QueueCounts[u_SrcQueue], u_MaxQueueNodes);
    if (tid.x >= activeCount) {
        return;
    }

    GPUBVHQueueNode item;
    if (u_SrcQueue == 0u) {
        item = g_NodeQueueA[tid.x];
    } else {
        item = g_NodeQueueB[tid.x];
    }
    DAGCutConstants cut = g_CutConstants[0];
    if (item.InputIndex >= cut.Budgets.x) {
        return;
    }

    DAGInstanceInput inp = g_DAGInputs[item.InputIndex];
    GPUInstanceData inst = g_Instances[inp.InstanceIndex];
    uint hierOff = inst.ClusterAndReserved.y;

    bool filterSubmesh = (inp.Reserved1 & 0x80000000u) != 0u;
    uint filterSlot = inp.Reserved1 & 0x7FFFFFFFu;

    if ((item.BVHNodeOrTag & KITE_BVH_QUEUE_LEGACY_CDAG_BIT) != 0u) {
        GPUClusterDAGHeader hdr = KiteLoadDAGHeader(g_GeometryArena, hierOff);
        uint startNode = item.BVHNodeOrTag & (~KITE_BVH_QUEUE_LEGACY_CDAG_BIT);
        for (uint k = 0u; k < 4u; ++k) {
            uint ni = startNode + k;
            if (ni >= hdr.NodeCount) break;
            GPUClusterDAGNode node = KiteLoadDAGNode(g_GeometryArena, hierOff, hdr.NodesByteOffset, ni);
            if (filterSubmesh && node.IndexRangeAndMeta.w != filterSlot) {
                continue;
            }
            float parentErr = 1e30;
            uint parentGroup = node.LinksAndFlags.y;
            if (parentGroup != KITE_CDAG_INVALID_INDEX && parentGroup < hdr.GroupCount) {
                GPUClusterDAGGroup grp = KiteLoadDAGGroup(g_GeometryArena, hierOff, hdr.GroupsByteOffset, parentGroup);
                parentErr = grp.Error;
            }
            if (KiteClusterMatchesExactCut(node, parentErr, inst, cut)) {
                float3 sMin = node.SelfSphere.xyz - float3(node.SelfSphere.w, node.SelfSphere.w, node.SelfSphere.w);
                float3 sMax = node.SelfSphere.xyz + float3(node.SelfSphere.w, node.SelfSphere.w, node.SelfSphere.w);
                if (KiteBVHFrustumTestLocalAABB(cut, inst, sMin, sMax)) {
                    EmitSelectedCluster(cut, inp, inst, ni, node, hdr.IndicesByteOffset, true);
                }
            }
        }
        return;
    }

    KiteClusterBVHHeader bh = KiteLoadClusterBVHHeader(g_GeometryArena, hierOff);
    uint bvhNodeIndex = item.BVHNodeOrTag;
    if (bvhNodeIndex >= bh.BVHNodeCount) {
        return;
    }

    for (uint si = 0u; si < KITE_CBVH_FANOUT; ++si) {
        KiteClusterBVHChildSlot slot = KiteLoadClusterBVHChildSlot(
            g_GeometryArena, hierOff, bh.BVHNodesByteOffset, bvhNodeIndex, si);
        if ((slot.Flags & KITE_CBVH_SLOT_FLAG_VALID) == 0u || slot.ChildCount == 0u) {
            continue;
        }
        if (filterSubmesh &&
            slot.MaterialMaskOrSlot != KITE_CDAG_INVALID_INDEX &&
            slot.MaterialMaskOrSlot != filterSlot) {
            continue;
        }
        if (!KiteBVHFrustumTestLocalAABB(cut, inst, slot.BoundsMinAndMaxParentError.xyz, slot.BoundsMaxAndMinSelfError.xyz)) {
            continue;
        }
        if (!KiteClusterBVHSlotMayContainCut(slot, inst, cut)) {
            continue;
        }

        if ((slot.Flags & KITE_CBVH_SLOT_FLAG_LEAF) != 0u) {
            for (uint ci = 0u; ci < slot.ChildCount; ++ci) {
                uint idxOffset = bh.ClusterIndicesByteOffset + (slot.ChildOffset + ci) * 4u;
                uint dagNodeIdx = g_GeometryArena.Load(hierOff + idxOffset);
                if (dagNodeIdx >= bh.TotalDAGNodeCount) continue;

                GPUClusterDAGNode node = KiteLoadDAGNode(g_GeometryArena, hierOff, bh.DAGNodesByteOffset, dagNodeIdx);
                if (filterSubmesh && node.IndexRangeAndMeta.w != filterSlot) {
                    continue;
                }
                float parentErr = KiteLoadClusterParentError(
                    g_GeometryArena, hierOff, bh.ParentErrorsByteOffset, dagNodeIdx);
                if (KiteClusterMatchesExactCut(node, parentErr, inst, cut)) {
                    float3 sMin = node.SelfSphere.xyz - float3(node.SelfSphere.w, node.SelfSphere.w, node.SelfSphere.w);
                    float3 sMax = node.SelfSphere.xyz + float3(node.SelfSphere.w, node.SelfSphere.w, node.SelfSphere.w);
                    if (KiteBVHFrustumTestLocalAABB(cut, inst, sMin, sMax)) {
                        EmitSelectedCluster(
                            cut, inp, inst, dagNodeIdx, node, bh.IndicesByteOffset, (bh.IndicesByteOffset > 0u));
                    }
                }
            }
        } else if (u_LevelPass + 1u < KITE_CBVH_MAX_DEPTH) {
            PushQueueNode(u_DstQueue, item.InputIndex, slot.ChildOffset, u_MaxQueueNodes);
        }
    }
}

#endif // KITE_BVH_TRAVERSE_PASS
