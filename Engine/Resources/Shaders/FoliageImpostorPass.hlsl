#include "FoliageFadeCommon.hlsli"
#include "GPUInstanceCommon.hlsli"

#if defined(__spirv__)
struct FoliageImpostorPush_t {
    float4x4 ViewProj;
    float3   CameraPos;
    uint     PackedOffsetAndGrid;
    float4   SunDirAndIntensity;
    float4   SunColorAndAmbient;
    float4   FadeAndParams;
};
[[vk::push_constant]] FoliageImpostorPush_t FoliageImpostorPush;
#define u_ViewProj            (FoliageImpostorPush.ViewProj)
#define u_CameraPos           (FoliageImpostorPush.CameraPos)
#define u_PackedOffsetAndGrid (FoliageImpostorPush.PackedOffsetAndGrid)
#define u_SunDirAndIntensity  (FoliageImpostorPush.SunDirAndIntensity)
#define u_SunColorAndAmbient  (FoliageImpostorPush.SunColorAndAmbient)
#define u_FadeAndParams       (FoliageImpostorPush.FadeAndParams)
#else
cbuffer FoliageImpostorPush : register(b0, space0) {
    float4x4 u_ViewProj;
    float3   u_CameraPos;
    uint     u_PackedOffsetAndGrid;
    float4   u_SunDirAndIntensity;
    float4   u_SunColorAndAmbient;
    float4   u_FadeAndParams;
};
#endif

struct GPUImpostorInstance {
    float3 WorldPos;
    float  Scale;
    uint   GroundTintRGBA8;
    float  PerInstanceRandom;
    float  ImpostorFade;
    uint   Flags;
};

StructuredBuffer<GPUImpostorInstance> g_ImpostorInstances : register(t0, space1);
Texture2D<float4>                     g_ImpostorAlbedo    : register(t1, space1);
Texture2D<float4>                     g_ImpostorNormal    : register(t2, space1);
Texture2D<float4>                     g_ImpostorDepth     : register(t3, space1);
SamplerState                          g_ImpostorSampler   : register(s4, space1);

struct PSInput {
    float4 Position          : SV_Position;
    float3 WorldPos          : TEXCOORD0;
    float2 LocalUV           : TEXCOORD1;
    nointerpolation uint4  OctCells   : TEXCOORD2;
    nointerpolation float2 OctFrac    : TEXCOORD3;
    nointerpolation float4 TintAndFade : TEXCOORD4;
};

float2 KiteEncodeOctahedralHemi(float3 dir) {
    dir.y = max(0.0, dir.y);
    const float denom = abs(dir.x) + abs(dir.y) + abs(dir.z) + 1e-5;
    const float tx = dir.x / denom;
    const float tz = dir.z / denom;
    const float sx = tx + tz;
    const float sz = tx - tz;
    return clamp(float2(sx, sz) * 0.5 + 0.5, 0.0, 1.0);
}

PSInput VSMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    static const float2 kQuadPos[6] = {
        float2(-1.0, -1.0), float2( 1.0, -1.0), float2( 1.0,  1.0),
        float2(-1.0, -1.0), float2( 1.0,  1.0), float2(-1.0,  1.0)
    };
    static const float2 kQuadUV[6] = {
        float2(0.0, 1.0), float2(1.0, 1.0), float2(1.0, 0.0),
        float2(0.0, 1.0), float2(1.0, 0.0), float2(0.0, 0.0)
    };

    const GPUImpostorInstance inst = g_ImpostorInstances[(u_PackedOffsetAndGrid >> 8u) + iid];
    const float2 corner = kQuadPos[vid];
    const float baseRadius = max(0.25, u_FadeAndParams.w) * max(0.05, inst.Scale);
    const float3 camPos = u_CameraPos;
    const float3 center = inst.WorldPos + float3(0.0, baseRadius, 0.0);

    const float3 toCam = camPos - center;
    const float dist = length(toCam);
    const float3 fwd = (dist > 1e-4) ? (toCam / dist) : float3(0.0, 0.0, 1.0);
    const float scaleZero = KiteEvaluateFoliageScaleToZero(dist, u_FadeAndParams.x, u_FadeAndParams.y);
    const float radius = baseRadius * scaleZero;

    const float3 refUp = (abs(fwd.y) > 0.96) ? float3(0.0, 0.0, 1.0) : float3(0.0, 1.0, 0.0);
    const float3 right = normalize(cross(refUp, fwd));
    const float3 camUp = normalize(cross(fwd, right));
    const float3 worldPos = center + right * (corner.x * radius) + camUp * (corner.y * radius);

    const uint packedMeta = u_PackedOffsetAndGrid;
    const float grid = max(2.0, float(packedMeta & 0xFFu));
    const float2 octUV = KiteEncodeOctahedralHemi(fwd) * (grid - 1.0);
    const float2 cellF = floor(octUV);
    const uint x0 = min(uint(grid) - 1u, uint(max(0.0, cellF.x)));
    const uint y0 = min(uint(grid) - 1u, uint(max(0.0, cellF.y)));
    const uint x1 = min(uint(grid) - 1u, x0 + 1u);
    const uint y1 = min(uint(grid) - 1u, y0 + 1u);

    PSInput output;
    output.Position = mul(u_ViewProj, float4(worldPos, 1.0));
    output.WorldPos = worldPos;
    output.LocalUV = kQuadUV[vid];
    output.OctCells = uint4(x0, y0, x1, y1);
    output.OctFrac = saturate(octUV - cellF);
    const float4 groundTint = KiteUnpackRGBA8(inst.GroundTintRGBA8);
    output.TintAndFade = float4(groundTint.rgb, inst.ImpostorFade);
    return output;
}

