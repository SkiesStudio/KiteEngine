// =============================================================================
// VSMClusterCull.hlsl - Multi-View Cluster-DAG Shadow Culling & Dirty-Tile Binning
// Dual-compiled HLSL 2021 (DXIL 6.0 & SPIR-V 1.3) for Milestone 29 (M29-B2.1).
// Traverses CBVH / CDAG hierarchies + meshlet / discrete shadow casters across all
// active directional & local VSM views, rejecting clean subtrees via VSMDirtyPyramid
// in O(1) and binning surviving clusters into dirty physical tiles (SW & HW queues).
// =============================================================================

#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"
#include "VirtualGeometryStreamingCommon.hlsli"

#define VSM_DIRTY_PYRAMID_ENTRIES_PER_VIEW 21845u
#define VSM_VIEW_FLAG_ACTIVE               0x00000001u
#define VSM_PAGE_PHYSICAL_INDEX_MASK       0x00000FFFu
#define VSM_PAGE_FLAG_MAPPED               0x00001000u
#define VSM_PAGE_FLAG_DIRTY                0x00004000u
#define VSM_CULL_FLAG_HAS_VPAG_REQUESTS    0x00000100u
#define VSM_CULL_SW_THRESH_MASK            0x000000FFu
#define VSM_MAX_BVH_DEPTH                  10u
#define VSM_MAX_PAGE_SPAN_CLAMP            32u

struct VSMViewDesc {
    float4x4 LightViewProjection;
    float4x4 LightView;
    float4   LightPositionOrDir;
    int4     ToroidalPageOffset;
    uint4    TableLayoutAndFlags;
    float4   ProjectionParams;
};

struct VSMTileBinRecord {
    uint ClusterIndex;
    uint VSMViewIndex;
    uint VirtualPageCoordPacked;
    uint PhysicalTileCoordPacked;
};

struct VSMCullQueueNode {
    uint InstanceIndex;
    uint ViewIndex;
    uint BVHNodeOrTag;
    uint LevelPass;
};

struct VSMCullPushConstants {
    uint InstanceCount;
    uint ViewCount;
    uint MaxQueueNodes;
    uint MaxSelectedClusters;
    uint MaxTileBins;
    uint TilesPerAxis;
    uint SrcQueue;
    uint FlagsAndSWThresh;
};

#if defined(__spirv__)
[[vk::push_constant]]
VSMCullPushConstants g_VSMCullPush;
#define u_Cull g_VSMCullPush
#else
cbuffer VSMCullPushCB : register(b0, space0) {
    VSMCullPushConstants u_Cull;
};
#endif

StructuredBuffer<VSMViewDesc> g_VSMViews            : register(t0, space2);
StructuredBuffer<uint>        g_VSMVirtualPageTable : register(t1, space2);
StructuredBuffer<uint>        g_VSMDirtyPyramid     : register(t2, space2);

RWStructuredBuffer<VSMCullQueueNode>   g_NodeQueueA          : register(u3, space2);
RWStructuredBuffer<VSMCullQueueNode>   g_NodeQueueB          : register(u4, space2);
RWStructuredBuffer<GPUSelectedCluster> g_VSMSelectedClusters : register(u5, space2);
RWStructuredBuffer<VSMTileBinRecord>   g_VSMSWQueue          : register(u6, space2);
RWStructuredBuffer<VSMTileBinRecord>   g_VSMHWQueue          : register(u7, space2);
// [0]=qACount, [1]=qBCount, [2]=selectedCount, [3]=swBinCount, [4]=hwBinCount,
// [5]=culledNodes, [6]=dirtyPyrRejected, [7]=vpagRequests
RWStructuredBuffer<uint>               g_VSMCullCounters         : register(u8, space2);
RWStructuredBuffer<uint>               g_VGPageReqHashKeys       : register(u9, space2);
RWStructuredBuffer<uint>               g_VGPageReqHashPriorities : register(u10, space2);
#if !defined(KITE_VSM_TRAVERSE_PASS)
// [0..3]=TraverseA(dx,1,1,cnt), [4..7]=TraverseB(dx,1,1,cnt),
// [8..11]=SWDispatch(swBins,1,1,swBins), [12..15]=HWMesh(hwBins,1,1,hwBins),
// [16..19]=HWDrawIndirect(vertexCount=378, instanceCount=hwBins, firstVert=0, firstInst=0)
RWStructuredBuffer<uint>               g_VSMIndirectArgs         : register(u11, space2);
#endif

StructuredBuffer<GPUInstanceData>          g_Instances            : register(t0, space8);
ByteAddressBuffer                          g_GeometryArena        : register(t1, space8);
ByteAddressBuffer                          g_DeformedArena        : register(t2, space8);
StructuredBuffer<GPUPageTableEntry>        g_VGPageTable          : register(t3, space8);
StructuredBuffer<uint>                     g_VGGroupResidencyMask : register(t4, space8);
StructuredBuffer<uint>                     g_VGClusterPageMap     : register(t5, space8);
StructuredBuffer<uint>                     g_VGGroupPageMap       : register(t6, space8);
StructuredBuffer<GPUInstanceStreamingDesc> g_VGInstanceStreaming  : register(t7, space8);
StructuredBuffer<GPUFoliageInstanceMeta>   g_FoliageMeta          : register(t8, space8);

int PositiveMod(int value, int modulus) {
    int m = value % modulus;
    return (m < 0) ? (m + modulus) : m;
}

uint ResolveVSMTableIndex(VSMViewDesc view, int px, int py) {
    uint dim = view.TableLayoutAndFlags.y;
    uint base = view.TableLayoutAndFlags.x;
    if (view.TableLayoutAndFlags.z == 0u) {
        int tx = PositiveMod(px + view.ToroidalPageOffset.x, int(dim));
        int ty = PositiveMod(py + view.ToroidalPageOffset.y, int(dim));
        return base + uint(ty) * dim + uint(tx);
    }
    return base + uint(py) * dim + uint(px);
}

