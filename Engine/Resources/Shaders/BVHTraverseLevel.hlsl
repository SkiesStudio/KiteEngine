#include "KiteDepthCommon.hlsli"
#include "GPUInstancePreCull.hlsli"
#include "ClusterDAGCommon.hlsli"
#include "VirtualGeometryStreamingCommon.hlsli"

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
    uint Phase;
    uint Pad0;
    uint Pad1;
    uint Pad2;
};
[[vk::push_constant]] BVHTraversePushConstants_t g_BVHPush;
#define u_SrcQueue      (g_BVHPush.SrcQueue)
#define u_DstQueue      (g_BVHPush.DstQueue)
#define u_LevelPass     (g_BVHPush.LevelPass)
#define u_MaxQueueNodes (g_BVHPush.MaxQueueNodes)
#define u_Phase         (g_BVHPush.Phase)
#define u_Pad0          (g_BVHPush.Pad0)
#define u_Pad1          (g_BVHPush.Pad1)
#define u_Pad2          (g_BVHPush.Pad2)
#else
cbuffer BVHTraversePushConstants : register(b0, space0) {
    uint u_SrcQueue;
    uint u_DstQueue;
    uint u_LevelPass;
    uint u_MaxQueueNodes;
    uint u_Phase;
    uint u_Pad0;
    uint u_Pad1;
    uint u_Pad2;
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
RWStructuredBuffer<uint>                 g_QueueCounts         : register(u8, space2); // [0..15] DAGQueueRoutingTelemetry
RWStructuredBuffer<GPUBVHQueueNode>      g_DeferredNodeQueue   : register(u9, space2);
RWStructuredBuffer<uint>                 g_SWClusterQueue      : register(u10, space2);
RWStructuredBuffer<uint>                 g_HWClusterQueue      : register(u11, space2);
RWStructuredBuffer<uint>                 g_ProgrammableQueue   : register(u12, space2);
#if !defined(KITE_BVH_TRAVERSE_PASS)
RWStructuredBuffer<GPUBVHDispatchArg>    g_BVHDispatchArgs     : register(u13, space2); // [0]=A,[1]=B,[2]=Phase2Seed,[3]=SW,[4]=HW,[5]=Prog
#endif
StructuredBuffer<DAGCutConstants>        g_CutConstants            : register(t14, space2);
StructuredBuffer<DAGInstanceInput>       g_DAGInputs               : register(t15, space2);
RWStructuredBuffer<uint>                 g_VGPageReqHashKeys       : register(u16, space2);
RWStructuredBuffer<uint>                 g_VGPageReqHashPriorities : register(u17, space2);

StructuredBuffer<GPUInstanceData>        g_Instances           : register(t0, space8);
ByteAddressBuffer                        g_GeometryArena       : register(t1, space8);
Texture2D<float>                         g_HiZLevels[16]       : register(t2, space8);
ByteAddressBuffer                        g_DeformedArena       : register(t18, space8);
StructuredBuffer<GPUPageTableEntry>      g_VGPageTable         : register(t19, space8);
StructuredBuffer<uint>                   g_VGGroupResidencyMask : register(t20, space8);
StructuredBuffer<uint>                   g_VGClusterPageMap    : register(t21, space8);
StructuredBuffer<uint>                   g_VGGroupPageMap      : register(t22, space8);
StructuredBuffer<GPUInstanceStreamingDesc> g_VGInstanceStreaming : register(t23, space8);
StructuredBuffer<GPUFoliageInstanceMeta>   g_FoliageMeta         : register(t24, space8);

StructuredBuffer<GPUInstanceCullMeta> g_CullMeta : register(t25, space8);

float KiteLoadHiZMip(uint mip, uint2 coord) {
    int3 p = int3(int2(coord), 0);
    switch (mip) {
    case 0u:  return g_HiZLevels[0].Load(p);
    case 1u:  return g_HiZLevels[1].Load(p);
    case 2u:  return g_HiZLevels[2].Load(p);
    case 3u:  return g_HiZLevels[3].Load(p);
    case 4u:  return g_HiZLevels[4].Load(p);
    case 5u:  return g_HiZLevels[5].Load(p);
    case 6u:  return g_HiZLevels[6].Load(p);
    case 7u:  return g_HiZLevels[7].Load(p);
    case 8u:  return g_HiZLevels[8].Load(p);
    case 9u:  return g_HiZLevels[9].Load(p);
    case 10u: return g_HiZLevels[10].Load(p);
    case 11u: return g_HiZLevels[11].Load(p);
    case 12u: return g_HiZLevels[12].Load(p);
    case 13u: return g_HiZLevels[13].Load(p);
    case 14u: return g_HiZLevels[14].Load(p);
    default:  return g_HiZLevels[15].Load(p);
    }
}

bool KiteBVHIsOccludedByHiZ(DAGCutConstants cut, GPUInstanceData inst, float3 bMin, float3 bMax, bool usePrev) {
    if (cut.HiZParams.x < 1.0f || cut.HiZParams.y < 1.0f || cut.HiZParams.z < 1.0f) {
        return false;
    }
    if (!all(isfinite(bMin)) || !all(isfinite(bMax)) ||
        bMin.x > bMax.x || bMin.y > bMax.y || bMin.z > bMax.z) {
        return false;
    }
    KiteDAGInflateLocalAABB(inst, bMin, bMax);

    float4 c0 = usePrev ? cut.PrevViewProjCol0 : cut.ViewProjCol0;
    float4 c1 = usePrev ? cut.PrevViewProjCol1 : cut.ViewProjCol1;
    float4 c2 = usePrev ? cut.PrevViewProjCol2 : cut.ViewProjCol2;
    float4 c3 = usePrev ? cut.PrevViewProjCol3 : cut.ViewProjCol3;

    float3 minNDC = float3(1e9f, 1e9f, 1e9f);
    float3 maxNDC = float3(-1e9f, -1e9f, -1e9f);
    [unroll]
    for (uint i = 0u; i < 8u; ++i) {
        float3 lp = float3(
            (i & 1u) != 0u ? bMax.x : bMin.x,
            (i & 2u) != 0u ? bMax.y : bMin.y,
            (i & 4u) != 0u ? bMax.z : bMin.z);
        float4 wp = usePrev ? KiteInstanceTransformPrevPoint(inst, lp) : KiteInstanceTransformPoint(inst, lp);
        float4 clip = c0 * wp.x + c1 * wp.y + c2 * wp.z + c3 * wp.w;
        if (!all(isfinite(clip)) || clip.w <= 1e-4f || clip.z <= 0 || clip.z >= clip.w) {
            return false; // Near-plane cross or invalid projection fails open
        }
        float3 ndc = clip.xyz / clip.w;
        minNDC = min(minNDC, ndc);
        maxNDC = max(maxNDC, ndc);
    }

    float objMaxZ = saturate(maxNDC.z);
    float2 uvMin = saturate(float2(minNDC.x * 0.5f + 0.5f, 0.5f - maxNDC.y * 0.5f));
    float2 uvMax = saturate(float2(maxNDC.x * 0.5f + 0.5f, 0.5f - minNDC.y * 0.5f));

    uint W = max((uint)cut.HiZParams.x, 1u);
    uint H = max((uint)cut.HiZParams.y, 1u);
    uint maxMip = min(max((uint)cut.HiZParams.z, 1u) - 1u, 15u);

    int minPx = clamp((int)floor(uvMin.x * (float)W) - 1, 0, (int)W - 1);
    int maxPx = clamp((int)ceil(uvMax.x * (float)W) + 1, 0, (int)W - 1);
    int minPy = clamp((int)floor(uvMin.y * (float)H) - 1, 0, (int)H - 1);
    int maxPy = clamp((int)ceil(uvMax.y * (float)H) + 1, 0, (int)H - 1);

    uint mip = 0u;
    [loop]
    for (uint l = 0u; l <= maxMip; ++l) {
        mip = l;
        if ((((uint)maxPx >> l) - ((uint)minPx >> l)) <= 1u &&
            (((uint)maxPy >> l) - ((uint)minPy >> l)) <= 1u) {
            break;
        }
    }

    if (((uint)maxPx >> mip) - ((uint)minPx >> mip) > 1u ||
        ((uint)maxPy >> mip) - ((uint)minPy >> mip) > 1u) return false;
    uint2 mipDim = max(uint2(1u, 1u), uint2(W, H) >> mip);
    uint tx0 = min((uint)minPx >> mip, mipDim.x - 1u);
    uint tx1 = min((uint)maxPx >> mip, mipDim.x - 1u);
    uint ty0 = min((uint)minPy >> mip, mipDim.y - 1u);
    uint ty1 = min((uint)maxPy >> mip, mipDim.y - 1u);

    float z00 = KiteLoadHiZMip(mip, uint2(tx0, ty0));
    float z10 = KiteLoadHiZMip(mip, uint2(tx1, ty0));
    float z01 = KiteLoadHiZMip(mip, uint2(tx0, ty1));
    float z11 = KiteLoadHiZMip(mip, uint2(tx1, ty1));
    if (!all(isfinite(float4(z00, z10, z01, z11)))) return false;
    float hizMin = min(min(z00, z10), min(z01, z11));
    if (!isfinite(hizMin) || KiteIsSkyDepth(hizMin)) {
        return false;
    }
    return objMaxZ < (hizMin - cut.CullThresholds.x);
}

uint GetEffectiveArgCapacity(DAGCutConstants cut) {
    return (cut.FlagsAndArena.w > 0u) ? min(cut.FlagsAndArena.w, cut.Budgets.y) : cut.Budgets.y;
}

bool PushQueueNode(uint queueIdx, uint inputIdx, uint nodeOrTag, uint maxQueueNodes) {
    uint qSlot = 0u;
    InterlockedAdd(g_QueueCounts[queueIdx], 1u, qSlot);
    if (qSlot >= maxQueueNodes) {
        InterlockedAdd(g_QueueCounts[2u + queueIdx], 1u);
        InterlockedAdd(g_QueueCounts[30], 1u); // Instance telemetry, both phases
        InterlockedAdd(g_OutIndirectCounts[7], 1u);
        return false;
    }
    GPUBVHQueueNode qn;
    qn.InputIndex = inputIdx;
    qn.BVHNodeOrTag = nodeOrTag;
    if (queueIdx == 0u) {
        g_NodeQueueA[qSlot] = qn;
    } else {
        g_NodeQueueB[qSlot] = qn;
    }
    return true;
}

void PushDeferredNode(uint inputIdx, uint nodeOrTag, uint maxQueueNodes) {
    uint dSlot = 0u;
    InterlockedAdd(g_QueueCounts[4], 1u, dSlot);
    if (dSlot >= maxQueueNodes) {
        InterlockedAdd(g_QueueCounts[5], 1u);
        InterlockedAdd(g_OutIndirectCounts[7], 1u);
        return;
    }
    GPUBVHQueueNode qn;
    qn.InputIndex = inputIdx;
    qn.BVHNodeOrTag = nodeOrTag;
    g_DeferredNodeQueue[dSlot] = qn;
}

void EnqueueClassifiedCluster(DAGCutConstants cut, uint slot, uint qKind) {
    if (qKind == KITE_CLUSTER_QUEUE_SW) {
        uint qIdx = 0u;
        InterlockedAdd(g_QueueCounts[6], 1u, qIdx);
        if (qIdx < cut.Budgets.y) {
            g_SWClusterQueue[qIdx] = slot;
        }
    } else if (qKind == KITE_CLUSTER_QUEUE_PROGRAMMABLE) {
        uint qIdx = 0u;
        InterlockedAdd(g_QueueCounts[8], 1u, qIdx);
        if (qIdx < cut.Budgets.y) {
            g_ProgrammableQueue[qIdx] = slot;
        }
    } else {
        uint qIdx = 0u;
        InterlockedAdd(g_QueueCounts[7], 1u, qIdx);
        if (qIdx < cut.Budgets.y) {
            g_HWClusterQueue[qIdx] = slot;
        }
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
    float3 lodCamPos = KiteResolveDAGLODCameraPos(cut);
    float dist = max(length(inst.WorldBoundsSphere.xyz - lodCamPos) - inst.WorldBoundsSphere.w,
                     max(cut.CameraPosAndNear.w, 1e-4));
    float projScalePixels = KiteResolveDAGLODProjScalePixels(cut);
    float errThresholdPx = cut.ProjectionParams.y;
    bool isPersp = KiteResolveDAGLODIsPerspective(cut);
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

void EmitSelectedClusterVPAG(
    DAGCutConstants cut,
    DAGInstanceInput inp,
    GPUInstanceData inst,
    uint dagNodeIdx,
    GPUClusterDAGNode node,
    uint indicesBaseOffset,
    bool hasExpandedIndices,
    bool useVPAG,
    uint vpagPageByteOffset,
    uint vpagLocalClusterIdx,
    bool vpagCoarserFallback)
{
    uint argCap = GetEffectiveArgCapacity(cut);
    uint slot = 0u;
    InterlockedAdd(g_OutIndirectCounts[0], 1u, slot);
    if (slot >= cut.Budgets.y) {
        InterlockedAdd(g_OutIndirectCounts[8], 1u);
        InterlockedAdd(g_QueueCounts[31], 1u);
        return;
    }

    uint firstIndex = useVPAG
        ? vpagPageByteOffset
        : (hasExpandedIndices
            ? (((inst.ClusterAndReserved.y + indicesBaseOffset) >> 2u) + node.IndexRangeAndMeta.x)
            : node.IndexRangeAndMeta.x);
    uint idxCount = node.IndexRangeAndMeta.y;
    int baseVertex = useVPAG ? asint(dagNodeIdx) : asint(inst.ArenaOffsets.x >> 6u);
    uint clusterIdx = useVPAG ? vpagLocalClusterIdx : dagNodeIdx;
    uint gen = KitePackDAGGeometryGeneration(inst.IdentityAndGeneration.w, node.IndexRangeAndMeta.z, dagNodeIdx);
    bool forceVPAGSW = useVPAG && ((cut.FlagsAndArena.x & KITE_DAG_CUT_FLAG_FORCE_VPAG_SW) != 0u);

    if (slot < argCap) {
        DrawIndexedCommand cmd;
        cmd.indexNum = forceVPAGSW ? 0u : idxCount;
        cmd.instanceNum = forceVPAGSW ? 0u : 1u;
        cmd.baseIndex = firstIndex;
        cmd.baseVertex = baseVertex;
        cmd.baseInstance = slot;
        g_OutIndirectArgs[slot] = cmd;
        g_OutDrawLookup[slot] = slot;
    }

    VisDrawRecord vr;
    vr.InstanceIndex = inp.InstanceIndex;
    vr.ClusterIndex = clusterIdx;
    vr.BaseIndex = firstIndex;
    vr.BaseVertex = baseVertex;
    vr.MaterialIndex = inp.MaterialIndex;
    vr.MaterialFlags = inp.MaterialFlags | (useVPAG ? KITE_VIS_MATERIAL_FLAG_VPAG_PAGE_POOL : 0u);
    vr.PartitionID = inp.PartitionBase + slot;
    vr.GeometryGeneration = gen;
    g_OutVisDrawRecords[slot] = vr;

    uint qKind = forceVPAGSW ? KITE_CLUSTER_QUEUE_SW : KiteClassifyClusterQueue(node, inst, inp, cut);
    bool isDeformed = (inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_DEFORMED_ARENA) != 0u;
    bool queueRouteOn = (cut.FlagsAndArena.x & KITE_DAG_CUT_FLAG_ENABLE_QUEUE_ROUTE) != 0u;
    bool isTessellated = queueRouteOn &&
                         ((cut.FlagsAndArena.x & KITE_DAG_CUT_FLAG_ENABLE_TESSELLATION) != 0u) &&
                         ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_DISPLACEMENT) != 0u) &&
                         ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_WPO) == 0u) &&
                         ((inp.MaterialFlags & 2u) == 0u || (inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_DISPLACEMENT) != 0u) &&
                         KiteClusterWithinTessellationRange(node, inst, inp, cut);
    if (isTessellated) {
        qKind = KITE_CLUSTER_QUEUE_PROGRAMMABLE;
    }
    bool progSW = !isTessellated && queueRouteOn &&
                  ((cut.FlagsAndArena.x & KITE_DAG_CUT_FLAG_ENABLE_PROG_SW) != 0u) &&
                  (qKind == KITE_CLUSTER_QUEUE_PROGRAMMABLE);
    bool stdSW = !isTessellated && (forceVPAGSW || (queueRouteOn && qKind == KITE_CLUSTER_QUEUE_SW));

    GPUSelectedCluster sc;
    sc.InstanceIndex = inp.InstanceIndex;
    sc.ClusterIndex = clusterIdx;
    sc.FirstIndex = firstIndex;
    sc.IndexCount = idxCount;
    sc.BaseVertex = baseVertex;
    sc.MaterialIndex = inp.MaterialIndex;
    sc.Flags = (((stdSW || progSW || isTessellated) ? KITE_SELECTED_CLUSTER_SW_RASTER : 0u) |
        (progSW ? KITE_SELECTED_CLUSTER_SW_PROG : 0u) |
        (isTessellated ? KITE_SELECTED_CLUSTER_TESSELLATED : 0u) |
        (isDeformed ? KITE_SELECTED_CLUSTER_DEFORMED_ARENA : 0u) |
        (useVPAG ? KITE_SELECTED_CLUSTER_VPAG_PAGE_POOL : 0u) |
        (vpagCoarserFallback ? KITE_SELECTED_CLUSTER_COARSER_CUT : 0u));
    sc.GeometryGeneration = gen;
    g_OutSelectedClusters[slot] = sc;

    InterlockedAdd(g_OutIndirectCounts[10], 1u);
    if (u_Phase == 1u) {
        InterlockedAdd(g_QueueCounts[13], 1u);
    }
    EnqueueClassifiedCluster(cut, slot, qKind);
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
    EmitSelectedClusterVPAG(cut, inp, inst, dagNodeIdx, node, indicesBaseOffset, hasExpandedIndices, false, 0u, 0u, false);
}

