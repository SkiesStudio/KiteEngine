#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace Kite {

    inline constexpr float FoliageBayer4x4(uint32_t pixelX, uint32_t pixelY) noexcept {
        constexpr std::array<float, 16> kBayer = {
             0.0f / 16.0f,  8.0f / 16.0f,  2.0f / 16.0f, 10.0f / 16.0f,
            12.0f / 16.0f,  4.0f / 16.0f, 14.0f / 16.0f,  6.0f / 16.0f,
             3.0f / 16.0f, 11.0f / 16.0f,  1.0f / 16.0f,  9.0f / 16.0f,
            15.0f / 16.0f,  7.0f / 16.0f, 13.0f / 16.0f,  5.0f / 16.0f
        };
        return kBayer[((pixelY & 3u) << 2u) | (pixelX & 3u)];
    }

    inline float EvaluateFoliageScaleToZero(float distance,
                                            float scaleToZeroStart,
                                            float cullDistance) noexcept {
        if (!(cullDistance > 0.0f)) return 1.0f;
        const float start = std::clamp(scaleToZeroStart, 0.0f, cullDistance);
        if (distance <= start) return 1.0f;
        if (distance >= cullDistance) return 0.0f;
        const float span = std::max(1e-4f, cullDistance - start);
        return std::clamp(1.0f - (distance - start) / span, 0.0f, 1.0f);
    }

    inline float EvaluateFoliageDitherCrossFade(float distance,
                                                float lodBoundary,
                                                float transitionWidth,
                                                bool outgoingLOD) noexcept {
        const float halfW = std::max(1e-3f, 0.5f * transitionWidth);
        const float t = std::clamp((distance - (lodBoundary - halfW)) / (2.0f * halfW), 0.0f, 1.0f);
        return outgoingLOD ? (1.0f - t) : t;
    }

    inline bool ShouldDiscardFoliageDither(uint32_t pixelX,
                                           uint32_t pixelY,
                                           float coverage) noexcept {
        return coverage < FoliageBayer4x4(pixelX, pixelY);
    }

} // namespace Kite
