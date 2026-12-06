#ifndef KITE_CLUSTER_DAG_COMMON_HLSLI
#define KITE_CLUSTER_DAG_COMMON_HLSLI

// Byte-locked HLSL mirror of Engine/Renderer/include/Kite/ClusterDAGData.hpp and VisibilityBufferData.hpp

#define KITE_CDAG_MAGIC                    0x47414443u
#define KITE_CDAG_VERSION                  1u
#define KITE_CDGQ_MAGIC                    0x51474443u
#define KITE_CDGQ_VERSION                  2u
#define KITE_CDGQ_DELTA_BIAS               8192
#define KITE_CDGQ_QVERT_STRIDE             12u
#define KITE_CDGQ_QHEADER_STRIDE           48u
#define KITE_CDGQ_FLAG_EXTERIOR_BOUNDARY   1u
#define KITE_CDGQ_FLAG_HAS_TANGENT         2u
#define KITE_CBVH_MAGIC                    0x48564243u
#define KITE_CBVH_VERSION                  1u
#define KITE_CBVH_FANOUT                   4u
#define KITE_CBVH_MAX_DEPTH                10u
#define KITE_CBVH_NODE_STRIDE              256u
#define KITE_CBVH_SLOT_STRIDE              64u
#define KITE_CBVH_SLOT_FLAG_VALID          1u
#define KITE_CBVH_SLOT_FLAG_LEAF           2u
#define KITE_DAG_CUT_FLAG_ENABLE_FRUSTUM     1u
#define KITE_DAG_CUT_FLAG_ENABLE_NORMAL_CONE 2u
#define KITE_DAG_CUT_FLAG_ENABLE_HIZ         4u
#define KITE_DAG_CUT_FLAG_ENABLE_QUEUE_ROUTE 8u
#define KITE_BVH_QUEUE_LEGACY_CDAG_BIT       0x80000000u
#define KITE_BVH_QUEUE_LEAF_SLOT_BIT         0x40000000u
#define KITE_BVH_QUEUE_SINGLE_CLUSTER_BIT    0x20000000u
#define KITE_BVH_QUEUE_TAG_MASK              0xE0000000u
#define KITE_CLUSTER_QUEUE_SW                0u
#define KITE_CLUSTER_QUEUE_HW                1u
#define KITE_CLUSTER_QUEUE_PROGRAMMABLE      2u
#define KITE_VIS_MATERIAL_FLAG_CUTOUT         1024u
#define KITE_VIS_MATERIAL_FLAG_QUANTIZED_CDAG 2048u
#define KITE_VIS_MATERIAL_FLAG_DEFORMED_ARENA 4096u
#define KITE_CDAG_INVALID_INDEX            0xFFFFFFFFu
#define KITE_CDAG_MAX_GPU_NODES            4096u
#define KITE_CDAG_MAX_GPU_GROUPS           2048u
#define KITE_CDAG_MAX_LEVELS               16u
#define KITE_CDAG_ACTIVE_WORDS             128u // 4096 / 32
#define KITE_CDAG_GROUP_WORDS              64u  // 2048 / 32
#define KITE_CDAG_TELEMETRY_COUNT          16u

#define KITE_SELECTED_CLUSTER_DISCRETE_FB  1u
#define KITE_SELECTED_CLUSTER_COARSER_CUT  2u
#define KITE_SELECTED_CLUSTER_QUANTIZED_CDAG 4u
#define KITE_SELECTED_CLUSTER_SW_RASTER      8u
#define KITE_SELECTED_CLUSTER_DEFORMED_ARENA 16u

struct GPUClusterDAGHeader {
    uint Magic;
    uint Version;
    uint NodeCount;
    uint GroupCount;

    uint RootNodeCount;
    uint LevelCount;
    uint TotalIndexCount;
    uint Flags;

    uint GroupsByteOffset;
    uint NodesByteOffset;
    uint GroupMembersByteOffset;
    uint RootListByteOffset;

    uint IndicesByteOffset;
    uint TotalBlobBytes;
    uint GeometryHashLo;
    uint GeometryHashHi;
};

