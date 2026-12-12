#include <Kite/AssetLinter.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/TerrainCooker.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <string>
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

std::string TrimCopy(std::string_view sv) {
    const size_t first = sv.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    const size_t last = sv.find_last_not_of(" \t\r\n");
    return std::string(sv.substr(first, last - first + 1));
}

bool ParseKV(std::string_view line, std::string& outK, std::string& outV) {
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos) return false;
    outK = TrimCopy(line.substr(0, colon));
    outV = TrimCopy(line.substr(colon + 1));
    return true;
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

std::filesystem::path ResolveShaderDirForTerrainLint(const AssetLintOptions& opts,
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
        projectDir / "../../Engine/Resources/Shaders"
    };
    for (const auto& probe : probes) {
        if (!probe.empty() && std::filesystem::is_directory(probe, ec)) return probe;
    }
    return {};
}

std::filesystem::path ResolveKtdcDiskPath(const CookSnapshot& snapshot,
                                          const std::filesystem::path& sceneAbsPath,
                                          const std::string& dataPath) {
    if (dataPath.empty()) return {};
    const std::string norm = NormKey(dataPath);
    if (const auto it = snapshot.FileIndexByKey.find(norm);
        it != snapshot.FileIndexByKey.end() && it->second < snapshot.Files.size()) {
        return snapshot.Files[it->second].AbsolutePath;
    }
    std::error_code ec;
    const std::filesystem::path relToScene = sceneAbsPath.parent_path() / PathFromUtf8(dataPath);
    if (std::filesystem::is_regular_file(relToScene, ec)) return relToScene;
    const std::filesystem::path relToAssets = snapshot.AssetDirectory / PathFromUtf8(dataPath);
    if (std::filesystem::is_regular_file(relToAssets, ec)) return relToAssets;
    return {};
}

bool IsPow2U32(uint32_t v) noexcept {
    return v != 0u && (v & (v - 1u)) == 0u;
}

} // namespace

