#include <Kite/Compression.hpp>

#include <lz4.h>
#include <lz4hc.h>

#include <algorithm>
#include <limits>

namespace Kite {

    namespace {
        void SetCompErr(std::string* outError, const std::string& msg) {
            if (outError) {
                *outError = msg;
            }
        }
    } // namespace

    uint64_t ComputeLZ4CompressBound(uint64_t uncompressedSize) {
        if (uncompressedSize == 0ull) {
            return 0ull;
        }
        if (uncompressedSize > static_cast<uint64_t>(LZ4_MAX_INPUT_SIZE)) {
            return 0ull;
        }
        const int bound = LZ4_compressBound(static_cast<int>(uncompressedSize));
        return (bound > 0) ? static_cast<uint64_t>(bound) : 0ull;
    }

    bool CompressLZ4(std::span<const uint8_t> src,
                     std::vector<uint8_t>& outCompressed,
                     bool highCompression,
                     int hcLevel,
                     std::string* outError) {
        outCompressed.clear();
        if (outError) outError->clear();

        if (src.empty()) {
            return true;
        }
        if (src.size() > static_cast<size_t>(LZ4_MAX_INPUT_SIZE)) {
            SetCompErr(outError, "LZ4 input exceeds LZ4_MAX_INPUT_SIZE");
            return false;
        }

        const int srcSize = static_cast<int>(src.size());
        const int maxDst = LZ4_compressBound(srcSize);
        if (maxDst <= 0) {
            SetCompErr(outError, "LZ4_compressBound failed for input size");
            return false;
        }

        outCompressed.resize(static_cast<size_t>(maxDst));
        int compBytes = 0;
        if (highCompression) {
            const int level = std::clamp(hcLevel, 1, LZ4HC_CLEVEL_MAX);
            compBytes = LZ4_compress_HC(
                reinterpret_cast<const char*>(src.data()),
                reinterpret_cast<char*>(outCompressed.data()),
                srcSize,
                maxDst,
                level);
        } else {
            compBytes = LZ4_compress_default(
                reinterpret_cast<const char*>(src.data()),
                reinterpret_cast<char*>(outCompressed.data()),
                srcSize,
                maxDst);
        }

        if (compBytes <= 0) {
            outCompressed.clear();
            SetCompErr(outError, "LZ4 compression failed");
            return false;
        }

        outCompressed.resize(static_cast<size_t>(compBytes));
        return true;
    }

    bool DecompressLZ4Into(std::span<const uint8_t> compressed,
                           std::span<uint8_t> dst,
                           std::string* outError) {
        if (outError) outError->clear();

        if (dst.empty()) {
            if (!compressed.empty()) {
                SetCompErr(outError, "Unexpected compressed bytes for empty LZ4 destination");
                return false;
            }
            return true;
        }
        if (compressed.empty()) {
            SetCompErr(outError, "LZ4 compressed input cannot be empty for non-empty destination");
            return false;
        }
        if (compressed.size() > static_cast<size_t>((std::numeric_limits<int>::max)()) ||
            dst.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) {
            SetCompErr(outError, "LZ4 buffer size exceeds int max");
            return false;
        }

        const int decoded = LZ4_decompress_safe(
            reinterpret_cast<const char*>(compressed.data()),
            reinterpret_cast<char*>(dst.data()),
            static_cast<int>(compressed.size()),
            static_cast<int>(dst.size()));
        if (decoded < 0 || static_cast<size_t>(decoded) != dst.size()) {
            SetCompErr(outError, "LZ4 decompression failed or decoded size mismatch");
            return false;
        }
        return true;
    }

    bool DecompressLZ4(std::span<const uint8_t> compressed,
                       uint64_t expectedUncompressedSize,
                       std::vector<uint8_t>& outUncompressed,
                       std::string* outError) {
        outUncompressed.clear();
        if (outError) outError->clear();

        if (expectedUncompressedSize > static_cast<uint64_t>((std::numeric_limits<int>::max)())) {
            SetCompErr(outError, "Expected uncompressed size exceeds LZ4 limit");
            return false;
        }
        if (expectedUncompressedSize == 0ull) {
            return DecompressLZ4Into(compressed, std::span<uint8_t>{}, outError);
        }

        outUncompressed.resize(static_cast<size_t>(expectedUncompressedSize));
        if (!DecompressLZ4Into(compressed, std::span<uint8_t>(outUncompressed), outError)) {
            outUncompressed.clear();
            return false;
        }
        return true;
    }

} // namespace Kite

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
