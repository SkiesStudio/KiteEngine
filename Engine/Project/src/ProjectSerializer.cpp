#include <Kite/Path.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cmath>

namespace Kite {

    static std::string Trim(const std::string& str) {
        size_t first = str.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return "";
        size_t last = str.find_last_not_of(" \t\r\n");
        return str.substr(first, (last - first + 1));
    }

    static float ClampFiniteFloat(float v, float lo, float hi, float fallback) {
        if (!std::isfinite(v)) return fallback;
        return std::clamp(v, lo, hi);
    }

    static int ClampMSAASamples(int samples) {
        if (samples >= 8) return 8;
        if (samples >= 4) return 4;
        if (samples >= 2) return 2;
        return 1;
    }

    static void ClampRenderSettings(ProjectRenderSettings& cfg) {
        cfg.FogQuality = std::clamp(cfg.FogQuality, 0, 3);
        cfg.FogTemporalWeight = ClampFiniteFloat(cfg.FogTemporalWeight, 0.0f, 0.9f, 0.8f);
        cfg.FogOverride = std::clamp(cfg.FogOverride, -1, 1);
        cfg.DDGIOverride = std::clamp(cfg.DDGIOverride, -1, 1);
        cfg.ToneMappingMode = std::clamp(cfg.ToneMappingMode, 0, 3);
        cfg.Exposure = ClampFiniteFloat(cfg.Exposure, 0.05f, 16.0f, 1.0f);
        cfg.Gamma = ClampFiniteFloat(cfg.Gamma, 1.0f, 4.0f, 2.2f);
        cfg.WhitePoint = ClampFiniteFloat(cfg.WhitePoint, 0.5f, 32.0f, 4.0f);
        cfg.AutoExposureMin = ClampFiniteFloat(cfg.AutoExposureMin, 0.001f, 16.0f, 0.1f);
        cfg.AutoExposureMax = std::clamp(
            std::isfinite(cfg.AutoExposureMax) ? cfg.AutoExposureMax : 10.0f,
            std::max(0.05f, cfg.AutoExposureMin + 0.01f),
            64.0f);
        cfg.AutoExposureSpeed = ClampFiniteFloat(cfg.AutoExposureSpeed, 0.05f, 32.0f, 3.0f);
        cfg.AutoExposureKeyValue = ClampFiniteFloat(cfg.AutoExposureKeyValue, 0.01f, 2.0f, 0.18f);
        cfg.MSAASamples = ClampMSAASamples(cfg.MSAASamples);
        cfg.PlanarReflectionResolutionScale = ClampFiniteFloat(cfg.PlanarReflectionResolutionScale, 0.25f, 1.0f, 0.5f);
        cfg.PlanarReflectionStrength = ClampFiniteFloat(cfg.PlanarReflectionStrength, 0.0f, 2.0f, 1.0f);
        cfg.PlanarReflectionMaxRoughness = ClampFiniteFloat(cfg.PlanarReflectionMaxRoughness, 0.02f, 1.0f, 0.45f);
        cfg.ReflectionCaptureMaxProbesPerFrame = std::clamp(cfg.ReflectionCaptureMaxProbesPerFrame, 1, 8);
        cfg.ReflectionCaptureMaxFacesPerFrame = std::clamp(cfg.ReflectionCaptureMaxFacesPerFrame, 1, 48);
        constexpr uint64_t kMinBudget = 8ull * 1024ull * 1024ull;
        constexpr uint64_t kMaxBudget = 512ull * 1024ull * 1024ull;
        cfg.ReflectionCaptureCacheBudgetBytes = std::clamp(cfg.ReflectionCaptureCacheBudgetBytes, kMinBudget, kMaxBudget);
        cfg.QualityPreset = std::clamp(cfg.QualityPreset, 0, 4);
        cfg.GTAOSliceCount = std::clamp(cfg.GTAOSliceCount, 2, 8);
        cfg.GTAOStepCount = std::clamp(cfg.GTAOStepCount, 2, 8);
        cfg.ContactShadowSteps = std::clamp(cfg.ContactShadowSteps, 8, 32);
        cfg.SSRMaxSteps = std::clamp(cfg.SSRMaxSteps, 16, 96);
        cfg.RenderScale = ClampFiniteFloat(cfg.RenderScale, 0.50f, 1.00f, 1.0f);
        cfg.VSMFilterMode = std::clamp(cfg.VSMFilterMode, 0, 3);
        cfg.VSMDirectionalClipmapCount = std::clamp(cfg.VSMDirectionalClipmapCount, 1, 6);
        cfg.VSMPhysicalPoolBudgetMB = std::clamp(cfg.VSMPhysicalPoolBudgetMB, 16, 256);
        cfg.VSMLocalLightMaxResolution = std::clamp(cfg.VSMLocalLightMaxResolution, 512, 4096);
    }

