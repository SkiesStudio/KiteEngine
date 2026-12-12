#pragma once
#include <Kite/PhysicsDrawSettings.hpp>
#include <Kite/ViewportDebugDrawSettings.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <Kite/Types.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <string>

namespace Kite {
    enum class ToneMappingOperator : int {
        ACESFilmic   = 0,
        Reinhard     = 1,
        Uncharted2   = 2,
        LinearBypass = 3,
        AgX          = 4,
        ACES2        = 5
    };

    inline constexpr int kMaxToneMappingMode = 5;

    enum class FroxelFogQuality : uint8_t {
        Low    = 0,
        Medium = 1,
        High   = 2, // Documented 160x90x64 reference tier
        Ultra  = 3
    };

    enum class DDGIBackendMode : uint8_t {
        RasterCapture = 0,
        RTDDGI        = 1 // Deferred M16 Ray Tracing upgrade seam; falls back to RasterCapture
    };

    enum class SSRBackendMode : uint8_t {
        StochasticHiZ = 0,
        RTReflection  = 1 // Deferred M16 Ray Tracing upgrade seam; falls back to StochasticHiZ
    };

    enum class SkyAtmosphereQuality : uint8_t {
        Standard = 0, // 192x108 SkyView LUT
        Ultra    = 1  // 256x144 SkyView LUT + per-pixel Mie corona halo
    };

    enum class AtmoDebugViewMode : uint8_t {
        None                   = 0,
        TransmittanceLUT       = 1,
        SkyViewLUT             = 2,
        AerialPerspectiveSlice = 3,
        DynamicSkyIBL          = 4
    };
    inline constexpr uint32_t kAtmoDebugViewModeCount = 5u;

    inline const char* AtmoDebugViewModeName(AtmoDebugViewMode mode) {
        switch (mode) {
            case AtmoDebugViewMode::None:                   return "None";
            case AtmoDebugViewMode::TransmittanceLUT:       return "Transmittance LUT";
            case AtmoDebugViewMode::SkyViewLUT:             return "Sky-View LUT";
            case AtmoDebugViewMode::AerialPerspectiveSlice: return "Aerial Perspective Slice";
            case AtmoDebugViewMode::DynamicSkyIBL:          return "Dynamic Sky IBL";
            default:                                        return "None";
        }
    }

    enum class WaterQualityTier : uint8_t {
        Low    = 0,
        Medium = 1,
        High   = 2,
        Ultra  = 3
    };
    inline constexpr uint32_t kWaterQualityTierCount = 4u;

    inline const char* WaterQualityTierName(WaterQualityTier tier) {
        switch (tier) {
            case WaterQualityTier::Low:    return "Low";
            case WaterQualityTier::Medium: return "Medium";
            case WaterQualityTier::High:   return "High";
            case WaterQualityTier::Ultra:  return "Ultra";
            default:                       return "High";
        }
    }

    enum class WaterDebugViewMode : uint8_t {
        None            = 0,
        WaterDepth      = 1,
        FlowVelocity    = 2,
        WakeGrid        = 3,
        WaterReflection = 4,
        WaveNormals     = 5,
        UnderwaterMask  = 6
    };
    inline constexpr uint32_t kWaterDebugViewModeCount = 7u;

    inline const char* WaterDebugViewModeName(WaterDebugViewMode mode) {
        switch (mode) {
            case WaterDebugViewMode::None:            return "None";
            case WaterDebugViewMode::WaterDepth:      return "Water Depth";
            case WaterDebugViewMode::FlowVelocity:    return "Flow Velocity";
            case WaterDebugViewMode::WakeGrid:        return "Wake Grid";
            case WaterDebugViewMode::WaterReflection: return "Water Reflection";
            case WaterDebugViewMode::WaveNormals:     return "Wave Normals";
            case WaterDebugViewMode::UnderwaterMask:  return "Underwater Mask";
            default:                                  return "None";
        }
    }

    enum class TerrainQualityTier : uint8_t {
        Low    = 0,
        Medium = 1,
        High   = 2,
        Ultra  = 3
    };
    inline constexpr uint32_t kTerrainQualityTierCount = 4u;

