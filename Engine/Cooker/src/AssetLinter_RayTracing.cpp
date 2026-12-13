#include <Kite/AssetLinter.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/RenderQualityPreset.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/StaticRTFallbackProxy.hpp>
#include <Kite/VirtualGeometryPage.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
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

    bool ParseBoolStrict(std::string_view raw, bool& outVal) {
        const std::string l = LowerAscii(StripQuotes(raw));
        if (l == "true" || l == "1") { outVal = true; return true; }
        if (l == "false" || l == "0") { outVal = false; return true; }
        return false;
    }

    bool ParseIntStrict(std::string_view raw, int& outVal) {
        const std::string s = StripQuotes(raw);
        if (s.empty()) return false;
        char* endPtr = nullptr;
        const long v = std::strtol(s.c_str(), &endPtr, 10);
        if (endPtr == s.c_str() || *endPtr != '\0') return false;
        outVal = static_cast<int>(v);
        return true;
    }

    bool ParseFloatStrict(std::string_view raw, float& outVal) {
        const std::string s = StripQuotes(raw);
        if (s.empty()) return false;
        char* endPtr = nullptr;
        const float v = std::strtof(s.c_str(), &endPtr);
        if (endPtr == s.c_str() || *endPtr != '\0' || !std::isfinite(v)) return false;
        outVal = v;
        return true;
    }

    bool ParseKeyValue(std::string_view line, std::string& outKey, std::string& outVal) {
        const size_t colon = line.find(':');
        if (colon == std::string_view::npos) return false;
        outKey = TrimCopy(line.substr(0, colon));
        outVal = TrimCopy(line.substr(colon + 1));
        return !outKey.empty();
    }

    bool IsValidRTQualityPreset(int preset) {
        return preset >= static_cast<int>(RayTracingQualityPreset::Off) &&
               preset <= static_cast<int>(RayTracingQualityPreset::Custom);
    }

    bool IsValidSSRBackend(int backend) {
        return backend == static_cast<int>(SSRBackendMode::StochasticHiZ) ||
               backend == static_cast<int>(SSRBackendMode::RTReflection);
    }

    std::filesystem::path ResolveShaderDirForLint(const AssetLintOptions& options,
                                                  const std::filesystem::path& projectDir) {
        std::error_code ec;
        if (!options.ShaderDirectory.empty() && std::filesystem::is_directory(options.ShaderDirectory, ec)) {
            return options.ShaderDirectory;
        }
        const std::filesystem::path probes[] = {
            "Engine/Resources/Shaders",
            projectDir / "Engine/Resources/Shaders",
            projectDir / "../Engine/Resources/Shaders",
            projectDir / "../../Engine/Resources/Shaders"
        };
        for (const auto& probe : probes) {
            if (!probe.empty() && std::filesystem::is_directory(probe, ec)) {
                return probe;
            }
        }
        return {};
    }

    void ValidateStaticMeshRTPR(const CookSnapshot& snapshot,
                                const CookGraph& graph,
                                bool isShippingProfile,
                                std::vector<CookGraphDiagnostic>& outDiagnostics) {
        (void)isShippingProfile;
        const bool rtEnabled = snapshot.Config.RenderSettings.EnableRayTracing;

        auto findProv = [&](const std::string& normKey, const std::string& fallbackPath) -> std::vector<std::string> {
            if (const auto it = graph.ProvenanceByAsset.find(normKey); it != graph.ProvenanceByAsset.end() && !it->second.empty()) {
                return it->second;
            }
            return { fallbackPath };
        };

        for (const auto& relPath : graph.ReachableRuntimeAssets) {
            const std::string normKey = NormKey(relPath);
            const auto idxIt = snapshot.FileIndexByKey.find(normKey);
            if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) {
                continue;
            }
            const CookSnapshotFile& file = snapshot.Files[idxIt->second];
            const std::string extLower = LowerAscii(PathToUtf8(PathFromUtf8(file.RelativePath).extension()));
            if (extLower != ".kitebin") {
                continue;
            }

            const auto binBytes = FileSystem::ReadBinaryFile(file.AbsolutePath);
            SectionedBinaryReader reader;
            std::string binErr;
            if (binBytes.empty() || !reader.Parse(binBytes, "MESH", &binErr)) {
                continue;
            }

            KiteMeshSource decodedMesh{};
            const bool decodedOk = AssetSerializer::DeserializeKiteBinaryFromMemory(binBytes, decodedMesh, nullptr);
            const bool hasDecodedSource = decodedOk && !decodedMesh.Vertices.empty() && !decodedMesh.Indices.empty();
            const uint32_t sourceTriCount = hasDecodedSource ? static_cast<uint32_t>(decodedMesh.Indices.size() / 3u) : 0u;

            bool hasVpag = false;
            uint32_t vpagClusterCount = 0u;
            if (reader.FindSection("VPAG") != nullptr) {
                std::span<const uint8_t> vpagPayload;
                std::string vpagErr;
                VirtualGeometryPageDirectory dir{};
                if (reader.ReadSection("VPAG", kVirtualGeometryPageSchemaVersion, vpagPayload, &vpagErr) ==
                        SectionedBinaryReader::SectionReadStatus::Ok &&
                    VirtualGeometryPageBuilder::ParseVPAGDirectory(vpagPayload, dir, &vpagErr)) {
                    hasVpag = true;
                    vpagClusterCount = dir.TotalClusterCount;
                }
            }
            const bool hasDenseCdag = decodedOk && decodedMesh.DerivedClusterDAG.Nodes.size() > 128u;
            const std::vector<std::string> prov = findProv(normKey, file.RelativePath);

            if (reader.FindSection("RTPR") != nullptr) {
                std::span<const uint8_t> rtprPayload;
                std::string secErr;
                const auto st = reader.ReadSection("RTPR", kStaticRTFallbackProxySchemaVersion, rtprPayload, &secErr);
                StaticRTFallbackProxyData proxy{};
                if (st != SectionedBinaryReader::SectionReadStatus::Ok ||
                    !StaticRTFallbackProxyBuilder::DeserializeRTProxySection(rtprPayload, proxy, &secErr) ||
                    !StaticRTFallbackProxyBuilder::Validate(proxy, hasDecodedSource ? &decodedMesh : nullptr, &secErr)) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "R001",
                        file.RelativePath,
                        "RTPR",
                        file.RelativePath,
                        "Mesh RTPR coarse ray-tracing fallback proxy is corrupt or stale: " + secErr,
                        prov
                    });
                }
            } else if (rtEnabled &&
                       ((hasVpag && vpagClusterCount > 128u) || hasDenseCdag || sourceTriCount >= 512u)) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning,
                    "R001",
                    file.RelativePath,
                    "RTPR",
                    file.RelativePath,
                    "High-density Nanite/static mesh '" + file.RelativePath +
                        "' lacks cooked RTPR coarse ray-tracing proxy with EnableRayTracing=true",
                    prov
                });
            }
        }
    }

    void ValidateProjectAndSceneRTConfig(const CookSnapshot& snapshot,
                                         const CookGraph& graph,
                                         const AssetLintOptions& options,
                                         bool isShippingProfile,
                                         std::vector<CookGraphDiagnostic>& outDiagnostics) {
        const auto& rs = snapshot.Config.RenderSettings;
        const std::string projRel = PathToUtf8(snapshot.ProjectPath.filename());
        const std::vector<std::string> projProv = { projRel.empty() ? "Project.kiteproj" : projRel };
        const std::string projSource = projProv.front();

        if (!IsValidRTQualityPreset(rs.RTQualityPreset)) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error,
                "R002",
                projSource,
                "RenderSettings.RTQualityPreset",
                std::to_string(rs.RTQualityPreset),
                "Unrecognized RTQualityPreset '" + std::to_string(rs.RTQualityPreset) +
                    "' (expected 0=Off, 1=Medium, 2=High, 3=Ultra, 4=Custom)",
                projProv
            });
        }
        if (!IsValidSSRBackend(rs.SSRBackend)) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error,
                "R002",
                projSource,
                "RenderSettings.SSRBackend",
                std::to_string(rs.SSRBackend),
                "Unrecognized SSRBackend '" + std::to_string(rs.SSRBackend) +
                    "' in project Ray Tracing configuration (expected 0=StochasticHiZ, 1=RTReflection)",
                projProv
            });
        }

        const bool isRTReflBackend = (rs.SSRBackend == static_cast<int>(SSRBackendMode::RTReflection));
        if (rs.EnableRayTracing) {
            if (!std::isfinite(rs.RayTracingMaxDistance) || rs.RayTracingMaxDistance <= 0.0f || rs.RayTracingMaxDistance > 10000.0f) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "R002",
                    projSource,
                    "RenderSettings.RayTracingMaxDistance",
                    std::to_string(rs.RayTracingMaxDistance),
                    "RayTracingMaxDistance must be finite and within (0, 10000] meters when EnableRayTracing=true",
                    projProv
                });
            }
            if ((rs.EnableRTShadows && (rs.RTShadowSamplesPerPixel == 0u || rs.RTShadowSamplesPerPixel > 16u)) ||
                rs.RTShadowSamplesPerPixel > 16u) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "R002",
                    projSource,
                    "RenderSettings.RTShadowSamplesPerPixel",
                    std::to_string(rs.RTShadowSamplesPerPixel),
                    "RTShadowSamplesPerPixel must be within [1, 16] when RT Shadows are enabled",
                    projProv
                });
            }
            if (rs.RTQualityPreset == static_cast<int>(RayTracingQualityPreset::Off)) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    isShippingProfile ? CookGraphDiagnosticSeverity::Error : CookGraphDiagnosticSeverity::Warning,
                    "R002",
                    projSource,
                    "RenderSettings.RTQualityPreset",
                    "Off",
                    "EnableRayTracing=true conflicts with RTQualityPreset=Off",
                    projProv
                });
            }
            if (isShippingProfile && !rs.EnableRTShadows && !rs.EnableRTReflections && !isRTReflBackend) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning,
                    "R002",
                    projSource,
                    "RenderSettings.EnableRayTracing",
                    "Shipping",
                    "Shipping profile enables Hardware Ray Tracing while RTShadows and RTReflections are both disabled",
                    projProv
                });
            }
        } else if (isRTReflBackend) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                isShippingProfile ? CookGraphDiagnosticSeverity::Error : CookGraphDiagnosticSeverity::Warning,
                "R002",
                projSource,
                "RenderSettings.SSRBackend",
                "RTReflection",
                "EnableRayTracing=false while SSRBackend=RTReflection explicitly requests ray-traced reflections; raster fallback forced",
                projProv
            });
        }

        // Scan optional raw RT budget keys in .kiteproj text (e.g. MaxRTInstances / RTASMemoryBudgetMB)
        if (!snapshot.ProjectPath.empty()) {
            const std::string projText = FileSystem::ReadTextFile(snapshot.ProjectPath);
            std::istringstream iss(projText);
            std::string line;
            while (std::getline(iss, line)) {
                std::string k, v;
                if (!ParseKeyValue(line, k, v)) continue;
                int iv = 0;
                if (k == "MaxRTInstances" && ParseIntStrict(v, iv) && (iv <= 0 || iv > 1000000)) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "R002",
                        projSource,
                        "RenderSettings.MaxRTInstances",
                        StripQuotes(v),
                        "MaxRTInstances must be within [1, 1000000] for valid RT TLAS budgeting",
                        projProv
                    });
                } else if (k == "RTASMemoryBudgetMB" && ParseIntStrict(v, iv) && (iv <= 0 || iv > 4096)) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "R002",
                        projSource,
                        "RenderSettings.RTASMemoryBudgetMB",
                        StripQuotes(v),
                        "RTASMemoryBudgetMB must be within [1, 4096] MB for valid AS residency",
                        projProv
                    });
                }
            }
        }

        // Inspect reachable scenes for invalid per-entity RTParticipation / conflicting flags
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
            for (auto entHandle : reg.view<IDComponent>()) {
                Entity ent{ entHandle, &sceneData };
                const auto* passive = sceneData.GetPassiveSections(ent);
                if (!passive) continue;
                const std::string entLabel = "Entity[" + std::to_string(static_cast<uint64_t>(ent.GetUUID())) + "]";

                for (const auto& sec : *passive) {
                    if (sec.SectionName != "MeshInstance3D" && sec.SectionName != "SkeletalMeshComponent") {
                        continue;
                    }
                    int rtParticipation = 0;
                    bool castRTShadows = true;
                    bool visibleRTRefl = true;
                    for (const auto& line : sec.Lines) {
                        std::string k, v;
                        if (!ParseKeyValue(line, k, v)) continue;
                        if (k == "RTParticipation") {
                            const std::string token = StripQuotes(v);
                            int parsed = -1;
                            if (token == "Default") parsed = 0;
                            else if (token == "ForceInclude") parsed = 1;
                            else if (token == "ExcludeFromRT") parsed = 2;
                            else (void)ParseIntStrict(token, parsed);

                            if (parsed < 0 || parsed > 2) {
                                outDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Error,
                                    "R002",
                                    file.RelativePath,
                                    entLabel + "." + sec.SectionName + ".RTParticipation",
                                    token,
                                    "Invalid RTParticipation enum value (expected 0=Default, 1=ForceInclude, 2=ExcludeFromRT)",
                                    prov
                                });
                            } else {
                                rtParticipation = parsed;
                            }
                        } else if (k == "CastRTShadows") {
                            (void)ParseBoolStrict(v, castRTShadows);
                        } else if (k == "VisibleInRTReflections") {
                            (void)ParseBoolStrict(v, visibleRTRefl);
                        }
                    }
                    if (rtParticipation == 1 && !castRTShadows && !visibleRTRefl) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning,
                            "R002",
                            file.RelativePath,
                            entLabel + "." + sec.SectionName + ".RTParticipation",
                            "ForceInclude",
                            "Entity forces TLAS inclusion (RTParticipation=ForceInclude) while both CastRTShadows and VisibleInRTReflections are false",
                            prov
                        });
                    }
                }
            }
        }

        if (options.ValidateM37ShaderPrewarm && rs.EnableRayTracing) {
            const std::filesystem::path shaderDir = ResolveShaderDirForLint(options, snapshot.ProjectDirectory);
            if (!shaderDir.empty()) {
                std::vector<M37ShaderAuditIssue> issues;
                const std::unordered_set<std::string>* prewarmPtr =
                    options.PrewarmedShaderVirtualPaths.empty() ? nullptr : &options.PrewarmedShaderVirtualPaths;
                if (!ShaderPrewarmer::AuditM47RTShaders(shaderDir, issues, prewarmPtr)) {
                    for (const auto& issue : issues) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "R002",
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

} // namespace

    void ValidateM47RayTracingAssets(
        const CookSnapshot& snapshot,
        const CookGraph& graph,
        const AssetLintOptions& options,
        bool isShippingProfile,
        std::vector<CookGraphDiagnostic>& outDiagnostics) {
        ValidateStaticMeshRTPR(snapshot, graph, isShippingProfile, outDiagnostics);
        ValidateProjectAndSceneRTConfig(snapshot, graph, options, isShippingProfile, outDiagnostics);
    }

} // namespace Kite::Detail
