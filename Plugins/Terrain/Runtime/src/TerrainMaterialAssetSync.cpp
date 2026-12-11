#include <KiteTerrain/TerrainMaterialAssetSync.hpp>
#include <KiteTerrain/NativeTerrain.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace KiteTerrain {
namespace {

std::string ToLowerAscii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::string TrimCopy(std::string_view sv) {
    std::size_t first = 0u;
    while (first < sv.size() && std::isspace(static_cast<unsigned char>(sv[first]))) ++first;
    std::size_t last = sv.size();
    while (last > first && std::isspace(static_cast<unsigned char>(sv[last - 1u]))) --last;
    return std::string(sv.substr(first, last - first));
}

std::string NormalizeSlashes(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) {
        if (c == '\\') c = '/';
    }
    return out;
}

bool EndsWithInsensitive(std::string_view text, std::string_view suffix) {
    if (text.size() < suffix.size()) return false;
    return ToLowerAscii(text.substr(text.size() - suffix.size())) == ToLowerAscii(suffix);
}

bool IsSafeRelativeVfsPath(std::string_view path) {
    if (path.empty() || path.front() == '/') return false;
    if (path.find(':') != std::string_view::npos) return false;
    std::size_t start = 0u;
    while (start <= path.size()) {
        std::size_t slash = path.find('/', start);
        if (slash == std::string_view::npos) slash = path.size();
        const std::string_view seg = path.substr(start, slash - start);
        if (seg == "..") return false;
        if (slash == path.size()) break;
        start = slash + 1u;
    }
    return true;
}

std::string SanitizeIdentifier(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if (std::isalnum(c) || c == '_' || c == '-') {
            out.push_back(static_cast<char>(c));
        } else if (!out.empty() && out.back() != '_') {
            out.push_back('_');
        }
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out.empty() ? std::string("TerrainMaterial") : out;
}