#if !defined(KITE_BVH_TRAVERSE_PASS)

[numthreads(64, 1, 1)]
void CSClear(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    DAGCutConstants cut = g_CutConstants[0];
    if (idx < KITE_CDAG_TELEMETRY_COUNT) {
        g_OutIndirectCounts[idx] = 0u;
        g_QueueCounts[idx] = 0u;
    }
    if (idx >= 16u && idx < 32u) g_QueueCounts[idx] = 0u;
    if (idx < 6u) {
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

#endif
#include "ClusterDAGInstancePreCull.hlsl"

[numthreads(64, 1, 1)]
void CSSeedRootQueue(uint3 tid : SV_DispatchThreadID) {
    DAGCutConstants cut = g_CutConstants[0];
    if ((tid.x & 63u) == 0u) InterlockedAdd(g_QueueCounts[M50_SEED_GROUPS], 1u);
    const bool retest = u_Phase != 0u;
    const bool compacted = !retest && u_LevelPass == 1u;
    uint count = retest ? min(g_QueueCounts[M50_DEFERRED], u_DstQueue) :
        (compacted ? g_QueueCounts[M50_COMPACTED] : cut.Budgets.x);
    if (tid.x >= count) return;
    KiteCountInstances(M50_SEED_THREADS);
    uint idx = tid.x;
    if (retest) idx = g_QueueCounts[KiteDeferredBase(cut.Budgets.x) + tid.x];
    if (compacted) idx = g_QueueCounts[KiteIDBase(cut.Budgets.x) + tid.x];
    DAGInstanceInput inp = g_DAGInputs[idx];
    GPUInstanceData inst = g_Instances[inp.InstanceIndex];
    if (retest) {
        if (KiteBVHIsOccludedByHiZ(cut, inst, inst.LocalBoundsMinAndScale.xyz, inst.LocalBoundsMaxAndPad.xyz, false)) {
            KiteCountInstances(M50_HIZ);
            return;
        }
        KiteCountInstances(M50_VISIBLE);
        KiteCountInstances(M50_RECOVERED);
    } else if (!compacted && !KiteAdmitInstance(cut, idx, inp, inst)) return;

    uint hierOff = inst.ClusterAndReserved.y;
    uint hierSize = inst.ClusterAndReserved.z;
    bool isDeformed = (inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_DEFORMED_ARENA) != 0u;
    bool hasHierFlag = (inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_CLUSTER_DAG) != 0u;
    bool forceDiscrete = (inp.ForceDiscreteLOD != 0u);
    bool enableHiZ = (cut.FlagsAndArena.x & (KITE_DAG_CUT_FLAG_ENABLE_HIZ | M50_INSTANCE_HIZ)) ==
        KITE_DAG_CUT_FLAG_ENABLE_HIZ;
    bool inArenaBounds = isDeformed ? true : (hierOff + hierSize <= cut.FlagsAndArena.y);

    if (!forceDiscrete && hasHierFlag && hierSize >= 64u && inArenaBounds) {
        uint magic = isDeformed ? g_DeformedArena.Load(hierOff + 0u) : g_GeometryArena.Load(hierOff + 0u);
        if (magic == KITE_CBVH_MAGIC) {
            KiteClusterBVHHeader bh;
            if (isDeformed) {
                bh = KiteLoadClusterBVHHeader(g_DeformedArena, hierOff);
            } else {
                bh = KiteLoadClusterBVHHeader(g_GeometryArena, hierOff);
            }
            bool validBVH =
                (bh.Magic == KITE_CBVH_MAGIC) &&
                (bh.Version == KITE_CBVH_VERSION) &&
                (bh.BVHNodeCount > 0u) &&
                (bh.RootBVHNodeIndex < bh.BVHNodeCount) &&
                (bh.TotalDAGNodeCount > 0u) &&
                (bh.TotalBlobBytes <= hierSize);
            if (validBVH) {
                InterlockedAdd(g_OutIndirectCounts[2], 1u);
                if (enableHiZ && cut.HiZParams.w > 0.5f &&
                    KiteBVHIsOccludedByHiZ(cut, inst, inst.LocalBoundsMinAndScale.xyz, inst.LocalBoundsMaxAndPad.xyz, true)) {
                    PushDeferredNode(idx, bh.RootBVHNodeIndex, u_MaxQueueNodes);
                    InterlockedAdd(g_OutIndirectCounts[11], 1u);
                    return;
                }
                if (PushQueueNode(0u, idx, bh.RootBVHNodeIndex, u_MaxQueueNodes))
                    KiteCountInstances(M50_ROOTS);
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
                    if (PushQueueNode(0u, idx, KITE_BVH_QUEUE_LEGACY_CDAG_BIT | (c * 4u), u_MaxQueueNodes))
                        KiteCountInstances(M50_ROOTS);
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
    bool enableProgSW = (cut.FlagsAndArena.x & KITE_DAG_CUT_FLAG_ENABLE_PROG_SW) != 0u;
    bool isCutout = ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_CUTOUT) != 0u) ||
                    ((inp.MaterialFlags & KITE_VIS_MATERIAL_FLAG_CUTOUT) != 0u);
    bool isGraphOrCustomWPO = ((inp.MaterialFlags & 2u) != 0u) ||
                              ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_WPO) != 0u);
    uint discreteQueueKind = KITE_CLUSTER_QUEUE_HW;
    uint discreteExtraFlags = 0u;
    bool isDiscreteTess = ((cut.FlagsAndArena.x & KITE_DAG_CUT_FLAG_ENABLE_TESSELLATION) != 0u) &&
                          ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_DISPLACEMENT) != 0u) &&
                          ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_WPO) == 0u) &&
                          ((inp.Reserved0 & 0x10000u) == 0u);
    const uint maxChunkTris = (isDiscreteTess && totalTris <= 2048u) ? 4u : 21u;
    uint chunkCount = (totalTris + maxChunkTris - 1u) / maxChunkTris;
    if (chunkCount == 0u) {
        return;
    }
    if (isDiscreteTess) {
        discreteQueueKind = KITE_CLUSTER_QUEUE_PROGRAMMABLE;
        discreteExtraFlags = KITE_SELECTED_CLUSTER_SW_RASTER | KITE_SELECTED_CLUSTER_TESSELLATED;
    } else if (!enableProgSW) {
        bool isProgrammable = isCutout || isGraphOrCustomWPO || (inst.LocalBoundsMaxAndPad.w > 0.0f);
        discreteQueueKind = isProgrammable ? KITE_CLUSTER_QUEUE_PROGRAMMABLE : KITE_CLUSTER_QUEUE_HW;
    } else if (isCutout && !isGraphOrCustomWPO && cut.CullThresholds.z > 0.0f) {
        GPUClusterDAGNode approxNode = (GPUClusterDAGNode)0;
        approxNode.SelfSphere = float4(
            0.5f * (inst.LocalBoundsMinAndScale.xyz + inst.LocalBoundsMaxAndPad.xyz),
            0.5f * length(inst.LocalBoundsMaxAndPad.xyz - inst.LocalBoundsMinAndScale.xyz));
        approxNode.IndexRangeAndMeta.y = max(totalTris, 1u) * 3u;
        if (KiteClassifyClusterQueue(approxNode, inst, inp, cut) == KITE_CLUSTER_QUEUE_PROGRAMMABLE) {
            discreteQueueKind = KITE_CLUSTER_QUEUE_PROGRAMMABLE;
            discreteExtraFlags = KITE_SELECTED_CLUSTER_SW_RASTER | KITE_SELECTED_CLUSTER_SW_PROG;
        }
    }

    uint argCap = GetEffectiveArgCapacity(cut);
    uint gen = KitePackDAGGeometryGeneration(inst.IdentityAndGeneration.w, lod, KITE_CDAG_INVALID_INDEX);
    int bv = asint(sl.z);
    uint emittedAny = 0u;
    for (uint c = 0u; c < chunkCount; ++c) {
        uint firstTri = c * maxChunkTris;
        uint chunkTris = min(maxChunkTris, totalTris - firstTri);
        uint chunkBaseIndex = sl.x + firstTri * 3u;
        uint chunkIndexCount = chunkTris * 3u;
        if (chunkTris == 0u) continue;

        uint slot = 0u;
        InterlockedAdd(g_OutIndirectCounts[0], 1u, slot);
        if (slot >= cut.Budgets.y) {
            InterlockedAdd(g_OutIndirectCounts[8], 1u);
            InterlockedAdd(g_QueueCounts[31], 1u);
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
        sc.Flags = KITE_SELECTED_CLUSTER_DISCRETE_FB | discreteExtraFlags;
        sc.GeometryGeneration = gen;
        g_OutSelectedClusters[slot] = sc;

        EnqueueClassifiedCluster(cut, slot, discreteQueueKind);
    }
    if (emittedAny != 0u) {
        InterlockedAdd(g_OutIndirectCounts[3], 1u);
    }
}

