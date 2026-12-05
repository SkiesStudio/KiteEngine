// =============================================================================
// VSMClusterRasterHW.hlsl - UAV-Only HW VSM Shadow Rasterizer
// Dual-compiled HLSL 2021 (DXIL & SPIR-V) for Milestone 29 (M29-B2.2b).
// Provides attachmentless MeshShader (SM 6_5 MSMain) and Vertex Fallback
// (SM 6_0 VSFallbackMain) paths sharing PSMain with space9 Cutout alpha-test
// and optional WPO displacement into RWTexture2D<uint> physical tiles.
// =============================================================================

#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"

#define VSM_HW_MAX_VERTS  64u
#define VSM_HW_MAX_TRIS   126u
#define VSM_HW_HASH_SLOTS 128u
#define VSM_HW_FLAG_USE_SPACE9 1u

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

struct VSMHWRasterPushConstants {
    uint PoolDim;
    uint PageSizeTexels;
    uint TilesPerAxis;
    uint MaxHWBins;
    uint TimeSecBits;
    uint Flags;
    uint Pad0;
    uint Pad1;
};

#if defined(__spirv__)
[[vk::push_constant]]
VSMHWRasterPushConstants g_VSMHWPush;
#define u_HWRast g_VSMHWPush
#else
cbuffer VSMHWRasterPushCB : register(b0, space0) {
    VSMHWRasterPushConstants u_HWRast;
};
#endif

#if defined(__spirv__)
[[vk::image_format("r32ui")]]
#endif
RWTexture2D<uint>                    u_VSMPhysicalShadowPages    : register(u0, space2);
StructuredBuffer<VSMViewDesc>        g_VSMViews                  : register(t1, space2);
StructuredBuffer<VSMTileBinRecord>   g_VSMHWQueue                : register(t2, space2);
StructuredBuffer<GPUSelectedCluster> g_VSMSelectedClusters       : register(t3, space2);

StructuredBuffer<GPUInstanceData>    g_Instances                 : register(t0, space8);
ByteAddressBuffer                    g_GeometryArena             : register(t1, space8);
StructuredBuffer<uint>               g_VSMInstanceMaterialIndices : register(t2, space8);
ByteAddressBuffer                    g_DeformedArena             : register(t3, space8);

#ifdef KITE_VSM_HW_USE_SPACE9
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

struct HWVertexOut {
    float4               PositionCS            : SV_Position;
    float2               TexCoord              : TEXCOORD0;
    nointerpolation uint4 TileBoundsPx          : TEXCOORD1;
    nointerpolation uint  MaterialIndexAndFlags : TEXCOORD2;
};

float3 VSMApplyOptionalWPO(GPUInstanceData inst, float3 localPos, float3 worldPos) {
    float wpoExt = inst.LocalBoundsMaxAndPad.w;
    if ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_WPO) != 0u && wpoExt > 1e-5) {
        float hSpan = max(inst.LocalBoundsMaxAndPad.y - inst.LocalBoundsMinAndScale.y, 1e-4);
        float h = saturate((localPos.y - inst.LocalBoundsMinAndScale.y) / hSpan);
        float t = asfloat(u_HWRast.TimeSecBits);
        float sway = sin(t * 2.5 + worldPos.x * 0.7 + worldPos.z * 0.7) * wpoExt * h;
        worldPos += float3(sway, 0.0, sway * 0.5);
    }
    return worldPos;
}

float4 VSMRemapClipToPhysicalTile(float4 clipPos,
                                    float dimF,
                                    uint pageX,
                                    uint pageY,
                                    uint tileX,
                                    uint tileY,
                                    uint tilesPerAxis) {
    float tpa = float(max(tilesPerAxis, 1u));
    float s = dimF / tpa;
    float ox = (2.0 * (float(tileX) - float(pageX)) + dimF) / tpa - 1.0;
    float oy = 1.0 - (2.0 * (float(tileY) - float(pageY)) + dimF) / tpa;
    return float4(s * clipPos.x + ox * clipPos.w, s * clipPos.y + oy * clipPos.w, clipPos.z, clipPos.w);
}