std::string UnescapeQuotedValue(std::string_view raw) {
    std::string trimmed = TrimCopy(raw);
    if (trimmed.size() < 2u || trimmed.front() != '"' || trimmed.back() != '"') {
        return trimmed;
    }
    std::string out;
    out.reserve(trimmed.size() - 2u);
    for (std::size_t i = 1u; i + 1u < trimmed.size(); ++i) {
        const char ch = trimmed[i];
        if (ch == '\\' && i + 2u < trimmed.size()) {
            const char nxt = trimmed[++i];
            switch (nxt) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                default: out.push_back(nxt); break;
            }
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

bool ParseBoolValue(std::string_view raw, bool fallback) {
    const std::string low = ToLowerAscii(TrimCopy(raw));
    if (low == "true" || low == "1") return true;
    if (low == "false" || low == "0") return false;
    return fallback;
}

bool ParseFloatValue(std::string_view raw, float& outVal) {
    const std::string trimmed = TrimCopy(raw);
    if (trimmed.empty()) return false;
    char* endPtr = nullptr;
    const float val = std::strtof(trimmed.c_str(), &endPtr);
    if (endPtr == trimmed.c_str() || !std::isfinite(val)) return false;
    outVal = val;
    return true;
}

std::vector<float> ParseFloatListValue(std::string_view raw) {
    std::vector<float> vals;
    std::string s = TrimCopy(raw);
    if (!s.empty() && (s.front() == '[' || s.front() == '(')) s.erase(s.begin());
    if (!s.empty() && (s.back() == ']' || s.back() == ')')) s.pop_back();
    std::size_t start = 0u;
    while (start <= s.size()) {
        std::size_t sep = s.find(',', start);
        if (sep == std::string::npos) sep = s.size();
        float v = 0.0f;
        if (ParseFloatValue(std::string_view(s).substr(start, sep - start), v)) {
            vals.push_back(v);
        }
        if (sep == s.size()) break;
        start = sep + 1u;
    }
    return vals;
}

std::uint32_t ParseReliefModeStr(std::string_view raw) {
    const std::string low = ToLowerAscii(UnescapeQuotedValue(raw));
    if (low == "parallaxocclusion" || low == "parallax" || low == "pom" || low == "1") return 1u;
    if (low == "nanitetessellation" || low == "tessellation" || low == "displacement" || low == "2") return 2u;
    if (low == "auto" || low == "3") return 3u;
    return 0u;
}

std::string StripLineCommentRespectingQuotes(std::string_view line) {
    std::string trimmed = TrimCopy(line);
    if (trimmed.empty() || trimmed.front() == '#') return {};
    bool inQuotes = false;
    for (std::size_t i = 0u; i < trimmed.size(); ++i) {
        const char ch = trimmed[i];
        if (ch == '"' && (i == 0u || trimmed[i - 1u] != '\\')) {
            inQuotes = !inQuotes;
        } else if (!inQuotes && ch == '/' && i + 1u < trimmed.size() && trimmed[i + 1u] == '/') {
            return TrimCopy(std::string_view(trimmed).substr(0u, i));
        }
    }
    return trimmed;
}

void MixHashBytes(std::uint64_t& h, const void* ptr, std::size_t count) noexcept {
    const auto* b = static_cast<const std::uint8_t*>(ptr);
    for (std::size_t i = 0u; i < count; ++i) {
        h ^= b[i];
        h *= 1099511628211ull;
    }
}

bool ReadVfsBytes(const Kite::SDK::AssetIOService* assetIO,
                  std::uint64_t owner,
                  const std::string& path,
                  std::vector<std::uint8_t>& outBytes) {
    outBytes.clear();
    if (!assetIO || !assetIO->ReadVfsBinary || owner == 0u || path.empty()) return false;
    return assetIO->ReadVfsBinary(
               assetIO->User, owner, path.c_str(),
               [](void* u, const void* ptr, std::uint64_t sz) -> bool {
                   auto* dst = static_cast<std::vector<std::uint8_t>*>(u);
                   if (sz > 0ull && ptr) {
                       const auto* b = static_cast<const std::uint8_t*>(ptr);
                       dst->assign(b, b + sz);
                   }
                   return true;
               },
               &outBytes) == Kite::SDK::AssetIOStatus::Ok;
}

struct DecodedImageBuffer {
    std::uint32_t Width = 0u;
    std::uint32_t Height = 0u;
    std::uint32_t Channels = 0u;
    std::vector<std::uint16_t> Pixels;
    bool Valid() const noexcept { return Width > 0u && Height > 0u && Channels >= 4u && !Pixels.empty(); }
};

bool ReadVfsImageRgba16(const Kite::SDK::AssetIOService* assetIO,
                        std::uint64_t owner,
                        const std::string& path,
                        DecodedImageBuffer& outImg) {
    outImg = {};
    std::vector<std::uint8_t> encoded;
    if (!ReadVfsBytes(assetIO, owner, path, encoded) || encoded.empty()) return false;
    if (!assetIO || !assetIO->DecodeImage16) return false;
    const auto st = assetIO->DecodeImage16(
        assetIO->User, owner, encoded.data(), encoded.size(), 4u,
        [](void* u, std::uint32_t w, std::uint32_t h, std::uint32_t ch,
           const std::uint16_t* px, std::uint64_t count) -> bool {
            auto* dst = static_cast<DecodedImageBuffer*>(u);
            if (!px || w == 0u || h == 0u || ch < 4u || count < static_cast<std::uint64_t>(w) * h * ch) {
                return false;
            }
            dst->Width = w;
            dst->Height = h;
            dst->Channels = ch;
            dst->Pixels.assign(px, px + static_cast<std::size_t>(w) * h * ch);
            return true;
        },
        &outImg);
    return st == Kite::SDK::AssetIOStatus::Ok && outImg.Valid();
}

std::uint16_t SampleChannelBilinearU16(const DecodedImageBuffer& img,
                                       std::uint32_t x,
                                       std::uint32_t y,
                                       std::uint32_t dstW,
                                       std::uint32_t dstH,
                                       std::uint32_t channel) noexcept {
    if (!img.Valid()) return 0u;
    if (img.Width == dstW && img.Height == dstH) {
        const std::size_t idx = (static_cast<std::size_t>(y) * img.Width + x) * img.Channels + channel;
        return img.Pixels[idx];
    }
    const float u = (dstW > 1u) ? (static_cast<float>(x) / static_cast<float>(dstW - 1u)) : 0.0f;
    const float v = (dstH > 1u) ? (static_cast<float>(y) / static_cast<float>(dstH - 1u)) : 0.0f;
    const float fx = u * static_cast<float>(img.Width > 1u ? img.Width - 1u : 0u);
    const float fy = v * static_cast<float>(img.Height > 1u ? img.Height - 1u : 0u);
    const std::uint32_t x0 = std::min(static_cast<std::uint32_t>(fx), img.Width - 1u);
    const std::uint32_t y0 = std::min(static_cast<std::uint32_t>(fy), img.Height - 1u);
    const std::uint32_t x1 = std::min(x0 + 1u, img.Width - 1u);
    const std::uint32_t y1 = std::min(y0 + 1u, img.Height - 1u);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    const auto pxAt = [&](std::uint32_t px, std::uint32_t py) -> float {
        return static_cast<float>(img.Pixels[(static_cast<std::size_t>(py) * img.Width + px) * img.Channels + channel]);
    };
    const float r0 = pxAt(x0, y0) + (pxAt(x1, y0) - pxAt(x0, y0)) * tx;
    const float r1 = pxAt(x0, y1) + (pxAt(x1, y1) - pxAt(x0, y1)) * tx;
    return static_cast<std::uint16_t>(std::clamp(std::lround(r0 + (r1 - r0) * ty), 0l, 65535l));
}

struct ParsedMaterialState {
    std::string Name;
    std::string TextureMode;
    std::string AlbedoMap;
    std::string NormalMap;
    std::string OrmMap;
    std::string HeightMap;
    std::string DetailNormalMap;
    std::string RoughnessMap;
    std::string MetallicMap;
    std::string OcclusionMap;

    bool HasUseAlbedo = false, UseAlbedo = true;
    bool HasUseNormal = false, UseNormal = true;
    bool HasUseOrm = false, UseOrm = true;
    bool HasUseHeight = false, UseHeight = true;
    bool HasUseDetailNormal = false, UseDetailNormal = true;
    bool HasUseRoughness = false, UseRoughness = true;
    bool HasUseMetallic = false, UseMetallic = true;
    bool HasUseAo = false, UseAo = true;
    bool PackOrmHeightInAlpha = false;

    float AlbedoRgb[3]{1.0f, 1.0f, 1.0f};
    float UvTiling[2]{1.0f, 1.0f};
    float Roughness = 1.0f;
    float Metallic = 0.0f;
    float NormalStrength = 1.0f;
    float HeightScale = 0.04f;
    float DisplacementMagnitude = 0.0f;
    float DisplacementCenter = 0.5f;
    std::uint32_t ReliefMode = 0u;
    std::uint64_t ChainHash = 14695981039346656037ull;
};

void ApplyTextureSlotKey(ParsedMaterialState& dst, std::string_view lowerKey, std::string val) {
    val = NormalizeSlashes(val);
    if (lowerKey == "albedo" || lowerKey == "albedomap" || lowerKey == "basecolor" ||
        lowerKey == "basecolormap" || lowerKey == "diffuse" || lowerKey == "diffusemap" ||
        lowerKey == "color") {
        dst.AlbedoMap = std::move(val);
        dst.HasUseAlbedo = true;
        dst.UseAlbedo = !dst.AlbedoMap.empty();
    } else if (lowerKey == "normal" || lowerKey == "normalmap") {
        dst.NormalMap = std::move(val);
        dst.HasUseNormal = true;
        dst.UseNormal = !dst.NormalMap.empty();
    } else if (lowerKey == "orm" || lowerKey == "ormmap" || lowerKey == "arm" || lowerKey == "armmap") {
        dst.OrmMap = std::move(val);
        dst.HasUseOrm = true;
        dst.UseOrm = !dst.OrmMap.empty();
    } else if (lowerKey == "height" || lowerKey == "heightmap" || lowerKey == "displacementmap" ||
               lowerKey == "dispmap") {
        dst.HeightMap = std::move(val);
        dst.HasUseHeight = true;
        dst.UseHeight = !dst.HeightMap.empty();
    } else if (lowerKey == "detailnormal" || lowerKey == "detailnormalmap") {
        dst.DetailNormalMap = std::move(val);
        dst.HasUseDetailNormal = true;
        dst.UseDetailNormal = !dst.DetailNormalMap.empty();
    } else if (lowerKey == "roughness" || lowerKey == "roughnessmap") {
        dst.RoughnessMap = std::move(val);
        dst.HasUseRoughness = true;
        dst.UseRoughness = !dst.RoughnessMap.empty();
    } else if (lowerKey == "metallic" || lowerKey == "metallicmap" ||
               lowerKey == "metalness" || lowerKey == "metalnessmap") {
        dst.MetallicMap = std::move(val);
        dst.HasUseMetallic = true;
        dst.UseMetallic = !dst.MetallicMap.empty();
    } else if (lowerKey == "ao" || lowerKey == "aomap" || lowerKey == "occlusion" ||
               lowerKey == "occlusionmap" || lowerKey == "ambientocclusion") {
        dst.OcclusionMap = std::move(val);
        dst.HasUseAo = true;
        dst.UseAo = !dst.OcclusionMap.empty();
    }
}

void ApplyScalarOrColorKey(ParsedMaterialState& dst, std::string_view lowerKey, std::string_view rawVal) {
    if (lowerKey == "roughness") {
        float v = 1.0f;
        if (ParseFloatValue(rawVal, v)) dst.Roughness = v;
    } else if (lowerKey == "metallic" || lowerKey == "metalness") {
        float v = 0.0f;
        if (ParseFloatValue(rawVal, v)) dst.Metallic = v;
    } else if (lowerKey == "normalstrength" || lowerKey == "normalmapstrength") {
        float v = 1.0f;
        if (ParseFloatValue(rawVal, v)) dst.NormalStrength = std::clamp(v, 0.0f, 4.0f);
    } else if (lowerKey == "heightscale") {
        float v = 0.04f;
        if (ParseFloatValue(rawVal, v)) dst.HeightScale = std::clamp(v, 0.0f, 0.25f);
    } else if (lowerKey == "displacementmagnitude") {
        float v = 0.0f;
        if (ParseFloatValue(rawVal, v)) dst.DisplacementMagnitude = std::clamp(v, 0.0f, 2.0f);
    } else if (lowerKey == "displacementcenter") {
        float v = 0.5f;
        if (ParseFloatValue(rawVal, v)) dst.DisplacementCenter = std::clamp(v, 0.0f, 1.0f);
    } else if (lowerKey == "reliefmode") {
        dst.ReliefMode = ParseReliefModeStr(rawVal);
    } else if (lowerKey == "packormheightinalpha") {
        dst.PackOrmHeightInAlpha = ParseBoolValue(rawVal, false);
    } else if (lowerKey == "uvtiling" || lowerKey == "tiling" ||
               lowerKey == "uvscale" || lowerKey == "tilingscale") {
        const auto vals = ParseFloatListValue(rawVal);
        if (vals.size() == 1u) {
            dst.UvTiling[0] = vals[0];
            dst.UvTiling[1] = vals[0];
        } else if (vals.size() >= 2u) {
            dst.UvTiling[0] = vals[0];
            dst.UvTiling[1] = vals[1];
        }
    } else if (lowerKey == "albedocolor" || lowerKey == "basecolor" || lowerKey == "tint") {
        const auto vals = ParseFloatListValue(rawVal);
        if (vals.size() >= 3u) {
            dst.AlbedoRgb[0] = std::clamp(vals[0], 0.0f, 1.0f);
            dst.AlbedoRgb[1] = std::clamp(vals[1], 0.0f, 1.0f);
            dst.AlbedoRgb[2] = std::clamp(vals[2], 0.0f, 1.0f);
        }
    }
}

bool ParseMaterialRecursive(const Kite::SDK::AssetIOService* assetIO,
                            std::uint64_t owner,
                            const std::string& assetPath,
                            std::set<std::string>& visited,
                            int depth,
                            ParsedMaterialState& ioState,
                            std::string& outError) {
    if (depth > 16) {
        outError = "MaterialInstance inheritance depth exceeds limit (16)";
        return false;
    }
    const std::string visitKey = ToLowerAscii(NormalizeSlashes(assetPath));
    if (!visited.insert(visitKey).second) {
        outError = "Cyclic MaterialInstance inheritance detected: " + assetPath;
        return false;
    }

    std::vector<std::uint8_t> bytes;
    if (!ReadVfsBytes(assetIO, owner, assetPath, bytes) || bytes.empty()) {
        outError = "Failed reading asset: " + assetPath;
        return false;
    }
    MixHashBytes(ioState.ChainHash, bytes.data(), bytes.size());

    std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (text.size() >= 3u &&
        static_cast<unsigned char>(text[0]) == 0xEFu &&
        static_cast<unsigned char>(text[1]) == 0xBBu &&
        static_cast<unsigned char>(text[2]) == 0xBFu) {
        text.erase(0u, 3u);
    }

    std::string rootType;
    std::vector<std::string> scopeStack;
    std::string instName;
    std::string parentPath;
    std::vector<std::pair<std::string, std::string>> scalarOverrides;
    std::vector<std::pair<std::string, std::string>> textureOverrides;

    std::size_t pos = 0u;
    while (pos <= text.size()) {
        std::size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string line = StripLineCommentRespectingQuotes(std::string_view(text).substr(pos, nl - pos));
        pos = nl + 1u;
        if (line.empty()) continue;

        if (rootType.empty()) {
            const std::size_t brace = line.find('{');
            if (brace == std::string::npos) continue;
            rootType = TrimCopy(std::string_view(line).substr(0u, brace));
            if (rootType != "Material" && rootType != "MaterialInstance") {
                outError = "Expected Material or MaterialInstance .kiteasset, found '" + rootType + "'";
                return false;
            }
            scopeStack.push_back(rootType);
            continue;
        }

        if (line == "}") {
            if (!scopeStack.empty()) scopeStack.pop_back();
            continue;
        }

        const std::size_t colon = line.find(':');
        const std::size_t openBrace = line.find('{');
        if (openBrace != std::string::npos && (colon == std::string::npos || openBrace < colon)) {
            std::string secName = TrimCopy(std::string_view(line).substr(0u, openBrace));
            scopeStack.push_back(std::move(secName));
            if (line.find('}', openBrace) != std::string::npos) {
                scopeStack.pop_back();
            }
            continue;
        }

        if (colon == std::string::npos || scopeStack.empty()) continue;
        const std::string key = TrimCopy(std::string_view(line).substr(0u, colon));
        const std::string rawVal = TrimCopy(std::string_view(line).substr(colon + 1u));
        const std::string lowKey = ToLowerAscii(key);
        const std::string& curScope = scopeStack.back();

        if (rootType == "Material") {
            if (curScope != "Material") continue;
            if (lowKey == "name") ioState.Name = UnescapeQuotedValue(rawVal);
            else if (lowKey == "texturemode") ioState.TextureMode = UnescapeQuotedValue(rawVal);
            else if (lowKey == "albedomap") ioState.AlbedoMap = NormalizeSlashes(UnescapeQuotedValue(rawVal));
            else if (lowKey == "normalmap") ioState.NormalMap = NormalizeSlashes(UnescapeQuotedValue(rawVal));
            else if (lowKey == "ormmap") ioState.OrmMap = NormalizeSlashes(UnescapeQuotedValue(rawVal));
            else if (lowKey == "heightmap" || lowKey == "displacementmap") {
                ioState.HeightMap = NormalizeSlashes(UnescapeQuotedValue(rawVal));
            } else if (lowKey == "detailnormalmap") {
                ioState.DetailNormalMap = NormalizeSlashes(UnescapeQuotedValue(rawVal));
            } else if (lowKey == "roughnessmap") ioState.RoughnessMap = NormalizeSlashes(UnescapeQuotedValue(rawVal));
            else if (lowKey == "metallicmap") ioState.MetallicMap = NormalizeSlashes(UnescapeQuotedValue(rawVal));
            else if (lowKey == "occlusionmap" || lowKey == "aomap") {
                ioState.OcclusionMap = NormalizeSlashes(UnescapeQuotedValue(rawVal));
            } else if (lowKey == "usealbedomap") { ioState.HasUseAlbedo = true; ioState.UseAlbedo = ParseBoolValue(rawVal, true); }
            else if (lowKey == "usenormalmap") { ioState.HasUseNormal = true; ioState.UseNormal = ParseBoolValue(rawVal, true); }
            else if (lowKey == "useormmap") { ioState.HasUseOrm = true; ioState.UseOrm = ParseBoolValue(rawVal, true); }
            else if (lowKey == "useheightmap") { ioState.HasUseHeight = true; ioState.UseHeight = ParseBoolValue(rawVal, true); }
            else if (lowKey == "usedetailnormalmap") { ioState.HasUseDetailNormal = true; ioState.UseDetailNormal = ParseBoolValue(rawVal, true); }
            else if (lowKey == "useroughnessmap") { ioState.HasUseRoughness = true; ioState.UseRoughness = ParseBoolValue(rawVal, true); }
            else if (lowKey == "usemetallicmap") { ioState.HasUseMetallic = true; ioState.UseMetallic = ParseBoolValue(rawVal, true); }
            else if (lowKey == "useaomap") { ioState.HasUseAo = true; ioState.UseAo = ParseBoolValue(rawVal, true); }
            else ApplyScalarOrColorKey(ioState, lowKey, rawVal);
        } else {
            if (curScope == "MaterialInstance") {
                if (lowKey == "name") instName = UnescapeQuotedValue(rawVal);
                else if (lowKey == "parentmaterialpath") parentPath = NormalizeSlashes(UnescapeQuotedValue(rawVal));
            } else if (curScope == "ScalarOverrides") {
                scalarOverrides.emplace_back(lowKey, rawVal);
            } else if (curScope == "TextureOverrides") {
                textureOverrides.emplace_back(lowKey, UnescapeQuotedValue(rawVal));
            }
        }
    }

    if (rootType.empty()) {
        outError = "Unrecognized .kiteasset structure (missing root block): " + assetPath;
        return false;
    }

    if (rootType == "MaterialInstance") {
        if (!parentPath.empty() && parentPath.rfind("builtin://", 0) != 0) {
            if (!ParseMaterialRecursive(assetIO, owner, parentPath, visited, depth + 1, ioState, outError)) {
                return false;
            }
        }
        if (!instName.empty()) ioState.Name = instName;
        for (const auto& [k, v] : textureOverrides) {
            ApplyTextureSlotKey(ioState, k, v);
        }
        for (const auto& [k, v] : scalarOverrides) {
            ApplyScalarOrColorKey(ioState, k, v);
        }
    }
    return true;
}

std::string DerivePackedOrmVfsPath(const std::string& resolvedMatName,
                                     const ParsedMaterialState& state) {
    const std::string safeName = SanitizeIdentifier(resolvedMatName);
    const char* candidates[6] = {
        state.OcclusionMap.c_str(),
        state.RoughnessMap.c_str(),
        state.MetallicMap.c_str(),
        state.HeightMap.c_str(),
        state.AlbedoMap.c_str(),
        state.NormalMap.c_str()
    };
    for (const char* c : candidates) {
        if (!c || c[0] == '\0') continue;
        const std::string norm = NormalizeSlashes(c);
        if (!IsSafeRelativeVfsPath(norm)) continue;
        const std::size_t slash = norm.find_last_of('/');
        if (slash != std::string::npos && slash > 0u) {
            return norm.substr(0u, slash) + "/" + safeName + "_ORM.png";
        }
    }
    return "textures/" + safeName + "/" + safeName + "_ORM.png";
}

bool SynthesizePackedOrmPng(const Kite::SDK::AssetIOService* assetIO,
                            std::uint64_t owner,
                            const std::string& aoPath,
                            const std::string& roughnessPath,
                            const std::string& metallicPath,
                            const std::string& heightPath,
                            float fallbackRoughness,
                            float fallbackMetallic,
                            const std::string& outRelativeVfsPath,
                            std::string& outError) {
    if (!assetIO || !assetIO->DecodeImage16 || !assetIO->EncodePng16 || !assetIO->WriteProjectBinary) {
        outError = "AssetIOService missing image encode/write capability";
        return false;
    }

    DecodedImageBuffer aoImg, rghImg, metImg, hgtImg;
    if (!aoPath.empty() && !ReadVfsImageRgba16(assetIO, owner, aoPath, aoImg)) {
        outError = "Failed decoding AO texture: " + aoPath;
        return false;
    }
    if (!roughnessPath.empty() && !ReadVfsImageRgba16(assetIO, owner, roughnessPath, rghImg)) {
        outError = "Failed decoding Roughness texture: " + roughnessPath;
        return false;
    }
    if (!metallicPath.empty() && !ReadVfsImageRgba16(assetIO, owner, metallicPath, metImg)) {
        outError = "Failed decoding Metallic texture: " + metallicPath;
        return false;
    }
    if (!heightPath.empty() && !ReadVfsImageRgba16(assetIO, owner, heightPath, hgtImg)) {
        outError = "Failed decoding Height texture: " + heightPath;
        return false;
    }

    const std::uint32_t maxW = std::max({aoImg.Width, rghImg.Width, metImg.Width, hgtImg.Width});
    const std::uint32_t maxH = std::max({aoImg.Height, rghImg.Height, metImg.Height, hgtImg.Height});
    if (maxW == 0u || maxH == 0u) {
        outError = "No valid source texture dimensions to pack ORM";
        return false;
    }

    constexpr std::uint32_t kMaxPackedDim = 2048u;
    std::uint32_t outW = maxW;
    std::uint32_t outH = maxH;
    if (outW > kMaxPackedDim || outH > kMaxPackedDim) {
        const float scale = static_cast<float>(kMaxPackedDim) / static_cast<float>(std::max(outW, outH));
        outW = std::max(1u, static_cast<std::uint32_t>(std::lround(outW * scale)));
        outH = std::max(1u, static_cast<std::uint32_t>(std::lround(outH * scale)));
    }

    const auto floatToU16 = [](float v) -> std::uint16_t {
        return static_cast<std::uint16_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 65535.0f));
    };
    const std::uint16_t constR = 65535u;
    const std::uint16_t constG = floatToU16(fallbackRoughness);
    const std::uint16_t constB = floatToU16(fallbackMetallic);
    // Pack height in M51 [0..250]/255 range (or 255/255 sentinel when no HeightMap).
    const std::uint32_t chCount = 4u;
    std::vector<std::uint16_t> rgba16(static_cast<std::size_t>(outW) * outH * chCount);
    for (std::uint32_t y = 0u; y < outH; ++y) {
        for (std::uint32_t x = 0u; x < outW; ++x) {
            const std::size_t dstIdx = (static_cast<std::size_t>(y) * outW + x) * chCount;
            rgba16[dstIdx + 0u] = aoImg.Valid() ? SampleChannelBilinearU16(aoImg, x, y, outW, outH, 0u) : constR;
            rgba16[dstIdx + 1u] = rghImg.Valid() ? SampleChannelBilinearU16(rghImg, x, y, outW, outH, 0u) : constG;
            rgba16[dstIdx + 2u] = metImg.Valid() ? SampleChannelBilinearU16(metImg, x, y, outW, outH, 0u) : constB;
            if (hgtImg.Valid()) {
                const std::uint16_t h16 = SampleChannelBilinearU16(hgtImg, x, y, outW, outH, 0u);
                const float hNorm = static_cast<float>(h16) / 65535.0f;
                const std::uint32_t encByte = static_cast<std::uint32_t>(std::clamp(std::lround(hNorm * 250.0f), 0l, 250l));
                rgba16[dstIdx + 3u] = static_cast<std::uint16_t>(std::lround((static_cast<float>(encByte) / 255.0f) * 65535.0f));
            } else {
                rgba16[dstIdx + 3u] = 65535u;
            }
        }
    }

    std::vector<std::uint8_t> pngBytes;
    const auto encSt = assetIO->EncodePng16(
        assetIO->User, owner, outW, outH, chCount, rgba16.data(),
        [](void* u, const void* ptr, std::uint64_t sz) -> bool {
            auto* dst = static_cast<std::vector<std::uint8_t>*>(u);
            if (sz > 0ull && ptr) {
                const auto* b = static_cast<const std::uint8_t*>(ptr);
                dst->assign(b, b + sz);
            }
            return true;
        },
        &pngBytes);
    if (encSt != Kite::SDK::AssetIOStatus::Ok || pngBytes.empty()) {
        outError = "EncodePng16 failed while packing ORM texture";
        return false;
    }

    if (assetIO->WriteProjectBinary(
            assetIO->User, owner, outRelativeVfsPath.c_str(), pngBytes.data(), pngBytes.size()) !=
        Kite::SDK::AssetIOStatus::Ok) {
        outError = "WriteProjectBinary failed writing packed ORM texture: " + outRelativeVfsPath;
        return false;
    }
    return true;
}

