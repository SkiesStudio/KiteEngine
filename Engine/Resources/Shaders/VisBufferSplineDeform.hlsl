// =============================================================================
// VisBufferSplineDeform.hlsl — M44-C2.1 GPU Spline-Deformed Cluster Compute
// Dual-compiled HLSL 2021 (DXIL 6.0 & SPIR-V 1.3).
// Deforms static 64B arena vertices along spline frames into TransientDeformedArena,
// refits 64-tri Cluster DAG nodes, and builds/refits a 4-way Cluster BVH.
// =============================================================================

#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"

#define KITE_SPLINE_BVH_SLOT_READY_BIT 0x80000000u
#define KITE_SPLINE_CLUSTER_MAX_TRIS   64u
#define KITE_SPLINE_LEAF_MAX_CLUSTERS  16u

struct SplineSampleGPU {
    float4 PositionAndArcLength;
    float4 TangentAndRoll;
    float4 UpAndWidthScale;
    float4 RightAndHeightScale;
};

struct SplineBVHSkeletonSlot {
    uint4 Meta; // x=ChildOffset, y=ChildCount, z=Flags, w=MatSlot
};

cbuffer SplineDeformDispatchCB : register(b0, space0) {
    uint u_VertexCount;
    uint u_IndexCount;
    uint u_ClusterCount;
    uint u_SampleCount;

    uint u_SrcBaseVertex;
    uint u_SrcBaseIndex;
    uint u_DstVertByteOffset;
    uint u_DstPrevPosByteOffset;

    uint u_DstCBVHByteOffset;
    uint u_DAGNodesByteOffset;
    uint u_BVHNodesByteOffset;
    uint u_ClusterIndicesByteOffset;

    uint u_IndicesByteOffset;
    uint u_ParentErrorsByteOffset;
    uint u_TotalCBVHBytes;
    uint u_BVHNodeCount;

    uint u_RootBVHNodeIndex;
    uint u_MaxBVHDepth;
    uint u_PassFlags;          // bit 0 = ScaleToWidth, bit 1 = StripReadyBit (in Internal pass)
    uint u_SampleBaseOffset;   // Element offset into g_SplineSamples

    uint u_FwdComp;            // 0 = X, 2 = Z
    uint u_LatComp;            // 2 = Z, 0 = X
    uint u_FwdSignBits;        // asfloat(...) == +1.0 or -1.0
    uint u_LatSignBits;        // asfloat(...) == +1.0 or -1.0

    float4 u_AxisAndRange;     // x=SourceAxisMin, y=SourceAxisMax, z=SegmentStartArc, w=SegmentEndArc
    float4 u_OffsetsAndSpan;   // x=LateralOffset, y=VerticalOffset, z=LatSpan, w=TotalSplineLen
};

ByteAddressBuffer                 g_GeometryArena : register(t0, space2);
StructuredBuffer<SplineSampleGPU> g_SplineSamples : register(t1, space2);
RWByteAddressBuffer               u_DeformedArena : register(u2, space2);

