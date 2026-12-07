// =============================================================================
// VisBufferSkeletalSkin.hlsl - Opt-In Compute Skeletal Nanite Skinning & Refit
// Dual-compiled HLSL 2021 (DXIL 6.0 & SPIR-V 1.3) for Milestone 29 (M29-D1.1b).
// Deforms canonical SkeletalVertex (t & t-1) into TransientDeformedArena,
// refits per-cluster AABBs/spheres + dynamic bone-scale error multipliers,
// and updates 4-way Cluster BVH nodes for VisBuffer and VSM traversal.
// =============================================================================

#include "SkinningCommon.hlsli"
#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"

#define KITE_SKIN_BVH_SLOT_READY_BIT 0x80000000u

struct KiteSkinnedSourceVertex48 {
    float3 Position;       // offset  0
    uint   NormalOct;      // offset 12
    uint   TangentOct;     // offset 16
    uint   TexCoord0;      // offset 20
    uint   Color;          // offset 24
    uint   JointIndices01; // offset 28
    uint   JointIndices23; // offset 32
    uint   JointWeights;   // offset 36
    uint   TexCoord1;      // offset 40
    uint   MorphAux;       // offset 44
};

struct KiteSkinnedSourceVertexUnpacked {
    float3 Position;
    float3 Normal;
    float4 Tangent;
    float2 TexCoord;
    float4 Color;
    uint4  JointIndices;
    float4 JointWeights;
    uint   MorphAux;
};

cbuffer ComputeSkinDispatchCB : register(b0, space0) {
    uint u_VertexCount;
    uint u_ClusterCount;
    uint u_BVHNodeCount;
    uint u_BVHClusterIndexCount;

    uint u_VertByteOffset;
    uint u_PrevPosByteOffset;
    uint u_CBVHByteOffset;
    uint u_DAGNodesByteOffset;

    uint u_BVHNodesByteOffset;
    uint u_ClusterIndicesByteOffset;
    uint u_IndicesByteOffset;
    uint u_ParentErrorsByteOffset;

    uint u_TotalCBVHBytes;
    uint u_RootBVHNodeIndex;
    uint u_MaxBVHDepth;
    uint u_PassFlags; // 0 = propagate internal bounds bottom-up, 1 = strip READY bits

    uint u_SCLUDescriptorsOff;
    uint u_SCLUVertIndicesOff;
    uint u_SCLULocalTrisOff;
    uint u_SCLUActiveBonesOff;

    uint u_SCLUBVHNodesOff;
    uint u_SCLUBVHClusterIndicesOff;
    uint u_TotalExpandedIndices;
    uint u_Reserved0;

    uint u_MorphTargetCount;
    uint u_MorphDataFloat4Offset;
    uint u_MorphFlags; // bit 0 = has prev morph weights
    uint u_Reserved1;
};

StructuredBuffer<KiteSkinnedSourceVertex48> g_SourceSkinnedVertices : register(t0, space2);
ByteAddressBuffer                           g_SourceSCLU            : register(t1, space2);
StructuredBuffer<float4>                    g_MorphData             : register(t2, space2);
RWByteAddressBuffer                         u_DeformedArena         : register(u3, space2);

KiteSkinnedSourceVertexUnpacked KiteLoadSkeletalSourceVertex(uint vertIdx) {
    KiteSkinnedSourceVertex48 p = g_SourceSkinnedVertices[vertIdx];
    KiteSkinnedSourceVertexUnpacked o;
    o.Position = p.Position;
    o.Normal = KiteDecodeOctahedral(KiteUnpackSnorm16x2(p.NormalOct));
    o.Tangent = KiteDecodeOctahedralTangent(KiteUnpackSnorm16x2(p.TangentOct));
    o.TexCoord = KiteUnpackHalf2(p.TexCoord0);
    o.Color = KiteUnpackUnorm8x4(p.Color);
    o.JointIndices = KiteUnpackUint16x4(p.JointIndices01, p.JointIndices23);
    o.JointWeights = KiteUnpackUnorm8x4(p.JointWeights);
    o.MorphAux = p.MorphAux;
    return o;
}

