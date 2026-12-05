#pragma once

#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>

namespace Kite::VertexPacking {

    inline glm::vec2 OctahedralEncodeVec2(const glm::vec3& dirIn) noexcept {
        const float lenSq = glm::dot(dirIn, dirIn);
        glm::vec3 n = (std::isfinite(lenSq) && lenSq > 1e-12f)
            ? (dirIn / std::sqrt(lenSq))
            : glm::vec3(0.0f, 1.0f, 0.0f);
        const float l1 = std::abs(n.x) + std::abs(n.y) + std::abs(n.z);
        n /= (l1 > 1e-12f ? l1 : 1.0f);
        glm::vec2 oct(n.x, n.y);
        if (n.z < 0.0f) {
            oct = glm::vec2(
                (1.0f - std::abs(n.y)) * (n.x >= 0.0f ? 1.0f : -1.0f),
                (1.0f - std::abs(n.x)) * (n.y >= 0.0f ? 1.0f : -1.0f));
        }
        return oct;
    }

    inline glm::vec3 OctahedralDecodeVec2(float ox, float oy) noexcept {
        glm::vec3 n(ox, oy, 1.0f - std::abs(ox) - std::abs(oy));
        if (n.z < 0.0f) {
            const float t = -n.z;
            n.x += (n.x >= 0.0f) ? -t : t;
            n.y += (n.y >= 0.0f) ? -t : t;
        }
        const float lenSq = glm::dot(n, n);
        return (lenSq > 1e-12f) ? (n / std::sqrt(lenSq)) : glm::vec3(0.0f, 1.0f, 0.0f);
    }

    inline int16_t PackSnorm16(float v) noexcept {
        const float c = std::isfinite(v) ? std::clamp(v, -1.0f, 1.0f) : 0.0f;
        return static_cast<int16_t>(std::clamp<long>(std::lround(c * 32767.0f), -32767L, 32767L));
    }

    inline float UnpackSnorm16(int16_t q) noexcept {
        return std::clamp(static_cast<float>(q) / 32767.0f, -1.0f, 1.0f);
    }

    inline void PackOctahedralSnorm16(const glm::vec3& normal, int16_t out[2]) noexcept {
        const glm::vec2 oct = OctahedralEncodeVec2(normal);
        out[0] = PackSnorm16(oct.x);
        out[1] = PackSnorm16(oct.y);
    }

    inline glm::vec3 UnpackOctahedralSnorm16(const int16_t in[2]) noexcept {
        return OctahedralDecodeVec2(UnpackSnorm16(in[0]), UnpackSnorm16(in[1]));
    }

    // Encodes xyz tangent direction via octahedral projection and stores bitangent handedness
    // (+/-1) purely in the sign of out[1] using magnitude [1..32767] (zero-singularity).
    inline void PackOctahedralTangentSnorm16(const glm::vec4& tangent, int16_t out[2]) noexcept {
        const glm::vec2 oct = OctahedralEncodeVec2(glm::vec3(tangent));
        out[0] = PackSnorm16(oct.x);
        const float yMag = 0.5f * (std::clamp(oct.y, -1.0f, 1.0f) + 1.0f);
        const int32_t qMag = std::clamp<int32_t>(static_cast<int32_t>(std::lround(yMag * 32766.0f)) + 1, 1, 32767);
        const bool negHandedness = std::isfinite(tangent.w) && (tangent.w < 0.0f);
        out[1] = negHandedness ? static_cast<int16_t>(-qMag) : static_cast<int16_t>(qMag);
    }

    inline glm::vec4 UnpackOctahedralTangentSnorm16(const int16_t in[2]) noexcept {
        const float handedness = (in[1] < 0) ? -1.0f : 1.0f;
        const float ox = UnpackSnorm16(in[0]);
        const int32_t absY = std::clamp<int32_t>(std::abs(static_cast<int32_t>(in[1])), 1, 32767);
        const float yMag = static_cast<float>(absY - 1) / 32766.0f;
        const float oy = std::clamp(yMag * 2.0f - 1.0f, -1.0f, 1.0f);
        return glm::vec4(OctahedralDecodeVec2(ox, oy), handedness);
    }

