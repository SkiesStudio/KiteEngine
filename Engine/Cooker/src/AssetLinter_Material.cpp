#include <Kite/AssetLinter.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/CookGraph.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/MaterialLayer.hpp>
#include <Kite/MaterialParameterCollection.hpp>
#include <Kite/Path.hpp>
#include <Kite/RHI/RHIMaterialConstants.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/TerrainCooker.hpp>
#include <Kite/TextureDescriptor.hpp>
#include <Kite/Types.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Kite::Detail {
namespace {

std::string LowerAscii(std::string_view sv) {
    std::string out(sv);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

std::string StripQuotes(std::string_view sv) {
    if (sv.size() >= 2u &&
        ((sv.front() == '"' && sv.back() == '"') ||
         (sv.front() == '\'' && sv.back() == '\''))) {
        return std::string(sv.substr(1u, sv.size() - 2u));
    }
    return std::string(sv);
}

std::string NormKey(std::string_view raw) {
    std::string s(raw);
    for (char& c : s) {
        if (c == '\\') c = '/';
    }
    while (s.rfind("./", 0) == 0) s.erase(0, 2);
    while (!s.empty() && s.front() == '/') s.erase(0, 1);
    s = LowerAscii(s);
    if (s.rfind("assets/", 0) == 0) s.erase(0, 7);
    return s;
}

bool TryParseFloatStrict(const std::string& text, float& outVal) {
    if (text.empty()) return false;
    char* end = nullptr;
    const float v = std::strtof(text.c_str(), &end);
    if (end == text.c_str()) return false;
    while (*end != '\0' && std::isspace(static_cast<unsigned char>(*end))) ++end;
    if (*end != '\0') return false;
    outVal = v;
    return true;
}

bool TryParseBoolStrict(const std::string& text, bool& outVal) {
    const std::string lower = LowerAscii(text);
    if (lower == "true" || lower == "1" || lower == "yes") {
        outVal = true;
        return true;
    }
    if (lower == "false" || lower == "0" || lower == "no") {
        outVal = false;
        return true;
    }
    return false;
}

const CookSnapshotFile* ResolveSnapshotAsset(const CookSnapshot& snapshot,
                                             std::string_view rawRef,
                                             const std::filesystem::path& ownerDirRel) {
    if (rawRef.empty()) return nullptr;
    const std::string directKey = NormKey(rawRef);
    if (const auto it = snapshot.FileIndexByKey.find(directKey);
        it != snapshot.FileIndexByKey.end() && it->second < snapshot.Files.size()) {
        return &snapshot.Files[it->second];
    }
    if (!ownerDirRel.empty()) {
        std::string cleaned(rawRef);
        std::replace(cleaned.begin(), cleaned.end(), '\\', '/');
        const std::string joined = NormKey((ownerDirRel / PathFromUtf8(cleaned)).lexically_normal().generic_string());
        if (const auto it = snapshot.FileIndexByKey.find(joined);
            it != snapshot.FileIndexByKey.end() && it->second < snapshot.Files.size()) {
            return &snapshot.Files[it->second];
        }
    }
    return nullptr;
}

std::filesystem::path ResolveShaderDirForMaterialLint(const AssetLintOptions& opts,
                                                        const std::filesystem::path& projectDir) {
    std::error_code ec;
    if (!opts.ShaderDirectory.empty() && std::filesystem::is_directory(opts.ShaderDirectory, ec)) {
        return opts.ShaderDirectory;
    }
    const std::vector<std::filesystem::path> probes = {
        "Engine/Resources/Shaders",
        projectDir / "Resources/Shaders",
        projectDir / "Engine/Resources/Shaders",
        projectDir / "../Engine/Resources/Shaders",
        projectDir / "../../Engine/Resources/Shaders",
        projectDir / "../../../Engine/Resources/Shaders"
    };
    for (const auto& probe : probes) {
        if (!probe.empty() && std::filesystem::is_directory(probe, ec)) return probe;
    }
    return {};
}

struct ParsedMaterialReliefInfo {
    bool ValidDoc = false;
    std::string SurfaceType = "Opaque";
    std::string TextureMode = "SeparateMaps";
    std::string NormalPath;
    std::optional<bool> UseNormalMap;
    bool FlipNormalY = false;
    std::string ORMPath;
    std::optional<bool> UseORMMap;
    std::string HeightPath;
    std::optional<bool> UseHeightMap;
    bool PackORMHeightInAlpha = false;
    std::string ReliefModeStr = "None";
    MaterialReliefMode ReliefMode = MaterialReliefMode::None;
    float HeightScale = MaterialParameterBounds::DefaultHeightScale;
    bool HasHeightScale = false;
    bool BadHeightScale = false;
    int ParallaxMinSteps = MaterialParameterBounds::DefaultParallaxMinSteps;
    int ParallaxMaxSteps = MaterialParameterBounds::DefaultParallaxMaxSteps;
    bool BadParallaxSteps = false;
    float ParallaxReferencePlane = MaterialParameterBounds::DefaultParallaxReferencePlane;
    bool BadParallaxRef = false;
    float POMSelfShadowStrength = MaterialParameterBounds::DefaultPOMSelfShadowStrength;
    bool BadPOMShadow = false;
    float DisplacementMagnitude = MaterialParameterBounds::DefaultDisplacementMagnitude;
    bool HasDisplacementMagnitude = false;
    bool BadDisplacementMagnitude = false;
    float DisplacementCenter = MaterialParameterBounds::DefaultDisplacementCenter;
    bool BadDisplacementCenter = false;
};

ParsedMaterialReliefInfo ParseMaterialReliefInfo(const std::filesystem::path& absPath) {
    ParsedMaterialReliefInfo info;
    const std::string text = FileSystem::ReadTextFile(absPath);
    AssetDocument doc;
    std::string err;
    if (!AssetDSL::ParseSource(text, doc, &err) || !doc.Root || doc.Kind != AssetKind::Material) {
        return info;
    }
    info.ValidDoc = true;

    auto scanBlock = [&](auto& self, const AssetBlock& blk) -> void {
        for (const auto& prop : blk.Properties) {
            const std::string k = LowerAscii(prop.Key);
            const std::string v = StripQuotes(prop.AsString());
            if (k == "surfacetype" && !v.empty()) {
                info.SurfaceType = v;
            } else if (k == "texturemode" && !v.empty()) {
                info.TextureMode = v;
            } else if (k == "normalmap" || k == "normalpath") {
                info.NormalPath = v;
            } else if (k == "usenormalmap") {
                bool b = false;
                if (TryParseBoolStrict(v, b)) info.UseNormalMap = b;
            } else if (k == "flipnormaly") {
                bool b = false;
                if (TryParseBoolStrict(v, b)) info.FlipNormalY = b;
            } else if ((k == "ormmap" || k == "ormpath") && !v.empty()) {
                info.ORMPath = v;
            } else if (k == "useormmap") {
                bool b = false;
                if (TryParseBoolStrict(v, b)) info.UseORMMap = b;
            } else if (k == "heightmap" || k == "heightpath") {
                info.HeightPath = v;
            } else if (k == "useheightmap") {
                bool b = false;
                if (TryParseBoolStrict(v, b)) info.UseHeightMap = b;
            } else if (k == "packormheightinalpha") {
                bool b = false;
                if (TryParseBoolStrict(v, b)) info.PackORMHeightInAlpha = b;
            } else if (k == "reliefmode" && !v.empty()) {
                info.ReliefModeStr = v;
                info.ReliefMode = StringToMaterialReliefMode(v);
            } else if (k == "heightscale") {
                info.HasHeightScale = true;
                float f = 0.0f;
                if (!TryParseFloatStrict(v, f) || !std::isfinite(f)) info.BadHeightScale = true;
                else info.HeightScale = f;
            } else if (k == "parallaxminsteps") {
                float f = 0.0f;
                if (!TryParseFloatStrict(v, f) || !std::isfinite(f)) info.BadParallaxSteps = true;
                else info.ParallaxMinSteps = static_cast<int>(std::lround(f));
            } else if (k == "parallaxmaxsteps") {
                float f = 0.0f;
                if (!TryParseFloatStrict(v, f) || !std::isfinite(f)) info.BadParallaxSteps = true;
                else info.ParallaxMaxSteps = static_cast<int>(std::lround(f));
            } else if (k == "parallaxreferenceplane") {
                float f = 0.0f;
                if (!TryParseFloatStrict(v, f) || !std::isfinite(f)) info.BadParallaxRef = true;
                else info.ParallaxReferencePlane = f;
            } else if (k == "pomselfshadowstrength") {
                float f = 0.0f;
                if (!TryParseFloatStrict(v, f) || !std::isfinite(f)) info.BadPOMShadow = true;
                else info.POMSelfShadowStrength = f;
            } else if (k == "displacementmagnitude") {
                info.HasDisplacementMagnitude = true;
                float f = 0.0f;
                if (!TryParseFloatStrict(v, f) || !std::isfinite(f)) info.BadDisplacementMagnitude = true;
                else info.DisplacementMagnitude = f;
            } else if (k == "displacementcenter") {
                float f = 0.0f;
                if (!TryParseFloatStrict(v, f) || !std::isfinite(f)) info.BadDisplacementCenter = true;
                else info.DisplacementCenter = f;
            }
        }
        for (const auto& c : blk.Children) {
            if (c) self(self, *c);
        }
    };
    scanBlock(scanBlock, *doc.Root);
    return info;
}

bool ValidateReliefBoundsForMaterial(const std::string& relPath,
                                     const ParsedMaterialReliefInfo& info,
                                     const std::vector<std::string>& prov,
                                     std::vector<CookGraphDiagnostic>& outDiagnostics) {
    bool anyErr = false;
    auto pushErr = [&](const char* code, const std::string& field, const std::string& target, const std::string& msg) {
        outDiagnostics.push_back(CookGraphDiagnostic{
            CookGraphDiagnosticSeverity::Error, code, relPath, field, target, msg, prov
        });
        anyErr = true;
    };

    if (info.BadHeightScale ||
        info.HeightScale < MaterialParameterBounds::MinHeightScale ||
        info.HeightScale > MaterialParameterBounds::MaxHeightScale) {
        pushErr("M005", "HeightScale", std::to_string(info.HeightScale),
                "Material HeightScale must be finite and within [0, 0.25]");
    }
    if (info.BadParallaxSteps ||
        info.ParallaxMinSteps < MaterialParameterBounds::MinParallaxSteps ||
        info.ParallaxMaxSteps > MaterialParameterBounds::MaxParallaxSteps ||
        info.ParallaxMinSteps > info.ParallaxMaxSteps) {
        pushErr("M005", "ParallaxSteps",
                std::to_string(info.ParallaxMinSteps) + ".." + std::to_string(info.ParallaxMaxSteps),
                "Material ParallaxMinSteps/MaxSteps must satisfy 1 <= MinSteps <= MaxSteps <= 64");
    }
    if (info.BadParallaxRef ||
        info.ParallaxReferencePlane < MaterialParameterBounds::MinParallaxReferencePlane ||
        info.ParallaxReferencePlane > MaterialParameterBounds::MaxParallaxReferencePlane) {
        pushErr("M005", "ParallaxReferencePlane", std::to_string(info.ParallaxReferencePlane),
                "Material ParallaxReferencePlane must be finite and within [0, 1]");
    }
    if (info.BadPOMShadow ||
        info.POMSelfShadowStrength < MaterialParameterBounds::MinPOMSelfShadowStrength ||
        info.POMSelfShadowStrength > MaterialParameterBounds::MaxPOMSelfShadowStrength) {
        pushErr("M005", "POMSelfShadowStrength", std::to_string(info.POMSelfShadowStrength),
                "Material POMSelfShadowStrength must be finite and within [0, 1]");
    }
    if (info.BadDisplacementMagnitude ||
        info.DisplacementMagnitude < MaterialParameterBounds::MinDisplacementMagnitude ||
        info.DisplacementMagnitude > MaterialParameterBounds::MaxDisplacementMagnitude) {
        pushErr("M007", "DisplacementMagnitude", std::to_string(info.DisplacementMagnitude),
                "Material DisplacementMagnitude exceeds [0, 2.0] meter safety bound or is non-finite");
    } else if (info.DisplacementMagnitude > 0.5f) {
        outDiagnostics.push_back(CookGraphDiagnostic{
            CookGraphDiagnosticSeverity::Warning, "M011", relPath,
            "DisplacementMagnitude", std::to_string(info.DisplacementMagnitude),
            "Material DisplacementMagnitude > 0.5 m (" + std::to_string(info.DisplacementMagnitude) +
                " m); verify cm->m unit calibration",
            prov
        });
    }
    if (info.BadDisplacementCenter ||
        info.DisplacementCenter < MaterialParameterBounds::MinDisplacementCenter ||
        info.DisplacementCenter > MaterialParameterBounds::MaxDisplacementCenter) {
        pushErr("M005", "DisplacementCenter", std::to_string(info.DisplacementCenter),
                "Material DisplacementCenter must be finite and within [0, 1]");
    }
    return !anyErr;
}

bool ContainsAnyToken(std::string_view lowerText, std::initializer_list<std::string_view> tokens) {
    for (std::string_view tok : tokens) {
        if (lowerText.find(tok) != std::string_view::npos) return true;
    }
    return false;
}

bool CheckMaterialGraphRelief(const std::string& relPath,
                              const std::filesystem::path& absPath,
                              const CookSnapshot& snapshot,
                              const std::filesystem::path& ownerDirRel,
                              const std::vector<std::string>& prov,
                              std::vector<CookGraphDiagnostic>& outDiagnostics) {
    const std::string text = FileSystem::ReadTextFile(absPath);
    MaterialGraphDocument doc;
    MaterialGraphDiagnostic diag;
    if (!MaterialGraph::Parse(text, doc, &diag)) {
        return false; // Not a MaterialGraph document (or M001 handles syntax errors)
    }
    auto getStringProp = [](const MaterialGraphNode& n, std::string_view key) -> std::string {
        for (const auto& p : n.Properties) {
            if (p.Name == key) {
                if (const auto* s = std::get_if<std::string>(&p.Value)) return *s;
            }
        }
        return {};
    };
    for (const auto& node : doc.Nodes) {
        if (node.Type == "ParallaxOcclusionMapping") {
            for (const auto& prop : node.Properties) {
                if (prop.Name == "colorSpace") {
                    if (const auto* s = std::get_if<std::string>(&prop.Value)) {
                        const std::string lower = LowerAscii(*s);
                        if (!lower.empty() && lower != "linear" && lower != "data") {
                            outDiagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Error, "M005", relPath,
                                "Node[" + std::to_string(node.ID) + "].colorSpace", *s,
                                "ParallaxOcclusionMapping height texture must use Linear/Data colorSpace, not '" + *s + "'",
                                prov
                            });
                        }
                    }
                }
            }
        } else if (node.Type == "CollectionParameter") {
            const std::string collPath = getStringProp(node, "collectionPath");
            const std::string paramName = getStringProp(node, "parameterName");
            const std::string paramKind = getStringProp(node, "parameterKind");
            const CookSnapshotFile* collFile = ResolveSnapshotAsset(snapshot, collPath, ownerDirRel);
            if (!collFile || AssetDSL::PeekAssetKindFromFile(collFile->AbsolutePath) != AssetKind::MaterialParameterCollection) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error, "M012", relPath,
                    "Node[" + std::to_string(node.ID) + "].collectionPath", collPath,
                    "CollectionParameter references missing or invalid MaterialParameterCollection '" + collPath + "'",
                    prov
                });
            } else if (!paramName.empty()) {
                MaterialParameterCollectionDocument mpcDoc;
                std::string mpcErr;
                if (MaterialParameterCollectionCodec::Load(collFile->AbsolutePath, mpcDoc, &mpcErr)) {
                    const bool expectVec = (LowerAscii(paramKind) == "vector");
                    const auto idx = expectVec ? mpcDoc.FindVectorIndex(paramName) : mpcDoc.FindScalarIndex(paramName);
                    if (!idx.has_value()) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "M012", relPath,
                            "Node[" + std::to_string(node.ID) + "].parameterName", paramName,
                            "CollectionParameter references unknown " + std::string(expectVec ? "Vector" : "Scalar") +
                                " parameter '" + paramName + "' in '" + collPath + "'",
                            prov
                        });
                    }
                }
            }
        }
    }
    for (const auto& param : doc.Parameters) {
        if (param.Default.Type != MaterialValueType::Float || param.Default.Components.empty()) continue;
        const float val = param.Default.Components[0];
        if (!std::isfinite(val)) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error, "M005", relPath,
                param.Name, "NaN/Inf",
                "MaterialGraph relief parameter '" + param.Name + "' default value is non-finite",
                prov
            });
            continue;
        }
        if (param.Name == "HeightScale" &&
            (val < MaterialParameterBounds::MinHeightScale || val > MaterialParameterBounds::MaxHeightScale)) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error, "M005", relPath,
                param.Name, std::to_string(val),
                "MaterialGraph HeightScale must lie within [0, 0.25]",
                prov
            });
        } else if (param.Name == "DisplacementMagnitude") {
            if (val < MaterialParameterBounds::MinDisplacementMagnitude || val > MaterialParameterBounds::MaxDisplacementMagnitude) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error, "M007", relPath,
                    param.Name, std::to_string(val),
                    "MaterialGraph DisplacementMagnitude must lie within [0, 2.0] meters",
                    prov
                });
            } else if (val > 0.5f) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning, "M011", relPath,
                    param.Name, std::to_string(val),
                    "MaterialGraph DisplacementMagnitude > 0.5 m (" + std::to_string(val) +
                        " m); verify cm->m unit calibration",
                    prov
                });
            }
        }
    }
    return true;
}

} // namespace

