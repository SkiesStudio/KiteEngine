// =============================================================================
// VSMClusterRasterHW.hlsl - UAV-Only HW VSM Shadow Rasterizer
// Dual-compiled HLSL 2021 (DXIL & SPIR-V) for Milestone 29 (M29-B2.2b).
// Provides attachmentless MeshShader (SM 6_5 MSMain) and Vertex Fallback
// (SM 6_0 VSFallbackMain) paths sharing PSMain with space9 Cutout alpha-test
// and optional WPO displacement into RWTexture2D<uint> physical tiles.
// =============================================================================

#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"
#include "WindCommon.hlsli"
#include "MaterialHeightCommon.hlsli"

#define VSM_HW_MAX_VERTS  64u
#define VSM_HW_MAX_TRIS   126u
#define VSM_HW_HASH_SLOTS 128u
#define VSM_HW_FLAG_USE_SPACE9 1u
#define VSM_INST_MAT_FLAG_GRAPH_WPO 0x40000000u
#define VSM_INST_MAT_FLAG_DISPLACED 0x20000000u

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
ByteAddressBuffer                    g_VGPagePool                : register(t4, space8);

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

struct GPUMaterialReliefRecord {
    float4 ReliefParams;     // x=HeightScale, y=ParallaxReferencePlane, z=POMSelfShadowStrength, w=DisplacementMagnitude
    uint4  HeightMapAndMeta; // x=HeightMapTexIdx (space9), y=DisplacementCenterBits, z=PackedReliefMeta, w=PackedFidelityParams
};

#ifndef KITE_BINDLESS_CUBE_CAPACITY
#define KITE_BINDLESS_CUBE_CAPACITY 64
#endif

StructuredBuffer<GPUBindlessMaterialRecord> g_BindlessMaterials      : register(t0, space9);
ByteAddressBuffer                           g_MaterialGraphParamHeap : register(t1, space9);
StructuredBuffer<GPUMaterialReliefRecord>   g_MaterialReliefRecords  : register(t2, space9);
TextureCube                                 g_BindlessTexturesCube[KITE_BINDLESS_CUBE_CAPACITY] : register(t16, space9);
Texture2D                                   g_BindlessTextures2D[]   : register(t2048, space9);
SamplerState                                g_BindlessSamplers[]     : register(s2600, space9);
#include "MaterialCollectionBindless.hlsli"
#include "TerrainDisplacementCommon.hlsli"
#endif

#ifdef KITE_VSM_GRAPH_WPO
// @KITE_GRAPH_DECLARATIONS@
// @KITE_GRAPH_WPO_FUNCTION@
#endif

struct HWVertexOut {
    float4               PositionCS            : SV_Position;
    float2               TexCoord              : TEXCOORD0;
    nointerpolation uint  TileOriginPacked      : TEXCOORD1;
    nointerpolation uint  MaterialIndexAndFlags : TEXCOORD2;
};

float VSMHashInstanceRandom(uint2 identityXY) {
    uint h = identityXY.x * 0x9E3779B1u ^ identityXY.y * 0x85EBCA77u + 0xC2B2AE3Du;
    h ^= h >> 16u;
    h *= 0x7FEB352Du;
    h ^= h >> 15u;
    return float(h & 0x00FFFFFFu) / 16777216.0;
}