    inline uint16_t FloatToHalf(float value) noexcept {
        if (!std::isfinite(value)) {
            return 0u;
        }
        const uint32_t bits = std::bit_cast<uint32_t>(value);
        const uint16_t sign = static_cast<uint16_t>((bits >> 16) & 0x8000u);
        const int32_t exp = static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15;
        uint32_t mant = bits & 0x7FFFFFu;

        if (exp <= 0) {
            if (exp < -10) {
                return sign;
            }
            mant = (mant | 0x800000u) >> static_cast<uint32_t>(1 - exp);
            if ((mant & 0x1000u) != 0u) {
                mant += 0x2000u;
            }
            return static_cast<uint16_t>(sign | (mant >> 13));
        }
        if (exp >= 31) {
            return static_cast<uint16_t>(sign | 0x7BFFu);
        }
        uint16_t h = static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | (mant >> 13));
        if ((mant & 0x1000u) != 0u && ((mant & 0x2FFFu) != 0u)) {
            ++h;
        }
        return h;
    }

    inline float HalfToFloat(uint16_t h) noexcept {
        const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
        uint32_t exp = static_cast<uint32_t>(h & 0x7C00u) >> 10;
        uint32_t mant = static_cast<uint32_t>(h & 0x03FFu);
        uint32_t bits = 0u;
        if (exp == 0u) {
            if (mant == 0u) {
                bits = sign;
            } else {
                exp = 1u;
                while ((mant & 0x0400u) == 0u) {
                    mant <<= 1u;
                    --exp;
                }
                mant &= 0x03FFu;
                bits = sign | ((exp + 112u) << 23) | (mant << 13);
            }
        } else if (exp == 31u) {
            bits = sign | 0x7F800000u | (mant << 13);
        } else {
            bits = sign | ((exp + 112u) << 23) | (mant << 13);
        }
        return std::bit_cast<float>(bits);
    }

    inline void PackHalf2(const glm::vec2& v, uint16_t out[2]) noexcept {
        out[0] = FloatToHalf(v.x);
        out[1] = FloatToHalf(v.y);
    }

    inline glm::vec2 UnpackHalf2(const uint16_t in[2]) noexcept {
        return glm::vec2(HalfToFloat(in[0]), HalfToFloat(in[1]));
    }

    inline void PackUnorm8x4(const glm::vec4& c, uint8_t out[4]) noexcept {
        for (int i = 0; i < 4; ++i) {
            const float f = std::isfinite(c[i]) ? std::clamp(c[i], 0.0f, 1.0f) : 0.0f;
            out[i] = static_cast<uint8_t>(std::clamp<long>(std::lround(f * 255.0f), 0L, 255L));
        }
    }

    inline glm::vec4 UnpackUnorm8x4(const uint8_t in[4]) noexcept {
        return glm::vec4(
            static_cast<float>(in[0]) / 255.0f,
            static_cast<float>(in[1]) / 255.0f,
            static_cast<float>(in[2]) / 255.0f,
            static_cast<float>(in[3]) / 255.0f);
    }

    // Packs 4 bone weights into uint8_t[4] guaranteed to sum to exact 255 via largest-remainder rounding.
    inline void PackBoneWeightsUnorm8x4(const glm::vec4& weights, uint8_t out[4]) noexcept {
        float w[4]{};
        float sum = 0.0f;
        for (int i = 0; i < 4; ++i) {
            const float v = (std::isfinite(weights[i]) && weights[i] > 0.0f) ? weights[i] : 0.0f;
            w[i] = v;
            sum += v;
        }
        if (sum <= 1e-6f) {
            out[0] = 255u;
            out[1] = 0u;
            out[2] = 0u;
            out[3] = 0u;
            return;
        }
        double scaled[4]{};
        int ints[4]{};
        double frac[4]{};
        int total = 0;
        for (int i = 0; i < 4; ++i) {
            scaled[i] = (static_cast<double>(w[i]) / static_cast<double>(sum)) * 255.0;
            ints[i] = static_cast<int>(std::floor(scaled[i]));
            frac[i] = scaled[i] - static_cast<double>(ints[i]);
            total += ints[i];
        }
        while (total < 255) {
            int best = -1;
            double bestFrac = -1.0;
            for (int i = 0; i < 4; ++i) {
                if (w[i] > 0.0f && ints[i] < 255 && frac[i] > bestFrac) {
                    bestFrac = frac[i];
                    best = i;
                }
            }
            if (best < 0) break;
            ++ints[best];
            frac[best] = -1.0;
            ++total;
        }
        for (int i = 0; i < 4; ++i) {
            out[i] = static_cast<uint8_t>(std::clamp(ints[i], 0, 255));
        }
    }

} // namespace Kite::VertexPacking