[numthreads(64, 1, 1)]
void CSSkinVertices(uint3 dtid : SV_DispatchThreadID) {
    uint vIdx = dtid.x;
    if (vIdx >= u_VertexCount) {
        return;
    }

    KiteSkinnedSourceVertexUnpacked src = KiteLoadSkeletalSourceVertex(vIdx);

    float3 basePosCurr = src.Position;
    float3 basePosPrev = src.Position;
    float3 baseNormal = src.Normal;
    float4 baseTangent = src.Tangent;
    const bool hasPrevDenseMorph = (u_MorphTargetCount > 0u) && ((u_MorphFlags & 1u) != 0u);
    const bool hasCSRMorph = (u_MorphTargetCount == 0u) && ((u_SkinFlags & 4u) != 0u);
    const bool hasPrevCSRMorph = hasCSRMorph && ((u_SkinFlags & 8u) != 0u);
    if (u_MorphTargetCount > 0u) {
        const uint wVecs = (u_MorphTargetCount + 3u) >> 2u;
        const uint currWBase = u_MorphDataFloat4Offset;
        const uint prevWBase = u_MorphDataFloat4Offset + wVecs;
        const uint deltasBase = u_MorphDataFloat4Offset + 2u * wVecs;
        for (uint t = 0u; t < u_MorphTargetCount; ++t) {
            const uint vecIdx = t >> 2u;
            const uint compIdx = t & 3u;
            const float cw = g_MorphData[currWBase + vecIdx][compIdx];
            const float pw = hasPrevDenseMorph ? g_MorphData[prevWBase + vecIdx][compIdx] : cw;
            if (abs(cw) > 1e-6f || abs(pw) > 1e-6f) {
                const uint dBase = deltasBase + (t * u_VertexCount + vIdx) * 2u;
                const float3 dp = g_MorphData[dBase + 0u].xyz;
                const float3 dn = g_MorphData[dBase + 1u].xyz;
                basePosCurr += dp * cw;
                baseNormal += dn * cw;
                basePosPrev += dp * pw;
            }
        }
        const float nLen = length(baseNormal);
        if (nLen > 1e-5f) {
            baseNormal /= nLen;
        }
    } else if (hasCSRMorph) {
        KiteApplyMorphVertex(src.MorphAux, basePosCurr, baseNormal, baseTangent);
        if (hasPrevCSRMorph) {
            KiteApplyMorphPosition(src.MorphAux, true, basePosPrev);
        } else {
            basePosPrev = basePosCurr;
        }
    }

    float3 outPos = basePosCurr;
    float3 outNormal = baseNormal;
    float4 outTangent = baseTangent;
    KiteSkinVertex(
        u_SkinCurrPaletteOffset,
        basePosCurr,
        baseNormal,
        baseTangent,
        src.JointIndices,
        src.JointWeights,
        outPos,
        outNormal,
        outTangent);

    uint dstVertByte = u_VertByteOffset + vIdx * 64u;
    u_DeformedArena.Store4(dstVertByte + 0u,
        uint4(asuint(outPos.x), asuint(outPos.y), asuint(outPos.z), asuint(outNormal.x)));
    u_DeformedArena.Store4(dstVertByte + 16u,
        uint4(asuint(outNormal.y), asuint(outNormal.z), asuint(outTangent.x), asuint(outTangent.y)));
    u_DeformedArena.Store4(dstVertByte + 32u,
        uint4(asuint(outTangent.z), asuint(outTangent.w), asuint(src.TexCoord.x), asuint(src.TexCoord.y)));
    u_DeformedArena.Store4(dstVertByte + 48u, asuint(src.Color));

    bool hasPrevHistory = (u_SkinFlags & 1u) != 0u;
    bool hasPrevAnyMorph = hasPrevDenseMorph || hasPrevCSRMorph;
    float3 prevPos = outPos;
    if (hasPrevHistory || hasPrevAnyMorph) {
        uint paletteOff = hasPrevHistory ? u_SkinPrevPaletteOffset : u_SkinCurrPaletteOffset;
        prevPos = KiteSkinPosition(
            paletteOff,
            basePosPrev,
            src.JointIndices,
            src.JointWeights);
    }

    uint dstPrevByte = u_PrevPosByteOffset + vIdx * 16u;
    u_DeformedArena.Store4(dstPrevByte,
        uint4(asuint(prevPos.x), asuint(prevPos.y), asuint(prevPos.z), asuint((hasPrevHistory || hasPrevAnyMorph) ? 1.0f : 0.0f)));
}

