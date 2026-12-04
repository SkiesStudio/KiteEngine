#include "GPUInstanceCommon.hlsli"

// Per-draw or per-batch visibility raster push/root constant (`b0, space0`, 16 bytes)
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
    float4   u_TimeParams;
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

StructuredBuffer<GPUInstanceData> g_Instances      : register(t0, space8);
StructuredBuffer<VisDrawRecord>   g_VisDrawRecords : register(t1, space8);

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

struct VSInput {
    float3 Position : POSITION;
    float3 Normal   : NORMAL;
    float4 Tangent  : TANGENT;
    float2 TexCoord : TEXCOORD0;
    float4 Color    : COLOR0;
};

struct VSIndirectInput {
    float3 Position        : POSITION;
    float3 Normal          : NORMAL;
    float4 Tangent         : TANGENT;
    float2 TexCoord        : TEXCOORD0;
    float4 Color           : COLOR0;
    uint   DrawRecordIndex : TEXCOORD5;
};

struct VSOutput {
    float4 PositionCS      : SV_Position;
    nointerpolation uint DrawRecordIndex : TEXCOORD0;
#ifdef KITE_VIS_CUTOUT
    float2 TexCoord        : TEXCOORD1;
#endif
};

VSOutput BuildVisOutput(float3 localPos, float2 texCoord, uint drawRecordIndex) {
    VisDrawRecord rec = g_VisDrawRecords[drawRecordIndex];
    GPUInstanceData inst = g_Instances[rec.InstanceIndex];
    float4 worldPos = KiteInstanceTransformPoint(inst, localPos);
    VSOutput o;
    o.PositionCS = mul(u_ViewProjection, worldPos);
    o.DrawRecordIndex = drawRecordIndex;
#ifdef KITE_VIS_CUTOUT
    o.TexCoord = texCoord;
#else
    (void)texCoord;
#endif
    return o;
}

VSOutput VSMain(VSInput input) {
    return BuildVisOutput(input.Position, input.TexCoord, u_VisRasterPush.DrawRecordIndex);
}

VSOutput VSIndirectMain(VSIndirectInput input) {
    return BuildVisOutput(input.Position, input.TexCoord, input.DrawRecordIndex);
}

struct PSOutput {
    uint VisID : SV_Target0;
};

PSOutput PSMain(VSOutput input, uint primitiveID : SV_PrimitiveID) {
#ifdef KITE_VIS_CUTOUT
    VisDrawRecord rec = g_VisDrawRecords[input.DrawRecordIndex];
    GPUBindlessMaterialRecord mat = g_BindlessMaterials[rec.MaterialIndex];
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
    PSOutput o;
    // DrawID == 0 is reserved for cleared background; pack 25-bit draw/cluster ID + 7-bit local triangle ID (< 128).
    o.VisID = ((input.DrawRecordIndex + 1u) << 7u) | (primitiveID & 0x7Fu);
    return o;
}
