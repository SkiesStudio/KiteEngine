// CSClearVisBuffer64.hlsl — M26 64-bit Standard-Z Software Visibility Buffer clear shader (SM 6.6)
// Clears either native RWTexture2D<uint64_t> (R64_UINT) or 8x8 tile-swizzled RWStructuredBuffer<uint64_t> fallback.

#include "VisBuffer64Common.hlsli"

cbuffer CSClearVisBuffer64Constants : register(b0, space0)
{
    uint u_Width;
    uint u_Height;
    uint u_ClearLo;
    uint u_ClearHi;
};

#if defined(KITE_VISBUFFER64_USE_BUFFER_FALLBACK)
RWStructuredBuffer<uint64_t> u_VisBuffer64Buf : register(u0, space2);
#else
#if defined(__spirv__)
[[vk::image_format("r64ui")]]
#endif
RWTexture2D<uint64_t> u_VisBuffer64 : register(u0, space2);
#endif

[numthreads(8, 8, 1)]
void CSClearVisBuffer64(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint64_t clearVal = ((uint64_t)u_ClearHi << 32u) | (uint64_t)u_ClearLo;
#if defined(KITE_VISBUFFER64_USE_BUFFER_FALLBACK)
    const uint tilesX = KiteVisBuffer64TileCountX(u_Width);
    const uint tilesY = KiteVisBuffer64TileCountY(u_Height);
    if (dispatchThreadID.x >= (tilesX << 3u) || dispatchThreadID.y >= (tilesY << 3u))
    {
        return;
    }
    const uint swizzleIndex = KiteVisBuffer64SwizzleIndex(dispatchThreadID.x, dispatchThreadID.y, tilesX);
    u_VisBuffer64Buf[swizzleIndex] = clearVal;
#else
    if (dispatchThreadID.x >= u_Width || dispatchThreadID.y >= u_Height)
    {
        return;
    }
    u_VisBuffer64[dispatchThreadID.xy] = clearVal;
#endif
}
