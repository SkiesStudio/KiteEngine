// =============================================================================
// VisBufferStage1ExtractWPO.hlsl - Stage 1 Displaced WPO Receiver Extractor
// Standardized HLSL 2021 (DXIL & SPIR-V SM 6.0) for M28-D0.3a.
// Runs after VisBufferStage1Extract.hlsl for active WPO MaterialGraphs so
// Stage 1 geometric normals reflect live displaced world-space geometry.
// =============================================================================

#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"
#include "WindCommon.hlsli"

cbuffer Stage1ExtractConstants : register(b0, space0) {
    float4x4 u_ViewProjection;
    uint4    u_DimsAndCount; // x = Width, y = Height, z = DrawRecordCount, w = Reserved
    float4   u_TimeParams;   // x = CurrentTimeSeconds, y = PrevTimeSeconds, z = DeltaTime, w = Reserved
};

struct Stage1ExtractWPOPushConstants {
    uint TargetGraphLayoutHash;
    uint Pad0;
    uint Pad1;
    uint Pad2;
};

#if defined(__spirv__)
[[vk::push_constant]]
Stage1ExtractWPOPushConstants u_Stage1WPOPush;
#else
cbuffer Stage1ExtractWPOPushBuffer : register(b9, space0) {
    Stage1ExtractWPOPushConstants u_Stage1WPOPush;
};
#endif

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

struct GPUBindlessMaterialRecord {
    float4 BaseColor;
    float4 SecondaryColor;
    float4 PBRParams;
    float4 UVAndCoat;
    float4 ExtraMaterial;
    float4 SheenAndSSS;
    uint4  TextureIndices0;
    uint4  TextureIndices1AndMeta; // x = ParamByteOffset, y = GraphLayoutHash32, z = PackedMeta, w = MaterialGeneration
};

#ifndef KITE_BINDLESS_CUBE_CAPACITY
#define KITE_BINDLESS_CUBE_CAPACITY 64
#endif

StructuredBuffer<GPUBindlessMaterialRecord> g_BindlessMaterials      : register(t0, space9);
ByteAddressBuffer                           g_MaterialGraphParamHeap : register(t1, space9);
TextureCube                                 g_BindlessTexturesCube[KITE_BINDLESS_CUBE_CAPACITY] : register(t16, space9);
Texture2D                                   g_BindlessTextures2D[]   : register(t2048, space9);
SamplerState                                g_BindlessSamplers[]     : register(s2600, space9);

#include "MaterialCollectionBindless.hlsli"

// @KITE_GRAPH_DECLARATIONS@
// @KITE_GRAPH_WPO_FUNCTION@

struct Stage1WPOVertex {
    float3 Position;
    float3 Normal;
    float2 TexCoord;
    float4 Color;
};

Stage1WPOVertex LoadStage1WPOArenaVertex(int vertexIndex) {
    uint byteAddr = uint(max(vertexIndex, 0)) * 64u;
    float4 w0 = asfloat(g_GeometryArena.Load4(byteAddr + 0u));
    float4 w1 = asfloat(g_GeometryArena.Load4(byteAddr + 16u));
    float4 w2 = asfloat(g_GeometryArena.Load4(byteAddr + 32u));
    float4 w3 = asfloat(g_GeometryArena.Load4(byteAddr + 48u));
    Stage1WPOVertex v;
    v.Position = w0.xyz;
    v.Normal   = float3(w0.w, w1.x, w1.y);
    v.TexCoord = w2.zw;
    v.Color    = w3;
    return v;
}

float3 Stage1WPOSafeNormal(float3 v, float3 fallbackN) {
    float lenSq = dot(v, v);
    return (lenSq > 1e-12 && all(isfinite(v))) ? (v * rsqrt(lenSq)) : fallbackN;
}

float3 Stage1WPOTransformNormal(GPUInstanceData inst, float3 localN) {
    float3 aCol = inst.WorldCol0.xyz;
    float3 bCol = inst.WorldCol1.xyz;
    float3 cCol = inst.WorldCol2.xyz;
    float handedness = dot(aCol, cross(bCol, cCol)) < 0.0 ? -1.0 : 1.0;
    float3 nrmWS = (cross(bCol, cCol) * localN.x +
                    cross(cCol, aCol) * localN.y +
                    cross(aCol, bCol) * localN.z) * handedness;
    return Stage1WPOSafeNormal(nrmWS, float3(0.0, 1.0, 0.0));
}

