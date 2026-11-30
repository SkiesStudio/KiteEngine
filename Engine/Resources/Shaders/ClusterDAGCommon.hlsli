#ifndef AXLE_CLUSTER_DAG_COMMON_HLSLI
#define AXLE_CLUSTER_DAG_COMMON_HLSLI

// Byte-locked HLSL mirror of Engine/Renderer/include/Axle/ClusterDAGData.hpp and VisibilityBufferData.hpp

#define AXLE_CDAG_MAGIC                    0x47414443u
#define AXLE_CDAG_VERSION                  1u
#define AXLE_CDAG_INVALID_INDEX            0xFFFFFFFFu
#define AXLE_CDAG_MAX_GPU_NODES            4096u
#define AXLE_CDAG_MAX_GPU_GROUPS           2048u
#define AXLE_CDAG_MAX_LEVELS               16u
#define AXLE_CDAG_ACTIVE_WORDS             128u // 4096 / 32
#define AXLE_CDAG_GROUP_WORDS              64u  // 2048 / 32
#define AXLE_CDAG_TELEMETRY_COUNT          16u

#define AXLE_SELECTED_CLUSTER_DISCRETE_FB  1u
#define AXLE_SELECTED_CLUSTER_COARSER_CUT  2u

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
    uint4  FlagsAndArena;    // x=ModeFlags, y=ArenaTotalBytes, z=CutSeed, w=Reserved
};

struct DrawIndexedCommand {
    uint indexNum;
    uint instanceNum;
    uint baseIndex;
    int  baseVertex;
    uint baseInstance;
};

GPUClusterDAGHeader AxleLoadDAGHeader(ByteAddressBuffer arena, uint hierOff) {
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

void AxleLoadDAGLevelGroupRange(ByteAddressBuffer arena, uint hierOff, uint level, out uint outOffset, out uint outCount) {
    outOffset = arena.Load(hierOff + 64u + level * 4u);
    outCount  = arena.Load(hierOff + 64u + 64u + level * 4u);
}

GPUClusterDAGGroup AxleLoadDAGGroup(ByteAddressBuffer arena, uint hierOff, uint groupsOff, uint groupIdx) {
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

GPUClusterDAGNode AxleLoadDAGNode(ByteAddressBuffer arena, uint hierOff, uint nodesOff, uint nodeIdx) {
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

uint AxlePackDAGGeometryGeneration(uint instanceGeomGen, uint level, uint nodeOrLodIndex) {
    uint h = instanceGeomGen * 0x9E3779B1u;
    h ^= (level + 1u) * 0x85EBCA77u;
    h ^= (nodeOrLodIndex + 1u) * 0xC2B2AE3Du;
    h ^= (h >> 16u);
    h *= 0x7FEB352Du;
    h ^= (h >> 15u);
    return (h == 0u) ? 1u : h;
}

float AxleComputeDAGProjectedError(float4 localSphere, float localError, GPUInstanceData inst, DAGCutConstants cut) {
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

#endif // AXLE_CLUSTER_DAG_COMMON_HLSLI