#if !defined(KITE_BVH_TRAVERSE_PASS)
[numthreads(1, 1, 1)]
void CSPreparePhase2() {
    g_QueueCounts[0] = 0u;
    g_QueueCounts[1] = 0u;
    g_QueueCounts[2] = 0u;
    g_QueueCounts[3] = 0u;
    // SW raster consumes both phases after the second hardware raster.
    bool instanceRetest = (g_CutConstants[0].FlagsAndArena.x & M50_INSTANCE_HIZ) != 0u;
    if (!instanceRetest) {
        g_QueueCounts[6] = 0u;
        g_QueueCounts[7] = 0u;
        g_QueueCounts[8] = 0u;
    }
    g_QueueCounts[13] = 0u;
    g_OutIndirectCounts[14] = 0u;
    g_OutIndirectCounts[15] = 0u;

    uint deferredCount = instanceRetest ? min(g_QueueCounts[M50_DEFERRED], u_DstQueue) :
        min(g_QueueCounts[4], u_MaxQueueNodes);
    GPUBVHDispatchArg disp;
    disp.DispatchX = (deferredCount > 0u) ? ((deferredCount + 63u) >> 6u) : 0u;
    disp.DispatchY = 1u;
    disp.DispatchZ = 1u;
    disp.ActiveCount = deferredCount;
    g_BVHDispatchArgs[2] = disp;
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
    if (u_Phase == 0u) {
        g_QueueCounts[12] = count;
    }

    uint swCount = min(g_QueueCounts[6], cut.Budgets.y);
    uint hwCount = min(g_QueueCounts[7], cut.Budgets.y);
    uint progCount = min(g_QueueCounts[8], cut.Budgets.y);
    g_QueueCounts[6] = swCount;
    g_QueueCounts[7] = hwCount;
    g_QueueCounts[8] = progCount;
    g_OutIndirectCounts[14] = swCount;
    g_OutIndirectCounts[15] = hwCount;

    DrawMeshTasksCommand cmd;
    cmd.DispatchX = (count > 0u) ? ((count + 31u) >> 5u) : 0u;
    cmd.DispatchY = 1u;
    cmd.DispatchZ = 1u;
    cmd.SelectedClusterCount = count;
    g_OutMeshTaskArg[0] = cmd;

    GPUBVHDispatchArg swArg;
    swArg.DispatchX = swCount;
    swArg.DispatchY = 1u;
    swArg.DispatchZ = 1u;
    swArg.ActiveCount = swCount;
    // SW launches one group per cluster. Split oversized queues into
    // 64-wide rows and invalidate only the (at most 63) unused slots.
    if (swCount > 65535u) {
        swArg.DispatchX = 64u;
        swArg.DispatchY = (swCount + 63u) >> 6u;
        uint capacity, stride;
        g_SWClusterQueue.GetDimensions(capacity, stride);
        for (uint i = swCount; i < min(capacity, swArg.DispatchY * 64u); ++i)
            g_SWClusterQueue[i] = 0xFFFFFFFFu;
    }
    g_BVHDispatchArgs[3] = swArg;

    GPUBVHDispatchArg hwArg;
    hwArg.DispatchX = (hwCount > 0u) ? ((hwCount + 31u) >> 5u) : 0u;
    hwArg.DispatchY = 1u;
    hwArg.DispatchZ = 1u;
    hwArg.ActiveCount = hwCount;
    g_BVHDispatchArgs[4] = hwArg;

    GPUBVHDispatchArg progArg;
    progArg.DispatchX = ((cut.FlagsAndArena.x & KITE_DAG_CUT_FLAG_ENABLE_PROG_SW) != 0u)
        ? progCount
        : ((progCount > 0u) ? ((progCount + 31u) >> 5u) : 0u);
    progArg.DispatchY = 1u;
    progArg.DispatchZ = 1u;
    progArg.ActiveCount = progCount;
    if (progArg.DispatchX > 65535u) {
        progArg.DispatchX = 64u;
        progArg.DispatchY = (progCount + 63u) >> 6u;
        uint capacity, stride;
        g_ProgrammableQueue.GetDimensions(capacity, stride);
        for (uint i = progCount; i < min(capacity, progArg.DispatchY * 64u); ++i)
            g_ProgrammableQueue[i] = 0xFFFFFFFFu;
    }
    g_BVHDispatchArgs[5] = progArg;
}

