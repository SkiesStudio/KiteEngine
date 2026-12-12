#include "KiteDepthCommon.hlsli"
#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"

struct GPUClusterCandidate {
    uint InstanceIndex;
    uint MeshletIndex; // 0xFFFFFFFFu = discrete-LOD instance fallback draw
};

struct GPUClusterCullViewDesc {
    float4 ViewProjCol0;
    float4 ViewProjCol1;
    float4 ViewProjCol2;
    float4 ViewProjCol3;

    float4 PrevViewProjCol0;
    float4 PrevViewProjCol1;
    float4 PrevViewProjCol2;
    float4 PrevViewProjCol3;

    float4 ViewCol0;
    float4 ViewCol1;
    float4 ViewCol2;
    float4 ViewCol3;

    float4 CameraPosAndNear; // xyz = world cam pos, w = nearClip
    float4 HiZParams;        // x = width, y = height, z = levelCount, w = historyValid (0 or 1)
    float4 ProjParams;       // x = isPerspective (0 or 1), y = hiZDepthEps, z = coneEps, w = reserved
    uint4  FilterParams;     // x = requiredFlags, y = excludedFlags, z = pipelineBucketFilter, w = modeFlags
    uint4  RangeParams;      // x = candidateCount, y = argCapacity, z = deferredCapacity, w = reserved
};

#define KITE_CLUSTER_CULL_ENABLE_FRUSTUM     1u
#define KITE_CLUSTER_CULL_ENABLE_NORMAL_CONE 2u
#define KITE_CLUSTER_CULL_ENABLE_HIZ         4u
#define KITE_CLUSTER_CULL_ZERO_UNUSED_FIXED  8u
#define KITE_CLUSTER_CULL_DAG_SELECTED_MODE  16u
#define KITE_CLUSTER_CULL_SKIP_SW_RASTER     32u

#if defined(__spirv__)
struct ClusterCullPushConstants_t {
    uint Phase;          // 0 = Phase 1, 1 = Phase 2
    uint MaxBlocks;
    uint MaxEmitBlocks;
    uint ModeFlags;
    uint Pad0;
    uint Pad1;
    uint Pad2;
    uint Pad3;
};
[[vk::push_constant]] ClusterCullPushConstants_t ClusterCullPush;
#define u_Phase         (ClusterCullPush.Phase)
#define u_MaxBlocks     (ClusterCullPush.MaxBlocks)
#define u_MaxEmitBlocks (ClusterCullPush.MaxEmitBlocks)
#define u_ModeFlags     (ClusterCullPush.ModeFlags)
#else
cbuffer ClusterCullPushConstants : register(b0, space0) {
    uint u_Phase;
    uint u_MaxBlocks;
    uint u_MaxEmitBlocks;
    uint u_ModeFlags;
    uint u_Pad0;
    uint u_Pad1;
    uint u_Pad2;
    uint u_Pad3;
};
#endif

RWStructuredBuffer<DrawIndexedCommand>  g_IndirectArgs    : register(u0, space2);
RWStructuredBuffer<uint>                g_IndirectCounts  : register(u1, space2); // [0]=Emit, [1]=TotalVis, [2]=ConeRej, [3]=Phase1Def, [4]=FrustumRej, [5]=HiZOcc, [6]=Eval, [7]=Res
RWStructuredBuffer<uint>                g_InstanceLookup  : register(u2, space2);
RWStructuredBuffer<uint>                g_VisDecisions    : register(u3, space2);
RWStructuredBuffer<uint>                g_BlockSums       : register(u4, space2); // [0..2047]=Vis, [2048..4095]=Def
RWStructuredBuffer<GPUClusterCandidate>  g_DeferredOut         : register(u5, space2);
RWStructuredBuffer<uint>                 g_DefDecisions        : register(u6, space2);
RWStructuredBuffer<DrawMeshTasksCommand> g_PhaseMeshTaskArg    : register(u7, space2);
StructuredBuffer<GPUClusterCullViewDesc> g_View                : register(t8, space2);
StructuredBuffer<GPUClusterCandidate>    g_Candidates          : register(t9, space2);
StructuredBuffer<uint>                   g_Phase1CountsSRV     : register(t10, space2);

