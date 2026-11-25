#pragma once
#include <Axle/DecodedImage.hpp>
#include <glm/glm.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Axle {

    struct RasterizedGlyphMetrics {
        uint32_t Codepoint = 0;
        float AdvanceX = 0.0f;           // Normalized to 1.0 em
        float LeftSideBearing = 0.0f;    // Normalized to 1.0 em
        glm::vec4 PlaneBounds{ 0.0f };   // Left, Bottom(Y-up), Right, Top(Y-up) relative to baseline (1.0 em)
        glm::vec4 AtlasBounds{ 0.0f };   // u0, v0, u1, v1 normalized UV
    };

    struct RasterizedFontData {
        std::string SourceKey;
        ImageSourceData Source;          // Straight-alpha RGBA8 coverage atlas (255, 255, 255, alpha)
        float LineHeight = 1.15f;        // Normalized to 1.0 em
        float Ascent = 0.85f;            // Baseline offset from line top normalized to 1.0 em
        std::vector<uint8_t> FontBytes;  // Retained TTF/OTF bytes for dynamic glyph expansion
        std::unordered_map<uint32_t, RasterizedGlyphMetrics> Glyphs;
        std::unordered_map<uint64_t, float> KerningMap;
    };

    struct RasterizedFontAtlas {
        ImageSourceData Source;
        std::array<std::array<float, 4>, 96> GlyphUV{};
    };

    /// @brief Decodes the next UTF-8 codepoint starting at index; replaces malformed bytes with U+FFFD.
    uint32_t DecodeNextUTF8(std::string_view text, size_t& index) noexcept;

    /// @brief Rasterizes a TTF/OTF memory buffer into a packed RGBA8 atlas and normalized glyph/kerning table.
    std::shared_ptr<const RasterizedFontData> RasterizeTrueTypeFromMemory(
        std::span<const uint8_t> ttfBytes,
        std::string_view sourceKey,
        std::span<const uint32_t> extraCodepoints = {},
        std::string* outError = nullptr
    );

    /// @brief Loads TTF/OTF bytes through VFS/FileSystem::ReadBinaryFile and rasterizes cross-platform.
    std::shared_ptr<const RasterizedFontData> RasterizeTrueTypeFromVFS(
        std::string_view fontPath,
        std::span<const uint32_t> extraCodepoints = {},
        std::string* outError = nullptr
    );

    /// @brief Returns cached default bundled TrueType font (Resources/Fonts/Roboto-Medium.ttf).
    std::shared_ptr<const RasterizedFontData> GetDefaultTrueTypeFontData();

    /// @brief Returns ASCII UV compatibility view backed by the bundled TrueType Roboto-Medium atlas.
    std::shared_ptr<const RasterizedFontAtlas> GetDefaultFontAtlas();

} // namespace Axle