float3 VSMApplyOptionalDisplacement(GPUInstanceData inst,
                                    uint matIdx,
                                    float3 localNormal,
                                    float2 texCoord,
                                    float3 worldPos) {
#ifdef KITE_VSM_HW_USE_SPACE9
    if ((u_HWRast.Flags & VSM_HW_FLAG_USE_SPACE9) == 0u || matIdx == 0u) {
        return worldPos;
    }
    GPUBindlessMaterialRecord mat = g_BindlessMaterials[matIdx];
    GPUMaterialReliefRecord relief = g_MaterialReliefRecords[matIdx];
    float dispMag = relief.ReliefParams.w;
    uint reliefMode = relief.HeightMapAndMeta.z & 0xFu;
    if (dispMag <= 1e-5 || (reliefMode != 2u && reliefMode != 3u)) {
        return worldPos;
    }

    uint packedMeta = mat.TextureIndices1AndMeta.z;
    uint smpIdx = min(packedMeta & 0xFFu, 15u);
    uint shadingMode = (packedMeta >> 8u) & 0xFFu;
    float2 uv = (shadingMode >= 5u)
        ? (texCoord * mat.UVAndCoat.xy + mat.UVAndCoat.zw)
        : (texCoord * max(0.01, mat.UVAndCoat.x));

    float dispCenter = asfloat(relief.HeightMapAndMeta.y);
    bool hasExplicitH = (relief.HeightMapAndMeta.z & 0x100000u) != 0u;
    bool useOrmH = (relief.HeightMapAndMeta.z & 0x200000u) != 0u;
    float h = dispCenter;
    if ((relief.HeightMapAndMeta.z & 0x10000000u) != 0u) {
        h = KiteTerrainHeight(texCoord, worldPos, dispCenter,
            mat.TextureIndices0.x, mat.TextureIndices0.y, relief.HeightMapAndMeta.x, smpIdx,
            mat.BaseColor, mat.SecondaryColor, mat.PBRParams, clamp(uint(round(mat.ExtraMaterial.x)), 1u, 8u));
    } else if (hasExplicitH && relief.HeightMapAndMeta.x != 0u) {
        h = saturate(g_BindlessTextures2D[NonUniformResourceIndex(relief.HeightMapAndMeta.x)].SampleLevel(
            g_BindlessSamplers[NonUniformResourceIndex(smpIdx)], uv, 0.0).r);
    } else if (useOrmH && mat.TextureIndices0.z != 0u) {
        float ormA = g_BindlessTextures2D[NonUniformResourceIndex(mat.TextureIndices0.z)].SampleLevel(
            g_BindlessSamplers[NonUniformResourceIndex(smpIdx)], uv, 0.0).a;
        h = KiteDecodeORMAlphaHeightOr(ormA, dispCenter);
    }

    float3 aCol = inst.WorldCol0.xyz;
    float3 bCol = inst.WorldCol1.xyz;
    float3 cCol = inst.WorldCol2.xyz;
    float detSign = dot(aCol, cross(bCol, cCol)) < 0.0 ? -1.0 : 1.0;
    float3 nrmWS = (cross(bCol, cCol) * localNormal.x +
                    cross(cCol, aCol) * localNormal.y +
                    cross(aCol, bCol) * localNormal.z) * detSign;
    float nLenSq = dot(nrmWS, nrmWS);
    nrmWS = (nLenSq > 1e-12) ? (nrmWS * rsqrt(nLenSq)) : float3(0.0, 1.0, 0.0);
    return worldPos + nrmWS * ((h - dispCenter) * dispMag);
#else
    return worldPos;
#endif
}

float3 VSMApplyOptionalWPO(GPUInstanceData inst,
                           uint matIdx,
                           float3 localPos,
                           float3 localNormal,
                           float2 texCoord,
                           float4 vertColor,
                           float3 worldPos,
                           float3 lightPos) {
#ifdef KITE_VSM_GRAPH_WPO
    if ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_WPO) != 0u && matIdx != 0u) {
        GPUBindlessMaterialRecord mat = g_BindlessMaterials[matIdx];
        if (u_HWRast.Pad0 == 0u || mat.TextureIndices1AndMeta.y == u_HWRast.Pad0) {
            float3 aCol = inst.WorldCol0.xyz;
            float3 bCol = inst.WorldCol1.xyz;
            float3 cCol = inst.WorldCol2.xyz;
            float detSign = dot(aCol, cross(bCol, cCol)) < 0.0 ? -1.0 : 1.0;
            float3 nrmWS = (cross(bCol, cCol) * localNormal.x +
                            cross(cCol, aCol) * localNormal.y +
                            cross(aCol, bCol) * localNormal.z) * detSign;
            float nLenSq = dot(nrmWS, nrmWS);
            nrmWS = (nLenSq > 1e-12) ? (nrmWS * rsqrt(nLenSq)) : float3(0.0, 1.0, 0.0);

            KiteWPOInput wpoIn;
            wpoIn.LocalPos = localPos;
            wpoIn.WorldPos = worldPos;
            wpoIn.WorldNormal = nrmWS;
            wpoIn.TexCoord = texCoord;
            wpoIn.VertexColor = vertColor;
            wpoIn.UV1 = texCoord;
            wpoIn.ObjectPos = inst.WorldCol3.xyz;
            wpoIn.ObjectBounds = float4((inst.LocalBoundsMaxAndPad.xyz - inst.LocalBoundsMinAndScale.xyz) * 0.5, max(inst.WorldBoundsSphere.w, 0.001));
            wpoIn.InstanceRandom = VSMHashInstanceRandom(inst.IdentityAndGeneration.xy);
            wpoIn.CameraPos = lightPos;
            return worldPos + KiteEvaluateWPO(wpoIn, asfloat(u_HWRast.TimeSecBits), mat.TextureIndices1AndMeta.x);
        }
    }
    return worldPos;