bool ComputeMaterialChainHashRecursive(const Kite::SDK::AssetIOService* assetIO,
                                     std::uint64_t owner,
                                     const std::string& assetPath,
                                     std::set<std::string>& visited,
                                     int depth,
                                     std::uint64_t& ioHash) {
    if (depth > 16) return false;
    const std::string visitKey = ToLowerAscii(NormalizeSlashes(assetPath));
    if (!visited.insert(visitKey).second) return false;

    std::vector<std::uint8_t> bytes;
    if (!ReadVfsBytes(assetIO, owner, assetPath, bytes) || bytes.empty()) return false;
    MixHashBytes(ioHash, bytes.data(), bytes.size());

    const std::string_view sv(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    std::size_t pos = 0u;
    while (pos <= sv.size()) {
        std::size_t nl = sv.find('\n', pos);
        if (nl == std::string_view::npos) nl = sv.size();
        const std::string line = StripLineCommentRespectingQuotes(sv.substr(pos, nl - pos));
        pos = nl + 1u;
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        const std::string lowKey = ToLowerAscii(TrimCopy(std::string_view(line).substr(0u, colon)));
        if (lowKey == "parentmaterialpath") {
            const std::string parent = NormalizeSlashes(UnescapeQuotedValue(std::string_view(line).substr(colon + 1u)));
            if (!parent.empty() && parent.rfind("builtin://", 0) != 0) {
                return ComputeMaterialChainHashRecursive(assetIO, owner, parent, visited, depth + 1, ioHash);
            }
            break;
        }
    }
    return true;
}

} // namespace