bool ComputeStage1WPOBarycentrics(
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
        return;
    }

    VisDrawRecord rec = g_VisDrawRecords[visDrawPlus1 - 1u];
    // Preserve pixels owned by built-in materials (already extracted by VisBufferStage1Extract)
    if ((rec.MaterialFlags & 2u) == 0u) {
        return;
    }

    GPUBindlessMaterialRecord mat = g_BindlessMaterials[rec.MaterialIndex];
    // Preserve pixels owned by other MaterialGraph layouts
    if (mat.TextureIndices1AndMeta.y != u_Stage1WPOPush.TargetGraphLayoutHash) {
        return;
    }

    GPUInstanceData inst = g_Instances[rec.InstanceIndex];

    Stage1WPOVertex v0;
    Stage1WPOVertex v1;
    Stage1WPOVertex v2;
    if ((rec.MaterialFlags & KITE_VIS_MATERIAL_FLAG_VPAG_PAGE_POOL) != 0u) {
        KiteVirtualGeometryPageHeader ph = KiteLoadVirtualGeometryPageHeader(g_VGPagePool, rec.BaseIndex);
        if (ph.Magic == KITE_VPAG_MAGIC && rec.ClusterIndex < ph.ClusterCount) {
            KiteQuantizedClusterHeader qCluster = KiteLoadQuantizedClusterHeader(
                g_VGPagePool, rec.BaseIndex, ph.QuantizedHeadersByteOffset, rec.ClusterIndex);
            uint safeTri = min(visPrimID, max(qCluster.TriangleCount, 1u) - 1u);
            uint3 lIdx = KiteLoadClusterLocalTriangleIndices(g_VGPagePool, rec.BaseIndex, qCluster, safeTri);
            KiteDecodedClusterVertex qv0 = KiteDecodeQuantizedClusterVertex(g_VGPagePool, rec.BaseIndex, qCluster, lIdx.x);
            KiteDecodedClusterVertex qv1 = KiteDecodeQuantizedClusterVertex(g_VGPagePool, rec.BaseIndex, qCluster, lIdx.y);
            KiteDecodedClusterVertex qv2 = KiteDecodeQuantizedClusterVertex(g_VGPagePool, rec.BaseIndex, qCluster, lIdx.z);
            v0.Position = qv0.Position; v0.Normal = qv0.Normal; v0.TexCoord = qv0.UV0; v0.Color = float4(1.0, 1.0, 1.0, 1.0);
            v1.Position = qv1.Position; v1.Normal = qv1.Normal; v1.TexCoord = qv1.UV0; v1.Color = float4(1.0, 1.0, 1.0, 1.0);
            v2.Position = qv2.Position; v2.Normal = qv2.Normal; v2.TexCoord = qv2.UV0; v2.Color = float4(1.0, 1.0, 1.0, 1.0);
        } else {
            v0 = LoadStage1WPOArenaVertex(rec.BaseVertex);
            v1 = v0;
            v2 = v0;
        }
    } else if ((rec.MaterialFlags & KITE_VIS_MATERIAL_FLAG_QUANTIZED_CDAG) != 0u &&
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
            v0.Position = qv0.Position; v0.Normal = qv0.Normal; v0.TexCoord = qv0.UV0; v0.Color = float4(1.0, 1.0, 1.0, 1.0);
            v1.Position = qv1.Position; v1.Normal = qv1.Normal; v1.TexCoord = qv1.UV0; v1.Color = float4(1.0, 1.0, 1.0, 1.0);
            v2.Position = qv2.Position; v2.Normal = qv2.Normal; v2.TexCoord = qv2.UV0; v2.Color = float4(1.0, 1.0, 1.0, 1.0);
        } else {
            v0 = LoadStage1WPOArenaVertex(rec.BaseVertex);
            v1 = v0;
            v2 = v0;
        }
    } else {
        uint iByte0 = (rec.BaseIndex + visPrimID * 3u) * 4u;
        uint3 triIdx = g_GeometryArena.Load3(iByte0);
        v0 = LoadStage1WPOArenaVertex(rec.BaseVertex + int(triIdx.x));
        v1 = LoadStage1WPOArenaVertex(rec.BaseVertex + int(triIdx.y));
        v2 = LoadStage1WPOArenaVertex(rec.BaseVertex + int(triIdx.z));
    }

    float4 wPos0 = KiteInstanceTransformPoint(inst, v0.Position);
    float4 wPos1 = KiteInstanceTransformPoint(inst, v1.Position);
    float4 wPos2 = KiteInstanceTransformPoint(inst, v2.Position);

    uint randH = inst.IdentityAndGeneration.x * 0x9E3779B1u ^ inst.IdentityAndGeneration.y * 0x85EBCA77u + 0xC2B2AE3Du;
    randH ^= randH >> 16u;
    randH *= 0x7FEB352Du;
    randH ^= randH >> 15u;
    float instRand = float(randH & 0x00FFFFFFu) / 16777216.0;
    float4 instBounds = float4((inst.LocalBoundsMaxAndPad.xyz - inst.LocalBoundsMinAndScale.xyz) * 0.5, max(inst.WorldBoundsSphere.w, 0.001));

    KiteWPOInput wpoIn0;
    wpoIn0.LocalPos = v0.Position;
    wpoIn0.WorldPos = wPos0.xyz;
    wpoIn0.WorldNormal = Stage1WPOTransformNormal(inst, v0.Normal);
    wpoIn0.TexCoord = v0.TexCoord;
    wpoIn0.VertexColor = v0.Color;
    wpoIn0.UV1 = v0.TexCoord;
    wpoIn0.ObjectPos = inst.WorldCol3.xyz;
    wpoIn0.ObjectBounds = instBounds;
    wpoIn0.InstanceRandom = instRand;
    wpoIn0.CameraPos = float3(0.0, 0.0, 0.0);

    KiteWPOInput wpoIn1;
    wpoIn1.LocalPos = v1.Position;
    wpoIn1.WorldPos = wPos1.xyz;
    wpoIn1.WorldNormal = Stage1WPOTransformNormal(inst, v1.Normal);
    wpoIn1.TexCoord = v1.TexCoord;
    wpoIn1.VertexColor = v1.Color;
    wpoIn1.UV1 = v1.TexCoord;
    wpoIn1.ObjectPos = inst.WorldCol3.xyz;
    wpoIn1.ObjectBounds = instBounds;
    wpoIn1.InstanceRandom = instRand;
    wpoIn1.CameraPos = float3(0.0, 0.0, 0.0);

    KiteWPOInput wpoIn2;
    wpoIn2.LocalPos = v2.Position;
    wpoIn2.WorldPos = wPos2.xyz;
    wpoIn2.WorldNormal = Stage1WPOTransformNormal(inst, v2.Normal);
    wpoIn2.TexCoord = v2.TexCoord;
    wpoIn2.VertexColor = v2.Color;
    wpoIn2.UV1 = v2.TexCoord;
    wpoIn2.ObjectPos = inst.WorldCol3.xyz;
    wpoIn2.ObjectBounds = instBounds;
    wpoIn2.InstanceRandom = instRand;
    wpoIn2.CameraPos = float3(0.0, 0.0, 0.0);

    wPos0.xyz += KiteEvaluateWPO(wpoIn0, u_TimeParams.x, mat.TextureIndices1AndMeta.x);
    wPos1.xyz += KiteEvaluateWPO(wpoIn1, u_TimeParams.x, mat.TextureIndices1AndMeta.x);
    wPos2.xyz += KiteEvaluateWPO(wpoIn2, u_TimeParams.x, mat.TextureIndices1AndMeta.x);

    float4 c0 = mul(u_ViewProjection, wPos0);
    float4 c1 = mul(u_ViewProjection, wPos1);
    float4 c2 = mul(u_ViewProjection, wPos2);

    float3 lambda;
    float3 localNrm;
    if (ComputeStage1WPOBarycentrics(c0, c1, c2, float2(px) + 0.5, float2(width, height), lambda)) {
        localNrm = lambda.x * v0.Normal + lambda.y * v1.Normal + lambda.z * v2.Normal;
    } else {
        localNrm = (v0.Normal + v1.Normal + v2.Normal) / 3.0;
    }

    float3 nrmWS = Stage1WPOTransformNormal(inst, localNrm);
    float3 rawFaceCross = cross(wPos1.xyz - wPos0.xyz, wPos2.xyz - wPos0.xyz);
    if (dot(rawFaceCross, nrmWS) < 0.0) {
        rawFaceCross = -rawFaceCross;
    }
    float3 displacedFaceNrm = Stage1WPOSafeNormal(rawFaceCross, nrmWS);

    out_ReceiverGeometricNormal[px] = float4(displacedFaceNrm, 1.0);
    out_ReceiverLayerMask[px] = inst.ClusterAndReserved.w;
}