void TransformLocalAABBToWorld(GPUInstanceData inst,
                               float3 localMin,
                               float3 localMax,
                               out float3 outWorldMin,
                               out float3 outWorldMax) {
    float3 mn = float3(1e30, 1e30, 1e30);
    float3 mx = float3(-1e30, -1e30, -1e30);
    [unroll]
    for (uint c = 0u; c < 8u; ++c) {
        float3 p = float3(
            (c & 1u) != 0u ? localMax.x : localMin.x,
            (c & 2u) != 0u ? localMax.y : localMin.y,
            (c & 4u) != 0u ? localMax.z : localMin.z);
        float3 wp = KiteInstanceTransformPoint(inst, p).xyz;
        mn = min(mn, wp);
        mx = max(mx, wp);
    }
    float wpoPad = max(inst.LocalBoundsMaxAndPad.w, 0.0);
    outWorldMin = mn - float3(wpoPad, wpoPad, wpoPad);
    outWorldMax = mx + float3(wpoPad, wpoPad, wpoPad);
}

uint DirtyPyramidMipOffset(uint mip) {
    if (mip == 0u) return 0u;
    if (mip == 1u) return 16384u;
    if (mip == 2u) return 20480u;
    if (mip == 3u) return 21504u;
    if (mip == 4u) return 21760u;
    if (mip == 5u) return 21824u;
    if (mip == 6u) return 21840u;
    return 21844u;
}

bool IsWorldAABBDirtyInView(uint viewIdx,
                            VSMViewDesc view,
                            float3 worldMin,
                            float3 worldMax,
                            out int outMinPX,
                            out int outMinPY,
                            out int outMaxPX,
                            out int outMaxPY,
                            out float outMaxExtentPages) {
    outMinPX = 0; outMinPY = 0; outMaxPX = -1; outMaxPY = -1;
    outMaxExtentPages = 0.0;

    uint dim = view.TableLayoutAndFlags.y;
    if (dim == 0u || (view.TableLayoutAndFlags.w & VSM_VIEW_FLAG_ACTIVE) == 0u) {
        return false;
    }

    // O(1) whole-view clean skip
    uint rootDirty = g_VSMDirtyPyramid[viewIdx * VSM_DIRTY_PYRAMID_ENTRIES_PER_VIEW + 21844u];
    if (rootDirty == 0u) {
        return false;
    }

    bool isDir = (view.TableLayoutAndFlags.z == 0u);
    if (!isDir) {
        float3 center = 0.5 * (worldMin + worldMax);
        float halfDiag = 0.5 * length(worldMax - worldMin);
        if (length(center - view.LightPositionOrDir.xyz) > (view.LightPositionOrDir.w + halfDiag)) {
            return false;
        }
    }

    float minU = 1e9, minV = 1e9, maxU = -1e9, maxV = -1e9;
    bool anyInFront = false;
    bool anyBehind = false;
    int validZ = 0;

    [unroll]
    for (uint c = 0u; c < 8u; ++c) {
        float3 p = float3(
            (c & 1u) != 0u ? worldMax.x : worldMin.x,
            (c & 2u) != 0u ? worldMax.y : worldMin.y,
            (c & 4u) != 0u ? worldMax.z : worldMin.z);
        float4 clip = mul(view.LightViewProjection, float4(p, 1.0));
        if (clip.w <= 1e-5) {
            anyBehind = true;
            continue;
        }
        anyInFront = true;
        float3 ndc = clip.xyz / clip.w;
        if (ndc.z >= -0.25 && ndc.z <= 1.25) {
            ++validZ;
        }
        float u = ndc.x * 0.5 + 0.5;
        float v = 0.5 - ndc.y * 0.5;
        minU = min(minU, u);
        minV = min(minV, v);
        maxU = max(maxU, u);
        maxV = max(maxV, v);
    }

    if (!anyInFront) {
        return false;
    }
    if (anyBehind) {
        outMinPX = 0; outMinPY = 0;
        outMaxPX = int(dim) - 1; outMaxPY = int(dim) - 1;
        outMaxExtentPages = float(dim);
        return true;
    }
    if (validZ == 0 || maxU < 0.0 || minU > 1.0 || maxV < 0.0 || minV > 1.0) {
        return false;
    }

    float fDim = float(dim);
    int iDim = int(dim);
    outMinPX = clamp(int(floor(minU * fDim)), 0, iDim - 1);
    outMinPY = clamp(int(floor(minV * fDim)), 0, iDim - 1);
    outMaxPX = clamp(int(floor(maxU * fDim)), 0, iDim - 1);
    outMaxPY = clamp(int(floor(maxV * fDim)), 0, iDim - 1);
    outMaxExtentPages = max((maxU - minU) * fDim, (maxV - minV) * fDim);
    if (outMinPX > outMaxPX || outMinPY > outMaxPY) {
        return false;
    }

    uint spanX = uint(outMaxPX - outMinPX + 1);
    uint spanY = uint(outMaxPY - outMinPY + 1);
    uint maxSpan = max(spanX, spanY);
    uint mip = 0u;
    if (maxSpan > 1u) {
        mip = min(7u, uint(ceil(log2(float(maxSpan)))));
    }
    uint mipDim = 128u >> mip;
    uint basePyr = viewIdx * VSM_DIRTY_PYRAMID_ENTRIES_PER_VIEW + DirtyPyramidMipOffset(mip);
    uint qx0 = min(uint(outMinPX) >> mip, mipDim - 1u);
    uint qy0 = min(uint(outMinPY) >> mip, mipDim - 1u);
    uint qx1 = min(uint(outMaxPX) >> mip, mipDim - 1u);
    uint qy1 = min(uint(outMaxPY) >> mip, mipDim - 1u);

    for (uint qy = qy0; qy <= min(qy1, qy0 + 1u); ++qy) {
        for (uint qx = qx0; qx <= min(qx1, qx0 + 1u); ++qx) {
            if (g_VSMDirtyPyramid[basePyr + qy * mipDim + qx] != 0u) {
                return true;
            }
        }
    }
    return false;
}