struct GPUClusterDAGGroup {
    float4 BoundsSphere;
    float  Error;
    uint   ChildLevel;
    uint   MaterialSlot;
    uint   Flags;
    uint   ChildOffset;
    uint   ChildCount;
    uint   ParentOffset;
    uint   ParentCount;
};

struct GPUClusterDAGNode {
    float4 SelfSphere;
    float4 ParentSphere;
    float4 ConeApexAndCutoff;
    float4 ConeAxisAndError;
    uint4  IndexRangeAndMeta; // x=LocalIndexOffset, y=IndexCount, z=Level, w=MaterialSlot
    uint4  LinksAndFlags;     // x=NodeIndex, y=ParentGroupIndex, z=ChildGroupIndex, w=Flags
};

struct GPUSelectedCluster {
    uint InstanceIndex;
    uint ClusterIndex;
    uint FirstIndex;
    uint IndexCount;
    int  BaseVertex;
    uint MaterialIndex;
    uint Flags;
    uint GeometryGeneration;
};

struct VisDrawRecord {
    uint InstanceIndex;
    uint ClusterIndex;
    uint BaseIndex;
    int  BaseVertex;
    uint MaterialIndex;
    uint MaterialFlags;
    uint PartitionID;
    uint GeometryGeneration;
};

struct DrawMeshTasksCommand {
    uint DispatchX;
    uint DispatchY;
    uint DispatchZ;
    uint SelectedClusterCount;
};

struct DAGInstanceInput {
    uint InstanceIndex;
    uint MaterialIndex;
    uint MaterialFlags;
    uint PartitionBase;
    uint ForceDiscreteLOD;
    uint MaxLocalClustersOverride;
    uint Reserved0;
    uint Reserved1;
};

struct DAGCutConstants {
    float4 CameraPosAndNear;
    float4 ProjectionParams; // x=projScalePx, y=errorThresholdPx, z=viewH, w=isPerspective
    uint4  Budgets;          // x=InstanceCount, y=MaxOutputClusters, z=MaxTraversalSteps, w=MaxClustersPerInstance
    uint4  FlagsAndArena;    // x=ModeFlags, y=ArenaTotalBytes, z=CutSeed, w=ArgCapacity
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
    float4 HiZParams;        // x=width, y=height, z=levelCount, w=historyValid
    float4 CullThresholds;   // x=hiZDepthEps, y=coneEps, z=swThresholdPx, w=viewW
};

struct DrawIndexedCommand {
    uint indexNum;
    uint instanceNum;
    uint baseIndex;
    int  baseVertex;
    uint baseInstance;
};

GPUClusterDAGHeader KiteLoadDAGHeader(ByteAddressBuffer arena, uint hierOff) {
    uint4 u0 = arena.Load4(hierOff + 0u);
    uint4 u1 = arena.Load4(hierOff + 16u);
    uint4 u2 = arena.Load4(hierOff + 32u);
    uint4 u3 = arena.Load4(hierOff + 48u);
    GPUClusterDAGHeader h;
    h.Magic = u0.x; h.Version = u0.y; h.NodeCount = u0.z; h.GroupCount = u0.w;
    h.RootNodeCount = u1.x; h.LevelCount = u1.y; h.TotalIndexCount = u1.z; h.Flags = u1.w;
    h.GroupsByteOffset = u2.x; h.NodesByteOffset = u2.y; h.GroupMembersByteOffset = u2.z; h.RootListByteOffset = u2.w;
    h.IndicesByteOffset = u3.x; h.TotalBlobBytes = u3.y; h.GeometryHashLo = u3.z; h.GeometryHashHi = u3.w;
    return h;
}

void KiteLoadDAGLevelGroupRange(ByteAddressBuffer arena, uint hierOff, uint level, out uint outOffset, out uint outCount) {
    outOffset = arena.Load(hierOff + 64u + level * 4u);
    outCount  = arena.Load(hierOff + 64u + 64u + level * 4u);
}

