#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"

cbuffer DAGCutConstantsCB : register(b0, space0) {
    DAGCutConstants u_Cut;
};

RWStructuredBuffer<DrawIndexedCommand>   g_OutIndirectArgs     : register(u0, space2);
RWStructuredBuffer<uint>                 g_OutIndirectCounts   : register(u1, space2);
RWStructuredBuffer<uint>                 g_OutDrawLookup       : register(u2, space2);
RWStructuredBuffer<VisDrawRecord>        g_OutVisDrawRecords   : register(u3, space2);
RWStructuredBuffer<GPUSelectedCluster>   g_OutSelectedClusters : register(u4, space2);
RWStructuredBuffer<DrawMeshTasksCommand> g_OutMeshTaskArg      : register(u5, space2);
StructuredBuffer<DAGInstanceInput>       g_DAGInputs           : register(t6, space2);

StructuredBuffer<GPUInstanceData>      g_Instances           : register(t0, space8);
ByteAddressBuffer                      g_GeometryArena       : register(t1, space8);

[numthreads(64, 1, 1)]
void CSClear(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    if (idx < KITE_CDAG_TELEMETRY_COUNT) {
        g_OutIndirectCounts[idx] = 0u;
    }
    if (idx == 0u) {
        DrawMeshTasksCommand zeroTask;
        zeroTask.DispatchX = 0u;
        zeroTask.DispatchY = 1u;
        zeroTask.DispatchZ = 1u;
        zeroTask.SelectedClusterCount = 0u;
        g_OutMeshTaskArg[0] = zeroTask;
    }
    if (idx < u_Cut.Budgets.y) {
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

groupshared uint                gs_ActiveWords[KITE_CDAG_ACTIVE_WORDS];
groupshared uint                gs_WordPrefix[KITE_CDAG_ACTIVE_WORDS];
groupshared uint                gs_GroupEligibleWords[KITE_CDAG_GROUP_WORDS];
groupshared GPUClusterDAGHeader gs_Header;
groupshared GPUInstanceData     gs_Inst;
groupshared DAGInstanceInput    gs_Input;
groupshared uint                gs_ValidHier;
groupshared uint                gs_UseDiscreteFallback;
groupshared uint                gs_ActiveCount;
groupshared uint                gs_StepsUsed;
groupshared uint                gs_GroupsRefined;
groupshared uint                gs_HitTraversalBound;
groupshared uint                gs_HitOutputBound;
groupshared uint                gs_CoarserCut;
groupshared uint                gs_ReservedBase;
groupshared uint                gs_EmitMode; // 0=exhausted, 1=DAG, 2=DiscreteFallback
groupshared uint                gs_LocalCap;
groupshared int                 gs_BaseVertex;
groupshared uint                gs_SelectedDiscreteLOD;
groupshared uint4               gs_DiscreteSlice;
groupshared uint                gs_DiscreteChunkCount;

bool TryReserveGlobalSlots(uint count, out uint outBase) {
    outBase = 0u;
    if (count == 0u) return false;
    uint cur = 0u;
    InterlockedAdd(g_OutIndirectCounts[0], 0u, cur);
    [loop]
    while (true) {
        if (cur + count > u_Cut.Budgets.y) {
            return false;
        }
        uint prev = 0u;
        InterlockedCompareExchange(g_OutIndirectCounts[0], cur, cur + count, prev);
        if (prev == cur) {
            outBase = cur;
            return true;
        }
        cur = prev;
    }
    return false;
}

uint SelectDiscreteLODLane0(GPUInstanceData inst) {
    uint lodCount = clamp(inst.MaterialAndFlags.y & 0xFFu, 1u, 4u);
    if ((gs_Input.Reserved0 & 0x80000000u) != 0u) {
        return min(gs_Input.Reserved0 & 0xFFu, lodCount - 1u);
    }
    if ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_FORCE_LOD0) != 0u || lodCount <= 1u) {
        return 0u;
    }
    if (inst.ArenaOffsets.w + 64u > u_Cut.FlagsAndArena.y) {
        return 0u;
    }
    float3 lodCamPos = KiteResolveDAGLODCameraPos(u_Cut);
    float dist = max(length(inst.WorldBoundsSphere.xyz - lodCamPos) - inst.WorldBoundsSphere.w,
                     max(u_Cut.CameraPosAndNear.w, 1e-4));
    float projScalePixels = KiteResolveDAGLODProjScalePixels(u_Cut);
    float errThresholdPx = u_Cut.ProjectionParams.y;
    bool isPersp = KiteResolveDAGLODIsPerspective(u_Cut);
    float axisScale = max(inst.LocalBoundsMinAndScale.w, 1e-6);
    uint chosen = 0u;
    for (uint l = 1u; l < lodCount; ++l) {
        uint4 sl = KiteLoadGeometryLODSlice(g_GeometryArena, inst.ArenaOffsets.w, l);
        if (sl.y == 0u) continue;
        float signedErr = asfloat(sl.w);
        float worldErr = (signedErr >= 0.0)
            ? (signedErr * axisScale)
            : (-signedErr * max(inst.WorldBoundsSphere.w, 0.0));
        float projErr = isPersp
            ? (worldErr * projScalePixels / dist)
            : (worldErr * projScalePixels);
        if (projErr <= errThresholdPx) {
            chosen = l;
        }
    }
    return chosen;
}

