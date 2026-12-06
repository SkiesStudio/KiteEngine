#ifndef KITE_VISBUFFER64_COMMON_HLSLI
#define KITE_VISBUFFER64_COMMON_HLSLI

// Shared 64-bit Reversed-Z Software Visibility Buffer helpers (`M26-D1.1` / `M36B`)
// Mirrors `VisibilityBufferData.hpp`.

#define KITE_VISBUFFER64_CLEAR_LO 0x00000000u
#define KITE_VISBUFFER64_CLEAR_HI 0x00000000u

inline uint KiteVisBuffer64TileCountX(uint width) {
    return (max(width, 1u) + 7u) >> 3u;
}

inline uint KiteVisBuffer64TileCountY(uint height) {
    return (max(height, 1u) + 7u) >> 3u;
}

inline uint KiteVisBuffer64SwizzleIndex(uint x, uint y, uint tilesX) {
    uint tileIdx = (y >> 3u) * tilesX + (x >> 3u);
    return (tileIdx << 6u) | ((y & 7u) << 3u) | (x & 7u);
}

inline uint64_t KitePackVisBuffer64Key(float depth, uint packedVisID) {
    // Guard -0.0f (0x80000000) from inverting Standard-Z unsigned ordering against positive depths.
    uint depthBits = (depth <= 0.0f) ? 0u : asuint(depth);
    return ((uint64_t)depthBits << 32u) | (uint64_t)packedVisID;
}

#endif // KITE_VISBUFFER64_COMMON_HLSLI