    void ProjectSerializer::AppendRenderSettingsYaml(std::ostream& out, const ProjectRenderSettings& raw) {
        ProjectRenderSettings rs = raw;
        ClampRenderSettings(rs);
        out << "  RenderSettings:\n";
        out << "    EnableShadows: " << (rs.EnableShadows ? "true" : "false") << "\n";
        out << "    EnableSkybox: " << (rs.EnableSkybox ? "true" : "false") << "\n";
        out << "    EnableGTAO: " << (rs.EnableGTAO ? "true" : "false") << "\n";
        out << "    EnableContactShadows: " << (rs.EnableContactShadows ? "true" : "false") << "\n";
        out << "    EnableBloom: " << (rs.EnableBloom ? "true" : "false") << "\n";
        out << "    EnableSubsurfaceScattering: " << (rs.EnableSubsurfaceScattering ? "true" : "false") << "\n";
        out << "    EnableVolumetricFog: " << (rs.EnableVolumetricFog ? "true" : "false") << "\n";
        out << "    FogOverride: " << rs.FogOverride << "\n";
        out << "    FogQuality: " << rs.FogQuality << "\n";
        out << "    FogTemporalWeight: " << rs.FogTemporalWeight << "\n";
        out << "    EnableDDGI: " << (rs.EnableDDGI ? "true" : "false") << "\n";
        out << "    DDGIOverride: " << rs.DDGIOverride << "\n";
        out << "    EnableToneMapping: " << (rs.EnableToneMapping ? "true" : "false") << "\n";
        out << "    ToneMappingMode: " << rs.ToneMappingMode << "\n";
        out << "    Exposure: " << rs.Exposure << "\n";
        out << "    Gamma: " << rs.Gamma << "\n";
        out << "    WhitePoint: " << rs.WhitePoint << "\n";
        out << "    EnableAutoExposure: " << (rs.EnableAutoExposure ? "true" : "false") << "\n";
        out << "    AutoExposureMin: " << rs.AutoExposureMin << "\n";
        out << "    AutoExposureMax: " << rs.AutoExposureMax << "\n";
        out << "    AutoExposureSpeed: " << rs.AutoExposureSpeed << "\n";
        out << "    AutoExposureKeyValue: " << rs.AutoExposureKeyValue << "\n";
        out << "    EnableFXAA: " << (rs.EnableFXAA ? "true" : "false") << "\n";
        out << "    EnableTAA: " << (rs.EnableTAA ? "true" : "false") << "\n";
        out << "    MSAASamples: " << rs.MSAASamples << "\n";
        out << "    EnableSSR: " << (rs.EnableSSR ? "true" : "false") << "\n";
        out << "    EnablePlanarReflections: " << (rs.EnablePlanarReflections ? "true" : "false") << "\n";
        out << "    PlanarReflectionResolutionScale: " << rs.PlanarReflectionResolutionScale << "\n";
        out << "    PlanarReflectionStrength: " << rs.PlanarReflectionStrength << "\n";
        out << "    PlanarReflectionMaxRoughness: " << rs.PlanarReflectionMaxRoughness << "\n";
        out << "    ReflectionCaptureMaxProbesPerFrame: " << rs.ReflectionCaptureMaxProbesPerFrame << "\n";
        out << "    ReflectionCaptureMaxFacesPerFrame: " << rs.ReflectionCaptureMaxFacesPerFrame << "\n";
        out << "    ReflectionCaptureCacheBudgetBytes: " << rs.ReflectionCaptureCacheBudgetBytes << "\n";
        out << "    QualityPreset: " << rs.QualityPreset << "\n";
        out << "    GTAOSliceCount: " << rs.GTAOSliceCount << "\n";
        out << "    GTAOStepCount: " << rs.GTAOStepCount << "\n";
        out << "    ContactShadowSteps: " << rs.ContactShadowSteps << "\n";
        out << "    SSRMaxSteps: " << rs.SSRMaxSteps << "\n";
        out << "    RenderScale: " << rs.RenderScale << "\n";
        out << "    EnableVirtualShadowMaps: " << (rs.EnableVirtualShadowMaps ? "true" : "false") << "\n";
        out << "    VSMFilterMode: " << rs.VSMFilterMode << "\n";
        out << "    VSMDirectionalClipmapCount: " << rs.VSMDirectionalClipmapCount << "\n";
        out << "    VSMPhysicalPoolBudgetMB: " << rs.VSMPhysicalPoolBudgetMB << "\n";
        out << "    VSMLocalLightMaxResolution: " << rs.VSMLocalLightMaxResolution << "\n";
        out << "    EnableClusteredLighting: " << (rs.EnableClusteredLighting ? "true" : "false") << "\n";
        out << "    EnableBindlessMaterials: " << (rs.EnableBindlessMaterials ? "true" : "false") << "\n";
        out << "    EnableDecals: " << (rs.EnableDecals ? "true" : "false") << "\n";
    }