SplineSampleGPU SampleSplineByDistance(float distance) {
    if (u_SampleCount <= 1u) {
        return g_SplineSamples[u_SampleBaseOffset];
    }
    float totalLen = max(u_OffsetsAndSpan.w, 1e-4f);
    float norm = saturate(distance / totalLen) * float(u_SampleCount - 1u);
    uint i0 = min(uint(floor(norm)), u_SampleCount - 1u);
    uint i1 = min(i0 + 1u, u_SampleCount - 1u);
    float alpha = norm - float(i0);

    SplineSampleGPU s0 = g_SplineSamples[u_SampleBaseOffset + i0];
    SplineSampleGPU s1 = g_SplineSamples[u_SampleBaseOffset + i1];
    SplineSampleGPU outS;
    outS.PositionAndArcLength = lerp(s0.PositionAndArcLength, s1.PositionAndArcLength, alpha);
    outS.TangentAndRoll = lerp(s0.TangentAndRoll, s1.TangentAndRoll, alpha);
    outS.UpAndWidthScale = lerp(s0.UpAndWidthScale, s1.UpAndWidthScale, alpha);
    outS.RightAndHeightScale = lerp(s0.RightAndHeightScale, s1.RightAndHeightScale, alpha);

    float tLen = length(outS.TangentAndRoll.xyz);
    outS.TangentAndRoll.xyz = (tLen > 1e-6f) ? (outS.TangentAndRoll.xyz / tLen) : float3(0.0f, 0.0f, 1.0f);
    float uLen = length(outS.UpAndWidthScale.xyz);
    outS.UpAndWidthScale.xyz = (uLen > 1e-6f) ? (outS.UpAndWidthScale.xyz / uLen) : float3(0.0f, 1.0f, 0.0f);
    float rLen = length(outS.RightAndHeightScale.xyz);
    outS.RightAndHeightScale.xyz = (rLen > 1e-6f) ? (outS.RightAndHeightScale.xyz / rLen) : float3(1.0f, 0.0f, 0.0f);
    return outS;
}

[numthreads(64, 1, 1)]
void CSSplineDeformVertices(uint3 dtid : SV_DispatchThreadID) {
    uint vIdx = dtid.x;
    if (vIdx >= u_VertexCount) {
        return;
    }

    uint srcByte = (u_SrcBaseVertex + vIdx) * 64u;
    uint4 w0 = g_GeometryArena.Load4(srcByte + 0u);
    uint4 w1 = g_GeometryArena.Load4(srcByte + 16u);
    uint4 w2 = g_GeometryArena.Load4(srcByte + 32u);
    uint4 w3 = g_GeometryArena.Load4(srcByte + 48u);

    float3 pos = asfloat(w0.xyz);
    float3 nrm = float3(asfloat(w0.w), asfloat(w1.x), asfloat(w1.y));
    float4 tan = float4(asfloat(w1.z), asfloat(w1.w), asfloat(w2.x), asfloat(w2.y));

    float fwdSign = asfloat(u_FwdSignBits);
    float latSign = asfloat(u_LatSignBits);

    float posFwd = (u_FwdComp == 0u) ? pos.x : pos.z;
    float rawFwd = (fwdSign > 0.0f) ? (posFwd - u_AxisAndRange.x) : (u_AxisAndRange.y - posFwd);
    float srcSpan = max(u_AxisAndRange.y - u_AxisAndRange.x, 0.05f);
    float t01 = saturate(rawFwd / srcSpan);
    float sampleDist = lerp(u_AxisAndRange.z, u_AxisAndRange.w, t01);

    SplineSampleGPU frame = SampleSplineByDistance(sampleDist);
    bool scaleWidth = (u_PassFlags & 1u) != 0u;
    float latScale = scaleWidth ? (frame.UpAndWidthScale.w / max(u_OffsetsAndSpan.z, 0.05f)) : 1.0f;
    float posLatVal = (u_LatComp == 0u) ? pos.x : pos.z;
    float localLat = posLatVal * latSign * latScale + u_OffsetsAndSpan.x;
    float localVert = pos.y * max(0.01f, frame.RightAndHeightScale.w) + u_OffsetsAndSpan.y;

    float3 outPos = frame.PositionAndArcLength.xyz +
                    frame.RightAndHeightScale.xyz * localLat +
                    frame.UpAndWidthScale.xyz * localVert;

    float nFwd = ((u_FwdComp == 0u) ? nrm.x : nrm.z) * fwdSign;
    float nLat = ((u_LatComp == 0u) ? nrm.x : nrm.z) * latSign;
    float3 outNormal = frame.RightAndHeightScale.xyz * nLat +
                       frame.UpAndWidthScale.xyz * nrm.y +
                       frame.TangentAndRoll.xyz * nFwd;
    float nLen = length(outNormal);
    outNormal = (nLen > 1e-6f) ? (outNormal / nLen) : float3(0.0f, 1.0f, 0.0f);

    float tFwd = ((u_FwdComp == 0u) ? tan.x : tan.z) * fwdSign;
    float tLat = ((u_LatComp == 0u) ? tan.x : tan.z) * latSign;
    float3 outTanXYZ = frame.RightAndHeightScale.xyz * tLat +
                       frame.UpAndWidthScale.xyz * tan.y +
                       frame.TangentAndRoll.xyz * tFwd;
    float tanLen = length(outTanXYZ);
    outTanXYZ = (tanLen > 1e-6f) ? (outTanXYZ / tanLen) : float3(1.0f, 0.0f, 0.0f);

    uint dstByte = u_DstVertByteOffset + vIdx * 64u;
    u_DeformedArena.Store4(dstByte + 0u,
        uint4(asuint(outPos.x), asuint(outPos.y), asuint(outPos.z), asuint(outNormal.x)));
    u_DeformedArena.Store4(dstByte + 16u,
        uint4(asuint(outNormal.y), asuint(outNormal.z), asuint(outTanXYZ.x), asuint(outTanXYZ.y)));
    u_DeformedArena.Store4(dstByte + 32u,
        uint4(asuint(outTanXYZ.z), asuint(tan.w), w2.z, w2.w));
    u_DeformedArena.Store4(dstByte + 48u, w3);

    uint dstPrevByte = u_DstPrevPosByteOffset + vIdx * 16u;
    u_DeformedArena.Store4(dstPrevByte,
        uint4(asuint(outPos.x), asuint(outPos.y), asuint(outPos.z), asuint(0.0f)));
}