bool ComputeMaterialAssetChainHash(const Kite::SDK::AssetIOService* assetIO,
                                   std::uint64_t owner,
                                   const std::string& materialAssetPath,
                                   std::uint64_t& outHash) {
    outHash = 14695981039346656037ull;
    if (!assetIO || owner == 0u || materialAssetPath.empty()) return false;
    std::set<std::string> visited;
    return ComputeMaterialChainHashRecursive(assetIO, owner, materialAssetPath, visited, 0, outHash);
}

bool ResolveMaterialAssetForTerrainLayer(const Kite::SDK::AssetIOService* assetIO,
                                         std::uint64_t owner,
                                         const char* materialAssetPath,
                                         bool writePackedOrmPng,
                                         ResolvedTerrainMaterialAsset& outResult,
                                         std::string& outError) {
    outResult = {};
    outError.clear();

    if (!assetIO || owner == 0u) {
        outError = "AssetIOService unavailable for Material import";
        return false;
    }
    if (!materialAssetPath || materialAssetPath[0] == '\0') {
        outError = "Empty material asset path";
        return false;
    }
    const std::string normalizedInput = NormalizeSlashes(TrimCopy(materialAssetPath));
    if (!EndsWithInsensitive(normalizedInput, ".kiteasset")) {
        outError = "Material path must end with .kiteasset";
        return false;
    }

    ParsedMaterialState state{};
    std::set<std::string> visited;
    if (!ParseMaterialRecursive(assetIO, owner, normalizedInput, visited, 0, state, outError)) {
        return false;
    }

    if (state.Name.empty()) {
        std::filesystem::path p(normalizedInput);
        state.Name = p.stem().string();
        if (state.Name.empty()) state.Name = "TerrainMaterial";
    }

    const auto enabledPath = [](const std::string& path, bool hasUseFlag, bool useFlag) -> std::string {
        if (path.empty()) return {};
        if (hasUseFlag && !useFlag) return {};
        return path;
    };

    outResult.Name = state.Name;
    outResult.ContentHash = state.ChainHash;
    outResult.AlbedoPath = enabledPath(state.AlbedoMap, state.HasUseAlbedo, state.UseAlbedo);
    outResult.NormalPath = enabledPath(state.NormalMap, state.HasUseNormal, state.UseNormal);
    outResult.HeightPath = enabledPath(state.HeightMap, state.HasUseHeight, state.UseHeight);
    outResult.DetailNormalPath = enabledPath(state.DetailNormalMap, state.HasUseDetailNormal, state.UseDetailNormal);
    outResult.HasHeightMap = !outResult.HeightPath.empty() || state.PackOrmHeightInAlpha;
    outResult.PackOrmHeightInAlpha = state.PackOrmHeightInAlpha;

    const std::string activeOrm = enabledPath(state.OrmMap, state.HasUseOrm, state.UseOrm);
    const std::string activeRgh = enabledPath(state.RoughnessMap, state.HasUseRoughness, state.UseRoughness);
    const std::string activeMet = enabledPath(state.MetallicMap, state.HasUseMetallic, state.UseMetallic);
    const std::string activeAo = enabledPath(state.OcclusionMap, state.HasUseAo, state.UseAo);

    outResult.RoughnessPath = activeRgh;
    outResult.MetallicPath = activeMet;
    outResult.AoPath = activeAo;

    outResult.AlbedoRgb = {state.AlbedoRgb[0], state.AlbedoRgb[1], state.AlbedoRgb[2]};
    const float avgUv = 0.5f * (std::abs(state.UvTiling[0]) + std::abs(state.UvTiling[1]));
    outResult.TilingScale = std::clamp((avgUv > 1e-4f ? avgUv : 1.0f) * 0.25f, 0.01f, 32.0f);
    outResult.RoughnessScale = std::clamp(state.Roughness, 0.05f, 2.0f);
    outResult.NormalStrength = state.NormalStrength;
    outResult.HeightScale = state.HeightScale;
    outResult.DisplacementMagnitude = state.DisplacementMagnitude;
    outResult.DisplacementCenter = state.DisplacementCenter;
    outResult.ReliefMode = state.ReliefMode;

    if (!activeOrm.empty()) {
        outResult.OrmPath = activeOrm;
        outResult.IsPackedOrm = true;
        outResult.MetallicScale = 0.0f;
        outResult.StatusMessage = "Linked '" + outResult.Name + "' (PackedORM)";
    } else if (!activeRgh.empty() || !activeAo.empty() || !activeMet.empty()) {
        outResult.IsPackedOrm = true;
        outResult.RoughnessScale = (writePackedOrmPng && activeRgh.empty())
            ? 1.0f
            : std::clamp(state.Roughness, 0.05f, 2.0f);
        outResult.MetallicScale = (writePackedOrmPng || !activeMet.empty())
            ? 0.0f
            : std::clamp(state.Metallic, 0.0f, 1.0f);
        if (writePackedOrmPng) {
            const std::string packedVfsPath = DerivePackedOrmVfsPath(outResult.Name, state);
            if (!SynthesizePackedOrmPng(
                    assetIO, owner, activeAo, activeRgh, activeMet, outResult.HeightPath,
                    state.Roughness, state.Metallic, packedVfsPath, outError)) {
                return false;
            }
            outResult.OrmPath = packedVfsPath;
            outResult.PackedGeneratedOrm = true;
            outResult.PackOrmHeightInAlpha = !outResult.HeightPath.empty();
            outResult.StatusMessage = "Linked '" + outResult.Name + "' & packed ORM+Height -> " + packedVfsPath;
        } else {
            outResult.OrmPath.clear();
            outResult.StatusMessage = "Linked '" + outResult.Name + "' (SeparateMaps synced)";
        }
    } else {
        outResult.OrmPath.clear();
        outResult.MetallicScale = std::clamp(state.Metallic, 0.0f, 1.0f);
        outResult.StatusMessage = "Linked scalar Material '" + outResult.Name + "'";
    }
    return true;
}