uint VSMResolveMaterialIndexAndFlags(GPUInstanceData inst, GPUSelectedCluster sc) {
    uint instMatIdx = g_VSMInstanceMaterialIndices[sc.InstanceIndex];
    uint matIdx = (instMatIdx != 0u) ? instMatIdx : sc.MaterialIndex;
    uint isCutout = ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_CUTOUT) != 0u && matIdx != 0u) ? 0x80000000u : 0u;
    return isCutout | (matIdx & 0x00FFFFFFu);
}

#ifdef KITE_VSM_HW_MESH_SHADER

groupshared uint   gs_HashKey[VSM_HW_HASH_SLOTS];
groupshared uint   gs_HashVal[VSM_HW_HASH_SLOTS];
groupshared uint   gs_UniqueVertGlobalIdx[VSM_HW_MAX_VERTS];
groupshared uint   gs_UniqueVertCount;
groupshared uint   gs_Overflow;
groupshared uint3  gs_TriLocalIndices[VSM_HW_MAX_TRIS];
groupshared float4 gs_ClipPos[VSM_HW_MAX_VERTS];
groupshared float2 gs_TexCoord[VSM_HW_MAX_VERTS];

void VSMHWInsertUniqueVertex(uint globalVertIdx) {
    uint h = (globalVertIdx * 2654435761u) & (VSM_HW_HASH_SLOTS - 1u);
    [loop]
    for (uint step = 0u; step < VSM_HW_HASH_SLOTS; ++step) {
        uint slot = (h + step) & (VSM_HW_HASH_SLOTS - 1u);
        uint prev = 0xFFFFFFFFu;
        InterlockedCompareExchange(gs_HashKey[slot], 0xFFFFFFFFu, globalVertIdx, prev);
        if (prev == 0xFFFFFFFFu || prev == globalVertIdx) {
            return;
        }
    }
}

uint VSMHWLookupLocalVertex(uint globalVertIdx) {
    uint h = (globalVertIdx * 2654435761u) & (VSM_HW_HASH_SLOTS - 1u);
    [loop]
    for (uint step = 0u; step < VSM_HW_HASH_SLOTS; ++step) {
        uint slot = (h + step) & (VSM_HW_HASH_SLOTS - 1u);
        if (gs_HashKey[slot] == globalVertIdx) {
            return min(gs_HashVal[slot], VSM_HW_MAX_VERTS - 1u);
        }
    }
    return 0u;
}

