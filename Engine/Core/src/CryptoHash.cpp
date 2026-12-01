#include <Kite/CryptoHash.hpp>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>

namespace Kite {

    namespace {

        constexpr std::array<uint32_t, 64> kSha256K = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
        };

        inline uint32_t RotR(uint32_t v, uint32_t n) {
            return (v >> n) | (v << (32u - n));
        }

        const std::array<uint32_t, 256>& GetCRC32Table() {
            static const std::array<uint32_t, 256> table = []() {
                std::array<uint32_t, 256> t{};
                for (uint32_t i = 0; i < 256; ++i) {
                    uint32_t c = i;
                    for (int j = 0; j < 8; ++j) {
                        c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
                    }
                    t[i] = c;
                }
                return t;
            }();
            return table;
        }

    } // namespace

    bool SHA256Digest::IsZero() const {
        for (uint8_t b : Bytes) {
            if (b != 0) return false;
        }
        return true;
    }

    std::string SHA256Digest::ToHex() const {
        static constexpr char kHex[] = "0123456789abcdef";
        std::string out;
        out.resize(64);
        for (size_t i = 0; i < 32; ++i) {
            out[i * 2] = kHex[(Bytes[i] >> 4) & 0xF];
            out[i * 2 + 1] = kHex[Bytes[i] & 0xF];
        }
        return out;
    }

    bool SHA256Digest::FromHex(std::string_view hex, SHA256Digest& out) {
        if (hex.size() != 64) return false;
        auto hexVal = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
            if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
            return -1;
        };
        SHA256Digest parsed{};
        for (size_t i = 0; i < 32; ++i) {
            const int hi = hexVal(hex[i * 2]);
            const int lo = hexVal(hex[i * 2 + 1]);
            if (hi < 0 || lo < 0) return false;
            parsed.Bytes[i] = static_cast<uint8_t>((hi << 4) | lo);
        }
        out = parsed;
        return true;
    }

    void SHA256Hasher::Reset() {
        m_State[0] = 0x6a09e667u;
        m_State[1] = 0xbb67ae85u;
        m_State[2] = 0x3c6ef372u;
        m_State[3] = 0xa54ff53au;
        m_State[4] = 0x510e527fu;
        m_State[5] = 0x9b05688cu;
        m_State[6] = 0x1f83d9abu;
        m_State[7] = 0x5be0cd19u;
        m_BitCount = 0;
        m_Buffer.fill(0);
        m_BufferLen = 0;
    }

    void SHA256Hasher::Transform(const uint8_t block[64]) {
        uint32_t w[64]{};
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
                   (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
                   static_cast<uint32_t>(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = RotR(w[i - 15], 7) ^ RotR(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = RotR(w[i - 2], 17) ^ RotR(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        uint32_t a = m_State[0], b = m_State[1], c = m_State[2], d = m_State[3];
        uint32_t e = m_State[4], f = m_State[5], g = m_State[6], h = m_State[7];

        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = RotR(e, 6) ^ RotR(e, 11) ^ RotR(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = h + S1 + ch + kSha256K[i] + w[i];
            const uint32_t S0 = RotR(a, 2) ^ RotR(a, 13) ^ RotR(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = S0 + maj;

            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        m_State[0] += a;
        m_State[1] += b;
        m_State[2] += c;
        m_State[3] += d;
        m_State[4] += e;
        m_State[5] += f;
        m_State[6] += g;
        m_State[7] += h;
    }

    void SHA256Hasher::Update(const void* data, size_t size) {
        if (!data || size == 0) return;
        const auto* bytes = static_cast<const uint8_t*>(data);
        m_BitCount += static_cast<uint64_t>(size) * 8ull;

        if (m_BufferLen > 0) {
            const size_t space = 64 - m_BufferLen;
            const size_t copyLen = (std::min)(size, space);
            std::memcpy(m_Buffer.data() + m_BufferLen, bytes, copyLen);
            m_BufferLen += copyLen;
            bytes += copyLen;
            size -= copyLen;
            if (m_BufferLen == 64) {
                Transform(m_Buffer.data());
                m_BufferLen = 0;
            }
        }

        while (size >= 64) {
            Transform(bytes);
            bytes += 64;
            size -= 64;
        }

        if (size > 0) {
            std::memcpy(m_Buffer.data(), bytes, size);
            m_BufferLen = size;
        }
    }

    void SHA256Hasher::Update(std::string_view text) {
        if (!text.empty()) {
            Update(text.data(), text.size());
        }
    }

    void SHA256Hasher::UpdateLengthFramed(std::string_view text) {
        UpdateU64(static_cast<uint64_t>(text.size()));
        Update(text);
    }

    void SHA256Hasher::UpdateU32(uint32_t value) {
        uint8_t le[4] = {
            static_cast<uint8_t>(value & 0xFFu),
            static_cast<uint8_t>((value >> 8) & 0xFFu),
            static_cast<uint8_t>((value >> 16) & 0xFFu),
            static_cast<uint8_t>((value >> 24) & 0xFFu)
        };
        Update(le, sizeof(le));
    }

    void SHA256Hasher::UpdateU64(uint64_t value) {
        uint8_t le[8]{};
        for (int i = 0; i < 8; ++i) {
            le[i] = static_cast<uint8_t>((value >> (i * 8)) & 0xFFu);
        }
        Update(le, sizeof(le));
    }

    SHA256Digest SHA256Hasher::Finalize() {
        const uint64_t totalBits = m_BitCount;

        m_Buffer[m_BufferLen++] = 0x80;
        if (m_BufferLen > 56) {
            while (m_BufferLen < 64) {
                m_Buffer[m_BufferLen++] = 0;
            }
            Transform(m_Buffer.data());
            m_BufferLen = 0;
        }
        while (m_BufferLen < 56) {
            m_Buffer[m_BufferLen++] = 0;
        }
        for (int i = 0; i < 8; ++i) {
            m_Buffer[56 + i] = static_cast<uint8_t>((totalBits >> ((7 - i) * 8)) & 0xFFu);
        }
        Transform(m_Buffer.data());

        SHA256Digest digest{};
        for (int i = 0; i < 8; ++i) {
            digest.Bytes[i * 4 + 0] = static_cast<uint8_t>((m_State[i] >> 24) & 0xFFu);
            digest.Bytes[i * 4 + 1] = static_cast<uint8_t>((m_State[i] >> 16) & 0xFFu);
            digest.Bytes[i * 4 + 2] = static_cast<uint8_t>((m_State[i] >> 8) & 0xFFu);
            digest.Bytes[i * 4 + 3] = static_cast<uint8_t>(m_State[i] & 0xFFu);
        }
        Reset();
        return digest;
    }

    SHA256Digest SHA256Hasher::Compute(const void* data, size_t size) {
        SHA256Hasher h;
        h.Update(data, size);
        return h.Finalize();
    }

    SHA256Digest SHA256Hasher::Compute(std::span<const uint8_t> bytes) {
        return Compute(bytes.data(), bytes.size());
    }

    SHA256Digest SHA256Hasher::ComputeString(std::string_view text) {
        return Compute(text.data(), text.size());
    }

    SHA256Digest SHA256Hasher::ComputeFile(const std::filesystem::path& path, bool* outOk) {
        std::ifstream in(path, std::ios::binary);
        if (!in.is_open()) {
            if (outOk) *outOk = false;
            return {};
        }
        SHA256Hasher h;
        std::array<char, 65536> buf{};
        while (in.good()) {
            in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            const std::streamsize n = in.gcount();
            if (n > 0) {
                h.Update(buf.data(), static_cast<size_t>(n));
            }
        }
        if (in.bad()) {
            if (outOk) *outOk = false;
            return {};
        }
        if (outOk) *outOk = true;
        return h.Finalize();
    }

    uint32_t ComputeCRC32(const void* data, size_t size, uint32_t seed) {
        const auto& table = GetCRC32Table();
        uint32_t crc = seed ^ 0xFFFFFFFFu;
        const auto* bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i) {
            crc = table[(crc ^ bytes[i]) & 0xFFu] ^ (crc >> 8);
        }
        return crc ^ 0xFFFFFFFFu;
    }

} // namespace Kite
