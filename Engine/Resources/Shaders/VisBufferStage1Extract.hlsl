// =============================================================================
// VisBufferStage1Extract.hlsl - Stage 1 Pre-Opaque VisBuffer Receiver Extractor
// Standardized HLSL 2021 (DXIL & SPIR-V SM 6.0) for M24-C1.1 (`C24-05.1`).
// Extracts interpolated world-space geometric normal and `DecalReceiverMask`
// (`GPUInstanceData.ClusterAndReserved.w`) before Forward/Cutout/Skeletal Stage 1.
// =============================================================================

#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"

cbuffer Stage1ExtractConstants : register(b0, space0) {
    float4x4 u_ViewProjection;
    uint4    u_DimsAndCount; // x = Width, y = Height, z = DrawRecordCount, w = Reserved
};

Texture2D<uint>                   g_VisBuffer      : register(t0, space8);
ByteAddressBuffer                 g_GeometryArena  : register(t3, space8);
StructuredBuffer<GPUInstanceData> g_Instances      : register(t4, space8);
StructuredBuffer<VisDrawRecord>   g_VisDrawRecords : register(t5, space8);
ByteAddressBuffer                 g_DeformedArena  : register(t6, space8);
ByteAddressBuffer                 g_VGPagePool     : register(t7, space8);

#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_ReceiverGeometricNormal : register(u0, space2);
#if defined(__spirv__)
[[vk::image_format("r32ui")]]
#endif
RWTexture2D<uint>   out_ReceiverLayerMask       : register(u1, space2);

struct ArenaVertex {
    float3 Position;
    float3 Normal;
};

ArenaVertex LoadStage1ArenaVertex(int vertexIndex, bool isDeformed) {
    uint byteAddr = uint(max(vertexIndex, 0)) * 64u;
    float4 w0 = asfloat(isDeformed ? g_DeformedArena.Load4(byteAddr + 0u) : g_GeometryArena.Load4(byteAddr + 0u));
    float4 w1 = asfloat(isDeformed ? g_DeformedArena.Load4(byteAddr + 16u) : g_GeometryArena.Load4(byteAddr + 16u));
    ArenaVertex v;
    v.Position = w0.xyz;
    v.Normal   = float3(w0.w, w1.x, w1.y);
    return v;
}

float3 Stage1SafeNormal(float3 v, float3 fallbackN) {
    float lenSq = dot(v, v);
    return (lenSq > 1e-12 && all(isfinite(v))) ? (v * rsqrt(lenSq)) : fallbackN;
}