    static void ClampPhysicsSettings(ProjectPhysicsSettings& cfg) {
        cfg.Gravity.x = ClampFiniteFloat(cfg.Gravity.x, -1000.0f, 1000.0f, 0.0f);
        cfg.Gravity.y = ClampFiniteFloat(cfg.Gravity.y, -1000.0f, 1000.0f, -9.81f);
        cfg.Gravity.z = ClampFiniteFloat(cfg.Gravity.z, -1000.0f, 1000.0f, 0.0f);
        cfg.FixedTimestep = ClampFiniteFloat(cfg.FixedTimestep, 1.0f / 240.0f, 1.0f / 15.0f, 1.0f / 60.0f);
        cfg.MaxFixedSubsteps = std::clamp(cfg.MaxFixedSubsteps, 1u, 16u);
        cfg.CollisionSteps = std::clamp(cfg.CollisionSteps, 1, 4);
        cfg.NumVelocitySteps = std::clamp(cfg.NumVelocitySteps, 2u, 64u);
        cfg.NumPositionSteps = std::clamp(cfg.NumPositionSteps, 1u, 32u);
        cfg.MaxBodies = std::clamp(cfg.MaxBodies, 256u, 1048576u);
        cfg.MaxBodyPairs = std::clamp(cfg.MaxBodyPairs, 512u, 1048576u);
        cfg.MaxContactConstraints = std::clamp(cfg.MaxContactConstraints, 512u, 1048576u);
        cfg.TempAllocatorSizeMB = std::clamp(cfg.TempAllocatorSizeMB, 4u, 256u);
        cfg.BounceVelocityThreshold = ClampFiniteFloat(cfg.BounceVelocityThreshold, 0.0f, 100.0f, 1.0f);
        cfg.PenetrationSlop = ClampFiniteFloat(cfg.PenetrationSlop, 1.0e-4f, 0.5f, 0.02f);
    }

    void ProjectSerializer::AppendPhysicsSettingsYaml(std::ostream& out, const ProjectPhysicsSettings& raw) {
        ProjectPhysicsSettings ps = raw;
        ClampPhysicsSettings(ps);
        out << "  PhysicsSettings:\n";
        out << "    ScalePreset: " << PhysicsScalePresetToString(ps.ScalePreset) << "\n";
        out << "    Gravity: " << ps.Gravity.x << " " << ps.Gravity.y << " " << ps.Gravity.z << "\n";
        out << "    FixedTimestep: " << ps.FixedTimestep << "\n";
        out << "    MaxFixedSubsteps: " << ps.MaxFixedSubsteps << "\n";
        out << "    CollisionSteps: " << ps.CollisionSteps << "\n";
        out << "    NumVelocitySteps: " << ps.NumVelocitySteps << "\n";
        out << "    NumPositionSteps: " << ps.NumPositionSteps << "\n";
        out << "    MaxBodies: " << ps.MaxBodies << "\n";
        out << "    MaxBodyPairs: " << ps.MaxBodyPairs << "\n";
        out << "    MaxContactConstraints: " << ps.MaxContactConstraints << "\n";
        out << "    TempAllocatorSizeMB: " << ps.TempAllocatorSizeMB << "\n";
        out << "    BounceVelocityThreshold: " << ps.BounceVelocityThreshold << "\n";
        out << "    PenetrationSlop: " << ps.PenetrationSlop << "\n";
        out << "    AllowSleepingByDefault: " << (ps.AllowSleepingByDefault ? "true" : "false") << "\n";
        out << "    DeterministicSimulation: " << (ps.DeterministicSimulation ? "true" : "false") << "\n";
    }

    ProjectSerializer::ProjectSerializer(std::shared_ptr<Project> project)
        : m_Project(project) {
    }