void AddCullCounterWave(uint counterIdx) {
#if defined(KITE_VSM_USE_WAVE_OPS)
    uint waveCount = WaveActiveCountBits(true);
    if (WaveIsFirstLane() && waveCount > 0u) {
        InterlockedAdd(g_VSMCullCounters[counterIdx], waveCount);
    }
#else
    InterlockedAdd(g_VSMCullCounters[counterIdx], 1u);
#endif
}

uint AllocateSelectedCluster(GPUSelectedCluster sc) {
    uint idx = 0u;
#if defined(KITE_VSM_USE_WAVE_OPS)
    uint waveCount = WaveActiveCountBits(true);
    uint laneOffset = WavePrefixCountBits(true);
    uint waveBase = 0u;
    if (WaveIsFirstLane() && waveCount > 0u) {
        InterlockedAdd(g_VSMCullCounters[2], waveCount, waveBase);
    }
    waveBase = WaveReadLaneFirst(waveBase);
    idx = waveBase + laneOffset;
#else
    InterlockedAdd(g_VSMCullCounters[2], 1u, idx);
#endif
    if (idx < u_Cull.MaxSelectedClusters) {
        g_VSMSelectedClusters[idx] = sc;
        return idx;
    }
    return 0xFFFFFFFFu;
}

void EmitTileBinRecord(uint selectedIdx,
                       uint viewIdx,
                       VSMViewDesc view,
                       int px,
                       int py,
                       uint tilesPerAxis,
                       bool useSWQueue) {
    uint entryIdx = ResolveVSMTableIndex(view, px, py);
    uint entry = g_VSMVirtualPageTable[entryIdx];
    if ((entry & VSM_PAGE_FLAG_MAPPED) == 0u || (entry & VSM_PAGE_FLAG_DIRTY) == 0u) {
        return;
    }
    uint physTile = entry & VSM_PAGE_PHYSICAL_INDEX_MASK;
    uint tileX = physTile % tilesPerAxis;
    uint tileY = physTile / tilesPerAxis;

    VSMTileBinRecord rec;
    rec.ClusterIndex = selectedIdx;
    rec.VSMViewIndex = viewIdx;
    rec.VirtualPageCoordPacked = (uint(px) & 0xFFFFu) | ((uint(py) & 0xFFFFu) << 16u);
    rec.PhysicalTileCoordPacked = (tileX & 0xFFFFu) | ((tileY & 0xFFFFu) << 16u);

    uint outSlot = 0u;
    if (useSWQueue) {
#if defined(KITE_VSM_USE_WAVE_OPS)
        uint waveCount = WaveActiveCountBits(true);
        uint laneOffset = WavePrefixCountBits(true);
        uint waveBase = 0u;
        if (WaveIsFirstLane() && waveCount > 0u) {
            InterlockedAdd(g_VSMCullCounters[3], waveCount, waveBase);
        }
        waveBase = WaveReadLaneFirst(waveBase);
        outSlot = waveBase + laneOffset;
#else
        InterlockedAdd(g_VSMCullCounters[3], 1u, outSlot);
#endif
        if (outSlot < u_Cull.MaxTileBins) {
            g_VSMSWQueue[outSlot] = rec;
        }
    } else {
#if defined(KITE_VSM_USE_WAVE_OPS)
        uint waveCount = WaveActiveCountBits(true);
        uint laneOffset = WavePrefixCountBits(true);
        uint waveBase = 0u;
        if (WaveIsFirstLane() && waveCount > 0u) {
            InterlockedAdd(g_VSMCullCounters[4], waveCount, waveBase);
        }
        waveBase = WaveReadLaneFirst(waveBase);
        outSlot = waveBase + laneOffset;
#else
        InterlockedAdd(g_VSMCullCounters[4], 1u, outSlot);
#endif
        if (outSlot < u_Cull.MaxTileBins) {
            g_VSMHWQueue[outSlot] = rec;
        }
    }
}

void BinClusterToDirtyTiles(uint selectedIdx,
                            uint viewIdx,
                            VSMViewDesc view,
                            int minPX,
                            int minPY,
                            int maxPX,
                            int maxPY,
                            bool useSWQueue) {
    if (selectedIdx == 0xFFFFFFFFu) {
        return;
    }
    uint queueCounterIdx = useSWQueue ? 3u : 4u;
    if (g_VSMCullCounters[queueCounterIdx] >= u_Cull.MaxTileBins) {
        return;
    }
    uint tilesPerAxis = max(u_Cull.TilesPerAxis, 1u);
    int maxClampX = min(maxPX, minPX + int(VSM_MAX_PAGE_SPAN_CLAMP) - 1);
    int maxClampY = min(maxPY, minPY + int(VSM_MAX_PAGE_SPAN_CLAMP) - 1);
    if (maxClampX < minPX || maxClampY < minPY) {
        return;
    }

    int spanCount = (maxClampX - minPX + 1) * (maxClampY - minPY + 1);
    if (spanCount > 16) {
        uint baseMip2 = viewIdx * VSM_DIRTY_PYRAMID_ENTRIES_PER_VIEW + 20480u;
        uint bx0 = min(uint(max(minPX, 0)) >> 2u, 31u);
        uint by0 = min(uint(max(minPY, 0)) >> 2u, 31u);
        uint bx1 = min(uint(max(maxClampX, 0)) >> 2u, 31u);
        uint by1 = min(uint(max(maxClampY, 0)) >> 2u, 31u);
        for (uint by = by0; by <= by1; ++by) {
            int blockY0 = max(minPY, int(by << 2u));
            int blockY1 = min(maxClampY, int((by << 2u) + 3u));
            for (uint bx = bx0; bx <= bx1; ++bx) {
                if (g_VSMDirtyPyramid[baseMip2 + by * 32u + bx] == 0u) {
                    continue;
                }
                int blockX0 = max(minPX, int(bx << 2u));
                int blockX1 = min(maxClampX, int((bx << 2u) + 3u));
                for (int py = blockY0; py <= blockY1; ++py) {
                    for (int px = blockX0; px <= blockX1; ++px) {
                        EmitTileBinRecord(selectedIdx, viewIdx, view, px, py, tilesPerAxis, useSWQueue);
                    }
                }
            }
        }
        return;
    }

    for (int py = minPY; py <= maxClampY; ++py) {
        for (int px = minPX; px <= maxClampX; ++px) {
            EmitTileBinRecord(selectedIdx, viewIdx, view, px, py, tilesPerAxis, useSWQueue);
        }
    }
}