groupshared float3 gs_ClusterMin[64];
groupshared float3 gs_ClusterMax[64];

uint3 LoadSCLULocalTriangle(uint localTrisBaseByte, uint triByteOffset, uint triIndex) {
    uint byteIdx = localTrisBaseByte + triByteOffset + triIndex * 3u;
    uint aligned = byteIdx & ~3u;
    uint shift = byteIdx - aligned;
    uint w0 = g_SourceSCLU.Load(aligned);
    uint w1 = (shift > 1u) ? g_SourceSCLU.Load(aligned + 4u) : 0u;
    uint i0 = (w0 >> (shift * 8u)) & 0xFFu;
    uint b1 = shift + 1u;
    uint i1 = (b1 < 4u) ? ((w0 >> (b1 * 8u)) & 0xFFu) : ((w1 >> ((b1 - 4u) * 8u)) & 0xFFu);
    uint b2 = shift + 2u;
    uint i2 = (b2 < 4u) ? ((w0 >> (b2 * 8u)) & 0xFFu) : ((w1 >> ((b2 - 4u) * 8u)) & 0xFFu);
    return uint3(i0, i1, i2);
}

[numthreads(64, 1, 1)]
void CSRefitClusters(uint3 gid : SV_GroupID, uint gtid : SV_GroupThreadID) {
    uint clusterIdx = gid.x;
    if (clusterIdx >= u_ClusterCount) {
        return;
    }

    uint descBase = u_SCLUDescriptorsOff + clusterIdx * 80u;
    float4 bindSphere = asfloat(g_SourceSCLU.Load4(descBase + 0u));
    float4 bindMinErr = asfloat(g_SourceSCLU.Load4(descBase + 16u));
    float4 bindMaxCone = asfloat(g_SourceSCLU.Load4(descBase + 32u));
    uint4 vertTriRange = g_SourceSCLU.Load4(descBase + 48u);
    uint4 boneMatRange = g_SourceSCLU.Load4(descBase + 64u);

    uint cVertOff = vertTriRange.x;
    uint cVertCount = min(vertTriRange.y, 64u);
    uint cTriByteOff = vertTriRange.z;
    uint cTriCount = min(vertTriRange.w, 126u);
    uint cBoneOff = boneMatRange.x;
    uint cBoneCount = boneMatRange.y;
    uint cMatSlot = boneMatRange.z;

    float3 laneMin = float3(1e30f, 1e30f, 1e30f);
    float3 laneMax = float3(-1e30f, -1e30f, -1e30f);
    if (gtid < cVertCount) {
        uint srcVertIdx = g_SourceSCLU.Load(u_SCLUVertIndicesOff + (cVertOff + gtid) * 4u);
        uint vByte = u_VertByteOffset + min(srcVertIdx, max(u_VertexCount, 1u) - 1u) * 64u;
        float3 p = asfloat(u_DeformedArena.Load3(vByte));
        laneMin = p;
        laneMax = p;
    }
    gs_ClusterMin[gtid] = laneMin;
    gs_ClusterMax[gtid] = laneMax;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 32u; stride > 0u; stride >>= 1u) {
        if (gtid < stride) {
            gs_ClusterMin[gtid] = min(gs_ClusterMin[gtid], gs_ClusterMin[gtid + stride]);
            gs_ClusterMax[gtid] = max(gs_ClusterMax[gtid], gs_ClusterMax[gtid + stride]);
        }
        GroupMemoryBarrierWithGroupSync();
    }

    // Expand local cluster uint8 triangles to canonical mesh uint32 indices in DeformedArena CBVH blob.
    uint expandedIdxBaseByte = u_CBVHByteOffset + u_IndicesByteOffset;
    for (uint ti = gtid; ti < cTriCount; ti += 64u) {
        uint3 localTri = LoadSCLULocalTriangle(u_SCLULocalTrisOff, cTriByteOff, ti);
        uint v0 = g_SourceSCLU.Load(u_SCLUVertIndicesOff + (cVertOff + min(localTri.x, max(cVertCount, 1u) - 1u)) * 4u);
        uint v1 = g_SourceSCLU.Load(u_SCLUVertIndicesOff + (cVertOff + min(localTri.y, max(cVertCount, 1u) - 1u)) * 4u);
        uint v2 = g_SourceSCLU.Load(u_SCLUVertIndicesOff + (cVertOff + min(localTri.z, max(cVertCount, 1u) - 1u)) * 4u);
        uint outByte = expandedIdxBaseByte + (cTriByteOff + ti * 3u) * 4u;
        u_DeformedArena.Store3(outByte, uint3(v0, v1, v2));
    }

    if (gtid == 0u) {
        float3 bMin = gs_ClusterMin[0];
        float3 bMax = gs_ClusterMax[0];
        if (cVertCount == 0u || !all(isfinite(bMin)) || !all(isfinite(bMax)) ||
            bMin.x > bMax.x || bMin.y > bMax.y || bMin.z > bMax.z) {
            bMin = bindMinErr.xyz;
            bMax = bindMaxCone.xyz;
        }
        float3 pad = float3(1e-3f, 1e-3f, 1e-3f);
        bMin -= pad;
        bMax += pad;

        float3 center = 0.5f * (bMin + bMax);
        float radius = max(0.5f * length(bMax - bMin), max(bindSphere.w * 0.01f, 1e-4f));

        // Conservative dynamic error scaling across all active bones influencing this cluster.
        float maxActiveBoneScale = 1.0f;
        if (((u_SkinFlags & 2u) != 0u) && (u_SkinJointCount > 0u) && (cBoneCount > 0u)) {
            maxActiveBoneScale = 0.0f;
            const bool isDqsRowLayout = (u_SkinFlags & 48u) != 0u;
            for (uint bi = 0u; bi < cBoneCount; ++bi) {
                uint boneIdx = g_SourceSCLU.Load(u_SCLUActiveBonesOff + (cBoneOff + bi) * 4u);
                float4 r0, r1, r2;
                KiteLoadSkinRows(u_SkinCurrPaletteOffset, boneIdx, r0, r1, r2);
                if (isDqsRowLayout) {
                    maxActiveBoneScale = max(maxActiveBoneScale, max(abs(r2.x), max(abs(r2.y), abs(r2.z))));
                } else {
                    float sx = length(float3(r0.x, r1.x, r2.x));
                    float sy = length(float3(r0.y, r1.y, r2.y));
                    float sz = length(float3(r0.z, r1.z, r2.z));
                    maxActiveBoneScale = max(maxActiveBoneScale, max(sx, max(sy, sz)));
                }
            }
            maxActiveBoneScale = max(maxActiveBoneScale, 1e-4f);
        }
        float scaledError = max(bindMinErr.w, 1e-4f) * maxActiveBoneScale;

        uint dagNodeByte = u_CBVHByteOffset + u_DAGNodesByteOffset + clusterIdx * 96u;
        u_DeformedArena.Store4(dagNodeByte + 0u, uint4(asuint(center.x), asuint(center.y), asuint(center.z), asuint(radius)));
        u_DeformedArena.Store4(dagNodeByte + 16u, uint4(asuint(center.x), asuint(center.y), asuint(center.z), asuint(radius)));
        u_DeformedArena.Store4(dagNodeByte + 32u, uint4(asuint(center.x), asuint(center.y), asuint(center.z), asuint(1.0f)));
        u_DeformedArena.Store4(dagNodeByte + 48u, uint4(0u, asuint(1.0f), 0u, asuint(scaledError)));
        u_DeformedArena.Store4(dagNodeByte + 64u, uint4(cTriByteOff, cTriCount * 3u, 0u, cMatSlot));
        u_DeformedArena.Store4(dagNodeByte + 80u, uint4(clusterIdx, 0xFFFFFFFFu, 0xFFFFFFFFu, KITE_SELECTED_CLUSTER_DEFORMED_ARENA));

        u_DeformedArena.Store(u_CBVHByteOffset + u_ParentErrorsByteOffset + clusterIdx * 4u, asuint(1e30f));
    }
}