float4 SampleOctTile(Texture2D<float4> tex, uint cellX, uint cellY, float grid, float2 localUV) {
    const float invGrid = 1.0 / grid;
    const float2 clampedUV = clamp(localUV, float2(0.015, 0.015), float2(0.985, 0.985));
    const float2 atlasUV = (float2(cellX, cellY) + clampedUV) * invGrid;
    return tex.SampleLevel(g_ImpostorSampler, atlasUV, 0.0);
}

float4 PSMain(PSInput input) : SV_Target0 {
    const uint packedMeta = u_PackedOffsetAndGrid;
    const float grid = max(2.0, float(packedMeta & 0xFFu));
    const uint4 c = input.OctCells;
    const float2 f = input.OctFrac;
    const float w00 = (1.0 - f.x) * (1.0 - f.y);
    const float w10 = f.x * (1.0 - f.y);
    const float w01 = (1.0 - f.x) * f.y;
    const float w11 = f.x * f.y;

    const float4 a00 = SampleOctTile(g_ImpostorAlbedo, c.x, c.y, grid, input.LocalUV);
    const float4 a10 = SampleOctTile(g_ImpostorAlbedo, c.z, c.y, grid, input.LocalUV);
    const float4 a01 = SampleOctTile(g_ImpostorAlbedo, c.x, c.w, grid, input.LocalUV);
    const float4 a11 = SampleOctTile(g_ImpostorAlbedo, c.z, c.w, grid, input.LocalUV);

    const float4 albedo = a00 * w00 + a10 * w10 + a01 * w01 + a11 * w11;
    if (albedo.a < 0.45) {
        discard;
    }

    if (input.TintAndFade.w < 0.999) {
        if (KiteShouldDiscardFoliageDither(uint2(input.Position.xy), saturate(input.TintAndFade.w))) {
            discard;
        }
    }

    const float3 n00 = SampleOctTile(g_ImpostorNormal, c.x, c.y, grid, input.LocalUV).xyz * 2.0 - 1.0;
    const float3 n10 = SampleOctTile(g_ImpostorNormal, c.z, c.y, grid, input.LocalUV).xyz * 2.0 - 1.0;
    const float3 n01 = SampleOctTile(g_ImpostorNormal, c.x, c.w, grid, input.LocalUV).xyz * 2.0 - 1.0;
    const float3 n11 = SampleOctTile(g_ImpostorNormal, c.z, c.w, grid, input.LocalUV).xyz * 2.0 - 1.0;
    const float3 worldNormal = normalize(n00 * w00 + n10 * w10 + n01 * w01 + n11 * w11 + float3(0.0, 1e-4, 0.0));
    const float depthSample = SampleOctTile(g_ImpostorDepth, c.x, c.y, grid, input.LocalUV).r;

    const float3 sunDir = normalize(u_SunDirAndIntensity.xyz + float3(0.0, 1e-4, 0.0));
    const float3 viewDir = normalize(u_CameraPos - input.WorldPos);
    const float ndotl = saturate(dot(worldNormal, sunDir) * 0.8 + 0.2);
    const float backLight = pow(saturate(dot(-sunDir, viewDir)), 3.0) * 0.35;
    const float ao = lerp(1.0, 0.72, depthSample * 0.5);

    const float3 baseCol = albedo.rgb * lerp(float3(1.0, 1.0, 1.0), input.TintAndFade.rgb, 0.35);
    const float3 directLight = u_SunColorAndAmbient.rgb * (u_SunDirAndIntensity.w * (ndotl + backLight));
    const float3 ambientLight = (u_SunColorAndAmbient.rgb * 0.25 + float3(0.18, 0.22, 0.25)) * max(0.05, u_SunColorAndAmbient.a);
    const float3 lit = baseCol * (directLight + ambientLight) * ao;
    return float4(lit, 1.0);
}