bool IsVSMClusterConeCulled(VSMViewDesc view,
                            GPUInstanceData inst,
                            float4 localSphere,
                            float4 coneApexAndCutoff,
                            float3 localAxis) {
    uint cullMode = (inst.MaterialAndFlags.y >> 24u) & 0xFFu;
    if ((inst.MaterialAndFlags.z & (KITE_GPU_INSTANCE_FLAG_TWO_SIDED | KITE_GPU_INSTANCE_FLAG_HAS_WPO |
                               KITE_GPU_INSTANCE_FLAG_HAS_DISPLACEMENT)) != 0u ||
        inst.LocalBoundsMaxAndPad.w > 0.0 ||
        cullMode != 0u) {
        return false;
    }
    if (coneApexAndCutoff.w >= 0.999 || length(localAxis) < 0.5) {
        return false;
    }

    float3 c0 = inst.WorldCol0.xyz;
    float3 c1 = inst.WorldCol1.xyz;
    float3 c2 = inst.WorldCol2.xyz;
    float s0 = length(c0);
    float s1 = length(c1);
    float s2 = length(c2);
    float sMin = min(s0, min(s1, s2));
    float sMax = max(s0, max(s1, s2));
    float det = dot(c0, cross(c1, c2));
    if (sMin <= 1e-6 || det <= 1e-12 || sMax > sMin * 1.001) {
        return false;
    }
    if (abs(dot(c0, c1)) > 1e-3 * s0 * s1 ||
        abs(dot(c1, c2)) > 1e-3 * s1 * s2 ||
        abs(dot(c2, c0)) > 1e-3 * s2 * s0) {
        return false;
    }

    float3 worldAxis = normalize(c0 * localAxis.x + c1 * localAxis.y + c2 * localAxis.z);
    if (view.TableLayoutAndFlags.z == 0u) {
        float3 lightForward = -normalize(view.LightPositionOrDir.xyz);
        return dot(lightForward, worldAxis) >= (coneApexAndCutoff.w + 0.01);
    }

    float3 worldCenter = KiteInstanceTransformPoint(inst, localSphere.xyz).xyz;
    float worldRadius = max(localSphere.w * s0, 0.0);
    if (length(worldCenter - view.LightPositionOrDir.xyz) <= worldRadius * 1.05) {
        return false;
    }
    float3 worldApex = KiteInstanceTransformPoint(inst, coneApexAndCutoff.xyz).xyz;
    float3 viewVec = worldApex - view.LightPositionOrDir.xyz;
    float dist = length(viewVec);
    if (dist <= 1e-4) {
        return false;
    }
    return dot(viewVec, worldAxis) >= (coneApexAndCutoff.w + 0.01) * dist;
}

bool IsSWClusterCandidate(GPUInstanceData inst, float maxExtentPages) {
    if ((inst.MaterialAndFlags.z & (KITE_GPU_INSTANCE_FLAG_CUTOUT | KITE_GPU_INSTANCE_FLAG_HAS_WPO | KITE_GPU_INSTANCE_FLAG_HAS_DISPLACEMENT)) != 0u ||
        inst.LocalBoundsMaxAndPad.w > 0.0) {
        return false;
    }
    uint swThresh = u_Cull.FlagsAndSWThresh & VSM_CULL_SW_THRESH_MASK;
    if (swThresh == 0u) {
        return false;
    }
    float extentTexels = maxExtentPages * 128.0;
    float maxSwTexels = (swThresh <= 12u) ? float(swThresh) : (float(swThresh) * 16.0);
    return extentTexels <= maxSwTexels;
}

void EmitOneDiscreteChunk(uint instIdx,
                          GPUInstanceData inst,
                          uint viewIdx,
                          VSMViewDesc view,
                          uint baseIndex,
                          uint indexCount,
                          int baseVertex,
                          uint chunkIndex) {
    uint startOff = chunkIndex * 63u;
    if (startOff >= indexCount) {
        return;
    }
    uint chunkIdxCount = min(63u, indexCount - startOff);
    if (chunkIdxCount < 3u) {
        return;
    }

    float3 lMin = float3(1e30, 1e30, 1e30);
    float3 lMax = float3(-1e30, -1e30, -1e30);
    for (uint k = 0u; k < chunkIdxCount; ++k) {
        uint vtxIdx = g_GeometryArena.Load((baseIndex + startOff + k) * 4u);
        uint globalVert = uint(max(0, baseVertex + int(vtxIdx)));
        float3 localPos = asfloat(g_GeometryArena.Load3(globalVert * 64u));
        lMin = min(lMin, localPos);
        lMax = max(lMax, localPos);
    }

    float3 cwMin, cwMax;
    TransformLocalAABBToWorld(inst, lMin, lMax, cwMin, cwMax);
    int cMinPX, cMinPY, cMaxPX, cMaxPY;
    float cExt = 0.0;
    if (!IsWorldAABBDirtyInView(viewIdx, view, cwMin, cwMax, cMinPX, cMinPY, cMaxPX, cMaxPY, cExt)) {
        AddCullCounterWave(6u);
        return;
    }

    GPUSelectedCluster sc;
    sc.InstanceIndex = instIdx;
    sc.ClusterIndex = chunkIndex;
    sc.FirstIndex = baseIndex + startOff;
    sc.IndexCount = chunkIdxCount;
    sc.BaseVertex = baseVertex;
    sc.MaterialIndex = inst.MaterialAndFlags.x;
    sc.Flags = KITE_SELECTED_CLUSTER_DISCRETE_FB;
    sc.GeometryGeneration = inst.IdentityAndGeneration.w;
    uint selIdx = AllocateSelectedCluster(sc);
    bool useSW = IsSWClusterCandidate(inst, cExt);
    BinClusterToDirtyTiles(selIdx, viewIdx, view, cMinPX, cMinPY, cMaxPX, cMaxPY, useSW);
}