    inline const char* TerrainQualityTierName(TerrainQualityTier tier) {
        switch (tier) {
            case TerrainQualityTier::Low:    return "Low";
            case TerrainQualityTier::Medium: return "Medium";
            case TerrainQualityTier::High:   return "High";
            case TerrainQualityTier::Ultra:  return "Ultra";
            default:                         return "High";
        }
    }

    enum class TerrainDebugViewMode : uint8_t {
        None                    = 0,
        HeightmapAtlas          = 1,
        ClipmapLOD              = 2,
        DeformDelta             = 3,
        MudScorchMask           = 4,
        StagingRingUtilization  = 5
    };
    inline constexpr uint32_t kTerrainDebugViewModeCount = 6u;

    inline const char* TerrainDebugViewModeName(TerrainDebugViewMode mode) {
        switch (mode) {
            case TerrainDebugViewMode::None:                   return "None";
            case TerrainDebugViewMode::HeightmapAtlas:         return "Heightmap Atlas";
            case TerrainDebugViewMode::ClipmapLOD:             return "Clipmap LOD";
            case TerrainDebugViewMode::DeformDelta:            return "Deform Delta";
            case TerrainDebugViewMode::MudScorchMask:          return "Mud & Scorch Mask";
            case TerrainDebugViewMode::StagingRingUtilization: return "Staging Ring Utilization";
            default:                                           return "None";
        }
    }

    enum class RayTracingQualityPreset : uint8_t {
        Off    = 0,
        Medium = 1,
        High   = 2,
        Ultra  = 3,
        Custom = 4
    };
    inline constexpr uint32_t kRayTracingQualityPresetCount = 5u;

    inline const char* RayTracingQualityPresetName(RayTracingQualityPreset preset) {
        switch (preset) {
            case RayTracingQualityPreset::Off:    return "Off";
            case RayTracingQualityPreset::Medium: return "Medium";
            case RayTracingQualityPreset::High:   return "High";
            case RayTracingQualityPreset::Ultra:  return "Ultra";
            case RayTracingQualityPreset::Custom: return "Custom";
            default:                              return "Off";
        }
    }

    enum class RTDebugViewMode : uint8_t {
        None        = 0,
        ASBounds    = 1,
        RayHitDist  = 2,
        ShadowMask  = 3,
        Reflections = 4,
        DDGI        = 5
    };
    inline constexpr uint32_t kRTDebugViewModeCount = 6u;

    inline const char* RTDebugViewModeName(RTDebugViewMode mode) {
        switch (mode) {
            case RTDebugViewMode::None:        return "None";
            case RTDebugViewMode::ASBounds:    return "AS Bounds & Triangles";
            case RTDebugViewMode::RayHitDist:  return "Ray Hit Distance";
            case RTDebugViewMode::ShadowMask:  return "RT Shadow Mask";
            case RTDebugViewMode::Reflections: return "RT Reflections";
            case RTDebugViewMode::DDGI:        return "RT-DDGI Irradiance";
            default:                           return "None";
        }
    }

    enum class RenderQualityPreset : uint8_t {
        Low    = 0,
        Medium = 1,
        High   = 2,
        Ultra  = 3,
        Custom = 4
    };

    enum class GeometryVisibilityMode : uint8_t {
        Auto                 = 0,
        CPUForward           = 1,
        GPUIndirectLOD       = 2,
        VisibilityIndexed    = 3,
        VisibilityMeshShader = 4
    };

    enum class NaniteVisualizeMode : uint8_t {
        None                  = 0,
        Triangles             = 1,
        Clusters              = 2,
        DAGLevels             = 3,
        HWRasterVsSWRaster    = 4,
        OverdrawHeatmap       = 5,
        PageStreaming         = 6,
        VirtualShadowPages    = 7,
        VirtualShadowCacheHit = 8,
        SkeletalNaniteClusters = 9,
        TessellationPatches   = 10,
        VirtualSplatPages     = 11,
        StreamingResidency    = 12
    };

    inline constexpr uint32_t kNaniteVisualizeModeCount = 13u;