bool ComputeStage1Barycentrics(
    float4 c0,
    float4 c1,
    float4 c2,
    float2 pixelCenter,
    float2 viewportSize,
    out float3 lambda) {
    lambda = float3(1.0, 0.0, 0.0);
    float ndcX = (pixelCenter.x / viewportSize.x) * 2.0 - 1.0;
    float ndcY = 1.0 - (pixelCenter.y / viewportSize.y) * 2.0;

    float3 r0 = cross(c1.xyw, c2.xyw);
    float3 r1 = cross(c2.xyw, c0.xyw);
    float3 r2 = cross(c0.xyw, c1.xyw);

    float3 ndcPos = float3(ndcX, ndcY, 1.0);
    float e0 = dot(r0, ndcPos);
    float e1 = dot(r1, ndcPos);
    float e2 = dot(r2, ndcPos);
    float denom = e0 + e1 + e2;
    if (abs(denom) <= 1e-12) {
        return false;
    }
    lambda = float3(e0, e1, e2) / denom;
    return all(isfinite(lambda));
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    uint width = u_DimsAndCount.x;
    uint height = u_DimsAndCount.y;
    if (dtid.x >= width || dtid.y >= height) {
        return;
    }

    int2 px = int2(dtid.xy);
    uint packedVisID = g_VisBuffer.Load(int3(px, 0));
    uint visDrawPlus1 = packedVisID >> 7u;
    uint visPrimID = packedVisID & 0x7Fu;
    if (visDrawPlus1 == 0u || (visDrawPlus1 - 1u) >= u_DimsAndCount.z) {
        out_ReceiverGeometricNormal[px] = float4(0.0, 0.0, 0.0, 0.0);
        out_ReceiverLayerMask[px] = 0u;
        return;
    }

    VisDrawRecord rec = g_VisDrawRecords[visDrawPlus1 - 1u];
    GPUInstanceData inst = g_Instances[rec.InstanceIndex];
    bool isDeformed = ((rec.MaterialFlags & KITE_VIS_MATERIAL_FLAG_DEFORMED_ARENA) != 0u) ||
                      ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_DEFORMED_ARENA) != 0u);

    ArenaVertex v0;
    ArenaVertex v1;
    ArenaVertex v2;
    if ((rec.MaterialFlags & KITE_VIS_MATERIAL_FLAG_VPAG_PAGE_POOL) != 0u && !isDeformed) {
        KiteVirtualGeometryPageHeader ph = KiteLoadVirtualGeometryPageHeader(g_VGPagePool, rec.BaseIndex);
        if (ph.Magic == KITE_VPAG_MAGIC && rec.ClusterIndex < ph.ClusterCount) {
            KiteQuantizedClusterHeader qCluster = KiteLoadQuantizedClusterHeader(
                g_VGPagePool, rec.BaseIndex, ph.QuantizedHeadersByteOffset, rec.ClusterIndex);
            uint safeTri = min(visPrimID, max(qCluster.TriangleCount, 1u) - 1u);
            uint3 lIdx = KiteLoadClusterLocalTriangleIndices(g_VGPagePool, rec.BaseIndex, qCluster, safeTri);
            KiteDecodedClusterVertex qv0 = KiteDecodeQuantizedClusterVertex(g_VGPagePool, rec.BaseIndex, qCluster, lIdx.x);
            KiteDecodedClusterVertex qv1 = KiteDecodeQuantizedClusterVertex(g_VGPagePool, rec.BaseIndex, qCluster, lIdx.y);
            KiteDecodedClusterVertex qv2 = KiteDecodeQuantizedClusterVertex(g_VGPagePool, rec.BaseIndex, qCluster, lIdx.z);
            v0.Position = qv0.Position; v0.Normal = qv0.Normal;
            v1.Position = qv1.Position; v1.Normal = qv1.Normal;
            v2.Position = qv2.Position; v2.Normal = qv2.Normal;
        } else {
            v0 = LoadStage1ArenaVertex(rec.BaseVertex, isDeformed);
            v1 = v0;
            v2 = v0;
        }
    } else if ((rec.MaterialFlags & KITE_VIS_MATERIAL_FLAG_QUANTIZED_CDAG) != 0u &&
        !isDeformed &&
        rec.ClusterIndex != KITE_CDAG_INVALID_INDEX) {
        KiteQuantizedClusterPayloadHeader qPayload =
            KiteLoadQuantizedClusterPayloadHeader(g_GeometryArena, rec.BaseIndex);
        if (qPayload.Magic == KITE_CDGQ_MAGIC &&
            qPayload.Version == KITE_CDGQ_VERSION &&
            rec.ClusterIndex < qPayload.NodeCount) {
            KiteQuantizedClusterHeader qCluster = KiteLoadQuantizedClusterHeader(
                g_GeometryArena, rec.BaseIndex, qPayload.HeadersByteOffset, rec.ClusterIndex);
            uint safeTri = min(visPrimID, max(qCluster.TriangleCount, 1u) - 1u);
            uint3 lIdx = KiteLoadClusterLocalTriangleIndices(g_GeometryArena, rec.BaseIndex, qCluster, safeTri);
            KiteDecodedClusterVertex qv0 = KiteDecodeQuantizedClusterVertex(g_GeometryArena, rec.BaseIndex, qCluster, lIdx.x);
            KiteDecodedClusterVertex qv1 = KiteDecodeQuantizedClusterVertex(g_GeometryArena, rec.BaseIndex, qCluster, lIdx.y);
            KiteDecodedClusterVertex qv2 = KiteDecodeQuantizedClusterVertex(g_GeometryArena, rec.BaseIndex, qCluster, lIdx.z);
            v0.Position = qv0.Position; v0.Normal = qv0.Normal;
            v1.Position = qv1.Position; v1.Normal = qv1.Normal;
            v2.Position = qv2.Position; v2.Normal = qv2.Normal;
        } else {
            v0 = LoadStage1ArenaVertex(rec.BaseVertex, isDeformed);
            v1 = v0;
            v2 = v0;
        }
    } else {
        uint iByte0 = (rec.BaseIndex + visPrimID * 3u) * 4u;
        uint3 triIdx = isDeformed ? g_DeformedArena.Load3(iByte0) : g_GeometryArena.Load3(iByte0);
        v0 = LoadStage1ArenaVertex(rec.BaseVertex + int(triIdx.x), isDeformed);
        v1 = LoadStage1ArenaVertex(rec.BaseVertex + int(triIdx.y), isDeformed);
        v2 = LoadStage1ArenaVertex(rec.BaseVertex + int(triIdx.z), isDeformed);
    }

    float4 wPos0 = KiteInstanceTransformPoint(inst, v0.Position);
    float4 wPos1 = KiteInstanceTransformPoint(inst, v1.Position);
    float4 wPos2 = KiteInstanceTransformPoint(inst, v2.Position);

    float4 c0 = mul(u_ViewProjection, wPos0);
    float4 c1 = mul(u_ViewProjection, wPos1);
    float4 c2 = mul(u_ViewProjection, wPos2);

    float3 lambda;
    float3 localNrm;
    if (ComputeStage1Barycentrics(c0, c1, c2, float2(px) + 0.5, float2(width, height), lambda)) {
        localNrm = lambda.x * v0.Normal + lambda.y * v1.Normal + lambda.z * v2.Normal;
    } else {
        localNrm = (v0.Normal + v1.Normal + v2.Normal) / 3.0;
    }

    float3 aCol = inst.WorldCol0.xyz;
    float3 bCol = inst.WorldCol1.xyz;
    float3 cCol = inst.WorldCol2.xyz;
    float handedness = dot(aCol, cross(bCol, cCol)) < 0.0 ? -1.0 : 1.0;
    float3 nrmWS = (cross(bCol, cCol) * localNrm.x +
                    cross(cCol, aCol) * localNrm.y +
                    cross(aCol, bCol) * localNrm.z) * handedness;
    float3 faceNrm = Stage1SafeNormal(cross(wPos1.xyz - wPos0.xyz, wPos2.xyz - wPos0.xyz), float3(0.0, 1.0, 0.0));
    nrmWS = Stage1SafeNormal(nrmWS, faceNrm);

    out_ReceiverGeometricNormal[px] = float4(nrmWS, isDeformed ? 2.0 : 1.0);
    out_ReceiverLayerMask[px] = inst.ClusterAndReserved.w;
}