void PushTraverseNode(uint dstQueue, VSMCullQueueNode node);

void EmitDiscreteChunks(uint instIdx,
                        GPUInstanceData inst,
                        uint viewIdx,
                        VSMViewDesc view) {
    uint baseIndex = inst.PrimaryGeometryAndMatGen.x;
    uint indexCount = inst.PrimaryGeometryAndMatGen.y;
    int baseVertex = asint(inst.PrimaryGeometryAndMatGen.z);
    if (indexCount < 3u) {
        return;
    }

    // 21 triangles = 63 indices <= 64 unique vertices per emitted chunk.
    // Emit small meshes inline in CSSeedRoots; fan larger discrete meshes
    // across CSTraverseBVHLevel workgroups so no geometry is truncated.
    uint totalChunks = (indexCount + 62u) / 63u;
    if (totalChunks <= 32u) {
        for (uint ci = 0u; ci < totalChunks; ++ci) {
            EmitOneDiscreteChunk(instIdx, inst, viewIdx, view, baseIndex, indexCount, baseVertex, ci);
        }
        return;
    }

    uint chunksPerNode = max(1u, (totalChunks + 2047u) / 2048u);
    for (uint startChunk = 0u; startChunk < totalChunks; startChunk += chunksPerNode) {
        VSMCullQueueNode node;
        node.InstanceIndex = instIdx;
        node.ViewIndex = viewIdx;
        node.BVHNodeOrTag = startChunk;
        node.LevelPass = 0x80000000u | min(chunksPerNode, totalChunks - startChunk);
        PushTraverseNode(0u, node);
    }
}

void EmitMeshletClusters(uint instIdx, GPUInstanceData inst, uint viewIdx, VSMViewDesc view) {
    uint meshletCount = min(inst.ClusterAndReserved.x, 512u);
    uint meshletOff = inst.ArenaOffsets.z;
    for (uint mi = 0u; mi < meshletCount; ++mi) {
        GPUMeshletDescriptor md = KiteLoadMeshletDescriptor(g_GeometryArena, meshletOff, mi);
        if ((asuint(md.ConeAxisAndFlags.w) & KITE_GPU_MESHLET_FLAG_CONE_CULLABLE) != 0u &&
            IsVSMClusterConeCulled(view, inst, md.BoundingSphere, md.ConeApexAndCutoff, md.ConeAxisAndFlags.xyz)) {
            AddCullCounterWave(5u);
            continue;
        }
        float r = max(md.BoundingSphere.w, 0.001);
        float3 lMin = md.BoundingSphere.xyz - float3(r, r, r);
        float3 lMax = md.BoundingSphere.xyz + float3(r, r, r);
        float3 wMin, wMax;
        TransformLocalAABBToWorld(inst, lMin, lMax, wMin, wMax);
        int minPX, minPY, maxPX, maxPY;
        float extPages = 0.0;
        if (!IsWorldAABBDirtyInView(viewIdx, view, wMin, wMax, minPX, minPY, maxPX, maxPY, extPages)) {
            AddCullCounterWave(6u);
            continue;
        }
        GPUSelectedCluster sc;
        sc.InstanceIndex = instIdx;
        sc.ClusterIndex = mi;
        sc.FirstIndex = md.IndexRangeAndMeta.x;
        sc.IndexCount = md.IndexRangeAndMeta.y;
        sc.BaseVertex = asint(md.IndexRangeAndMeta.z);
        sc.MaterialIndex = inst.MaterialAndFlags.x;
        sc.Flags = 0u;
        sc.GeometryGeneration = inst.IdentityAndGeneration.w;
        uint selIdx = AllocateSelectedCluster(sc);
        bool useSW = IsSWClusterCandidate(inst, extPages);
        BinClusterToDirtyTiles(selIdx, viewIdx, view, minPX, minPY, maxPX, maxPY, useSW);
    }
}

void PushTraverseNode(uint dstQueue, VSMCullQueueNode node) {
    uint slot = 0u;
#if defined(KITE_VSM_USE_WAVE_OPS)
    uint waveCount = WaveActiveCountBits(true);
    uint laneOffset = WavePrefixCountBits(true);
    uint waveBase = 0u;
    if (WaveIsFirstLane() && waveCount > 0u) {
        InterlockedAdd(g_VSMCullCounters[dstQueue], waveCount, waveBase);
    }
    waveBase = WaveReadLaneFirst(waveBase);
    slot = waveBase + laneOffset;
#else
    InterlockedAdd(g_VSMCullCounters[dstQueue], 1u, slot);
#endif
    if (slot < u_Cull.MaxQueueNodes) {
        if (dstQueue == 0u) {
            g_NodeQueueA[slot] = node;
        } else {
            g_NodeQueueB[slot] = node;
        }
    }
}

#if !defined(KITE_VSM_TRAVERSE_PASS)

[numthreads(1, 1, 1)]
void CSClearCullState() {
    for (uint i = 0u; i < 8u; ++i) {
        g_VSMCullCounters[i] = 0u;
    }
    g_VSMIndirectArgs[0] = 0u; g_VSMIndirectArgs[1] = 1u; g_VSMIndirectArgs[2] = 1u; g_VSMIndirectArgs[3] = 0u;
    g_VSMIndirectArgs[4] = 0u; g_VSMIndirectArgs[5] = 1u; g_VSMIndirectArgs[6] = 1u; g_VSMIndirectArgs[7] = 0u;
    g_VSMIndirectArgs[8] = 0u; g_VSMIndirectArgs[9] = 1u; g_VSMIndirectArgs[10] = 1u; g_VSMIndirectArgs[11] = 0u;
    g_VSMIndirectArgs[12] = 0u; g_VSMIndirectArgs[13] = 1u; g_VSMIndirectArgs[14] = 1u; g_VSMIndirectArgs[15] = 0u;
    g_VSMIndirectArgs[16] = 378u; g_VSMIndirectArgs[17] = 0u; g_VSMIndirectArgs[18] = 0u; g_VSMIndirectArgs[19] = 0u;
}

