#include "GPUInstanceCommon.hlsli"

cbuffer CameraConstants : register(b1, space0) {
    float4x4 u_ViewProjection;
    float4   u_CameraPos;
};

StructuredBuffer<GPUInstanceData> g_Instances : register(t0, space8);

struct VSInput {
    float3 Position      : POSITION;
    float3 Normal        : NORMAL;
    float4 Tangent       : TANGENT;
    float2 TexCoord      : TEXCOORD0;
    float4 Color         : COLOR;
    uint   InstanceIndex : TEXCOORD5;
};

struct VSOutput {
    float4 Position : SV_Position;
    float3 WorldNrm : NORMAL;
    float4 Color    : COLOR0;
};

VSOutput VSMain(VSInput input) {
    GPUInstanceData inst = g_Instances[input.InstanceIndex];
    float4 worldPos = AxleInstanceTransformPoint(inst, input.Position);

    float3 nrmWorld = normalize(
        inst.WorldCol0.xyz * input.Normal.x +
        inst.WorldCol1.xyz * input.Normal.y +
        inst.WorldCol2.xyz * input.Normal.z);

    VSOutput o;
    o.Position = mul(u_ViewProjection, worldPos);
    o.WorldNrm = nrmWorld;
    o.Color = input.Color;
    return o;
}

float4 PSMain(VSOutput input) : SV_Target {
    float3 lightDir = normalize(float3(0.45, 0.80, 0.40));
    float ndotl = saturate(dot(normalize(input.WorldNrm), lightDir));
    float shade = 0.28 + 0.72 * ndotl;
    return float4(input.Color.rgb * shade, 1.0);
}