void WriteCBVHChildSlotToDeformedArena(uint slotByteAddr, float3 bMin, float3 bMax, float4 lodSphere,
                                       float maxParentErr, float minSelfErr,
                                       uint childOffset, uint childCount, uint flags, uint matSlot) {
    u_DeformedArena.Store4(slotByteAddr + 0u,  uint4(asuint(bMin.x), asuint(bMin.y), asuint(bMin.z), asuint(maxParentErr)));
    u_DeformedArena.Store4(slotByteAddr + 16u, uint4(asuint(bMax.x), asuint(bMax.y), asuint(bMax.z), asuint(minSelfErr)));
    u_DeformedArena.Store4(slotByteAddr + 32u, uint4(asuint(lodSphere.x), asuint(lodSphere.y), asuint(lodSphere.z), asuint(lodSphere.w)));
    u_DeformedArena.Store4(slotByteAddr + 48u, uint4(childOffset, childCount, flags, matSlot));
}

[numthreads(64, 1, 1)]
void CSRefitBVHInitAndLeaves(uint3 dtid : SV_DispatchThreadID) {
    uint idx = dtid.x;
    if (idx == 0u) {
        u_DeformedArena.Store4(u_CBVHByteOffset + 0u,
            uint4(KITE_CBVH_MAGIC, KITE_CBVH_VERSION, u_BVHNodeCount, u_BVHClusterIndexCount));
        u_DeformedArena.Store4(u_CBVHByteOffset + 16u,
            uint4(u_RootBVHNodeIndex, u_MaxBVHDepth, u_ClusterCount, u_ParentErrorsByteOffset));
        u_DeformedArena.Store4(u_CBVHByteOffset + 32u,
            uint4(u_BVHNodesByteOffset, u_ClusterIndicesByteOffset, u_DAGNodesByteOffset, u_TotalCBVHBytes));
        u_DeformedArena.Store4(u_CBVHByteOffset + 48u,
            uint4(1u, u_IndicesByteOffset, u_ClusterCount, u_TotalExpandedIndices));
    }

    if (idx < u_BVHClusterIndexCount) {
        uint cIdx = g_SourceSCLU.Load(u_SCLUBVHClusterIndicesOff + idx * 4u);
        u_DeformedArena.Store(u_CBVHByteOffset + u_ClusterIndicesByteOffset + idx * 4u, cIdx);
    }

    if (idx >= u_BVHNodeCount) {
        return;
    }

    for (uint si = 0u; si < KITE_CBVH_FANOUT; ++si) {
        uint srcSlotByte = u_SCLUBVHNodesOff + idx * KITE_CBVH_NODE_STRIDE + si * KITE_CBVH_SLOT_STRIDE;
        uint dstSlotByte = u_CBVHByteOffset + u_BVHNodesByteOffset + idx * KITE_CBVH_NODE_STRIDE + si * KITE_CBVH_SLOT_STRIDE;

        float4 w0 = asfloat(g_SourceSCLU.Load4(srcSlotByte + 0u));
        float4 w1 = asfloat(g_SourceSCLU.Load4(srcSlotByte + 16u));
        float4 w2 = asfloat(g_SourceSCLU.Load4(srcSlotByte + 32u));
        uint4 meta = g_SourceSCLU.Load4(srcSlotByte + 48u);

        uint childOffset = meta.x;
        uint childCount = meta.y;
        uint flags = meta.z & (~KITE_SKIN_BVH_SLOT_READY_BIT);
        uint matSlot = meta.w;

        if ((flags & KITE_CBVH_SLOT_FLAG_VALID) != 0u &&
            (flags & KITE_CBVH_SLOT_FLAG_LEAF) != 0u &&
            childCount > 0u) {
            float3 bMin = float3(1e30f, 1e30f, 1e30f);
            float3 bMax = float3(-1e30f, -1e30f, -1e30f);
            float minSelfErr = 1e30f;

            for (uint ci = 0u; ci < childCount; ++ci) {
                uint cNodeIdx = g_SourceSCLU.Load(u_SCLUBVHClusterIndicesOff + (childOffset + ci) * 4u);
                uint dagByte = u_CBVHByteOffset + u_DAGNodesByteOffset + min(cNodeIdx, max(u_ClusterCount, 1u) - 1u) * 96u;
                float4 sphere = asfloat(u_DeformedArena.Load4(dagByte + 0u));
                float4 coneAxisErr = asfloat(u_DeformedArena.Load4(dagByte + 48u));
                float r = max(sphere.w, 1e-4f);
                bMin = min(bMin, sphere.xyz - float3(r, r, r));
                bMax = max(bMax, sphere.xyz + float3(r, r, r));
                minSelfErr = min(minSelfErr, max(coneAxisErr.w, 1e-4f));
            }
            float3 center = 0.5f * (bMin + bMax);
            float radius = max(0.5f * length(bMax - bMin), 1e-4f);
            WriteCBVHChildSlotToDeformedArena(
                dstSlotByte, bMin, bMax, float4(center, radius),
                1e30f, minSelfErr,
                childOffset, childCount, flags | KITE_SKIN_BVH_SLOT_READY_BIT, matSlot);
        } else {
            WriteCBVHChildSlotToDeformedArena(
                dstSlotByte, w0.xyz, w1.xyz, w2,
                1e30f, w1.w,
                childOffset, childCount, flags, matSlot);
        }
    }
}

