#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace Kite {

    struct SHA256Digest {
        std::array<uint8_t, 32> Bytes{};

        bool operator==(const SHA256Digest&) const = default;
        bool IsZero() const;
        std::string ToHex() const;
        static bool FromHex(std::string_view hex, SHA256Digest& out);
    };

    class SHA256Hasher {
    public:
        SHA256Hasher() { Reset(); }

        void Reset();
        void Update(const void* data, size_t size);
        void Update(std::string_view text);
        void UpdateLengthFramed(std::string_view text);
        void UpdateU32(uint32_t value);
        void UpdateU64(uint64_t value);
        SHA256Digest Finalize();

        static SHA256Digest Compute(const void* data, size_t size);
        static SHA256Digest Compute(std::span<const uint8_t> bytes);
        static SHA256Digest ComputeString(std::string_view text);
        static SHA256Digest ComputeFile(const std::filesystem::path& path, bool* outOk = nullptr);

    private:
        void Transform(const uint8_t block[64]);

        uint32_t m_State[8]{};
        uint64_t m_BitCount = 0;
        std::array<uint8_t, 64> m_Buffer{};
        size_t m_BufferLen = 0;
    };

    uint32_t ComputeCRC32(const void* data, size_t size, uint32_t seed = 0);

} // namespace Kite