    inline const char* NaniteVisualizeModeName(NaniteVisualizeMode mode) {
        switch (mode) {
            case NaniteVisualizeMode::None:                   return "None";
            case NaniteVisualizeMode::Triangles:              return "Triangles";
            case NaniteVisualizeMode::Clusters:               return "Clusters";
            case NaniteVisualizeMode::DAGLevels:              return "DAG Levels";
            case NaniteVisualizeMode::HWRasterVsSWRaster:     return "HW vs SW Raster";
            case NaniteVisualizeMode::OverdrawHeatmap:        return "Overdraw Heatmap";
            case NaniteVisualizeMode::PageStreaming:          return "Page Streaming";
            case NaniteVisualizeMode::VirtualShadowPages:     return "VSM Pages";
            case NaniteVisualizeMode::VirtualShadowCacheHit:  return "VSM Cache Hit";
            case NaniteVisualizeMode::SkeletalNaniteClusters: return "Skeletal Nanite Clusters";
            case NaniteVisualizeMode::TessellationPatches:    return "Tessellation Patches";
            case NaniteVisualizeMode::VirtualSplatPages:      return "Virtual Splat Pages";
            case NaniteVisualizeMode::StreamingResidency:     return "Streaming Residency";
            default:                                          return "None";
        }
    }

    struct SceneRenderSettings {
        bool EnableShadows = true;
        uint32_t LocalShadowResolution = 512; // One tile; bounded 4x4 atlas.
        uint8_t MaxShadowedSpotLights = 4, MaxShadowedPointLights = 2;
        float LocalShadowDistance = 60.f;
        uint8_t ShadowCascadeCount = 4; // Modern RHI: 3 or 4 cascades.
        bool EnableSkybox = true;
        bool EnableStudioLightLobes = false; // Compatibility option; previews author explicit studio lights.
        bool EnableParticles = true;
        bool EnableToneMapping = true;
        bool EnableFXAA = false;
        bool EnableGTAO = true;
        bool EnableContactShadows = true;
        bool EnableSSR = true;
        bool EnablePlanarReflections = true;
        bool EnableVolumetricFog = true;
        bool EnableDDGI = false;
        uint32_t DDGIMaxCascades = 3u;
        uint32_t DDGIMaxProbesPerFrame = 32u;
        bool EnableBloom = true;
        bool EnableAutoExposure = true;
        bool EnableTAA = true;
        bool EnableSubsurfaceScattering = true;
        uint8_t MSAASamples = 1; // 1 (disabled), 2, 4, 8
        bool Wireframe = false;
        bool ShowPhysicsDebug = false;
        PhysicsDrawSettings PhysicsDrawSettings;
        ViewportDebugDrawSettings DebugDraw;
        float PhysicsDepthBias = 0.0001f;
        float PhysicsAlphaMultiplier = 1.0f;
        float Exposure = 1.0f;
        int ToneMappingMode = 0; // 0: ACES Filmic, 1: Reinhard, 2: Uncharted 2, 3: Linear Bypass, 4: AgX, 5: ACES 2.0
        float Gamma = 2.2f;
        float WhitePoint = 4.0f; // Configurable white point for Extended Reinhard & Uncharted 2
        // M37 Wave 3 (C37-10): Cinema Color Pipeline & Physical Camera EV100 Exposure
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
        // M37 Wave 3 (C37-11): Bokeh Depth of Field & Per-Object Motion Blur
        bool EnableDepthOfField = false;
        float DOFFocusDistance = 10.0f;        // meters [0.1..500.0]
        float DOFFocalLengthMm = 50.0f;        // mm [12..300]
        float DOFAperture = 2.8f;              // f-stop [1.0..32.0]
        float DOFSensorHeightMm = 24.0f;       // 35mm full-frame sensor height
        float DOFMaxBlurRadiusPx = 12.0f;      // max CoC scatter radius in pixels [2..32]
        uint32_t DOFSampleCount = 24u;         // High tier default (Medium=16, High=24, Ultra=40)
        bool EnableMotionBlur = false;
        float MotionBlurIntensity = 0.5f;      // shutter fraction [0..2.0]
        float MotionBlurMaxVelocityPx = 32.0f; // max directional blur radius in pixels [4..64]
        uint32_t MotionBlurSampleCount = 12u;  // High tier default (Medium=8, High=12, Ultra=16)
        float FXAASubpixQuality = 0.75f;
        float FXAAEdgeThreshold = 0.166f;
        float FXAAEdgeThresholdMin = 0.0833f;
        float GTAORadiusPixels = 8.0f;
        float GTAOStrength = 1.0f;
        float GTAOWorldRadius = 1.6f;
        float GTAOFalloffStart = 0.2f;
        float GTAOPower = 1.0f;
        float GTAOMultiBounce = 1.0f;
        float ContactShadowLengthPixels = 32.0f;
        float ContactShadowStrength = 1.0f;
        float SSRLengthPixels = 64.0f;
        float SSRStrength = 0.5f;
        float SSRMaxRoughness = 0.45f;
        float SSRTemporalWeight = 0.88f;
        int HiZVisualizationLevel = -1; // -1: disabled; >= 0 displays Hi-Z pyramid level
        float FogDensity = 0.02f;
        float FogHeightFalloff = 0.1f;
        float FogScattering = 0.7f;
        glm::vec3 FogColor{ 0.8f, 0.85f, 0.9f };
        float FogNearDistance = 0.25f;
        float FogMaxDistance = 100.0f;
        FroxelFogQuality FogQuality = FroxelFogQuality::High;
        float FogTemporalWeight = 0.8f; // Zero bypasses temporal filtering; maximum effective weight is 0.9.
        float DDGIMultiplier = 1.0f;
        float BloomThreshold = 1.0f;
        float BloomIntensity = 0.8f;
        float BloomKnee = 0.5f;
        float BloomRadius = 1.5f;
        glm::vec3 BloomTint{ 1.0f, 1.0f, 1.0f };
        float AutoExposureMin = 0.1f;
        float AutoExposureMax = 10.0f;
        float AutoExposureSpeed = 3.0f;
        float AutoExposureKeyValue = 0.18f;
        float TAAJitterSpread = 1.0f;
        float TAAFeedbackMin = 0.88f;
        float TAAFeedbackMax = 0.96f;
        glm::vec4 ClearColor{ 0.0f, 0.0f, 0.0f, 1.0f }; // Configurable background clear color (Supports transparent clear for editor viewports)

