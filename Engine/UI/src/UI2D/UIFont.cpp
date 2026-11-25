#include <Axle/UI/UIFont.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Path.hpp>

#include <algorithm>
#include <fstream>
#include <mutex>
#include <sstream>

namespace Axle {

    namespace {

        uint64_t PackKernKey(uint32_t a, uint32_t b) noexcept {
            return (static_cast<uint64_t>(a) << 32) | static_cast<uint64_t>(b);
        }

        bool IsWhitespaceCodepoint(uint32_t cp) noexcept {
            return cp == ' ' || cp == '\t' || cp == 0x00A0u;
        }

        bool ParseFloatListBracket(std::string_view raw, glm::vec4& outVec) {
            const size_t open = raw.find('[');
            const size_t close = raw.rfind(']');
            if (open == std::string_view::npos || close == std::string_view::npos || close <= open) {
                return false;
            }
            std::string inner(raw.substr(open + 1, close - open - 1));
            std::replace(inner.begin(), inner.end(), ',', ' ');
            std::istringstream ss(inner);
            return static_cast<bool>(ss >> outVec.x >> outVec.y >> outVec.z >> outVec.w);
        }

    } // namespace

    UIFont::UIFont() {
        InitDefaultEmbeddedFont();
    }

    void UIFont::ApplyRasterizedData(const RasterizedFontData& data) {
        m_SourceKey = data.SourceKey;
        m_Atlas = data.Source;
        m_LineHeight = data.LineHeight;
        m_Ascent = data.Ascent;
        m_BindlessTextureIndex = 0;
        if (!data.FontBytes.empty()) {
            m_SourceBytes = data.FontBytes;
        }

        m_Glyphs.clear();
        m_Glyphs.reserve(data.Glyphs.size());
        for (const auto& [cp, gm] : data.Glyphs) {
            m_Glyphs[cp] = GlyphMetrics{
                .Codepoint = gm.Codepoint,
                .AdvanceX = gm.AdvanceX,
                .PlaneBounds = gm.PlaneBounds,
                .AtlasBounds = gm.AtlasBounds
            };
        }
        m_KerningMap = data.KerningMap;
    }

    void UIFont::InitDefaultEmbeddedFont() {
        m_Glyphs.clear();
        m_KerningMap.clear();
        m_DynamicCodepoints.clear();
        m_UnsupportedCodepoints.clear();
        m_SourceBytes.clear();

        if (const auto data = GetDefaultTrueTypeFontData()) {
            ApplyRasterizedData(*data);
            return;
        }

        m_LineHeight = 1.15f;
        m_Ascent = 0.85f;
        m_Glyphs[32] = GlyphMetrics{ .Codepoint = 32, .AdvanceX = 0.25f, .PlaneBounds = {}, .AtlasBounds = {} };
    }

    bool UIFont::LoadFromTTF(std::string_view vfsOrAssetPath, std::string* outError) {
        const auto data = RasterizeTrueTypeFromVFS(vfsOrAssetPath, {}, outError);
        if (!data) {
            return false;
        }
        m_DynamicCodepoints.clear();
        m_UnsupportedCodepoints.clear();
        ApplyRasterizedData(*data);
        return true;
    }

    bool UIFont::LoadFromTTFMemory(std::span<const uint8_t> ttfBytes, std::string_view sourceKey, std::string* outError) {
        const auto data = RasterizeTrueTypeFromMemory(ttfBytes, sourceKey, {}, outError);
        if (!data) {
            return false;
        }
        m_DynamicCodepoints.clear();
        m_UnsupportedCodepoints.clear();
        ApplyRasterizedData(*data);
        return true;
    }

    bool UIFont::EnsureGlyphsForText(std::string_view utf8Text) const {
        if (utf8Text.empty()) return true;

        std::vector<uint32_t> newlyRequested;
        bool hasMissingGlyph = false;
        size_t i = 0;
        while (i < utf8Text.size()) {
            const uint32_t cp = DecodeNextUTF8(utf8Text, i);
            if (cp < 32u || cp == '\r' || cp == '\n') continue;
            if (m_Glyphs.contains(cp) || m_UnsupportedCodepoints.contains(cp) || m_DynamicCodepoints.contains(cp)) {
                continue;
            }
            hasMissingGlyph = true;
            m_DynamicCodepoints.insert(cp);
            newlyRequested.push_back(cp);
        }

        if (!hasMissingGlyph || newlyRequested.empty()) {
            return true;
        }
        if (m_SourceBytes.empty()) {
            return false;
        }

        std::vector<uint32_t> allExtra(m_DynamicCodepoints.begin(), m_DynamicCodepoints.end());
        std::string err;
        const auto expanded = RasterizeTrueTypeFromMemory(m_SourceBytes, m_SourceKey, allExtra, &err);
        if (!expanded) return false;

        const_cast<UIFont*>(this)->ApplyRasterizedData(*expanded);
        for (uint32_t cp : newlyRequested) {
            if (!m_Glyphs.contains(cp)) {
                m_UnsupportedCodepoints.insert(cp);
            }
        }
        return true;
    }

