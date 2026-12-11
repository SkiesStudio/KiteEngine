#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    struct HeightFromNormalOptions {
        bool InvertY = false;
        bool UseAOCorrelationAutoSign = true;
        float LowPercentile = 0.005f;
        float HighPercentile = 0.995f;
    };

    namespace HeightSynthesis {

        /// Solves periodic 2D Poisson integration of a tangent-space RGBA8 normal map into [0..255] linear height.
        bool GenerateHeightFieldFromNormalRGBA8(
            uint32_t width,
            uint32_t height,
            std::span<const uint8_t> normalRGBA,
            std::span<const uint8_t> optionalAoRGBA,
            uint32_t aoWidth,
            uint32_t aoHeight,
            std::vector<uint8_t>& outHeightLuma,
            std::string& outError,
            const HeightFromNormalOptions& options = {});

        /// Reads source normal (+ optional AO/ORM) from disk and writes an 8-bit grayscale RGBA PNG height map.
        bool SynthesizeHeightPngFromNormalFile(
            const std::filesystem::path& normalPath,
            const std::filesystem::path& optionalAoOrOrmPath,
            const std::filesystem::path& outHeightPngPath,
            uint32_t maxResolution,
            std::string& outError,
            const HeightFromNormalOptions& options = {});

        /// Packs a linear height map into the alpha channel of an ORM texture scaled [0..250] (leaving 255 as legacy sentinel).
        bool PackHeightIntoOrmAlphaPngFile(
            const std::filesystem::path& ormPath,
            const std::filesystem::path& heightOrNormalPath,
            bool heightIsNormalMap,
            const std::filesystem::path& outOrmPngPath,
            uint32_t maxResolution,
            std::string& outError,
            const HeightFromNormalOptions& options = {});

        /// Scans a material pack directory for JSON/glTF displacementScale and displacementBias hints.
        bool TryExtractJsonDisplacementHints(
            const std::filesystem::path& sourceDir,
            float& outDisplacementScale,
            float& outDisplacementBias,
            bool& outHasScale,
            bool& outHasBias);

    } // namespace HeightSynthesis

} // namespace Kite
