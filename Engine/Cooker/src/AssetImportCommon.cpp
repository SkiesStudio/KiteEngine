#include <Kite/AssetImportCommon.hpp>

#include <Kite/DecodedImage.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>

namespace Kite {

    ScopedAssetDirectoryGuard::ScopedAssetDirectoryGuard(const std::filesystem::path& assetDir,
                                                         const std::filesystem::path& projectRoot) {
        PreviousAssetDir = FileSystem::GetAssetDirectory();
        std::error_code ec;
        PreviousCwd = std::filesystem::current_path(ec);
        FileSystem::SetAssetDirectory(assetDir);
        if (!projectRoot.empty()) {
            std::filesystem::current_path(projectRoot, ec);
        }
    }

    ScopedAssetDirectoryGuard::~ScopedAssetDirectoryGuard() {
        FileSystem::SetAssetDirectory(PreviousAssetDir);
        if (!PreviousCwd.empty()) {
            std::error_code ec;
            std::filesystem::current_path(PreviousCwd, ec);
        }
    }

namespace AssetImportCommon {
namespace {

    bool IsPreviewOrMetadataPath(const std::filesystem::path& p) {
        const auto tokens = SplitLowerTokens(PathToUtf8(p));
        return HasAnyToken(tokens, { "previews", "referencepreviews", "popup", "popupclay", "popuptiled", "grid" });
    }

    bool IsFabShortSuffixContext(const std::vector<std::string>& tokens) {
        if (tokens.size() < 2u) return false;
        const std::string& last = tokens.back();
        if (last.size() != 1u) return false;
        // Require either a T_ prefix, resolution token (1k..8k), or >=3 tokens to avoid single-letter collisions.
        if (tokens.front() == "t") return true;
        if (HasAnyToken(tokens, { "1k", "2k", "4k", "8k", "16k" })) return true;
        return tokens.size() >= 3u;
    }

    int ScoreTextureCandidate(const std::filesystem::path& path, std::string_view preferredResLower) {
        const auto tokens = SplitLowerTokens(PathToUtf8(path.stem()));
        int score = 0;
        if (!preferredResLower.empty() && HasAnyToken(tokens, { std::string(preferredResLower) })) {
            score += 500;
        }
        if (HasAnyToken(tokens, { "normalgl", "gl" })) score += 60;
        if (HasAnyToken(tokens, { "normaldx", "dx" })) score -= 20;
        if (HasAnyToken(tokens, { "height", "displacement", "disp" })) score += 50;
        else if (HasAnyToken(tokens, { "h", "d" })) score += 40;
        else if (HasAnyToken(tokens, { "bump" })) score += 10;
        if (HasAnyToken(tokens, { "2k" })) score += 40;
        else if (HasAnyToken(tokens, { "4k" })) score += 30;
        else if (HasAnyToken(tokens, { "1k" })) score += 20;
        else if (HasAnyToken(tokens, { "8k" })) score += 10;

        const std::string ext = NormalizedExt(path);
        if (ext == ".png") score += 25;
        else if (ext == ".tga") score += 22;
        else if (ext == ".jpg" || ext == ".jpeg") score += 20;
        else if (ext == ".webp" || ext == ".bmp") score += 15;
        else if (ext == ".exr") score -= 100; // Prefer real-time 8-bit/PNG/JPG over giant uncompressed EXR masters
        return score;
    }

    void CollectExplicitSlot(const std::string& slotName,
                             const std::filesystem::path& srcPath,
                             std::map<std::string, std::filesystem::path>& slotMap,
                             std::string& outError) {
        if (srcPath.empty() || !outError.empty()) return;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(srcPath, ec)) {
            outError = "Explicit texture for slot '" + slotName + "' does not exist: " + PathToUtf8(srcPath);
            return;
        }
        slotMap[slotName] = std::filesystem::weakly_canonical(srcPath, ec);
        if (ec || slotMap[slotName].empty()) slotMap[slotName] = srcPath;
    }

    bool WillDownscaleToPng(const std::filesystem::path& srcPath,
                            const std::string& slotName,
                            uint32_t maxResolution) {
        if (maxResolution == 0u || slotName == "Extra") return false;
        const auto bytes = FileSystem::ReadBinaryFile(srcPath);
        if (bytes.empty()) return false;
        ImageInfo info{};
        if (!ProbeImageInfo(bytes, info)) return false;
        return !info.HDR && (info.Width > maxResolution || info.Height > maxResolution);
    }

    uint32_t ComputeCrc32(std::span<const uint8_t> data) {
        static const auto table = [] {
            std::array<uint32_t, 256> t{};
            for (uint32_t i = 0u; i < 256u; ++i) {
                uint32_t c = i;
                for (int k = 0; k < 8; ++k) {
                    c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
                }
                t[i] = c;
            }
            return t;
        }();
        uint32_t crc = 0xFFFFFFFFu;
        for (const uint8_t b : data) {
            crc = table[(crc ^ b) & 0xFFu] ^ (crc >> 8);
        }
        return crc ^ 0xFFFFFFFFu;
    }

