#include <Kite/AssetImporter.hpp>

#include <Kite/AssetDSL.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneDataDocument.hpp>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <iomanip>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace Kite {
namespace {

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

    bool IsSupportedModelExt(const std::string& ext) {
        return ext == ".fbx" || ext == ".glb" || ext == ".gltf" || ext == ".obj" || ext == ".kiteasset";
    }

    bool IsRawModelExt(const std::string& ext) {
        return ext == ".fbx" || ext == ".glb" || ext == ".gltf" || ext == ".obj";
    }

    bool IsSupportedTextureExt(const std::string& ext) {
        return ext == ".png" || ext == ".jpg" || ext == ".jpeg" ||
               ext == ".tga" || ext == ".bmp" || ext == ".webp" ||
               ext == ".exr" || ext == ".hdr";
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

    bool IsAuxiliaryOrThumbnailTexture(const std::filesystem::path& path) {
        const auto tokens = SplitLowerTokens(PathToUtf8(path.stem()));
        return HasAnyToken(tokens, {
            "thumbnail", "preview", "icon", "bump", "height", "displacement", "disp",
            "cavity", "fuzz", "gloss", "glossiness", "specular", "spec", "curvature",
            "opacity", "alpha", "mask"
        });
    }

    std::string ClassifyTextureSlot(const std::filesystem::path& path) {
        if (IsAuxiliaryOrThumbnailTexture(path)) return {};
        const auto tokens = SplitLowerTokens(PathToUtf8(path.stem()));
        if (HasAnyToken(tokens, { "orm", "arm", "occlusionroughnessmetallic", "roughnessmetallic" })) return "ORM";
        if (HasAnyToken(tokens, { "normalgl", "normaldx", "normal", "nrm", "nor", "norm" })) return "Normal";
        if (HasAnyToken(tokens, { "basecolor", "albedo", "diffuse", "diff", "color", "col", "bc" })) return "Albedo";
        if (HasAnyToken(tokens, { "roughness", "rough", "rgh" })) return "Roughness";
        if (HasAnyToken(tokens, { "metallic", "metalness", "metal", "met" })) return "Metallic";
        if (HasAnyToken(tokens, { "ambientocclusion", "occlusion", "ao" })) return "AO";
        if (HasAnyToken(tokens, { "emissive", "emission", "emit" })) return "Emissive";
        return {};
    }

    int ScoreTextureCandidate(const std::filesystem::path& path, std::string_view preferredResLower) {
        const auto tokens = SplitLowerTokens(PathToUtf8(path.stem()));
        int score = 0;
        if (!preferredResLower.empty() && HasAnyToken(tokens, { std::string(preferredResLower) })) {
            score += 500;
        }
        if (HasAnyToken(tokens, { "normalgl", "gl" })) score += 60;
        if (HasAnyToken(tokens, { "normaldx", "dx" })) score -= 20;
        if (HasAnyToken(tokens, { "2k" })) score += 40;
        else if (HasAnyToken(tokens, { "4k" })) score += 30;
        else if (HasAnyToken(tokens, { "1k" })) score += 20;
        else if (HasAnyToken(tokens, { "8k" })) score += 10;

        const std::string ext = NormalizedExt(path);
        if (ext == ".png") score += 5;
        else if (ext == ".jpg" || ext == ".jpeg") score += 4;
        return score;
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

    struct ScopedAssetDirectoryGuard {
        std::filesystem::path PreviousAssetDir;
        std::filesystem::path PreviousCwd;

        explicit ScopedAssetDirectoryGuard(const std::filesystem::path& assetDir,
                                           const std::filesystem::path& projectRoot) {
            PreviousAssetDir = FileSystem::GetAssetDirectory();
            std::error_code ec;
            PreviousCwd = std::filesystem::current_path(ec);
            FileSystem::SetAssetDirectory(assetDir);
            if (!projectRoot.empty()) {
                std::filesystem::current_path(projectRoot, ec);
            }
        }

        ~ScopedAssetDirectoryGuard() {
            FileSystem::SetAssetDirectory(PreviousAssetDir);
            if (!PreviousCwd.empty()) {
                std::error_code ec;
                std::filesystem::current_path(PreviousCwd, ec);
            }
        }
    };

    int ScoreModelCandidate(const std::filesystem::path& p, const std::string& selectorLower) {
        const std::string ext = NormalizedExt(p);
        const std::string relLower = ToLowerAscii(PathToUtf8(p));
        const auto tokens = SplitLowerTokens(PathToUtf8(p.stem()));

        int score = 0;
        if (!selectorLower.empty() && relLower.find(selectorLower) != std::string::npos) {
            score += 1000;
        }
        if (HasAnyToken(tokens, { "collision", "collider", "ucx", "ubx", "usp", "hull" })) {
            score -= 500;
        }
        if (HasAnyToken(tokens, { "lod0", "high", "hi" })) score += 120;
        else if (HasAnyToken(tokens, { "lod1", "med", "medium" })) score += 40;
        else if (HasAnyToken(tokens, { "lod2", "lod3", "low", "proxy" })) score -= 40;

        if (ext == ".glb") score += 35;
        else if (ext == ".gltf") score += 30;
        else if (ext == ".fbx") score += 25;
        else if (ext == ".obj") score += 15;
        else if (ext == ".kiteasset") score += 10;

        std::error_code ec;
        const auto fsize = std::filesystem::file_size(p, ec);
        if (!ec) {
            score += static_cast<int>((std::min<uintmax_t>)(fsize / (1024u * 1024u), 50u));
        }
        return score;
    }

    bool DiscoverModels(const std::filesystem::path& sourcePath,
                        const std::string& modelSelector,
                        std::vector<std::filesystem::path>& outCandidates,
                        std::filesystem::path& outSelected,
                        std::string& outError) {
        outCandidates.clear();
        std::error_code ec;
        if (std::filesystem::is_regular_file(sourcePath, ec)) {
            const std::string ext = NormalizedExt(sourcePath);
            if (!IsSupportedModelExt(ext)) {
                outError = "Unsupported source model format: " + ext;
                return false;
            }
            if (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(sourcePath) != AssetKind::Mesh) {
                outError = "Source .kiteasset is not AssetKind::Mesh: " + PathToUtf8(sourcePath);
                return false;
            }
            outSelected = std::filesystem::weakly_canonical(sourcePath, ec);
            if (ec || outSelected.empty()) outSelected = sourcePath;
            outCandidates.push_back(outSelected);
            return true;
        }

        if (!std::filesystem::is_directory(sourcePath, ec)) {
            outError = "Source path does not exist: " + PathToUtf8(sourcePath);
            return false;
        }

        const std::string selectorLower = ToLowerAscii(modelSelector);
        if (!modelSelector.empty()) {
            const std::filesystem::path direct = PathFromUtf8(modelSelector);
            const std::filesystem::path candidate = direct.is_absolute() ? direct : (sourcePath / direct);
            if (std::filesystem::is_regular_file(candidate, ec) && IsSupportedModelExt(NormalizedExt(candidate))) {
                outSelected = std::filesystem::weakly_canonical(candidate, ec);
                if (ec || outSelected.empty()) outSelected = candidate;
                outCandidates.push_back(outSelected);
                return true;
            }
        }

        for (std::filesystem::recursive_directory_iterator it(sourcePath, std::filesystem::directory_options::skip_permission_denied, ec), end;
             it != end; it.increment(ec)) {
            if (ec) continue;
            if (!it->is_regular_file(ec)) continue;
            const auto& p = it->path();
            const std::string ext = NormalizedExt(p);
            if (!IsRawModelExt(ext)) {
                if (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(p) == AssetKind::Mesh) {
                    outCandidates.push_back(p);
                }
                continue;
            }
            outCandidates.push_back(p);
        }

        if (outCandidates.empty()) {
            outError = "No supported model files (.fbx/.glb/.gltf/.obj/.kiteasset) found under: " + PathToUtf8(sourcePath);
            return false;
        }

        std::sort(outCandidates.begin(), outCandidates.end(), [&](const auto& a, const auto& b) {
            const int sa = ScoreModelCandidate(a, selectorLower);
            const int sb = ScoreModelCandidate(b, selectorLower);
            if (sa != sb) return sa > sb;
            return PathToUtf8(a) < PathToUtf8(b);
        });

        if (!selectorLower.empty()) {
            const std::string topLower = ToLowerAscii(PathToUtf8(outCandidates.front()));
            if (topLower.find(selectorLower) == std::string::npos) {
                outError = "No model matching '--model " + modelSelector + "' found under: " + PathToUtf8(sourcePath);
                return false;
            }
        }

        outSelected = std::filesystem::weakly_canonical(outCandidates.front(), ec);
        if (ec || outSelected.empty()) outSelected = outCandidates.front();
        return true;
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

    void DiscoverTextures(const AssetImportRequest& request,
                          const std::filesystem::path& selectedModel,
                          const std::filesystem::path& texDestDir,
                          std::vector<ImportedTextureSlot>& outSlots,
                          std::vector<std::filesystem::path>& outIgnored,
                          std::string& outError) {
        outSlots.clear();
        outIgnored.clear();

        std::map<std::string, std::filesystem::path> bestBySlot;
        std::map<std::string, int> bestScores;
        std::vector<std::filesystem::path> extraCandidates;

        std::error_code ec;
        const std::string prefResLower = ToLowerAscii(request.PreferredResolution);

        auto considerFile = [&](const std::filesystem::path& p) {
            if (!IsSupportedTextureExt(NormalizedExt(p))) return;
            const std::string slot = ClassifyTextureSlot(p);
            if (slot.empty()) {
                const auto tokens = SplitLowerTokens(PathToUtf8(p.stem()));
                if (!HasAnyToken(tokens, { "thumbnail", "preview", "icon" })) {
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

        if (request.ImportTextures) {
            if (std::filesystem::is_directory(request.SourcePath, ec)) {
                std::vector<std::filesystem::path> files;
                for (std::filesystem::recursive_directory_iterator it(request.SourcePath, std::filesystem::directory_options::skip_permission_denied, ec), end;
                     it != end; it.increment(ec)) {
                    if (!ec && it->is_regular_file(ec)) files.push_back(it->path());
                }
                std::sort(files.begin(), files.end());
                for (const auto& f : files) considerFile(f);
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
            }
        }

        CollectExplicitSlot("Albedo", request.ExplicitTextures.Albedo, bestBySlot, outError);
        CollectExplicitSlot("Normal", request.ExplicitTextures.Normal, bestBySlot, outError);
        CollectExplicitSlot("Roughness", request.ExplicitTextures.Roughness, bestBySlot, outError);
        CollectExplicitSlot("Metallic", request.ExplicitTextures.Metallic, bestBySlot, outError);
        CollectExplicitSlot("AO", request.ExplicitTextures.AO, bestBySlot, outError);
        CollectExplicitSlot("Emissive", request.ExplicitTextures.Emissive, bestBySlot, outError);
        CollectExplicitSlot("ORM", request.ExplicitTextures.ORM, bestBySlot, outError);
        if (!outError.empty()) return;

        const bool hasSeparateRMAO = bestBySlot.count("Roughness") || bestBySlot.count("Metallic") || bestBySlot.count("AO");
        if (hasSeparateRMAO && bestBySlot.count("ORM") && request.ExplicitTextures.ORM.empty()) {
            outIgnored.push_back(bestBySlot["ORM"]);
            bestBySlot.erase("ORM");
        }

        const std::vector<std::string> slotOrder = { "Albedo", "Normal", "Roughness", "Metallic", "AO", "Emissive", "ORM" };
        for (const auto& slotName : slotOrder) {
            const auto it = bestBySlot.find(slotName);
            if (it == bestBySlot.end()) continue;
            const std::filesystem::path dest = texDestDir / it->second.filename();
            std::string vfsRef;
            FileSystem::MakeAssetReference(dest, vfsRef);
            outSlots.push_back({ slotName, it->second, dest, vfsRef });
        }

        if (request.CopyAllTextures) {
            for (const auto& extra : extraCandidates) {
                const std::filesystem::path dest = texDestDir / extra.filename();
                std::string vfsRef;
                FileSystem::MakeAssetReference(dest, vfsRef);
                outSlots.push_back({ "Extra", extra, dest, vfsRef });
            }
        } else {
            for (const auto& extra : extraCandidates) outIgnored.push_back(extra);
        }
    }

    struct ResolvedMaterialSettings {
        bool Textured = false;
        std::string TextureMode = "SeparateMaps";
        std::string AlbedoPath;
        bool UseAlbedoMap = false;
        std::string NormalPath;
        bool UseNormalMap = false;
        std::string RoughnessPath;
        bool UseRoughnessMap = false;
        float Roughness = 0.5f;
        std::string MetallicPath;
        bool UseMetallicMap = false;
        float Metallic = 0.0f;
        std::string AOPath;
        bool UseAOMap = false;
        float AOStrength = 1.0f;
        std::string EmissivePath;
        bool UseEmissiveMap = false;
        glm::vec3 EmissionColor{ 0.0f, 0.0f, 0.0f };
        float EmissionIntensity = 0.0f;
        std::string ORMPath;
        bool UseORMMap = false;
    };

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
            }
        }
        return m;
    }

    std::shared_ptr<AssetBlock> MakePropStr(const std::string& path, const std::string& val) {
        auto b = std::make_shared<AssetBlock>();
        b->Type = "Property";
        b->SetString("path", path);
        b->SetString("kind", "string");
        b->SetString("value", val);
        return b;
    }

    std::shared_ptr<AssetBlock> MakePropBool(const std::string& path, bool val) {
        auto b = std::make_shared<AssetBlock>();
        b->Type = "Property";
        b->SetString("path", path);
        b->SetString("kind", "bool");
        b->SetBool("value", val);
        return b;
    }

    std::shared_ptr<AssetBlock> MakePropInt(const std::string& path, int64_t val) {
        auto b = std::make_shared<AssetBlock>();
        b->Type = "Property";
        b->SetString("path", path);
        b->SetString("kind", "int64");
        b->SetInt64("value", val);
        return b;
    }

    std::shared_ptr<AssetBlock> MakePropFloat(const std::string& path, float val) {
        auto b = std::make_shared<AssetBlock>();
        b->Type = "Property";
        b->SetString("path", path);
        b->SetString("kind", "float");
        b->SetFloat("value", val);
        return b;
    }

    std::shared_ptr<AssetBlock> MakePropVec2(const std::string& path, const glm::vec2& val) {
        auto b = std::make_shared<AssetBlock>();
        b->Type = "Property";
        b->SetString("path", path);
        b->SetString("kind", "vec2");
        b->SetVec2("value", val);
        return b;
    }

    std::shared_ptr<AssetBlock> MakePropVec3(const std::string& path, const glm::vec3& val) {
        auto b = std::make_shared<AssetBlock>();
        b->Type = "Property";
        b->SetString("path", path);
        b->SetString("kind", "vec3");
        b->SetVec3("value", val);
        return b;
    }

    std::shared_ptr<AssetBlock> MakePropVec4(const std::string& path, const glm::vec4& val, const char* kind = "vec4") {
        auto b = std::make_shared<AssetBlock>();
        b->Type = "Property";
        b->SetString("path", path);
        b->SetString("kind", kind);
        b->SetVec4("value", val);
        return b;
    }

    std::shared_ptr<AssetBlock> MakeMeshComponentBlock(const std::string& meshVfsRef,
                                                       const KiteMeshSource& src,
                                                       bool textured) {
        auto comp = std::make_shared<AssetBlock>();
        comp->Type = "Component";
        comp->SetString("type", "MeshInstance3D");
        comp->Children.push_back(MakePropStr("AssetPath", meshVfsRef));
        comp->Children.push_back(MakePropInt("PatternMode", textured ? 0 : src.PatternMode));
        comp->Children.push_back(MakePropFloat("TileScale", src.TileScale));
        comp->Children.push_back(MakePropVec4("Color1", textured ? glm::vec4(1.0f) : src.ColorPrimary));
        comp->Children.push_back(MakePropVec4("Color2", textured ? glm::vec4(0.8f, 0.8f, 0.8f, 1.0f) : src.ColorSecondary));
        return comp;
    }

    std::shared_ptr<AssetBlock> MakeMaterialComponentBlock(const ResolvedMaterialSettings& mat) {
        auto comp = std::make_shared<AssetBlock>();
        comp->Type = "Component";
        comp->SetString("type", "MaterialComponent");
        comp->Children.push_back(MakePropStr("TextureMode", mat.TextureMode));
        comp->Children.push_back(MakePropStr("AlbedoPath", mat.AlbedoPath));
        comp->Children.push_back(MakePropBool("UseAlbedoMap", mat.UseAlbedoMap));
        comp->Children.push_back(MakePropVec4("AlbedoColor", glm::vec4(1.0f)));
        comp->Children.push_back(MakePropStr("NormalPath", mat.NormalPath));
        comp->Children.push_back(MakePropBool("UseNormalMap", mat.UseNormalMap));
        comp->Children.push_back(MakePropFloat("NormalStrength", 1.0f));
        comp->Children.push_back(MakePropStr("RoughnessPath", mat.RoughnessPath));
        comp->Children.push_back(MakePropBool("UseRoughnessMap", mat.UseRoughnessMap));
        comp->Children.push_back(MakePropFloat("Roughness", mat.Roughness));
        comp->Children.push_back(MakePropStr("MetallicPath", mat.MetallicPath));
        comp->Children.push_back(MakePropBool("UseMetallicMap", mat.UseMetallicMap));
        comp->Children.push_back(MakePropFloat("Metallic", mat.Metallic));
        comp->Children.push_back(MakePropStr("AOPath", mat.AOPath));
        comp->Children.push_back(MakePropBool("UseAOMap", mat.UseAOMap));
        comp->Children.push_back(MakePropFloat("AOStrength", mat.AOStrength));
        comp->Children.push_back(MakePropStr("EmissivePath", mat.EmissivePath));
        comp->Children.push_back(MakePropBool("UseEmissiveMap", mat.UseEmissiveMap));
        comp->Children.push_back(MakePropVec3("EmissionColor", mat.EmissionColor));
        comp->Children.push_back(MakePropFloat("EmissionIntensity", mat.EmissionIntensity));
        comp->Children.push_back(MakePropStr("ORMPath", mat.ORMPath));
        comp->Children.push_back(MakePropBool("UseORMMap", mat.UseORMMap));
        comp->Children.push_back(MakePropVec2("UVScale", glm::vec2(1.0f)));
        comp->Children.push_back(MakePropVec2("UVOffset", glm::vec2(0.0f)));
        comp->Children.push_back(MakePropStr("SurfaceType", "Opaque"));
        comp->Children.push_back(MakePropStr("CullMode", "Back"));
        comp->Children.push_back(MakePropFloat("AlphaCutoff", 0.5f));
        comp->Children.push_back(MakePropBool("DepthWrite", true));
        return comp;
    }

    std::shared_ptr<AssetBlock> MakePrefabNodeBlock(u64 nodeUUID,
                                                    u64 parentUUID,
                                                    const std::string& tag,
                                                    const glm::vec3& translation,
                                                    const glm::quat& rotation,
                                                    const glm::vec3& scale) {
        auto node = std::make_shared<AssetBlock>();
        node->Type = "Node";
        node->SetUInt64("nodeUUID", nodeUUID);
        node->SetUInt64("parentUUID", parentUUID);
        node->SetString("tag", tag);
        node->SetBool("inheritTransform", true);
        node->SetBool("inheritScale", true);

        auto tagComp = std::make_shared<AssetBlock>();
        tagComp->Type = "Component";
        tagComp->SetString("type", "TagComponent");
        tagComp->Children.push_back(MakePropStr("Tag", tag));
        node->Children.push_back(std::move(tagComp));

        auto trComp = std::make_shared<AssetBlock>();
        trComp->Type = "Component";
        trComp->SetString("type", "TransformComponent");
        trComp->Children.push_back(MakePropVec3("Translation", translation));
        trComp->Children.push_back(MakePropVec4("Rotation", glm::vec4(rotation.w, rotation.x, rotation.y, rotation.z), "quat"));
        trComp->Children.push_back(MakePropVec3("Scale", scale));
        node->Children.push_back(std::move(trComp));
        return node;
    }

    bool WritePrefabAsset(const std::filesystem::path& prefabAbsPath,
                          const std::string& assetName,
                          const KiteLoadedPackage& pkg,
                          const std::filesystem::path& meshDestPath,
                          const std::string& meshVfsRef,
                          const ResolvedMaterialSettings& mat,
                          u64& outRootNodeUUID,
                          std::string& outError) {
        AssetDocument doc;
        doc.Kind = AssetKind::Prefab;
        doc.Root = std::make_shared<AssetBlock>();
        doc.Root->Type = "Prefab";
        doc.Root->SetUInt("schemaVersion", 1u);
        doc.Root->SetString("name", assetName);

        const u64 rootNodeUUID = static_cast<u64>(UUID());
        outRootNodeUUID = rootNodeUUID;
        doc.Root->SetUInt64("rootNodeUUID", rootNodeUUID);
        doc.Root->SetUInt64("basePrefabUUID", 0ull);
        doc.Root->SetString("basePrefabRef", "");

        if (!pkg.IsPackage && !pkg.Parts.empty()) {
            const auto& part = pkg.Parts[0];
            auto rootNode = MakePrefabNodeBlock(rootNodeUUID, 0ull, assetName,
                                                glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            rootNode->Children.push_back(MakeMeshComponentBlock(meshVfsRef, part.LoadedMesh.SourceData, mat.Textured));
            if (mat.Textured) rootNode->Children.push_back(MakeMaterialComponentBlock(mat));
            doc.Root->Children.push_back(std::move(rootNode));
        } else {
            auto rootNode = MakePrefabNodeBlock(rootNodeUUID, 0ull, assetName,
                                                glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            doc.Root->Children.push_back(std::move(rootNode));

            for (const auto& part : pkg.Parts) {
                const u64 childNodeUUID = static_cast<u64>(UUID());
                const std::string childTag = part.Name.empty() ? assetName : part.Name;
                auto childNode = MakePrefabNodeBlock(childNodeUUID, rootNodeUUID, childTag,
                                                     part.LocalTranslation, part.LocalRotation, part.LocalScale);
                const std::filesystem::path partAbs = meshDestPath.parent_path() / PathFromUtf8(part.RelativePath);
                std::string partVfsRef = part.RelativePath;
                FileSystem::MakeAssetReference(partAbs, partVfsRef);
                childNode->Children.push_back(MakeMeshComponentBlock(partVfsRef, part.LoadedMesh.SourceData, mat.Textured));
                if (mat.Textured) childNode->Children.push_back(MakeMaterialComponentBlock(mat));
                doc.Root->Children.push_back(std::move(childNode));
            }
        }

        const std::string dslText = AssetDSL::SerializeDocument(doc);
        if (!FileSystem::WriteIdentifiedTextFile(prefabAbsPath, dslText, &outError)) {
            if (outError.empty()) outError = "Failed writing Prefab .kiteasset";
            return false;
        }
        return true;
    }

    std::vector<std::string> BuildMeshSectionLines(const std::string& meshVfsRef,
                                                   const KiteMeshSource& src,
                                                   bool textured) {
        std::ostringstream s1, s2;
        const glm::vec4 c1 = textured ? glm::vec4(1.0f) : src.ColorPrimary;
        const glm::vec4 c2 = textured ? glm::vec4(0.8f, 0.8f, 0.8f, 1.0f) : src.ColorSecondary;
        s1 << "      Color1: [ " << c1.r << " , " << c1.g << " , " << c1.b << " , " << c1.a << " ]";
        s2 << "      Color2: [ " << c2.r << " , " << c2.g << " , " << c2.b << " , " << c2.a << " ]";

        return {
            "      AssetPath: " + meshVfsRef,
            "      PatternMode: " + std::to_string(textured ? 0 : src.PatternMode),
            "      TileScale: " + std::to_string(src.TileScale),
            s1.str(),
            s2.str()
        };
    }

    std::vector<std::string> BuildMaterialSectionLines(const ResolvedMaterialSettings& mat) {
        std::ostringstream emitCol;
        emitCol << "      EmissionColor: [ " << mat.EmissionColor.r << " , "
                << mat.EmissionColor.g << " , " << mat.EmissionColor.b << " ]";
        return {
            "      TextureMode: " + mat.TextureMode,
            "      AlbedoPath: " + mat.AlbedoPath,
            "      UseAlbedoMap: " + std::string(mat.UseAlbedoMap ? "true" : "false"),
            "      AlbedoColor: [ 1 , 1 , 1 , 1 ]",
            "      NormalPath: " + mat.NormalPath,
            "      UseNormalMap: " + std::string(mat.UseNormalMap ? "true" : "false"),
            "      NormalStrength: 1",
            "      RoughnessPath: " + mat.RoughnessPath,
            "      UseRoughnessMap: " + std::string(mat.UseRoughnessMap ? "true" : "false"),
            "      Roughness: " + std::to_string(mat.Roughness),
            "      MetallicPath: " + mat.MetallicPath,
            "      UseMetallicMap: " + std::string(mat.UseMetallicMap ? "true" : "false"),
            "      Metallic: " + std::to_string(mat.Metallic),
            "      AOPath: " + mat.AOPath,
            "      UseAOMap: " + std::string(mat.UseAOMap ? "true" : "false"),
            "      AOStrength: " + std::to_string(mat.AOStrength),
            "      ORMPath: " + mat.ORMPath,
            "      UseORMMap: " + std::string(mat.UseORMMap ? "true" : "false"),
            "      EmissivePath: " + mat.EmissivePath,
            "      UseEmissiveMap: " + std::string(mat.UseEmissiveMap ? "true" : "false"),
            emitCol.str(),
            "      EmissionIntensity: " + std::to_string(mat.EmissionIntensity),
            "      UVScale: [ 1 , 1 ]",
            "      UVOffset: [ 0 , 0 ]",
            "      SurfaceType: Opaque",
            "      CullMode: Back",
            "      AlphaCutoff: 0.5",
            "      DepthWrite: true"
        };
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

    u64 PlaceImportedEntityInSceneData(SceneData& sceneData,
                                       const KiteLoadedPackage& pkg,
                                       const std::filesystem::path& meshDestPath,
                                       const std::string& meshVfsRef,
                                       const ResolvedMaterialSettings& mat,
                                       const std::string& prefabVfsRef,
                                       u64 prefabAssetUUID,
                                       u64 prefabRootNodeUUID,
                                       const std::string& tag,
                                       const glm::vec3& pos,
                                       const glm::vec3& rotEulerDeg,
                                       const glm::vec3& scale) {
        const glm::quat rotQuat = glm::quat(glm::radians(rotEulerDeg));

        auto stampTransform = [](Entity e, const glm::vec3& p, const glm::quat& r, const glm::vec3& s) {
            auto& tr = e.GetComponent<TransformComponent>();
            tr = TransformComponent(p, r, s);
        };

        auto stampPrefabRef = [&](Entity e) {
            if (prefabVfsRef.empty()) return;
            sceneData.StorePassiveSection(e, "PrefabInstanceComponent", {
                "      SourceAssetPath: " + prefabVfsRef,
                "      SourceUUID: " + std::to_string(prefabAssetUUID),
                "      InstanceNodeUUID: " + std::to_string(prefabRootNodeUUID),
                "      IsRoot: true"
            });
        };

        if (!pkg.IsPackage && !pkg.Parts.empty()) {
            const auto& part = pkg.Parts[0];
            Entity e = sceneData.CreateEntity(tag);
            stampTransform(e, pos, rotQuat, scale);
            sceneData.StorePassiveSection(e, "MeshInstance3D",
                BuildMeshSectionLines(meshVfsRef, part.LoadedMesh.SourceData, mat.Textured));
            if (mat.Textured) {
                sceneData.StorePassiveSection(e, "MaterialComponent", BuildMaterialSectionLines(mat));
            }
            stampPrefabRef(e);
            sceneData.UpdateWorldTransforms();
            return static_cast<u64>(e.GetUUID());
        }

        Entity root = sceneData.CreateEntity(tag);
        stampTransform(root, pos, rotQuat, scale);
        stampPrefabRef(root);

        for (const auto& part : pkg.Parts) {
            Entity child = sceneData.CreateEntity(part.Name.empty() ? tag : part.Name);
            stampTransform(child, part.LocalTranslation, part.LocalRotation, part.LocalScale);

            const std::filesystem::path partAbs = meshDestPath.parent_path() / PathFromUtf8(part.RelativePath);
            std::string partVfsRef = part.RelativePath;
            FileSystem::MakeAssetReference(partAbs, partVfsRef);

            sceneData.StorePassiveSection(child, "MeshInstance3D",
                BuildMeshSectionLines(partVfsRef, part.LoadedMesh.SourceData, mat.Textured));
            if (mat.Textured) {
                sceneData.StorePassiveSection(child, "MaterialComponent", BuildMaterialSectionLines(mat));
            }
            child.SetParent(root, false);
        }

        sceneData.UpdateWorldTransforms();
        return static_cast<u64>(root.GetUUID());
    }

} // namespace

    AssetImportResult AssetImporter::Import(const AssetImportRequest& rawRequest) {
        AssetImportResult result{};
        result.DryRun = rawRequest.DryRun;

        std::error_code ec;
        const std::filesystem::path callerCwd = std::filesystem::current_path(ec);
        AssetImportRequest request = rawRequest;
        request.ProjectPath = AbsolutizeFromCallerCwd(request.ProjectPath, callerCwd);
        request.SourcePath = AbsolutizeFromCallerCwd(request.SourcePath, callerCwd);
        request.EnginePluginRoot = AbsolutizeFromCallerCwd(request.EnginePluginRoot, callerCwd);
        request.ExplicitTextures.Albedo = AbsolutizeFromCallerCwd(request.ExplicitTextures.Albedo, callerCwd);
        request.ExplicitTextures.Normal = AbsolutizeFromCallerCwd(request.ExplicitTextures.Normal, callerCwd);
        request.ExplicitTextures.Roughness = AbsolutizeFromCallerCwd(request.ExplicitTextures.Roughness, callerCwd);
        request.ExplicitTextures.Metallic = AbsolutizeFromCallerCwd(request.ExplicitTextures.Metallic, callerCwd);
        request.ExplicitTextures.AO = AbsolutizeFromCallerCwd(request.ExplicitTextures.AO, callerCwd);
        request.ExplicitTextures.Emissive = AbsolutizeFromCallerCwd(request.ExplicitTextures.Emissive, callerCwd);
        request.ExplicitTextures.ORM = AbsolutizeFromCallerCwd(request.ExplicitTextures.ORM, callerCwd);

        if (request.ProjectPath.empty()) {
            result.ErrorMessage = "Missing required ProjectPath (.kiteproj)";
            return result;
        }
        if (request.SourcePath.empty()) {
            result.ErrorMessage = "Missing required SourcePath (model file or pack folder)";
            return result;
        }

        if (!std::filesystem::is_regular_file(request.ProjectPath, ec)) {
            result.ErrorMessage = "Project file does not exist: " + PathToUtf8(request.ProjectPath);
            return result;
        }

        auto project = std::make_shared<Project>();
        ProjectSerializer projSerializer(project);
        if (!projSerializer.Deserialize(request.ProjectPath)) {
            result.ErrorMessage = "Failed to parse project file: " + PathToUtf8(request.ProjectPath);
            return result;
        }

        std::filesystem::path projCanonical = std::filesystem::weakly_canonical(request.ProjectPath, ec);
        result.ProjectPath = (!ec && !projCanonical.empty()) ? projCanonical : request.ProjectPath;
        const std::filesystem::path projectRoot = result.ProjectPath.parent_path();

        std::filesystem::path assetDir = project->GetConfig().AssetDirectory;
        if (assetDir.empty()) assetDir = "Content";
        if (assetDir.is_relative()) assetDir = projectRoot / assetDir;
        assetDir = std::filesystem::weakly_canonical(assetDir, ec);
        if (ec || assetDir.empty()) assetDir = (projectRoot / "Content").lexically_normal();
        result.AssetDirectory = assetDir;

        if (!request.ScenePath.empty() && !request.ScenePath.is_absolute()) {
            const std::filesystem::path cwdScene = (callerCwd / request.ScenePath).lexically_normal();
            if (IsInsideDirectory(assetDir, cwdScene) &&
                (std::filesystem::exists(cwdScene, ec) || request.CreateSceneIfMissing)) {
                request.ScenePath = cwdScene;
            }
        }

        ScopedAssetDirectoryGuard assetDirGuard(assetDir, projectRoot);

        if (!DiscoverModels(request.SourcePath, request.ModelSelector, result.CandidateModels, result.SelectedModelSource, result.ErrorMessage)) {
            return result;
        }

        result.ResolvedName = SanitizeIdentifier(
            request.AssetName.empty() ? PathToUtf8(result.SelectedModelSource.stem()) : request.AssetName);
        result.SpawnedEntityTag = request.EntityTag.empty() ? result.ResolvedName : request.EntityTag;

        const std::filesystem::path meshRel = request.MeshRelativePath.empty()
            ? (std::filesystem::path("models") / (result.ResolvedName + ".kiteasset"))
            : NormalizeExtension(request.MeshRelativePath, ".kiteasset");
        result.MeshDestinationPath = ResolveRelativeInsideRoot(assetDir, meshRel, result.ErrorMessage);
        if (!result.ErrorMessage.empty()) return result;
        FileSystem::MakeAssetReference(result.MeshDestinationPath, result.MeshVfsReference);

        const std::filesystem::path texRelDir = request.TextureRelativeDir.empty()
            ? (std::filesystem::path("textures") / result.ResolvedName)
            : request.TextureRelativeDir;
        const std::filesystem::path texDestDir = ResolveRelativeInsideRoot(assetDir, texRelDir, result.ErrorMessage);
        if (!result.ErrorMessage.empty()) return result;

        if (request.CreatePrefab || !request.PrefabRelativePath.empty()) {
            const std::filesystem::path prefabRel = request.PrefabRelativePath.empty()
                ? (std::filesystem::path("prefabs") / (result.ResolvedName + ".kiteasset"))
                : NormalizeExtension(request.PrefabRelativePath, ".kiteasset");
            result.PrefabDestinationPath = ResolveRelativeInsideRoot(assetDir, prefabRel, result.ErrorMessage);
            if (!result.ErrorMessage.empty()) return result;
            FileSystem::MakeAssetReference(result.PrefabDestinationPath, result.PrefabVfsReference);
        }

        if (!request.ScenePath.empty()) {
            result.ScenePath = ResolveSceneTargetPath(request.ScenePath, assetDir, request.CreateSceneIfMissing, result.ErrorMessage);
            if (!result.ErrorMessage.empty()) return result;
        }

        DiscoverTextures(request, result.SelectedModelSource, texDestDir, result.Textures, result.IgnoredTextures, result.ErrorMessage);
        if (!result.ErrorMessage.empty()) return result;

        if (request.DryRun) {
            result.Success = true;
            return result;
        }

        for (const auto& tex : result.Textures) {
            if (SameExistingFile(tex.SourcePath, tex.DestinationPath)) continue;
            if (request.SkipExisting && std::filesystem::exists(tex.DestinationPath, ec)) continue;
            std::filesystem::create_directories(tex.DestinationPath.parent_path(), ec);
            if (!std::filesystem::copy_file(tex.SourcePath, tex.DestinationPath, std::filesystem::copy_options::overwrite_existing, ec)) {
                result.ErrorMessage = "Failed copying texture '" + PathToUtf8(tex.SourcePath) + "' -> '" +
                                      PathToUtf8(tex.DestinationPath) + "': " + ec.message();
                return result;
            }
        }

        const std::string modelExt = NormalizedExt(result.SelectedModelSource);
        std::filesystem::create_directories(result.MeshDestinationPath.parent_path(), ec);
        if (modelExt == ".kiteasset") {
            if (!SameExistingFile(result.SelectedModelSource, result.MeshDestinationPath) &&
                !(request.SkipExisting && std::filesystem::exists(result.MeshDestinationPath, ec))) {
                if (!std::filesystem::copy_file(result.SelectedModelSource, result.MeshDestinationPath,
                                                std::filesystem::copy_options::overwrite_existing, ec)) {
                    result.ErrorMessage = "Failed copying .kiteasset mesh: " + ec.message();
                    return result;
                }
            }
        } else if (!(request.SkipExisting && std::filesystem::exists(result.MeshDestinationPath, ec))) {
            if (!AssetSerializer::AutoConvertModel(result.SelectedModelSource, result.MeshDestinationPath, request.SplitSubmeshes)) {
                result.ErrorMessage = "AssetSerializer::AutoConvertModel failed for: " + PathToUtf8(result.SelectedModelSource);
                return result;
            }
        }

        const KiteLoadedPackage loadedPkg = AssetSerializer::LoadPackage(result.MeshDestinationPath);
        if (!loadedPkg.Success || loadedPkg.Parts.empty()) {
            result.ErrorMessage = "Converted mesh failed LoadPackage verification: " + PathToUtf8(result.MeshDestinationPath);
            return result;
        }
        result.IsModelPackage = loadedPkg.IsPackage;
        result.MeshPartCount = loadedPkg.Parts.size();

        const ResolvedMaterialSettings matSettings = BuildMaterialSettings(result.Textures);

        u64 prefabAssetUUID = 0ull;
        u64 prefabRootNodeUUID = 0ull;
        if (!result.PrefabDestinationPath.empty()) {
            std::filesystem::create_directories(result.PrefabDestinationPath.parent_path(), ec);
            if (!WritePrefabAsset(result.PrefabDestinationPath, result.ResolvedName, loadedPkg,
                                  result.MeshDestinationPath, result.MeshVfsReference,
                                  matSettings, prefabRootNodeUUID, result.ErrorMessage)) {
                return result;
            }
            FileSystem::ReadFileIdentity(result.PrefabDestinationPath, prefabAssetUUID, nullptr);
        }

        if (!result.ScenePath.empty()) {
            SceneData sceneData;
            sceneData.SetPassiveOnlyDocument(true);

            std::string sceneName = PathToUtf8(result.ScenePath.stem());
            if (std::filesystem::exists(result.ScenePath, ec)) {
                const std::string rawSceneText = StripCarriageReturns(FileSystem::ReadTextFile(result.ScenePath));
                if (rawSceneText.empty() || !SceneDataDocument::Deserialize(rawSceneText, sceneData)) {
                    result.ErrorMessage = "SceneDataDocument::Deserialize failed on: " + PathToUtf8(result.ScenePath);
                    return result;
                }
                sceneName = ExtractSceneHeaderName(rawSceneText, sceneName);
            } else if (!request.CreateSceneIfMissing) {
                result.ErrorMessage = "Target scene does not exist: " + PathToUtf8(result.ScenePath);
                return result;
            }

            if (request.ReplaceExistingEntity) {
                std::vector<Entity> toDestroy;
                auto tagView = sceneData.GetRegistry().view<TagComponent>();
                for (const auto id : tagView) {
                    Entity candidate{ id, &sceneData };
                    if (candidate.GetComponent<TagComponent>().Tag != result.SpawnedEntityTag) continue;
                    const bool isRoot = !candidate.HasComponent<HierarchyComponent>() ||
                                        candidate.GetComponent<HierarchyComponent>().Parent == entt::null;
                    if (isRoot) toDestroy.push_back(candidate);
                }
                for (Entity ent : toDestroy) {
                    sceneData.DestroyEntity(ent);
                }
            }

            result.SpawnedEntityUUID = PlaceImportedEntityInSceneData(
                sceneData, loadedPkg, result.MeshDestinationPath, result.MeshVfsReference,
                matSettings, result.PrefabVfsReference, prefabAssetUUID, prefabRootNodeUUID,
                result.SpawnedEntityTag, request.Position, request.RotationEulerDeg, request.Scale);

            const std::string outSceneText = ReplaceSceneHeaderName(SceneDataDocument::Serialize(sceneData), sceneName);
            std::filesystem::create_directories(result.ScenePath.parent_path(), ec);
            if (!FileSystem::WriteIdentifiedTextFile(result.ScenePath, outSceneText, &result.ErrorMessage)) {
                if (result.ErrorMessage.empty()) {
                    result.ErrorMessage = "Failed writing updated scene: " + PathToUtf8(result.ScenePath);
                }
                return result;
            }
        }

        if (request.RunLint) {
            AssetLintOptions lintOpts{};
            lintOpts.ValidateTextures = true;
            lintOpts.GraphOptions.EnginePluginRoot = request.EnginePluginRoot;
            result.LintReport = AssetLinter::LintProject(result.ProjectPath, lintOpts);
            result.LintExecuted = true;
            result.LintPassed = result.LintReport.Passed();
            result.LintErrorCount = result.LintReport.ErrorCount;
            result.LintWarningCount = result.LintReport.WarningCount;
        }

        result.Success = true;
        return result;
    }

    std::string AssetImportResult::FormatText() const {
        std::ostringstream oss;
        if (!Success) {
            oss << "KiteCooker import FAIL: " << ErrorMessage << "\n";
            return oss.str();
        }
        oss << "KiteCooker import " << (DryRun ? "DRY-RUN PASS" : "PASS")
            << " [" << ResolvedName << "]\n"
            << "  Project:   " << PathToUtf8(ProjectPath) << "\n"
            << "  AssetDir:  " << PathToUtf8(AssetDirectory) << "\n"
            << "  Source:    " << PathToUtf8(SelectedModelSource) << "\n"
            << "  Mesh:      " << PathToUtf8(MeshDestinationPath) << " (vfs=" << MeshVfsReference;
        if (!DryRun) {
            oss << ", package=" << (IsModelPackage ? "true" : "false") << ", parts=" << MeshPartCount;
        }
        oss << ")\n"
            << "  Textures:  " << Textures.size() << " mapped, " << IgnoredTextures.size() << " skipped\n";
        for (const auto& tex : Textures) {
            oss << "    - " << tex.Slot << ": " << tex.VfsReference << " <- " << PathToUtf8(tex.SourcePath) << "\n";
        }
        if (!PrefabDestinationPath.empty()) {
            oss << "  Prefab:    " << PathToUtf8(PrefabDestinationPath) << " (vfs=" << PrefabVfsReference << ")\n";
        }
        if (!ScenePath.empty()) {
            oss << "  Scene:     " << PathToUtf8(ScenePath) << " (tag=" << SpawnedEntityTag;
            if (!DryRun) oss << ", entityUUID=" << SpawnedEntityUUID;
            oss << ")\n";
        }
        if (LintExecuted) {
            oss << "  Lint:      " << (LintPassed ? "PASS" : "FAIL")
                << " (" << LintErrorCount << " errors, " << LintWarningCount << " warnings)\n";
            for (const auto& d : LintReport.Diagnostics) {
                oss << "    [" << (d.Severity == CookGraphDiagnosticSeverity::Error ? "ERROR" : "WARN") << "] "
                    << d.Code << " " << d.TargetPath << ": " << d.Message << "\n";
            }
        }
        return oss.str();
    }

    std::string AssetImportResult::FormatJsonV1() const {
        std::ostringstream out;
        out << "{\"schemaVersion\":1"
            << ",\"status\":\"" << (Success ? "pass" : "fail") << "\""
            << ",\"dryRun\":" << (DryRun ? "true" : "false")
            << ",\"error\":\"" << EscapeJsonString(ErrorMessage) << "\""
            << ",\"projectPath\":\"" << EscapeJsonString(PathToUtf8(ProjectPath)) << "\""
            << ",\"assetDirectory\":\"" << EscapeJsonString(PathToUtf8(AssetDirectory)) << "\""
            << ",\"resolvedName\":\"" << EscapeJsonString(ResolvedName) << "\""
            << ",\"selectedModel\":\"" << EscapeJsonString(PathToUtf8(SelectedModelSource)) << "\""
            << ",\"candidateModels\":[";
        for (size_t i = 0; i < CandidateModels.size(); ++i) {
            if (i > 0) out << ",";
            out << "\"" << EscapeJsonString(PathToUtf8(CandidateModels[i])) << "\"";
        }
        out << "]"
            << ",\"meshDestination\":\"" << EscapeJsonString(PathToUtf8(MeshDestinationPath)) << "\""
            << ",\"meshVfs\":\"" << EscapeJsonString(MeshVfsReference) << "\""
            << ",\"isModelPackage\":" << (IsModelPackage ? "true" : "false")
            << ",\"meshPartCount\":" << MeshPartCount
            << ",\"prefabDestination\":\"" << EscapeJsonString(PathToUtf8(PrefabDestinationPath)) << "\""
            << ",\"prefabVfs\":\"" << EscapeJsonString(PrefabVfsReference) << "\""
            << ",\"scenePath\":\"" << EscapeJsonString(PathToUtf8(ScenePath)) << "\""
            << ",\"spawnedEntityTag\":\"" << EscapeJsonString(SpawnedEntityTag) << "\""
            << ",\"spawnedEntityUUID\":" << SpawnedEntityUUID
            << ",\"textures\":[";
        for (size_t i = 0; i < Textures.size(); ++i) {
            if (i > 0) out << ",";
            const auto& tex = Textures[i];
            out << "{\"slot\":\"" << EscapeJsonString(tex.Slot) << "\""
                << ",\"source\":\"" << EscapeJsonString(PathToUtf8(tex.SourcePath)) << "\""
                << ",\"destination\":\"" << EscapeJsonString(PathToUtf8(tex.DestinationPath)) << "\""
                << ",\"vfs\":\"" << EscapeJsonString(tex.VfsReference) << "\"}";
        }
        out << "]"
            << ",\"ignoredTextures\":[";
        for (size_t i = 0; i < IgnoredTextures.size(); ++i) {
            if (i > 0) out << ",";
            out << "\"" << EscapeJsonString(PathToUtf8(IgnoredTextures[i])) << "\"";
        }
        out << "]"
            << ",\"lintExecuted\":" << (LintExecuted ? "true" : "false")
            << ",\"lintPassed\":" << (LintPassed ? "true" : "false")
            << ",\"lintErrorCount\":" << LintErrorCount
            << ",\"lintWarningCount\":" << LintWarningCount
            << "}";
        return out.str();
    }

} // namespace Kite
