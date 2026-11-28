#include <Axle/FontRasterizer.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Path.hpp>
#include "EmbeddedRobotoFont.hpp"

#define STB_RECT_PACK_IMPLEMENTATION
#include <stb_rect_pack.h>

#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <unordered_set>

namespace Axle {

    namespace {

        constexpr float kBakePixelHeight = 48.0f;

        uint64_t PackKerningKey(uint32_t first, uint32_t second) noexcept {
            return (static_cast<uint64_t>(first) << 32) | static_cast<uint64_t>(second);
        }

        void AppendDefaultCodepoints(std::vector<uint32_t>& out) {
            out.reserve(512);
            for (uint32_t cp = 32; cp <= 126; ++cp) out.push_back(cp);
            for (uint32_t cp = 0x00A0; cp <= 0x00FF; ++cp) out.push_back(cp);
            // Common Latin Extended-A/B + Vietnamese precomposed forms & UI punctuation
            for (uint32_t cp = 0x0102; cp <= 0x01B0; ++cp) out.push_back(cp);
            for (uint32_t cp = 0x1EA0; cp <= 0x1EF9; ++cp) out.push_back(cp);
            for (uint32_t cp : { 0x2013u, 0x2014u, 0x2018u, 0x2019u, 0x201Cu, 0x201Du, 0x2022u, 0x2026u, 0xFFFDu }) {
                out.push_back(cp);
            }
        }

        bool IsWhitespaceOnlyCodepoint(uint32_t cp) noexcept {
            return cp == ' ' || cp == '\t' || cp == 0x00A0u;
        }

        std::vector<uint8_t> LoadBundledRobotoBytes(std::string& outSourceKey) {
            const std::string_view candidates[] = {
                "Resources/Fonts/Roboto-Medium.ttf",
                "fonts/Roboto-Medium.ttf",
                "Engine/Resources/Fonts/Roboto-Medium.ttf"
            };
            for (std::string_view candidate : candidates) {
                const auto relPath = PathFromUtf8(candidate);
                const auto resolved = FileSystem::ResolveAssetPath(relPath);
                if (!resolved.empty() && FileSystem::Exists(resolved)) {
                    auto bytes = FileSystem::ReadBinaryFile(resolved);
                    if (!bytes.empty()) {
                        outSourceKey = "vfs-font:" + std::string(candidate);
                        return bytes;
                    }
                }
                if (FileSystem::Exists(relPath)) {
                    auto bytes = FileSystem::ReadBinaryFile(relPath);
                    if (!bytes.empty()) {
                        outSourceKey = "vfs-font:" + std::string(candidate);
                        return bytes;
                    }
                }
            }
            outSourceKey = "builtin-ttf:Roboto-Medium.ttf";
            return std::vector<uint8_t>(
                std::begin(Detail::kEmbeddedRobotoMediumTTF),
                std::end(Detail::kEmbeddedRobotoMediumTTF));
        }

    } // namespace

    uint32_t DecodeNextUTF8(std::string_view text, size_t& index) noexcept {
        if (index >= text.size()) return 0;
        const uint8_t b0 = static_cast<uint8_t>(text[index]);
        if (b0 < 0x80u) {
            ++index;
            return b0;
        }

        auto isCont = [](uint8_t b) noexcept { return (b & 0xC0u) == 0x80u; };

        if ((b0 & 0xE0u) == 0xC0u && index + 1 < text.size()) {
            const uint8_t b1 = static_cast<uint8_t>(text[index + 1]);
            if (isCont(b1) && b0 >= 0xC2u) {
                index += 2;
                return (static_cast<uint32_t>(b0 & 0x1Fu) << 6) | static_cast<uint32_t>(b1 & 0x3Fu);
            }
        } else if ((b0 & 0xF0u) == 0xE0u && index + 2 < text.size()) {
            const uint8_t b1 = static_cast<uint8_t>(text[index + 1]);
            const uint8_t b2 = static_cast<uint8_t>(text[index + 2]);
            if (isCont(b1) && isCont(b2)) {
                const uint32_t cp = (static_cast<uint32_t>(b0 & 0x0Fu) << 12) |
                                    (static_cast<uint32_t>(b1 & 0x3Fu) << 6) |
                                    static_cast<uint32_t>(b2 & 0x3Fu);
                if (cp >= 0x800u && !(cp >= 0xD800u && cp <= 0xDFFFu)) {
                    index += 3;
                    return cp;
                }
            }
        } else if ((b0 & 0xF8u) == 0xF0u && index + 3 < text.size()) {
            const uint8_t b1 = static_cast<uint8_t>(text[index + 1]);
            const uint8_t b2 = static_cast<uint8_t>(text[index + 2]);
            const uint8_t b3 = static_cast<uint8_t>(text[index + 3]);
            if (isCont(b1) && isCont(b2) && isCont(b3)) {
                const uint32_t cp = (static_cast<uint32_t>(b0 & 0x07u) << 18) |
                                    (static_cast<uint32_t>(b1 & 0x3Fu) << 12) |
                                    (static_cast<uint32_t>(b2 & 0x3Fu) << 6) |
                                    static_cast<uint32_t>(b3 & 0x3Fu);
                if (cp >= 0x10000u && cp <= 0x10FFFFu) {
                    index += 4;
                    return cp;
                }
            }
        }

        ++index;
        return 0xFFFDu;
    }