GPUClusterDAGGroup KiteLoadDAGGroup(ByteAddressBuffer arena, uint hierOff, uint groupsOff, uint groupIdx) {
    uint baseByte = hierOff + groupsOff + groupIdx * 48u;
    float4 b0 = asfloat(arena.Load4(baseByte + 0u));
    uint4  b1 = arena.Load4(baseByte + 16u);
    uint4  b2 = arena.Load4(baseByte + 32u);
    GPUClusterDAGGroup g;
    g.BoundsSphere = b0;
    g.Error = asfloat(b1.x);
    g.ChildLevel = b1.y;
    g.MaterialSlot = b1.z;
    g.Flags = b1.w;
    g.ChildOffset = b2.x;
    g.ChildCount = b2.y;
    g.ParentOffset = b2.z;
    g.ParentCount = b2.w;
    return g;
}

GPUClusterDAGNode KiteLoadDAGNode(ByteAddressBuffer arena, uint hierOff, uint nodesOff, uint nodeIdx) {
    uint baseByte = hierOff + nodesOff + nodeIdx * 96u;
    GPUClusterDAGNode n;
    n.SelfSphere        = asfloat(arena.Load4(baseByte + 0u));
    n.ParentSphere      = asfloat(arena.Load4(baseByte + 16u));
    n.ConeApexAndCutoff = asfloat(arena.Load4(baseByte + 32u));
    n.ConeAxisAndError  = asfloat(arena.Load4(baseByte + 48u));
    n.IndexRangeAndMeta = arena.Load4(baseByte + 64u);
    n.LinksAndFlags     = arena.Load4(baseByte + 80u);
    return n;
}

uint KitePackDAGGeometryGeneration(uint instanceGeomGen, uint level, uint nodeOrLodIndex) {
    uint h = instanceGeomGen * 0x9E3779B1u;
    h ^= (level + 1u) * 0x85EBCA77u;
    h ^= (nodeOrLodIndex + 1u) * 0xC2B2AE3Du;
    h ^= (h >> 16u);
    h *= 0x7FEB352Du;
    h ^= (h >> 15u);
    return (h == 0u) ? 1u : h;
}

float KiteComputeDAGProjectedError(float4 localSphere, float localError, GPUInstanceData inst, DAGCutConstants cut) {
    float3 worldCenter =
        inst.WorldCol0.xyz * localSphere.x +
        inst.WorldCol1.xyz * localSphere.y +
        inst.WorldCol2.xyz * localSphere.z +
        inst.WorldCol3.xyz;
    float axisScale = max(inst.LocalBoundsMinAndScale.w, 1e-6);
    float worldRadius = max(localSphere.w * axisScale, 0.0);
    float worldError = max(localError * axisScale, 0.0);
    float dist = max(length(worldCenter - cut.CameraPosAndNear.xyz) - worldRadius,
                     max(cut.CameraPosAndNear.w, 1e-4));
    float projScalePixels = cut.ProjectionParams.x;
    return (cut.ProjectionParams.w > 0.5)
        ? (worldError * projScalePixels / dist)
        : (worldError * projScalePixels);
}

struct KiteQuantizedClusterPayloadHeader {
    uint Magic;
    uint Version;
    uint NodeCount;
    int  QuantizeStepShift;
    uint HeadersByteOffset;
    uint VerticesByteOffset;
    uint TrianglesByteOffset;
    uint TotalPayloadBytes;
};

struct KiteQuantizedClusterHeader {
    int3   Origin;
    int    QuantizeStepShift;
    float2 UVMin;
    float2 UVRange;
    uint   VertexByteOffset;
    uint   TriangleByteOffset;
    uint   VertexCount;
    uint   TriangleCount;
};

struct KiteDecodedClusterVertex {
    float3 Position;
    float3 Normal;
    float4 Tangent;
    float2 UV0;
    uint   Flags;
};

