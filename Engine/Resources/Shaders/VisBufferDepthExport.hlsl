// VisBufferDepthExport.hlsl — M26-D1.2 Unified HW/SW Visibility & Reversed-Z Depth Merge (SM 6.6)
// Reads 64-bit Reversed-Z SW VisBuffer64 (R64_UINT image or 8x8 tile-swizzled buffer fallback) and
// writes surviving pixels via hardware depth test (CompareOp::GREATER) into VisBuffer (R32_UINT) & SceneDepth (D32_FLOAT).

#include "KiteDepthCommon.hlsli"
#include "VisBuffer64Common.hlsli"

cbuffer VisBufferDepthExportCB : register(b0, space0)
{
    uint u_Width;
    uint u_Height;
    uint u_TilesX;
    uint u_Flags;
};

#if defined(KITE_VISBUFFER64_USE_BUFFER_FALLBACK)
StructuredBuffer<uint64_t> g_VisBuffer64Buf : register(t0, space8);
#else
#if defined(__spirv__)
[[vk::image_format("r64ui")]]
#endif
RWTexture2D<uint64_t>      u_VisBuffer64    : register(u0, space8);
#endif

struct DepthExportVSOut
{
    float4 PositionCS : SV_Position;
};

DepthExportVSOut VSMain(uint vertexID : SV_VertexID)
{
    const float2 uv = float2((vertexID << 1u) & 2u, vertexID & 2u);
    DepthExportVSOut outV;
    outV.PositionCS = float4(uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
    return outV;
}

struct DepthExportPSOut
{
    uint  VisID : SV_Target0;
    float Depth : SV_Depth;
};

DepthExportPSOut PSMain(DepthExportVSOut input)
{
    const uint2 px = uint2(input.PositionCS.xy);
    if (px.x >= u_Width || px.y >= u_Height)
    {
        discard;
    }

#if defined(KITE_VISBUFFER64_USE_BUFFER_FALLBACK)
    const uint swizzleIdx = KiteVisBuffer64SwizzleIndex(px.x, px.y, u_TilesX);
    const uint64_t packedKey = g_VisBuffer64Buf[swizzleIdx];
#else
    const uint64_t packedKey = u_VisBuffer64[px];
#endif

    const uint packedVisID = uint(packedKey & 0xFFFFFFFFull);
    const uint depthBits   = uint(packedKey >> 32u);
    if (packedVisID == 0u || depthBits == 0u || depthBits > 0x3F800000u)
    {
        discard;
    }

    const float swDepth = asfloat(depthBits);
    if (swDepth <= 0.0f || swDepth > 1.0f)
    {
        discard;
    }

    DepthExportPSOut outP;
    outP.VisID = packedVisID;
    outP.Depth = swDepth;
    return outP;
}