StructuredBuffer<GPUInstanceData>        g_Instances           : register(t0, space8);
ByteAddressBuffer                        g_GeometryArena       : register(t1, space8);
Texture2D<float>                         g_HiZLevels[16]       : register(t2, space8);
StructuredBuffer<GPUSelectedCluster>     g_DAGSelectedClusters : register(t18, space8);
StructuredBuffer<DrawMeshTasksCommand>   g_DAGMeshTaskArg      : register(t19, space8);
ByteAddressBuffer                        g_DeformedArena       : register(t20, space8);

groupshared uint  gs_VisScan[256];
groupshared uint  gs_DefScan[256];
groupshared uint4 gs_StatRed[256];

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

bool KiteFrustumTestAABB(GPUClusterCullViewDesc view, GPUInstanceData inst, float3 bMin, float3 bMax, bool usePrev) {
    if (bMin.x > bMax.x || bMin.y > bMax.y || bMin.z > bMax.z) {
        return true;
    }
    float4 c0 = usePrev ? view.PrevViewProjCol0 : view.ViewProjCol0;
    float4 c1 = usePrev ? view.PrevViewProjCol1 : view.ViewProjCol1;
    float4 c2 = usePrev ? view.PrevViewProjCol2 : view.ViewProjCol2;
    float4 c3 = usePrev ? view.PrevViewProjCol3 : view.ViewProjCol3;

    float4 clips[8];
    [unroll]
    for (uint i = 0u; i < 8u; ++i) {
        float3 lp = float3(
            (i & 1u) != 0u ? bMax.x : bMin.x,
            (i & 2u) != 0u ? bMax.y : bMin.y,
            (i & 4u) != 0u ? bMax.z : bMin.z);
        float4 wp = usePrev ? KiteInstanceTransformPrevPoint(inst, lp) : KiteInstanceTransformPoint(inst, lp);
        clips[i] = c0 * wp.x + c1 * wp.y + c2 * wp.z + c3 * wp.w;
    }

    [unroll]
    for (int plane = 0; plane < 6; ++plane) {
        bool outside = true;
        [unroll]
        for (int c = 0; c < 8; ++c) {
            float4 p = clips[c];
            float v = (plane == 0) ? (p.x + p.w) :
                      (plane == 1) ? (p.w - p.x) :
                      (plane == 2) ? (p.y + p.w) :
                      (plane == 3) ? (p.w - p.y) :
                      (plane == 4) ? p.z : (p.w - p.z);
            if (v >= 0.0f) {
                outside = false;
                break;
            }
        }
        if (outside) return false;
    }
    return true;
}

bool KiteIsMeshletConeCulled(GPUClusterCullViewDesc view, GPUInstanceData inst, GPUMeshletDescriptor ml) {
    uint cullMode = (inst.MaterialAndFlags.y >> 24u) & 0xFFu;
    if ((inst.MaterialAndFlags.z & (KITE_GPU_INSTANCE_FLAG_TWO_SIDED | KITE_GPU_INSTANCE_FLAG_HAS_WPO)) != 0u ||
        inst.LocalBoundsMaxAndPad.w > 0.0f ||
        cullMode != 0u) {
        return false; // Keep two-sided, WPO-displaced, and non-back-face-culled materials visible
    }
    uint mFlags = asuint(ml.ConeAxisAndFlags.w);
    float cutoff = ml.ConeApexAndCutoff.w;
    float3 localAxis = ml.ConeAxisAndFlags.xyz;
    if ((mFlags & KITE_GPU_MESHLET_FLAG_CONE_CULLABLE) == 0u || cutoff >= 0.999f || length(localAxis) < 0.5f) {
        return false;
    }

    // Transform safety gates: reject cone culling if mirrored (det <= 0), nonuniformly scaled, or sheared.
    float3 c0 = inst.WorldCol0.xyz;
    float3 c1 = inst.WorldCol1.xyz;
    float3 c2 = inst.WorldCol2.xyz;
    float s0 = length(c0);
    float s1 = length(c1);
    float s2 = length(c2);
    float sMin = min(s0, min(s1, s2));
    float sMax = max(s0, max(s1, s2));
    float det = dot(c0, cross(c1, c2));
    if (sMin <= 1e-6f || det <= 1e-12f || sMax > sMin * 1.001f) {
        return false;
    }
    if (abs(dot(c0, c1)) > 1e-3f * s0 * s1 ||
        abs(dot(c1, c2)) > 1e-3f * s1 * s2 ||
        abs(dot(c2, c0)) > 1e-3f * s2 * s0) {
        return false;
    }

    float3 worldCenter = KiteInstanceTransformPoint(inst, ml.BoundingSphere.xyz).xyz;
    float worldRadius = max(ml.BoundingSphere.w * s0, 0.0f);
    float3 viewPos = (view.ViewCol0 * worldCenter.x +
                      view.ViewCol1 * worldCenter.y +
                      view.ViewCol2 * worldCenter.z +
                      view.ViewCol3).xyz;
    float depth = -viewPos.z;
    float safeNear = max(view.CameraPosAndNear.w, 0.001f);
    if ((depth - worldRadius) <= safeNear * 1.05f ||
        length(worldCenter - view.CameraPosAndNear.xyz) <= worldRadius * 1.05f) {
        return false; // Near-plane intersection / inside sphere guard
    }

    float3 worldAxis = normalize(c0 * localAxis.x + c1 * localAxis.y + c2 * localAxis.z);
    if (view.ProjParams.x > 0.5f) {
        float3 worldApex = KiteInstanceTransformPoint(inst, ml.ConeApexAndCutoff.xyz).xyz;
        float3 viewVec = worldApex - view.CameraPosAndNear.xyz;
        float dist = length(viewVec);
        if (dist <= 1e-4f) return false;
        return dot(viewVec, worldAxis) >= (cutoff + view.ProjParams.z) * dist;
    }
    float3 worldForward = normalize(-float3(view.ViewCol0.z, view.ViewCol1.z, view.ViewCol2.z));
    return dot(worldForward, worldAxis) >= (cutoff + view.ProjParams.z);
}