        // Dynamic reflection probe scheduler and cache budget (M15-U5-D)
        uint32_t ReflectionCaptureMaxFacesPerFrame = 12u;
        uint32_t ReflectionCaptureMaxProbesPerFrame = 2u;
        uint64_t ReflectionCaptureCacheBudgetBytes = 64ull * 1024ull * 1024ull;

        // Planar reflection policy controls (M15-U5-46)
        float PlanarReflectionResolutionScale = 0.5f;
        float PlanarReflectionStrength = 1.0f;
        float PlanarReflectionMaxRoughness = 0.45f;

        // Quality preset & per-tier sample budgets (M30 calibrated High default)
        RenderQualityPreset QualityPreset = RenderQualityPreset::High;
        uint32_t GTAOSliceCount = 8u;
        uint32_t GTAOStepCount = 7u;
        uint32_t ContactShadowSteps = 16u;
        uint32_t SSRMaxSteps = 64u;
        SSRBackendMode SSRBackend = SSRBackendMode::StochasticHiZ;

        // M23 Scalable Geometry, Clustered Lighting & Deferred RT Controls
        GeometryVisibilityMode GeometryRouteMode = GeometryVisibilityMode::Auto;
        bool EnableClusteredLighting = true;
        bool EnableBindlessMaterials = true;
        bool EnableRayTracing = false;
        bool ForceRayTracingRasterFallback = false;
        uint32_t RayTracingMaxInstances = 8192u;
        float RayTracingMaxDistance = 250.0f;
        float RayTracingFoliageCullDistance = 90.0f;
        bool RayTracingPreferProxy = true;
        RayTracingQualityPreset RTQualityPreset = RayTracingQualityPreset::Off;
        RTDebugViewMode RTDebugView = RTDebugViewMode::None;
        bool EnableRTShadows = true;
        bool EnableRTReflections = true;
        float RTShadowMaxLocalDistance = 60.0f;
        uint32_t RTShadowSamplesPerPixel = 1u;

