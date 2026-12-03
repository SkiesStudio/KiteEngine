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
};

VSOutput BuildVisOutput(float3 localPos, uint drawRecordIndex) {
    VisDrawRecord rec = g_VisDrawRecords[drawRecordIndex];
    GPUInstanceData inst = g_Instances[rec.InstanceIndex];
    float4 worldPos = KiteInstanceTransformPoint(inst, localPos);
    VSOutput o;
    o.PositionCS = mul(u_ViewProjection, worldPos);
    o.DrawRecordIndex = drawRecordIndex;
    return o;
}

VSOutput VSMain(VSInput input) {
    return BuildVisOutput(input.Position, u_VisRasterPush.DrawRecordIndex);
}

VSOutput VSIndirectMain(VSIndirectInput input) {
    return BuildVisOutput(input.Position, input.DrawRecordIndex);
}

struct PSOutput {
    uint VisID : SV_Target0;
};

PSOutput PSMain(VSOutput input, uint primitiveID : SV_PrimitiveID) {
    PSOutput o;
    // DrawID == 0 is reserved for cleared background; pack 25-bit draw/cluster ID + 7-bit local triangle ID (< 128).
    o.VisID = ((input.DrawRecordIndex + 1u) << 7u) | (primitiveID & 0x7Fu);
    return o;
}
