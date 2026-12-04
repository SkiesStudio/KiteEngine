#pragma once
#include <Kite/Export.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    /// Computes worst-case compressed buffer size for LZ4, or 0 if input exceeds LZ4 limits.
    KITE_API uint64_t ComputeLZ4CompressBound(uint64_t uncompressedSize);

    /// Compresses `src` using LZ4 (fast mode by default, or LZ4_HC when `highCompression` is true).
    KITE_API bool CompressLZ4(std::span<const uint8_t> src,
                              std::vector<uint8_t>& outCompressed,
                              bool highCompression = false,
                              int hcLevel = 9,
                              std::string* outError = nullptr);

    /// Decompresses LZ4 payload whose exact uncompressed byte count is known ahead of time.
    KITE_API bool DecompressLZ4(std::span<const uint8_t> compressed,
                                uint64_t expectedUncompressedSize,
                                std::vector<uint8_t>& outUncompressed,
                                std::string* outError = nullptr);

    /// Decompresses LZ4 payload directly into a caller-provided destination span of exact expected size.
    KITE_API bool DecompressLZ4Into(std::span<const uint8_t> compressed,
                                    std::span<uint8_t> dst,
                                    std::string* outError = nullptr);

} // namespace Kite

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
