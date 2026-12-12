#include <Kite/AssetLinter.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneDataDocument.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <functional>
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

    bool ParseBoolValue(std::string_view raw, bool& outVal) {
        const std::string l = LowerAscii(StripQuotes(raw));
        if (l == "true" || l == "1") { outVal = true; return true; }
        if (l == "false" || l == "0") { outVal = false; return true; }
        return false;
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

    bool ParseVec3Strict(std::string_view raw, glm::vec3& outVec) {
        std::string cleaned;
        cleaned.reserve(raw.size());
        for (char c : raw) {
            cleaned.push_back((c == '[' || c == ']' || c == ',') ? ' ' : c);
        }
        std::istringstream ss(cleaned);
        float a = 0.0f, b = 0.0f, c = 0.0f;
        std::string extra;
        if (!(ss >> a >> b >> c) || (ss >> extra)) return false;
        if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(c)) return false;
        outVec = glm::vec3(a, b, c);
        return true;
    }

    bool ParseKeyValue(std::string_view line, std::string& outKey, std::string& outVal) {
        const size_t colon = line.find(':');
        if (colon == std::string_view::npos) return false;
        outKey = TrimCopy(line.substr(0, colon));
        outVal = TrimCopy(line.substr(colon + 1));
        return !outKey.empty();
    }

} // namespace

