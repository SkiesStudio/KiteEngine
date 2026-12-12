#include <Kite/AssetLinter.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/Path.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/TerrainCooker.hpp>
#include <Kite/WaterCooker.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <sstream>
#include <string>
#include <unordered_map>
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

std::string StripQuotes(std::string_view sv) {
    std::string s = TrimCopy(sv);
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
        return s.substr(1, s.size() - 2);
    }
    return s;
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

bool ParseKV(std::string_view line, std::string& outK, std::string& outV) {
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos) return false;
    outK = TrimCopy(line.substr(0, colon));
    outV = TrimCopy(line.substr(colon + 1));
    return true;
}

std::filesystem::path ResolveShaderDirForWaterLint(const AssetLintOptions& opts,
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

std::filesystem::path ResolveAssetDiskPath(const CookSnapshot& snapshot,
                                           const std::filesystem::path& sceneAbsPath,
                                           const std::string& ref) {
    if (ref.empty()) return {};
    const std::string norm = NormKey(ref);
    if (const auto it = snapshot.FileIndexByKey.find(norm);
        it != snapshot.FileIndexByKey.end() && it->second < snapshot.Files.size()) {
        return snapshot.Files[it->second].AbsolutePath;
    }
    std::error_code ec;
    const std::filesystem::path relToScene = sceneAbsPath.parent_path() / PathFromUtf8(ref);
    if (std::filesystem::is_regular_file(relToScene, ec)) return relToScene;
    const std::filesystem::path relToAssets = snapshot.AssetDirectory / PathFromUtf8(ref);
    if (std::filesystem::is_regular_file(relToAssets, ec)) return relToAssets;
    return {};
}

void ValidateMaterialRefW007(const CookSnapshot& snapshot,
                             const std::filesystem::path& sceneAbsPath,
                             const std::string& relScenePath,
                             const std::string& fieldPath,
                             const std::string& matPath,
                             const std::vector<std::string>& prov,
                             std::vector<CookGraphDiagnostic>& outDiagnostics) {
    if (matPath.empty()) return;
    const std::filesystem::path disk = ResolveAssetDiskPath(snapshot, sceneAbsPath, matPath);
    std::string errMsg;
    if (disk.empty()) {
        errMsg = "Water material asset '" + matPath + "' not found in project assets";
    } else {
        const std::string matText = FileSystem::ReadTextFile(disk);
        MaterialGraphDocument gDoc{};
        MaterialGraphDiagnostic mgDiag{};
        if (!MaterialGraph::Parse(matText, gDoc, &mgDiag)) {
            errMsg = "Water material graph '" + matPath + "' failed parse: " + mgDiag.Message;
        } else {
            MaterialGraphBindlessEligibility elig{};
            if (!MaterialGraphHLSL::EvaluateBindlessEligibility(gDoc, elig, &mgDiag) || !elig.Eligible) {
                errMsg = "Water material graph '" + matPath + "' exceeds descriptor/bindless limits: " +
                         (!mgDiag.Message.empty() ? mgDiag.Message : elig.Reason);
            }
        }
    }
    if (!errMsg.empty()) {
        outDiagnostics.push_back(CookGraphDiagnostic{
            CookGraphDiagnosticSeverity::Error, "W007",
            relScenePath, fieldPath, matPath, errMsg, prov
        });
    }
}

struct ActiveTerrainEnvelope {
    float MinX = 0.0f, MaxX = 0.0f;
    float MinZ = 0.0f, MaxZ = 0.0f;
    float MinY = 0.0f, MaxY = 0.0f;
};

} // namespace