[outputtopology("triangle")]
[numthreads(128, 1, 1)]
void MSMain(uint3 gid : SV_GroupID,
            uint gtid : SV_GroupThreadID,
            out vertices HWVertexOut outVerts[VSM_HW_MAX_VERTS],
            out indices uint3 outTris[VSM_HW_MAX_TRIS]) {
    uint binIdx = gid.x;
    bool validBin = (binIdx < u_HWRast.MaxHWBins);

    gs_HashKey[gtid] = 0xFFFFFFFFu;
    gs_HashVal[gtid] = 0u;
    if (gtid == 0u) {
        gs_UniqueVertCount = 0u;
        gs_Overflow = validBin ? 0u : 1u;
    }
    GroupMemoryBarrierWithGroupSync();

    VSMTileBinRecord bin = g_VSMHWQueue[validBin ? binIdx : 0u];
    GPUSelectedCluster sc = g_VSMSelectedClusters[bin.ClusterIndex];
    VSMViewDesc view = g_VSMViews[bin.VSMViewIndex];
    GPUInstanceData inst = g_Instances[sc.InstanceIndex];

    uint pageSize = max(u_HWRast.PageSizeTexels, 1u);
    uint tilesPerAxis = max(u_HWRast.TilesPerAxis, 1u);
    uint pageX = bin.VirtualPageCoordPacked & 0xFFFFu;
    uint pageY = (bin.VirtualPageCoordPacked >> 16u) & 0xFFFFu;
    uint tileX = bin.PhysicalTileCoordPacked & 0xFFFFu;
    uint tileY = (bin.PhysicalTileCoordPacked >> 16u) & 0xFFFFu;
    uint4 tileBoundsPx = uint4(tileX * pageSize, tileY * pageSize, (tileX + 1u) * pageSize, (tileY + 1u) * pageSize);
    float dimF = float(max(view.TableLayoutAndFlags.y, 1u));
    uint matAndFlags = validBin ? VSMResolveMaterialIndexAndFlags(inst, sc) : 0u;

    uint triCount = 0u;
    uint vertCount = 0u;
    bool isDeformed = (sc.Flags & KITE_SELECTED_CLUSTER_DEFORMED_ARENA) != 0u;
    bool isQuantized = !isDeformed && ((sc.Flags & KITE_SELECTED_CLUSTER_QUANTIZED_CDAG) != 0u);

    if (isQuantized) {
        if (validBin) {
            KiteQuantizedClusterPayloadHeader qPayload =
                KiteLoadQuantizedClusterPayloadHeader(g_GeometryArena, sc.FirstIndex);
            if (qPayload.Magic == KITE_CDGQ_MAGIC &&
                qPayload.Version == KITE_CDGQ_VERSION &&
                sc.ClusterIndex < qPayload.NodeCount) {
                KiteQuantizedClusterHeader qCluster = KiteLoadQuantizedClusterHeader(
                    g_GeometryArena, sc.FirstIndex, qPayload.HeadersByteOffset, sc.ClusterIndex);
                triCount = min(qCluster.TriangleCount, VSM_HW_MAX_TRIS);
                vertCount = min(qCluster.VertexCount, VSM_HW_MAX_VERTS);
                if (gtid < triCount) {
                    gs_TriLocalIndices[gtid] = KiteLoadClusterLocalTriangleIndices(
                        g_GeometryArena, sc.FirstIndex, qCluster, gtid);
                }
                if (gtid < vertCount) {
                    KiteDecodedClusterVertex qv = KiteDecodeQuantizedClusterVertex(
                        g_GeometryArena, sc.FirstIndex, qCluster, gtid);
                    float4 wp = KiteInstanceTransformPoint(inst, qv.Position);
                    wp.xyz = VSMApplyOptionalWPO(inst, qv.Position, wp.xyz);
                    float4 cp = mul(view.LightViewProjection, wp);
                    gs_ClipPos[gtid] = VSMRemapClipToPhysicalTile(cp, dimF, pageX, pageY, tileX, tileY, tilesPerAxis);
                    gs_TexCoord[gtid] = qv.UV0;
                }
            }
        }
        GroupMemoryBarrierWithGroupSync();
    } else {
        triCount = validBin ? min(sc.IndexCount / 3u, VSM_HW_MAX_TRIS) : 0u;
        uint3 triGlobal = uint3(0u, 0u, 0u);
        if (gtid < triCount) {
            uint idxByte = (sc.FirstIndex + gtid * 3u) * 4u;
            uint3 triIdx = isDeformed ? g_DeformedArena.Load3(idxByte) : g_GeometryArena.Load3(idxByte);
            triGlobal = uint3(
                uint(max(0, sc.BaseVertex + int(triIdx.x))),
                uint(max(0, sc.BaseVertex + int(triIdx.y))),
                uint(max(0, sc.BaseVertex + int(triIdx.z))));
            VSMHWInsertUniqueVertex(triGlobal.x);
            VSMHWInsertUniqueVertex(triGlobal.y);
            VSMHWInsertUniqueVertex(triGlobal.z);
        }
        GroupMemoryBarrierWithGroupSync();

        if (gs_HashKey[gtid] != 0xFFFFFFFFu) {
            uint localV = 0u;
            InterlockedAdd(gs_UniqueVertCount, 1u, localV);
            if (localV < VSM_HW_MAX_VERTS) {
                gs_HashVal[gtid] = localV;
                gs_UniqueVertGlobalIdx[localV] = gs_HashKey[gtid];
            } else {
                gs_Overflow = 1u;
            }
        }
        GroupMemoryBarrierWithGroupSync();

        vertCount = min(gs_UniqueVertCount, VSM_HW_MAX_VERTS);
        if (gtid < triCount && gs_Overflow == 0u) {
            gs_TriLocalIndices[gtid] = uint3(
                VSMHWLookupLocalVertex(triGlobal.x),
                VSMHWLookupLocalVertex(triGlobal.y),
                VSMHWLookupLocalVertex(triGlobal.z));
        }
        if (gtid < vertCount && gs_Overflow == 0u) {
            uint posByte = gs_UniqueVertGlobalIdx[gtid] * 64u;
            float3 localPos = asfloat(isDeformed ? g_DeformedArena.Load3(posByte) : g_GeometryArena.Load3(posByte));
            float2 uv = asfloat(isDeformed ? g_DeformedArena.Load2(posByte + 40u) : g_GeometryArena.Load2(posByte + 40u));
            float4 wp = KiteInstanceTransformPoint(inst, localPos);
            wp.xyz = VSMApplyOptionalWPO(inst, localPos, wp.xyz);
            float4 cp = mul(view.LightViewProjection, wp);
            gs_ClipPos[gtid] = VSMRemapClipToPhysicalTile(cp, dimF, pageX, pageY, tileX, tileY, tilesPerAxis);
            gs_TexCoord[gtid] = uv;
        }
        GroupMemoryBarrierWithGroupSync();
    }

    uint outTCount = (gs_Overflow == 0u) ? triCount : 0u;
    uint outVCount = (outTCount > 0u) ? vertCount : 0u;
    SetMeshOutputCounts(outVCount, outTCount);

    if (gtid < outVCount) {
        HWVertexOut v;
        v.PositionCS = gs_ClipPos[gtid];
        v.TexCoord = gs_TexCoord[gtid];
        v.TileBoundsPx = tileBoundsPx;
        v.MaterialIndexAndFlags = matAndFlags;
        outVerts[gtid] = v;
    }
    if (gtid < outTCount) {
        outTris[gtid] = gs_TriLocalIndices[gtid];
    }
}

