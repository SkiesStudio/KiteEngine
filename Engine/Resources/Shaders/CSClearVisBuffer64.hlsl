// CSClearVisBuffer64.hlsl — M26 64-bit Standard-Z Software Visibility Buffer clear shader (SM 6.6)
// Clears either native RWTexture2D<uint64_t> (R64_UINT) or tile-swizzled RWByteAddressBuffer fallback.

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
RWTexture2D<uint64_t> u_VisBuffer64 : register(u0, space2);
#endif

[numthreads(8, 8, 1)]
void CSClearVisBuffer64(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    if (dispatchThreadID.x >= u_Width || dispatchThreadID.y >= u_Height)
    {
        return;
    }

    const uint64_t clearVal = ((uint64_t)u_ClearHi << 32) | (uint64_t)u_ClearLo;
#if defined(KITE_VISBUFFER64_USE_BUFFER_FALLBACK)
    const uint pixelIndex = dispatchThreadID.y * u_Width + dispatchThreadID.x;
    u_VisBuffer64Buf[pixelIndex] = clearVal;
#else
    u_VisBuffer64[dispatchThreadID.xy] = clearVal;
#endif
}