#else
    float wpoExt = inst.LocalBoundsMaxAndPad.w;
    if ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_WPO) != 0u && wpoExt > 1e-5) {
        float hSpan = max(inst.LocalBoundsMaxAndPad.y - inst.LocalBoundsMinAndScale.y, 1e-4);
        float h = saturate((localPos.y - inst.LocalBoundsMinAndScale.y) / hSpan);
        float t = asfloat(u_HWRast.TimeSecBits);
        if (g_WindEnabled != 0u) {
            float3 windVel = KiteSampleEngineWindWithMask(worldPos, t, 0xFFFFFFFFu);
            float wLen = length(windVel);
            float3 clampedVel = (wLen > 1e-4) ? (windVel * min(wpoExt / wLen, 1.0)) : float3(0.0, 0.0, 0.0);
            worldPos += clampedVel * h;
        } else {
            float sway = sin(t * 2.5 + worldPos.x * 0.7 + worldPos.z * 0.7) * wpoExt * h;
            worldPos += float3(sway, 0.0, sway * 0.5);
        }
    }
    return worldPos;
#endif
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

uint VSMResolveMaterialIndexAndFlags(GPUInstanceData inst,
                                       GPUSelectedCluster sc,
                                       out bool outHasGraphWPO,
                                       out bool outHasDisplacement) {
    uint rawInstMat = g_VSMInstanceMaterialIndices[sc.InstanceIndex];
    outHasGraphWPO = (rawInstMat & VSM_INST_MAT_FLAG_GRAPH_WPO) != 0u;
    outHasDisplacement = (rawInstMat & VSM_INST_MAT_FLAG_DISPLACED) != 0u;
    uint instMatIdx = rawInstMat & 0x00FFFFFFu;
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
groupshared uint3  gs_OutTris[VSM_HW_MAX_TRIS];
groupshared uint   gs_OutTriCount;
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

    VSMTileBinRecord bin = g_VSMHWQueue[validBin ? binIdx : 0u];
    GPUSelectedCluster sc = g_VSMSelectedClusters[bin.ClusterIndex];
    VSMViewDesc view = g_VSMViews[bin.VSMViewIndex];
    GPUInstanceData inst = g_Instances[sc.InstanceIndex];

    uint tilesPerAxis = max(u_HWRast.TilesPerAxis, 1u);
    uint pageX = bin.VirtualPageCoordPacked & 0xFFFFu;
    uint pageY = (bin.VirtualPageCoordPacked >> 16u) & 0xFFFFu;
    uint tileX = bin.PhysicalTileCoordPacked & 0xFFFFu;
    uint tileY = (bin.PhysicalTileCoordPacked >> 16u) & 0xFFFFu;
    uint tileOriginPacked = (tileX & 0xFFFFu) | ((tileY & 0xFFFFu) << 16u);
    float dimF = float(max(view.TableLayoutAndFlags.y, 1u));
    bool hasGraphWPO = false;
    bool hasDisplacement = false;
    uint matAndFlags = validBin ? VSMResolveMaterialIndexAndFlags(inst, sc, hasGraphWPO, hasDisplacement) : 0u;
    bool isCloseRangeView = (bin.VSMViewIndex <= 1u) || (view.TableLayoutAndFlags.z != 0u);
    bool isDeformed = (sc.Flags & KITE_SELECTED_CLUSTER_DEFORMED_ARENA) != 0u;
    bool isVPAG = !isDeformed && ((sc.Flags & KITE_SELECTED_CLUSTER_VPAG_PAGE_POOL) != 0u);
    bool isQuantized = !isDeformed && !isVPAG && ((sc.Flags & KITE_SELECTED_CLUSTER_QUANTIZED_CDAG) != 0u);
    bool needsFullDecode = ((matAndFlags & 0x80000000u) != 0u) ||
                           ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_WPO) != 0u) ||
                           (hasDisplacement && isCloseRangeView);

    if (gtid == 0u) {
        gs_OutTriCount = 0u;
        gs_Overflow = validBin ? 0u : 1u;
    }
    if (!isQuantized && !isVPAG) {
        gs_HashKey[gtid] = 0xFFFFFFFFu;
        gs_HashVal[gtid] = 0u;
        if (gtid == 0u) {
            gs_UniqueVertCount = 0u;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (validBin) {
        uint matIdx = matAndFlags & 0x00FFFFFFu;
#ifdef KITE_VSM_GRAPH_WPO
        bool layoutMatch = false;
        if (hasGraphWPO && matIdx != 0u) {
            GPUBindlessMaterialRecord mat = g_BindlessMaterials[matIdx];
            layoutMatch = (u_HWRast.Pad0 == 0u || mat.TextureIndices1AndMeta.y == u_HWRast.Pad0);
        }
        if (!layoutMatch) {
            validBin = false;
            if (gtid == 0u) {
                gs_Overflow = 1u;
            }
        }
#else
        if (hasGraphWPO) {
            validBin = false;
            if (gtid == 0u) {
                gs_Overflow = 1u;
            }
        }
#endif
    }

    uint triCount = 0u;
    uint vertCount = 0u;

    if (isVPAG) {
        if (validBin) {
            KiteVirtualGeometryPageHeader ph =
                KiteLoadVirtualGeometryPageHeader(g_VGPagePool, sc.FirstIndex);
            if (ph.Magic == KITE_VPAG_MAGIC &&
                sc.ClusterIndex < ph.ClusterCount) {
                KiteQuantizedClusterHeader qCluster = KiteLoadQuantizedClusterHeader(
                    g_VGPagePool, sc.FirstIndex, ph.QuantizedHeadersByteOffset, sc.ClusterIndex);
                triCount = min(qCluster.TriangleCount, VSM_HW_MAX_TRIS);
                vertCount = min(qCluster.VertexCount, VSM_HW_MAX_VERTS);
                if (gtid < triCount) {
                    gs_TriLocalIndices[gtid] = KiteLoadClusterLocalTriangleIndices(
                        g_VGPagePool, sc.FirstIndex, qCluster, gtid);
                }
                if (gtid < vertCount) {
                    float3 localPos;
                    float3 localNormal = float3(0.0, 1.0, 0.0);
                    float2 uv = float2(0.0, 0.0);
                    if (needsFullDecode) {
                        KiteDecodedClusterVertex qv = KiteDecodeQuantizedClusterVertex(
                            g_VGPagePool, sc.FirstIndex, qCluster, gtid);
                        localPos = qv.Position;
                        localNormal = qv.Normal;
                        uv = qv.UV0;
                    } else {
                        localPos = KiteDecodeQuantizedClusterPosition(
                            g_VGPagePool, sc.FirstIndex, qCluster, gtid);
                    }
                    float4 wp = KiteInstanceTransformPoint(inst, localPos);
                    if (hasDisplacement && isCloseRangeView) {
                        wp.xyz = VSMApplyOptionalDisplacement(inst, matAndFlags & 0x00FFFFFFu, localNormal, uv, wp.xyz);
                    }
                    if (needsFullDecode) {
                        wp.xyz = VSMApplyOptionalWPO(inst, matAndFlags & 0x00FFFFFFu, localPos, localNormal, uv, float4(1.0, 1.0, 1.0, 1.0), wp.xyz, view.LightPositionOrDir.xyz);
                    }
                    float4 cp = mul(view.LightViewProjection, wp);
                    gs_ClipPos[gtid] = VSMRemapClipToPhysicalTile(cp, dimF, pageX, pageY, tileX, tileY, tilesPerAxis);
                    gs_TexCoord[gtid] = uv;
                }
            }
        }
        GroupMemoryBarrierWithGroupSync();
    } else if (isQuantized) {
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
                    float3 localPos;
                    float3 localNormal = float3(0.0, 1.0, 0.0);
                    float2 uv = float2(0.0, 0.0);
                    if (needsFullDecode) {
                        KiteDecodedClusterVertex qv = KiteDecodeQuantizedClusterVertex(
                            g_GeometryArena, sc.FirstIndex, qCluster, gtid);
                        localPos = qv.Position;
                        localNormal = qv.Normal;
                        uv = qv.UV0;
                    } else {
                        localPos = KiteDecodeQuantizedClusterPosition(
                            g_GeometryArena, sc.FirstIndex, qCluster, gtid);
                    }
                    float4 wp = KiteInstanceTransformPoint(inst, localPos);
                    if (hasDisplacement && isCloseRangeView) {
                        wp.xyz = VSMApplyOptionalDisplacement(inst, matAndFlags & 0x00FFFFFFu, localNormal, uv, wp.xyz);
                    }
                    if (needsFullDecode) {
                        wp.xyz = VSMApplyOptionalWPO(inst, matAndFlags & 0x00FFFFFFu, localPos, localNormal, uv, float4(1.0, 1.0, 1.0, 1.0), wp.xyz, view.LightPositionOrDir.xyz);
                    }
                    float4 cp = mul(view.LightViewProjection, wp);
                    gs_ClipPos[gtid] = VSMRemapClipToPhysicalTile(cp, dimF, pageX, pageY, tileX, tileY, tilesPerAxis);
                    gs_TexCoord[gtid] = uv;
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
            float4 w0 = asfloat(isDeformed ? g_DeformedArena.Load4(posByte) : g_GeometryArena.Load4(posByte));
            float4 w1 = asfloat(isDeformed ? g_DeformedArena.Load4(posByte + 16u) : g_GeometryArena.Load4(posByte + 16u));
            float3 localPos = w0.xyz;
            float3 localNormal = float3(w0.w, w1.x, w1.y);
            float2 uv = asfloat(isDeformed ? g_DeformedArena.Load2(posByte + 40u) : g_GeometryArena.Load2(posByte + 40u));
            float4 vertColor = asfloat(isDeformed ? g_DeformedArena.Load4(posByte + 48u) : g_GeometryArena.Load4(posByte + 48u));
            float4 wp = KiteInstanceTransformPoint(inst, localPos);
            if (hasDisplacement && isCloseRangeView) {
                wp.xyz = VSMApplyOptionalDisplacement(inst, matAndFlags & 0x00FFFFFFu, localNormal, uv, wp.xyz);
            }
            wp.xyz = VSMApplyOptionalWPO(inst, matAndFlags & 0x00FFFFFFu, localPos, localNormal, uv, vertColor, wp.xyz, view.LightPositionOrDir.xyz);
            float4 cp = mul(view.LightViewProjection, wp);
            gs_ClipPos[gtid] = VSMRemapClipToPhysicalTile(cp, dimF, pageX, pageY, tileX, tileY, tilesPerAxis);
            gs_TexCoord[gtid] = uv;
        }
        GroupMemoryBarrierWithGroupSync();
    }

        bool keep = false;
        uint3 t = uint3(0u, 0u, 0u);
        if (gs_Overflow == 0u && gtid < triCount) {
            t = gs_TriLocalIndices[gtid];
            float4 c0 = gs_ClipPos[t.x];
            float4 c1 = gs_ClipPos[t.y];
            float4 c2 = gs_ClipPos[t.z];

            keep = true;
            if (c0.w > 1e-5 && c1.w > 1e-5 && c2.w > 1e-5) {
                float3 n0 = c0.xyz / c0.w;
                float3 n1 = c1.xyz / c1.w;
                float3 n2 = c2.xyz / c2.w;

                if ((n0.z < 0.0 && n1.z < 0.0 && n2.z < 0.0) ||
                    (n0.z > 1.0 && n1.z > 1.0 && n2.z > 1.0)) {
                    keep = false;
                }

                if (keep) {
                    float invTpa = 1.0 / float(tilesPerAxis);
                    float tileMinX = 2.0 * float(tileX) * invTpa - 1.0 - 1e-4;
                    float tileMaxX = 2.0 * float(tileX + 1u) * invTpa - 1.0 + 1e-4;
                    float tileMaxY = 1.0 - 2.0 * float(tileY) * invTpa + 1e-4;
                    float tileMinY = 1.0 - 2.0 * float(tileY + 1u) * invTpa - 1e-4;

                    float triMinX = min(n0.x, min(n1.x, n2.x));
                    float triMaxX = max(n0.x, max(n1.x, n2.x));
                    float triMinY = min(n0.y, min(n1.y, n2.y));
                    float triMaxY = max(n0.y, max(n1.y, n2.y));
                    if (triMaxX < tileMinX || triMinX > tileMaxX ||
                        triMaxY < tileMinY || triMinY > tileMaxY) {
                        keep = false;
                    }
                }

                if (keep) {
                    uint cullMode = (inst.MaterialAndFlags.y >> 24u) & 0xFFu;
                    if ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_TWO_SIDED) != 0u) {
                        cullMode = 2u;
                    }
                    float det3 = dot(cross(inst.WorldCol0.xyz, inst.WorldCol1.xyz), inst.WorldCol2.xyz);
                    bool reverseWinding = (det3 < 0.0);
                    float ndcArea = (n1.x - n0.x) * (n2.y - n0.y) - (n1.y - n0.y) * (n2.x - n0.x);
                    float frontSign = reverseWinding ? -ndcArea : ndcArea;
                    if (abs(ndcArea) <= 1e-9 ||
                        (cullMode == 0u && frontSign <= 0.0) ||
                        (cullMode == 1u && frontSign >= 0.0)) {
                        keep = false;
                    }
                }
            }
        }

        uint waveCount = WaveActiveCountBits(keep);
        uint laneOffset = WavePrefixCountBits(keep);
        uint waveBase = 0u;
        if (WaveIsFirstLane() && waveCount > 0u) {
            InterlockedAdd(gs_OutTriCount, waveCount, waveBase);
        }
        waveBase = WaveReadLaneFirst(waveBase);
        if (keep) {
            uint outIdx = waveBase + laneOffset;
            if (outIdx < VSM_HW_MAX_TRIS) {
                gs_OutTris[outIdx] = t;
            }
        }
    GroupMemoryBarrierWithGroupSync();

    uint outTCount = (gs_Overflow == 0u) ? min(gs_OutTriCount, VSM_HW_MAX_TRIS) : 0u;
    uint outVCount = (outTCount > 0u) ? vertCount : 0u;
    SetMeshOutputCounts(outVCount, outTCount);

    if (gtid < outVCount) {
        HWVertexOut v;
        v.PositionCS = gs_ClipPos[gtid];
        v.TexCoord = gs_TexCoord[gtid];
        v.TileOriginPacked = tileOriginPacked;
        v.MaterialIndexAndFlags = matAndFlags;
        outVerts[gtid] = v;
    }
    if (gtid < outTCount) {
        outTris[gtid] = gs_OutTris[gtid];
    }
}

