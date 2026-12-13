#pragma once
#include <Kite/Export.hpp>

#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <cstdint>
#include <string>

namespace Kite {

    struct RenderQualityTierBudget {
        RenderQualityPreset Preset = RenderQualityPreset::High;
        const char* Name = "High";
        bool HalfResAO = true;
        bool EnableShadows = true;
        bool EnableSkybox = true;
        bool EnableGTAO = true;
        uint32_t GTAOSliceCount = 8u;
        uint32_t GTAOStepCount = 7u;
        bool EnableContactShadows = true;
        uint32_t ContactShadowSteps = 16u;
        bool EnableSSR = true;
        uint32_t SSRMaxSteps = 64u;
        bool EnablePlanarReflections = true;
        float PlanarResolutionScale = 0.50f;
        bool EnableSubsurfaceScattering = true;
        bool EnableVolumetricFog = true;
        FroxelFogQuality FogQuality = FroxelFogQuality::High;
        float FogTemporalWeight = 0.80f;
        bool EnableBloom = true;
        uint32_t BloomLevels = 6u;
        bool EnableAutoExposure = true;
        bool EnableFXAA = false;
        bool EnableTAA = true;
        uint8_t MSAASamples = 1u;
        uint32_t ReflectionMaxProbesPerFrame = 2u;
        uint32_t ReflectionMaxFacesPerFrame = 12u;
        uint64_t ReflectionCacheBudgetBytes = 64ull * 1024ull * 1024ull;
        bool ExperimentalDDGIOptIn = false;
        bool SupportsOptionalDDGI = false;
        bool RayTracingEnabled = false;
        uint32_t VSMDirectionalClipmapCount = 4u;
        uint32_t VSMPhysicalPoolBudgetMB = 64u;
        VSMFilterMode VSMFilter = VSMFilterMode::SoftPCF;
        uint32_t VSMLocalLightMaxResolution = kVSMLocalMaxVirtualDim;
        GeometryVisibilityMode GeometryRouteMode = GeometryVisibilityMode::Auto;
        bool EnableClusteredLighting = true;
        bool EnableBindlessMaterials = true;
        bool EnableDecals = true;
        bool EnableToneMapping = true;
        int ToneMappingMode = 0; // 0 = ACES Filmic (AgX / ACES 2.0 reserved for M37)
        bool EnableVirtualShadowMaps = true;
        float RenderScale = 1.0f;
        uint32_t DDGIMaxCascades = 2u;
        uint32_t DDGIMaxProbesPerFrame = 12u;
        bool SupportsDOF = true;
        uint32_t DOFSampleCount = 24u;
        float DOFMaxBlurRadiusPx = 12.0f;
        bool SupportsMotionBlur = true;
        uint32_t MotionBlurSampleCount = 12u;
        WaterQualityTier WaterQuality = WaterQualityTier::High;
        TerrainQualityTier TerrainQuality = TerrainQualityTier::High;
        int SpatialGridExtractionThreshold = 4096;
        float DefaultMinScreenSizePx = 1.5f;
        bool EnableNaniteTessellation = true;
        float NaniteTessellationTargetEdgePx = 2.0f;
        uint32_t NaniteTessellationMaxSubdiv = 4u;
        float NaniteTessellationFadeStart = 12.0f;
        float NaniteTessellationFadeEnd = 24.0f;
    };

    struct RenderQualityBudgetReport {
        RenderQualityPreset ResolvedPreset = RenderQualityPreset::Custom;
        std::string PresetName = "Custom";
        uint32_t ViewWidth = 0u;
        uint32_t ViewHeight = 0u;
        uint32_t AOWidth = 0u;
        uint32_t AOHeight = 0u;
        uint32_t GTAOSliceCount = 0u;
        uint32_t GTAOStepCount = 0u;
        uint32_t ContactShadowSteps = 0u;
        uint32_t SSRMaxSteps = 0u;
        uint32_t PlanarWidth = 0u;
        uint32_t PlanarHeight = 0u;
        RHI::RHIFroxelGridExtent FroxelExtent{};
        uint32_t HiZMipLevels = 0u;
        uint32_t BloomLevels = 0u;
        uint8_t ActiveMSAASamples = 1u;
        uint32_t ReflectionMaxProbesPerFrame = 0u;
        uint32_t ReflectionMaxFacesPerFrame = 0u;
        uint64_t ReflectionCacheBudgetBytes = 0ull;
        uint64_t FroxelMemoryBytes = 0ull;
        uint64_t DDGIMemoryBytes = 0ull;
        uint64_t ViewTargetEstimatedBytes = 0ull;
        uint64_t VSMPoolMemoryBytes = 0ull;
        uint64_t TotalEstimatedBudgetBytes = 0ull;
        std::string DDGIPolicy;
        std::string RayTracingPolicy;
        std::string Summary;
    };

    KITE_API const char* RenderQualityPresetName(RenderQualityPreset preset);
    KITE_API bool ParseRenderQualityPreset(const std::string& text, RenderQualityPreset& outPreset);
    KITE_API const RenderQualityTierBudget& GetRenderQualityTierBudget(RenderQualityPreset preset);
    KITE_API void ApplyRenderQualityPreset(SceneRenderSettings& settings,
                                  RenderQualityPreset preset,
                                  bool enableOptionalDDGI = false);
    KITE_API RenderQualityPreset DetectRenderQualityPreset(const SceneRenderSettings& settings);
    KITE_API RenderQualityBudgetReport ComputeRenderQualityBudgetReport(
        uint32_t viewWidth,
        uint32_t viewHeight,
        const SceneRenderSettings& authored,
        const RenderBackendPolicy* policy = nullptr,
        const RHI::RHIDDGIAtlasExtent* ddgiGrid = nullptr);

    KITE_API bool ParseRayTracingPreset(const std::string& text, RayTracingQualityPreset& outPreset);
    KITE_API void ApplyRayTracingPreset(SceneRenderSettings& settings, RayTracingQualityPreset preset);
    KITE_API RayTracingQualityPreset DetectRayTracingPreset(const SceneRenderSettings& settings);

} // namespace Kite