inline KiteQuantizedClusterPayloadHeader KiteLoadQuantizedClusterPayloadHeader(ByteAddressBuffer payload, uint baseOffset) {
    KiteQuantizedClusterPayloadHeader h;
    uint4 w0 = payload.Load4(baseOffset + 0u);
    uint4 w1 = payload.Load4(baseOffset + 16u);
    h.Magic               = w0.x;
    h.Version             = w0.y;
    h.NodeCount           = w0.z;
    h.QuantizeStepShift   = asint(w0.w);
    h.HeadersByteOffset   = w1.x;
    h.VerticesByteOffset  = w1.y;
    h.TrianglesByteOffset = w1.z;
    h.TotalPayloadBytes   = w1.w;
    return h;
}

inline KiteQuantizedClusterHeader KiteLoadQuantizedClusterHeader(ByteAddressBuffer payload, uint baseOffset, uint headersByteOffset, uint nodeIndex) {
    KiteQuantizedClusterHeader h;
    uint addr = baseOffset + headersByteOffset + nodeIndex * KITE_CDGQ_QHEADER_STRIDE;
    uint4 w0 = payload.Load4(addr + 0u);
    uint4 w1 = payload.Load4(addr + 16u);
    uint4 w2 = payload.Load4(addr + 32u);
    h.Origin            = int3(asint(w0.x), asint(w0.y), asint(w0.z));
    h.QuantizeStepShift = asint(w0.w);
    h.UVMin             = float2(asfloat(w1.x), asfloat(w1.y));
    h.UVRange           = float2(asfloat(w1.z), asfloat(w1.w));
    h.VertexByteOffset  = w2.x;
    h.TriangleByteOffset = w2.y;
    h.VertexCount       = w2.z;
    h.TriangleCount     = w2.w;
    return h;
}

inline float3 KiteDecodeOctNormal16(uint octX8, uint octY8) {
    float2 f = float2(float(octX8), float(octY8)) * (2.0 / 255.0) - 1.0;
    float3 n = float3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    float t = saturate(-n.z);
    n.x += (n.x >= 0.0) ? -t : t;
    n.y += (n.y >= 0.0) ? -t : t;
    float len2 = dot(n, n);
    return (len2 > 1e-12) ? (n * rsqrt(len2)) : float3(0.0, 0.0, 1.0);
}

inline void KiteBuildOrthonormalBasis(float3 n, out float3 b0, out float3 b1) {
    float s = (n.z >= 0.0) ? 1.0 : -1.0;
    float a = -1.0 / (s + n.z);
    float b = n.x * n.y * a;
    b0 = float3(1.0 + s * n.x * n.x * a, s * b, -s * n.x);
    b1 = float3(b, s + n.y * n.y * a, -n.y);
}

inline KiteDecodedClusterVertex KiteDecodeQuantizedClusterVertex(
    ByteAddressBuffer payload,
    uint baseOffset,
    KiteQuantizedClusterHeader ch,
    uint localVertexIndex)
{
    uint addr = baseOffset + ch.VertexByteOffset + localVertexIndex * KITE_CDGQ_QVERT_STRIDE;
    uint3 w = payload.Load3(addr);

    int3 delta = int3(
        int(w.x & 0x3FFFu) - KITE_CDGQ_DELTA_BIAS,
        int((w.x >> 14u) & 0x3FFFu) - KITE_CDGQ_DELTA_BIAS,
        int(w.y & 0x3FFFu) - KITE_CDGQ_DELTA_BIAS);

    float step = exp2(float(ch.QuantizeStepShift));
    KiteDecodedClusterVertex outV;
    outV.Position = float3(ch.Origin + delta) * step;

    uint octX = (w.y >> 14u) & 0xFFu;
    uint octY = (w.y >> 22u) & 0xFFu;
    outV.Normal = KiteDecodeOctNormal16(octX, octY);

    float3 b0, b1;
    KiteBuildOrthonormalBasis(outV.Normal, b0, b1);
    float angle = float(w.z & 0x3FFu) * (6.28318530717958647692 / 1024.0);
    float tanSign = ((w.y >> 30u) & 1u) != 0u ? -1.0 : 1.0;
    float3 tangentDir = cos(angle) * b0 + sin(angle) * b1;
    outV.Tangent = float4(tangentDir, tanSign);

    uint uQ = (w.z >> 10u) & 0x7FFu;
    uint vQ = (w.z >> 21u) & 0x7FFu;
    outV.UV0 = ch.UVMin + float2(float(uQ), float(vQ)) * (ch.UVRange / 2047.0);
    outV.Flags = (w.x >> 28u) & 0xFu;
    return outV;
}