void ValidateM48WaterAssets(const CookSnapshot& snapshot,
                            const CookGraph& graph,
                            const AssetLintOptions& options,
                            bool isShippingProfile,
                            std::vector<CookGraphDiagnostic>& outDiagnostics) {
    bool sceneHasWater = false;
    const std::vector<std::string> projProv = { snapshot.ProjectPath.empty() ? "Project.kiteproj" : PathToUtf8(snapshot.ProjectPath.filename()) };

    for (const auto& relPath : graph.ReachableRuntimeAssets) {
        const std::string normKey = NormKey(relPath);
        const auto idxIt = snapshot.FileIndexByKey.find(normKey);
        if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) continue;
        const CookSnapshotFile& file = snapshot.Files[idxIt->second];
        if (LowerAscii(PathToUtf8(PathFromUtf8(file.RelativePath).extension())) != ".kitescene") continue;

        const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
        SceneData sceneData;
        sceneData.SetPassiveOnlyDocument(true);
        if (!SceneDataDocument::Deserialize(text, sceneData)) continue;

        const std::vector<std::string> fallbackProv = { file.RelativePath };
        const auto& prov = [&]() -> const std::vector<std::string>& {
            const auto pIt = graph.ProvenanceByAsset.find(normKey);
            return (pIt != graph.ProvenanceByAsset.end() && !pIt->second.empty()) ? pIt->second : fallbackProv;
        }();

        auto& reg = sceneData.GetRegistry();

        // Collect active terrain bounds for W008 uncarved lake/terrain elevation checks
        std::vector<ActiveTerrainEnvelope> terrains;
        for (auto entHandle : reg.view<IDComponent, TransformComponent>()) {
            Entity ent{ entHandle, &sceneData };
            const auto* passive = sceneData.GetPassiveSections(ent);
            if (!passive) continue;
            const auto& xf = ent.GetComponent<TransformComponent>();
            for (const auto& sec : *passive) {
                if (sec.SectionName != kTerrainPluginPassiveSection) continue;
                std::string payloadHex, payloadText;
                for (const auto& l : sec.Lines) {
                    std::string k, v;
                    if (ParseKV(l, k, v) && k == "Payload") { payloadHex = v; break; }
                }
                ParsedPassiveTerrainV2 pt{};
                if (!payloadHex.empty() && TerrainCooker::HexDecode(payloadHex, payloadText) &&
                    TerrainCooker::ParsePassiveTerrainV2Payload(payloadText, pt)) {
                    const float spanX = static_cast<float>((std::max)(pt.Width, 1u) - 1u) * pt.Spacing;
                    const float spanZ = static_cast<float>((std::max)(pt.Depth, 1u) - 1u) * pt.Spacing;
                    ActiveTerrainEnvelope env{};
                    env.MinX = xf.Translation.x;
                    env.MaxX = xf.Translation.x + spanX;
                    env.MinZ = xf.Translation.z;
                    env.MaxZ = xf.Translation.z + spanZ;
                    env.MinY = xf.Translation.y + pt.Elevation + pt.MinHeight;
                    env.MaxY = xf.Translation.y + pt.Elevation + pt.MaxHeight;

                    if (!pt.DataPath.empty()) {
                        const auto ktdcDisk = ResolveAssetDiskPath(snapshot, file.AbsolutePath, pt.DataPath);
                        if (!ktdcDisk.empty()) {
                            const auto bytes = FileSystem::ReadBinaryFile(ktdcDisk);
                            ParsedTerrainKtdc ktdc{};
                            if (!bytes.empty() && TerrainCooker::ParseKtdcTerrain(bytes, ktdc, nullptr) &&
                                !ktdc.Heights.empty()) {
                                const auto [minIt, maxIt] = std::minmax_element(ktdc.Heights.begin(), ktdc.Heights.end());
                                env.MinY = xf.Translation.y + ktdc.Elevation + *minIt;
                                env.MaxY = xf.Translation.y + ktdc.Elevation + *maxIt;
                            }
                        }
                    }
                    terrains.push_back(env);
                }
            }
        }

        for (auto entHandle : reg.view<IDComponent, TransformComponent>()) {
            Entity ent{ entHandle, &sceneData };
            const auto* passive = sceneData.GetPassiveSections(ent);
            if (!passive) continue;

            const auto& xf = ent.GetComponent<TransformComponent>();
            const std::string entLabel = "Entity[" + std::to_string(static_cast<uint64_t>(ent.GetUUID())) + "]";

            bool hasRigidBody = false;
            bool rbDynamic = true;
            bool rbAutoMass = true;
            bool rbHasMass = false;
            float rbMass = 1.0f;
            for (const auto& sec : *passive) {
                if (sec.SectionName != "RigidBody3D") continue;
                hasRigidBody = true;
                for (const auto& l : sec.Lines) {
                    std::string k, v;
                    if (!ParseKV(l, k, v)) continue;
                    v = LowerAscii(StripQuotes(v));
                    if (k == "MotionType") rbDynamic = (v != "static");
                    else if (k == "AutoMassFromDensity") rbAutoMass = (v == "true" || v == "1");
                    else if (k == "Mass") { rbHasMass = true; rbMass = std::strtof(v.c_str(), nullptr); }
                }
            }

            for (const auto& sec : *passive) {
                std::string payloadHex, payloadText;
                for (const auto& l : sec.Lines) {
                    std::string k, v;
                    if (ParseKV(l, k, v) && k == "Payload") { payloadHex = v; break; }
                }
                auto extractPayload = [&]() {
                    return !payloadHex.empty() && TerrainCooker::HexDecode(payloadHex, payloadText);
                };

                if (sec.SectionName == kWaterOceanPassiveSection) {
                    sceneHasWater = true;
                    ParsedPassiveOceanWater ocean{};
                    if (!extractPayload() || !WaterCooker::ParsePassiveOceanPayload(payloadText, ocean)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "W007",
                            file.RelativePath, entLabel + ".kite.water/Ocean", "",
                            "Corrupt or unparseable kite.water/Ocean payload", prov
                        });
                        continue;
                    }
                    std::string reason;
                    if (!WaterCooker::ValidateOptics(ocean.Optics, &reason)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "W007",
                            file.RelativePath, entLabel + ".Ocean.Optics", "", reason, prov
                        });
                    }
                    if (!std::isfinite(ocean.SwellAmplitude) || ocean.SwellAmplitude < 0.0f ||
                        !std::isfinite(ocean.SwellWavelength) || ocean.SwellWavelength < 0.5f ||
                        ocean.WaveOctaves == 0u || ocean.WaveOctaves > 8u) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "W007",
                            file.RelativePath, entLabel + ".Ocean.Waves", "",
                            "Ocean wave configuration invalid (expected finite SwellAmplitude >= 0, SwellWavelength >= 0.5, WaveOctaves in [1,8])",
                            prov
                        });
                    }
                    ValidateMaterialRefW007(snapshot, file.AbsolutePath, file.RelativePath,
                                            entLabel + ".Ocean.MaterialPath", ocean.MaterialPath, prov, outDiagnostics);
                } else if (sec.SectionName == kWaterLakePassiveSection) {
                    sceneHasWater = true;
                    ParsedPassiveLakeWater lake{};
                    if (!extractPayload() || !WaterCooker::ParsePassiveLakePayload(payloadText, lake)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "W007",
                            file.RelativePath, entLabel + ".kite.water/Lake", "",
                            "Corrupt or unparseable kite.water/Lake payload", prov
                        });
                        continue;
                    }
                    std::string reason;
                    if (!WaterCooker::ValidateOptics(lake.Optics, &reason)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "W007",
                            file.RelativePath, entLabel + ".Lake.Optics", "", reason, prov
                        });
                    }
                    ValidateMaterialRefW007(snapshot, file.AbsolutePath, file.RelativePath,
                                            entLabel + ".Lake.MaterialPath", lake.MaterialPath, prov, outDiagnostics);

                    if (!WaterCooker::ValidateLakePolygon(lake, &reason)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "W008",
                            file.RelativePath, entLabel + ".Lake.BoundaryPoints", "", reason, prov
                        });
                    } else if (!lake.CarveTerrainBasin && !terrains.empty()) {
                        float minX = 1e30f, maxX = -1e30f, minZ = 1e30f, maxZ = -1e30f;
                        for (const auto& pt : lake.BoundaryPoints) {
                            minX = (std::min)(minX, xf.Translation.x + pt.LocalX);
                            maxX = (std::max)(maxX, xf.Translation.x + pt.LocalX);
                            minZ = (std::min)(minZ, xf.Translation.z + pt.LocalZ);
                            maxZ = (std::max)(maxZ, xf.Translation.z + pt.LocalZ);
                        }
                        const float lakeY = static_cast<float>(lake.ElevationY) + xf.Translation.y;
                        for (const auto& terr : terrains) {
                            const bool overlapsXZ = (maxX >= terr.MinX && minX <= terr.MaxX &&
                                                     maxZ >= terr.MinZ && minZ <= terr.MaxZ);
                            if (overlapsXZ && terr.MaxY >= lakeY && terr.MinY >= (lakeY - 0.1f)) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Warning, "W008",
                                    file.RelativePath, entLabel + ".Lake.CarveTerrainBasin", "false",
                                    "Lake surface overlaps elevated Terrain without CarveTerrainBasin=true; terrain may protrude through water surface",
                                    prov
                                });
                                break;
                            }
                        }
                    }
                } else if (sec.SectionName == kWaterBuoyancyPassiveSection) {
                    sceneHasWater = true;
                    ParsedPassiveBuoyancy buoy{};
                    if (!extractPayload() || !WaterCooker::ParsePassiveBuoyancyPayload(payloadText, buoy)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "W009",
                            file.RelativePath, entLabel + ".kite.water/Buoyancy", "",
                            "Corrupt or unparseable kite.water/Buoyancy payload", prov
                        });
                        continue;
                    }
                    bool invalidBuoy = buoy.Pontoons.empty() || buoy.Pontoons.size() > 32u ||
                        !std::isfinite(buoy.FluidDensity) || buoy.FluidDensity <= 10.0f ||
                        !std::isfinite(buoy.BuoyancyMultiplier) || buoy.BuoyancyMultiplier < 0.0f;
                    for (const auto& pt : buoy.Pontoons) {
                        if (!std::isfinite(pt.Radius) || pt.Radius <= 0.02f ||
                            !std::isfinite(pt.BuoyancyScale) || pt.BuoyancyScale < 0.0f) {
                            invalidBuoy = true;
                            break;
                        }
                    }
                    if (invalidBuoy) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "W009",
                            file.RelativePath, entLabel + ".Buoyancy.Pontoons", "",
                            "Buoyancy requires 1-32 valid pontoons (Radius > 0.02m, FluidDensity > 10)",
                            prov
                        });
                    }
                    if (!hasRigidBody) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning, "W009",
                            file.RelativePath, entLabel + ".Buoyancy.RigidBody3D", "",
                            "Buoyancy component attached without RigidBody3D; forces will not integrate",
                            prov
                        });
                    } else if (rbDynamic && !rbAutoMass && rbHasMass && (!std::isfinite(rbMass) || rbMass <= 0.0f)) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "W009",
                            file.RelativePath, entLabel + ".Buoyancy.Mass", std::to_string(rbMass),
                            "Dynamic RigidBody3D paired with Buoyancy must have positive finite Mass",
                            prov
                        });
                    }
                } else if (sec.SectionName == kWaterVolumePassiveSection ||
                           sec.SectionName == kWaterWakePassiveSection ||
                           sec.SectionName == "KitePlugin_6b6974652e73706c696e652f5761746572526962626f6e") {
                    sceneHasWater = true;
                }
            }
        }
    }

    if (options.ValidateM37ShaderPrewarm && isShippingProfile &&
        (sceneHasWater && snapshot.Config.RenderSettings.EnableWater)) {
        const std::filesystem::path shaderDir = ResolveShaderDirForWaterLint(options, snapshot.ProjectDirectory);
        if (!shaderDir.empty()) {
            std::vector<M37ShaderAuditIssue> issues;
            const std::unordered_set<std::string>* prewarmPtr =
                options.PrewarmedShaderVirtualPaths.empty() ? nullptr : &options.PrewarmedShaderVirtualPaths;
            if (!ShaderPrewarmer::AuditM48WaterShaders(shaderDir, issues, prewarmPtr)) {
                for (const auto& issue : issues) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "W010",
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