        // M23-C1 / C2 / C2.2 Discrete LOD, Temporal Dither & Shadow LOD Controls
        bool EnableMeshLOD = true;
        bool EnableLODTemporalDither = true;
        float LODBias = 0.0f;
        float LODHysteresisFraction = 0.10f;
        float LODTransitionDuration = 0.15f;
        float LODMaxProjectedPixelError = 2.5f;
        bool EnableShadowLOD = true;
        float ShadowLODMaxTexelError = 1.5f;

        // M24 Scene Rendering: Projected Decals, Octahedral Probes & Unified Routes
        bool EnableDecals = true;
        uint32_t MaxDecalsPerView = 256u;
        ReflectionProbeStorageMode ProbeStorageMode = ReflectionProbeStorageMode::Cubemap;

        // M26 Nanite Virtual Geometry
        float NaniteSWThresholdPx = 4.0f;
        bool ForceNaniteSWBufferFallback = false;
        NaniteVisualizeMode NaniteVisualize = NaniteVisualizeMode::None;
        bool FreezeNaniteLODCut = false;
        bool EnableVirtualGeometryStreaming = true;
        uint32_t VirtualGeometryPoolBudgetMB = 256u;
        uint32_t VirtualGeometryMaxPageUploadsPerFrame = 16u;
        bool EnableNaniteTessellation = true;
        float NaniteTessellationTargetEdgePx = 2.0f;
        uint32_t NaniteTessellationMaxSubdiv = 4u;
        float NaniteTessellationFadeStart = 12.0f;
        float NaniteTessellationFadeEnd = 24.0f;

        // M29 Cluster-DAG Virtual Shadow Maps
        bool EnableVirtualShadowMaps = true;
        bool ForceM23Shadows = false;
        uint32_t VSMDirectionalClipmapCount = 4u;
        float VSMClipmap0WorldExtent = 16.0f;
        uint32_t VSMPhysicalPoolBudgetMB = 64u;
        VSMFilterMode VSMFilter = VSMFilterMode::SoftPCF;
        float VSMClipmapTransitionFraction = 0.10f;
        uint32_t VSMLocalLightMaxResolution = kVSMLocalMaxVirtualDim;
        bool VSMAllowM23ExhaustionFallback = true;
        uint32_t SkeletalDeformedArenaBudgetMB = 32u;

        // M29B Multi-Queue & Dynamic Resolution Scaling Controls
        bool EnableAsyncCompute = true;
        // Opt-in. Legacy projects keep the full scan and no inherited screen threshold.
        bool EnableSpatialGridExtraction = false;
        int SpatialGridExtractionThreshold = 4096;
        bool EnableSmallFeatureInstanceCull = false;
        float DefaultMinScreenSizePx = 1.5f;
        float RenderScale = 1.0f; // Dynamic internal render scale [0.50f, 1.00f] (OutputDisplayExtent stays native)

        // M37 Wave 0 / M46 Wave 2: Physical Atmosphere, Quality Tier, Dynamic Sky IBL & Volumetric Clouds
        bool EnablePhysicalAtmosphere = true;
        SkyAtmosphereQuality AtmosphereQuality = SkyAtmosphereQuality::Standard;
        AtmoDebugViewMode AtmoDebugView = AtmoDebugViewMode::None;
        bool EnableVolumetricClouds = true;
        bool EnableDynamicSkyIBL = true;
        uint32_t DynamicSkyIBLAmortizationFrames = 6u;

        // M37B Wave 0: VisDeferredLighting 8x8 Shading-Tile Binning
        bool EnableDeferredLightingTileBinning = true;
        uint32_t DeferredLightingTileCapacityOverride = 0u;

        // M48 Physical Water Quality Tiers & Debug Views
        bool EnableWater = true;
        WaterQualityTier WaterQuality = WaterQualityTier::High;
        WaterDebugViewMode WaterDebugView = WaterDebugViewMode::None;

        // M49 GPU Terrain Quality Tiers & Debug Views
        TerrainQualityTier TerrainQuality = TerrainQualityTier::High;
        TerrainDebugViewMode TerrainDebugView = TerrainDebugViewMode::None;
    };

}