void ApplyResolvedMaterialAssetToLayer(TerrainLayerInfo& layer,
                                         const ResolvedTerrainMaterialAsset& resolved) {
    layer.Name = resolved.Name;
    layer.AlbedoPath = resolved.AlbedoPath;
    layer.NormalPath = resolved.NormalPath;
    layer.ORMPath = resolved.OrmPath;
    layer.HeightPath = resolved.HeightPath;
    layer.DetailNormalPath = resolved.DetailNormalPath;
    layer.SeparateRoughnessPath = resolved.RoughnessPath;
    layer.SeparateMetallicPath = resolved.MetallicPath;
    layer.SeparateAOPath = resolved.AoPath;
    layer.HasSeparateMaps = resolved.IsPackedOrm && resolved.OrmPath.empty();
    layer.GroundAlbedoRGB = resolved.AlbedoRgb;
    layer.TilingScale = resolved.TilingScale;
    layer.RoughnessScale = resolved.RoughnessScale;
    layer.MetallicScale = resolved.MetallicScale;
    layer.NormalStrength = resolved.NormalStrength;
    layer.HeightScale = resolved.HeightScale;
    layer.DisplacementMagnitude = resolved.DisplacementMagnitude;
    layer.DisplacementCenter = resolved.DisplacementCenter;
    layer.ReliefMode = resolved.ReliefMode;
    layer.SyncedContentHash = resolved.ContentHash;
}

