#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"

struct VisRasterPushConstants {
    uint DrawRecordIndex;
    uint ModeFlags;
    uint PackedViewport; // low 16 bits = Width, high 16 bits = Height
    uint PackedCullState; // bits 0..1 = CullMode (0=None,1=Back,2=Front), bit 2 = ReverseWinding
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
    float4   u_TimeParams;
};

StructuredBuffer<GPUInstanceData>      g_Instances             : register(t0, space8);
StructuredBuffer<GPUSelectedCluster>   g_SelectedClusters      : register(t1, space8);
ByteAddressBuffer                      g_GeometryArena         : register(t2, space8);
StructuredBuffer<DrawMeshTasksCommand> g_MeshTaskArg           : register(t3, space8);
StructuredBuffer<uint>                 g_VisibleClusterIndices : register(t4, space8);
ByteAddressBuffer                      g_DeformedArena         : register(t5, space8);
ByteAddressBuffer                      g_VGPagePool            : register(t6, space8);

#ifdef KITE_VIS_CUTOUT
struct GPUBindlessMaterialRecord {
    float4 BaseColor;
    float4 SecondaryColor;
    float4 PBRParams;
    float4 UVAndCoat;
    float4 ExtraMaterial;
    float4 SheenAndSSS; // w = AlphaCutoff on Cutout materials
    uint4  TextureIndices0;
    uint4  TextureIndices1AndMeta;
};
StructuredBuffer<GPUBindlessMaterialRecord> g_BindlessMaterials    : register(t0, space9);
Texture2D                                   g_BindlessTextures2D[] : register(t2048, space9);
SamplerState                                g_BindlessSamplers[]   : register(s2600, space9);
#endif

#define KITE_VIS_MESH_MODE_INDIRECT_LIST 0x80000000u
#define KITE_MESH_CLUSTERS_PER_TASK      32u
#define KITE_MESH_MAX_VERTS              64u
#define KITE_MESH_MAX_TRIS               126u
#define KITE_MESH_HASH_SLOTS             128u

struct MeshTaskPayload {
    uint ClusterCount;
    uint OrigClusterIdx[KITE_MESH_CLUSTERS_PER_TASK];
};

groupshared MeshTaskPayload s_Payload;

[numthreads(KITE_MESH_CLUSTERS_PER_TASK, 1, 1)]
void TSMain(uint3 gid : SV_GroupID, uint gtid : SV_GroupThreadID) {
    bool useIndirectList = (u_VisRasterPush.ModeFlags & KITE_VIS_MESH_MODE_INDIRECT_LIST) != 0u;
    uint baseOffset = (!useIndirectList && u_VisRasterPush.ModeFlags > 0u) ? u_VisRasterPush.DrawRecordIndex : 0u;
    uint totalEnd = (!useIndirectList && u_VisRasterPush.ModeFlags > 0u)
        ? (baseOffset + u_VisRasterPush.ModeFlags)
        : g_MeshTaskArg[0].SelectedClusterCount;

    uint baseCluster = baseOffset + gid.x * KITE_MESH_CLUSTERS_PER_TASK;
    uint validCount = (totalEnd > baseCluster)
        ? min(KITE_MESH_CLUSTERS_PER_TASK, totalEnd - baseCluster)
        : 0u;

    if (gtid < validCount) {
        s_Payload.OrigClusterIdx[gtid] = useIndirectList ? g_VisibleClusterIndices[baseCluster + gtid] : (baseCluster + gtid);
    } else if (gtid < KITE_MESH_CLUSTERS_PER_TASK) {
        s_Payload.OrigClusterIdx[gtid] = 0u;
    }
    if (gtid == 0u) {
        s_Payload.ClusterCount = validCount;
    }
    GroupMemoryBarrierWithGroupSync();

    // Cluster-only invariant: every emitted cluster has <= 64 unique vertices & <= 126 triangles -> 1 mesh workgroup per cluster.
    DispatchMesh(validCount, 1u, 1u, s_Payload);
}

struct MeshVertexOut {
    float4 PositionCS : SV_Position;
#ifdef KITE_VIS_CUTOUT
    float2 TexCoord   : TEXCOORD1;
#endif
};

struct MeshPrimOut {
    nointerpolation uint VisID : TEXCOORD0;
#ifdef KITE_VIS_CUTOUT
    nointerpolation uint MaterialIndex : TEXCOORD2;
#endif
};

// Fragment input struct with explicit PerPrimitiveEXT decoration for SPIR-V (DXC #6862).
struct MeshPrimPSIn {
#if defined(__spirv__)
    [[vk::ext_extension("SPV_EXT_mesh_shader")]]
    [[vk::ext_capability(5283)]]
    [[vk::ext_decorate(5271)]]
#endif
    nointerpolation uint VisID : TEXCOORD0;
#ifdef KITE_VIS_CUTOUT
#if defined(__spirv__)
    [[vk::ext_extension("SPV_EXT_mesh_shader")]]
    [[vk::ext_capability(5283)]]
    [[vk::ext_decorate(5271)]]
#endif
    nointerpolation uint MaterialIndex : TEXCOORD2;
#endif
};