void ValidateM49TerrainClipmapAssets(const CookSnapshot& snapshot,
                                     const CookGraph& graph,
                                     const AssetLintOptions& options,
                                     bool isShippingProfile,
                                     std::vector<CookGraphDiagnostic>& outDiagnostics) {
    std::vector<std::string> projProv;
    if (!snapshot.ProjectPath.empty()) {
        projProv.push_back(PathToUtf8(snapshot.ProjectPath.filename()));
    }

    bool sceneHasClipmapTerrain = false;

    for (const auto& relPath : graph.ReachableRuntimeAssets) {
        const std::string normKey = NormKey(relPath);
        const auto idxIt = snapshot.FileIndexByKey.find(normKey);
        if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) continue;
        const CookSnapshotFile& file = snapshot.Files[idxIt->second];
        if (LowerAscii(PathToUtf8(PathFromUtf8(file.RelativePath).extension())) != ".kitescene") continue;

        const std::string sceneText = FileSystem::ReadTextFile(file.AbsolutePath);
        if (sceneText.find(kTerrainPluginPassiveSection) == std::string::npos) continue;

        SceneData sceneData;
        sceneData.SetPassiveOnlyDocument(true);
        if (!SceneDataDocument::Deserialize(sceneText, sceneData)) continue;

        const std::vector<std::string> fallbackProv = { file.RelativePath };
        const auto& baseProv = [&]() -> const std::vector<std::string>& {
            const auto pIt = graph.ProvenanceByAsset.find(normKey);
            return (pIt != graph.ProvenanceByAsset.end() && !pIt->second.empty()) ? pIt->second : fallbackProv;
        }();

        auto& reg = sceneData.GetRegistry();
        for (auto entHandle : reg.view<IDComponent, TransformComponent>()) {
            Entity ent{ entHandle, &sceneData };
            const auto* passive = sceneData.GetPassiveSections(ent);
            if (!passive) continue;

            const std::string entLabel = "Entity[" + std::to_string(static_cast<uint64_t>(ent.GetUUID())) + "]";
            std::vector<std::string> prov = baseProv;
            prov.push_back(entLabel);

            for (const auto& sec : *passive) {
                if (sec.SectionName != kTerrainPluginPassiveSection) continue;

                std::string payloadHex;
                for (const auto& l : sec.Lines) {
                    std::string k, v;
                    if (ParseKV(l, k, v) && k == "Payload") {
                        payloadHex = v;
                        break;
                    }
                }
                std::string payloadText;
                ParsedPassiveTerrainV2 parsed{};
                if (payloadHex.empty() ||
                    !TerrainCooker::HexDecode(payloadHex, payloadText) ||
                    !TerrainCooker::ParsePassiveTerrainV2Payload(payloadText, parsed)) {
                    continue;
                }

                ParsedTerrainKtdc ktdc{};
                bool ktdcValid = false;
                if (!parsed.DataPath.empty()) {
                    const auto ktdcDisk = ResolveKtdcDiskPath(snapshot, file.AbsolutePath, parsed.DataPath);
                    if (!ktdcDisk.empty()) {
                        const auto ktdcBytes = FileSystem::ReadBinaryFile(ktdcDisk);
                        if (!ktdcBytes.empty()) {
                            ktdcValid = TerrainCooker::ParseKtdcTerrain(ktdcBytes, ktdc, nullptr);
                        }
                    }
                }

                const bool clipmapActive = parsed.ClipmapEnabled || (ktdcValid && ktdc.ClipmapEnabled);
                if (clipmapActive) {
                    sceneHasClipmapTerrain = true;
                }

                if (parsed.HasClipmapConfig && parsed.ClipmapEnabled) {
                    auto errT005 = [&](const std::string& field, const std::string& val, const std::string& msg) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "T005",
                            file.RelativePath, entLabel + "." + field, val, msg, prov
                        });
                    };
                    if (!std::isfinite(parsed.ClipmapBaseCellMeters) || parsed.ClipmapBaseCellMeters < 0.0625f ||
                        parsed.ClipmapBaseCellMeters > 64.0f) {
                        errT005("Clipmap.BaseCellMeters", std::to_string(parsed.ClipmapBaseCellMeters),
                                "GPU clipmap BaseCellMeters must be finite within [0.0625, 64.0] m");
                    }
                    if (!std::isfinite(parsed.ClipmapRadiusMeters) || parsed.ClipmapRadiusMeters < 64.0f ||
                        parsed.ClipmapRadiusMeters > 65536.0f) {
                        errT005("Clipmap.ClipmapRadiusMeters", std::to_string(parsed.ClipmapRadiusMeters),
                                "GPU clipmap ClipmapRadiusMeters must be finite within [64, 65536] m");
                    }
                    if (parsed.ClipmapAtlasTileSize < 32u || parsed.ClipmapAtlasTileSize > 1024u) {
                        errT005("Clipmap.AtlasTileSize", std::to_string(parsed.ClipmapAtlasTileSize),
                                "GPU clipmap AtlasTileSize must lie within [32, 1024]");
                    }
                    if (parsed.ClipmapAtlasTilesPerSide < 1u || parsed.ClipmapAtlasTilesPerSide > 16u) {
                        errT005("Clipmap.AtlasTilesPerSide", std::to_string(parsed.ClipmapAtlasTilesPerSide),
                                "GPU clipmap AtlasTilesPerSide must lie within [1, 16]");
                    }
                    if (parsed.ClipmapRings < 1u || parsed.ClipmapRings > 16u) {
                        errT005("Clipmap.ClipmapRings", std::to_string(parsed.ClipmapRings),
                                "GPU clipmap ClipmapRings must lie within [1, 16]");
                    }
                    if (parsed.DeformResolution < 128u || parsed.DeformResolution > 2048u) {
                        errT005("Deform.DeformResolution", std::to_string(parsed.DeformResolution),
                                "Toroidal DeformResolution must lie within [128, 2048]");
                    } else if (!IsPow2U32(parsed.DeformResolution)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning, "T005",
                            file.RelativePath, entLabel + ".Deform.DeformResolution",
                            std::to_string(parsed.DeformResolution),
                            "Non-power-of-two DeformResolution may reduce Compute cache efficiency",
                            prov
                        });
                    }
                    if (!std::isfinite(parsed.DeformGridMeters) || parsed.DeformGridMeters < 16.0f ||
                        parsed.DeformGridMeters > 2048.0f) {
                        errT005("Deform.DeformGridMeters", std::to_string(parsed.DeformGridMeters),
                                "Toroidal DeformGridMeters must be finite within [16, 2048] m");
                    }

                    // T006: Deform & Physics collision-patch budget bounds
                    if (!std::isfinite(parsed.CollisionDeformThreshold) ||
                        parsed.CollisionDeformThreshold <= 0.0f || parsed.CollisionDeformThreshold > 5.0f) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "T006",
                            file.RelativePath, entLabel + ".Deform.CollisionDeformThreshold",
                            std::to_string(parsed.CollisionDeformThreshold),
                            "CollisionDeformThreshold must be finite within (0.0, 5.0] m",
                            prov
                        });
                    }
                    if (parsed.MaxPhysicsPatchesPerStep == 0u || parsed.MaxPhysicsPatchesPerStep > 64u) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "T006",
                            file.RelativePath, entLabel + ".Deform.MaxPhysicsPatchesPerStep",
                            std::to_string(parsed.MaxPhysicsPatchesPerStep),
                            "MaxPhysicsPatchesPerStep must lie within [1, 64] Jolt sub-rect patches per step",
                            prov
                        });
                    }
                    if (!std::isfinite(parsed.RTProxyRadiusMeters) || parsed.RTProxyRadiusMeters < 0.0f) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "T006",
                            file.RelativePath, entLabel + ".Clipmap.RTProxyRadiusMeters",
                            std::to_string(parsed.RTProxyRadiusMeters),
                            "RTProxyRadiusMeters must be finite and non-negative",
                            prov
                        });
                    }
                }

                // T007: TERR v3 compact R16_UNORM height-page & layer compatibility checks
                if (ktdcValid) {
                    if (isShippingProfile && clipmapActive && !ktdc.HasCompactHeightPages) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning, "T007",
                            file.RelativePath, entLabel + ".DataPath", parsed.DataPath,
                            "KTDC TERR container uses legacy format without v3 HPGS compact R16_UNORM height-pages; re-save to TERR v3 for optimal clipmap streaming",
                            prov
                        });
                    } else if (ktdc.IsTerrV3 && ktdc.HasCompactHeightPages &&
                               (ktdc.CompactHeightPageCount == 0u || ktdc.CompactHeightPageTileSize == 0u)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "T007",
                            file.RelativePath, entLabel + ".DataPath", parsed.DataPath,
                            "TERR v3 HPGS section reports zero height-pages",
                            prov
                        });
                    }
                    for (size_t li = 0; li < ktdc.Layers.size(); ++li) {
                        const auto& l = ktdc.Layers[li];
                        if (!std::isfinite(l.TilingScale) || l.TilingScale <= 0.0f ||
                            !std::isfinite(l.RoughnessScale) || l.RoughnessScale < 0.0f ||
                            !std::isfinite(l.MetallicScale) || l.MetallicScale < 0.0f) {
                            outDiagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Error, "T007",
                                file.RelativePath, entLabel + ".Layers[" + std::to_string(li) + "]",
                                l.Name,
                                "Terrain PBR layer has non-finite or negative Tiling/Roughness/Metallic scale",
                                prov
                            });
                        }
                    }
                }
            }
        }
    }

    // T008: M49 GPU Terrain Clipmap & Deform shader prewarm audit
    if (options.ValidateM37ShaderPrewarm && isShippingProfile && sceneHasClipmapTerrain) {
        const std::filesystem::path shaderDir = ResolveShaderDirForTerrainLint(options, snapshot.ProjectDirectory);
        if (!shaderDir.empty()) {
            std::vector<M37ShaderAuditIssue> issues;
            const std::unordered_set<std::string>* prewarmPtr =
                options.PrewarmedShaderVirtualPaths.empty() ? nullptr : &options.PrewarmedShaderVirtualPaths;
            if (!ShaderPrewarmer::AuditM49TerrainShaders(shaderDir, issues, prewarmPtr)) {
                for (const auto& issue : issues) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "T008",
                        issue.Filename,
                        issue.EntryPoint.empty() ? "ShaderPrewarm" : ("Shader." + issue.EntryPoint),
                        issue.Filename,
                        issue.Message,
                        projProv
                    });
                }
            }
        }
    }
}

} // namespace Kite::Detail