bool KiteIsOccludedByHiZ(GPUClusterCullViewDesc view, GPUInstanceData inst, float3 bMin, float3 bMax, bool usePrev) {
    if (view.HiZParams.x < 1.0f || view.HiZParams.y < 1.0f || view.HiZParams.z < 1.0f) {
        return false;
    }
    if (bMin.x > bMax.x || bMin.y > bMax.y || bMin.z > bMax.z) {
        return false; // Fail-open for invalid bounds
    }

    float4 c0 = usePrev ? view.PrevViewProjCol0 : view.ViewProjCol0;
    float4 c1 = usePrev ? view.PrevViewProjCol1 : view.ViewProjCol1;
    float4 c2 = usePrev ? view.PrevViewProjCol2 : view.ViewProjCol2;
    float4 c3 = usePrev ? view.PrevViewProjCol3 : view.ViewProjCol3;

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
        if (!all(isfinite(clip)) || clip.w <= 1e-4f || clip.z > clip.w) {
            return false; // Near-plane cross or invalid projection fails open
        }
        float3 ndc = clip.xyz / clip.w;
        minNDC = min(minNDC, ndc);
        maxNDC = max(maxNDC, ndc);
    }

    float objMaxZ = saturate(maxNDC.z);
    // NDC (+y up) -> UV (+v down, matching SSR.hlsl)
    float2 uvMin = saturate(float2(minNDC.x * 0.5f + 0.5f, 0.5f - maxNDC.y * 0.5f));
    float2 uvMax = saturate(float2(maxNDC.x * 0.5f + 0.5f, 0.5f - minNDC.y * 0.5f));

    uint W = max((uint)view.HiZParams.x, 1u);
    uint H = max((uint)view.HiZParams.y, 1u);
    uint maxMip = min(max((uint)view.HiZParams.z, 1u) - 1u, 15u);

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

    uint2 mipDim = max(uint2(1u, 1u), uint2(W, H) >> mip);
    uint tx0 = min((uint)minPx >> mip, mipDim.x - 1u);
    uint tx1 = min((uint)maxPx >> mip, mipDim.x - 1u);
    uint ty0 = min((uint)minPy >> mip, mipDim.y - 1u);
    uint ty1 = min((uint)maxPy >> mip, mipDim.y - 1u);

    float z00 = KiteLoadHiZMip(mip, uint2(tx0, ty0));
    float z10 = KiteLoadHiZMip(mip, uint2(tx1, ty0));
    float z01 = KiteLoadHiZMip(mip, uint2(tx0, ty1));
    float z11 = KiteLoadHiZMip(mip, uint2(tx1, ty1));
    float hizMin = min(min(z00, z10), min(z01, z11));
    if (!isfinite(hizMin) || KiteIsSkyDepth(hizMin)) {
        return false;
    }
    return objMaxZ < (hizMin - view.ProjParams.y);
}

