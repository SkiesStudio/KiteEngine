#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/PhysicsScalePreset.hpp>
#include <glm/glm.hpp>
#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace Kite {

    struct ProjectRenderSettings {
        // Environment & Lighting / Indirect (M30 Tier-A High Defaults)
        bool EnableShadows = true;
        bool EnableSkybox = true;
        bool EnableGTAO = true;
        bool EnableContactShadows = true;
        bool EnableBloom = true;
        bool EnableSubsurfaceScattering = true;
        bool EnableVolumetricFog = true;
        int FogOverride = -1; // -1 = use scene component setting, 0 = force off, 1 = force on
        int FogQuality = 2; // 0 = Low, 1 = Medium, 2 = High, 3 = Ultra
        float FogTemporalWeight = 0.8f;
        bool EnableDDGI = false;
        int DDGIOverride = -1; // -1 = use scene component setting, 0 = force off, 1 = force on

        // Exposure & Anti-Aliasing (M30 Tier-A High Defaults + M37 Cinema Color)
        bool EnableToneMapping = true;
        int ToneMappingMode = 0; // 0 = ACES Filmic, 1 = Reinhard, 2 = Uncharted 2, 3 = Linear Bypass, 4 = AgX, 5 = ACES 2.0
        float Exposure = 1.0f;
        float Gamma = 2.2f;
        float WhitePoint = 4.0f;
        bool AgXPunchy = false;
        bool UseExactSRGBOETF = true;
        float ColorContrast = 1.0f;
        float ColorSaturation = 1.0f;
        float VignetteIntensity = 0.0f;
        float WhiteBalanceTemperature = 6500.0f;
        float WhiteBalanceTint = 0.0f;
        glm::vec3 ColorLift{ 0.0f, 0.0f, 0.0f };
        glm::vec3 ColorGamma{ 1.0f, 1.0f, 1.0f };
        glm::vec3 ColorGain{ 1.0f, 1.0f, 1.0f };
        float ColorLUTIntensity = 0.0f;
        std::string ColorLUTPath;
        bool UsePhysicalCameraExposure = false;
        float CameraAperture = 4.0f;
        float CameraShutterSpeed = 1.0f / 125.0f;
        float CameraISO = 100.0f;
        float ExposureCompensationEV = 0.0f;
        float AutoExposureMinEV100 = -4.0f;
        float AutoExposureMaxEV100 = 16.0f;
        bool EnableDepthOfField = false;
        float DOFFocusDistance = 10.0f;
        float DOFFocalLengthMm = 50.0f;
        float DOFAperture = 2.8f;
        float DOFSensorHeightMm = 24.0f;
        float DOFMaxBlurRadiusPx = 12.0f;
        int DOFSampleCount = 24;
        bool EnableMotionBlur = false;
        float MotionBlurIntensity = 0.5f;
        float MotionBlurMaxVelocityPx = 32.0f;
        int MotionBlurSampleCount = 12;
        bool EnableAutoExposure = true;
        float AutoExposureMin = 0.1f;
        float AutoExposureMax = 10.0f;
        float AutoExposureSpeed = 3.0f;
        float AutoExposureKeyValue = 0.18f;
        bool EnableFXAA = false;
        bool EnableTAA = true;
        int MSAASamples = 1; // 1, 2, 4, 8

        // Reflections & Probe Capture Scheduling (M30 Tier-A High Defaults)
        bool EnableSSR = true;
        bool EnablePlanarReflections = true;
        float PlanarReflectionResolutionScale = 0.5f;
        float PlanarReflectionStrength = 1.0f;
        float PlanarReflectionMaxRoughness = 0.45f;
        int ReflectionCaptureMaxProbesPerFrame = 2;
        int ReflectionCaptureMaxFacesPerFrame = 12;
        uint64_t ReflectionCaptureCacheBudgetBytes = 64ull * 1024ull * 1024ull;

        // Quality preset & sample budgets (M30 Tier-A High Defaults)
        int QualityPreset = 2; // 0=Low, 1=Medium, 2=High, 3=Ultra, 4=Custom
        int GTAOSliceCount = 8;
        int GTAOStepCount = 7;
        int ContactShadowSteps = 16;
        int SSRMaxSteps = 64;
        // Opt-in. Legacy projects keep the full scan and no inherited screen threshold.
        bool EnableSpatialGridExtraction = false;
        int SpatialGridExtractionThreshold = 4096;
        bool EnableSmallFeatureInstanceCull = false;
        float DefaultMinScreenSizePx = 1.5f;
        float RenderScale = 1.0f; // [0.50, 1.00] Dynamic internal resolution scale

        // M29 Virtual Shadow Maps & M23/M28 Tier-A Capabilities
        bool EnableVirtualShadowMaps = true;
        int VSMFilterMode = 1; // 0=HardPCF, 1=SoftPCF, 2=PCSS, 3=SMRT
        int VSMDirectionalClipmapCount = 4;
        int VSMPhysicalPoolBudgetMB = 64;
        int VSMLocalLightMaxResolution = 4096;
        bool EnableClusteredLighting = true;
        bool EnableBindlessMaterials = true;
        bool EnableDecals = true;

        // M47 Hardware Ray Tracing 2.0 Settings (Off by default for M30..M46 backward compatibility)
        bool EnableRayTracing = false;
        int RTQualityPreset = 0; // 0=Off, 1=Medium, 2=High, 3=Ultra, 4=Custom
        bool EnableRTShadows = true;
        bool EnableRTReflections = true;
        int SSRBackend = 0; // 0=StochasticHiZ, 1=RTReflection
        int RTShadowSamplesPerPixel = 1;
        float RayTracingMaxDistance = 250.0f;

        // M48 Physical Water System
        bool EnableWater = true;
        int WaterQuality = 2; // 0=Low, 1=Medium, 2=High, 3=Ultra

        // M49 GPU Heightfield Terrain System
        int TerrainQuality = 2; // 0=Low, 1=Medium, 2=High, 3=Ultra
    };

    struct ProjectPhysicsSettings {
        PhysicsWorldScalePreset ScalePreset = PhysicsWorldScalePreset::Standard;
        glm::vec3 Gravity{ 0.0f, -9.81f, 0.0f };
        float FixedTimestep = 1.0f / 60.0f;      // clamped [1/240, 1/15]
        u32 MaxFixedSubsteps = 4;                // clamped [1, 16]
        i32 CollisionSteps = 1;                  // clamped [1, 4]
        u32 NumVelocitySteps = 10;               // clamped [2, 64]
        u32 NumPositionSteps = 2;                // clamped [1, 32]
        u32 MaxBodies = 10240;                   // clamped [256, 1048576]
        u32 MaxBodyPairs = 65536;                // clamped [512, 1048576]
        u32 MaxContactConstraints = 20480;       // clamped [512, 1048576]
        u32 TempAllocatorSizeMB = 32;            // clamped [4, 256]
        float BounceVelocityThreshold = 1.0f;    // clamped [0.0f, 100.0f]
        float PenetrationSlop = 0.02f;           // clamped [0.0001f, 0.5f]
        bool AllowSleepingByDefault = true;
        bool DeterministicSimulation = true;

        void ApplyScalePreset(PhysicsWorldScalePreset preset) noexcept {
            ScalePreset = preset;
            if (preset == PhysicsWorldScalePreset::Custom) {
                return;
            }
            const PhysicsScaleBudget budget = GetPhysicsScaleBudget(preset);
            MaxBodies = budget.MaxBodies;
            MaxBodyPairs = budget.MaxBodyPairs;
            MaxContactConstraints = budget.MaxContactConstraints;
            TempAllocatorSizeMB = budget.TempAllocatorSizeMB;
        }
    };

    struct ProjectCookProfileConfig {
        std::string Name;
        u32 MaxTextureResolution = 2048;
        std::string TextureCompressionPolicy = "BCn"; // "BCn" | "Uncompressed"
        int CompressionLevel = 6;                     // LZ4_HC level [0..12]
        bool RejectOversizedTextures = false;
        bool GenerateMeshLODs = true;
        u32 MaxMeshLODLevels = 4;
        bool GenerateMeshlets = true;
        bool GenerateVirtualGeometryPages = true;
        u32 NanitePagePoolBudgetMB = 256; // FixedSlotPagePool VRAM budget in MB (valid range [32..4096])
        u32 VSMPhysicalPoolBudgetMB = 64; // Bounded R32_UINT VSM physical page pool budget in MB (default 64 MB = 4K x 4K)
        u32 SkeletalDeformedArenaBudgetMB = 32; // Frame-ringed transient skeletal deformed vertex arena budget in MB
    };

    struct ProjectConfig {
        static constexpr int CurrentSchemaVersion = 2;
        static constexpr size_t NumPhysicsLayers = 32;

        static std::vector<ProjectCookProfileConfig> MakeDefaultCookProfiles() {
            return {
                ProjectCookProfileConfig{ "Development", 2048, "BCn", 3, false },
                ProjectCookProfileConfig{ "Shipping", 2048, "BCn", 9, false }
            };
        }

        static std::array<std::string, NumPhysicsLayers> MakeDefaultLayerNames() {
            std::array<std::string, NumPhysicsLayers> names{};
            names[0] = "Default";
            for (size_t i = 1; i < NumPhysicsLayers; ++i) {
                names[i] = "Layer " + std::to_string(i);
            }
            return names;
        }

        static std::array<u32, NumPhysicsLayers> MakeDefaultLayerCollisionMatrix() {
            std::array<u32, NumPhysicsLayers> matrix{};
            matrix.fill(0xFFFFFFFFu);
            return matrix;
        }

        int SchemaVersion = CurrentSchemaVersion;
        std::string Name = "Untitled";
        std::filesystem::path StartScene;
        std::filesystem::path AssetDirectory = "Content";
        std::filesystem::path ScriptDirectory = "Source";
        std::string RHIBackend = "Direct3D12"; // "Direct3D12", "Vulkan", "OpenGL"
        std::vector<std::string> SelectedPlugins;
        std::vector<std::filesystem::path> IncludedScenes;
        std::vector<std::filesystem::path> DynamicAssetRoots;
        std::string DefaultCookProfile = "Development";
        std::vector<ProjectCookProfileConfig> CookProfiles = MakeDefaultCookProfiles();
        std::string RuntimeSnapshot; // Set only in a compiled product's packaged configuration.

        KITE_API const ProjectCookProfileConfig* FindCookProfile(std::string_view name) const;
        ProjectRenderSettings RenderSettings{};
        bool HasAuthoredRenderSettings = false;
        ProjectPhysicsSettings PhysicsSettings{};
        bool HasAuthoredPhysicsSettings = false;
        std::array<std::string, NumPhysicsLayers> LayerNames = MakeDefaultLayerNames();
        std::array<u32, NumPhysicsLayers> LayerCollisionMatrix = MakeDefaultLayerCollisionMatrix();

        struct InputActionBindingData {
            u8 Device = 0; // 0 = Keyboard, 1 = MouseButton, 2 = MouseAxis
            int Code = 0;
        };
        struct InputActionData {
            std::string Name;
            std::vector<InputActionBindingData> Bindings;
        };
        struct InputAxisBindingData {
            u8 Device = 0;
            int PositiveCode = 0;
            int NegativeCode = 0;
            float ScaleX = 1.0f;
            float ScaleY = 0.0f;
            float Scale = 1.0f;
        };
        struct InputAxisData {
            std::string Name;
            float Deadzone = 0.01f;
            std::vector<InputAxisBindingData> Bindings;
        };
        std::vector<InputActionData> InputActions;
        std::vector<InputAxisData> InputAxes;
    };

    class Project {
    public:
        Project() = default;
        ~Project() = default;

        const ProjectConfig& GetConfig() const { return m_Config; }
        ProjectConfig& GetConfig() { return m_Config; }

        const std::filesystem::path& GetProjectDirectoryPath() const { return m_ProjectDirectory; }

        KITE_API static const std::filesystem::path& GetProjectDirectory();
        KITE_API static std::filesystem::path GetAssetDirectory();
        KITE_API static std::filesystem::path GetAssetFileSystemPath(const std::filesystem::path& path);
        KITE_API static std::filesystem::path GetConfigDirectory();
        KITE_API static std::filesystem::path GetScriptDirectory();
        KITE_API static std::filesystem::path GetPluginsDirectory();
        KITE_API static std::filesystem::path GetIntermediateDirectory();
        KITE_API static std::filesystem::path GetScriptIntermediateDirectory();
        KITE_API static std::filesystem::path GetSavedDirectory();

        KITE_API static std::shared_ptr<Project> GetActive();
        KITE_API static void SetActive(std::shared_ptr<Project> project);

        KITE_API static std::shared_ptr<Project> New(const std::filesystem::path& directory = {});
        KITE_API static std::shared_ptr<Project> CreateUntitled();
        KITE_API static std::shared_ptr<Project> Load(const std::filesystem::path& path);
        KITE_API static bool SaveActive(const std::filesystem::path& path);

    private:
        ProjectConfig m_Config;
        std::filesystem::path m_ProjectDirectory;

        static std::shared_ptr<Project> s_ActiveProject;

        friend class ProjectSerializer;
    };

}