void ResetActiveToRootsLane0(uint hierOff, uint nodeCount, uint rootCount, uint rootListByteOffset) {
    for (uint w = 0u; w < KITE_CDAG_ACTIVE_WORDS; ++w) {
        gs_ActiveWords[w] = 0u;
    }
    gs_ActiveCount = 0u;
    bool filterBySlot = (gs_Input.Reserved1 & 0x80000000u) != 0u;
    uint filterSlot = gs_Input.Reserved1 & 0x7FFFFFFFu;
    for (uint r = 0u; r < rootCount; ++r) {
        uint ni = g_GeometryArena.Load(hierOff + rootListByteOffset + r * 4u);
        if (ni >= nodeCount) {
            gs_UseDiscreteFallback = 1u;
            InterlockedAdd(g_OutIndirectCounts[4], 1u);
            return;
        }
        if (filterBySlot) {
            GPUClusterDAGNode rn = KiteLoadDAGNode(g_GeometryArena, hierOff, gs_Header.NodesByteOffset, ni);
            if (rn.IndexRangeAndMeta.w != filterSlot) {
                continue;
            }
        }
        gs_ActiveWords[ni >> 5u] |= (1u << (ni & 31u));
        gs_ActiveCount += 1u;
    }
}

[numthreads(64, 1, 1)]
void CSSelectCut(uint3 gid : SV_GroupID, uint gtid : SV_GroupThreadID) {
    uint inputSlot = gid.x;
    if (inputSlot >= u_Cut.Budgets.x) {
        return;
    }

    gs_ActiveWords[gtid * 2u + 0u] = 0u;
    gs_ActiveWords[gtid * 2u + 1u] = 0u;

    if (gtid == 0u) {
        InterlockedAdd(g_OutIndirectCounts[1], 1u);
        gs_Input = g_DAGInputs[inputSlot];
        gs_Inst = g_Instances[gs_Input.InstanceIndex];
        gs_BaseVertex = asint(gs_Inst.ArenaOffsets.x >> 6u);

        uint globalLocalCap = (u_Cut.Budgets.w > 0u)
            ? min(u_Cut.Budgets.w, KITE_CDAG_MAX_GPU_NODES)
            : KITE_CDAG_MAX_GPU_NODES;
        gs_LocalCap = (gs_Input.MaxLocalClustersOverride > 0u)
            ? min(gs_Input.MaxLocalClustersOverride, globalLocalCap)
            : globalLocalCap;

        uint hierOff = gs_Inst.ClusterAndReserved.y;
        uint hierSize = gs_Inst.ClusterAndReserved.z;
        bool hasHierFlag = (gs_Inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_CLUSTER_DAG) != 0u;
        bool forceDiscrete = (gs_Input.ForceDiscreteLOD != 0u);
        bool validHier = false;
        GPUClusterDAGHeader hdr;
        hdr.Magic = 0u;
        hdr.Version = 0u;
        hdr.NodeCount = 0u;
        hdr.GroupCount = 0u;
        hdr.RootNodeCount = 0u;
        hdr.LevelCount = 0u;
        hdr.TotalIndexCount = 0u;
        hdr.Flags = 0u;
        hdr.GroupsByteOffset = 0u;
        hdr.NodesByteOffset = 0u;
        hdr.GroupMembersByteOffset = 0u;
        hdr.RootListByteOffset = 0u;
        hdr.IndicesByteOffset = 0u;
        hdr.TotalBlobBytes = 0u;
        hdr.GeometryHashLo = 0u;
        hdr.GeometryHashHi = 0u;

        if (!forceDiscrete && hasHierFlag && hierSize >= 192u &&
            hierOff + hierSize <= u_Cut.FlagsAndArena.y) {
            hdr = KiteLoadDAGHeader(g_GeometryArena, hierOff);
            validHier =
                (hdr.Magic == KITE_CDAG_MAGIC) &&
                (hdr.Version == KITE_CDAG_VERSION) &&
                (hdr.NodeCount >= 1u && hdr.NodeCount <= KITE_CDAG_MAX_GPU_NODES) &&
                (hdr.GroupCount <= KITE_CDAG_MAX_GPU_GROUPS) &&
                (hdr.RootNodeCount >= 1u && hdr.RootNodeCount <= hdr.NodeCount) &&
                (hdr.LevelCount >= 1u && hdr.LevelCount <= KITE_CDAG_MAX_LEVELS) &&
                (hdr.TotalIndexCount > 0u) &&
                (hdr.TotalBlobBytes <= hierSize) &&
                (hdr.IndicesByteOffset + hdr.TotalIndexCount * 4u <= hdr.TotalBlobBytes);
        }

        gs_Header = hdr;
        gs_ValidHier = validHier ? 1u : 0u;
        gs_UseDiscreteFallback = (forceDiscrete || !validHier) ? 1u : 0u;
        if (!validHier && !forceDiscrete) {
            InterlockedAdd(g_OutIndirectCounts[4], 1u);
        }

        gs_ActiveCount = 0u;
        gs_StepsUsed = 0u;
        gs_GroupsRefined = 0u;
        gs_HitTraversalBound = 0u;
        gs_HitOutputBound = 0u;
        gs_CoarserCut = 0u;
        gs_ReservedBase = 0u;
        gs_EmitMode = 0u;
        gs_SelectedDiscreteLOD = 0u;

        if (gs_UseDiscreteFallback == 0u) {
            if (hdr.RootNodeCount > gs_LocalCap) {
                gs_UseDiscreteFallback = 1u;
            } else {
                ResetActiveToRootsLane0(hierOff, hdr.NodeCount, hdr.RootNodeCount, hdr.RootListByteOffset);
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    if (gs_UseDiscreteFallback == 0u && gs_Header.LevelCount >= 2u && gs_Header.GroupCount > 0u) {
        uint hierOff = gs_Inst.ClusterAndReserved.y;
        int startLevel = int(gs_Header.LevelCount) - 2;
        for (int level = startLevel; level >= 0; --level) {
            gs_GroupEligibleWords[gtid] = 0u;
            GroupMemoryBarrierWithGroupSync();

            uint gStart = 0u;
            uint gCount = 0u;
            KiteLoadDAGLevelGroupRange(g_GeometryArena, hierOff, uint(level), gStart, gCount);

            for (uint i = gtid; i < gCount; i += 64u) {
                uint gIdx = gStart + i;
                if (gIdx >= gs_Header.GroupCount) break;
                GPUClusterDAGGroup grp = KiteLoadDAGGroup(g_GeometryArena, hierOff, gs_Header.GroupsByteOffset, gIdx);
                if (grp.ParentCount == 0u || grp.ChildCount == 0u) continue;

                bool allParentsActive = true;
                for (uint p = 0u; p < grp.ParentCount; ++p) {
                    uint pNode = g_GeometryArena.Load(
                        hierOff + gs_Header.GroupMembersByteOffset + (grp.ParentOffset + p) * 4u);
                    if (pNode >= gs_Header.NodeCount ||
                        (gs_ActiveWords[pNode >> 5u] & (1u << (pNode & 31u))) == 0u) {
                        allParentsActive = false;
                        break;
                    }
                }
                if (!allParentsActive) continue;

                float projErr = KiteComputeDAGProjectedError(grp.BoundsSphere, grp.Error, gs_Inst, u_Cut);
                if (projErr > u_Cut.ProjectionParams.y) {
                    InterlockedOr(gs_GroupEligibleWords[gIdx >> 5u], (1u << (gIdx & 31u)));
                }
            }

            GroupMemoryBarrierWithGroupSync();

            if (gtid == 0u) {
                for (uint i = 0u; i < gCount; ++i) {
                    uint gIdx = gStart + i;
                    if (gIdx >= gs_Header.GroupCount) break;
                    if ((gs_GroupEligibleWords[gIdx >> 5u] & (1u << (gIdx & 31u))) == 0u) continue;

                    GPUClusterDAGGroup grp = KiteLoadDAGGroup(g_GeometryArena, hierOff, gs_Header.GroupsByteOffset, gIdx);
                    if (gs_StepsUsed >= u_Cut.Budgets.z) {
                        gs_HitTraversalBound = 1u;
                        gs_CoarserCut = 1u;
                        break;
                    }
                    uint nextActive = gs_ActiveCount - grp.ParentCount + grp.ChildCount;
                    if (nextActive > gs_LocalCap) {
                        gs_HitOutputBound += 1u;
                        gs_CoarserCut = 1u;
                        continue;
                    }

                    for (uint p = 0u; p < grp.ParentCount; ++p) {
                        uint pNode = g_GeometryArena.Load(
                            hierOff + gs_Header.GroupMembersByteOffset + (grp.ParentOffset + p) * 4u);
                        gs_ActiveWords[pNode >> 5u] &= ~(1u << (pNode & 31u));
                    }
                    for (uint c = 0u; c < grp.ChildCount; ++c) {
                        uint cNode = g_GeometryArena.Load(
                            hierOff + gs_Header.GroupMembersByteOffset + (grp.ChildOffset + c) * 4u);
                        gs_ActiveWords[cNode >> 5u] |= (1u << (cNode & 31u));
                    }
                    gs_ActiveCount = nextActive;
                    gs_StepsUsed += 1u;
                    gs_GroupsRefined += 1u;
                }
            }

            GroupMemoryBarrierWithGroupSync();
            if (gs_HitTraversalBound != 0u) {
                break;
            }
        }
    }

    if (gtid == 0u) {
        if (gs_HitTraversalBound != 0u) {
            InterlockedAdd(g_OutIndirectCounts[6], 1u);
        }
        if (gs_HitOutputBound > 0u) {
            InterlockedAdd(g_OutIndirectCounts[7], gs_HitOutputBound);
        }
        if (gs_GroupsRefined > 0u) {
            InterlockedAdd(g_OutIndirectCounts[9], gs_GroupsRefined);
        }

        if (gs_UseDiscreteFallback == 0u) {
            if (gs_ActiveCount == 0u) {
                gs_EmitMode = 0u;
            } else {
                uint baseSlot = 0u;
                if (TryReserveGlobalSlots(gs_ActiveCount, baseSlot)) {
                    gs_ReservedBase = baseSlot;
                    gs_EmitMode = 1u;
                } else {
                    InterlockedAdd(g_OutIndirectCounts[7], 1u);
                    if (TryReserveGlobalSlots(gs_Header.RootNodeCount, baseSlot)) {
                        ResetActiveToRootsLane0(
                            gs_Inst.ClusterAndReserved.y,
                            gs_Header.NodeCount,
                            gs_Header.RootNodeCount,
                            gs_Header.RootListByteOffset);
                        gs_CoarserCut = 1u;
                        gs_ReservedBase = baseSlot;
                        gs_EmitMode = (gs_ActiveCount > 0u) ? 1u : 0u;
                        InterlockedAdd(g_OutIndirectCounts[5], 1u);
                    } else {
                        gs_UseDiscreteFallback = 1u;
                    }
                }
            }
        }

        if (gs_UseDiscreteFallback != 0u) {
            bool filterSubmesh = (gs_Input.Reserved1 & 0x80000000u) != 0u;
            uint filterSlot = gs_Input.Reserved1 & 0x7FFFFFFFu;
            if (filterSubmesh && filterSlot > 0u) {
                gs_EmitMode = 0u;
            } else {
                const uint lod = SelectDiscreteLODLane0(gs_Inst);
                uint4 sl = uint4(gs_Inst.PrimaryGeometryAndMatGen.x,
                                 gs_Inst.PrimaryGeometryAndMatGen.y,
                                 asuint(gs_BaseVertex),
                                 0u);
                if (gs_Inst.ArenaOffsets.w + 64u <= u_Cut.FlagsAndArena.y) {
                    uint4 loaded = KiteLoadGeometryLODSlice(g_GeometryArena, gs_Inst.ArenaOffsets.w, lod);
                    if (loaded.y > 0u) {
                        sl = loaded;
                    }
                }
                const uint totalTris = sl.y / 3u;
                const uint chunkCount = (totalTris + 20u) / 21u; // <= 21 tris/chunk -> <= 63 non-indexed verts (< 64v / < 128t invariant)
                uint baseSlot = 0u;
                if (chunkCount > 0u && TryReserveGlobalSlots(chunkCount, baseSlot)) {
                    gs_ReservedBase = baseSlot;
                    gs_EmitMode = 2u;
                    gs_SelectedDiscreteLOD = lod;
                    gs_DiscreteSlice = sl;
                    gs_DiscreteChunkCount = chunkCount;
                    InterlockedAdd(g_OutIndirectCounts[3], 1u);
                } else {
                    gs_EmitMode = 0u;
                    gs_DiscreteChunkCount = 0u;
                    InterlockedAdd(g_OutIndirectCounts[8], 1u);
                }
            }
        }

        if (gs_EmitMode == 1u) {
            InterlockedAdd(g_OutIndirectCounts[2], 1u);
            InterlockedAdd(g_OutIndirectCounts[10], gs_ActiveCount);
            uint running = 0u;
            for (uint w = 0u; w < KITE_CDAG_ACTIVE_WORDS; ++w) {
                gs_WordPrefix[w] = running;
                running += countbits(gs_ActiveWords[w]);
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    if (gs_EmitMode == 2u) {
        const uint4 sl = gs_DiscreteSlice;
        const uint totalTris = sl.y / 3u;
        const int bv = asint(sl.z);
        const uint gen = KitePackDAGGeometryGeneration(gs_Inst.IdentityAndGeneration.w, gs_SelectedDiscreteLOD, KITE_CDAG_INVALID_INDEX);

        for (uint c = gtid; c < gs_DiscreteChunkCount; c += 64u) {
            const uint firstTri = c * 21u;
            const uint chunkTris = min(21u, totalTris - firstTri);
            const uint chunkBaseIndex = sl.x + firstTri * 3u;
            const uint chunkIndexCount = chunkTris * 3u;
            const uint slot = gs_ReservedBase + c;
            if (chunkTris == 0u || slot >= u_Cut.Budgets.y) {
                continue;
            }

            DrawIndexedCommand cmd;
            cmd.indexNum = chunkIndexCount;
            cmd.instanceNum = 1u;
            cmd.baseIndex = chunkBaseIndex;
            cmd.baseVertex = bv;
            cmd.baseInstance = slot;
            g_OutIndirectArgs[slot] = cmd;
            g_OutDrawLookup[slot] = slot;

            VisDrawRecord vr;
            vr.InstanceIndex = gs_Input.InstanceIndex;
            vr.ClusterIndex = KITE_CDAG_INVALID_INDEX;
            vr.BaseIndex = chunkBaseIndex;
            vr.BaseVertex = bv;
            vr.MaterialIndex = gs_Input.MaterialIndex;
            vr.MaterialFlags = gs_Input.MaterialFlags;
            vr.PartitionID = gs_Input.PartitionBase + slot;
            vr.GeometryGeneration = gen;
            g_OutVisDrawRecords[slot] = vr;

            GPUSelectedCluster sc;
            sc.InstanceIndex = gs_Input.InstanceIndex;
            sc.ClusterIndex = KITE_CDAG_INVALID_INDEX;
            sc.FirstIndex = chunkBaseIndex;
            sc.IndexCount = chunkIndexCount;
            sc.BaseVertex = bv;
            sc.MaterialIndex = gs_Input.MaterialIndex;
            sc.Flags = KITE_SELECTED_CLUSTER_DISCRETE_FB;
            sc.GeometryGeneration = gen;
            g_OutSelectedClusters[slot] = sc;
        }
        return;
    }

    if (gs_EmitMode != 1u) {
        return;
    }

    uint hierOff = gs_Inst.ClusterAndReserved.y;
    uint arenaIndexBase = (hierOff + gs_Header.IndicesByteOffset) >> 2u;

    for (uint pass = 0u; pass < 2u; ++pass) {
        uint w = gtid * 2u + pass;
        uint mask = gs_ActiveWords[w];
        uint localOff = gs_WordPrefix[w];
        while (mask != 0u) {
            uint bit = firstbitlow(mask);
            mask &= ~(1u << bit);
            uint ni = (w << 5u) + bit;
            uint slot = gs_ReservedBase + localOff;
            localOff += 1u;

            if (slot < u_Cut.Budgets.y && ni < gs_Header.NodeCount) {
                GPUClusterDAGNode node = KiteLoadDAGNode(g_GeometryArena, hierOff, gs_Header.NodesByteOffset, ni);
                uint firstIndex = arenaIndexBase + node.IndexRangeAndMeta.x;
                uint idxCount = node.IndexRangeAndMeta.y;
                uint gen = KitePackDAGGeometryGeneration(gs_Inst.IdentityAndGeneration.w, node.IndexRangeAndMeta.z, ni);

                DrawIndexedCommand cmd;
                cmd.indexNum = idxCount;
                cmd.instanceNum = 1u;
                cmd.baseIndex = firstIndex;
                cmd.baseVertex = gs_BaseVertex;
                cmd.baseInstance = slot;
                g_OutIndirectArgs[slot] = cmd;
                g_OutDrawLookup[slot] = slot;

                VisDrawRecord vr;
                vr.InstanceIndex = gs_Input.InstanceIndex;
                vr.ClusterIndex = ni;
                vr.BaseIndex = firstIndex;
                vr.BaseVertex = gs_BaseVertex;
                vr.MaterialIndex = gs_Input.MaterialIndex;
                vr.MaterialFlags = gs_Input.MaterialFlags;
                vr.PartitionID = gs_Input.PartitionBase + slot;
                vr.GeometryGeneration = gen;
                g_OutVisDrawRecords[slot] = vr;

                GPUSelectedCluster sc;
                sc.InstanceIndex = gs_Input.InstanceIndex;
                sc.ClusterIndex = ni;
                sc.FirstIndex = firstIndex;
                sc.IndexCount = idxCount;
                sc.BaseVertex = gs_BaseVertex;
                sc.MaterialIndex = gs_Input.MaterialIndex;
                sc.Flags = (gs_CoarserCut != 0u) ? KITE_SELECTED_CLUSTER_COARSER_CUT : 0u;
                sc.GeometryGeneration = gen;
                g_OutSelectedClusters[slot] = sc;
            }
        }
    }
}

[numthreads(1, 1, 1)]
void CSFinalizeMeshTaskArg() {
    uint count = min(g_OutIndirectCounts[0], u_Cut.Budgets.y);
    DrawMeshTasksCommand cmd;
    cmd.DispatchX = (count > 0u) ? ((count + 31u) >> 5u) : 0u;
    cmd.DispatchY = 1u;
    cmd.DispatchZ = 1u;
    cmd.SelectedClusterCount = count;
    g_OutMeshTaskArg[0] = cmd;
}
