#pragma once
#include <Axle/UI/UITypes.hpp>
#include <Axle/DecodedImage.hpp>
#include <Axle/FontRasterizer.hpp>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Axle {

    struct GlyphMetrics {
        uint32_t  Codepoint = 0;
        float     AdvanceX  = 0.6f;                       // Normalized to 1.0 em
        glm::vec4 PlaneBounds{ 0.0f, 0.0f, 0.55f, 0.8f }; // Left, Bottom(Y-up), Right, Top(Y-up) relative to baseline (em)
        glm::vec4 AtlasBounds{ 0.0f, 0.0f, 1.0f, 1.0f };  // u0, v0, u1, v1 (normalized UV)
    };

    class UIFont {
    public:
        UIFont();
        ~UIFont() = default;

        void InitDefaultEmbeddedFont();
        bool LoadFromTTF(std::string_view vfsOrAssetPath, std::string* outError = nullptr);
        bool LoadFromTTFMemory(std::span<const uint8_t> ttfBytes, std::string_view sourceKey, std::string* outError = nullptr);
        bool LoadFromAxleFont(const std::string& filepath);
        bool SaveToAxleFont(const std::string& filepath) const;

        bool EnsureGlyphsForText(std::string_view utf8Text) const;

        const GlyphMetrics* GetGlyph(uint32_t codepoint) const;
        void SetGlyph(uint32_t codepoint, const GlyphMetrics& metrics);

        float GetKerning(uint32_t first, uint32_t second) const;
        void SetKerning(uint32_t first, uint32_t second, float amount);

        glm::vec2 MeasureText(std::string_view text, float fontSize) const;

        const ImageSourceData& GetAtlas() const { return m_Atlas; }
        uint32_t GetBindlessTextureIndex() const { return m_BindlessTextureIndex; }
        void SetBindlessTextureIndex(uint32_t idx) { m_BindlessTextureIndex = idx; m_Atlas = {}; }
        float GetLineHeight() const { return m_LineHeight; }
        void SetLineHeight(float lineHeight) { m_LineHeight = lineHeight; }
        float GetAscent() const { return m_Ascent; }
        void SetAscent(float ascent) { m_Ascent = ascent; }
        const std::string& GetSourceKey() const { return m_SourceKey; }

    private:
        void ApplyRasterizedData(const RasterizedFontData& data);

        mutable ImageSourceData m_Atlas;
        mutable float m_LineHeight = 1.15f;
        mutable float m_Ascent = 0.85f;
        uint32_t m_BindlessTextureIndex = 0;
        std::string m_SourceKey;
        std::vector<uint8_t> m_SourceBytes;
        mutable std::unordered_set<uint32_t> m_DynamicCodepoints;
        mutable std::unordered_set<uint32_t> m_UnsupportedCodepoints;
        mutable std::unordered_map<uint32_t, GlyphMetrics> m_Glyphs;
        mutable std::unordered_map<uint64_t, float> m_KerningMap;
    };

    /// @brief Thread-safe/reusable font resolution cache backing per-node Text FontPath assets.
    class UIFontCache {
    public:
        static std::shared_ptr<UIFont> ResolveFont(
            std::string_view fontPath,
            bool isOptional,
            std::string* outDiagnostic = nullptr,
            bool* outMissingRequired = nullptr
        );
        static void Clear();
    };

} // namespace Axle