groupshared uint   gs_HashKey[KITE_MESH_HASH_SLOTS];
groupshared uint   gs_HashVal[KITE_MESH_HASH_SLOTS];
groupshared uint   gs_UniqueVertGlobalIdx[KITE_MESH_MAX_VERTS];
groupshared uint   gs_UniqueVertCount;
groupshared uint   gs_OverflowFallback;
groupshared uint3  gs_TriLocalIndices[KITE_MESH_MAX_TRIS];
groupshared float4 gs_ClipPos[KITE_MESH_MAX_VERTS];
#ifdef KITE_VIS_CUTOUT
groupshared float2 gs_TexCoord[KITE_MESH_MAX_VERTS];
#endif
groupshared uint   gs_VisibleTriCount;
groupshared uint3  gs_SurvivingTris[KITE_MESH_MAX_TRIS];
groupshared uint   gs_SurvivingTriID[KITE_MESH_MAX_TRIS];

uint InsertUniqueVertex(uint globalVertIdx) {
    uint h = (globalVertIdx * 2654435761u) & (KITE_MESH_HASH_SLOTS - 1u);
    [loop]
    for (uint step = 0u; step < KITE_MESH_HASH_SLOTS; ++step) {
        uint slot = (h + step) & (KITE_MESH_HASH_SLOTS - 1u);
        uint prev = 0xFFFFFFFFu;
        InterlockedCompareExchange(gs_HashKey[slot], 0xFFFFFFFFu, globalVertIdx, prev);
        if (prev == 0xFFFFFFFFu || prev == globalVertIdx) {
            return slot;
        }
    }
    return 0u;
}

uint LookupLocalVertex(uint globalVertIdx) {
    uint h = (globalVertIdx * 2654435761u) & (KITE_MESH_HASH_SLOTS - 1u);
    [loop]
    for (uint step = 0u; step < KITE_MESH_HASH_SLOTS; ++step) {
        uint slot = (h + step) & (KITE_MESH_HASH_SLOTS - 1u);
        if (gs_HashKey[slot] == globalVertIdx) {
            uint localV = gs_HashVal[slot];
            return (localV < KITE_MESH_MAX_VERTS) ? localV : 0u;
        }
    }
    return 0u;
}

bool CullClusterTriangle(float4 c0, float4 c1, float4 c2, float2 viewportSize, uint cullMode, bool reverseWinding) {
    // Near/far/sides trivial clip frustum reject (works cleanly even when w differs across vertices)
    if (c0.w <= 0.0 && c1.w <= 0.0 && c2.w <= 0.0) return true;
    if (c0.x < -c0.w && c1.x < -c1.w && c2.x < -c2.w) return true;
    if (c0.x >  c0.w && c1.x >  c1.w && c2.x >  c2.w) return true;
    if (c0.y < -c0.w && c1.y < -c1.w && c2.y < -c2.w) return true;
    if (c0.y >  c0.w && c1.y >  c1.w && c2.y >  c2.w) return true;
    if (c0.z <  0.0  && c1.z <  0.0  && c2.z <  0.0)  return true;
    if (c0.z >  c0.w && c1.z >  c1.w && c2.z >  c2.w) return true;

    // Only evaluate screen-space winding / sub-pixel tests when strictly in front of camera
    if (c0.w > 0.0 && c1.w > 0.0 && c2.w > 0.0) {
        float2 ndc0 = c0.xy / c0.w;
        float2 ndc1 = c1.xy / c1.w;
        float2 ndc2 = c2.xy / c2.w;

        float2 e1 = ndc1 - ndc0;
        float2 e2 = ndc2 - ndc0;
        float det = e1.x * e2.y - e1.y * e2.x;
        float signedArea = reverseWinding ? -det : det;

        if (abs(signedArea) <= 1e-12) {
            return true; // Degenerate zero-area triangle
        }
        if (cullMode == 1u && signedArea <= 0.0) {
            return true; // Backface culled (FrontCounterClockwise = !reverseWinding)
        }
        if (cullMode == 2u && signedArea >= 0.0) {
            return true; // Frontface culled
        }

        // Conservative top-left pixel-center AABB sub-pixel cull (with 1/256 px sub-pixel snap guard)
        if (viewportSize.x > 0.0 && viewportSize.y > 0.0) {
            float2 px0 = float2(ndc0.x * 0.5 + 0.5, 0.5 - ndc0.y * 0.5) * viewportSize;
            float2 px1 = float2(ndc1.x * 0.5 + 0.5, 0.5 - ndc1.y * 0.5) * viewportSize;
            float2 px2 = float2(ndc2.x * 0.5 + 0.5, 0.5 - ndc2.y * 0.5) * viewportSize;
            float2 bbMin = min(px0, min(px1, px2)) - float2(0.5 + (1.0 / 256.0), 0.5 + (1.0 / 256.0));
            float2 bbMax = max(px0, max(px1, px2)) - float2(0.5 - (1.0 / 256.0), 0.5 - (1.0 / 256.0));
            if (any(ceil(bbMin) > floor(bbMax))) {
                return true;
            }
        }
    }
    return false;
}

