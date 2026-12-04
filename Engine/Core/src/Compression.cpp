#include <Kite/Compression.hpp>

#include <lz4.h>

#include <limits>

namespace Kite::Compression {

    int32_t MaxCompressedSizeLZ4(int32_t uncompressedSize) noexcept {
        if (uncompressedSize <= 0) {
            return 0;
        }
        return static_cast<int32_t>(LZ4_compressBound(static_cast<int>(uncompressedSize)));
    }

    bool CompressLZ4(const void* src,
                     size_t srcSize,
                     void* dst,
                     size_t dstCapacity,
                     size_t& outCompressedSize) noexcept {
        outCompressedSize = 0;
        if (srcSize == 0) {
            return true;
        }
        if (!src || !dst) {
            return false;
        }
        if (srcSize > static_cast<size_t>(LZ4_MAX_INPUT_SIZE) ||
            dstCapacity > static_cast<size_t>((std::numeric_limits<int>::max)())) {
            return false;
        }

        const int written = LZ4_compress_default(
            static_cast<const char*>(src),
            static_cast<char*>(dst),
            static_cast<int>(srcSize),
            static_cast<int>(dstCapacity));
        if (written <= 0) {
            return false;
        }

        outCompressedSize = static_cast<size_t>(written);
        return true;
    }

    bool CompressLZ4(std::span<const uint8_t> src,
                     std::vector<uint8_t>& outCompressed) {
        outCompressed.clear();
        if (src.empty()) {
            return true;
        }
        if (src.size() > static_cast<size_t>(LZ4_MAX_INPUT_SIZE)) {
            return false;
        }

        const int bound = LZ4_compressBound(static_cast<int>(src.size()));
        if (bound <= 0) {
            return false;
        }

        outCompressed.resize(static_cast<size_t>(bound));
        size_t compressedSize = 0;
        if (!CompressLZ4(src.data(), src.size(), outCompressed.data(), outCompressed.size(), compressedSize)) {
            outCompressed.clear();
            return false;
        }
        outCompressed.resize(compressedSize);
        return true;
    }

    bool DecompressLZ4(const void* src,
                       size_t compressedSize,
                       void* dst,
                       size_t dstCapacity,
                       size_t& outDecompressedSize) noexcept {
        outDecompressedSize = 0;
        if (compressedSize == 0) {
            return true;
        }
        if (!src || !dst) {
            return false;
        }
        if (compressedSize > static_cast<size_t>((std::numeric_limits<int>::max)()) ||
            dstCapacity > static_cast<size_t>((std::numeric_limits<int>::max)())) {
            return false;
        }

        const int decoded = LZ4_decompress_safe(
            static_cast<const char*>(src),
            static_cast<char*>(dst),
            static_cast<int>(compressedSize),
            static_cast<int>(dstCapacity));
        if (decoded < 0) {
            return false;
        }

        outDecompressedSize = static_cast<size_t>(decoded);
        return true;
    }

    bool DecompressLZ4(std::span<const uint8_t> compressed,
                       size_t expectedUncompressedSize,
                       std::vector<uint8_t>& outDecompressed) {
        outDecompressed.clear();
        if (expectedUncompressedSize == 0) {
            return compressed.empty();
        }
        if (compressed.empty() ||
            expectedUncompressedSize > static_cast<size_t>((std::numeric_limits<int>::max)())) {
            return false;
        }

        outDecompressed.resize(expectedUncompressedSize);
        size_t actualSize = 0;
        if (!DecompressLZ4(compressed.data(), compressed.size(), outDecompressed.data(), outDecompressed.size(), actualSize) ||
            actualSize != expectedUncompressedSize) {
            outDecompressed.clear();
            return false;
        }
        return true;
    }

} // namespace Kite::Compression