groupshared float3 gs_SplineMin[64];
groupshared float3 gs_SplineMax[64];

[numthreads(64, 1, 1)]
void CSRefitSplineClusters(uint3 gid : SV_GroupID, uint gtid : SV_GroupThreadID) {
    uint clusterIdx = gid.x;
    if (clusterIdx >= u_ClusterCount) {
        return;
    }

    uint totalTris = u_IndexCount / 3u;
    uint firstTri = clusterIdx * KITE_SPLINE_CLUSTER_MAX_TRIS;
    uint triCount = (firstTri < totalTris) ? min(KITE_SPLINE_CLUSTER_MAX_TRIS, totalTris - firstTri) : 0u;

    float3 laneMin = float3(1e30f, 1e30f, 1e30f);
    float3 laneMax = float3(-1e30f, -1e30f, -1e30f);

    uint expandedIdxBaseByte = u_DstCBVHByteOffset + u_IndicesByteOffset;
    if (gtid < triCount) {
        uint gTri = firstTri + gtid;
        uint3 tri = g_GeometryArena.Load3((u_SrcBaseIndex + gTri * 3u) * 4u);
        uint3 clampedTri = uint3(
            min(tri.x, max(u_VertexCount, 1u) - 1u),
            min(tri.y, max(u_VertexCount, 1u) - 1u),
            min(tri.z, max(u_VertexCount, 1u) - 1u));
        u_DeformedArena.Store3(expandedIdxBaseByte + gTri * 12u, clampedTri);

        float3 p0 = asfloat(u_DeformedArena.Load3(u_DstVertByteOffset + clampedTri.x * 64u));
        float3 p1 = asfloat(u_DeformedArena.Load3(u_DstVertByteOffset + clampedTri.y * 64u));
        float3 p2 = asfloat(u_DeformedArena.Load3(u_DstVertByteOffset + clampedTri.z * 64u));
        laneMin = min(p0, min(p1, p2));
        laneMax = max(p0, max(p1, p2));
    }

    gs_SplineMin[gtid] = laneMin;
    gs_SplineMax[gtid] = laneMax;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 32u; stride > 0u; stride >>= 1u) {
        if (gtid < stride) {
            gs_SplineMin[gtid] = min(gs_SplineMin[gtid], gs_SplineMin[gtid + stride]);
            gs_SplineMax[gtid] = max(gs_SplineMax[gtid], gs_SplineMax[gtid + stride]);
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (gtid == 0u) {
        float3 bMin = gs_SplineMin[0];
        float3 bMax = gs_SplineMax[0];
        if (triCount == 0u || !all(isfinite(bMin)) || !all(isfinite(bMax)) ||
            bMin.x > bMax.x || bMin.y > bMax.y || bMin.z > bMax.z) {
            bMin = float3(-0.05f, -0.05f, -0.05f);
            bMax = float3(0.05f, 0.05f, 0.05f);
        }
        float3 pad = float3(1e-3f, 1e-3f, 1e-3f);
        bMin -= pad;
        bMax += pad;
        float3 center = 0.5f * (bMin + bMax);
        float radius = max(0.5f * length(bMax - bMin), 1e-4f);

        uint dagNodeByte = u_DstCBVHByteOffset + u_DAGNodesByteOffset + clusterIdx * 96u;
        u_DeformedArena.Store4(dagNodeByte + 0u, uint4(asuint(center.x), asuint(center.y), asuint(center.z), asuint(radius)));
        u_DeformedArena.Store4(dagNodeByte + 16u, uint4(asuint(center.x), asuint(center.y), asuint(center.z), asuint(radius)));
        u_DeformedArena.Store4(dagNodeByte + 32u, uint4(asuint(center.x), asuint(center.y), asuint(center.z), asuint(1.0f)));
        u_DeformedArena.Store4(dagNodeByte + 48u, uint4(0u, asuint(1.0f), 0u, asuint(1e-3f)));
        u_DeformedArena.Store4(dagNodeByte + 64u, uint4(firstTri * 3u, triCount * 3u, 0u, 0u));
        u_DeformedArena.Store4(dagNodeByte + 80u, uint4(clusterIdx, 0xFFFFFFFFu, 0xFFFFFFFFu, KITE_SELECTED_CLUSTER_DEFORMED_ARENA));

        u_DeformedArena.Store(u_DstCBVHByteOffset + u_ParentErrorsByteOffset + clusterIdx * 4u, asuint(1e30f));
    }
}

void WriteSplineBVHSlot(uint slotByteAddr, float3 bMin, float3 bMax, float4 lodSphere,
                        float maxParentErr, float minSelfErr,
                        uint childOffset, uint childCount, uint flags, uint matSlot) {
    u_DeformedArena.Store4(slotByteAddr + 0u,  uint4(asuint(bMin.x), asuint(bMin.y), asuint(bMin.z), asuint(maxParentErr)));
    u_DeformedArena.Store4(slotByteAddr + 16u, uint4(asuint(bMax.x), asuint(bMax.y), asuint(bMax.z), asuint(minSelfErr)));
    u_DeformedArena.Store4(slotByteAddr + 32u, uint4(asuint(lodSphere.x), asuint(lodSphere.y), asuint(lodSphere.z), asuint(lodSphere.w)));
    u_DeformedArena.Store4(slotByteAddr + 48u, uint4(childOffset, childCount, flags, matSlot));
}

[numthreads(64, 1, 1)]
void CSRefitSplineBVHInitAndLeaves(uint3 dtid : SV_DispatchThreadID) {
    uint idx = dtid.x;
    if (idx == 0u) {
        u_DeformedArena.Store4(u_DstCBVHByteOffset + 0u,
            uint4(KITE_CBVH_MAGIC, KITE_CBVH_VERSION, u_BVHNodeCount, u_ClusterCount));
        u_DeformedArena.Store4(u_DstCBVHByteOffset + 16u,
            uint4(u_RootBVHNodeIndex, u_MaxBVHDepth, u_ClusterCount, u_ParentErrorsByteOffset));
        u_DeformedArena.Store4(u_DstCBVHByteOffset + 32u,
            uint4(u_BVHNodesByteOffset, u_ClusterIndicesByteOffset, u_DAGNodesByteOffset, u_TotalCBVHBytes));
        u_DeformedArena.Store4(u_DstCBVHByteOffset + 48u,
            uint4(1u, u_IndicesByteOffset, u_ClusterCount, u_IndexCount));
    }

    if (idx < u_ClusterCount) {
        u_DeformedArena.Store(u_DstCBVHByteOffset + u_ClusterIndicesByteOffset + idx * 4u, idx);
    }

    if (idx >= u_BVHNodeCount) {
        return;
    }

    uint pow4d = 1u;
    for (uint d = 0u; d < u_MaxBVHDepth; ++d) {
        pow4d *= 4u;
    }
    uint leafNodeBase = (pow4d - 1u) / 3u;
    uint leafSlotTotal = pow4d * 4u;
    uint clustersPerLeaf = max(1u, (u_ClusterCount + leafSlotTotal - 1u) / leafSlotTotal);

    if (idx < leafNodeBase) {
        // Compute cluster span per node dynamically from its level depth in the 4-ary heap
        uint levelNodesBefore = 0u;
        uint levelSize = 1u;
        uint depthIdx = 0u;
        while (idx >= levelNodesBefore + levelSize && depthIdx < u_MaxBVHDepth) {
            levelNodesBefore += levelSize;
            levelSize *= 4u;
            ++depthIdx;
        }
        uint remLevels = (u_MaxBVHDepth > depthIdx) ? (u_MaxBVHDepth - depthIdx - 1u) : 0u;
        uint subTreeLeaves = 4u;
        for (uint r = 0u; r < remLevels; ++r) {
            subTreeLeaves *= 4u;
        }
        uint subTreeClusters = subTreeLeaves * clustersPerLeaf;
        uint nodeLevelIdx = idx - levelNodesBefore;
        for (uint si = 0u; si < KITE_CBVH_FANOUT; ++si) {
            uint dstSlotByte = u_DstCBVHByteOffset + u_BVHNodesByteOffset + idx * KITE_CBVH_NODE_STRIDE + si * KITE_CBVH_SLOT_STRIDE;
            uint childNodeIdx = idx * 4u + 1u + si;
            uint childLevelIdx = nodeLevelIdx * 4u + si;
            uint firstCluster = childLevelIdx * subTreeClusters;
            uint flags = (childNodeIdx < u_BVHNodeCount && firstCluster < u_ClusterCount) ? KITE_CBVH_SLOT_FLAG_VALID : 0u;
            WriteSplineBVHSlot(
                dstSlotByte, float3(0.0f, 0.0f, 0.0f), float3(0.0f, 0.0f, 0.0f), float4(0.0f, 0.0f, 0.0f, 0.0f),
                1e30f, 1e30f,
                childNodeIdx, (flags != 0u) ? 1u : 0u, flags, 0u);
        }
        return;
    }

    for (uint si = 0u; si < KITE_CBVH_FANOUT; ++si) {
        uint dstSlotByte = u_DstCBVHByteOffset + u_BVHNodesByteOffset + idx * KITE_CBVH_NODE_STRIDE + si * KITE_CBVH_SLOT_STRIDE;
        uint leafSlotIdx = (idx - leafNodeBase) * 4u + si;
        uint childOffset = leafSlotIdx * clustersPerLeaf;
        uint childCount = (childOffset < u_ClusterCount) ? min(clustersPerLeaf, u_ClusterCount - childOffset) : 0u;
        uint flags = (childCount > 0u) ? (KITE_CBVH_SLOT_FLAG_VALID | KITE_CBVH_SLOT_FLAG_LEAF) : 0u;

        if (childCount > 0u) {
            float3 bMin = float3(1e30f, 1e30f, 1e30f);
            float3 bMax = float3(-1e30f, -1e30f, -1e30f);
            float minSelfErr = 1e30f;

            for (uint ci = 0u; ci < childCount; ++ci) {
                uint cNodeIdx = min(childOffset + ci, max(u_ClusterCount, 1u) - 1u);
                uint dagByte = u_DstCBVHByteOffset + u_DAGNodesByteOffset + cNodeIdx * 96u;
                float4 sphere = asfloat(u_DeformedArena.Load4(dagByte + 0u));
                float4 coneAxisErr = asfloat(u_DeformedArena.Load4(dagByte + 48u));
                float r = max(sphere.w, 1e-4f);
                bMin = min(bMin, sphere.xyz - float3(r, r, r));
                bMax = max(bMax, sphere.xyz + float3(r, r, r));
                minSelfErr = min(minSelfErr, max(coneAxisErr.w, 1e-4f));
            }
            float3 center = 0.5f * (bMin + bMax);
            float radius = max(0.5f * length(bMax - bMin), 1e-4f);
            WriteSplineBVHSlot(
                dstSlotByte, bMin, bMax, float4(center, radius),
                1e30f, minSelfErr,
                childOffset, childCount, flags | KITE_SPLINE_BVH_SLOT_READY_BIT, 0u);
        } else {
            WriteSplineBVHSlot(
                dstSlotByte, float3(0.0f, 0.0f, 0.0f), float3(0.0f, 0.0f, 0.0f), float4(0.0f, 0.0f, 0.0f, 0.0f),
                1e30f, 1e30f,
                0u, 0u, 0u, 0u);
        }
    }
}

[numthreads(64, 1, 1)]
void CSRefitSplineBVHInternal(uint3 dtid : SV_DispatchThreadID) {
    uint idx = dtid.x;
    if (idx >= u_BVHNodeCount) {
        return;
    }

    for (uint si = 0u; si < KITE_CBVH_FANOUT; ++si) {
        uint slotByte = u_DstCBVHByteOffset + u_BVHNodesByteOffset + idx * KITE_CBVH_NODE_STRIDE + si * KITE_CBVH_SLOT_STRIDE;
        uint4 meta = u_DeformedArena.Load4(slotByte + 48u);
        uint flags = meta.z;

        if ((u_PassFlags & 2u) != 0u) {
            if ((flags & KITE_SPLINE_BVH_SLOT_READY_BIT) != 0u) {
                u_DeformedArena.Store(slotByte + 56u, flags & (~KITE_SPLINE_BVH_SLOT_READY_BIT));
            }
            continue;
        }

        if ((flags & KITE_CBVH_SLOT_FLAG_VALID) == 0u ||
            (flags & KITE_CBVH_SLOT_FLAG_LEAF) != 0u ||
            (flags & KITE_SPLINE_BVH_SLOT_READY_BIT) != 0u) {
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
            uint childSlotByte = u_DstCBVHByteOffset + u_BVHNodesByteOffset + childNodeIdx * KITE_CBVH_NODE_STRIDE + ci * KITE_CBVH_SLOT_STRIDE;
            uint4 cMeta = u_DeformedArena.Load4(childSlotByte + 48u);
            if ((cMeta.z & KITE_CBVH_SLOT_FLAG_VALID) == 0u) {
                continue;
            }
            if ((cMeta.z & KITE_SPLINE_BVH_SLOT_READY_BIT) == 0u) {
                allReady = false;
                break;
            }
            float4 cw0 = asfloat(u_DeformedArena.Load4(childSlotByte + 0u));
            float4 cw1 = asfloat(u_DeformedArena.Load4(childSlotByte + 16u));
            bMin = min(bMin, cw0.xyz);
            bMax = max(bMax, cw1.xyz);
            minSelfErr = min(minSelfErr, cw1.w);
            ++validChildren;
        }

        if (allReady && validChildren > 0u) {
            float3 center = 0.5f * (bMin + bMax);
            float radius = max(0.5f * length(bMax - bMin), 1e-4f);
            WriteSplineBVHSlot(
                slotByte, bMin, bMax, float4(center, radius),
                1e30f, minSelfErr,
                childNodeIdx, meta.y, flags | KITE_SPLINE_BVH_SLOT_READY_BIT, meta.w);
        }
    }
}
