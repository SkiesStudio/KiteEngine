#pragma once
#include <Kite/Export.hpp>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    // Parsed ANSI/IES LM-63 Type C photometric candela table.
    struct IESProfileData {
        uint32_t VerticalCount = 0u;
        uint32_t HorizontalCount = 0u;
        uint32_t PhotometricType = 1u; // 1 = Type C, 2 = Type B, 3 = Type A
        float CandelaMultiplier = 1.0f;
        float PeakCandela = 0.0f;
        float TotalLumens = 0.0f;
        std::vector<float> VerticalAngles;    // Ascending degrees, typically [0, 180]
        std::vector<float> HorizontalAngles;  // Ascending degrees, [0, 360] (symmetric if <= 0 / 90 / 180)
        std::vector<float> CandelaValues;     // Row-major [h * VerticalCount + v], normalized in [0, 1]
    };

    KITE_API bool ParseIESProfileText(std::string_view text, IESProfileData& outProfile, std::string* outError = nullptr);
    KITE_API bool LoadIESProfileFile(const std::filesystem::path& path, IESProfileData& outProfile, std::string* outError = nullptr);

    // Evaluates normalized candela [0, 1] for polar vertical angle (deg [0, 180] from -Axis)
    // and horizontal azimuth (deg [0, 360]).
    KITE_API float SampleIESProfileNormalized(const IESProfileData& profile, float verticalDeg, float horizontalDeg);

    // Bakes normalized IES table to 16-bit float RGBA pixels (width x height, U = vertical/180, V = azimuth/360).
    KITE_API bool BakeIESProfileToRGBA16F(const IESProfileData& profile,
                                          uint32_t width,
                                          uint32_t height,
                                          std::vector<uint16_t>& outHalfRGBA);

} // namespace Kite
