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

struct GPUBindlessMaterialRecord {
    float4 BaseColor;
    float4 SecondaryColor;
    float4 PBRParams;
    float4 UVAndCoat;
    float4 ExtraMaterial;
    float4 SheenAndSSS;
    uint4  TextureIndices0;
    uint4  TextureIndices1AndMeta; // x = ParamByteOffset
};

StructuredBuffer<GPUBindlessMaterialRecord> g_BindlessMaterials      : register(t0, space9);
ByteAddressBuffer                           g_MaterialGraphParamHeap : register(t1, space9);
Texture2D                                   g_BindlessTextures2D[]   : register(t2048, space9);
SamplerState                                g_BindlessSamplers[]     : register(s2600, space9);

#include "MaterialCollectionBindless.hlsli"
#include "WindCommon.hlsli"

// @KITE_GRAPH_DECLARATIONS@
// @KITE_GRAPH_WPO_FUNCTION@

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

float KiteHashInstanceRandomWPO(uint2 identityXY) {
    uint h = identityXY.x * 0x9E3779B1u ^ identityXY.y * 0x85EBCA77u + 0xC2B2AE3Du;
    h ^= h >> 16u;
    h *= 0x7FEB352Du;
    h ^= h >> 15u;
    return float(h & 0x00FFFFFFu) / 16777216.0;
}

VSOutput BuildVisWPOOutput(float3 localPos, float3 localNormal, float2 texCoord, float4 vertexColor, uint drawRecordIndex) {
    VisDrawRecord rec = g_VisDrawRecords[drawRecordIndex];
    GPUInstanceData inst = g_Instances[rec.InstanceIndex];
    GPUBindlessMaterialRecord mat = g_BindlessMaterials[rec.MaterialIndex];

    float4 worldPos = KiteInstanceTransformPoint(inst, localPos);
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
    wpoIn.WorldPos = worldPos.xyz;
    wpoIn.WorldNormal = nrmWS;
    wpoIn.TexCoord = texCoord;
    wpoIn.VertexColor = vertexColor;
    wpoIn.UV1 = texCoord;
    wpoIn.ObjectPos = inst.WorldCol3.xyz;
    wpoIn.ObjectBounds = float4((inst.LocalBoundsMaxAndPad.xyz - inst.LocalBoundsMinAndScale.xyz) * 0.5, max(inst.WorldBoundsSphere.w, 0.001));
    wpoIn.InstanceRandom = KiteHashInstanceRandomWPO(inst.IdentityAndGeneration.xy);
    wpoIn.CameraPos = u_CameraPos.xyz;
    worldPos.xyz += KiteEvaluateWPO(wpoIn, u_TimeParams.x, mat.TextureIndices1AndMeta.x);

    VSOutput o;
    o.PositionCS = mul(u_ViewProjection, worldPos);
    o.DrawRecordIndex = drawRecordIndex;
#ifdef KITE_VIS_CUTOUT
    o.TexCoord = texCoord;
#endif
    return o;
}

VSOutput VSMain(VSInput input) {
    return BuildVisWPOOutput(input.Position, input.Normal, input.TexCoord, input.Color, u_VisRasterPush.DrawRecordIndex);
}

VSOutput VSIndirectMain(VSIndirectInput input) {
    return BuildVisWPOOutput(input.Position, input.Normal, input.TexCoord, input.Color, input.DrawRecordIndex);
}