#else // KITE_BVH_TRAVERSE_PASS

[numthreads(64, 1, 1)]
void CSSeedPhase2Queue(uint3 tid : SV_DispatchThreadID) {
    uint deferredCount = min(g_QueueCounts[4], u_MaxQueueNodes);
    if (tid.x >= deferredCount) {
        return;
    }

    GPUBVHQueueNode item = g_DeferredNodeQueue[tid.x];
    DAGCutConstants cut = g_CutConstants[0];
    if (item.InputIndex >= cut.Budgets.x) {
        return;
    }

    DAGInstanceInput inp = g_DAGInputs[item.InputIndex];
    GPUInstanceData inst = g_Instances[inp.InstanceIndex];
    uint hierOff = inst.ClusterAndReserved.y;
    bool isDeformed = (inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_DEFORMED_ARENA) != 0u;
    bool hasVPAG = ((cut.FlagsAndArena.x & KITE_DAG_CUT_FLAG_ENABLE_VPAG_STREAMING) != 0u) &&
                   ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_VPAG_STREAMING) != 0u) &&
                   !isDeformed;
    bool enableHiZ = (cut.FlagsAndArena.x & (KITE_DAG_CUT_FLAG_ENABLE_HIZ | M50_INSTANCE_HIZ)) ==
        KITE_DAG_CUT_FLAG_ENABLE_HIZ;

    uint tagBits = item.BVHNodeOrTag & KITE_BVH_QUEUE_TAG_MASK;
    if (tagBits == 0u) {
        KiteClusterBVHHeader bh;
        if (isDeformed) {
            bh = KiteLoadClusterBVHHeader(g_DeformedArena, hierOff);
        } else {
            bh = KiteLoadClusterBVHHeader(g_GeometryArena, hierOff);
        }
        if (item.BVHNodeOrTag >= bh.BVHNodeCount) {
            return;
        }
        if (item.BVHNodeOrTag == bh.RootBVHNodeIndex && enableHiZ &&
            KiteBVHIsOccludedByHiZ(cut, inst, inst.LocalBoundsMinAndScale.xyz, inst.LocalBoundsMaxAndPad.xyz, false)) {
            InterlockedAdd(g_OutIndirectCounts[12], 1u);
            return;
        }
        PushQueueNode(0u, item.InputIndex, item.BVHNodeOrTag, u_MaxQueueNodes);
        return;
    }

    if ((tagBits & KITE_BVH_QUEUE_LEAF_SLOT_BIT) != 0u) {
        KiteClusterBVHHeader bh;
        if (isDeformed) {
            bh = KiteLoadClusterBVHHeader(g_DeformedArena, hierOff);
        } else {
            bh = KiteLoadClusterBVHHeader(g_GeometryArena, hierOff);
        }
        uint packed = item.BVHNodeOrTag & (~KITE_BVH_QUEUE_TAG_MASK);
        uint bvhNodeIndex = packed >> 2u;
        uint si = packed & 3u;
        if (bvhNodeIndex >= bh.BVHNodeCount) {
            return;
        }
        KiteClusterBVHChildSlot slot;
        if (isDeformed) {
            slot = KiteLoadClusterBVHChildSlot(g_DeformedArena, hierOff, bh.BVHNodesByteOffset, bvhNodeIndex, si);
        } else {
            slot = KiteLoadClusterBVHChildSlot(g_GeometryArena, hierOff, bh.BVHNodesByteOffset, bvhNodeIndex, si);
        }
        if ((slot.Flags & KITE_CBVH_SLOT_FLAG_VALID) == 0u || slot.ChildCount == 0u) {
            return;
        }
        if (enableHiZ &&
            KiteBVHIsOccludedByHiZ(cut, inst, slot.BoundsMinAndMaxParentError.xyz, slot.BoundsMaxAndMinSelfError.xyz, false)) {
            InterlockedAdd(g_OutIndirectCounts[12], 1u);
            return;
        }
        if ((slot.Flags & KITE_CBVH_SLOT_FLAG_LEAF) != 0u) {
            PushQueueNode(0u, item.InputIndex, item.BVHNodeOrTag, u_MaxQueueNodes);
        } else {
            PushQueueNode(0u, item.InputIndex, slot.ChildOffset, u_MaxQueueNodes);
        }
        return;
    }

    PushQueueNode(0u, item.InputIndex, item.BVHNodeOrTag, u_MaxQueueNodes);
}