[numthreads(64, 1, 1)]
void CSRefitBVHInternal(uint3 dtid : SV_DispatchThreadID) {
    uint idx = dtid.x;
    if (idx >= u_BVHNodeCount) {
        return;
    }

    for (uint si = 0u; si < KITE_CBVH_FANOUT; ++si) {
        uint slotByte = u_CBVHByteOffset + u_BVHNodesByteOffset + idx * KITE_CBVH_NODE_STRIDE + si * KITE_CBVH_SLOT_STRIDE;
        uint4 meta = u_DeformedArena.Load4(slotByte + 48u);
        uint flags = meta.z;

        if (u_PassFlags != 0u) {
            if ((flags & KITE_SKIN_BVH_SLOT_READY_BIT) != 0u) {
                u_DeformedArena.Store(slotByte + 56u, flags & (~KITE_SKIN_BVH_SLOT_READY_BIT));
            }
            continue;
        }

        if ((flags & KITE_CBVH_SLOT_FLAG_VALID) == 0u ||
            (flags & KITE_CBVH_SLOT_FLAG_LEAF) != 0u ||
            (flags & KITE_SKIN_BVH_SLOT_READY_BIT) != 0u) {
            continue;
        }

        uint childNodeIdx = meta.x;
        if (childNodeIdx >= u_BVHNodeCount) {
            continue;
        }

        bool allReady = true;
        float3 bMin = float3(1e30f, 1e30f, 1e30f);
        float3 bMax = float3(-1e30f, -1e30f, -1e30f);
        float minSelfErr = 1e30f;
        uint validChildren = 0u;

        for (uint ci = 0u; ci < KITE_CBVH_FANOUT; ++ci) {
            uint childSlotByte = u_CBVHByteOffset + u_BVHNodesByteOffset +
                                 childNodeIdx * KITE_CBVH_NODE_STRIDE + ci * KITE_CBVH_SLOT_STRIDE;
            uint4 cMeta = u_DeformedArena.Load4(childSlotByte + 48u);
            if ((cMeta.z & KITE_CBVH_SLOT_FLAG_VALID) == 0u || cMeta.y == 0u) {
                continue;
            }
            if ((cMeta.z & KITE_SKIN_BVH_SLOT_READY_BIT) == 0u) {
                allReady = false;
                break;
            }
            float4 cw0 = asfloat(u_DeformedArena.Load4(childSlotByte + 0u));
            float4 cw1 = asfloat(u_DeformedArena.Load4(childSlotByte + 16u));
            bMin = min(bMin, cw0.xyz);
            bMax = max(bMax, cw1.xyz);
            minSelfErr = min(minSelfErr, cw1.w);
            validChildren += 1u;
        }

        if (allReady && validChildren > 0u) {
            float3 center = 0.5f * (bMin + bMax);
            float radius = max(0.5f * length(bMax - bMin), 1e-4f);
            WriteCBVHChildSlotToDeformedArena(
                slotByte, bMin, bMax, float4(center, radius),
                1e30f, minSelfErr,
                meta.x, meta.y, flags | KITE_SKIN_BVH_SLOT_READY_BIT, meta.w);
        }
    }
}