inline float3 KiteDecodeQuantizedClusterPosition(
    ByteAddressBuffer payload,
    uint baseOffset,
    KiteQuantizedClusterHeader ch,
    uint localVertexIndex)
{
    uint addr = baseOffset + ch.VertexByteOffset + localVertexIndex * KITE_CDGQ_QVERT_STRIDE;
    uint2 w = payload.Load2(addr);

    int3 delta = int3(
        int(w.x & 0x3FFFu) - KITE_CDGQ_DELTA_BIAS,
        int((w.x >> 14u) & 0x3FFFu) - KITE_CDGQ_DELTA_BIAS,
        int(w.y & 0x3FFFu) - KITE_CDGQ_DELTA_BIAS);

    float step = exp2(float(ch.QuantizeStepShift));
    return float3(ch.Origin + delta) * step;
}

inline uint3 KiteLoadClusterLocalTriangleIndices(
    ByteAddressBuffer payload,
    uint baseOffset,
    KiteQuantizedClusterHeader ch,
    uint localTriIndex)
{
    uint byteIdx = ch.TriangleByteOffset + localTriIndex * 3u;
    uint aligned = byteIdx & ~3u;
    uint shift = byteIdx - aligned;
    uint w0 = payload.Load(baseOffset + aligned);
    uint w1 = (shift > 1u) ? payload.Load(baseOffset + aligned + 4u) : 0u;
    uint i0 = (w0 >> (shift * 8u)) & 0xFFu;
    uint byte1 = shift + 1u;
    uint i1 = (byte1 < 4u) ? ((w0 >> (byte1 * 8u)) & 0xFFu) : ((w1 >> ((byte1 - 4u) * 8u)) & 0xFFu);
    uint byte2 = shift + 2u;
    uint i2 = (byte2 < 4u) ? ((w0 >> (byte2 * 8u)) & 0xFFu) : ((w1 >> ((byte2 - 4u) * 8u)) & 0xFFu);
    return uint3(i0, i1, i2);
}

struct KiteClusterBVHHeader {
    uint Magic;
    uint Version;
    uint BVHNodeCount;
    uint BVHClusterIndexCount;

    uint RootBVHNodeIndex;
    uint MaxBVHDepth;
    uint TotalDAGNodeCount;
    uint ParentErrorsByteOffset;

    uint BVHNodesByteOffset;
    uint ClusterIndicesByteOffset;
    uint DAGNodesByteOffset;
    uint TotalBlobBytes;

    uint LevelCount;
    uint IndicesByteOffset;
    uint GeometryHashLo;
    uint GeometryHashHi;
};

struct KiteClusterBVHChildSlot {
    float4 BoundsMinAndMaxParentError;
    float4 BoundsMaxAndMinSelfError;
    float4 LODSphere;
    uint   ChildOffset;
    uint   ChildCount;
    uint   Flags;
    uint   MaterialMaskOrSlot;
};

inline KiteClusterBVHHeader KiteLoadClusterBVHHeader(ByteAddressBuffer buf, uint baseOffset) {
    uint4 w0 = buf.Load4(baseOffset + 0u);
    uint4 w1 = buf.Load4(baseOffset + 16u);
    uint4 w2 = buf.Load4(baseOffset + 32u);
    uint4 w3 = buf.Load4(baseOffset + 48u);
    KiteClusterBVHHeader h;
    h.Magic                  = w0.x; h.Version = w0.y; h.BVHNodeCount = w0.z; h.BVHClusterIndexCount = w0.w;
    h.RootBVHNodeIndex       = w1.x; h.MaxBVHDepth = w1.y; h.TotalDAGNodeCount = w1.z; h.ParentErrorsByteOffset = w1.w;
    h.BVHNodesByteOffset     = w2.x; h.ClusterIndicesByteOffset = w2.y; h.DAGNodesByteOffset = w2.z; h.TotalBlobBytes = w2.w;
    h.LevelCount             = w3.x; h.IndicesByteOffset = w3.y; h.GeometryHashLo = w3.z; h.GeometryHashHi = w3.w;
    return h;
}