bool TryResolveVPAGCluster(
    DAGCutConstants cut,
    DAGInstanceInput inp,
    GPUInstanceData inst,
    uint dagNodeIdx,
    GPUClusterDAGNode node,
    float parentErr,
    out uint outPageByteOffset,
    out uint outLocalClusterIdx,
    out bool outCoarserFallback)
{
    outPageByteOffset = 0u;
    outLocalClusterIdx = 0u;
    outCoarserFallback = false;

    GPUInstanceStreamingDesc sd = g_VGInstanceStreaming[inp.InstanceIndex];
    if ((sd.Flags & KITE_VG_INSTANCE_FLAG_RESIDENT_ROOT) == 0u || dagNodeIdx >= sd.ClusterCount) {
        return false;
    }

    uint packedOwn = g_VGClusterPageMap[sd.ClusterPageMapOffset + dagNodeIdx];
    uint ownPage = KiteUnpackVGPageRefPage(packedOwn);
    outLocalClusterIdx = KiteUnpackVGPageRefAux(packedOwn);
    if (ownPage == 0xFFFFu) {
        return false;
    }

    uint childPage = 0xFFFFu;
    if (node.LinksAndFlags.z != KITE_VG_INVALID_GROUP_INDEX && node.LinksAndFlags.z < sd.GroupCount) {
        childPage = KiteUnpackVGPageRefPage(g_VGGroupPageMap[sd.GroupPageMapOffset + node.LinksAndFlags.z]);
    }

    GPUStreamingNodeDesc sNode;
    sNode.ParentGroupIndex = node.LinksAndFlags.y;
    sNode.ChildGroupIndex = node.LinksAndFlags.z;
    sNode.OwnAndChildPage = (ownPage & 0xFFFFu) | ((childPage & 0xFFFFu) << 16u);
    sNode.LevelAndFlags = node.IndexRangeAndMeta.z;
    sNode.SelfError = KiteComputeDAGProjectedError(node.SelfSphere, node.ConeAxisAndError.w, inst, cut);
    sNode.ParentError = (parentErr >= 1e29)
        ? 1e30f
        : KiteComputeDAGProjectedError(node.ParentSphere, parentErr, inst, cut);
    sNode.AssetRuntimeID = sd.AssetRuntimeID;
    sNode.GroupBitBase = sd.GroupBitOffset;

    uint physSlot = KITE_VG_INVALID_PHYSICAL_SLOT;
    uint outOwnPage = ownPage;
    uint cutRes = KiteEvaluateStreamingCutNode(
        g_VGPageTable,
        g_VGGroupResidencyMask,
        g_VGPageReqHashKeys,
        g_VGPageReqHashPriorities,
        sd.PageTableOffset,
        KITE_VG_PAGE_REQ_HASH_CAPACITY - 1u,
        sNode,
        cut.ProjectionParams.y,
        physSlot,
        outOwnPage);
    if (cutRes == 0u) {
        return false;
    }
    GPUPageTableEntry ownEntry = g_VGPageTable[sd.PageTableOffset + outOwnPage];
    if ((ownEntry.PhysicalSlotAndFlags & KITE_VG_PAGE_TABLE_FLAG_RESIDENT) == 0u) {
        return false;
    }
    outPageByteOffset = ownEntry.PageByteOffset;
    outCoarserFallback = (cutRes == 2u);
    return true;
}

