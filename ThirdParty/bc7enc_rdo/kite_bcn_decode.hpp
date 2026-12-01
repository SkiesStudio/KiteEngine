#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace Kite::BCn {

    enum class DecodeFormat : uint8_t {
        BC1 = 0,
        BC3 = 1,
        BC4 = 2,
        BC5 = 3,
        BC7 = 4
    };

    bool DecodeBC1Block(const uint8_t block[8], uint8_t outRGBA[64]);
    bool DecodeBC3Block(const uint8_t block[16], uint8_t outRGBA[64]);
    bool DecodeBC4Block(const uint8_t block[8], uint8_t outRGBA[64]);
    bool DecodeBC5Block(const uint8_t block[16], uint8_t outRGBA[64]);
    bool DecodeBC7Block(const uint8_t block[16], uint8_t outRGBA[64]);

    bool DecodeSurfaceToRGBA8(DecodeFormat format,
                              uint32_t width,
                              uint32_t height,
                              const uint8_t* srcBlocks,
                              size_t srcSize,
                              std::vector<uint8_t>& outRGBA8);

} // namespace Kite::BCn
