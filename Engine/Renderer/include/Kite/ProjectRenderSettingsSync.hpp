#pragma once
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace Kite::RenderSettingsSync {

    inline int ClampMSAA(int samples) {
        if (samples >= 8) return 8;
        if (samples >= 4) return 4;
        if (samples >= 2) return 2;
        return 1;
    }

    inline float ClampFinite(float v, float lo, float hi, float fallback) {
        if (!std::isfinite(v)) return fallback;
        return std::clamp(v, lo, hi);
    }

    template<typename TProjectRenderSettings>
    inline void ClampProjectRenderSettings(TProjectRenderSettings& cfg) {
        cfg.FogQuality = std::clamp(cfg.FogQuality, 0, 3);
        cfg.FogTemporalWeight = ClampFinite(cfg.FogTemporalWeight, 0.0f, 0.9f, 0.8f);
        cfg.FogOverride = std::clamp(cfg.FogOverride, -1, 1);
        cfg.DDGIOverride = std::clamp(cfg.DDGIOverride, -1, 1);

        cfg.ToneMappingMode = std::clamp(cfg.ToneMappingMode, 0, kMaxToneMappingMode);
        cfg.Exposure = ClampFinite(cfg.Exposure, 0.05f, 16.0f, 1.0f);
        cfg.Gamma = ClampFinite(cfg.Gamma, 1.0f, 4.0f, 2.2f);
        cfg.WhitePoint = ClampFinite(cfg.WhitePoint, 0.5f, 32.0f, 4.0f);
        cfg.ColorContrast = ClampFinite(cfg.ColorContrast, 0.25f, 2.5f, 1.0f);
        cfg.ColorSaturation = ClampFinite(cfg.ColorSaturation, 0.0f, 2.5f, 1.0f);
        cfg.VignetteIntensity = ClampFinite(cfg.VignetteIntensity, 0.0f, 1.0f, 0.0f);
        cfg.WhiteBalanceTemperature = ClampFinite(cfg.WhiteBalanceTemperature, 2000.0f, 12000.0f, 6500.0f);
        cfg.WhiteBalanceTint = ClampFinite(cfg.WhiteBalanceTint, -1.0f, 1.0f, 0.0f);
        cfg.ColorLift = glm::vec3(
            ClampFinite(cfg.ColorLift.x, -0.5f, 0.5f, 0.0f),
            ClampFinite(cfg.ColorLift.y, -0.5f, 0.5f, 0.0f),
            ClampFinite(cfg.ColorLift.z, -0.5f, 0.5f, 0.0f));
        cfg.ColorGamma = glm::vec3(
            ClampFinite(cfg.ColorGamma.x, 0.2f, 3.0f, 1.0f),
            ClampFinite(cfg.ColorGamma.y, 0.2f, 3.0f, 1.0f),
            ClampFinite(cfg.ColorGamma.z, 0.2f, 3.0f, 1.0f));
        cfg.ColorGain = glm::vec3(
            ClampFinite(cfg.ColorGain.x, 0.0f, 4.0f, 1.0f),
            ClampFinite(cfg.ColorGain.y, 0.0f, 4.0f, 1.0f),
            ClampFinite(cfg.ColorGain.z, 0.0f, 4.0f, 1.0f));
        cfg.ColorLUTIntensity = ClampFinite(cfg.ColorLUTIntensity, 0.0f, 1.0f, 0.0f);
        cfg.CameraAperture = ClampFinite(cfg.CameraAperture, 0.7f, 64.0f, 4.0f);
        cfg.CameraShutterSpeed = ClampFinite(cfg.CameraShutterSpeed, 1.0f / 8000.0f, 30.0f, 1.0f / 125.0f);
        cfg.CameraISO = ClampFinite(cfg.CameraISO, 25.0f, 102400.0f, 100.0f);
        cfg.ExposureCompensationEV = ClampFinite(cfg.ExposureCompensationEV, -8.0f, 8.0f, 0.0f);
        cfg.AutoExposureMinEV100 = ClampFinite(cfg.AutoExposureMinEV100, -10.0f, 20.0f, -4.0f);
        cfg.AutoExposureMaxEV100 = ClampFinite(cfg.AutoExposureMaxEV100, cfg.AutoExposureMinEV100 + 0.5f, 24.0f, 16.0f);
        cfg.DOFFocusDistance = ClampFinite(cfg.DOFFocusDistance, 0.1f, 500.0f, 10.0f);
        cfg.DOFFocalLengthMm = ClampFinite(cfg.DOFFocalLengthMm, 12.0f, 300.0f, 50.0f);
        cfg.DOFAperture = ClampFinite(cfg.DOFAperture, 1.0f, 32.0f, 2.8f);
        cfg.DOFSensorHeightMm = ClampFinite(cfg.DOFSensorHeightMm, 4.0f, 70.0f, 24.0f);
        cfg.DOFMaxBlurRadiusPx = ClampFinite(cfg.DOFMaxBlurRadiusPx, 0.0f, 32.0f, 12.0f);
        cfg.DOFSampleCount = std::clamp(cfg.DOFSampleCount, 0, 48);
        cfg.MotionBlurIntensity = ClampFinite(cfg.MotionBlurIntensity, 0.0f, 2.0f, 0.5f);
        cfg.MotionBlurMaxVelocityPx = ClampFinite(cfg.MotionBlurMaxVelocityPx, 4.0f, 64.0f, 32.0f);
        cfg.MotionBlurSampleCount = std::clamp(cfg.MotionBlurSampleCount, 0, 24);
        cfg.AutoExposureMin = ClampFinite(cfg.AutoExposureMin, 0.001f, 16.0f, 0.1f);
        cfg.AutoExposureMax = std::clamp(
            std::isfinite(cfg.AutoExposureMax) ? cfg.AutoExposureMax : 10.0f,
            std::max(0.05f, cfg.AutoExposureMin + 0.01f),
            64.0f);
        cfg.AutoExposureSpeed = ClampFinite(cfg.AutoExposureSpeed, 0.05f, 32.0f, 3.0f);
        cfg.AutoExposureKeyValue = ClampFinite(cfg.AutoExposureKeyValue, 0.01f, 2.0f, 0.18f);
        cfg.MSAASamples = ClampMSAA(cfg.MSAASamples);

        cfg.PlanarReflectionResolutionScale = ClampFinite(
            cfg.PlanarReflectionResolutionScale,
            RHI::RHIViewTargets::MinPlanarResolutionScale,
            RHI::RHIViewTargets::MaxPlanarResolutionScale,
            0.5f);
        cfg.PlanarReflectionStrength = ClampFinite(cfg.PlanarReflectionStrength, 0.0f, 2.0f, 1.0f);
        cfg.PlanarReflectionMaxRoughness = ClampFinite(cfg.PlanarReflectionMaxRoughness, 0.02f, 1.0f, 0.45f);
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
        cfg.RenderScale = ClampFinite(cfg.RenderScale, RHI::RHIViewTargets::MinRenderScale, RHI::RHIViewTargets::MaxRenderScale, 1.0f);
        cfg.VSMFilterMode = std::clamp(cfg.VSMFilterMode, 0, 3);
        cfg.VSMDirectionalClipmapCount = std::clamp(cfg.VSMDirectionalClipmapCount, 1, 6);
        cfg.VSMPhysicalPoolBudgetMB = std::clamp(cfg.VSMPhysicalPoolBudgetMB, 16, 256);
        cfg.VSMLocalLightMaxResolution = std::clamp(cfg.VSMLocalLightMaxResolution, 512, static_cast<int>(kVSMLocalMaxVirtualDim));
        cfg.RTQualityPreset = std::clamp(cfg.RTQualityPreset, 0, 4);
        cfg.SSRBackend = std::clamp(cfg.SSRBackend, 0, 1);
        cfg.RTShadowSamplesPerPixel = std::clamp(cfg.RTShadowSamplesPerPixel, 1, 8);
        cfg.RayTracingMaxDistance = ClampFinite(cfg.RayTracingMaxDistance, 16.0f, 4000.0f, 250.0f);
        cfg.WaterQuality = std::clamp(cfg.WaterQuality, 0, 3);
        cfg.TerrainQuality = std::clamp(cfg.TerrainQuality, 0, 3);
        cfg.SpatialGridExtractionThreshold = std::max(0, cfg.SpatialGridExtractionThreshold);
        if (!std::isfinite(cfg.DefaultMinScreenSizePx) || cfg.DefaultMinScreenSizePx < 0.0f)
            cfg.DefaultMinScreenSizePx = 1.5f;
    }

    template<typename TProjectRenderSettings>
    inline void ApplyToSceneSettings(const TProjectRenderSettings& project,
                                     SceneRenderSettings& dst,
                                     const std::optional<bool>& fogOverride = std::nullopt,
                                     bool hasAuthoredFog = false,
                                     const std::optional<bool>& ddgiOverride = std::nullopt,
                                     bool hasAuthoredDDGI = false,
                                     const std::optional<bool>& skyboxOverride = std::nullopt) {
        TProjectRenderSettings clamped = project;
        ClampProjectRenderSettings(clamped);

        dst.EnableShadows = clamped.EnableShadows;
        dst.EnableSkybox = skyboxOverride.value_or(clamped.EnableSkybox);
        dst.EnableGTAO = clamped.EnableGTAO;
        dst.EnableContactShadows = clamped.EnableContactShadows;
        dst.EnableBloom = clamped.EnableBloom;
        dst.EnableSubsurfaceScattering = clamped.EnableSubsurfaceScattering;

        const std::optional<bool> projectFogOverride = (clamped.FogOverride >= 0)
            ? std::optional<bool>(clamped.FogOverride != 0)
            : std::nullopt;
        const std::optional<bool> effectiveFogOverride = fogOverride.has_value() ? fogOverride : projectFogOverride;
        dst.EnableVolumetricFog = effectiveFogOverride.value_or(clamped.EnableVolumetricFog && hasAuthoredFog);
        dst.FogQuality = static_cast<FroxelFogQuality>(clamped.FogQuality);
        dst.FogTemporalWeight = clamped.FogTemporalWeight;

        const std::optional<bool> projectDDGIOverride = (clamped.DDGIOverride >= 0)
            ? std::optional<bool>(clamped.DDGIOverride != 0)
            : std::nullopt;
        const std::optional<bool> effectiveDDGIOverride = ddgiOverride.has_value() ? ddgiOverride : projectDDGIOverride;
        dst.EnableDDGI = effectiveDDGIOverride.value_or(clamped.EnableDDGI && hasAuthoredDDGI);

        dst.EnableToneMapping = clamped.EnableToneMapping;
        dst.ToneMappingMode = clamped.ToneMappingMode;
        dst.Exposure = clamped.Exposure;
        dst.Gamma = clamped.Gamma;
        dst.WhitePoint = clamped.WhitePoint;
        dst.AgXPunchy = clamped.AgXPunchy;
        dst.UseExactSRGBOETF = clamped.UseExactSRGBOETF;
        dst.ColorContrast = clamped.ColorContrast;
        dst.ColorSaturation = clamped.ColorSaturation;
        dst.VignetteIntensity = clamped.VignetteIntensity;
        dst.WhiteBalanceTemperature = clamped.WhiteBalanceTemperature;
        dst.WhiteBalanceTint = clamped.WhiteBalanceTint;
        dst.ColorLift = clamped.ColorLift;
        dst.ColorGamma = clamped.ColorGamma;
        dst.ColorGain = clamped.ColorGain;
        dst.ColorLUTIntensity = clamped.ColorLUTIntensity;
        dst.ColorLUTPath = clamped.ColorLUTPath;
        dst.UsePhysicalCameraExposure = clamped.UsePhysicalCameraExposure;
        dst.CameraAperture = clamped.CameraAperture;
        dst.CameraShutterSpeed = clamped.CameraShutterSpeed;
        dst.CameraISO = clamped.CameraISO;
        dst.ExposureCompensationEV = clamped.ExposureCompensationEV;
        dst.AutoExposureMinEV100 = clamped.AutoExposureMinEV100;
        dst.AutoExposureMaxEV100 = clamped.AutoExposureMaxEV100;
        dst.EnableDepthOfField = clamped.EnableDepthOfField;
        dst.DOFFocusDistance = clamped.DOFFocusDistance;
        dst.DOFFocalLengthMm = clamped.DOFFocalLengthMm;
        dst.DOFAperture = clamped.DOFAperture;
        dst.DOFSensorHeightMm = clamped.DOFSensorHeightMm;
        dst.DOFMaxBlurRadiusPx = clamped.DOFMaxBlurRadiusPx;
        dst.DOFSampleCount = static_cast<uint32_t>(clamped.DOFSampleCount);
        dst.EnableMotionBlur = clamped.EnableMotionBlur;
        dst.MotionBlurIntensity = clamped.MotionBlurIntensity;
        dst.MotionBlurMaxVelocityPx = clamped.MotionBlurMaxVelocityPx;
        dst.MotionBlurSampleCount = static_cast<uint32_t>(clamped.MotionBlurSampleCount);
        dst.EnableAutoExposure = clamped.EnableAutoExposure;
        dst.AutoExposureMin = clamped.AutoExposureMin;
        dst.AutoExposureMax = clamped.AutoExposureMax;
        dst.AutoExposureSpeed = clamped.AutoExposureSpeed;
        dst.AutoExposureKeyValue = clamped.AutoExposureKeyValue;

        dst.EnableTAA = clamped.EnableTAA;
        dst.EnableFXAA = clamped.EnableFXAA;
        dst.MSAASamples = static_cast<uint8_t>(clamped.MSAASamples);

        dst.EnableSSR = clamped.EnableSSR;
        dst.EnablePlanarReflections = clamped.EnablePlanarReflections;
        dst.PlanarReflectionResolutionScale = clamped.PlanarReflectionResolutionScale;
        dst.PlanarReflectionStrength = clamped.PlanarReflectionStrength;
        dst.PlanarReflectionMaxRoughness = clamped.PlanarReflectionMaxRoughness;
        dst.ReflectionCaptureMaxProbesPerFrame = static_cast<uint32_t>(clamped.ReflectionCaptureMaxProbesPerFrame);
        dst.ReflectionCaptureMaxFacesPerFrame = static_cast<uint32_t>(clamped.ReflectionCaptureMaxFacesPerFrame);
        dst.ReflectionCaptureCacheBudgetBytes = clamped.ReflectionCaptureCacheBudgetBytes;
        dst.QualityPreset = static_cast<RenderQualityPreset>(clamped.QualityPreset);
        dst.GTAOSliceCount = static_cast<uint32_t>(clamped.GTAOSliceCount);
        dst.GTAOStepCount = static_cast<uint32_t>(clamped.GTAOStepCount);
        dst.ContactShadowSteps = static_cast<uint32_t>(clamped.ContactShadowSteps);
        dst.SSRMaxSteps = static_cast<uint32_t>(clamped.SSRMaxSteps);
        dst.RenderScale = clamped.RenderScale;
        dst.EnableSpatialGridExtraction = clamped.EnableSpatialGridExtraction;
        dst.SpatialGridExtractionThreshold = clamped.SpatialGridExtractionThreshold;
        dst.EnableSmallFeatureInstanceCull = clamped.EnableSmallFeatureInstanceCull;
        dst.DefaultMinScreenSizePx = clamped.DefaultMinScreenSizePx;
        dst.EnableVirtualShadowMaps = clamped.EnableVirtualShadowMaps;
        dst.VSMFilter = static_cast<VSMFilterMode>(clamped.VSMFilterMode);
        dst.VSMDirectionalClipmapCount = static_cast<uint32_t>(clamped.VSMDirectionalClipmapCount);
        dst.VSMPhysicalPoolBudgetMB = static_cast<uint32_t>(clamped.VSMPhysicalPoolBudgetMB);
        dst.VSMLocalLightMaxResolution = static_cast<uint32_t>(clamped.VSMLocalLightMaxResolution);
        dst.EnableClusteredLighting = clamped.EnableClusteredLighting;
        dst.EnableBindlessMaterials = clamped.EnableBindlessMaterials;
        dst.EnableDecals = clamped.EnableDecals;
        dst.EnableRayTracing = clamped.EnableRayTracing;
        dst.RTQualityPreset = static_cast<RayTracingQualityPreset>(clamped.RTQualityPreset);
        dst.EnableRTShadows = clamped.EnableRTShadows;
        dst.EnableRTReflections = clamped.EnableRTReflections;
        dst.SSRBackend = static_cast<SSRBackendMode>(clamped.SSRBackend);
        dst.RTShadowSamplesPerPixel = static_cast<uint32_t>(clamped.RTShadowSamplesPerPixel);
        dst.RayTracingMaxDistance = clamped.RayTracingMaxDistance;
        dst.EnableWater = clamped.EnableWater;
        dst.WaterQuality = static_cast<WaterQualityTier>(clamped.WaterQuality);
        dst.TerrainQuality = static_cast<TerrainQualityTier>(clamped.TerrainQuality);
    }

    template<typename TProjectRenderSettings>
    inline void SyncFromSceneSettings(const SceneRenderSettings& src,
                                      TProjectRenderSettings& dst,
                                      int fogOverride = -1,
                                      int ddgiOverride = -1) {
        dst.EnableShadows = src.EnableShadows;
        dst.EnableSkybox = src.EnableSkybox;
        dst.EnableGTAO = src.EnableGTAO;
        dst.EnableContactShadows = src.EnableContactShadows;
        dst.EnableBloom = src.EnableBloom;
        dst.EnableSubsurfaceScattering = src.EnableSubsurfaceScattering;
        dst.FogQuality = static_cast<int>(src.FogQuality);
        dst.FogTemporalWeight = src.FogTemporalWeight;
        dst.FogOverride = fogOverride;
        dst.DDGIOverride = ddgiOverride;

        dst.EnableToneMapping = src.EnableToneMapping;
        dst.ToneMappingMode = src.ToneMappingMode;
        dst.Exposure = src.Exposure;
        dst.Gamma = src.Gamma;
        dst.WhitePoint = src.WhitePoint;
        dst.AgXPunchy = src.AgXPunchy;
        dst.UseExactSRGBOETF = src.UseExactSRGBOETF;
        dst.ColorContrast = src.ColorContrast;
        dst.ColorSaturation = src.ColorSaturation;
        dst.VignetteIntensity = src.VignetteIntensity;
        dst.WhiteBalanceTemperature = src.WhiteBalanceTemperature;
        dst.WhiteBalanceTint = src.WhiteBalanceTint;
        dst.ColorLift = src.ColorLift;
        dst.ColorGamma = src.ColorGamma;
        dst.ColorGain = src.ColorGain;
        dst.ColorLUTIntensity = src.ColorLUTIntensity;
        dst.ColorLUTPath = src.ColorLUTPath;
        dst.UsePhysicalCameraExposure = src.UsePhysicalCameraExposure;
        dst.CameraAperture = src.CameraAperture;
        dst.CameraShutterSpeed = src.CameraShutterSpeed;
        dst.CameraISO = src.CameraISO;
        dst.ExposureCompensationEV = src.ExposureCompensationEV;
        dst.AutoExposureMinEV100 = src.AutoExposureMinEV100;
        dst.AutoExposureMaxEV100 = src.AutoExposureMaxEV100;
        dst.EnableDepthOfField = src.EnableDepthOfField;
        dst.DOFFocusDistance = src.DOFFocusDistance;
        dst.DOFFocalLengthMm = src.DOFFocalLengthMm;
        dst.DOFAperture = src.DOFAperture;
        dst.DOFSensorHeightMm = src.DOFSensorHeightMm;
        dst.DOFMaxBlurRadiusPx = src.DOFMaxBlurRadiusPx;
        dst.DOFSampleCount = static_cast<int>(src.DOFSampleCount);
        dst.EnableMotionBlur = src.EnableMotionBlur;
        dst.MotionBlurIntensity = src.MotionBlurIntensity;
        dst.MotionBlurMaxVelocityPx = src.MotionBlurMaxVelocityPx;
        dst.MotionBlurSampleCount = static_cast<int>(src.MotionBlurSampleCount);
        dst.EnableAutoExposure = src.EnableAutoExposure;
        dst.AutoExposureMin = src.AutoExposureMin;
        dst.AutoExposureMax = src.AutoExposureMax;
        dst.AutoExposureSpeed = src.AutoExposureSpeed;
        dst.AutoExposureKeyValue = src.AutoExposureKeyValue;
        dst.EnableFXAA = src.EnableFXAA;
        dst.EnableTAA = src.EnableTAA;
        dst.MSAASamples = static_cast<int>(src.MSAASamples);

        dst.EnableSSR = src.EnableSSR;
        dst.EnablePlanarReflections = src.EnablePlanarReflections;
        dst.PlanarReflectionResolutionScale = src.PlanarReflectionResolutionScale;
        dst.PlanarReflectionStrength = src.PlanarReflectionStrength;
        dst.PlanarReflectionMaxRoughness = src.PlanarReflectionMaxRoughness;
        dst.ReflectionCaptureMaxProbesPerFrame = static_cast<int>(src.ReflectionCaptureMaxProbesPerFrame);
        dst.ReflectionCaptureMaxFacesPerFrame = static_cast<int>(src.ReflectionCaptureMaxFacesPerFrame);
        dst.ReflectionCaptureCacheBudgetBytes = src.ReflectionCaptureCacheBudgetBytes;
        dst.QualityPreset = static_cast<int>(src.QualityPreset);
        dst.GTAOSliceCount = static_cast<int>(src.GTAOSliceCount);
        dst.GTAOStepCount = static_cast<int>(src.GTAOStepCount);
        dst.ContactShadowSteps = static_cast<int>(src.ContactShadowSteps);
        dst.SSRMaxSteps = static_cast<int>(src.SSRMaxSteps);
        dst.RenderScale = src.RenderScale;
        dst.EnableSpatialGridExtraction = src.EnableSpatialGridExtraction;
        dst.SpatialGridExtractionThreshold = src.SpatialGridExtractionThreshold;
        dst.EnableSmallFeatureInstanceCull = src.EnableSmallFeatureInstanceCull;
        dst.DefaultMinScreenSizePx = src.DefaultMinScreenSizePx;
        dst.EnableVirtualShadowMaps = src.EnableVirtualShadowMaps;
        dst.VSMFilterMode = static_cast<int>(src.VSMFilter);
        dst.VSMDirectionalClipmapCount = static_cast<int>(src.VSMDirectionalClipmapCount);
        dst.VSMPhysicalPoolBudgetMB = static_cast<int>(src.VSMPhysicalPoolBudgetMB);
        dst.VSMLocalLightMaxResolution = static_cast<int>(src.VSMLocalLightMaxResolution);
        dst.EnableClusteredLighting = src.EnableClusteredLighting;
        dst.EnableBindlessMaterials = src.EnableBindlessMaterials;
        dst.EnableDecals = src.EnableDecals;
        dst.EnableRayTracing = src.EnableRayTracing;
        dst.RTQualityPreset = static_cast<int>(src.RTQualityPreset);
        dst.EnableRTShadows = src.EnableRTShadows;
        dst.EnableRTReflections = src.EnableRTReflections;
        dst.SSRBackend = static_cast<int>(src.SSRBackend);
        dst.RTShadowSamplesPerPixel = static_cast<int>(src.RTShadowSamplesPerPixel);
        dst.RayTracingMaxDistance = src.RayTracingMaxDistance;
        dst.EnableWater = src.EnableWater;
        dst.WaterQuality = static_cast<int>(src.WaterQuality);
        dst.TerrainQuality = static_cast<int>(src.TerrainQuality);

        ClampProjectRenderSettings(dst);
    }

} // namespace Kite::RenderSettingsSync