void ProcessLeafCluster(
    DAGCutConstants cut,
    DAGInstanceInput inp,
    uint inputIndex,
    GPUInstanceData inst,
    KiteClusterBVHHeader bh,
    uint hierOff,
    uint dagNodeIdx,
    bool filterSubmesh,
    uint filterSlot,
    bool enableNormalCone,
    bool enableHiZ,
    bool isDeformed,
    bool hasVPAG)
{
    if (dagNodeIdx >= bh.TotalDAGNodeCount) {
        return;
    }
    GPUClusterDAGNode node;
    if (isDeformed) {
        node = KiteLoadDAGNode(g_DeformedArena, hierOff, bh.DAGNodesByteOffset, dagNodeIdx);
    } else {
        node = KiteLoadDAGNode(g_GeometryArena, hierOff, bh.DAGNodesByteOffset, dagNodeIdx);
    }
    if (filterSubmesh && node.IndexRangeAndMeta.w != filterSlot) {
        return;
    }
    float parentErr = isDeformed
        ? KiteLoadClusterParentError(g_DeformedArena, hierOff, bh.ParentErrorsByteOffset, dagNodeIdx)
        : KiteLoadClusterParentError(g_GeometryArena, hierOff, bh.ParentErrorsByteOffset, dagNodeIdx);

    uint vpagPageByteOffset = 0u;
    uint vpagLocalClusterIdx = 0u;
    bool vpagCoarserFallback = false;
    if (hasVPAG) {
        if (!TryResolveVPAGCluster(cut, inp, inst, dagNodeIdx, node, parentErr,
                                   vpagPageByteOffset, vpagLocalClusterIdx, vpagCoarserFallback)) {
            return;
        }
    } else if (!KiteClusterMatchesExactCut(node, parentErr, inst, cut)) {
        return;
    }

    float3 sMin = node.SelfSphere.xyz - float3(node.SelfSphere.w, node.SelfSphere.w, node.SelfSphere.w);
    float3 sMax = node.SelfSphere.xyz + float3(node.SelfSphere.w, node.SelfSphere.w, node.SelfSphere.w);
    if (!KiteBVHFrustumTestLocalAABB(cut, inst, sMin, sMax)) {
        return;
    }
    if (enableNormalCone && KiteIsDAGNodeConeCulled(node, inst, cut)) {
        InterlockedAdd(g_OutIndirectCounts[13], 1u);
        return;
    }
    if (u_Phase == 0u) {
        if (enableHiZ && cut.HiZParams.w > 0.5f && KiteBVHIsOccludedByHiZ(cut, inst, sMin, sMax, true)) {
            PushDeferredNode(inputIndex, KITE_BVH_QUEUE_SINGLE_CLUSTER_BIT | dagNodeIdx, u_MaxQueueNodes);
            InterlockedAdd(g_QueueCounts[10], 1u);
            return;
        }
    } else {
        if (enableHiZ && KiteBVHIsOccludedByHiZ(cut, inst, sMin, sMax, false)) {
            InterlockedAdd(g_QueueCounts[11], 1u);
            return;
        }
    }
    EmitSelectedClusterVPAG(
        cut, inp, inst, dagNodeIdx, node, bh.IndicesByteOffset, (bh.IndicesByteOffset > 0u),
        hasVPAG, vpagPageByteOffset, vpagLocalClusterIdx, vpagCoarserFallback);
}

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
    bool isDeformed = (inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_DEFORMED_ARENA) != 0u;
    bool hasVPAG = ((cut.FlagsAndArena.x & KITE_DAG_CUT_FLAG_ENABLE_VPAG_STREAMING) != 0u) &&
                   ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_VPAG_STREAMING) != 0u) &&
                   !isDeformed;

    bool filterSubmesh = (inp.Reserved1 & 0x80000000u) != 0u;
    uint filterSlot = inp.Reserved1 & 0x7FFFFFFFu;
    bool enableNormalCone = (cut.FlagsAndArena.x & KITE_DAG_CUT_FLAG_ENABLE_NORMAL_CONE) != 0u;
    bool enableHiZ = (cut.FlagsAndArena.x & (KITE_DAG_CUT_FLAG_ENABLE_HIZ | M50_INSTANCE_HIZ)) ==
        KITE_DAG_CUT_FLAG_ENABLE_HIZ;

    if ((item.BVHNodeOrTag & KITE_BVH_QUEUE_LEGACY_CDAG_BIT) != 0u) {
        GPUClusterDAGHeader hdr = KiteLoadDAGHeader(g_GeometryArena, hierOff);
        uint startNode = item.BVHNodeOrTag & (~KITE_BVH_QUEUE_TAG_MASK);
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
                    if (enableNormalCone && KiteIsDAGNodeConeCulled(node, inst, cut)) {
                        InterlockedAdd(g_OutIndirectCounts[13], 1u);
                        continue;
                    }
                    EmitSelectedCluster(cut, inp, inst, ni, node, hdr.IndicesByteOffset, true);
                }
            }
        }
        return;
    }

    KiteClusterBVHHeader bh;
    if (isDeformed) {
        bh = KiteLoadClusterBVHHeader(g_DeformedArena, hierOff);
    } else {
        bh = KiteLoadClusterBVHHeader(g_GeometryArena, hierOff);
    }

    if ((item.BVHNodeOrTag & KITE_BVH_QUEUE_SINGLE_CLUSTER_BIT) != 0u) {
        uint dagNodeIdx = item.BVHNodeOrTag & (~KITE_BVH_QUEUE_TAG_MASK);
        if (dagNodeIdx < bh.TotalDAGNodeCount) {
            GPUClusterDAGNode node;
            if (isDeformed) {
                node = KiteLoadDAGNode(g_DeformedArena, hierOff, bh.DAGNodesByteOffset, dagNodeIdx);
            } else {
                node = KiteLoadDAGNode(g_GeometryArena, hierOff, bh.DAGNodesByteOffset, dagNodeIdx);
            }
            float3 sMin = node.SelfSphere.xyz - float3(node.SelfSphere.w, node.SelfSphere.w, node.SelfSphere.w);
            float3 sMax = node.SelfSphere.xyz + float3(node.SelfSphere.w, node.SelfSphere.w, node.SelfSphere.w);
            if (enableHiZ && KiteBVHIsOccludedByHiZ(cut, inst, sMin, sMax, false)) {
                InterlockedAdd(g_QueueCounts[11], 1u);
                return;
            }
            uint vpagPageByteOffset = 0u;
            uint vpagLocalClusterIdx = 0u;
            bool vpagCoarserFallback = false;
            if (hasVPAG) {
                float parentErr = KiteLoadClusterParentError(g_GeometryArena, hierOff, bh.ParentErrorsByteOffset, dagNodeIdx);
                if (!TryResolveVPAGCluster(cut, inp, inst, dagNodeIdx, node, parentErr,
                                           vpagPageByteOffset, vpagLocalClusterIdx, vpagCoarserFallback)) {
                    return;
                }
            }
            EmitSelectedClusterVPAG(
                cut, inp, inst, dagNodeIdx, node, bh.IndicesByteOffset, (bh.IndicesByteOffset > 0u),
                hasVPAG, vpagPageByteOffset, vpagLocalClusterIdx, vpagCoarserFallback);
        }
        return;
    }

    if ((item.BVHNodeOrTag & KITE_BVH_QUEUE_LEAF_SLOT_BIT) != 0u) {
        uint packed = item.BVHNodeOrTag & (~KITE_BVH_QUEUE_TAG_MASK);
        uint bvhNodeIndex = packed >> 2u;
        uint si = packed & 3u;
        if (bvhNodeIndex >= bh.BVHNodeCount) {
            return;
        }
        KiteClusterBVHChildSlot slot;
        if (isDeformed) {
            slot = KiteLoadClusterBVHChildSlot(g_DeformedArena, hierOff, bh.BVHNodesByteOffset, bvhNodeIndex, si);
        } else {
            slot = KiteLoadClusterBVHChildSlot(g_GeometryArena, hierOff, bh.BVHNodesByteOffset, bvhNodeIndex, si);
        }
        if ((slot.Flags & KITE_CBVH_SLOT_FLAG_VALID) == 0u || slot.ChildCount == 0u) {
            return;
        }
        if ((slot.Flags & KITE_CBVH_SLOT_FLAG_LEAF) != 0u) {
            for (uint ci = 0u; ci < slot.ChildCount; ++ci) {
                uint idxOffset = bh.ClusterIndicesByteOffset + (slot.ChildOffset + ci) * 4u;
                uint dagNodeIdx = isDeformed
                    ? g_DeformedArena.Load(hierOff + idxOffset)
                    : g_GeometryArena.Load(hierOff + idxOffset);
                ProcessLeafCluster(
                    cut, inp, item.InputIndex, inst, bh, hierOff, dagNodeIdx, filterSubmesh, filterSlot, enableNormalCone, enableHiZ, isDeformed, hasVPAG);
            }
        }
        return;
    }

    uint bvhNodeIndex = item.BVHNodeOrTag;
    if (bvhNodeIndex >= bh.BVHNodeCount) {
        return;
    }

    InterlockedAdd(g_QueueCounts[9], 1u);

    for (uint si = 0u; si < KITE_CBVH_FANOUT; ++si) {
        KiteClusterBVHChildSlot slot;
        if (isDeformed) {
            slot = KiteLoadClusterBVHChildSlot(g_DeformedArena, hierOff, bh.BVHNodesByteOffset, bvhNodeIndex, si);
        } else {
            slot = KiteLoadClusterBVHChildSlot(g_GeometryArena, hierOff, bh.BVHNodesByteOffset, bvhNodeIndex, si);
        }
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
        if (!KiteClusterBVHSlotMayContainCut(slot, inst, cut, hasVPAG)) {
            continue;
        }

        if (u_Phase == 0u) {
            if (enableHiZ && cut.HiZParams.w > 0.5f &&
                KiteBVHIsOccludedByHiZ(cut, inst, slot.BoundsMinAndMaxParentError.xyz, slot.BoundsMaxAndMinSelfError.xyz, true)) {
                PushDeferredNode(item.InputIndex, KITE_BVH_QUEUE_LEAF_SLOT_BIT | (bvhNodeIndex << 2u) | si, u_MaxQueueNodes);
                InterlockedAdd(g_OutIndirectCounts[11], 1u);
                continue;
            }
        } else {
            if (enableHiZ &&
                KiteBVHIsOccludedByHiZ(cut, inst, slot.BoundsMinAndMaxParentError.xyz, slot.BoundsMaxAndMinSelfError.xyz, false)) {
                InterlockedAdd(g_OutIndirectCounts[12], 1u);
                continue;
            }
        }

        if ((slot.Flags & KITE_CBVH_SLOT_FLAG_LEAF) != 0u) {
            for (uint ci = 0u; ci < slot.ChildCount; ++ci) {
                uint idxOffset = bh.ClusterIndicesByteOffset + (slot.ChildOffset + ci) * 4u;
                uint dagNodeIdx = isDeformed
                    ? g_DeformedArena.Load(hierOff + idxOffset)
                    : g_GeometryArena.Load(hierOff + idxOffset);
                ProcessLeafCluster(
                    cut, inp, item.InputIndex, inst, bh, hierOff, dagNodeIdx, filterSubmesh, filterSlot, enableNormalCone, enableHiZ, isDeformed, hasVPAG);
            }
        } else if (u_LevelPass + 1u < KITE_CBVH_MAX_DEPTH) {
            PushQueueNode(u_DstQueue, item.InputIndex, slot.ChildOffset, u_MaxQueueNodes);
        }
    }
}

#endif // KITE_BVH_TRAVERSE_PASS