void ValidateM46AtmosphereAssets(const CookSnapshot& snapshot,
                                 const CookGraph& graph,
                                 bool isShippingProfile,
                                 std::vector<CookGraphDiagnostic>& outDiagnostics)
{
    auto findProv = [&](const std::string& normKey, const std::string& fallbackPath) -> std::vector<std::string> {
        if (const auto it = graph.ProvenanceByAsset.find(normKey); it != graph.ProvenanceByAsset.end() && !it->second.empty()) {
            return it->second;
        }
        return { fallbackPath };
    };

    for (const auto& relPath : graph.ReachableRuntimeAssets) {
        const std::string normKey = NormKey(relPath);
        const auto idxIt = snapshot.FileIndexByKey.find(normKey);
        if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) continue;

        const CookSnapshotFile& file = snapshot.Files[idxIt->second];
        if (LowerAscii(PathToUtf8(file.AbsolutePath.extension())) != ".kitescene") continue;

        const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
        SceneData sceneData;
        sceneData.SetPassiveOnlyDocument(true);
        if (!SceneDataDocument::Deserialize(text, sceneData)) continue;

        const std::vector<std::string> prov = findProv(normKey, file.RelativePath);
        auto& registry = sceneData.GetRegistry();

        std::unordered_map<uint64_t, bool> directEditorOnly;
        std::unordered_map<uint64_t, uint64_t> parentMap;
        for (auto entHandle : registry.view<IDComponent>()) {
            const uint64_t eid = static_cast<uint64_t>(registry.get<IDComponent>(entHandle).ID);
            if (registry.all_of<HierarchyComponent>(entHandle)) {
                const auto p = registry.get<HierarchyComponent>(entHandle).Parent;
                if (p != entt::null && registry.valid(p) && registry.all_of<IDComponent>(p)) {
                    parentMap[eid] = static_cast<uint64_t>(registry.get<IDComponent>(p).ID);
                }
            }
            bool edOnly = false;
            if (const auto* passive = sceneData.GetPassiveSections(Entity{ entHandle, &sceneData })) {
                for (const auto& sec : *passive) {
                    if (sec.SectionName == "EntityStateComponent") {
                        for (const auto& line : sec.Lines) {
                            std::string k, v;
                            if (ParseKeyValue(line, k, v) && k == "EditorOnly") {
                                ParseBoolValue(v, edOnly);
                            }
                        }
                    }
                }
            }
            directEditorOnly[eid] = edOnly;
        }

        std::unordered_map<uint64_t, bool> effectiveEditorOnly;
        std::function<bool(uint64_t, int)> isEffectiveEditorOnly = [&](uint64_t eid, int depth) -> bool {
            if (const auto it = effectiveEditorOnly.find(eid); it != effectiveEditorOnly.end()) return it->second;
            if (depth > 256) return directEditorOnly[eid];
            bool res = directEditorOnly[eid];
            if (!res) {
                if (const auto pIt = parentMap.find(eid); pIt != parentMap.end() && pIt->second != 0) {
                    res = isEffectiveEditorOnly(pIt->second, depth + 1);
                }
            }
            effectiveEditorOnly[eid] = res;
            return res;
        };

        bool hasEnabledPhysicalSkySynced = false;
        std::string physicalSkyNodePath;
        bool hasAtmosphereSunLight = false;

        for (auto entHandle : registry.view<IDComponent>()) {
            Entity ent{ entHandle, &sceneData };
            const uint64_t eid = static_cast<uint64_t>(ent.GetUUID());
            if (isEffectiveEditorOnly(eid, 0)) continue;
            const auto* passive = sceneData.GetPassiveSections(ent);
            if (!passive) continue;
            const std::string entLabel = "Entity[" + std::to_string(eid) + "]";

            for (const auto& sec : *passive) {
                if (sec.SectionName == "SkyboxComponent") {
                    bool enabled = true;
                    int skyType = 2; // PhysicalAtmosphere default since M46
                    bool syncWithSun = true;
                    float planetRadiusKm = 6360.0f;
                    float atmosphereHeightKm = 60.0f;
                    float rayleighScaleH = 8.0f;
                    float mieScaleH = 1.2f;
                    float mieAniso = 0.80f;
                    float ozoneCenterKm = 25.0f;
                    float ozoneWidthKm = 15.0f;
                    float apDistKm = 32.0f;
                    float apStartDistKm = 0.0f;
                    glm::vec3 rayleigh{ 0.005802f, 0.013558f, 0.033100f };
                    glm::vec3 mieScatter{ 0.003996f };
                    glm::vec3 mieAbs{ 0.000444f };
                    glm::vec3 ozoneAbs{ 0.000650f, 0.001881f, 0.000085f };
                    bool badNumber = false;

                    for (const auto& line : sec.Lines) {
                        std::string k, v;
                        if (!ParseKeyValue(line, k, v)) continue;
                        float fv = 0.0f;
                        glm::vec3 vv(0.0f);
                        if (k == "Enabled") ParseBoolValue(v, enabled);
                        else if (k == "SkyboxType" || k == "Type") {
                            if (ParseFloatStrict(v, fv)) skyType = static_cast<int>(std::llround(fv));
                        } else if (k == "SyncWithSun") ParseBoolValue(v, syncWithSun);
                        else if (k == "PlanetRadiusKm") { if (!ParseFloatStrict(v, planetRadiusKm)) badNumber = true; }
                        else if (k == "AtmosphereHeightKm") { if (!ParseFloatStrict(v, atmosphereHeightKm)) badNumber = true; }
                        else if (k == "RayleighScaleHeightKm") { if (!ParseFloatStrict(v, rayleighScaleH)) badNumber = true; }
                        else if (k == "MieScaleHeightKm") { if (!ParseFloatStrict(v, mieScaleH)) badNumber = true; }
                        else if (k == "MieAnisotropy") { if (!ParseFloatStrict(v, mieAniso)) badNumber = true; }
                        else if (k == "OzoneCenterKm") { if (!ParseFloatStrict(v, ozoneCenterKm)) badNumber = true; }
                        else if (k == "OzoneWidthKm") { if (!ParseFloatStrict(v, ozoneWidthKm)) badNumber = true; }
                        else if (k == "AerialPerspectiveDistanceKm") { if (!ParseFloatStrict(v, apDistKm)) badNumber = true; }
                        else if (k == "AerialPerspectiveStartDistanceKm") { if (!ParseFloatStrict(v, apStartDistKm)) badNumber = true; }
                        else if (k == "RayleighScattering") { if (!ParseVec3Strict(v, rayleigh)) badNumber = true; }
                        else if (k == "MieScatteringCoeff") { if (!ParseVec3Strict(v, mieScatter)) badNumber = true; }
                        else if (k == "MieAbsorptionCoeff") { if (!ParseVec3Strict(v, mieAbs)) badNumber = true; }
                        else if (k == "OzoneAbsorption") { if (!ParseVec3Strict(v, ozoneAbs)) badNumber = true; }
                    }

                    if (!enabled || skyType != 2) continue;

                    const std::string nodePath = entLabel + ".SkyboxComponent";
                    if (syncWithSun) {
                        hasEnabledPhysicalSkySynced = true;
                        if (physicalSkyNodePath.empty()) physicalSkyNodePath = nodePath;
                    }

                    auto emitL005 = [&](const std::string& field, const std::string& valStr, const std::string& msg) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "L005",
                            file.RelativePath, nodePath + "." + field, valStr, msg, prov
                        });
                    };

                    if (badNumber || planetRadiusKm < 100.0f) {
                        emitL005("PlanetRadiusKm", std::to_string(planetRadiusKm),
                                 "PhysicalAtmosphere PlanetRadiusKm must be finite and >= 100.0 km");
                    }
                    if (atmosphereHeightKm <= 0.5f || atmosphereHeightKm > 1000.0f) {
                        emitL005("AtmosphereHeightKm", std::to_string(atmosphereHeightKm),
                                 "PhysicalAtmosphere AtmosphereHeightKm must be within (0.5, 1000.0] km");
                    }
                    if (rayleighScaleH <= 0.05f || mieScaleH <= 0.05f || ozoneWidthKm <= 0.05f || ozoneCenterKm < 0.0f) {
                        emitL005("ScaleHeights", "",
                                 "PhysicalAtmosphere scale heights and OzoneWidthKm must be strictly positive");
                    }
                    if (mieAniso < -0.99f || mieAniso > 0.99f) {
                        emitL005("MieAnisotropy", std::to_string(mieAniso),
                                 "PhysicalAtmosphere MieAnisotropy must be within [-0.99, 0.99]");
                    }
                    if (rayleigh.x < 0.0f || rayleigh.y < 0.0f || rayleigh.z < 0.0f ||
                        mieScatter.x < 0.0f || mieScatter.y < 0.0f || mieScatter.z < 0.0f ||
                        mieAbs.x < 0.0f || mieAbs.y < 0.0f || mieAbs.z < 0.0f ||
                        ozoneAbs.x < 0.0f || ozoneAbs.y < 0.0f || ozoneAbs.z < 0.0f) {
                        emitL005("MediaCoefficients", "",
                                 "PhysicalAtmosphere Rayleigh, Mie, and Ozone coefficients must be non-negative");
                    }
                    if (apStartDistKm < 0.0f || apDistKm < 0.5f || apStartDistKm >= apDistKm) {
                        emitL005("AerialPerspectiveStartDistanceKm", std::to_string(apStartDistKm),
                                 "AerialPerspectiveStartDistanceKm must be >= 0 and strictly less than AerialPerspectiveDistanceKm");
                    }
                } else if (sec.SectionName == "DirectionalLightComponent") {
                    bool atmoSun = true;
                    bool useTemp = false;
                    float tempK = 6500.0f;
                    float srcDeg = 0.53f;
                    float intensity = 1.0f;

                    for (const auto& line : sec.Lines) {
                        std::string k, v;
                        if (!ParseKeyValue(line, k, v)) continue;
                        if (k == "AtmosphereSunLight") ParseBoolValue(v, atmoSun);
                        else if (k == "UseTemperature") ParseBoolValue(v, useTemp);
                        else if (k == "TemperatureK") ParseFloatStrict(v, tempK);
                        else if (k == "SourceAngleDeg") ParseFloatStrict(v, srcDeg);
                        else if (k == "Intensity") ParseFloatStrict(v, intensity);
                    }

                    if (atmoSun) {
                        hasAtmosphereSunLight = true;
                        const std::string nodePath = entLabel + ".DirectionalLightComponent";
                        if (intensity > 50.0f || (useTemp && (tempK < 1000.0f || tempK > 20000.0f)) || srcDeg <= 0.0f || srcDeg > 30.0f) {
                            outDiagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Warning, "L006",
                                file.RelativePath, nodePath, "",
                                "AtmosphereSunLight DirectionalLight has out-of-range physical coupling parameters "
                                "(Intensity <= 50, TemperatureK in [1000, 20000], SourceAngleDeg in (0, 30])",
                                prov
                            });
                        }
                    }
                }
            }
        }

        if (isShippingProfile && hasEnabledPhysicalSkySynced && !hasAtmosphereSunLight) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Warning, "L006",
                file.RelativePath, physicalSkyNodePath + ".SyncWithSun", "",
                "Shipping scene enables PhysicalAtmosphere (SyncWithSun=true) without any DirectionalLightComponent (AtmosphereSunLight=true)",
                prov
            });
        }
    }
}

} // namespace Kite::Detail