    std::string ProjectSerializer::SerializeToString() const {
        if (!m_Project) return {};

        const auto& config = m_Project->GetConfig();
        std::stringstream fout;
        fout << "# Kite Engine Project Configuration File\n";
        fout << "Project:\n";
        fout << "  SchemaVersion: " << config.SchemaVersion << "\n";
        fout << "  Name: " << config.Name << "\n";
        fout << "  StartScene: " << PathToUtf8(config.StartScene) << "\n";
        fout << "  AssetDirectory: " << PathToUtf8(config.AssetDirectory) << "\n";
        const auto scriptDir = config.ScriptDirectory.empty() ? std::filesystem::path("Scripts") : config.ScriptDirectory;
        fout << "  ScriptDirectory: " << PathToUtf8(scriptDir) << "\n";
        fout << "  RHIBackend: " << config.RHIBackend << "\n";
        if (!config.RuntimeSnapshot.empty()) {
            fout << "  RuntimeSnapshot: " << config.RuntimeSnapshot << "\n";
        }
        if (!config.IncludedScenes.empty()) {
            fout << "  IncludedScenes:\n";
            for (const auto& scene : config.IncludedScenes) {
                fout << "    - " << scene.generic_string() << "\n";
            }
        }
        if (!config.DynamicAssetRoots.empty()) {
            fout << "  DynamicAssetRoots:\n";
            for (const auto& root : config.DynamicAssetRoots) {
                fout << "    - " << root.generic_string() << "\n";
            }
        }
        const std::string defaultProfile = config.DefaultCookProfile.empty() ? "Development" : config.DefaultCookProfile;
        fout << "  DefaultCookProfile: " << defaultProfile << "\n";
        const auto& profiles = config.CookProfiles;
        if (!profiles.empty()) {
            fout << "  CookProfiles:\n";
            for (const auto& prof : profiles) {
                fout << "    - Name: " << prof.Name << "\n";
                fout << "      MaxTextureResolution: " << prof.MaxTextureResolution << "\n";
                fout << "      TextureCompressionPolicy: "
                     << (prof.TextureCompressionPolicy.empty() ? "BCn" : prof.TextureCompressionPolicy) << "\n";
                fout << "      CompressionLevel: " << std::clamp(prof.CompressionLevel, 0, 12) << "\n";
                fout << "      RejectOversizedTextures: " << (prof.RejectOversizedTextures ? "true" : "false") << "\n";
                fout << "      GenerateMeshLODs: " << (prof.GenerateMeshLODs ? "true" : "false") << "\n";
                fout << "      MaxMeshLODLevels: " << std::clamp<u32>(prof.MaxMeshLODLevels, 1u, 4u) << "\n";
                fout << "      GenerateMeshlets: " << (prof.GenerateMeshlets ? "true" : "false") << "\n";
                fout << "      GenerateVirtualGeometryPages: " << (prof.GenerateVirtualGeometryPages ? "true" : "false") << "\n";
                fout << "      NanitePagePoolBudgetMB: " << prof.NanitePagePoolBudgetMB << "\n";
                fout << "      VSMPhysicalPoolBudgetMB: " << prof.VSMPhysicalPoolBudgetMB << "\n";
                fout << "      SkeletalDeformedArenaBudgetMB: " << prof.SkeletalDeformedArenaBudgetMB << "\n";
            }
        }
        AppendRenderSettingsYaml(fout, config.RenderSettings);
        AppendPhysicsSettingsYaml(fout, config.PhysicsSettings);
        fout << "  LayerNames:\n";
        for (size_t i = 0; i < ProjectConfig::NumPhysicsLayers; ++i) {
            fout << "    " << i << ": " << config.LayerNames[i] << "\n";
        }
        fout << "  LayerCollisionMatrix:\n";
        for (size_t i = 0; i < ProjectConfig::NumPhysicsLayers; ++i) {
            fout << "    " << i << ": " << config.LayerCollisionMatrix[i] << "\n";
        }
        if (!config.InputActions.empty() || !config.InputAxes.empty()) {
            fout << "  InputBindings:\n";
            for (const auto& action : config.InputActions) {
                fout << "    Action: " << action.Name << "\n";
                for (const auto& b : action.Bindings) {
                    fout << "      Binding: " << static_cast<int>(b.Device) << " " << b.Code << "\n";
                }
            }
            for (const auto& axis : config.InputAxes) {
                fout << "    Axis: " << axis.Name << " " << axis.Deadzone << "\n";
                for (const auto& b : axis.Bindings) {
                    fout << "      AxisBinding: " << static_cast<int>(b.Device) << " " << b.PositiveCode << " "
                         << b.NegativeCode << " " << b.ScaleX << " " << b.ScaleY << " " << b.Scale << "\n";
                }
            }
        }
        fout << "  Plugins:\n";
        for (const auto& id : config.SelectedPlugins) fout << "    - " << id << "\n";

        return fout.str();
    }

    bool ProjectSerializer::Serialize(const std::filesystem::path& filepath) {
        if (!m_Project) return false;

        std::string outError;
        if (!FileSystem::WriteTextFileAtomically(filepath, SerializeToString(), &outError)) {
            KITE_ERROR("ProjectSerializer: Failed to atomically save project to '{0}': {1}", PathToUtf8(filepath), outError);
            return false;
        }

        KITE_INFO("ProjectSerializer: Successfully saved project to '{0}'", PathToUtf8(filepath));
        return true;
    }