    std::shared_ptr<const RasterizedFontData> RasterizeTrueTypeFromMemory(
        std::span<const uint8_t> ttfBytes,
        std::string_view sourceKey,
        std::span<const uint32_t> extraCodepoints,
        std::string* outError
    ) {
        if (ttfBytes.empty()) {
            if (outError) *outError = "Font binary buffer is empty";
            return nullptr;
        }

        const int offset = stbtt_GetFontOffsetForIndex(ttfBytes.data(), 0);
        if (offset < 0) {
            if (outError) *outError = "Invalid TTF/OTF font header";
            return nullptr;
        }

        stbtt_fontinfo fontInfo{};
        if (!stbtt_InitFont(&fontInfo, ttfBytes.data(), offset)) {
            if (outError) *outError = "stbtt_InitFont failed to parse TrueType/OpenType tables";
            return nullptr;
        }

        int ascent = 0, descent = 0, lineGap = 0;
        stbtt_GetFontVMetrics(&fontInfo, &ascent, &descent, &lineGap);
        const int fontHeightSpan = std::max(1, ascent - descent);
        const float pixelScale = stbtt_ScaleForPixelHeight(&fontInfo, kBakePixelHeight);

        std::vector<uint32_t> candidateCodepoints;
        AppendDefaultCodepoints(candidateCodepoints);
        candidateCodepoints.insert(candidateCodepoints.end(), extraCodepoints.begin(), extraCodepoints.end());

        std::unordered_set<uint32_t> uniqueSet;
        std::vector<uint32_t> codepoints;
        codepoints.reserve(candidateCodepoints.size());
        for (uint32_t cp : candidateCodepoints) {
            if (cp < 32u) continue;
            if (!uniqueSet.insert(cp).second) continue;
            if (cp != ' ' && cp != '?' && stbtt_FindGlyphIndex(&fontInfo, static_cast<int>(cp)) == 0) {
                continue;
            }
            codepoints.push_back(cp);
        }

        struct PendingGlyphBitmap {
            uint32_t Codepoint = 0;
            int GlyphIndex = 0;
            int Advance = 0;
            int LeftBearing = 0;
            int X0 = 0, Y0 = 0, X1 = 0, Y1 = 0;
            int Width = 0, Height = 0;
            std::vector<uint8_t> Alpha;
        };

        std::vector<PendingGlyphBitmap> pending;
        pending.reserve(codepoints.size());

        for (uint32_t cp : codepoints) {
            PendingGlyphBitmap g;
            g.Codepoint = cp;
            g.GlyphIndex = stbtt_FindGlyphIndex(&fontInfo, static_cast<int>(cp));
            stbtt_GetGlyphHMetrics(&fontInfo, g.GlyphIndex, &g.Advance, &g.LeftBearing);

            if (!IsWhitespaceOnlyCodepoint(cp) && g.GlyphIndex != 0) {
                stbtt_GetGlyphBitmapBox(&fontInfo, g.GlyphIndex, pixelScale, pixelScale, &g.X0, &g.Y0, &g.X1, &g.Y1);
                g.Width = std::max(0, g.X1 - g.X0);
                g.Height = std::max(0, g.Y1 - g.Y0);
                if (g.Width > 0 && g.Height > 0) {
                    g.Alpha.resize(static_cast<size_t>(g.Width) * static_cast<size_t>(g.Height), 0);
                    stbtt_MakeGlyphBitmap(&fontInfo, g.Alpha.data(), g.Width, g.Height, g.Width, pixelScale, pixelScale, g.GlyphIndex);
                }
            }
            pending.push_back(std::move(g));
        }

        // Pack non-empty glyph bitmaps using stb_rect_pack with 1px gutter
        std::vector<stbrp_rect> packRects;
        std::vector<size_t> packedToPendingIdx;
        packRects.reserve(pending.size());
        packedToPendingIdx.reserve(pending.size());
        for (size_t i = 0; i < pending.size(); ++i) {
            if (pending[i].Width > 0 && pending[i].Height > 0) {
                stbrp_rect r{};
                r.id = static_cast<int>(packedToPendingIdx.size());
                r.w = static_cast<stbrp_coord>(pending[i].Width + 2);
                r.h = static_cast<stbrp_coord>(pending[i].Height + 2);
                packRects.push_back(r);
                packedToPendingIdx.push_back(i);
            }
        }

        int atlasWidth = 512;
        int atlasHeight = 512;
        bool packedAll = false;
        for (int side : { 512, 1024, 2048 }) {
            atlasWidth = side;
            atlasHeight = side;
            if (packRects.empty()) {
                packedAll = true;
                break;
            }
            stbrp_context rpCtx{};
            std::vector<stbrp_node> nodes(static_cast<size_t>(atlasWidth));
            stbrp_init_target(&rpCtx, atlasWidth, atlasHeight, nodes.data(), static_cast<int>(nodes.size()));
            if (stbrp_pack_rects(&rpCtx, packRects.data(), static_cast<int>(packRects.size())) != 0) {
                packedAll = true;
                break;
            }
        }
        if (!packedAll) {
            if (outError) *outError = "Font glyphs exceed 2048x2048 atlas capacity";
            return nullptr;
        }

        auto image = std::make_shared<DecodedImage>();
        image->Mips.push_back({
            static_cast<uint32_t>(atlasWidth),
            static_cast<uint32_t>(atlasHeight),
            std::vector<uint8_t>(static_cast<size_t>(atlasWidth) * static_cast<size_t>(atlasHeight) * 4u, 0u)
        });
        auto& pixels = image->Mips[0].Pixels;

        auto fontData = std::make_shared<RasterizedFontData>();
        fontData->SourceKey = sourceKey.empty() ? "font:memory" : std::string(sourceKey);
        fontData->Ascent = static_cast<float>(ascent) / static_cast<float>(fontHeightSpan);
        fontData->LineHeight = std::max(1.0f, static_cast<float>(ascent - descent + lineGap) / static_cast<float>(fontHeightSpan));
        fontData->FontBytes.assign(ttfBytes.begin(), ttfBytes.end());

        // Populate zero-bitmap glyphs (whitespace etc.)
        for (const auto& p : pending) {
            RasterizedGlyphMetrics gm;
            gm.Codepoint = p.Codepoint;
            gm.AdvanceX = (static_cast<float>(p.Advance) * pixelScale) / kBakePixelHeight;
            gm.LeftSideBearing = (static_cast<float>(p.LeftBearing) * pixelScale) / kBakePixelHeight;
            if (p.Width > 0 && p.Height > 0) {
                gm.PlaneBounds = {
                    static_cast<float>(p.X0) / kBakePixelHeight,
                    -static_cast<float>(p.Y1) / kBakePixelHeight,
                    static_cast<float>(p.X1) / kBakePixelHeight,
                    -static_cast<float>(p.Y0) / kBakePixelHeight
                };
            }
            fontData->Glyphs[p.Codepoint] = gm;
        }

        // Blit packed alpha bitmaps into straight-alpha RGBA8 [255, 255, 255, alpha]
        for (size_t ri = 0; ri < packRects.size(); ++ri) {
            const stbrp_rect& r = packRects[ri];
            const PendingGlyphBitmap& p = pending[packedToPendingIdx[ri]];
            if (!r.was_packed || p.Alpha.empty()) continue;

            const int dstX = r.x + 1;
            const int dstY = r.y + 1;
            for (int row = 0; row < p.Height; ++row) {
                for (int col = 0; col < p.Width; ++col) {
                    const uint8_t a = p.Alpha[static_cast<size_t>(row) * static_cast<size_t>(p.Width) + static_cast<size_t>(col)];
                    const size_t outIdx = (static_cast<size_t>(dstY + row) * static_cast<size_t>(atlasWidth) +
                                           static_cast<size_t>(dstX + col)) * 4u;
                    pixels[outIdx + 0] = 255;
                    pixels[outIdx + 1] = 255;
                    pixels[outIdx + 2] = 255;
                    pixels[outIdx + 3] = a;
                }
            }

            fontData->Glyphs[p.Codepoint].AtlasBounds = {
                static_cast<float>(dstX) / static_cast<float>(atlasWidth),
                static_cast<float>(dstY) / static_cast<float>(atlasHeight),
                static_cast<float>(dstX + p.Width) / static_cast<float>(atlasWidth),
                static_cast<float>(dstY + p.Height) / static_cast<float>(atlasHeight)
            };
        }

        // Populate kerning table across ASCII + loaded pairs present in font tables
        if (fontInfo.kern != 0 || fontInfo.gpos != 0) {
            std::vector<size_t> asciiIndices;
            for (size_t i = 0; i < pending.size(); ++i) {
                if (pending[i].Codepoint <= 255u && pending[i].GlyphIndex != 0) {
                    asciiIndices.push_back(i);
                }
            }
            for (size_t ia : asciiIndices) {
                for (size_t ib : asciiIndices) {
                    const int kern = stbtt_GetGlyphKernAdvance(&fontInfo, pending[ia].GlyphIndex, pending[ib].GlyphIndex);
                    if (kern != 0) {
                        fontData->KerningMap[PackKerningKey(pending[ia].Codepoint, pending[ib].Codepoint)] =
                            (static_cast<float>(kern) * pixelScale) / kBakePixelHeight;
                    }
                }
            }
        }

        fontData->Source.SourceKey = fontData->SourceKey;
        fontData->Source.RequestKey = fontData->SourceKey;
        fontData->Source.Revision = ImageContentRevision(pixels);
        fontData->Source.Image = std::move(image);
        return fontData;
    }