#endif // KITE_VSM_HW_MESH_SHADER

#ifdef KITE_VSM_HW_VERTEX_FALLBACK

HWVertexOut VSFallbackMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    HWVertexOut o;
    o.PositionCS = float4(2.0, 2.0, 2.0, 1.0);
    o.TexCoord = float2(0.0, 0.0);
    o.TileBoundsPx = uint4(0u, 0u, 0u, 0u);
    o.MaterialIndexAndFlags = 0u;

    uint binIdx = iid;
    if (binIdx >= u_HWRast.MaxHWBins) {
        return o;
    }

    VSMTileBinRecord bin = g_VSMHWQueue[binIdx];
    GPUSelectedCluster sc = g_VSMSelectedClusters[bin.ClusterIndex];
    VSMViewDesc view = g_VSMViews[bin.VSMViewIndex];
    GPUInstanceData inst = g_Instances[sc.InstanceIndex];

    uint triIdx = vid / 3u;
    uint corner = vid - triIdx * 3u;
    bool isDeformed = (sc.Flags & KITE_SELECTED_CLUSTER_DEFORMED_ARENA) != 0u;
    bool isQuantized = !isDeformed && ((sc.Flags & KITE_SELECTED_CLUSTER_QUANTIZED_CDAG) != 0u);

    float3 localPos = float3(0.0, 0.0, 0.0);
    float2 uv = float2(0.0, 0.0);

    if (isQuantized) {
        KiteQuantizedClusterPayloadHeader qPayload =
            KiteLoadQuantizedClusterPayloadHeader(g_GeometryArena, sc.FirstIndex);
        if (qPayload.Magic != KITE_CDGQ_MAGIC ||
            qPayload.Version != KITE_CDGQ_VERSION ||
            sc.ClusterIndex >= qPayload.NodeCount) {
            return o;
        }
        KiteQuantizedClusterHeader qCluster = KiteLoadQuantizedClusterHeader(
            g_GeometryArena, sc.FirstIndex, qPayload.HeadersByteOffset, sc.ClusterIndex);
        uint triCount = min(qCluster.TriangleCount, VSM_HW_MAX_TRIS);
        if (triIdx >= triCount) {
            return o;
        }
        uint3 l = KiteLoadClusterLocalTriangleIndices(g_GeometryArena, sc.FirstIndex, qCluster, triIdx);
        uint localVertIdx = (corner == 0u) ? l.x : ((corner == 1u) ? l.y : l.z);
        KiteDecodedClusterVertex qv = KiteDecodeQuantizedClusterVertex(
            g_GeometryArena, sc.FirstIndex, qCluster, localVertIdx);
        localPos = qv.Position;
        uv = qv.UV0;
    } else {
        uint triCount = min(sc.IndexCount / 3u, VSM_HW_MAX_TRIS);
        if (triIdx >= triCount) {
            return o;
        }
        uint idxAddr = (sc.FirstIndex + triIdx * 3u + corner) * 4u;
        uint idx = isDeformed ? g_DeformedArena.Load(idxAddr) : g_GeometryArena.Load(idxAddr);
        uint globalVert = uint(max(0, sc.BaseVertex + int(idx)));
        uint posByte = globalVert * 64u;
        localPos = asfloat(isDeformed ? g_DeformedArena.Load3(posByte) : g_GeometryArena.Load3(posByte));
        uv = asfloat(isDeformed ? g_DeformedArena.Load2(posByte + 40u) : g_GeometryArena.Load2(posByte + 40u));
    }

    uint pageSize = max(u_HWRast.PageSizeTexels, 1u);
    uint tilesPerAxis = max(u_HWRast.TilesPerAxis, 1u);
    uint pageX = bin.VirtualPageCoordPacked & 0xFFFFu;
    uint pageY = (bin.VirtualPageCoordPacked >> 16u) & 0xFFFFu;
    uint tileX = bin.PhysicalTileCoordPacked & 0xFFFFu;
    uint tileY = (bin.PhysicalTileCoordPacked >> 16u) & 0xFFFFu;
    float dimF = float(max(view.TableLayoutAndFlags.y, 1u));

    float4 wp = KiteInstanceTransformPoint(inst, localPos);
    wp.xyz = VSMApplyOptionalWPO(inst, localPos, wp.xyz);
    float4 cp = mul(view.LightViewProjection, wp);

    o.PositionCS = VSMRemapClipToPhysicalTile(cp, dimF, pageX, pageY, tileX, tileY, tilesPerAxis);
    o.TexCoord = uv;
    o.TileBoundsPx = uint4(tileX * pageSize, tileY * pageSize, (tileX + 1u) * pageSize, (tileY + 1u) * pageSize);
    o.MaterialIndexAndFlags = VSMResolveMaterialIndexAndFlags(inst, sc);
    return o;
}