// The instance retest appends newly selected draws. They are disjoint from
// the original cluster queue. Preserve that queue's lookup indices.
uint DAGRetestCount(GPUClusterCullViewDesc view) {
    uint before = g_Phase1CountsSRV[7];
    uint after = min(g_DAGMeshTaskArg[0].SelectedClusterCount, view.RangeParams.x);
    return min(g_Phase1CountsSRV[3] + (after - min(after, before)), view.RangeParams.z);
}

uint DAGRetestIndex(uint i) {
    if (i < g_Phase1CountsSRV[3]) return g_Candidates[i].MeshletIndex;
    return g_Phase1CountsSRV[7] + (i - g_Phase1CountsSRV[3]);
}

[numthreads(256, 1, 1)]
void ClusterEvalBlockScanCS(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID) {
    uint blockIdx = groupId.x;
    uint localIdx = groupThreadId.x;
    if (blockIdx >= u_MaxBlocks) return;

    if (blockIdx == 0u && localIdx < 8u) {
        g_IndirectCounts[localIdx] = 0u;
    }

    GPUClusterCullViewDesc view = g_View[0];
    uint candIdx = blockIdx * 256u + localIdx;
    uint modeFlags = view.FilterParams.w | u_ModeFlags;
    bool dagMode = (modeFlags & KITE_CLUSTER_CULL_DAG_SELECTED_MODE) != 0u;
    uint candCount = (u_Phase == 0u)
        ? (dagMode ? min(g_DAGMeshTaskArg[0].SelectedClusterCount, view.RangeParams.x) : view.RangeParams.x)
        : (dagMode ? DAGRetestCount(view) : min(g_Phase1CountsSRV[3], view.RangeParams.z));

    uint visible = 0u;
    uint deferred = 0u;
    uint evaluated = 0u;
    uint rejectReason = 0u; // 1 = cone, 2 = frustum, 3 = hizOccluded

    if (candIdx < candCount) {
        uint instIdx = 0u;
        uint candMeshletIdx = 0xFFFFFFFFu;
        GPUSelectedCluster dagSC = (GPUSelectedCluster)0;
        if (dagMode) {
            uint origIdx = (u_Phase == 0u) ? candIdx : DAGRetestIndex(candIdx);
            dagSC = g_DAGSelectedClusters[origIdx];
            instIdx = dagSC.InstanceIndex;
        } else {
            GPUClusterCandidate cand = g_Candidates[candIdx];
            instIdx = cand.InstanceIndex;
            candMeshletIdx = cand.MeshletIndex;
        }

        GPUInstanceData inst = g_Instances[instIdx];
        uint flags = inst.MaterialAndFlags.z;
        uint bucket = inst.MaterialAndFlags.w;

        bool passFilter =
            ((flags & view.FilterParams.x) == view.FilterParams.x) &&
            ((flags & view.FilterParams.y) == 0u) &&
            (view.FilterParams.z == KITE_GPU_PIPELINE_BUCKET_WILDCARD || bucket == view.FilterParams.z);

        bool hasConeBounds = false;
        GPUMeshletDescriptor ml = (GPUMeshletDescriptor)0;
        float3 bMin = inst.LocalBoundsMinAndScale.xyz;
        float3 bMax = inst.LocalBoundsMaxAndPad.xyz;

        if (dagMode) {
            if (dagSC.IndexCount == 0u ||
                ((modeFlags & KITE_CLUSTER_CULL_SKIP_SW_RASTER) != 0u &&
                 (dagSC.Flags & KITE_SELECTED_CLUSTER_SW_RASTER) != 0u)) {
                passFilter = false;
            } else if ((dagSC.ClusterIndex != KITE_CDAG_INVALID_INDEX ||
                        (dagSC.Flags & KITE_SELECTED_CLUSTER_VPAG_PAGE_POOL) != 0u) &&
                       (flags & KITE_GPU_INSTANCE_FLAG_HAS_CLUSTER_DAG) != 0u) {
                uint nodeLookupIdx = ((dagSC.Flags & KITE_SELECTED_CLUSTER_VPAG_PAGE_POOL) != 0u)
                    ? uint(dagSC.BaseVertex)
                    : dagSC.ClusterIndex;
                uint hierOff = inst.ClusterAndReserved.y;
                bool isDeformed = (flags & KITE_GPU_INSTANCE_FLAG_DEFORMED_ARENA) != 0u;
                GPUClusterDAGHeader hdr;
                if (isDeformed) {
                    hdr = KiteLoadDAGHeader(g_DeformedArena, hierOff);
                } else {
                    hdr = KiteLoadDAGHeader(g_GeometryArena, hierOff);
                }
                if (hdr.Magic == KITE_CDAG_MAGIC && nodeLookupIdx < hdr.NodeCount) {
                    GPUClusterDAGNode node;
                    if (isDeformed) {
                        node = KiteLoadDAGNode(g_DeformedArena, hierOff, hdr.NodesByteOffset, nodeLookupIdx);
                    } else {
                        node = KiteLoadDAGNode(g_GeometryArena, hierOff, hdr.NodesByteOffset, nodeLookupIdx);
                    }
                    bMin = node.SelfSphere.xyz - float3(node.SelfSphere.w, node.SelfSphere.w, node.SelfSphere.w);
                    bMax = node.SelfSphere.xyz + float3(node.SelfSphere.w, node.SelfSphere.w, node.SelfSphere.w);
                    ml.BoundingSphere = node.SelfSphere;
                    ml.ConeApexAndCutoff = node.ConeApexAndCutoff;
                    ml.ConeAxisAndFlags = float4(
                        node.ConeAxisAndError.xyz,
                        (node.ConeApexAndCutoff.w < 0.999f) ? asfloat(KITE_GPU_MESHLET_FLAG_CONE_CULLABLE) : 0.0f);
                    hasConeBounds = true;
                } else if (hdr.Magic == KITE_CBVH_MAGIC) {
                    KiteClusterBVHHeader bh;
                    if (isDeformed) {
                        bh = KiteLoadClusterBVHHeader(g_DeformedArena, hierOff);
                    } else {
                        bh = KiteLoadClusterBVHHeader(g_GeometryArena, hierOff);
                    }
                    if (nodeLookupIdx < bh.TotalDAGNodeCount) {
                        GPUClusterDAGNode node;
                        if (isDeformed) {
                            node = KiteLoadDAGNode(g_DeformedArena, hierOff, bh.DAGNodesByteOffset, nodeLookupIdx);
                        } else {
                            node = KiteLoadDAGNode(g_GeometryArena, hierOff, bh.DAGNodesByteOffset, nodeLookupIdx);
                        }
                        bMin = node.SelfSphere.xyz - float3(node.SelfSphere.w, node.SelfSphere.w, node.SelfSphere.w);
                        bMax = node.SelfSphere.xyz + float3(node.SelfSphere.w, node.SelfSphere.w, node.SelfSphere.w);
                        ml.BoundingSphere = node.SelfSphere;
                        ml.ConeApexAndCutoff = node.ConeApexAndCutoff;
                        ml.ConeAxisAndFlags = float4(
                            node.ConeAxisAndError.xyz,
                            (node.ConeApexAndCutoff.w < 0.999f) ? asfloat(KITE_GPU_MESHLET_FLAG_CONE_CULLABLE) : 0.0f);
                        hasConeBounds = true;
                    }
                }
            }
        } else {
            bool hasMeshlet = (candMeshletIdx != 0xFFFFFFFFu) &&
                              ((flags & KITE_GPU_INSTANCE_FLAG_HAS_MESHLETS) != 0u) &&
                              (candMeshletIdx < inst.ClusterAndReserved.x);
            if (candMeshletIdx != 0xFFFFFFFFu && !hasMeshlet) {
                passFilter = false;
            } else if (hasMeshlet) {
                ml = KiteLoadMeshletDescriptor(g_GeometryArena, inst.ArenaOffsets.z, candMeshletIdx);
                bMin = ml.BoundingSphere.xyz - float3(ml.BoundingSphere.w, ml.BoundingSphere.w, ml.BoundingSphere.w);
                bMax = ml.BoundingSphere.xyz + float3(ml.BoundingSphere.w, ml.BoundingSphere.w, ml.BoundingSphere.w);
                hasConeBounds = true;
            }
        }

        if (passFilter) {
            float maxWPO = max(inst.LocalBoundsMaxAndPad.w, 0.0f);
            if (maxWPO > 0.0f) {
                float minAxisScale = max(min(length(inst.WorldCol0.xyz), min(length(inst.WorldCol1.xyz), length(inst.WorldCol2.xyz))), 1e-4f);
                float localWPO = maxWPO / minAxisScale;
                bMin -= float3(localWPO, localWPO, localWPO);
                bMax += float3(localWPO, localWPO, localWPO);
            }
            evaluated = 1u;

            if (u_Phase == 0u) {
                bool inFrustum = ((modeFlags & KITE_CLUSTER_CULL_ENABLE_FRUSTUM) == 0u) ||
                                 KiteFrustumTestAABB(view, inst, bMin, bMax, false);
                if (!inFrustum) {
                    rejectReason = 2u;
                } else if (hasConeBounds &&
                           ((modeFlags & KITE_CLUSTER_CULL_ENABLE_NORMAL_CONE) != 0u) &&
                           KiteIsMeshletConeCulled(view, inst, ml)) {
                    rejectReason = 1u;
                } else {
                    bool hiZDefer = false;
                    if (((modeFlags & KITE_CLUSTER_CULL_ENABLE_HIZ) != 0u) && view.HiZParams.w > 0.5f) {
                        hiZDefer = KiteIsOccludedByHiZ(view, inst, bMin, bMax, true);
                    }
                    if (hiZDefer) {
                        deferred = 1u;
                    } else {
                        visible = 1u;
                    }
                }
            } else {
                bool occluded = false;
                if ((modeFlags & KITE_CLUSTER_CULL_ENABLE_HIZ) != 0u) {
                    occluded = KiteIsOccludedByHiZ(view, inst, bMin, bMax, false);
                }
                if (occluded) {
                    rejectReason = 3u;
                } else {
                    visible = 1u;
                }
            }
        }
    }

    gs_VisScan[localIdx] = visible;
    gs_DefScan[localIdx] = deferred;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint offset = 1u; offset < 256u; offset <<= 1u) {
        uint addV = (localIdx >= offset) ? gs_VisScan[localIdx - offset] : 0u;
        uint addD = (localIdx >= offset) ? gs_DefScan[localIdx - offset] : 0u;
        GroupMemoryBarrierWithGroupSync();
        gs_VisScan[localIdx] += addV;
        gs_DefScan[localIdx] += addD;
        GroupMemoryBarrierWithGroupSync();
    }

    uint incV = gs_VisScan[localIdx];
    uint excV = incV - visible;
    uint incD = gs_DefScan[localIdx];
    uint excD = incD - deferred;

    if (candIdx < candCount) {
        g_VisDecisions[candIdx] = (visible != 0u ? 0x80000000u : 0u) |
                                  (evaluated != 0u ? 0x40000000u : 0u) |
                                  ((rejectReason & 3u) << 28u) |
                                  (excV & 0xFFu);
        if (u_Phase == 0u) {
            g_DefDecisions[candIdx] = (deferred != 0u ? 0x80000000u : 0u) | (excD & 0xFFu);
        }
    }

    if (localIdx == 255u && blockIdx < 2048u) {
        g_BlockSums[blockIdx] = incV;
        g_BlockSums[2048u + blockIdx] = incD;
    }
}