void ValidateM51MaterialAssets(const CookSnapshot& snapshot,
                               const CookGraph& graph,
                               const AssetLintOptions& options,
                               bool isShippingProfile,
                               std::vector<CookGraphDiagnostic>& outDiagnostics) {
    const std::string projName = snapshot.ProjectPath.filename().empty()
        ? PathToUtf8(snapshot.ProjectPath)
        : PathToUtf8(snapshot.ProjectPath.filename());
    const std::vector<std::string> projProv{ projName };

    auto findProv = [&](const std::string& normKey, const std::string& relPath) -> std::vector<std::string> {
        if (const auto it = graph.ProvenanceByAsset.find(normKey);
            it != graph.ProvenanceByAsset.end() && !it->second.empty()) {
            return it->second;
        }
        return { relPath };
    };

    // 1. M005 + M007: Reachable Material & MaterialGraph Relief / Displacement checks
    for (const auto& relPath : graph.ReachableRuntimeAssets) {
        const std::string normKey = NormKey(relPath);
        const auto idxIt = snapshot.FileIndexByKey.find(normKey);
        if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) continue;
        const CookSnapshotFile& file = snapshot.Files[idxIt->second];
        if (LowerAscii(PathToUtf8(PathFromUtf8(file.RelativePath).extension())) != ".kiteasset") continue;

        const AssetKind kind = AssetDSL::PeekAssetKindFromFile(file.AbsolutePath);
        if (kind != AssetKind::Material) continue;

        const std::vector<std::string> prov = findProv(normKey, file.RelativePath);
        const std::filesystem::path ownerDirRel = PathFromUtf8(file.RelativePath).parent_path();

        if (CheckMaterialGraphRelief(file.RelativePath, file.AbsolutePath, snapshot, ownerDirRel, prov, outDiagnostics)) {
            continue;
        }

        const ParsedMaterialReliefInfo info = ParseMaterialReliefInfo(file.AbsolutePath);
        if (!info.ValidDoc) continue;

        ValidateReliefBoundsForMaterial(file.RelativePath, info, prov, outDiagnostics);

        // M009: Normal-Y convention consistency warning
        if (!info.NormalPath.empty() && info.UseNormalMap.value_or(true)) {
            const std::string nLower = LowerAscii(info.NormalPath);
            const bool looksDX = ContainsAnyToken(nLower, {"_dx.", "_dx_", "normaldx", "normal_dx", "directx"});
            const bool looksGL = ContainsAnyToken(nLower, {"_gl.", "_gl_", "normalgl", "normal_gl", "opengl"});
            if (looksDX && !info.FlipNormalY) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning, "M009", file.RelativePath,
                    "FlipNormalY", info.NormalPath,
                    "DirectX-convention normal map '" + info.NormalPath + "' has FlipNormalY = false (suspected inverted green channel)",
                    prov
                });
            } else if (looksGL && info.FlipNormalY) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning, "M009", file.RelativePath,
                    "FlipNormalY", info.NormalPath,
                    "OpenGL-convention normal map '" + info.NormalPath + "' has FlipNormalY = true (unintended green channel inversion)",
                    prov
                });
            }
        }

        const bool hasHeightPath = !info.HeightPath.empty() && info.UseHeightMap.value_or(true);
        const bool hasOrmFallback = info.PackORMHeightInAlpha && !info.ORMPath.empty() && info.UseORMMap.value_or(true);
        const bool hasHeightSource = hasHeightPath || hasOrmFallback;

        if (info.ReliefMode != MaterialReliefMode::None && !hasHeightSource) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error, "M005", file.RelativePath,
                "ReliefMode", info.ReliefModeStr,
                "Material specifies ReliefMode '" + info.ReliefModeStr +
                    "' without an active HeightMap or PackORMHeightInAlpha ORM texture",
                prov
            });
        }
        if (hasHeightPath) {
            const CookSnapshotFile* heightFile = ResolveSnapshotAsset(snapshot, info.HeightPath, ownerDirRel);
            if (!heightFile) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error, "M005", file.RelativePath,
                    "HeightPath", info.HeightPath,
                    "Material HeightPath '" + info.HeightPath + "' is missing from project assets",
                    prov
                });
            } else if (LowerAscii(PathToUtf8(PathFromUtf8(heightFile->RelativePath).extension())) == ".kiteasset" &&
                       AssetDSL::PeekAssetKindFromFile(heightFile->AbsolutePath) == AssetKind::Texture) {
                TextureDescriptor texDesc;
                if (TextureDescriptor::Deserialize(FileSystem::ReadTextFile(heightFile->AbsolutePath), texDesc)) {
                    const std::string tLower = LowerAscii(texDesc.Type);
                    if (tLower == "color" || tLower == "srgb" || tLower == "albedo") {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "M005", file.RelativePath,
                            "HeightPath", info.HeightPath,
                            "Material HeightMap texture '" + info.HeightPath + "' uses sRGB/Color descriptor type ('" +
                                texDesc.Type + "'); height maps must be Linear/Data",
                            prov
                        });
                    }
                }
            }
        }

        // M007: Tessellation safety checks
        const std::string surfLower = LowerAscii(info.SurfaceType);
        const bool isForwardOnlySurface = (surfLower == "transparent" || surfLower == "additive");
        if (info.ReliefMode == MaterialReliefMode::NaniteTessellation) {
            if (isForwardOnlySurface) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning, "M007", file.RelativePath,
                    "ReliefMode", info.SurfaceType,
                    "Material requests NaniteTessellation on '" + info.SurfaceType +
                        "' surface; transparent/additive draws fall back to non-tessellated relief",
                    prov
                });
            }
            if (info.DisplacementMagnitude <= 1e-5f) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning, "M007", file.RelativePath,
                    "DisplacementMagnitude", "0",
                    "Material selects NaniteTessellation with DisplacementMagnitude == 0",
                    prov
                });
            }
        } else if (info.ReliefMode == MaterialReliefMode::None && info.DisplacementMagnitude > 1e-5f) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Warning, "M007", file.RelativePath,
                "DisplacementMagnitude", std::to_string(info.DisplacementMagnitude),
                "Material sets DisplacementMagnitude > 0 while ReliefMode is None",
                prov
            });
        }
    }

    // 2. M006 (+ M007 terrain): Terrain linked Material asset & height/relief consistency
    for (const auto& relPath : graph.ReachableRuntimeAssets) {
        const std::string normKey = NormKey(relPath);
        const auto idxIt = snapshot.FileIndexByKey.find(normKey);
        if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) continue;
        const CookSnapshotFile& sceneFile = snapshot.Files[idxIt->second];
        if (LowerAscii(PathToUtf8(PathFromUtf8(sceneFile.RelativePath).extension())) != ".kitescene") continue;

        const std::string sceneText = FileSystem::ReadTextFile(sceneFile.AbsolutePath);
        if (sceneText.find(kTerrainPluginPassiveSection) == std::string::npos) continue;

        SceneData sceneData;
        sceneData.SetPassiveOnlyDocument(true);
        if (!SceneDataDocument::Deserialize(sceneText, sceneData)) continue;
        const std::vector<std::string> baseProv = findProv(normKey, sceneFile.RelativePath);

        auto& reg = sceneData.GetRegistry();
        for (auto entHandle : reg.view<IDComponent, TransformComponent>()) {
            Entity ent{ entHandle, &sceneData };
            const auto* passive = sceneData.GetPassiveSections(ent);
            if (!passive) continue;
            for (const auto& sec : *passive) {
                if (sec.SectionName != kTerrainPluginPassiveSection) continue;
                std::string payloadHex, payloadText;
                for (const auto& line : sec.Lines) {
                    const size_t colon = line.find(':');
                    if (colon == std::string::npos) continue;
                    std::string key = line.substr(0, colon);
                    const size_t kStart = key.find_first_not_of(" \t\r\n");
                    const size_t kEnd = key.find_last_not_of(" \t\r\n");
                    key = (kStart == std::string::npos) ? "" : key.substr(kStart, kEnd - kStart + 1);
                    if (key == "Payload") {
                        payloadHex = line.substr(colon + 1);
                        const size_t first = payloadHex.find_first_not_of(" \t\r\n");
                        payloadHex = (first == std::string::npos) ? "" : payloadHex.substr(first);
                        break;
                    }
                }
                ParsedPassiveTerrainV2 parsed{};
                if (payloadHex.empty() || !TerrainCooker::HexDecode(payloadHex, payloadText) ||
                    !TerrainCooker::ParsePassiveTerrainV2Payload(payloadText, parsed) || parsed.IsLegacyV1) {
                    continue;
                }
                const CookSnapshotFile* ktdcFile = ResolveSnapshotAsset(
                    snapshot, parsed.DataPath, PathFromUtf8(sceneFile.RelativePath).parent_path());
                if (!ktdcFile) continue;

                const auto bytes = FileSystem::ReadBinaryFile(ktdcFile->AbsolutePath);
                ParsedTerrainKtdc ktdc{};
                if (bytes.empty() || !TerrainCooker::ParseKtdcTerrain(bytes, ktdc, nullptr)) continue;
                const std::filesystem::path ktdcDirRel = PathFromUtf8(ktdcFile->RelativePath).parent_path();

                for (size_t li = 0; li < ktdc.Layers.size(); ++li) {
                    const auto& l = ktdc.Layers[li];
                    const std::string field = "TerrainKTDC.Layers[" + std::to_string(li) + "]";
                    if (!std::isfinite(l.HeightScale) || l.HeightScale < 0.0f ||
                        l.HeightScale > MaterialParameterBounds::MaxHeightScale ||
                        !std::isfinite(l.NormalStrength) || l.NormalStrength < 0.0f ||
                        l.NormalStrength > MaterialParameterBounds::MaxNormalStrength) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "M006", ktdcFile->RelativePath,
                            field, l.Name,
                            "Terrain layer '" + l.Name + "' has out-of-range HeightScale or NormalStrength",
                            baseProv
                        });
                    }
                    if (!std::isfinite(l.DisplacementMagnitude) || l.DisplacementMagnitude < 0.0f ||
                        l.DisplacementMagnitude > MaterialParameterBounds::MaxDisplacementMagnitude) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "M007", ktdcFile->RelativePath,
                            field + ".DisplacementMagnitude", std::to_string(l.DisplacementMagnitude),
                            "Terrain layer '" + l.Name + "' DisplacementMagnitude exceeds [0, 2.0]m bound",
                            baseProv
                        });
                    }
                    if (l.MaterialPath.empty()) continue;

                    const CookSnapshotFile* matFile = ResolveSnapshotAsset(snapshot, l.MaterialPath, ktdcDirRel);
                    if (!matFile) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "M006", ktdcFile->RelativePath,
                            field + ".MaterialPath", l.MaterialPath,
                            "Terrain layer '" + l.Name + "' references missing Material asset '" + l.MaterialPath + "'",
                            baseProv
                        });
                        continue;
                    }
                    const AssetKind matKind = AssetDSL::PeekAssetKindFromFile(matFile->AbsolutePath);
                    if (matKind != AssetKind::Material &&
                        matKind != AssetKind::MaterialInstance) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "M006", ktdcFile->RelativePath,
                            field + ".MaterialPath", l.MaterialPath,
                            "Terrain layer '" + l.Name + "' MaterialPath does not point to a Material or MaterialInstance",
                            baseProv
                        });
                        continue;
                    }
                    if (l.SyncFromMaterialAsset && matKind == AssetKind::Material) {
                        const ParsedMaterialReliefInfo matRelief = ParseMaterialReliefInfo(matFile->AbsolutePath);
                        if (matRelief.ValidDoc) {
                            const bool heightDrifted = NormKey(matRelief.HeightPath) != NormKey(l.HeightPath);
                            const bool modeDrifted = static_cast<uint32_t>(matRelief.ReliefMode) != l.ReliefMode;
                            if (heightDrifted || modeDrifted) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Warning, "M006", ktdcFile->RelativePath,
                                    field + ".MaterialPath", l.MaterialPath,
                                    "Linked Terrain layer '" + l.Name + "' relief metadata is out of sync with '" +
                                        l.MaterialPath + "' (re-sync or export scene before shipping)",
                                    baseProv
                                });
                            }
                        }
                    }
                }
            }
        }
    }

    // 2B. M010 (+ M011): Reachable MaterialInstance parent/override validation
    for (const auto& relPath : graph.ReachableRuntimeAssets) {
        const std::string normKey = NormKey(relPath);
        const auto idxIt = snapshot.FileIndexByKey.find(normKey);
        if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) continue;
        const CookSnapshotFile& file = snapshot.Files[idxIt->second];
        if (LowerAscii(PathToUtf8(PathFromUtf8(file.RelativePath).extension())) != ".kiteasset") continue;
        if (AssetDSL::PeekAssetKindFromFile(file.AbsolutePath) != AssetKind::MaterialInstance) continue;

        const std::vector<std::string> prov = findProv(normKey, file.RelativePath);
        const std::filesystem::path ownerDirRel = PathFromUtf8(file.RelativePath).parent_path();

        MaterialInstanceDocument instDoc{};
        MaterialGraphDiagnostic instDiag{};
        if (!MaterialInstanceCodec::Load(file.AbsolutePath, instDoc, &instDiag)) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error, "M010", file.RelativePath,
                "MaterialInstance", file.RelativePath,
                "Failed to parse MaterialInstance: " + instDiag.Message,
                prov
            });
            continue;
        }

        if (const auto dispIt = instDoc.ScalarOverrides.find("DisplacementMagnitude");
            dispIt != instDoc.ScalarOverrides.end() && !dispIt->second.Components.empty()) {
            const float d = dispIt->second.Components[0];
            if (!std::isfinite(d) || d < MaterialParameterBounds::MinDisplacementMagnitude ||
                d > MaterialParameterBounds::MaxDisplacementMagnitude) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error, "M007", file.RelativePath,
                    "DisplacementMagnitude", std::to_string(d),
                    "MaterialInstance DisplacementMagnitude exceeds [0, 2.0] meter safety bound",
                    prov
                });
            } else if (d > 0.5f) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning, "M011", file.RelativePath,
                    "DisplacementMagnitude", std::to_string(d),
                    "MaterialInstance DisplacementMagnitude > 0.5 m (" + std::to_string(d) +
                        " m); verify cm->m unit calibration",
                    prov
                });
            }
        }

        auto lookupFn = [&](std::string_view refPath, UUID) -> MaterialInstanceLoadedAsset {
            MaterialInstanceLoadedAsset loaded{};
            if (const MaterialGraphDocument* builtin = BuiltinMasterMaterials::FindBuiltin(refPath)) {
                loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Graph;
                loaded.CanonicalPath = std::string(refPath);
                loaded.IdentityUUID = builtin->Identity;
                loaded.Graph = *builtin;
                return loaded;
            }
            const CookSnapshotFile* target = ResolveSnapshotAsset(snapshot, refPath, ownerDirRel);
            if (!target) {
                loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Missing;
                loaded.ErrorMessage = "Missing parent asset: " + std::string(refPath);
                return loaded;
            }
            const AssetKind tKind = AssetDSL::PeekAssetKindFromFile(target->AbsolutePath);
            if (tKind == AssetKind::MaterialInstance) {
                MaterialGraphDiagnostic d;
                if (MaterialInstanceCodec::Load(target->AbsolutePath, loaded.Instance, &d)) {
                    loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Instance;
                    loaded.CanonicalPath = target->RelativePath;
                    loaded.IdentityUUID = loaded.Instance.Identity;
                } else {
                    loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Invalid;
                    loaded.ErrorMessage = d.Message;
                }
            } else if (tKind == AssetKind::Material) {
                MaterialGraphDiagnostic d;
                if (MaterialGraph::Load(target->AbsolutePath, loaded.Graph, &d)) {
                    loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Graph;
                    loaded.CanonicalPath = target->RelativePath;
                    loaded.IdentityUUID = loaded.Graph.Identity;
                } else {
                    loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Invalid;
                    loaded.ErrorMessage = d.Message;
                }
            } else {
                loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Invalid;
                loaded.ErrorMessage = "Parent asset is neither MaterialGraph nor MaterialInstance";
            }
            return loaded;
        };

        for (size_t li = 0; li < instDoc.LayerStack.size(); ++li) {
            const auto& layerEntry = instDoc.LayerStack[li];
            const std::string fieldPrefix = "LayerStack[" + std::to_string(li) + "]";
            if (layerEntry.LayerAssetPath.empty()) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error, "M013", file.RelativePath,
                    fieldPrefix + ".layerAsset", "",
                    "MaterialInstance LayerStack entry is missing layerAsset path",
                    prov
                });
            } else if (!MaterialLayerRegistry::IsBuiltinLayerPath(layerEntry.LayerAssetPath)) {
                const CookSnapshotFile* layerTarget = ResolveSnapshotAsset(snapshot, layerEntry.LayerAssetPath, ownerDirRel);
                if (!layerTarget) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error, "M013", file.RelativePath,
                        fieldPrefix + ".layerAsset", layerEntry.LayerAssetPath,
                        "MaterialInstance LayerStack references missing MaterialLayer '" + layerEntry.LayerAssetPath + "'",
                        prov
                    });
                } else if (AssetDSL::PeekAssetKindFromFile(layerTarget->AbsolutePath) != AssetKind::MaterialLayer) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error, "M013", file.RelativePath,
                        fieldPrefix + ".layerAsset", layerEntry.LayerAssetPath,
                        "MaterialInstance LayerStack layerAsset '" + layerEntry.LayerAssetPath + "' is not a MaterialLayer asset",
                        prov
                    });
                }
            }

            if (!layerEntry.BlendAssetPath.empty() && !MaterialLayerRegistry::IsBuiltinBlendPath(layerEntry.BlendAssetPath)) {
                const CookSnapshotFile* blendTarget = ResolveSnapshotAsset(snapshot, layerEntry.BlendAssetPath, ownerDirRel);
                if (!blendTarget) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error, "M013", file.RelativePath,
                        fieldPrefix + ".blendAsset", layerEntry.BlendAssetPath,
                        "MaterialInstance LayerStack references missing MaterialLayerBlend '" + layerEntry.BlendAssetPath + "'",
                        prov
                    });
                } else if (AssetDSL::PeekAssetKindFromFile(blendTarget->AbsolutePath) != AssetKind::MaterialLayerBlend) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error, "M013", file.RelativePath,
                        fieldPrefix + ".blendAsset", layerEntry.BlendAssetPath,
                        "MaterialInstance LayerStack blendAsset '" + layerEntry.BlendAssetPath + "' is not a MaterialLayerBlend asset",
                        prov
                    });
                }
            }

            if (!layerEntry.MaskTexturePath.empty() && layerEntry.MaskTexturePath.rfind("builtin://", 0) != 0) {
                if (!ResolveSnapshotAsset(snapshot, layerEntry.MaskTexturePath, ownerDirRel)) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error, "M013", file.RelativePath,
                        fieldPrefix + ".maskTexture", layerEntry.MaskTexturePath,
                        "MaterialInstance LayerStack references missing mask texture '" + layerEntry.MaskTexturePath + "'",
                        prov
                    });
                }
            }
        }

        ResolvedMaterialInstance resolved{};
        MaterialGraphDiagnostic resDiag{};
        bool resolvedOk = false;
        {
            struct ScopedAssetDir {
                std::filesystem::path Prev;
                explicit ScopedAssetDir(const std::filesystem::path& next) : Prev(FileSystem::GetAssetDirectory()) {
                    if (!next.empty()) FileSystem::SetAssetDirectory(next);
                }
                ~ScopedAssetDir() { FileSystem::SetAssetDirectory(Prev); }
            } assetDirGuard(snapshot.AssetDirectory);
            resolvedOk = MaterialInstanceResolver::Resolve(instDoc, file.RelativePath, lookupFn, resolved, &resDiag);
        }
        if (!resolvedOk) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error, "M010", file.RelativePath,
                "ParentMaterialPath", instDoc.ParentMaterialPath,
                "MaterialInstance parent resolution failed: " + resDiag.Message,
                prov
            });
            continue;
        }

        std::unordered_set<std::string> validScalars;
        for (const auto& p : resolved.EffectiveMasterGraph.Parameters) validScalars.insert(p.Name);
        std::unordered_set<std::string> validSwitches;
        std::unordered_set<std::string> validTextures;
        for (const auto& n : resolved.EffectiveMasterGraph.Nodes) {
            for (const auto& prop : n.Properties) {
                if (n.Type == "StaticSwitch" && prop.Name == "name") {
                    if (const auto* s = std::get_if<std::string>(&prop.Value); s && !s->empty()) {
                        validSwitches.insert(*s);
                    }
                } else if (prop.Name == "parameterName") {
                    if (const auto* s = std::get_if<std::string>(&prop.Value); s && !s->empty()) {
                        validTextures.insert(*s);
                    }
                }
            }
        }

        for (const auto& [k, _] : instDoc.ScalarOverrides) {
            if (!validScalars.contains(k)) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning, "M010", file.RelativePath,
                    "ScalarOverrides." + k, k,
                    "MaterialInstance scalar/vector override '" + k + "' is not exposed by Master '" + resolved.RootMasterPath + "'",
                    prov
                });
            }
        }
        for (const auto& [k, _] : instDoc.StaticSwitchOverrides) {
            if (!validSwitches.contains(k)) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning, "M010", file.RelativePath,
                    "StaticSwitchOverrides." + k, k,
                    "MaterialInstance StaticSwitch override '" + k + "' does not exist in Master '" + resolved.RootMasterPath + "'",
                    prov
                });
            }
        }
        for (const auto& [slot, texPath] : instDoc.TextureOverrides) {
            if (!validTextures.contains(slot)) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning, "M010", file.RelativePath,
                    "TextureOverrides." + slot, slot,
                    "MaterialInstance TextureOverride slot '" + slot + "' is not declared in Master '" + resolved.RootMasterPath + "'",
                    prov
                });
            }
            if (!texPath.empty() && texPath.rfind("builtin://", 0) != 0) {
                if (!ResolveSnapshotAsset(snapshot, texPath, ownerDirRel)) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error, "M010", file.RelativePath,
                        "TextureOverrides." + slot, texPath,
                        "MaterialInstance TextureOverride '" + slot + "' references missing asset '" + texPath + "'",
                        prov
                    });
                }
            }
        }
    }

    // 2C. M012: Reachable MaterialParameterCollection slot & parameter checks
    for (const auto& relPath : graph.ReachableRuntimeAssets) {
        const std::string normKey = NormKey(relPath);
        const auto idxIt = snapshot.FileIndexByKey.find(normKey);
        if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) continue;
        const CookSnapshotFile& file = snapshot.Files[idxIt->second];
        if (LowerAscii(PathToUtf8(PathFromUtf8(file.RelativePath).extension())) != ".kiteasset") continue;
        if (AssetDSL::PeekAssetKindFromFile(file.AbsolutePath) != AssetKind::MaterialParameterCollection) continue;

        const std::vector<std::string> prov = findProv(normKey, file.RelativePath);
        MaterialParameterCollectionDocument mpcDoc{};
        std::string mpcErr;
        if (!MaterialParameterCollectionCodec::Load(file.AbsolutePath, mpcDoc, &mpcErr)) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error, "M012", file.RelativePath,
                "MaterialParameterCollection", file.RelativePath,
                "Failed to parse MaterialParameterCollection: " + mpcErr,
                prov
            });
            continue;
        }
        if (mpcDoc.SlotIndex >= kMaxMaterialCollectionSlots) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error, "M012", file.RelativePath,
                "SlotIndex", std::to_string(mpcDoc.SlotIndex),
                "MaterialParameterCollection SlotIndex must be < " + std::to_string(kMaxMaterialCollectionSlots),
                prov
            });
        }
        if (mpcDoc.Scalars.size() > kMaxMaterialCollectionScalars ||
            mpcDoc.Vectors.size() > kMaxMaterialCollectionVectors) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error, "M012", file.RelativePath,
                "Parameters", std::to_string(mpcDoc.Scalars.size()) + "/" + std::to_string(mpcDoc.Vectors.size()),
                "MaterialParameterCollection exceeds maximum 32 Scalar / 32 Vector4 parameter slots",
                prov
            });
        }
        std::unordered_set<std::string> scalarSeen, vectorSeen;
        for (const auto& s : mpcDoc.Scalars) {
            if (s.Name.empty() || !scalarSeen.insert(s.Name).second) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error, "M012", file.RelativePath,
                    "Scalars." + s.Name, s.Name,
                    "MaterialParameterCollection contains empty or duplicate Scalar parameter '" + s.Name + "'",
                    prov
                });
            }
        }
        for (const auto& v : mpcDoc.Vectors) {
            if (v.Name.empty() || !vectorSeen.insert(v.Name).second) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error, "M012", file.RelativePath,
                    "Vectors." + v.Name, v.Name,
                    "MaterialParameterCollection contains empty or duplicate Vector parameter '" + v.Name + "'",
                    prov
                });
            }
        }
    }

    // 2D. M013: Reachable MaterialLayer & MaterialLayerBlend syntax/validation
    for (const auto& relPath : graph.ReachableRuntimeAssets) {
        const std::string normKey = NormKey(relPath);
        const auto idxIt = snapshot.FileIndexByKey.find(normKey);
        if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) continue;
        const CookSnapshotFile& file = snapshot.Files[idxIt->second];
        if (LowerAscii(PathToUtf8(PathFromUtf8(file.RelativePath).extension())) != ".kiteasset") continue;
        const AssetKind kind = AssetDSL::PeekAssetKindFromFile(file.AbsolutePath);
        if (kind == AssetKind::MaterialLayer) {
            MaterialLayerDocument layerDoc{};
            MaterialGraphDiagnostic diag{};
            if (!MaterialLayerCodec::Load(file.AbsolutePath, layerDoc, &diag)) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error, "M013", file.RelativePath,
                    "MaterialLayer", file.RelativePath,
                    "Failed to load MaterialLayer: " + diag.Message,
                    findProv(normKey, file.RelativePath)
                });
            }
        } else if (kind == AssetKind::MaterialLayerBlend) {
            MaterialLayerBlendDocument blendDoc{};
            MaterialGraphDiagnostic diag{};
            if (!MaterialLayerBlendCodec::Load(file.AbsolutePath, blendDoc, &diag)) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error, "M013", file.RelativePath,
                    "MaterialLayerBlend", file.RelativePath,
                    "Failed to load MaterialLayerBlend: " + diag.Message,
                    findProv(normKey, file.RelativePath)
                });
            }
        }
    }

    // 3. M008: Shipping M51 Material 3.0 shader audit (DXIL + SPIR-V, <= 64 DWORDs, RayQuery, Prewarm)
    if (options.ValidateM37ShaderPrewarm && isShippingProfile) {
        const std::filesystem::path shaderDir = ResolveShaderDirForMaterialLint(options, snapshot.ProjectDirectory);
        if (!options.ShaderDirectory.empty() && shaderDir.empty()) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error, "M008",
                PathToUtf8(options.ShaderDirectory), "ShaderPrewarmer", "missing_shader",
                "Configured ShaderDirectory for M51 Material 3.0 audit does not exist: " +
                    PathToUtf8(options.ShaderDirectory),
                projProv
            });
        } else if (!shaderDir.empty()) {
            std::vector<M37ShaderAuditIssue> issues;
            const std::unordered_set<std::string>* prewarmPtr =
                options.PrewarmedShaderVirtualPaths.empty() ? nullptr : &options.PrewarmedShaderVirtualPaths;
            if (!ShaderPrewarmer::AuditM51MaterialShaders(shaderDir, issues, prewarmPtr)) {
                for (const auto& issue : issues) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error, "M008",
                        issue.Filename,
                        issue.EntryPoint.empty() ? "ShaderPrewarm" : ("Shader." + issue.EntryPoint),
                        issue.ReasonCode,
                        issue.Message,
                        projProv
                    });
                }
            }
        }
    }
}

} // namespace Kite::Detail