inline KiteClusterBVHChildSlot KiteLoadClusterBVHChildSlot(
    ByteAddressBuffer buf,
    uint baseOffset,
    uint bvhNodesOffset,
    uint bvhNodeIndex,
    uint slotIndex)
{
    uint addr = baseOffset + bvhNodesOffset + bvhNodeIndex * KITE_CBVH_NODE_STRIDE + slotIndex * KITE_CBVH_SLOT_STRIDE;
    KiteClusterBVHChildSlot s;
    s.BoundsMinAndMaxParentError = asfloat(buf.Load4(addr + 0u));
    s.BoundsMaxAndMinSelfError   = asfloat(buf.Load4(addr + 16u));
    s.LODSphere                  = asfloat(buf.Load4(addr + 32u));
    uint4 meta                   = buf.Load4(addr + 48u);
    s.ChildOffset                = meta.x;
    s.ChildCount                 = meta.y;
    s.Flags                      = meta.z;
    s.MaterialMaskOrSlot         = meta.w;
    return s;
}

inline float KiteLoadClusterParentError(ByteAddressBuffer buf, uint baseOffset, uint parentErrorsOffset, uint dagNodeIndex) {
    return asfloat(buf.Load(baseOffset + parentErrorsOffset + dagNodeIndex * 4u));
}

inline bool KiteClusterBVHSlotMayContainCut(KiteClusterBVHChildSlot slot, GPUInstanceData inst, DAGCutConstants cut) {
    if ((slot.Flags & KITE_CBVH_SLOT_FLAG_VALID) == 0u || slot.ChildCount == 0u) {
        return false;
    }
    float3 worldCenter =
        inst.WorldCol0.xyz * slot.LODSphere.x +
        inst.WorldCol1.xyz * slot.LODSphere.y +
        inst.WorldCol2.xyz * slot.LODSphere.z +
        inst.WorldCol3.xyz;
    float axisScale = max(inst.LocalBoundsMinAndScale.w, 1e-6);
    float worldRadius = max(slot.LODSphere.w * axisScale, 0.0);
    float distCenter = length(worldCenter - cut.CameraPosAndNear.xyz);
    float nearClip = max(cut.CameraPosAndNear.w, 1e-4);
    float distMin = max(distCenter - worldRadius, nearClip);
    float distMax = max(distCenter + worldRadius, nearClip);
    float projScalePixels = cut.ProjectionParams.x;
    float errThresholdPx = cut.ProjectionParams.y;
    bool isPersp = (cut.ProjectionParams.w > 0.5);

    float maxParentErr = slot.BoundsMinAndMaxParentError.w;
    if (maxParentErr < 1e29) {
        float worldMaxErr = max(maxParentErr * axisScale, 0.0);
        float upperProjParentErr = isPersp ? (worldMaxErr * projScalePixels / distMin) : (worldMaxErr * projScalePixels);
        if (!(upperProjParentErr > errThresholdPx)) {
            return false;
        }
    }

    float minSelfErr = slot.BoundsMaxAndMinSelfError.w;
    if (minSelfErr > 0.0) {
        float worldMinErr = max(minSelfErr * axisScale, 0.0);
        float lowerProjSelfErr = isPersp ? (worldMinErr * projScalePixels / distMax) : (worldMinErr * projScalePixels);
        if (!(lowerProjSelfErr <= errThresholdPx)) {
            return false;
        }
    }
    return true;
}