    const GlyphMetrics* UIFont::GetGlyph(uint32_t codepoint) const {
        const auto it = m_Glyphs.find(codepoint);
        if (it != m_Glyphs.end()) {
            return &it->second;
        }
        return nullptr;
    }

    void UIFont::SetGlyph(uint32_t codepoint, const GlyphMetrics& metrics) {
        m_Glyphs[codepoint] = metrics;
    }

    float UIFont::GetKerning(uint32_t first, uint32_t second) const {
        const auto it = m_KerningMap.find(PackKernKey(first, second));
        if (it != m_KerningMap.end()) {
            return it->second;
        }
        return 0.0f;
    }

    void UIFont::SetKerning(uint32_t first, uint32_t second, float amount) {
        m_KerningMap[PackKernKey(first, second)] = amount;
    }

    glm::vec2 UIFont::MeasureText(std::string_view text, float fontSize) const {
        if (text.empty() || fontSize <= 0.0f) {
            return glm::vec2(0.0f);
        }

        EnsureGlyphsForText(text);

        float maxWidth = 0.0f;
        float currentLineWidth = 0.0f;
        int lineCount = 1;
        uint32_t prevCodepoint = 0;

        size_t idx = 0;
        while (idx < text.size()) {
            const uint32_t cp = DecodeNextUTF8(text, idx);
            if (cp == '\r') continue;
            if (cp == '\n') {
                maxWidth = std::max(maxWidth, currentLineWidth);
                currentLineWidth = 0.0f;
                ++lineCount;
                prevCodepoint = 0;
                continue;
            }

            const GlyphMetrics* glyph = GetGlyph(cp);
            if (!glyph) {
                glyph = IsWhitespaceCodepoint(cp) ? GetGlyph(' ') : GetGlyph('?');
                if (!glyph) continue;
            }

            const float kerning = prevCodepoint ? GetKerning(prevCodepoint, cp) : 0.0f;
            currentLineWidth += (glyph->AdvanceX + kerning) * fontSize;
            prevCodepoint = cp;
        }

        maxWidth = std::max(maxWidth, currentLineWidth);
        const float totalHeight = static_cast<float>(lineCount) * fontSize * m_LineHeight;
        return glm::vec2(maxWidth, totalHeight);
    }

    bool UIFont::SaveToAxleFont(const std::string& filepath) const {
        std::ostringstream out;
        out << "# Axle MSDF Font Asset File\n";
        out << "LineHeight: " << m_LineHeight << "\n";
        out << "Ascent: " << m_Ascent << "\n";
        out << "TextureIndex: " << m_BindlessTextureIndex << "\n";
        out << "GlyphCount: " << m_Glyphs.size() << "\n";
        out << "Glyphs:\n";

        for (const auto& [cp, g] : m_Glyphs) {
            out << "  - Codepoint: " << cp << "\n";
            out << "    AdvanceX: " << g.AdvanceX << "\n";
            out << "    PlaneBounds: [" << g.PlaneBounds.x << ", " << g.PlaneBounds.y << ", " << g.PlaneBounds.z << ", " << g.PlaneBounds.w << "]\n";
            out << "    AtlasBounds: [" << g.AtlasBounds.x << ", " << g.AtlasBounds.y << ", " << g.AtlasBounds.z << ", " << g.AtlasBounds.w << "]\n";
        }
        return FileSystem::WriteTextFile(PathFromUtf8(filepath), out.str());
    }