    std::shared_ptr<const RasterizedFontData> RasterizeTrueTypeFromVFS(
        std::string_view fontPath,
        std::span<const uint32_t> extraCodepoints,
        std::string* outError
    ) {
        if (fontPath.empty()) {
            if (outError) *outError = "Font path is empty";
            return nullptr;
        }

        const auto relPath = PathFromUtf8(fontPath);
        const auto resolvedPath = FileSystem::ResolveAssetPath(relPath);
        std::vector<uint8_t> bytes;
        if (!resolvedPath.empty() && FileSystem::Exists(resolvedPath)) {
            bytes = FileSystem::ReadBinaryFile(resolvedPath);
        }
        if (bytes.empty() && FileSystem::Exists(relPath)) {
            bytes = FileSystem::ReadBinaryFile(relPath);
        }
        if (bytes.empty()) {
            if (outError) *outError = "Font asset not found or unreadable in VFS/filesystem: " + std::string(fontPath);
            return nullptr;
        }

        const std::string key = "font:" + std::string(fontPath);
        return RasterizeTrueTypeFromMemory(bytes, key, extraCodepoints, outError);
    }

    std::shared_ptr<const RasterizedFontData> GetDefaultTrueTypeFontData() {
        static const auto cached = []() -> std::shared_ptr<const RasterizedFontData> {
            std::string sourceKey;
            const std::vector<uint8_t> bytes = LoadBundledRobotoBytes(sourceKey);
            std::string err;
            return RasterizeTrueTypeFromMemory(bytes, sourceKey, {}, &err);
        }();
        return cached;
    }

    std::shared_ptr<const RasterizedFontAtlas> GetDefaultFontAtlas() {
        static const auto cached = []() -> std::shared_ptr<const RasterizedFontAtlas> {
            const auto ttf = GetDefaultTrueTypeFontData();
            if (!ttf || !ttf->Source.Image) return nullptr;
            auto atlas = std::make_shared<RasterizedFontAtlas>();
            atlas->Source = ttf->Source;
            for (uint32_t cp = 32; cp <= 126; ++cp) {
                const auto it = ttf->Glyphs.find(cp);
                if (it != ttf->Glyphs.end()) {
                    const auto& ab = it->second.AtlasBounds;
                    atlas->GlyphUV[cp - 32] = { ab.x, ab.y, ab.z, ab.w };
                }
            }
            return atlas;
        }();
        return cached;
    }

} // namespace Axle
