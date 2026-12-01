#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"

struct VisRasterPushConstants {
    uint DrawRecordIndex;
    uint ModeFlags;
    uint PartitionMask;
    uint Reserved;
};

#if defined(__spirv__)
[[vk::push_constant]]
VisRasterPushConstants u_VisRasterPush;
#else
cbuffer VisRasterPushConstantsBuffer : register(b0, space0) {
    VisRasterPushConstants u_VisRasterPush;
};
#endif

cbuffer VisRasterCameraConstants : register(b1, space0) {
    float4x4 u_ViewProjection;
    float4   u_CameraPos;
};

StructuredBuffer<GPUInstanceData>      g_Instances             : register(t0, space8);
StructuredBuffer<GPUSelectedCluster>   g_SelectedClusters      : register(t1, space8);
ByteAddressBuffer                      g_GeometryArena         : register(t2, space8);
StructuredBuffer<DrawMeshTasksCommand> g_MeshTaskArg           : register(t3, space8);
StructuredBuffer<uint>                 g_VisibleClusterIndices : register(t4, space8);

#define AXLE_VIS_MESH_MODE_INDIRECT_LIST 0x80000000u
#define AXLE_MESH_CLUSTERS_PER_TASK 32u
#define AXLE_MESH_CHUNK_TRIS        64u
#define AXLE_MESH_CHUNK_VERTS       192u

struct MeshTaskPayload {
    uint BaseSelectedIdx;
    uint ClusterCount;
    uint ChunkPrefix[AXLE_MESH_CLUSTERS_PER_TASK];
    uint ChunkTotal[AXLE_MESH_CLUSTERS_PER_TASK];
    uint OrigClusterIdx[AXLE_MESH_CLUSTERS_PER_TASK];
};

groupshared MeshTaskPayload s_Payload;
groupshared uint gs_LaneChunks[AXLE_MESH_CLUSTERS_PER_TASK];

[numthreads(AXLE_MESH_CLUSTERS_PER_TASK, 1, 1)]
void TSMain(uint3 gid : SV_GroupID, uint gtid : SV_GroupThreadID) {
    bool useIndirectList = (u_VisRasterPush.ModeFlags & AXLE_VIS_MESH_MODE_INDIRECT_LIST) != 0u;
    uint baseOffset = (!useIndirectList && u_VisRasterPush.ModeFlags > 0u) ? u_VisRasterPush.DrawRecordIndex : 0u;
    uint totalEnd = (!useIndirectList && u_VisRasterPush.ModeFlags > 0u)
        ? (baseOffset + u_VisRasterPush.ModeFlags)
        : g_MeshTaskArg[0].SelectedClusterCount;

    uint baseCluster = baseOffset + gid.x * AXLE_MESH_CLUSTERS_PER_TASK;
    uint validCount = (totalEnd > baseCluster)
        ? min(AXLE_MESH_CLUSTERS_PER_TASK, totalEnd - baseCluster)
        : 0u;

    uint chunks = 0u;
    uint origIdx = 0u;
    if (gtid < validCount) {
        origIdx = useIndirectList ? g_VisibleClusterIndices[baseCluster + gtid] : (baseCluster + gtid);
        GPUSelectedCluster sc = g_SelectedClusters[origIdx];
        uint triCount = sc.IndexCount / 3u;
        chunks = (triCount + (AXLE_MESH_CHUNK_TRIS - 1u)) / AXLE_MESH_CHUNK_TRIS;
    }
    gs_LaneChunks[gtid] = chunks;
    s_Payload.OrigClusterIdx[gtid] = origIdx;
    GroupMemoryBarrierWithGroupSync();

    if (gtid == 0u) {
        s_Payload.BaseSelectedIdx = baseCluster;
        s_Payload.ClusterCount = validCount;
        uint running = 0u;
        [unroll]
        for (uint i = 0u; i < AXLE_MESH_CLUSTERS_PER_TASK; ++i) {
            uint c = (i < validCount) ? gs_LaneChunks[i] : 0u;
            s_Payload.ChunkPrefix[i] = running;
            running += c;
            s_Payload.ChunkTotal[i] = running;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    uint totalChunks = (validCount > 0u) ? s_Payload.ChunkTotal[validCount - 1u] : 0u;
    DispatchMesh(totalChunks, 1u, 1u, s_Payload);
}

struct MeshVertexOut {
    float4 PositionCS : SV_Position;
    nointerpolation uint2 VisID : TEXCOORD0;
};

groupshared uint gs_LocalClusterSlot;

[outputtopology("triangle")]
[numthreads(AXLE_MESH_CHUNK_TRIS, 1, 1)]
void MSMain(
    in payload MeshTaskPayload p,
    uint gtid : SV_GroupThreadID,
    uint3 gid : SV_GroupID,
    out vertices MeshVertexOut outVerts[AXLE_MESH_CHUNK_VERTS],
    out indices uint3 outTris[AXLE_MESH_CHUNK_TRIS])
{
    if (gtid == 0u) {
        gs_LocalClusterSlot = 0xFFFFFFFFu;
    }
    GroupMemoryBarrierWithGroupSync();

    if (gtid < p.ClusterCount && gid.x >= p.ChunkPrefix[gtid] && gid.x < p.ChunkTotal[gtid]) {
        gs_LocalClusterSlot = gtid;
    }
    GroupMemoryBarrierWithGroupSync();

    uint localSlot = gs_LocalClusterSlot;
    uint selectedIdx = 0u;
    uint chunkFirstTri = 0u;
    uint chunkTriCount = 0u;
    GPUSelectedCluster sc = (GPUSelectedCluster)0;

    if (localSlot < p.ClusterCount) {
        selectedIdx = p.OrigClusterIdx[localSlot];
        sc = g_SelectedClusters[selectedIdx];
        uint totalTris = sc.IndexCount / 3u;
        uint localChunk = gid.x - p.ChunkPrefix[localSlot];
        chunkFirstTri = localChunk * AXLE_MESH_CHUNK_TRIS;
        if (chunkFirstTri < totalTris) {
            chunkTriCount = min(AXLE_MESH_CHUNK_TRIS, totalTris - chunkFirstTri);
        }
    }

    SetMeshOutputCounts(chunkTriCount * 3u, chunkTriCount);
    if (gtid >= chunkTriCount) {
        return;
    }

    uint globalTri = chunkFirstTri + gtid;
    uint idxByte = (sc.FirstIndex + globalTri * 3u) * 4u;
    uint3 triIdx = g_GeometryArena.Load3(idxByte);

    GPUInstanceData inst = g_Instances[sc.InstanceIndex];
    int baseVert = sc.BaseVertex;

    [unroll]
    for (uint k = 0u; k < 3u; ++k) {
        int vIdx = baseVert + int(triIdx[k]);
        uint posByte = uint(vIdx) * 64u; // sizeof(RHIVertex3D) == 64; Position at offset 0
        float3 localPos = asfloat(g_GeometryArena.Load3(posByte));
        float4 worldPos = AxleInstanceTransformPoint(inst, localPos);
        MeshVertexOut v;
        v.PositionCS = mul(u_ViewProjection, worldPos);
        v.VisID = uint2(selectedIdx + 1u, globalTri);
        outVerts[gtid * 3u + k] = v;
    }

    outTris[gtid] = uint3(gtid * 3u + 0u, gtid * 3u + 1u, gtid * 3u + 2u);
}

struct PSOutput {
    uint2 VisID : SV_Target0;
};

PSOutput PSMain(MeshVertexOut input) {
    PSOutput o;
    o.VisID = input.VisID;
    return o;
}