#endif // KITE_VSM_HW_MESH_SHADER

#ifdef KITE_VSM_HW_VERTEX_FALLBACK

HWVertexOut VSFallbackMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    HWVertexOut o;
    o.PositionCS = float4(2.0, 2.0, 2.0, 1.0);
    o.TexCoord = float2(0.0, 0.0);
    o.TileOriginPacked = 0u;
    o.MaterialIndexAndFlags = 0u;

    uint binIdx = iid;
    if (binIdx >= u_HWRast.MaxHWBins) {
        return o;
    }

    VSMTileBinRecord bin = g_VSMHWQueue[binIdx];
    GPUSelectedCluster sc = g_VSMSelectedClusters[bin.ClusterIndex];
    VSMViewDesc view = g_VSMViews[bin.VSMViewIndex];
    GPUInstanceData inst = g_Instances[sc.InstanceIndex];

    bool hasGraphWPO = false;
    bool hasDisplacement = false;
    uint matAndFlags = VSMResolveMaterialIndexAndFlags(inst, sc, hasGraphWPO, hasDisplacement);
    bool isCloseRangeView = (bin.VSMViewIndex <= 1u) || (view.TableLayoutAndFlags.z != 0u);
    bool needsFullDecode = ((matAndFlags & 0x80000000u) != 0u) ||
                           ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_WPO) != 0u) ||
                           (hasDisplacement && isCloseRangeView);

    uint triIdx = vid / 3u;
    uint corner = vid - triIdx * 3u;
    bool isDeformed = (sc.Flags & KITE_SELECTED_CLUSTER_DEFORMED_ARENA) != 0u;
    bool isVPAG = !isDeformed && ((sc.Flags & KITE_SELECTED_CLUSTER_VPAG_PAGE_POOL) != 0u);
    bool isQuantized = !isDeformed && !isVPAG && ((sc.Flags & KITE_SELECTED_CLUSTER_QUANTIZED_CDAG) != 0u);

    float3 localPos = float3(0.0, 0.0, 0.0);
    float3 localNormal = float3(0.0, 1.0, 0.0);
    float2 uv = float2(0.0, 0.0);
    float4 vertColor = float4(1.0, 1.0, 1.0, 1.0);

    if (isVPAG) {
        KiteVirtualGeometryPageHeader ph =
            KiteLoadVirtualGeometryPageHeader(g_VGPagePool, sc.FirstIndex);
        if (ph.Magic != KITE_VPAG_MAGIC ||
            sc.ClusterIndex >= ph.ClusterCount) {
            return o;
        }
        KiteQuantizedClusterHeader qCluster = KiteLoadQuantizedClusterHeader(
            g_VGPagePool, sc.FirstIndex, ph.QuantizedHeadersByteOffset, sc.ClusterIndex);
        uint triCount = min(qCluster.TriangleCount, VSM_HW_MAX_TRIS);
        if (triIdx >= triCount) {
            return o;
        }
        uint3 l = KiteLoadClusterLocalTriangleIndices(g_VGPagePool, sc.FirstIndex, qCluster, triIdx);
        uint localVertIdx = (corner == 0u) ? l.x : ((corner == 1u) ? l.y : l.z);
        if (needsFullDecode) {
            KiteDecodedClusterVertex qv = KiteDecodeQuantizedClusterVertex(
                g_VGPagePool, sc.FirstIndex, qCluster, localVertIdx);
            localPos = qv.Position;
            localNormal = qv.Normal;
            uv = qv.UV0;
        } else {
            localPos = KiteDecodeQuantizedClusterPosition(
                g_VGPagePool, sc.FirstIndex, qCluster, localVertIdx);
        }
    } else if (isQuantized) {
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
        if (needsFullDecode) {
            KiteDecodedClusterVertex qv = KiteDecodeQuantizedClusterVertex(
                g_GeometryArena, sc.FirstIndex, qCluster, localVertIdx);
            localPos = qv.Position;
            localNormal = qv.Normal;
            uv = qv.UV0;
        } else {
            localPos = KiteDecodeQuantizedClusterPosition(
                g_GeometryArena, sc.FirstIndex, qCluster, localVertIdx);
        }
    } else {
        uint triCount = min(sc.IndexCount / 3u, VSM_HW_MAX_TRIS);
        if (triIdx >= triCount) {
            return o;
        }
        uint idxAddr = (sc.FirstIndex + triIdx * 3u + corner) * 4u;
        uint idx = isDeformed ? g_DeformedArena.Load(idxAddr) : g_GeometryArena.Load(idxAddr);
        uint globalVert = uint(max(0, sc.BaseVertex + int(idx)));
        uint posByte = globalVert * 64u;
        float4 w0 = asfloat(isDeformed ? g_DeformedArena.Load4(posByte) : g_GeometryArena.Load4(posByte));
        float4 w1 = asfloat(isDeformed ? g_DeformedArena.Load4(posByte + 16u) : g_GeometryArena.Load4(posByte + 16u));
        localPos = w0.xyz;
        localNormal = float3(w0.w, w1.x, w1.y);
        uv = asfloat(isDeformed ? g_DeformedArena.Load2(posByte + 40u) : g_GeometryArena.Load2(posByte + 40u));
        vertColor = asfloat(isDeformed ? g_DeformedArena.Load4(posByte + 48u) : g_GeometryArena.Load4(posByte + 48u));
    }

    uint tilesPerAxis = max(u_HWRast.TilesPerAxis, 1u);
    uint pageX = bin.VirtualPageCoordPacked & 0xFFFFu;
    uint pageY = (bin.VirtualPageCoordPacked >> 16u) & 0xFFFFu;
    uint tileX = bin.PhysicalTileCoordPacked & 0xFFFFu;
    uint tileY = (bin.PhysicalTileCoordPacked >> 16u) & 0xFFFFu;
    float dimF = float(max(view.TableLayoutAndFlags.y, 1u));

    uint matIdx = matAndFlags & 0x00FFFFFFu;