#endif // KITE_VSM_HW_VERTEX_FALLBACK

void PSMain(HWVertexOut input) {
    uint2 px = uint2(input.PositionCS.xy);
    if (px.x < input.TileBoundsPx.x || px.x >= input.TileBoundsPx.z ||
        px.y < input.TileBoundsPx.y || px.y >= input.TileBoundsPx.w ||
        px.x >= u_HWRast.PoolDim || px.y >= u_HWRast.PoolDim) {
        discard;
    }

#ifdef KITE_VSM_HW_USE_SPACE9
    if ((u_HWRast.Flags & VSM_HW_FLAG_USE_SPACE9) != 0u &&
        (input.MaterialIndexAndFlags & 0x80000000u) != 0u) {
        uint matIdx = input.MaterialIndexAndFlags & 0x00FFFFFFu;
        GPUBindlessMaterialRecord mat = g_BindlessMaterials[matIdx];
        uint packedMeta = mat.TextureIndices1AndMeta.z;
        uint smpIdx = packedMeta & 0xFFu;
        uint shadingMode = (packedMeta >> 8u) & 0xFFu;
        uint texFlags = (packedMeta >> 16u) & 0xFFFFu;
        float2 uv = (shadingMode >= 5u)
            ? (input.TexCoord * mat.UVAndCoat.xy + mat.UVAndCoat.zw)
            : (input.TexCoord * max(0.01, mat.UVAndCoat.x));
        float alpha = mat.BaseColor.a;
        if ((texFlags & 8u) != 0u) {
            alpha *= g_BindlessTextures2D[NonUniformResourceIndex(mat.TextureIndices0.x)].SampleLevel(
                g_BindlessSamplers[NonUniformResourceIndex(smpIdx)], uv, 0.0).a;
        }
        if (alpha < saturate(mat.SheenAndSSS.w)) {
            discard;
        }
    }
#endif

    uint depthU = asuint(saturate(input.PositionCS.z));
    InterlockedMin(u_VSMPhysicalShadowPages[px], depthU);
}