    bool UIFont::LoadFromAxleFont(const std::string& filepath) {
        const auto resolved = FileSystem::ResolveAssetPath(PathFromUtf8(filepath));
        std::string content = FileSystem::ReadTextFile(resolved);
        if (content.empty()) {
            content = FileSystem::ReadTextFile(PathFromUtf8(filepath));
        }
        if (content.empty()) {
            std::ifstream in(filepath);
            if (!in.is_open()) return false;
            std::ostringstream ss;
            ss << in.rdbuf();
            content = ss.str();
        }
        if (content.empty()) return false;

        m_SourceBytes.clear();
        m_Glyphs.clear();
        std::istringstream in(content);
        std::string line;
        uint32_t currentCodepoint = 0;
        GlyphMetrics currentGlyph{};
        bool inGlyph = false;

        auto trim = [](std::string s) {
            const size_t first = s.find_first_not_of(" \t\r\n");
            if (first == std::string::npos) return std::string{};
            const size_t last = s.find_last_not_of(" \t\r\n");
            return s.substr(first, last - first + 1);
        };

        while (std::getline(in, line)) {
            line = trim(line);
            if (line.empty() || line[0] == '#') continue;

            if (line.rfind("LineHeight:", 0) == 0) {
                m_LineHeight = std::stof(trim(line.substr(11)));
            } else if (line.rfind("Ascent:", 0) == 0) {
                m_Ascent = std::stof(trim(line.substr(7)));
            } else if (line.rfind("TextureIndex:", 0) == 0) {
                m_BindlessTextureIndex = static_cast<uint32_t>(std::stoul(trim(line.substr(13))));
            } else if (line.rfind("- Codepoint:", 0) == 0) {
                if (inGlyph && currentCodepoint > 0) {
                    m_Glyphs[currentCodepoint] = currentGlyph;
                }
                currentCodepoint = static_cast<uint32_t>(std::stoul(trim(line.substr(12))));
                currentGlyph = GlyphMetrics{ .Codepoint = currentCodepoint };
                inGlyph = true;
            } else if (line.rfind("AdvanceX:", 0) == 0 && inGlyph) {
                currentGlyph.AdvanceX = std::stof(trim(line.substr(9)));
            } else if (line.rfind("PlaneBounds:", 0) == 0 && inGlyph) {
                ParseFloatListBracket(line.substr(12), currentGlyph.PlaneBounds);
            } else if (line.rfind("AtlasBounds:", 0) == 0 && inGlyph) {
                ParseFloatListBracket(line.substr(12), currentGlyph.AtlasBounds);
            }
        }

        if (inGlyph && currentCodepoint > 0) {
            m_Glyphs[currentCodepoint] = currentGlyph;
        }
        m_SourceKey = "axlefont:" + filepath;
        return !m_Glyphs.empty();
    }

    namespace {
        struct FontCacheState {
            std::mutex Mutex;
            std::shared_ptr<UIFont> DefaultFont;
            struct Entry {
                uint64_t AssetRevision = 0;
                std::shared_ptr<UIFont> Font;
                std::string Error;
            };
            std::unordered_map<std::string, Entry> Entries;
        };

        FontCacheState& GetFontCacheState() {
            static FontCacheState state;
            return state;
        }
    } // namespace

    std::shared_ptr<UIFont> UIFontCache::ResolveFont(
        std::string_view fontPath,
        bool isOptional,
        std::string* outDiagnostic,
        bool* outMissingRequired
    ) {
        if (outMissingRequired) *outMissingRequired = false;
        auto& state = GetFontCacheState();
        std::lock_guard<std::mutex> lock(state.Mutex);

        if (fontPath.empty()) {
            if (!state.DefaultFont) {
                state.DefaultFont = std::make_shared<UIFont>();
            }
            return state.DefaultFont;
        }

        const auto relPath = PathFromUtf8(fontPath);
        const auto resolved = FileSystem::ResolveAssetPath(relPath);
        const uint64_t writeRev = FileSystem::GetPathWriteRevision(resolved) ^ FileSystem::GetContentRevision();
        const std::string key = PathToUtf8(resolved.lexically_normal());

        auto it = state.Entries.find(key);
        if (it != state.Entries.end() && it->second.AssetRevision == writeRev) {
            if (!it->second.Font) {
                if (outDiagnostic) *outDiagnostic = it->second.Error;
                if (outMissingRequired) *outMissingRequired = !isOptional;
            }
            return it->second.Font;
        }

        auto font = std::make_shared<UIFont>();
        std::string err;
        if (!font->LoadFromTTF(fontPath, &err)) {
            state.Entries[key] = FontCacheState::Entry{ writeRev, nullptr, err };
            if (outDiagnostic) *outDiagnostic = err;
            if (outMissingRequired) *outMissingRequired = !isOptional;
            return nullptr;
        }

        state.Entries[key] = FontCacheState::Entry{ writeRev, font, {} };
        return font;
    }

    void UIFontCache::Clear() {
        auto& state = GetFontCacheState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        state.Entries.clear();
        state.DefaultFont.reset();
    }

} // namespace Axle
