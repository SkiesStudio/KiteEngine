#pragma once

#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace Axle {

    enum class VFXParamSalt : uint32_t {
        Shape = 1,
        InitialSpeed = 2,
        Lifetime = 3,
        StartSize = 4,
        EndSize = 5,
        StartRotation = 6,
        AngularVelocity = 7,
        SizeCurveFraction = 8,
        SpeedCurveFraction = 9,
        AlphaCurveFraction = 10,
        ColorFraction = 11,
        SubEmitterProb = 12,
        BurstCount = 13,
        BurstProb = 14,
        CustomData = 15
    };

    struct VFXHashPRNG {
        static constexpr uint32_t MixU32(uint32_t h, uint32_t k) noexcept {
            k *= 0xCC9E2D51u;
            k = (k << 15) | (k >> 17);
            k *= 0x1B873593u;
            h ^= k;
            h = (h << 13) | (h >> 19);
            h = h * 5u + 0xE6546B64u;
            return h;
        }

        static constexpr uint32_t FinalizeU32(uint32_t h) noexcept {
            h ^= h >> 16;
            h *= 0x85EBCA6Bu;
            h ^= h >> 13;
            h *= 0xC2B2AE35u;
            h ^= h >> 16;
            return h;
        }

        static constexpr uint32_t Hash5(uint32_t instanceSeed,
                                        uint32_t emitterSalt,
                                        uint32_t particleUID,
                                        uint32_t paramSalt,
                                        uint32_t subStream = 0u) noexcept {
            uint32_t h = 0x9E3779B9u;
            h = MixU32(h, instanceSeed);
            h = MixU32(h, emitterSalt);
            h = MixU32(h, particleUID);
            h = MixU32(h, paramSalt);
            h = MixU32(h, subStream);
            return FinalizeU32(h);
        }

        static constexpr uint32_t Hash5(uint32_t instanceSeed,
                                        uint32_t emitterSalt,
                                        uint32_t particleUID,
                                        VFXParamSalt paramSalt,
                                        uint32_t subStream = 0u) noexcept {
            return Hash5(instanceSeed, emitterSalt, particleUID, static_cast<uint32_t>(paramSalt), subStream);
        }

        static constexpr float Float01(uint32_t instanceSeed,
                                       uint32_t emitterSalt,
                                       uint32_t particleUID,
                                       VFXParamSalt paramSalt,
                                       uint32_t subStream = 0u) noexcept {
            const uint32_t bits = Hash5(instanceSeed, emitterSalt, particleUID, paramSalt, subStream);
            return static_cast<float>(bits >> 8) * (1.0f / 16777216.0f);
        }

        static constexpr float Range(float minVal,
                                     float maxVal,
                                     uint32_t instanceSeed,
                                     uint32_t emitterSalt,
                                     uint32_t particleUID,
                                     VFXParamSalt paramSalt,
                                     uint32_t subStream = 0u) noexcept {
            if (minVal >= maxVal) return minVal;
            const float u = Float01(instanceSeed, emitterSalt, particleUID, paramSalt, subStream);
            return minVal + u * (maxVal - minVal);
        }

        static constexpr uint32_t HashString32(std::string_view text) noexcept {
            uint32_t h = 2166136261u;
            for (const char c : text) {
                h ^= static_cast<uint8_t>(c);
                h *= 16777619u;
            }
            return h == 0u ? 1u : h;
        }

        static inline glm::vec3 UnitVector(uint32_t instanceSeed,
                                           uint32_t emitterSalt,
                                           uint32_t particleUID,
                                           VFXParamSalt paramSalt,
                                           uint32_t subStreamBase = 0u) noexcept {
            const float z = Range(-1.0f, 1.0f, instanceSeed, emitterSalt, particleUID, paramSalt, subStreamBase);
            const float phi = Range(0.0f, 6.28318530718f, instanceSeed, emitterSalt, particleUID, paramSalt, subStreamBase + 1u);
            const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
            return glm::vec3(r * std::cos(phi), r * std::sin(phi), z);
        }

        static inline glm::vec3 InUnitSphere(uint32_t instanceSeed,
                                             uint32_t emitterSalt,
                                             uint32_t particleUID,
                                             VFXParamSalt paramSalt,
                                             uint32_t subStreamBase = 0u) noexcept {
            const glm::vec3 dir = UnitVector(instanceSeed, emitterSalt, particleUID, paramSalt, subStreamBase);
            const float radius = std::cbrt(Float01(instanceSeed, emitterSalt, particleUID, paramSalt, subStreamBase + 2u));
            return dir * radius;
        }

        static inline glm::vec3 InUnitBox(const glm::vec3& halfExtents,
                                          uint32_t instanceSeed,
                                          uint32_t emitterSalt,
                                          uint32_t particleUID,
                                          VFXParamSalt paramSalt,
                                          uint32_t subStreamBase = 0u) noexcept {
            return glm::vec3(
                Range(-halfExtents.x, halfExtents.x, instanceSeed, emitterSalt, particleUID, paramSalt, subStreamBase),
                Range(-halfExtents.y, halfExtents.y, instanceSeed, emitterSalt, particleUID, paramSalt, subStreamBase + 1u),
                Range(-halfExtents.z, halfExtents.z, instanceSeed, emitterSalt, particleUID, paramSalt, subStreamBase + 2u)
            );
        }
    };

} // namespace Axle
