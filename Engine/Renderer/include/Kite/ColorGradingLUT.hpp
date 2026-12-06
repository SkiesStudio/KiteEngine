#pragma once

#include <Kite/Export.hpp>
#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    inline constexpr uint32_t kCanonicalColorLUTSize = 32u;

    struct ColorGradingLUTData {
        uint32_t Size = 0u;
        std::string Title;
        glm::vec3 DomainMin{ 0.0f, 0.0f, 0.0f };
        glm::vec3 DomainMax{ 1.0f, 1.0f, 1.0f };
        // Stored in standard Adobe .cube order: R fastest, then G, then B:
        // index = (b * Size + g) * Size + r
        std::vector<glm::vec3> Entries;

        bool IsValid() const {
            if (Size < 2u || Size > 65u) return false;
            const size_t expected = static_cast<size_t>(Size) * static_cast<size_t>(Size) * static_cast<size_t>(Size);
            if (Entries.size() != expected) return false;
            return DomainMax.x > DomainMin.x && DomainMax.y > DomainMin.y && DomainMax.z > DomainMin.z;
        }
    };

    KITE_API bool ParseCubeLUTText(std::string_view text,
                                   ColorGradingLUTData& outLut,
                                   std::string* outError = nullptr);

    KITE_API bool LoadCubeLUTFile(const std::filesystem::path& path,
                                  ColorGradingLUTData& outLut,
                                  std::string* outError = nullptr);

    KITE_API ColorGradingLUTData CreateIdentityColorGradingLUT(uint32_t size = kCanonicalColorLUTSize);

    KITE_API glm::vec3 SampleColorGradingLUT(const ColorGradingLUTData& lut, const glm::vec3& rgb);

    KITE_API bool BakeColorGradingLUTToRGBA16F(const ColorGradingLUTData& lut,
                                               std::vector<uint16_t>& outHalfRGBA,
                                               uint32_t targetSize = kCanonicalColorLUTSize);

    KITE_API float ComputePhysicalCameraEV100(float apertureFNumber,
                                               float shutterSpeedSeconds,
                                               float iso);

    KITE_API float ComputePhysicalExposureMultiplier(float ev100,
                                                     float exposureCompensationEV = 0.0f);

    KITE_API float ComputeEV100FromExposureMultiplier(float exposureMultiplier);

    KITE_API void ComputeAutoExposureBoundsFromEV100(float minEV100,
                                                      float maxEV100,
                                                      float exposureCompensationEV,
                                                      float& outMinExposure,
                                                      float& outMaxExposure);

    // Exact IEC 61966-2-1 sRGB OETF (Linear -> sRGB [0, 1]) for CPU validation and grading reference
    inline float ExactLinearToSRGB(float linear) {
        const float c = std::clamp(std::isfinite(linear) ? linear : 0.0f, 0.0f, 1.0f);
        if (c <= 0.0031308f) {
            return c * 12.92f;
        }
        return 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
    }

    inline glm::vec3 ExactLinearToSRGB(const glm::vec3& linear) {
        return glm::vec3(
            ExactLinearToSRGB(linear.r),
            ExactLinearToSRGB(linear.g),
            ExactLinearToSRGB(linear.b));
    }

} // namespace Kite