    bool ProjectSerializer::Deserialize(const std::filesystem::path& filepath) {
        if (!m_Project) return false;

        std::string content = FileSystem::ReadTextFile(filepath);
        if (content.empty() && !FileSystem::Exists(filepath)) {
            KITE_ERROR("ProjectSerializer: Could not read file: '{0}'", PathToUtf8(filepath));
            return false;
        }

        enum class Section {
            None,
            Plugins,
            RenderSettings,
            PhysicsSettings,
            LayerNames,
            LayerMatrix,
            InputBindings,
            IncludedScenes,
            DynamicAssetRoots,
            CookProfiles
        };

        std::istringstream fin(content);
        ProjectConfig parsedConfig{};
        std::string line;
        bool inProjectSection = false;
        Section section = Section::None;
        bool sawSchema = false;
        bool sawCookProfiles = false;
        std::vector<std::string> selectedPlugins;
        std::vector<ProjectCookProfileConfig> parsedProfiles;

        auto parseBool = [](const std::string& val) { return val == "true" || val == "1"; };
        auto isValidRelativeAssetSubpath = [](const std::filesystem::path& p) {
            if (p.empty() || p.is_absolute()) return false;
            const auto norm = p.lexically_normal();
            return !norm.empty() && *norm.begin() != "..";
        };

        while (std::getline(fin, line)) {
            std::string trimmed = Trim(line);
            if (trimmed.empty() || trimmed[0] == '#') continue;

            if (trimmed == "Project:") {
                inProjectSection = true;
                section = Section::None;
                continue;
            }

            if (!inProjectSection) continue;

            if (trimmed == "Plugins:") {
                section = Section::Plugins;
            } else if (trimmed == "RenderSettings:") {
                section = Section::RenderSettings;
                parsedConfig.HasAuthoredRenderSettings = true;
            } else if (trimmed == "PhysicsSettings:") {
                section = Section::PhysicsSettings;
                parsedConfig.HasAuthoredPhysicsSettings = true;
            } else if (trimmed == "LayerNames:") {
                section = Section::LayerNames;
            } else if (trimmed == "LayerCollisionMatrix:") {
                section = Section::LayerMatrix;
            } else if (trimmed == "InputBindings:") {
                section = Section::InputBindings;
            } else if (trimmed == "IncludedScenes:") {
                section = Section::IncludedScenes;
            } else if (trimmed == "DynamicAssetRoots:") {
                section = Section::DynamicAssetRoots;
            } else if (trimmed == "CookProfiles:") {
                section = Section::CookProfiles;
                sawCookProfiles = true;
            } else if (trimmed.rfind("SchemaVersion:", 0) == 0) {
                try { parsedConfig.SchemaVersion = std::stoi(Trim(trimmed.substr(14))); }
                catch (...) { KITE_WARN("ProjectSerializer: invalid schema version in '{0}'", PathToUtf8(filepath)); return false; }
                sawSchema = true;
                section = Section::None;
            } else if (trimmed.rfind("Name:", 0) == 0) {
                parsedConfig.Name = Trim(trimmed.substr(5));
                section = Section::None;
            } else if (trimmed.rfind("StartScene:", 0) == 0) {
                parsedConfig.StartScene = PathFromUtf8(Trim(trimmed.substr(11)));
                section = Section::None;
            } else if (trimmed.rfind("AssetDirectory:", 0) == 0) {
                parsedConfig.AssetDirectory = PathFromUtf8(Trim(trimmed.substr(15)));
                section = Section::None;
            } else if (trimmed.rfind("ScriptDirectory:", 0) == 0) {
                parsedConfig.ScriptDirectory = PathFromUtf8(Trim(trimmed.substr(16)));
                section = Section::None;
            } else if (trimmed.rfind("RHIBackend:", 0) == 0) {
                parsedConfig.RHIBackend = Trim(trimmed.substr(11));
                section = Section::None;
            } else if (trimmed.rfind("RuntimeSnapshot:", 0) == 0) {
                parsedConfig.RuntimeSnapshot = Trim(trimmed.substr(16));
                section = Section::None;
            } else if (trimmed.rfind("DefaultCookProfile:", 0) == 0) {
                parsedConfig.DefaultCookProfile = Trim(trimmed.substr(19));
                if (parsedConfig.DefaultCookProfile.empty()) {
                    KITE_WARN("ProjectSerializer: empty DefaultCookProfile in '{0}'", PathToUtf8(filepath));
                    return false;
                }
                section = Section::None;
            } else if (section == Section::Plugins && trimmed.rfind("- ", 0) == 0) {
                const auto id = Trim(trimmed.substr(2));
                if (id.empty() || std::find(selectedPlugins.begin(), selectedPlugins.end(), id) != selectedPlugins.end()) {
                    KITE_WARN("ProjectSerializer: invalid or duplicate plugin selection in '{0}'", PathToUtf8(filepath));
                    return false;
                }
                selectedPlugins.push_back(id);
            } else if (section == Section::IncludedScenes && trimmed.rfind("- ", 0) == 0) {
                const auto raw = Trim(trimmed.substr(2));
                const auto rel = PathFromUtf8(raw).lexically_normal();
                if (!isValidRelativeAssetSubpath(rel)) {
                    KITE_WARN("ProjectSerializer: invalid IncludedScenes entry '{0}' in '{1}'", raw, PathToUtf8(filepath));
                    return false;
                }
                if (std::find(parsedConfig.IncludedScenes.begin(), parsedConfig.IncludedScenes.end(), rel) != parsedConfig.IncludedScenes.end()) {
                    KITE_WARN("ProjectSerializer: duplicate IncludedScenes entry '{0}' in '{1}'", raw, PathToUtf8(filepath));
                    return false;
                }
                parsedConfig.IncludedScenes.push_back(rel);
            } else if (section == Section::DynamicAssetRoots && trimmed.rfind("- ", 0) == 0) {
                const auto raw = Trim(trimmed.substr(2));
                const auto rel = PathFromUtf8(raw).lexically_normal();
                if (!isValidRelativeAssetSubpath(rel)) {
                    KITE_WARN("ProjectSerializer: invalid DynamicAssetRoots entry '{0}' in '{1}'", raw, PathToUtf8(filepath));
                    return false;
                }
                if (std::find(parsedConfig.DynamicAssetRoots.begin(), parsedConfig.DynamicAssetRoots.end(), rel) != parsedConfig.DynamicAssetRoots.end()) {
                    KITE_WARN("ProjectSerializer: duplicate DynamicAssetRoots entry '{0}' in '{1}'", raw, PathToUtf8(filepath));
                    return false;
                }
                parsedConfig.DynamicAssetRoots.push_back(rel);
            } else if (section == Section::CookProfiles) {
                if (trimmed.rfind("- Name:", 0) == 0) {
                    ProjectCookProfileConfig prof{};
                    prof.Name = Trim(trimmed.substr(7));
                    if (prof.Name.empty() ||
                        std::any_of(parsedProfiles.begin(), parsedProfiles.end(), [&](const auto& p) { return p.Name == prof.Name; })) {
                        KITE_WARN("ProjectSerializer: invalid or duplicate CookProfile name '{0}' in '{1}'", prof.Name, PathToUtf8(filepath));
                        return false;
                    }
                    parsedProfiles.push_back(std::move(prof));
                } else if (!parsedProfiles.empty()) {
                    auto& prof = parsedProfiles.back();
                    const auto colon = trimmed.find(':');
                    if (colon != std::string::npos) {
                        const std::string key = Trim(trimmed.substr(0, colon));
                        const std::string val = Trim(trimmed.substr(colon + 1));
                        try {
                            if (key == "MaxTextureResolution") {
                                const unsigned long parsedRes = std::stoul(val);
                                prof.MaxTextureResolution = (parsedRes == 0)
                                    ? 0u
                                    : static_cast<u32>(std::clamp<unsigned long>(parsedRes, 64ul, 16384ul));
                            } else if (key == "TextureCompressionPolicy") {
                                if (val != "BCn" && val != "Uncompressed") {
                                    KITE_WARN("ProjectSerializer: invalid TextureCompressionPolicy '{0}' in '{1}'", val, PathToUtf8(filepath));
                                    return false;
                                }
                                prof.TextureCompressionPolicy = val;
                            } else if (key == "CompressionLevel") {
                                prof.CompressionLevel = std::clamp(std::stoi(val), 0, 12);
                            } else if (key == "RejectOversizedTextures") {
                                prof.RejectOversizedTextures = parseBool(val);
                            } else if (key == "GenerateMeshLODs") {
                                prof.GenerateMeshLODs = parseBool(val);
                            } else if (key == "MaxMeshLODLevels") {
                                const unsigned long parsedLevels = std::stoul(val);
                                prof.MaxMeshLODLevels = static_cast<u32>(std::clamp<unsigned long>(parsedLevels, 1ul, 4ul));
                            } else if (key == "GenerateMeshlets") {
                                prof.GenerateMeshlets = parseBool(val);
                            } else if (key == "GenerateVirtualGeometryPages") {
                                prof.GenerateVirtualGeometryPages = parseBool(val);
                            } else if (key == "NanitePagePoolBudgetMB") {
                                if (val.empty() || val[0] == '-') {
                                    KITE_WARN("ProjectSerializer: invalid NanitePagePoolBudgetMB '{0}' in '{1}'", val, PathToUtf8(filepath));
                                    return false;
                                }
                                const unsigned long parsedMB = std::stoul(val);
                                prof.NanitePagePoolBudgetMB = static_cast<u32>(parsedMB);
                            } else if (key == "VSMPhysicalPoolBudgetMB") {
                                if (val.empty() || val[0] == '-') {
                                    KITE_WARN("ProjectSerializer: invalid VSMPhysicalPoolBudgetMB '{0}' in '{1}'", val, PathToUtf8(filepath));
                                    return false;
                                }
                                const unsigned long parsedMB = std::stoul(val);
                                prof.VSMPhysicalPoolBudgetMB = static_cast<u32>(parsedMB);
                            } else if (key == "SkeletalDeformedArenaBudgetMB") {
                                if (val.empty() || val[0] == '-') {
                                    KITE_WARN("ProjectSerializer: invalid SkeletalDeformedArenaBudgetMB '{0}' in '{1}'", val, PathToUtf8(filepath));
                                    return false;
                                }
                                const unsigned long parsedMB = std::stoul(val);
                                prof.SkeletalDeformedArenaBudgetMB = static_cast<u32>(parsedMB);
                            }
                        } catch (...) {
                            KITE_WARN("ProjectSerializer: invalid CookProfile property '{0}' in '{1}'", key, PathToUtf8(filepath));
                            return false;
                        }
                    }
                }
            } else if (section == Section::InputBindings) {
                if (trimmed.rfind("Action:", 0) == 0) {
                    ProjectConfig::InputActionData act;
                    act.Name = Trim(trimmed.substr(7));
                    if (!act.Name.empty()) parsedConfig.InputActions.push_back(std::move(act));
                } else if (trimmed.rfind("Binding:", 0) == 0 && !parsedConfig.InputActions.empty()) {
                    std::istringstream iss(Trim(trimmed.substr(8)));
                    int dev = 0;
                    int code = 0;
                    if (iss >> dev >> code) {
                        parsedConfig.InputActions.back().Bindings.push_back(
                            ProjectConfig::InputActionBindingData{ static_cast<u8>(dev), code });
                    }
                } else if (trimmed.rfind("Axis:", 0) == 0) {
                    std::istringstream iss(Trim(trimmed.substr(5)));
                    ProjectConfig::InputAxisData ax;
                    if (iss >> ax.Name) {
                        iss >> ax.Deadzone;
                        parsedConfig.InputAxes.push_back(std::move(ax));
                    }
                } else if (trimmed.rfind("AxisBinding:", 0) == 0 && !parsedConfig.InputAxes.empty()) {
                    std::istringstream iss(Trim(trimmed.substr(12)));
                    int dev = 0;
                    int pos = 0;
                    int neg = 0;
                    float sx = 1.0f, sy = 0.0f, sc = 1.0f;
                    if (iss >> dev >> pos >> neg >> sx >> sy >> sc) {
                        parsedConfig.InputAxes.back().Bindings.push_back(
                            ProjectConfig::InputAxisBindingData{ static_cast<u8>(dev), pos, neg, sx, sy, sc });
                    }
                }
            } else if (section == Section::LayerNames) {
                const auto colon = trimmed.find(':');
                if (colon != std::string::npos) {
                    try {
                        const size_t idx = std::stoull(Trim(trimmed.substr(0, colon)));
                        if (idx < ProjectConfig::NumPhysicsLayers) {
                            parsedConfig.LayerNames[idx] = Trim(trimmed.substr(colon + 1));
                        }
                    } catch (...) {}
                }
            } else if (section == Section::LayerMatrix) {
                const auto colon = trimmed.find(':');
                if (colon != std::string::npos) {
                    try {
                        const size_t idx = std::stoull(Trim(trimmed.substr(0, colon)));
                        if (idx < ProjectConfig::NumPhysicsLayers) {
                            parsedConfig.LayerCollisionMatrix[idx] = static_cast<u32>(std::stoul(Trim(trimmed.substr(colon + 1))));
                        }
                    } catch (...) {}
                }
            } else if (section == Section::RenderSettings) {
                auto& rs = parsedConfig.RenderSettings;
                const auto colon = trimmed.find(':');
                if (colon != std::string::npos) {
                    const std::string key = Trim(trimmed.substr(0, colon));
                    const std::string val = Trim(trimmed.substr(colon + 1));
                    try {
                        if (key == "EnableShadows") rs.EnableShadows = parseBool(val);
                        else if (key == "EnableSkybox") rs.EnableSkybox = parseBool(val);
                        else if (key == "EnableGTAO") rs.EnableGTAO = parseBool(val);
                        else if (key == "EnableContactShadows") rs.EnableContactShadows = parseBool(val);
                        else if (key == "EnableBloom") rs.EnableBloom = parseBool(val);
                        else if (key == "EnableSubsurfaceScattering") rs.EnableSubsurfaceScattering = parseBool(val);
                        else if (key == "EnableVolumetricFog") rs.EnableVolumetricFog = parseBool(val);
                        else if (key == "FogOverride") rs.FogOverride = std::stoi(val);
                        else if (key == "FogQuality") rs.FogQuality = std::stoi(val);
                        else if (key == "FogTemporalWeight") rs.FogTemporalWeight = std::stof(val);
                        else if (key == "EnableDDGI") rs.EnableDDGI = parseBool(val);
                        else if (key == "DDGIOverride") rs.DDGIOverride = std::stoi(val);
                        else if (key == "EnableToneMapping") rs.EnableToneMapping = parseBool(val);
                        else if (key == "ToneMappingMode") rs.ToneMappingMode = std::stoi(val);
                        else if (key == "Exposure") rs.Exposure = std::stof(val);
                        else if (key == "Gamma") rs.Gamma = std::stof(val);
                        else if (key == "WhitePoint") rs.WhitePoint = std::stof(val);
                        else if (key == "EnableAutoExposure") rs.EnableAutoExposure = parseBool(val);
                        else if (key == "AutoExposureMin") rs.AutoExposureMin = std::stof(val);
                        else if (key == "AutoExposureMax") rs.AutoExposureMax = std::stof(val);
                        else if (key == "AutoExposureSpeed") rs.AutoExposureSpeed = std::stof(val);
                        else if (key == "AutoExposureKeyValue") rs.AutoExposureKeyValue = std::stof(val);
                        else if (key == "EnableFXAA") rs.EnableFXAA = parseBool(val);
                        else if (key == "EnableTAA") rs.EnableTAA = parseBool(val);
                        else if (key == "MSAASamples") rs.MSAASamples = std::stoi(val);
                        else if (key == "EnableSSR") rs.EnableSSR = parseBool(val);
                        else if (key == "EnablePlanarReflections") rs.EnablePlanarReflections = parseBool(val);
                        else if (key == "PlanarReflectionResolutionScale") rs.PlanarReflectionResolutionScale = std::stof(val);
                        else if (key == "PlanarReflectionStrength") rs.PlanarReflectionStrength = std::stof(val);
                        else if (key == "PlanarReflectionMaxRoughness") rs.PlanarReflectionMaxRoughness = std::stof(val);
                        else if (key == "ReflectionCaptureMaxProbesPerFrame") rs.ReflectionCaptureMaxProbesPerFrame = std::stoi(val);
                        else if (key == "ReflectionCaptureMaxFacesPerFrame") rs.ReflectionCaptureMaxFacesPerFrame = std::stoi(val);
                        else if (key == "ReflectionCaptureCacheBudgetBytes") rs.ReflectionCaptureCacheBudgetBytes = std::stoull(val);
                        else if (key == "QualityPreset") rs.QualityPreset = std::stoi(val);
                        else if (key == "GTAOSliceCount") rs.GTAOSliceCount = std::stoi(val);
                        else if (key == "GTAOStepCount") rs.GTAOStepCount = std::stoi(val);
                        else if (key == "ContactShadowSteps") rs.ContactShadowSteps = std::stoi(val);
                        else if (key == "SSRMaxSteps") rs.SSRMaxSteps = std::stoi(val);
                        else if (key == "RenderScale") rs.RenderScale = std::stof(val);
                        else if (key == "EnableVirtualShadowMaps") rs.EnableVirtualShadowMaps = parseBool(val);
                        else if (key == "VSMFilterMode") rs.VSMFilterMode = std::stoi(val);
                        else if (key == "VSMDirectionalClipmapCount") rs.VSMDirectionalClipmapCount = std::stoi(val);
                        else if (key == "VSMPhysicalPoolBudgetMB") rs.VSMPhysicalPoolBudgetMB = std::stoi(val);
                        else if (key == "VSMLocalLightMaxResolution") rs.VSMLocalLightMaxResolution = std::stoi(val);
                        else if (key == "EnableClusteredLighting") rs.EnableClusteredLighting = parseBool(val);
                        else if (key == "EnableBindlessMaterials") rs.EnableBindlessMaterials = parseBool(val);
                        else if (key == "EnableDecals") rs.EnableDecals = parseBool(val);
                    } catch (...) {}
                }
            } else if (section == Section::PhysicsSettings) {
                auto& ps = parsedConfig.PhysicsSettings;
                const auto colon = trimmed.find(':');
                if (colon != std::string::npos) {
                    const std::string key = Trim(trimmed.substr(0, colon));
                    const std::string val = Trim(trimmed.substr(colon + 1));
                    try {
                        if (key == "ScalePreset") {
                            ps.ApplyScalePreset(PhysicsScalePresetFromString(val));
                        } else if (key == "Gravity") {
                            std::istringstream gss(val);
                            glm::vec3 g = ps.Gravity;
                            if (gss >> g.x >> g.y >> g.z) ps.Gravity = g;
                        } else if (key == "FixedTimestep") ps.FixedTimestep = std::stof(val);
                        else if (key == "MaxFixedSubsteps") ps.MaxFixedSubsteps = static_cast<u32>(std::stoul(val));
                        else if (key == "CollisionSteps") ps.CollisionSteps = std::stoi(val);
                        else if (key == "NumVelocitySteps") ps.NumVelocitySteps = static_cast<u32>(std::stoul(val));
                        else if (key == "NumPositionSteps") ps.NumPositionSteps = static_cast<u32>(std::stoul(val));
                        else if (key == "MaxBodies") ps.MaxBodies = static_cast<u32>(std::stoul(val));
                        else if (key == "MaxBodyPairs") ps.MaxBodyPairs = static_cast<u32>(std::stoul(val));
                        else if (key == "MaxContactConstraints") ps.MaxContactConstraints = static_cast<u32>(std::stoul(val));
                        else if (key == "TempAllocatorSizeMB") ps.TempAllocatorSizeMB = static_cast<u32>(std::stoul(val));
                        else if (key == "BounceVelocityThreshold") ps.BounceVelocityThreshold = std::stof(val);
                        else if (key == "PenetrationSlop") ps.PenetrationSlop = std::stof(val);
                        else if (key == "AllowSleepingByDefault") ps.AllowSleepingByDefault = parseBool(val);
                        else if (key == "DeterministicSimulation") ps.DeterministicSimulation = parseBool(val);
                    } catch (...) {}
                }
            }
        }

        if (!sawSchema || parsedConfig.SchemaVersion != ProjectConfig::CurrentSchemaVersion) {
            KITE_WARN("ProjectSerializer: unsupported or missing project schema in '{0}'", PathToUtf8(filepath));
            return false;
        }
        if (parsedConfig.ScriptDirectory.empty()) {
            parsedConfig.ScriptDirectory = "Scripts";
        } else {
            const auto normScript = parsedConfig.ScriptDirectory.lexically_normal();
            if (parsedConfig.ScriptDirectory.is_absolute() ||
                (!normScript.empty() && *normScript.begin() == "..")) {
                KITE_WARN("ProjectSerializer: invalid ScriptDirectory '{0}' in '{1}' (must be relative to project root)",
                    PathToUtf8(parsedConfig.ScriptDirectory), PathToUtf8(filepath));
                return false;
            }
        }
        if (sawCookProfiles) {
            if (parsedProfiles.empty()) {
                KITE_WARN("ProjectSerializer: CookProfiles section cannot be empty in '{0}'", PathToUtf8(filepath));
                return false;
            }
            parsedConfig.CookProfiles = std::move(parsedProfiles);
        }
        if (!parsedConfig.FindCookProfile(parsedConfig.DefaultCookProfile)) {
            KITE_WARN("ProjectSerializer: DefaultCookProfile '{0}' not found in CookProfiles in '{1}'",
                parsedConfig.DefaultCookProfile, PathToUtf8(filepath));
            return false;
        }

        ClampRenderSettings(parsedConfig.RenderSettings);
        ClampPhysicsSettings(parsedConfig.PhysicsSettings);
        parsedConfig.SelectedPlugins = std::move(selectedPlugins);
        m_Project->GetConfig() = std::move(parsedConfig);

        m_Project->m_ProjectDirectory = filepath.parent_path();
        if (m_Project->m_ProjectDirectory.empty()) {
            m_Project->m_ProjectDirectory = std::filesystem::current_path();
        }

        KITE_INFO("ProjectSerializer: Successfully loaded project '{0}' from '{1}'",
            m_Project->GetConfig().Name, PathToUtf8(filepath));
        return true;
    }

}