#ifdef KITE_VSM_GRAPH_WPO
    if (!hasGraphWPO || matIdx == 0u) {
        return o;
    }
    if (u_HWRast.Pad0 != 0u && g_BindlessMaterials[matIdx].TextureIndices1AndMeta.y != u_HWRast.Pad0) {
        return o;
    }
#else
    if (hasGraphWPO) {
        return o;
    }
#endif
    float4 wp = KiteInstanceTransformPoint(inst, localPos);
    if (hasDisplacement && isCloseRangeView) {
        wp.xyz = VSMApplyOptionalDisplacement(inst, matIdx, localNormal, uv, wp.xyz);
    }
    if (needsFullDecode) {
        wp.xyz = VSMApplyOptionalWPO(inst, matIdx, localPos, localNormal, uv, vertColor, wp.xyz, view.LightPositionOrDir.xyz);
    }
    float4 cp = mul(view.LightViewProjection, wp);

    o.PositionCS = VSMRemapClipToPhysicalTile(cp, dimF, pageX, pageY, tileX, tileY, tilesPerAxis);
    o.TexCoord = uv;
    o.TileOriginPacked = (tileX & 0xFFFFu) | ((tileY & 0xFFFFu) << 16u);
    o.MaterialIndexAndFlags = matAndFlags;
    return o;
}

#endif // KITE_VSM_HW_VERTEX_FALLBACK

void PSMain(HWVertexOut input) {
    uint2 px = uint2(input.PositionCS.xy);
    uint pageSize = max(u_HWRast.PageSizeTexels, 1u);
    uint2 tileMinPx = uint2(input.TileOriginPacked & 0xFFFFu, (input.TileOriginPacked >> 16u) & 0xFFFFu) * pageSize;
    uint2 tileMaxPx = tileMinPx + pageSize;
    if (px.x < tileMinPx.x || px.x >= tileMaxPx.x ||
        px.y < tileMinPx.y || px.y >= tileMaxPx.y ||
        px.x >= u_HWRast.PoolDim || px.y >= u_HWRast.PoolDim) {
        discard;
    }

    uint depthU = asuint(saturate(input.PositionCS.z));
    if (depthU >= u_VSMPhysicalShadowPages[px]) {
        return;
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

    InterlockedMin(u_VSMPhysicalShadowPages[px], depthU);
}