inline bool KiteClusterMatchesExactCut(
    GPUClusterDAGNode node,
    float parentError,
    GPUInstanceData inst,
    DAGCutConstants cut)
{
    if ((node.LinksAndFlags.w & KITE_SELECTED_CLUSTER_DEFORMED_ARENA) != 0u) {
        return true;
    }
    float selfProjErr = KiteComputeDAGProjectedError(node.SelfSphere, node.ConeAxisAndError.w, inst, cut);
    if (!(selfProjErr <= cut.ProjectionParams.y)) {
        return false;
    }
    if (parentError >= 1e29) {
        return true;
    }
    float parProjErr = KiteComputeDAGProjectedError(node.ParentSphere, parentError, inst, cut);
    return (parProjErr > cut.ProjectionParams.y);
}

inline void KiteDAGInflateLocalAABB(GPUInstanceData inst, inout float3 bMin, inout float3 bMax) {
    float maxWPO = max(inst.LocalBoundsMaxAndPad.w, 0.0f);
    if (maxWPO > 0.0f) {
        float minAxisScale = max(min(length(inst.WorldCol0.xyz), min(length(inst.WorldCol1.xyz), length(inst.WorldCol2.xyz))), 1e-4f);
        float localWPO = maxWPO / minAxisScale;
        bMin -= float3(localWPO, localWPO, localWPO);
        bMax += float3(localWPO, localWPO, localWPO);
    }
}