bool SyncLinkedMaterialAssets(const Kite::SDK::AssetIOService* assetIO,
                              std::uint64_t owner,
                              NativeTerrain& terrain,
                              bool forceResync) {
    if (!assetIO || owner == 0u) return false;
    bool anyUpdated = false;
    for (auto& layer : terrain.Layers) {
        if (layer.MaterialPath.empty() || !layer.SyncFromMaterialAsset) continue;
        std::uint64_t liveHash = 0ull;
        if (!ComputeMaterialAssetChainHash(assetIO, owner, layer.MaterialPath, liveHash)) {
            continue;
        }
        if (!forceResync && layer.SyncedContentHash == liveHash) {
            continue;
        }
        ResolvedTerrainMaterialAsset resolved{};
        std::string err;
        if (!ResolveMaterialAssetForTerrainLayer(assetIO, owner, layer.MaterialPath.c_str(), false, resolved, err)) {
            continue;
        }
        ApplyResolvedMaterialAssetToLayer(layer, resolved);
        layer.SyncedContentHash = liveHash;
        anyUpdated = true;
    }
    if (anyUpdated) {
        terrain.MaterialArraysDirty = true;
        terrain.HeightfieldAtlasDirty = true;
        terrain.MarkAllChunksDirty(0x4u);
    }
    return anyUpdated;
}

} // namespace KiteTerrain
