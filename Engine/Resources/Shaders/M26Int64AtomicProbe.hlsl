// M26Int64AtomicProbe.hlsl — Live D3D12 & Vulkan SM 6.6 64-bit InterlockedMin verification shader

cbuffer M26Int64ProbeConstants : register(b0, space0)
{
    uint u_Width;
    uint u_Height;
    uint u_Seed;
    uint u_Reserved;
};

#if defined(KITE_VISBUFFER64_USE_BUFFER_FALLBACK)
RWStructuredBuffer<uint64_t> u_VisBuffer64Buf : register(u0, space2);
#else
RWTexture2D<uint64_t> u_VisBuffer64 : register(u0, space2);
#endif

[numthreads(64, 1, 1)]
void CSInt64AtomicProbe(uint3 groupID : SV_GroupID, uint3 groupThreadID : SV_GroupThreadID)
{
    if (groupID.x >= u_Width || groupID.y >= u_Height)
    {
        return;
    }

    const uint lane = groupThreadID.x;
    // Competing keys with distinct depth upper-32 and visID lower-32 bits.
    // Minimum across all 64 threads is deterministically at lane == (64 - (u_Seed % 64)) % 64 or similar permutation,
    // computed simply from a bijection mod 64 so every pixel tests non-trivial thread contention.
    const uint permuted = (lane * 17u + u_Seed + groupID.x * 3u + groupID.y * 5u) & 63u;
    const uint depthBits = 0x3F000000u + (permuted * 0x00010000u);
    const uint visID = 1000u + lane;
    const uint64_t candidate = ((uint64_t)depthBits << 32) | (uint64_t)visID;

#if defined(KITE_VISBUFFER64_USE_BUFFER_FALLBACK)
    const uint elemIndex = groupID.y * u_Width + groupID.x;
    InterlockedMin(u_VisBuffer64Buf[elemIndex], candidate);
#else
    InterlockedMin(u_VisBuffer64[groupID.xy], candidate);
#endif
}