[numthreads(64, 1, 1)]
void CSSeedRoots(uint3 dtid : SV_DispatchThreadID) {
    uint totalPairs = u_Cull.InstanceCount * u_Cull.ViewCount;
    if (dtid.x >= totalPairs || u_Cull.ViewCount == 0u) {
        return;
    }
    uint instIdx = dtid.x / u_Cull.ViewCount;
    uint viewIdx = dtid.x % u_Cull.ViewCount;

    GPUInstanceData inst = g_Instances[instIdx];
    uint flags = inst.MaterialAndFlags.z;
    bool isDeformed = (flags & KITE_GPU_INSTANCE_FLAG_DEFORMED_ARENA) != 0u;
    bool isStaticResident = (flags & KITE_GPU_INSTANCE_FLAG_ARENA_RESIDENT) != 0u;
    if ((flags & KITE_GPU_INSTANCE_FLAG_VISIBLE) == 0u ||
        (flags & KITE_GPU_INSTANCE_FLAG_CASTS_SHADOWS) == 0u ||
        (!isStaticResident && !isDeformed)) {
        return;
    }

    VSMViewDesc view = g_VSMViews[viewIdx];
    if (view.TableLayoutAndFlags.y == 0u || (view.TableLayoutAndFlags.w & VSM_VIEW_FLAG_ACTIVE) == 0u) {
        return;
    }

    if ((flags & KITE_GPU_INSTANCE_FLAG_INSTANCED_FOLIAGE) != 0u) {
        GPUFoliageInstanceMeta fmeta = g_FoliageMeta[instIdx];
        if ((fmeta.FoliageFlags & KITE_GPU_FOLIAGE_META_FLAG_ACTIVE) != 0u) {
            const bool isDirectional = (view.TableLayoutAndFlags.z == 0u);
            if ((fmeta.FoliageFlags & KITE_GPU_FOLIAGE_META_FLAG_SHADOW_NEAR_ONLY) != 0u &&
                isDirectional && viewIdx >= 2u) {
                return;
            }
            if (!isDirectional && fmeta.CullDistance > 0.0f) {
                float distToLight = length(inst.WorldBoundsSphere.xyz - view.LightPositionOrDir.xyz);
                if (distToLight > fmeta.CullDistance + inst.WorldBoundsSphere.w) {
                    return;
                }
            }
        }
    }

    float3 wMin, wMax;
    TransformLocalAABBToWorld(inst, inst.LocalBoundsMinAndScale.xyz, inst.LocalBoundsMaxAndPad.xyz, wMin, wMax);
    int minPX, minPY, maxPX, maxPY;
    float extPages = 0.0;
    if (!IsWorldAABBDirtyInView(viewIdx, view, wMin, wMax, minPX, minPY, maxPX, maxPY, extPages)) {
        AddCullCounterWave(6u);
        return;
    }

    if ((flags & KITE_GPU_INSTANCE_FLAG_HAS_CLUSTER_DAG) != 0u && inst.ClusterAndReserved.z >= 64u) {
        uint dagRoot = inst.ClusterAndReserved.y;
        uint magic = isDeformed ? g_DeformedArena.Load(dagRoot) : g_GeometryArena.Load(dagRoot);
        if (magic == KITE_CBVH_MAGIC) {
            KiteClusterBVHHeader cbvh;
            if (isDeformed) {
                cbvh = KiteLoadClusterBVHHeader(g_DeformedArena, dagRoot);
            } else {
                cbvh = KiteLoadClusterBVHHeader(g_GeometryArena, dagRoot);
            }
            VSMCullQueueNode rootNode;
            rootNode.InstanceIndex = instIdx;
            rootNode.ViewIndex = viewIdx;
            rootNode.BVHNodeOrTag = cbvh.RootBVHNodeIndex;
            rootNode.LevelPass = 0u;
            PushTraverseNode(0u, rootNode);
            return;
        }
    }
    if (isDeformed) {
        return;
    }

    if ((flags & KITE_GPU_INSTANCE_FLAG_HAS_MESHLETS) != 0u && inst.ClusterAndReserved.x > 0u) {
        EmitMeshletClusters(instIdx, inst, viewIdx, view);
        return;
    }

    EmitDiscreteChunks(instIdx, inst, viewIdx, view);
}

[numthreads(1, 1, 1)]
void CSPrepareTraverseArgs() {
    uint src = u_Cull.SrcQueue & 1u;
    uint dst = 1u - src;
    uint activeCount = min(g_VSMCullCounters[src], u_Cull.MaxQueueNodes);
    uint groups = (activeCount > 0u) ? ((activeCount + 63u) / 64u) : 0u;
    uint argBase = src * 4u;
    g_VSMIndirectArgs[argBase + 0u] = groups;
    g_VSMIndirectArgs[argBase + 1u] = 1u;
    g_VSMIndirectArgs[argBase + 2u] = 1u;
    g_VSMIndirectArgs[argBase + 3u] = activeCount;
    g_VSMCullCounters[dst] = 0u;
}

[numthreads(1, 1, 1)]
void CSFinalizeIndirectArgs() {
    uint swCount = min(g_VSMCullCounters[3], u_Cull.MaxTileBins);
    uint hwCount = min(g_VSMCullCounters[4], u_Cull.MaxTileBins);

    g_VSMIndirectArgs[8]  = swCount; g_VSMIndirectArgs[9]  = 1u; g_VSMIndirectArgs[10] = 1u; g_VSMIndirectArgs[11] = swCount;
    g_VSMIndirectArgs[12] = hwCount; g_VSMIndirectArgs[13] = 1u; g_VSMIndirectArgs[14] = 1u; g_VSMIndirectArgs[15] = hwCount;
    g_VSMIndirectArgs[16] = 378u;    g_VSMIndirectArgs[17] = hwCount; g_VSMIndirectArgs[18] = 0u; g_VSMIndirectArgs[19] = 0u;
}