    uint32_t ComputeAdler32(std::span<const uint8_t> data) {
        constexpr uint32_t kModAdler = 65521u;
        uint32_t a = 1u;
        uint32_t b = 0u;
        for (const uint8_t byte : data) {
            a = (a + byte) % kModAdler;
            b = (b + a) % kModAdler;
        }
        return (b << 16) | a;
    }

    void AppendBE32(std::vector<uint8_t>& out, uint32_t v) {
        out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        out.push_back(static_cast<uint8_t>(v & 0xFFu));
    }

    void AppendPngChunk(std::vector<uint8_t>& out, const char type[4], std::span<const uint8_t> data) {
        AppendBE32(out, static_cast<uint32_t>(data.size()));
        const size_t typePos = out.size();
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), data.begin(), data.end());
        const uint32_t crc = ComputeCrc32(std::span<const uint8_t>(out.data() + typePos, 4u + data.size()));
        AppendBE32(out, crc);
    }

} // namespace

    std::string ToLowerAscii(std::string_view text) {
        std::string out(text);
        std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return out;
    }

    std::string NormalizedExt(const std::filesystem::path& path) {
        return ToLowerAscii(PathToUtf8(path.extension()));
    }

    std::string StripCarriageReturns(std::string_view input) {
        std::string out;
        out.reserve(input.size());
        for (const char c : input) {
            if (c != '\r') out.push_back(c);
        }
        return out;
    }

    std::string TrimAscii(std::string_view text) {
        size_t first = 0;
        while (first < text.size() && std::isspace(static_cast<unsigned char>(text[first]))) ++first;
        size_t last = text.size();
        while (last > first && std::isspace(static_cast<unsigned char>(text[last - 1]))) --last;
        return std::string(text.substr(first, last - first));
    }

    std::string EscapeJsonString(std::string_view input) {
        std::ostringstream oss;
        for (const unsigned char ch : input) {
            switch (ch) {
                case '\"': oss << "\\\""; break;
                case '\\': oss << "\\\\"; break;
                case '\b': oss << "\\b"; break;
                case '\f': oss << "\\f"; break;
                case '\n': oss << "\\n"; break;
                case '\r': oss << "\\r"; break;
                case '\t': oss << "\\t"; break;
                default:
                    if (ch < 0x20u) {
                        oss << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(ch)
                            << std::dec;
                    } else {
                        oss << static_cast<char>(ch);
                    }
                    break;
            }
        }
        return oss.str();
    }

    std::string SanitizeIdentifier(std::string_view raw) {
        std::string out;
        out.reserve(raw.size());
        for (const unsigned char c : raw) {
            if (std::isalnum(c) || c == '_' || c == '-') {
                out.push_back(static_cast<char>(c));
            } else if ((c == ' ' || c == '.') && (out.empty() || out.back() != '_')) {
                out.push_back('_');
            }
        }
        while (!out.empty() && out.back() == '_') out.pop_back();
        return out.empty() ? std::string("ImportedAsset") : out;
    }

    std::vector<std::string> SplitLowerTokens(std::string_view text) {
        std::vector<std::string> tokens;
        std::string cur;
        for (const unsigned char c : text) {
            if (std::isalnum(c)) {
                cur.push_back(static_cast<char>(std::tolower(c)));
            } else if (!cur.empty()) {
                tokens.push_back(std::move(cur));
                cur.clear();
            }
        }
        if (!cur.empty()) tokens.push_back(std::move(cur));
        return tokens;
    }

    bool HasAnyToken(const std::vector<std::string>& tokens, const std::vector<std::string>& targets) {
        for (const auto& t : tokens) {
            for (const auto& target : targets) {
                if (t == target) return true;
            }
        }
        return false;
    }

    bool IsSupportedTextureExt(const std::string& ext) {
        return ext == ".png" || ext == ".jpg" || ext == ".jpeg" ||
               ext == ".tga" || ext == ".bmp" || ext == ".webp" ||
               ext == ".exr" || ext == ".hdr";
    }

    bool IsAuxiliaryOrThumbnailTexture(const std::filesystem::path& path) {
        if (IsPreviewOrMetadataPath(path)) return true;
        const auto tokens = SplitLowerTokens(PathToUtf8(path.stem()));
        if (HasAnyToken(tokens, {
            "thumbnail", "preview", "icon",
            "cavity", "fuzz", "gloss", "glossiness", "specular", "spec", "curvature",
            "opacity", "alpha", "mask", "transmission"
        })) {
            return true;
        }
        if (IsFabShortSuffixContext(tokens)) {
            const std::string& last = tokens.back();
            return last == "t" || last == "c" || last == "s" || last == "g";
        }
        return false;
    }

    std::string ClassifyTextureSlot(const std::filesystem::path& path) {
        if (IsAuxiliaryOrThumbnailTexture(path)) return {};
        const auto tokens = SplitLowerTokens(PathToUtf8(path.stem()));
        if (HasAnyToken(tokens, { "orm", "arm", "occlusionroughnessmetallic", "roughnessmetallic" })) return "ORM";
        if (HasAnyToken(tokens, { "normalgl", "normaldx", "normal", "nrm", "nor", "norm" })) return "Normal";
        if (tokens.size() >= 2u &&
            (tokens.back() == "dx" || tokens.back() == "directx" || tokens.back() == "gl" || tokens.back() == "opengl") &&
            tokens[tokens.size() - 2u] == "n") {
            return "Normal";
        }
        if (HasAnyToken(tokens, { "basecolor", "albedo", "diffuse", "diff", "color", "col", "bc" })) return "Albedo";
        if (HasAnyToken(tokens, { "roughness", "rough", "rgh" })) return "Roughness";
        if (HasAnyToken(tokens, { "metallic", "metalness", "metal", "met" })) return "Metallic";
        if (HasAnyToken(tokens, { "ambientocclusion", "occlusion", "ao" })) return "AO";
        if (HasAnyToken(tokens, { "emissive", "emission", "emit" })) return "Emissive";
        if (HasAnyToken(tokens, { "height", "displacement", "disp", "bump" })) return "Height";

        if (IsFabShortSuffixContext(tokens)) {
            const std::string& last = tokens.back();
            if (last == "b") return "Albedo";
            if (last == "n") return "Normal";
            if (last == "r") return "Roughness";
            if (last == "m") return "Metallic";
            if (last == "e") return "Emissive";
            if (last == "h" || last == "d") return "Height";
        }
        return {};
    }

    bool IsInsideDirectory(const std::filesystem::path& rootDir, const std::filesystem::path& candidate) {
        std::error_code ec;
        const auto normRoot = std::filesystem::weakly_canonical(rootDir, ec);
        const auto normCand = std::filesystem::weakly_canonical(candidate, ec);
        if (ec || normRoot.empty() || normCand.empty()) return false;

        auto rel = normCand.lexically_relative(normRoot);
        if (rel.empty()) return false;
        const std::string relUtf8 = PathToUtf8(rel);
        return relUtf8 != ".." && relUtf8.rfind("../", 0) != 0 && relUtf8.rfind("..\\", 0) != 0;
    }

    std::filesystem::path NormalizeExtension(std::filesystem::path path, std::string_view requiredExt) {
        if (ToLowerAscii(PathToUtf8(path.extension())) != requiredExt) {
            path.replace_extension(PathFromUtf8(requiredExt));
        }
        return path;
    }

    std::filesystem::path ResolveRelativeInsideRoot(const std::filesystem::path& root,
                                                    const std::filesystem::path& inputPath,
                                                    std::string& outError) {
        std::filesystem::path candidate = inputPath.is_absolute() ? inputPath : (root / inputPath);
        if (!IsInsideDirectory(root, candidate)) {
            outError = "Path escapes project AssetDirectory: " + PathToUtf8(inputPath);
            return {};
        }
        std::error_code ec;
        auto canonical = std::filesystem::weakly_canonical(candidate, ec);
        return (!ec && !canonical.empty()) ? canonical : candidate.lexically_normal();
    }

    bool SameExistingFile(const std::filesystem::path& a, const std::filesystem::path& b) {
        std::error_code ec;
        return std::filesystem::exists(a, ec) && std::filesystem::exists(b, ec) &&
               std::filesystem::equivalent(a, b, ec);
    }

    std::filesystem::path AbsolutizeFromCallerCwd(const std::filesystem::path& p,
                                                   const std::filesystem::path& callerCwd) {
        if (p.empty() || p.is_absolute()) return p;
        return (callerCwd / p).lexically_normal();
    }

    std::filesystem::path ResolveSceneTargetPath(const std::filesystem::path& sceneInput,
                                                 const std::filesystem::path& assetDir,
                                                 bool createIfMissing,
                                                 std::string& outError) {
        std::filesystem::path candidate;
        std::error_code ec;

        if (sceneInput.is_absolute()) {
            candidate = sceneInput;
        } else if (std::filesystem::exists(assetDir / sceneInput, ec)) {
            candidate = assetDir / sceneInput;
        } else if (!sceneInput.has_parent_path() && std::filesystem::exists(assetDir / "scenes" / sceneInput, ec)) {
            candidate = assetDir / "scenes" / sceneInput;
        } else if (createIfMissing) {
            candidate = sceneInput.has_parent_path() ? (assetDir / sceneInput) : (assetDir / "scenes" / sceneInput);
        } else {
            outError = "Target scene does not exist under project asset root: " + PathToUtf8(sceneInput);
            return {};
        }

        candidate = NormalizeExtension(candidate, ".kitescene");
        if (!IsInsideDirectory(assetDir, candidate)) {
            outError = "Scene path must reside inside project AssetDirectory: " + PathToUtf8(candidate);
            return {};
        }
        if (!createIfMissing && !std::filesystem::is_regular_file(candidate, ec)) {
            outError = "Target scene file does not exist: " + PathToUtf8(candidate);
            return {};
        }
        return candidate.lexically_normal();
    }

    bool ResolveProjectContext(const std::filesystem::path& projectPathInput,
                               ResolvedProjectContext& outCtx,
                               std::string& outError) {
        outCtx = {};
        outError.clear();
        if (projectPathInput.empty()) {
            outError = "Missing required ProjectPath (.kiteproj)";
            return false;
        }

        std::error_code ec;
        if (!std::filesystem::is_regular_file(projectPathInput, ec)) {
            outError = "Project file does not exist: " + PathToUtf8(projectPathInput);
            return false;
        }

        auto project = std::make_shared<Project>();
        ProjectSerializer projSerializer(project);
        if (!projSerializer.Deserialize(projectPathInput)) {
            outError = "Failed to parse project file: " + PathToUtf8(projectPathInput);
            return false;
        }

        std::filesystem::path projCanonical = std::filesystem::weakly_canonical(projectPathInput, ec);
        outCtx.ProjectPath = (!ec && !projCanonical.empty()) ? projCanonical : projectPathInput;
        outCtx.ProjectRoot = outCtx.ProjectPath.parent_path();

        std::filesystem::path assetDir = project->GetConfig().AssetDirectory;
        if (assetDir.empty()) assetDir = "Content";
        if (assetDir.is_relative()) assetDir = outCtx.ProjectRoot / assetDir;
        assetDir = std::filesystem::weakly_canonical(assetDir, ec);
        if (ec || assetDir.empty()) assetDir = (outCtx.ProjectRoot / "Content").lexically_normal();
        outCtx.AssetDirectory = assetDir;

        ProjectCookProfileConfig devProfile{};
        std::string resolvedProfileName;
        if (AssetLinter::ResolveProfile(project->GetConfig(), "Development", devProfile, resolvedProfileName) &&
            devProfile.MaxTextureResolution > 0u) {
            outCtx.DevelopmentMaxTextureResolution = devProfile.MaxTextureResolution;
        }
        return true;
    }

    std::filesystem::path FindGltfHeightTextureInFile(const std::filesystem::path& gltfPath) {
        std::error_code ec;
        if (std::filesystem::file_size(gltfPath, ec) > (8u * 1024u * 1024u)) return {};
        const std::string raw = FileSystem::ReadTextFile(gltfPath);
        if (raw.empty()) return {};

        const size_t imagesKey = raw.find("\"images\"");
        if (imagesKey == std::string::npos) return {};
        const size_t arrStart = raw.find('[', imagesKey);
        if (arrStart == std::string::npos) return {};

        int bracketDepth = 0;
        size_t pos = arrStart;
        size_t objStart = std::string::npos;
        int braceDepth = 0;
        bool inStr = false;
        for (; pos < raw.size(); ++pos) {
            const char c = raw[pos];
            if (c == '"' && (pos == 0u || raw[pos - 1u] != '\\')) {
                inStr = !inStr;
                continue;
            }
            if (inStr) continue;
            if (c == '[' && braceDepth == 0) ++bracketDepth;
            else if (c == ']' && braceDepth == 0) {
                if (--bracketDepth <= 0) break;
            } else if (c == '{') {
                if (braceDepth++ == 0) objStart = pos;
            } else if (c == '}') {
                if (--braceDepth == 0 && objStart != std::string::npos) {
                    const std::string_view obj(raw.data() + objStart, pos - objStart + 1u);
                    const std::string objLower = ToLowerAscii(obj);
                    const bool isHeightExtra =
                        objLower.find("\"textureslot\"") != std::string::npos &&
                        (objLower.find("heighttexture") != std::string::npos ||
                         objLower.find("displacement") != std::string::npos);
                    const bool isDispCompression =
                        objLower.find("\"compression\"") != std::string::npos &&
                        objLower.find("displacement") != std::string::npos;
                    if (isHeightExtra || isDispCompression) {
                        const size_t uriKey = obj.find("\"uri\"");
                        if (uriKey != std::string_view::npos) {
                            const size_t colon = obj.find(':', uriKey + 5u);
                            const size_t q1 = (colon != std::string_view::npos) ? obj.find('"', colon + 1u) : std::string_view::npos;
                            const size_t q2 = (q1 != std::string_view::npos) ? obj.find('"', q1 + 1u) : std::string_view::npos;
                            if (q1 != std::string_view::npos && q2 != std::string_view::npos && q2 > q1 + 1u) {
                                std::string uri(obj.substr(q1 + 1u, q2 - q1 - 1u));
                                const std::filesystem::path candidate = (gltfPath.parent_path() / PathFromUtf8(uri)).lexically_normal();
                                if (std::filesystem::is_regular_file(candidate, ec) &&
                                    IsSupportedTextureExt(NormalizedExt(candidate))) {
                                    return candidate;
                                }
                            }
                        }
                    }
                    objStart = std::string::npos;
                }
            }
        }
        return {};
    }

    void DiscoverPBRTextures(const std::filesystem::path& sourcePath,
                             const std::filesystem::path& selectedModel,
                             const std::filesystem::path& texDestDir,
                             bool importTextures,
                             bool copyAllTextures,
                             std::string_view preferredResolution,
                             uint32_t maxResolution,
                             const PBRTextureSetInput& explicitTextures,
                             std::vector<ImportedTextureSlot>& outSlots,
                             std::vector<std::filesystem::path>& outIgnored,
                             std::string& outError) {
        outSlots.clear();
        outIgnored.clear();

        std::map<std::string, std::filesystem::path> bestBySlot;
        std::map<std::string, int> bestScores;
        bool gltfSelected = false;
        std::vector<std::filesystem::path> extraCandidates;

        std::error_code ec;
        const std::string prefResLower = ToLowerAscii(preferredResolution);

        auto considerFile = [&](const std::filesystem::path& p) {
            if (!IsSupportedTextureExt(NormalizedExt(p))) return;
            const std::string slot = ClassifyTextureSlot(p);
            if (slot.empty()) {
                const auto tokens = SplitLowerTokens(PathToUtf8(p.stem()));
                if (!HasAnyToken(tokens, { "thumbnail", "preview", "icon" }) && !IsPreviewOrMetadataPath(p)) {
                    extraCandidates.push_back(p);
                } else {
                    outIgnored.push_back(p);
                }
                return;
            }
            const int score = ScoreTextureCandidate(p, prefResLower);
            const auto it = bestScores.find(slot);
            if (it == bestScores.end() || score > it->second ||
                (score == it->second && PathToUtf8(p) < PathToUtf8(bestBySlot[slot]))) {
                if (it != bestScores.end()) outIgnored.push_back(bestBySlot[slot]);
                bestScores[slot] = score;
                bestBySlot[slot] = p;
            } else {
                outIgnored.push_back(p);
            }
        };

        if (importTextures && !sourcePath.empty()) {
            if (std::filesystem::is_directory(sourcePath, ec)) {
                std::vector<std::filesystem::path> files;
                std::vector<std::filesystem::path> gltfFiles;
                for (std::filesystem::recursive_directory_iterator it(sourcePath, std::filesystem::directory_options::skip_permission_denied, ec), end;
                     it != end; it.increment(ec)) {
                    if (!ec && it->is_regular_file(ec)) {
                        files.push_back(it->path());
                        if (NormalizedExt(it->path()) == ".gltf") {
                            gltfFiles.push_back(it->path());
                        }
                    }
                }
                std::sort(files.begin(), files.end());
                std::sort(gltfFiles.begin(), gltfFiles.end());
                for (const auto& f : files) considerFile(f);
                for (const auto& gf : gltfFiles) {
                    const std::filesystem::path gltfHeight = FindGltfHeightTextureInFile(gf);
                    if (!gltfHeight.empty()) {
                        bestBySlot["Height"] = gltfHeight;
                        bestScores["Height"] = 1000;
                        gltfSelected = true;
                        auto removePath = [&](std::vector<std::filesystem::path>& vec) {
                            vec.erase(std::remove_if(vec.begin(), vec.end(), [&](const std::filesystem::path& p) {
                                return SameExistingFile(p, gltfHeight) || p == gltfHeight;
                            }), vec.end());
                        };
                        removePath(extraCandidates);
                        removePath(outIgnored);
                        break;
                    }
                }
            } else if (!selectedModel.empty()) {
                const std::string stemLower = ToLowerAscii(PathToUtf8(selectedModel.stem()));
                const auto parent = selectedModel.parent_path();
                auto scanSiblingDir = [&](const std::filesystem::path& dir, bool requireStemPrefix) {
                    if (!std::filesystem::is_directory(dir, ec)) return;
                    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                        if (!entry.is_regular_file(ec)) continue;
                        const std::string fnLower = ToLowerAscii(PathToUtf8(entry.path().stem()));
                        if (requireStemPrefix && fnLower.find(stemLower) == std::string::npos) continue;
                        considerFile(entry.path());
                    }
                };
                scanSiblingDir(parent, true);
                scanSiblingDir(parent / "textures" / selectedModel.stem(), false);
                scanSiblingDir(parent / "Textures" / selectedModel.stem(), false);
            } else if (std::filesystem::is_regular_file(sourcePath, ec)) {
                considerFile(sourcePath);
            }
        }

        CollectExplicitSlot("Albedo", explicitTextures.Albedo, bestBySlot, outError);
        CollectExplicitSlot("Normal", explicitTextures.Normal, bestBySlot, outError);
        CollectExplicitSlot("Roughness", explicitTextures.Roughness, bestBySlot, outError);
        CollectExplicitSlot("Metallic", explicitTextures.Metallic, bestBySlot, outError);
        CollectExplicitSlot("AO", explicitTextures.AO, bestBySlot, outError);
        CollectExplicitSlot("Emissive", explicitTextures.Emissive, bestBySlot, outError);
        CollectExplicitSlot("ORM", explicitTextures.ORM, bestBySlot, outError);
        CollectExplicitSlot("Height", explicitTextures.Height, bestBySlot, outError);
        if (!outError.empty()) return;

        const bool hasSeparateRMAO = bestBySlot.count("Roughness") || bestBySlot.count("Metallic") || bestBySlot.count("AO");
        if (hasSeparateRMAO && bestBySlot.count("ORM") && explicitTextures.ORM.empty()) {
            outIgnored.push_back(bestBySlot["ORM"]);
            bestBySlot.erase("ORM");
        }

        auto appendSlot = [&](const std::string& slotName, const std::filesystem::path& src) {
            std::filesystem::path dest = texDestDir / src.filename();
            if (WillDownscaleToPng(src, slotName, maxResolution)) {
                dest.replace_extension(".png");
            }
            std::string vfsRef;
            FileSystem::MakeAssetReference(dest, vfsRef);
            const bool explicitMap = (slotName == "Height" && !explicitTextures.Height.empty()) ||
                (slotName != "Height" && (src == explicitTextures.Albedo || src == explicitTextures.Normal ||
                 src == explicitTextures.ORM || src == explicitTextures.AO || src == explicitTextures.Roughness ||
                 src == explicitTextures.Metallic || src == explicitTextures.Emissive));
            outSlots.push_back({ slotName, src, dest, vfsRef,
                explicitMap ? "explicit" : (slotName == "Height" && gltfSelected ? "gltf" : "filename") });
        };

        const std::vector<std::string> slotOrder = { "Albedo", "Normal", "Roughness", "Metallic", "AO", "Emissive", "ORM", "Height" };
        for (const auto& slotName : slotOrder) {
            const auto it = bestBySlot.find(slotName);
            if (it != bestBySlot.end()) appendSlot(slotName, it->second);
        }

        if (copyAllTextures) {
            for (const auto& extra : extraCandidates) {
                std::filesystem::path dest = texDestDir / extra.filename();
                std::string vfsRef;
                FileSystem::MakeAssetReference(dest, vfsRef);
                outSlots.push_back({ "Extra", extra, dest, vfsRef });
            }
        } else {
            for (const auto& extra : extraCandidates) outIgnored.push_back(extra);
        }
    }

    bool WriteRgba8PngFile(const std::filesystem::path& destPath,
                           uint32_t width,
                           uint32_t height,
                           std::span<const uint8_t> rgbaPixels,
                           std::string& outError) {
        outError.clear();
        if (width == 0u || height == 0u || rgbaPixels.size() < static_cast<size_t>(width) * height * 4u) {
            outError = "Invalid RGBA8 image buffer for PNG encoding";
            return false;
        }

        const size_t rowBytes = static_cast<size_t>(width) * 4u;
        const size_t scanlineBytes = 1u + rowBytes;
        const size_t rawSize = scanlineBytes * height;
        std::vector<uint8_t> scanlines(rawSize);
        for (uint32_t y = 0u; y < height; ++y) {
            uint8_t* dst = scanlines.data() + static_cast<size_t>(y) * scanlineBytes;
            dst[0] = 0u; // Filter None
            const uint8_t* srcRow = rgbaPixels.data() + static_cast<size_t>(y) * rowBytes;
            std::memcpy(dst + 1u, srcRow, rowBytes);
        }

        std::vector<uint8_t> zlibStream;
        zlibStream.reserve(rawSize + (rawSize / 65535u + 1u) * 5u + 6u);
        zlibStream.push_back(0x78u);
        zlibStream.push_back(0x01u);

        size_t offset = 0u;
        while (offset < rawSize || rawSize == 0u) {
            const uint16_t blockLen = static_cast<uint16_t>((std::min<size_t>)(65535u, rawSize - offset));
            const bool isFinal = (offset + blockLen) >= rawSize;
            const uint16_t nlen = static_cast<uint16_t>(~blockLen);
            zlibStream.push_back(isFinal ? 0x01u : 0x00u);
            zlibStream.push_back(static_cast<uint8_t>(blockLen & 0xFFu));
            zlibStream.push_back(static_cast<uint8_t>((blockLen >> 8) & 0xFFu));
            zlibStream.push_back(static_cast<uint8_t>(nlen & 0xFFu));
            zlibStream.push_back(static_cast<uint8_t>((nlen >> 8) & 0xFFu));
            if (blockLen > 0u) {
                zlibStream.insert(zlibStream.end(), scanlines.data() + offset, scanlines.data() + offset + blockLen);
            }
            offset += blockLen;
            if (isFinal) break;
        }
        AppendBE32(zlibStream, ComputeAdler32(scanlines));

        std::vector<uint8_t> png;
        png.reserve(zlibStream.size() + 64u);
        const uint8_t kSignature[8] = { 137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u };
        png.insert(png.end(), std::begin(kSignature), std::end(kSignature));

        std::vector<uint8_t> ihdr;
        ihdr.reserve(13u);
        AppendBE32(ihdr, width);
        AppendBE32(ihdr, height);
        ihdr.push_back(8u);  // Bit depth = 8
        ihdr.push_back(6u);  // Color type = RGBA
        ihdr.push_back(0u);
        ihdr.push_back(0u);
        ihdr.push_back(0u);
        AppendPngChunk(png, "IHDR", ihdr);
        AppendPngChunk(png, "IDAT", zlibStream);
        AppendPngChunk(png, "IEND", {});

        std::error_code ec;
        std::filesystem::create_directories(destPath.parent_path(), ec);
        std::ofstream fout(destPath, std::ios::binary | std::ios::trunc);
        if (!fout.is_open()) {
            outError = "Failed opening output PNG for writing: " + PathToUtf8(destPath);
            return false;
        }
        fout.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
        if (!fout.good()) {
            outError = "Failed writing output PNG: " + PathToUtf8(destPath);
            return false;
        }
        return true;
    }

    bool MaterializeImportedTextures(const std::vector<ImportedTextureSlot>& textures,
                                     uint32_t maxResolution,
                                     bool skipExisting,
                                     std::string& outError) {
        outError.clear();
        std::error_code ec;
        for (const auto& tex : textures) {
            if (SameExistingFile(tex.SourcePath, tex.DestinationPath)) continue;
            if (skipExisting && std::filesystem::exists(tex.DestinationPath, ec)) continue;
            std::filesystem::create_directories(tex.DestinationPath.parent_path(), ec);

            bool downscaled = false;
            if (maxResolution > 0u && tex.Slot != "Extra") {
                const auto bytes = FileSystem::ReadBinaryFile(tex.SourcePath);
                ImageInfo info{};
                if (!bytes.empty() && ProbeImageInfo(bytes, info) &&
                    !info.HDR && (info.Width > maxResolution || info.Height > maxResolution)) {
                    ImageDecodeOptions opts{};
                    opts.MaxResolution = maxResolution;
                    opts.SRGB = (tex.Slot == "Albedo" || tex.Slot == "Emissive");
                    opts.RenormalizeNormals = (tex.Slot == "Normal");
                    opts.UsageHint = (tex.Slot == "Normal")
                        ? ImageUsageHint::NormalMap
                        : (opts.SRGB ? ImageUsageHint::Color_sRGB : ImageUsageHint::Data_Linear);
                    std::string decErr;
                    const auto decoded = DecodeImage(bytes, opts, &decErr);
                    if (!decoded || decoded->Mips.empty()) {
                        outError = "Failed downscaling texture '" + PathToUtf8(tex.SourcePath) + "': " + decErr;
                        return false;
                    }
                    const auto& base = decoded->Mips.front();
                    if (!WriteRgba8PngFile(tex.DestinationPath, base.Width, base.Height, base.Pixels, outError)) {
                        return false;
                    }
                    downscaled = true;
                }
            }

            if (!downscaled) {
                if (!std::filesystem::copy_file(tex.SourcePath, tex.DestinationPath,
                                                std::filesystem::copy_options::overwrite_existing, ec)) {
                    outError = "Failed copying texture '" + PathToUtf8(tex.SourcePath) + "' -> '" +
                               PathToUtf8(tex.DestinationPath) + "': " + ec.message();
                    return false;
                }
            }
        }
        return true;
    }

    ResolvedMaterialSettings BuildMaterialSettings(const std::vector<ImportedTextureSlot>& textures) {
        ResolvedMaterialSettings m{};
        for (const auto& tex : textures) {
            if (tex.Slot == "Albedo") {
                m.Textured = true;
                m.AlbedoPath = tex.VfsReference;
                m.UseAlbedoMap = true;
            } else if (tex.Slot == "Normal") {
                m.Textured = true;
                m.NormalPath = tex.VfsReference;
                m.UseNormalMap = true;
            } else if (tex.Slot == "Roughness") {
                m.Textured = true;
                m.RoughnessPath = tex.VfsReference;
                m.UseRoughnessMap = true;
                m.Roughness = 1.0f;
            } else if (tex.Slot == "Metallic") {
                m.Textured = true;
                m.MetallicPath = tex.VfsReference;
                m.UseMetallicMap = true;
                m.Metallic = 1.0f;
            } else if (tex.Slot == "AO") {
                m.Textured = true;
                m.AOPath = tex.VfsReference;
                m.UseAOMap = true;
                m.AOStrength = 1.0f;
            } else if (tex.Slot == "Emissive") {
                m.Textured = true;
                m.EmissivePath = tex.VfsReference;
                m.UseEmissiveMap = true;
                m.EmissionColor = { 1.0f, 1.0f, 1.0f };
                m.EmissionIntensity = 1.0f;
            } else if (tex.Slot == "ORM") {
                m.Textured = true;
                m.TextureMode = "PackedORM";
                m.ORMPath = tex.VfsReference;
                m.UseORMMap = true;
                m.Roughness = 1.0f;
                m.Metallic = 1.0f;
            } else if (tex.Slot == "Height") {
                m.Textured = true;
                m.HeightPath = tex.VfsReference;
                m.UseHeightMap = true;
                if (m.ReliefMode == "None") {
                    m.ReliefMode = "ParallaxOcclusion";
                }
            }
        }
        return m;
    }

    std::vector<std::string> BuildMaterialSectionLines(const ResolvedMaterialSettings& mat,
                                                       uint64_t materialHandle,
                                                       const std::string& materialAssetPath) {
        std::ostringstream emitCol, albedoCol, uvScale, uvOffset;
        albedoCol << "      AlbedoColor: [ " << mat.AlbedoColor.r << " , " << mat.AlbedoColor.g
                  << " , " << mat.AlbedoColor.b << " , " << mat.AlbedoColor.a << " ]";
        emitCol << "      EmissionColor: [ " << mat.EmissionColor.r << " , "
                << mat.EmissionColor.g << " , " << mat.EmissionColor.b << " ]";
        uvScale << "      UVScale: [ " << mat.UVScale.x << " , " << mat.UVScale.y << " ]";
        uvOffset << "      UVOffset: [ " << mat.UVOffset.x << " , " << mat.UVOffset.y << " ]";

        std::vector<std::string> lines;
        if (materialHandle != 0ull) {
            lines.push_back("      MaterialHandle: " + std::to_string(materialHandle));
        }
        if (!materialAssetPath.empty()) {
            lines.push_back("      AssetPath: " + materialAssetPath);
        }
        lines.push_back("      TextureMode: " + mat.TextureMode);
        lines.push_back("      AlbedoPath: " + mat.AlbedoPath);
        lines.push_back("      UseAlbedoMap: " + std::string(mat.UseAlbedoMap ? "true" : "false"));
        lines.push_back(albedoCol.str());
        lines.push_back("      NormalPath: " + mat.NormalPath);
        lines.push_back("      UseNormalMap: " + std::string(mat.UseNormalMap ? "true" : "false"));
        lines.push_back("      FlipNormalY: " + std::string(mat.FlipNormalY ? "true" : "false"));
        lines.push_back("      NormalStrength: " + std::to_string(mat.NormalStrength));
        lines.push_back("      RoughnessPath: " + mat.RoughnessPath);
        lines.push_back("      UseRoughnessMap: " + std::string(mat.UseRoughnessMap ? "true" : "false"));
        lines.push_back("      Roughness: " + std::to_string(mat.Roughness));
        lines.push_back("      MetallicPath: " + mat.MetallicPath);
        lines.push_back("      UseMetallicMap: " + std::string(mat.UseMetallicMap ? "true" : "false"));
        lines.push_back("      Metallic: " + std::to_string(mat.Metallic));
        lines.push_back("      AOPath: " + mat.AOPath);
        lines.push_back("      UseAOMap: " + std::string(mat.UseAOMap ? "true" : "false"));
        lines.push_back("      AOStrength: " + std::to_string(mat.AOStrength));
        lines.push_back("      ORMPath: " + mat.ORMPath);
        lines.push_back("      UseORMMap: " + std::string(mat.UseORMMap ? "true" : "false"));
        lines.push_back("      HeightPath: " + mat.HeightPath);
        lines.push_back("      UseHeightMap: " + std::string(mat.UseHeightMap ? "true" : "false"));
        lines.push_back("      ReliefMode: " + mat.ReliefMode);
        lines.push_back("      HeightScale: " + std::to_string(mat.HeightScale));
        lines.push_back("      ParallaxMinSteps: " + std::to_string(mat.ParallaxMinSteps));
        lines.push_back("      ParallaxMaxSteps: " + std::to_string(mat.ParallaxMaxSteps));
        lines.push_back("      ParallaxReferencePlane: " + std::to_string(mat.ParallaxReferencePlane));
        lines.push_back("      POMSelfShadowStrength: " + std::to_string(mat.POMSelfShadowStrength));
        lines.push_back("      DisplacementMagnitude: " + std::to_string(mat.DisplacementMagnitude));
        lines.push_back("      DisplacementCenter: " + std::to_string(mat.DisplacementCenter));
        lines.push_back("      PackORMHeightInAlpha: " + std::string(mat.PackORMHeightInAlpha ? "true" : "false"));
        lines.push_back("      EmissivePath: " + mat.EmissivePath);
        lines.push_back("      UseEmissiveMap: " + std::string(mat.UseEmissiveMap ? "true" : "false"));
        lines.push_back(emitCol.str());
        lines.push_back("      EmissionIntensity: " + std::to_string(mat.EmissionIntensity));
        lines.push_back(uvScale.str());
        lines.push_back(uvOffset.str());
        lines.push_back("      SurfaceType: " + mat.SurfaceType);
        lines.push_back("      CullMode: " + mat.CullMode);
        lines.push_back("      AlphaCutoff: " + std::to_string(mat.AlphaCutoff));
        lines.push_back("      DepthWrite: true");
        return lines;
    }

    std::string ExtractSceneHeaderName(std::string_view text, const std::string& fallbackName) {
        std::istringstream iss{ std::string(text) };
        std::string line;
        while (std::getline(iss, line)) {
            const std::string trimmed = TrimAscii(line);
            if (trimmed.rfind("Scene:", 0) == 0) {
                const std::string val = TrimAscii(std::string_view(trimmed).substr(6));
                if (!val.empty()) return val;
            }
            if (trimmed == "Entities:") break;
        }
        return fallbackName.empty() ? std::string("Untitled") : fallbackName;
    }

    std::string ReplaceSceneHeaderName(std::string serialized, const std::string& sceneName) {
        const std::string target = "Scene: Untitled\n";
        const size_t pos = serialized.find(target);
        if (pos != std::string::npos) {
            serialized.replace(pos, target.size(), "Scene: " + sceneName + "\n");
        }
        return serialized;
    }

    AssetLintReport RunProjectLint(const std::filesystem::path& projectPath,
                                   const std::filesystem::path& enginePluginRoot) {
        AssetLintOptions lintOpts{};
        lintOpts.ValidateTextures = true;
        lintOpts.GraphOptions.EnginePluginRoot = enginePluginRoot;
        return AssetLinter::LintProject(projectPath, lintOpts);
    }

} // namespace AssetImportCommon
} // namespace Kite