inline bool KiteBVHFrustumTestLocalAABB(DAGCutConstants cut, GPUInstanceData inst, float3 bMin, float3 bMax) {
    if ((cut.FlagsAndArena.x & KITE_DAG_CUT_FLAG_ENABLE_FRUSTUM) == 0u) {
        return true;
    }
    if (!all(isfinite(bMin)) || !all(isfinite(bMax)) ||
        bMin.x > bMax.x || bMin.y > bMax.y || bMin.z > bMax.z) {
        return true;
    }
    KiteDAGInflateLocalAABB(inst, bMin, bMax);
    float4 clips[8];
    [unroll]
    for (uint i = 0u; i < 8u; ++i) {
        float3 lp = float3(
            (i & 1u) != 0u ? bMax.x : bMin.x,
            (i & 2u) != 0u ? bMax.y : bMin.y,
            (i & 4u) != 0u ? bMax.z : bMin.z);
        float4 wp = KiteInstanceTransformPoint(inst, lp);
        clips[i] =
            cut.ViewProjCol0 * wp.x +
            cut.ViewProjCol1 * wp.y +
            cut.ViewProjCol2 * wp.z +
            cut.ViewProjCol3 * wp.w;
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

inline bool KiteIsDAGNodeConeCulled(GPUClusterDAGNode node, GPUInstanceData inst, DAGCutConstants cut) {
    uint cullMode = (inst.MaterialAndFlags.y >> 24u) & 0xFFu;
    if ((inst.MaterialAndFlags.z & (KITE_GPU_INSTANCE_FLAG_TWO_SIDED | KITE_GPU_INSTANCE_FLAG_HAS_WPO)) != 0u ||
        inst.LocalBoundsMaxAndPad.w > 0.0f ||
        cullMode != 0u) {
        return false;
    }
    float cutoff = node.ConeApexAndCutoff.w;
    float3 localAxis = node.ConeAxisAndError.xyz;
    if (cutoff >= 0.999f || length(localAxis) < 0.5f) {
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
    if (sMin <= 1e-6f || det <= 1e-12f || sMax > sMin * 1.001f) {
        return false;
    }
    if (abs(dot(c0, c1)) > 1e-3f * s0 * s1 ||
        abs(dot(c1, c2)) > 1e-3f * s1 * s2 ||
        abs(dot(c2, c0)) > 1e-3f * s2 * s0) {
        return false;
    }

    float3 worldCenter = KiteInstanceTransformPoint(inst, node.SelfSphere.xyz).xyz;
    float worldRadius = max(node.SelfSphere.w * s0, 0.0f);
    float3 viewPos = (cut.ViewCol0 * worldCenter.x +
                      cut.ViewCol1 * worldCenter.y +
                      cut.ViewCol2 * worldCenter.z +
                      cut.ViewCol3).xyz;
    float depth = -viewPos.z;
    float safeNear = max(cut.CameraPosAndNear.w, 0.001f);
    if ((depth - worldRadius) <= safeNear * 1.05f ||
        length(worldCenter - cut.CameraPosAndNear.xyz) <= worldRadius * 1.05f) {
        return false;
    }

    float3 worldAxis = normalize(c0 * localAxis.x + c1 * localAxis.y + c2 * localAxis.z);
    if (cut.ProjectionParams.w > 0.5f) {
        float3 worldApex = KiteInstanceTransformPoint(inst, node.ConeApexAndCutoff.xyz).xyz;
        float3 viewVec = worldApex - cut.CameraPosAndNear.xyz;
        float dist = length(viewVec);
        if (dist <= 1e-4f) return false;
        return dot(viewVec, worldAxis) >= (cutoff + cut.CullThresholds.y) * dist;
    }
    float3 worldForward = normalize(-float3(cut.ViewCol0.z, cut.ViewCol1.z, cut.ViewCol2.z));
    return dot(worldForward, worldAxis) >= (cutoff + cut.CullThresholds.y);
}

inline uint KiteClassifyClusterQueue(GPUClusterDAGNode node, GPUInstanceData inst, DAGInstanceInput inp, DAGCutConstants cut) {
    if ((inst.MaterialAndFlags.z & (KITE_GPU_INSTANCE_FLAG_CUTOUT | KITE_GPU_INSTANCE_FLAG_HAS_WPO)) != 0u ||
        (inp.MaterialFlags & KITE_VIS_MATERIAL_FLAG_CUTOUT) != 0u ||
        inst.LocalBoundsMaxAndPad.w > 0.0f) {
        return KITE_CLUSTER_QUEUE_PROGRAMMABLE;
    }
    float swThresh = cut.CullThresholds.z;
    if (swThresh <= 0.0f) {
        return KITE_CLUSTER_QUEUE_HW;
    }

    float r = max(node.SelfSphere.w, 0.0f);
    float3 bMin = node.SelfSphere.xyz - float3(r, r, r);
    float3 bMax = node.SelfSphere.xyz + float3(r, r, r);
    float2 minNDC = float2(1e9f, 1e9f);
    float2 maxNDC = float2(-1e9f, -1e9f);
    [unroll]
    for (uint i = 0u; i < 8u; ++i) {
        float3 lp = float3(
            (i & 1u) != 0u ? bMax.x : bMin.x,
            (i & 2u) != 0u ? bMax.y : bMin.y,
            (i & 4u) != 0u ? bMax.z : bMin.z);
        float4 wp = KiteInstanceTransformPoint(inst, lp);
        float4 clip =
            cut.ViewProjCol0 * wp.x +
            cut.ViewProjCol1 * wp.y +
            cut.ViewProjCol2 * wp.z +
            cut.ViewProjCol3 * wp.w;
        if (!all(isfinite(clip)) || clip.w <= 1e-4f || clip.z <= 0.0f || clip.z > clip.w) {
            return KITE_CLUSTER_QUEUE_HW;
        }
        float2 ndc = clip.xy / clip.w;
        minNDC = min(minNDC, ndc);
        maxNDC = max(maxNDC, ndc);
    }

    float2 ndcExtent = max(maxNDC - minNDC, float2(0.0f, 0.0f));
    float2 viewport = float2(max(cut.CullThresholds.w, 1.0f), max(cut.ProjectionParams.z, 1.0f));
    float2 screenExtentPx = ndcExtent * 0.5f * viewport;
    float triCount = max(float(node.IndexRangeAndMeta.y / 3u), 1.0f);
    float avgTriEdgePx = sqrt(max(screenExtentPx.x * screenExtentPx.y, 0.0f) / triCount);
    float maxExtentPx = max(screenExtentPx.x, screenExtentPx.y);
    return (avgTriEdgePx <= swThresh && maxExtentPx <= max(64.0f, swThresh * 32.0f))
        ? KITE_CLUSTER_QUEUE_SW
        : KITE_CLUSTER_QUEUE_HW;
}

#endif // KITE_CLUSTER_DAG_COMMON_HLSLI
