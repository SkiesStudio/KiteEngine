#pragma once
#include <Kite/Export.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace Kite::Compression {

    KITE_API int32_t MaxCompressedSizeLZ4(int32_t uncompressedSize) noexcept;

    KITE_API bool CompressLZ4(const void* src,
                              size_t srcSize,
                              void* dst,
                              size_t dstCapacity,
                              size_t& outCompressedSize) noexcept;

    KITE_API bool CompressLZ4(std::span<const uint8_t> src,
                              std::vector<uint8_t>& outCompressed);

    KITE_API bool DecompressLZ4(const void* src,
                                size_t compressedSize,
                                void* dst,
                                size_t dstCapacity,
                                size_t& outDecompressedSize) noexcept;

    KITE_API bool DecompressLZ4(std::span<const uint8_t> compressed,
                                size_t expectedUncompressedSize,
                                std::vector<uint8_t>& outDecompressed);

} // namespace Kite::Compression