#else // KITE_VSM_TRAVERSE_PASS

[numthreads(64, 1, 1)]
void CSTraverseBVHLevel(uint3 dtid : SV_DispatchThreadID) {
    uint src = u_Cull.SrcQueue & 1u;
    uint dst = 1u - src;
    uint activeCount = min(g_VSMCullCounters[src], u_Cull.MaxQueueNodes);
    if (dtid.x >= activeCount) {
        return;
    }

    VSMCullQueueNode qn;
    if (src == 0u) {
        qn = g_NodeQueueA[dtid.x];
    } else {
        qn = g_NodeQueueB[dtid.x];
    }
    GPUInstanceData inst = g_Instances[qn.InstanceIndex];
    VSMViewDesc view = g_VSMViews[qn.ViewIndex];
    if ((qn.LevelPass & 0x80000000u) != 0u) {
        uint startChunk = qn.BVHNodeOrTag;
        uint chunkCount = qn.LevelPass & 0x7FFFFFFFu;
        uint baseIndex = inst.PrimaryGeometryAndMatGen.x;
        uint indexCount = inst.PrimaryGeometryAndMatGen.y;
        int baseVertex = asint(inst.PrimaryGeometryAndMatGen.z);
        for (uint di = 0u; di < chunkCount; ++di) {
            EmitOneDiscreteChunk(qn.InstanceIndex, inst, qn.ViewIndex, view,
                                 baseIndex, indexCount, baseVertex, startChunk + di);
        }
        return;
    }
    bool isDeformed = (inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_DEFORMED_ARENA) != 0u;
    bool hasVPAG = ((u_Cull.FlagsAndSWThresh & VSM_CULL_FLAG_HAS_VPAG_REQUESTS) != 0u) &&
                   ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_VPAG_STREAMING) != 0u) &&
                   !isDeformed;
    uint dagRoot = inst.ClusterAndReserved.y;
    KiteClusterBVHHeader cbvh;
    if (isDeformed) {
        cbvh = KiteLoadClusterBVHHeader(g_DeformedArena, dagRoot);
    } else {
        cbvh = KiteLoadClusterBVHHeader(g_GeometryArena, dagRoot);
    }
    float instScale = max(inst.LocalBoundsMinAndScale.w, 1e-4);

    [unroll]
    for (uint si = 0u; si < KITE_CBVH_FANOUT; ++si) {
        KiteClusterBVHChildSlot slot;
        if (isDeformed) {
            slot = KiteLoadClusterBVHChildSlot(g_DeformedArena, dagRoot, cbvh.BVHNodesByteOffset, qn.BVHNodeOrTag, si);
        } else {
            slot = KiteLoadClusterBVHChildSlot(g_GeometryArena, dagRoot, cbvh.BVHNodesByteOffset, qn.BVHNodeOrTag, si);
        }
        if ((slot.Flags & KITE_CBVH_SLOT_FLAG_VALID) == 0u || slot.ChildCount == 0u) {
            continue;
        }

        float3 wMin, wMax;
        TransformLocalAABBToWorld(
            inst, slot.BoundsMinAndMaxParentError.xyz, slot.BoundsMaxAndMinSelfError.xyz, wMin, wMax);
        int minPX, minPY, maxPX, maxPY;
        float extPages = 0.0;
        if (!IsWorldAABBDirtyInView(qn.ViewIndex, view, wMin, wMax, minPX, minPY, maxPX, maxPY, extPages)) {
            AddCullCounterWave(6u);
            continue;
        }

        bool isLeaf = (slot.Flags & KITE_CBVH_SLOT_FLAG_LEAF) != 0u;
        float maxParentErr = slot.BoundsMinAndMaxParentError.w;
        float minSelfErr = slot.BoundsMaxAndMinSelfError.w;
        float parentErrWorld = max(maxParentErr * instScale, 0.0);
        float targetErrWorld = max(view.ProjectionParams.x * 3.5, 1e-4);
        if (maxParentErr < 1e29 && parentErrWorld <= targetErrWorld) {
            continue;
        }
        if (!hasVPAG && !isDeformed && minSelfErr > 0.0) {
            float minSelfErrWorld = max(minSelfErr * instScale, 0.0);
            if (minSelfErrWorld > targetErrWorld) {
                continue;
            }
        }

        if (!isLeaf) {
            if (qn.LevelPass + 1u < VSM_MAX_BVH_DEPTH) {
                VSMCullQueueNode childNode;
                childNode.InstanceIndex = qn.InstanceIndex;
                childNode.ViewIndex = qn.ViewIndex;
                childNode.BVHNodeOrTag = slot.ChildOffset;
                childNode.LevelPass = qn.LevelPass + 1u;
                PushTraverseNode(dst, childNode);
            }
            continue;
        }

        uint leafCount = min(slot.ChildCount, 64u);
        for (uint ci = 0u; ci < leafCount; ++ci) {
            uint idxAddr = dagRoot + cbvh.ClusterIndicesByteOffset + (slot.ChildOffset + ci) * 4u;
            uint clusterNodeIdx = isDeformed ? g_DeformedArena.Load(idxAddr) : g_GeometryArena.Load(idxAddr);
            if (clusterNodeIdx >= cbvh.TotalDAGNodeCount) {
                continue;
            }
            GPUClusterDAGNode cnode;
            if (isDeformed) {
                cnode = KiteLoadDAGNode(g_DeformedArena, dagRoot, cbvh.DAGNodesByteOffset, clusterNodeIdx);
            } else {
                cnode = KiteLoadDAGNode(g_GeometryArena, dagRoot, cbvh.DAGNodesByteOffset, clusterNodeIdx);
            }

            uint vpagPageByteOffset = 0u;
            uint vpagLocalClusterIdx = 0u;
            bool vpagCoarserFallback = false;
            if (hasVPAG) {
                GPUInstanceStreamingDesc sd = g_VGInstanceStreaming[qn.InstanceIndex];
                if ((sd.Flags & KITE_VG_INSTANCE_FLAG_RESIDENT_ROOT) == 0u || clusterNodeIdx >= sd.ClusterCount) {
                    continue;
                }
                uint packedOwn = g_VGClusterPageMap[sd.ClusterPageMapOffset + clusterNodeIdx];
                uint ownPage = KiteUnpackVGPageRefPage(packedOwn);
                vpagLocalClusterIdx = KiteUnpackVGPageRefAux(packedOwn);
                if (ownPage == 0xFFFFu) {
                    continue;
                }
                uint childPage = 0xFFFFu;
                if (cnode.LinksAndFlags.z != KITE_VG_INVALID_GROUP_INDEX && cnode.LinksAndFlags.z < sd.GroupCount) {
                    childPage = KiteUnpackVGPageRefPage(g_VGGroupPageMap[sd.GroupPageMapOffset + cnode.LinksAndFlags.z]);
                }
                float parErr = KiteLoadClusterParentError(g_GeometryArena, dagRoot, cbvh.ParentErrorsByteOffset, clusterNodeIdx);

                GPUStreamingNodeDesc sNode;
                sNode.ParentGroupIndex = cnode.LinksAndFlags.y;
                sNode.ChildGroupIndex = cnode.LinksAndFlags.z;
                sNode.OwnAndChildPage = (ownPage & 0xFFFFu) | ((childPage & 0xFFFFu) << 16u);
                sNode.LevelAndFlags = cnode.IndexRangeAndMeta.z;
                sNode.SelfError = max(cnode.ConeAxisAndError.w * instScale, 0.0);
                sNode.ParentError = (parErr >= 1e29) ? 1e30f : max(parErr * instScale, 0.0);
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
                    targetErrWorld,
                    physSlot,
                    outOwnPage);
                if (cutRes == 0u) {
                    continue;
                }
                GPUPageTableEntry ownEntry = g_VGPageTable[sd.PageTableOffset + outOwnPage];
                if ((ownEntry.PhysicalSlotAndFlags & KITE_VG_PAGE_TABLE_FLAG_RESIDENT) == 0u) {
                    continue;
                }
                vpagPageByteOffset = ownEntry.PageByteOffset;
                vpagCoarserFallback = (cutRes == 2u);
                if (vpagCoarserFallback) {
                    AddCullCounterWave(7u);
                }
            } else if (!isDeformed) {
                float parErr = KiteLoadClusterParentError(g_GeometryArena, dagRoot, cbvh.ParentErrorsByteOffset, clusterNodeIdx);
                float selfErrWorld = max(cnode.ConeAxisAndError.w * instScale, 0.0);
                float nodeParentErrWorld = (parErr >= 1e29) ? 1e30f : max(parErr * instScale, 0.0);
                if (selfErrWorld > targetErrWorld || nodeParentErrWorld <= targetErrWorld) {
                    continue;
                }
            }

            if (IsVSMClusterConeCulled(view, inst, cnode.SelfSphere, cnode.ConeApexAndCutoff, cnode.ConeAxisAndError.xyz)) {
                AddCullCounterWave(5u);
                continue;
            }

            float r = max(cnode.SelfSphere.w, 0.001);
            float3 cwMin, cwMax;
            TransformLocalAABBToWorld(
                inst, cnode.SelfSphere.xyz - float3(r, r, r), cnode.SelfSphere.xyz + float3(r, r, r), cwMin, cwMax);
            int cMinPX, cMinPY, cMaxPX, cMaxPY;
            float cExt = 0.0;
            if (!IsWorldAABBDirtyInView(qn.ViewIndex, view, cwMin, cwMax, cMinPX, cMinPY, cMaxPX, cMaxPY, cExt)) {
                AddCullCounterWave(6u);
                continue;
            }

            GPUSelectedCluster sc;
            sc.InstanceIndex = qn.InstanceIndex;
            if (hasVPAG) {
                sc.ClusterIndex = vpagLocalClusterIdx;
                sc.FirstIndex = vpagPageByteOffset;
                sc.BaseVertex = int(clusterNodeIdx);
                sc.Flags = KITE_SELECTED_CLUSTER_VPAG_PAGE_POOL |
                           (vpagCoarserFallback ? KITE_SELECTED_CLUSTER_COARSER_CUT : 0u);
            } else if (isDeformed) {
                sc.ClusterIndex = clusterNodeIdx;
                sc.FirstIndex = ((dagRoot + cbvh.IndicesByteOffset) >> 2u) + cnode.IndexRangeAndMeta.x;
                sc.BaseVertex = asint(inst.ArenaOffsets.x >> 6u);
                sc.Flags = KITE_SELECTED_CLUSTER_DEFORMED_ARENA;
            } else {
                sc.ClusterIndex = clusterNodeIdx;
                sc.FirstIndex = (cbvh.IndicesByteOffset > 0u)
                    ? (((dagRoot + cbvh.IndicesByteOffset) >> 2u) + cnode.IndexRangeAndMeta.x)
                    : cnode.IndexRangeAndMeta.x;
                sc.BaseVertex = asint(inst.ArenaOffsets.x >> 6u);
                sc.Flags = ((cnode.LinksAndFlags.w & KITE_VIS_MATERIAL_FLAG_QUANTIZED_CDAG) != 0u)
                    ? KITE_SELECTED_CLUSTER_QUANTIZED_CDAG
                    : 0u;
            }
            sc.IndexCount = cnode.IndexRangeAndMeta.y;
            sc.MaterialIndex = inst.MaterialAndFlags.x;
            sc.GeometryGeneration = inst.IdentityAndGeneration.w;

            uint selIdx = AllocateSelectedCluster(sc);
            bool useSW = IsSWClusterCandidate(inst, cExt);
            BinClusterToDirtyTiles(selIdx, qn.ViewIndex, view, cMinPX, cMinPY, cMaxPX, cMaxPY, useSW);
        }
    }
}

#endif