[numthreads(256, 1, 1)]
void ClusterScanBlockSumsCS(uint3 groupThreadId : SV_GroupThreadID) {
    uint tid = groupThreadId.x;
    uint n = min(u_MaxBlocks, 2048u);

    uint vLocal[8];
    uint dLocal[8];
    uint vChunkSum = 0u;
    uint dChunkSum = 0u;
    [unroll]
    for (uint k = 0u; k < 8u; ++k) {
        uint idx = tid * 8u + k;
        uint vv = (idx < n) ? g_BlockSums[idx] : 0u;
        uint dd = (idx < n) ? g_BlockSums[2048u + idx] : 0u;
        vLocal[k] = vChunkSum;
        dLocal[k] = dChunkSum;
        vChunkSum += vv;
        dChunkSum += dd;
    }

    gs_VisScan[tid] = vChunkSum;
    gs_DefScan[tid] = dChunkSum;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint offset = 1u; offset < 256u; offset <<= 1u) {
        uint addV = (tid >= offset) ? gs_VisScan[tid - offset] : 0u;
        uint addD = (tid >= offset) ? gs_DefScan[tid - offset] : 0u;
        GroupMemoryBarrierWithGroupSync();
        gs_VisScan[tid] += addV;
        gs_DefScan[tid] += addD;
        GroupMemoryBarrierWithGroupSync();
    }

    uint vChunkExc = gs_VisScan[tid] - vChunkSum;
    uint dChunkExc = gs_DefScan[tid] - dChunkSum;
    [unroll]
    for (uint k2 = 0u; k2 < 8u; ++k2) {
        uint idx = tid * 8u + k2;
        if (idx < n) {
            g_BlockSums[idx] = vChunkExc + vLocal[k2];
            g_BlockSums[2048u + idx] = dChunkExc + dLocal[k2];
        }
    }

    if (tid == 0u) {
        GPUClusterCullViewDesc view = g_View[0];
        uint totalV = gs_VisScan[255u];
        uint totalD = gs_DefScan[255u];
        g_IndirectCounts[0] = min(totalV, view.RangeParams.y);
        g_IndirectCounts[1] = totalV;
        g_IndirectCounts[2] = 0u;
        g_IndirectCounts[3] = (u_Phase == 0u) ? min(totalD, view.RangeParams.z) : 0u;
        g_IndirectCounts[4] = 0u;
        g_IndirectCounts[5] = 0u;
        g_IndirectCounts[6] = 0u;
        g_IndirectCounts[7] = (u_Phase == 0u && (u_ModeFlags & KITE_CLUSTER_CULL_DAG_SELECTED_MODE))
            ? min(g_DAGMeshTaskArg[0].SelectedClusterCount, g_View[0].RangeParams.x) : 0u;
    }
}