[outputtopology("triangle")]
[numthreads(128, 1, 1)]
void MSMain(
    in payload MeshTaskPayload p,
    uint gtid : SV_GroupThreadID,
    uint3 gid : SV_GroupID,
    out vertices MeshVertexOut outVerts[KITE_MESH_MAX_VERTS],
    out indices uint3 outTris[KITE_MESH_MAX_TRIS],
    out primitives MeshPrimOut outPrims[KITE_MESH_MAX_TRIS])
{
    gs_HashKey[gtid] = 0xFFFFFFFFu;
    gs_HashVal[gtid] = 0xFFFFFFFFu;
    if (gtid == 0u) {
        gs_UniqueVertCount = 0u;
        gs_OverflowFallback = 0u;
        gs_VisibleTriCount = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    uint selectedIdx = (gid.x < p.ClusterCount) ? p.OrigClusterIdx[gid.x] : 0u;
    GPUSelectedCluster sc = g_SelectedClusters[selectedIdx];
    bool isDeformed = (sc.Flags & KITE_SELECTED_CLUSTER_DEFORMED_ARENA) != 0u;
    bool isVPAG = ((sc.Flags & KITE_SELECTED_CLUSTER_VPAG_PAGE_POOL) != 0u) && !isDeformed;
    uint triCount = 0u;
    uint uniqueVertCount = 0u;

    GPUInstanceData inst = g_Instances[sc.InstanceIndex];
    if (isVPAG) {
        if (gid.x < p.ClusterCount) {
            KiteVirtualGeometryPageHeader ph = KiteLoadVirtualGeometryPageHeader(g_VGPagePool, sc.FirstIndex);
            if (ph.Magic == KITE_VPAG_MAGIC && sc.ClusterIndex < ph.ClusterCount) {
                KiteQuantizedClusterHeader qCluster = KiteLoadQuantizedClusterHeader(
                    g_VGPagePool, sc.FirstIndex, ph.QuantizedHeadersByteOffset, sc.ClusterIndex);
                triCount = min(qCluster.TriangleCount, KITE_MESH_MAX_TRIS);
                uniqueVertCount = min(qCluster.VertexCount, KITE_MESH_MAX_VERTS);
                if (gtid < triCount) {
                    gs_TriLocalIndices[gtid] = KiteLoadClusterLocalTriangleIndices(
                        g_VGPagePool, sc.FirstIndex, qCluster, gtid);
                }
                if (gtid < uniqueVertCount) {
                    KiteDecodedClusterVertex qv = KiteDecodeQuantizedClusterVertex(
                        g_VGPagePool, sc.FirstIndex, qCluster, gtid);
                    gs_ClipPos[gtid] = mul(u_ViewProjection, KiteInstanceTransformPoint(inst, qv.Position));
#ifdef KITE_VIS_CUTOUT
                    gs_TexCoord[gtid] = qv.UV0;
#endif
                }
            }
        }
        GroupMemoryBarrierWithGroupSync();
    } else {
        triCount = (gid.x < p.ClusterCount) ? min(sc.IndexCount / 3u, KITE_MESH_MAX_TRIS) : 0u;

        uint3 triGlobalVerts = uint3(0u, 0u, 0u);
        if (gtid < triCount) {
            uint idxByte = (sc.FirstIndex + gtid * 3u) * 4u;
            uint3 triIdx = isDeformed ? g_DeformedArena.Load3(idxByte) : g_GeometryArena.Load3(idxByte);
            triGlobalVerts = uint3(
                uint(max(0, sc.BaseVertex + int(triIdx.x))),
                uint(max(0, sc.BaseVertex + int(triIdx.y))),
                uint(max(0, sc.BaseVertex + int(triIdx.z))));
            InsertUniqueVertex(triGlobalVerts.x);
            InsertUniqueVertex(triGlobalVerts.y);
            InsertUniqueVertex(triGlobalVerts.z);
        }
        GroupMemoryBarrierWithGroupSync();

        if (gs_HashKey[gtid] != 0xFFFFFFFFu) {
            uint localV = 0u;
            InterlockedAdd(gs_UniqueVertCount, 1u, localV);
            if (localV < KITE_MESH_MAX_VERTS) {
                gs_HashVal[gtid] = localV;
                gs_UniqueVertGlobalIdx[localV] = gs_HashKey[gtid];
            } else {
                gs_OverflowFallback = 1u;
            }
        }
        GroupMemoryBarrierWithGroupSync();

        uniqueVertCount = min(gs_UniqueVertCount, KITE_MESH_MAX_VERTS);
        if (gtid < triCount) {
            gs_TriLocalIndices[gtid] = uint3(
                LookupLocalVertex(triGlobalVerts.x),
                LookupLocalVertex(triGlobalVerts.y),
                LookupLocalVertex(triGlobalVerts.z));
        }

        // Transform each unique vertex in the cluster EXACTLY ONCE
        if (gtid < uniqueVertCount) {
            uint posByte = gs_UniqueVertGlobalIdx[gtid] * 64u; // sizeof(RHIVertex3D) == 64; Position at offset 0
            float3 localPos = isDeformed
                ? asfloat(g_DeformedArena.Load3(posByte))
                : asfloat(g_GeometryArena.Load3(posByte));
            float4 worldPos = KiteInstanceTransformPoint(inst, localPos);
            gs_ClipPos[gtid] = mul(u_ViewProjection, worldPos);
#ifdef KITE_VIS_CUTOUT
            gs_TexCoord[gtid] = isDeformed
                ? asfloat(g_DeformedArena.Load2(posByte + 40u))
                : asfloat(g_GeometryArena.Load2(posByte + 40u)); // TexCoord at offset 40
#endif
        }
        GroupMemoryBarrierWithGroupSync();
    }

    float2 viewportSize = float2(
        float(u_VisRasterPush.PackedViewport & 0xFFFFu),
        float((u_VisRasterPush.PackedViewport >> 16u) & 0xFFFFu));
    uint cullMode = u_VisRasterPush.PackedCullState & 3u;
    bool reverseWinding = (u_VisRasterPush.PackedCullState & 4u) != 0u;

    if (gtid < triCount && gs_OverflowFallback == 0u) {
        uint3 l = gs_TriLocalIndices[gtid];
        if (!CullClusterTriangle(gs_ClipPos[l.x], gs_ClipPos[l.y], gs_ClipPos[l.z], viewportSize, cullMode, reverseWinding)) {
            uint outT = 0u;
            InterlockedAdd(gs_VisibleTriCount, 1u, outT);
            if (outT < KITE_MESH_MAX_TRIS) {
                gs_SurvivingTris[outT] = l;
                gs_SurvivingTriID[outT] = gtid;
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();

    uint outTCount = min(gs_VisibleTriCount, KITE_MESH_MAX_TRIS);
    uint outVCount = (outTCount > 0u) ? uniqueVertCount : 0u;
    SetMeshOutputCounts(outVCount, outTCount);

    if (gtid < outVCount) {
        MeshVertexOut mv;
        mv.PositionCS = gs_ClipPos[gtid];
#ifdef KITE_VIS_CUTOUT
        mv.TexCoord = gs_TexCoord[gtid];
#endif
        outVerts[gtid] = mv;
    }
    if (gtid < outTCount) {
        outTris[gtid] = gs_SurvivingTris[gtid];
        MeshPrimOut mp;
        mp.VisID = ((selectedIdx + 1u) << 7u) | (gs_SurvivingTriID[gtid] & 0x7Fu);
#ifdef KITE_VIS_CUTOUT
        mp.MaterialIndex = sc.MaterialIndex;
#endif
        outPrims[gtid] = mp;
    }
}

uint PSMain(MeshVertexOut input, MeshPrimPSIn prim) : SV_Target0 {
#ifdef KITE_VIS_CUTOUT
    GPUBindlessMaterialRecord mat = g_BindlessMaterials[prim.MaterialIndex];
    uint packedMeta = mat.TextureIndices1AndMeta.z;
    uint smpIdx = packedMeta & 0xFFu;
    uint shadingMode = (packedMeta >> 8u) & 0xFFu;
    uint texFlags = (packedMeta >> 16u) & 0xFFFFu;
    float2 uv = (shadingMode >= 5u)
        ? (input.TexCoord * mat.UVAndCoat.xy + mat.UVAndCoat.zw)
        : (input.TexCoord * max(0.01, mat.UVAndCoat.x));
    float alpha = mat.BaseColor.a;
    if (shadingMode >= 5u && (texFlags & 8u) != 0u) {
        alpha *= g_BindlessTextures2D[NonUniformResourceIndex(mat.TextureIndices0.x)].Sample(
            g_BindlessSamplers[NonUniformResourceIndex(smpIdx)], uv).a;
    }
    if (alpha < saturate(mat.SheenAndSSS.w)) {
        discard;
    }
#endif
    return prim.VisID;
}