[numthreads(256, 1, 1)]
void ClusterEmitCS(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID) {
    uint blockIdx = groupId.x;
    uint localIdx = groupThreadId.x;
    if (blockIdx >= u_MaxEmitBlocks) return;

    GPUClusterCullViewDesc view = g_View[0];
    uint candIdx = blockIdx * 256u + localIdx;
    bool dagMode = ((view.FilterParams.w | u_ModeFlags) & KITE_CLUSTER_CULL_DAG_SELECTED_MODE) != 0u;
    uint candCount = (u_Phase == 0u)
        ? (dagMode ? min(g_DAGMeshTaskArg[0].SelectedClusterCount, view.RangeParams.x) : view.RangeParams.x)
        : (dagMode ? DAGRetestCount(view) : min(g_Phase1CountsSRV[3], view.RangeParams.z));
    uint argCap = view.RangeParams.y;
    uint defCap = view.RangeParams.z;

    uint coneRej = 0u;
    uint frustumRej = 0u;
    uint hizOcc = 0u;
    uint evalCnt = 0u;

    if (candIdx < candCount && blockIdx < u_MaxBlocks) {
        uint visDec = g_VisDecisions[candIdx];
        if ((visDec & 0x40000000u) != 0u) {
            evalCnt = 1u;
            uint reason = (visDec >> 28u) & 3u;
            if (reason == 1u) coneRej = 1u;
            else if (reason == 2u) frustumRej = 1u;
            else if (reason == 3u) hizOcc = 1u;
        }

        if ((visDec & 0x80000000u) != 0u) {
            uint outIdx = g_BlockSums[blockIdx] + (visDec & 0xFFu);
            if (outIdx < argCap) {
                if (dagMode) {
                    uint origIdx = (u_Phase == 0u) ? candIdx : DAGRetestIndex(candIdx);
                    GPUSelectedCluster sc = g_DAGSelectedClusters[origIdx];
                    DrawIndexedCommand cmd;
                    cmd.indexNum = sc.IndexCount;
                    cmd.instanceNum = 1u;
                    cmd.baseIndex = sc.FirstIndex;
                    cmd.baseVertex = sc.BaseVertex;
                    cmd.baseInstance = outIdx;
                    g_IndirectArgs[outIdx] = cmd;
                    g_InstanceLookup[outIdx] = origIdx;
                } else {
                    GPUClusterCandidate cand = g_Candidates[candIdx];
                    GPUInstanceData inst = g_Instances[cand.InstanceIndex];
                    uint flags = inst.MaterialAndFlags.z;
                    bool hasMeshlet = (cand.MeshletIndex != 0xFFFFFFFFu) &&
                                      ((flags & KITE_GPU_INSTANCE_FLAG_HAS_MESHLETS) != 0u) &&
                                      (cand.MeshletIndex < inst.ClusterAndReserved.x);

                    DrawIndexedCommand cmd;
                    if (hasMeshlet) {
                        GPUMeshletDescriptor ml = KiteLoadMeshletDescriptor(g_GeometryArena, inst.ArenaOffsets.z, cand.MeshletIndex);
                        cmd.indexNum = ml.IndexRangeAndMeta.y;
                        cmd.instanceNum = 1u;
                        cmd.baseIndex = ml.IndexRangeAndMeta.x;
                        cmd.baseVertex = asint(ml.IndexRangeAndMeta.z);
                        cmd.baseInstance = outIdx;
                    } else {
                        uint preselected = min((inst.MaterialAndFlags.y >> 8u) & 0xFFu, max(1u, inst.MaterialAndFlags.y & 0xFFu) - 1u);
                        uint4 sl = KiteLoadGeometryLODSlice(g_GeometryArena, inst.ArenaOffsets.w, preselected);
                        if (sl.y == 0u) {
                            sl = uint4(inst.PrimaryGeometryAndMatGen.x, inst.PrimaryGeometryAndMatGen.y, inst.PrimaryGeometryAndMatGen.z, 0u);
                        }
                        cmd.indexNum = sl.y;
                        cmd.instanceNum = 1u;
                        cmd.baseIndex = sl.x;
                        cmd.baseVertex = asint(sl.z);
                        cmd.baseInstance = outIdx;
                    }
                    g_IndirectArgs[outIdx] = cmd;
                    g_InstanceLookup[outIdx] = cand.InstanceIndex;
                }
            }
        }

        if (u_Phase == 0u) {
            uint defDec = g_DefDecisions[candIdx];
            if ((defDec & 0x80000000u) != 0u) {
                uint defIdx = g_BlockSums[2048u + blockIdx] + (defDec & 0xFFu);
                if (defIdx < defCap) {
                    if (dagMode) {
                        GPUClusterCandidate defCand;
                        defCand.InstanceIndex = g_DAGSelectedClusters[candIdx].InstanceIndex;
                        defCand.MeshletIndex = candIdx;
                        g_DeferredOut[defIdx] = defCand;
                    } else {
                        g_DeferredOut[defIdx] = g_Candidates[candIdx];
                    }
                }
            }
        }
    }

    gs_StatRed[localIdx] = uint4(coneRej, frustumRej, hizOcc, evalCnt);
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint s = 128u; s > 0u; s >>= 1u) {
        if (localIdx < s) {
            gs_StatRed[localIdx] += gs_StatRed[localIdx + s];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (localIdx == 0u && blockIdx < u_MaxBlocks) {
        uint4 sums = gs_StatRed[0];
        if (sums.x > 0u) InterlockedAdd(g_IndirectCounts[2], sums.x);
        if (sums.y > 0u) InterlockedAdd(g_IndirectCounts[4], sums.y);
        if (sums.z > 0u) InterlockedAdd(g_IndirectCounts[5], sums.z);
        if (sums.w > 0u) InterlockedAdd(g_IndirectCounts[6], sums.w);
    }

    if ((u_ModeFlags & KITE_CLUSTER_CULL_ZERO_UNUSED_FIXED) != 0u) {
        uint totalV = g_IndirectCounts[1];
        if (candIdx >= totalV && candIdx < argCap) {
            DrawIndexedCommand zeroCmd;
            zeroCmd.indexNum = 0u;
            zeroCmd.instanceNum = 0u;
            zeroCmd.baseIndex = 0u;
            zeroCmd.baseVertex = 0;
            zeroCmd.baseInstance = 0u;
            g_IndirectArgs[candIdx] = zeroCmd;
            g_InstanceLookup[candIdx] = 0u;
        }
    }
}

[numthreads(1, 1, 1)]
void ClusterFinalizeMeshArgCS() {
    uint emitted = g_IndirectCounts[0];
    DrawMeshTasksCommand cmd;
    cmd.DispatchX = (emitted > 0u) ? ((emitted + 31u) >> 5u) : 0u;
    cmd.DispatchY = (emitted > 0u) ? 1u : 0u;
    cmd.DispatchZ = (emitted > 0u) ? 1u : 0u;
    cmd.SelectedClusterCount = emitted;
    g_PhaseMeshTaskArg[0] = cmd;
}
