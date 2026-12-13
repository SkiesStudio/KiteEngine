#include <Kite/RenderQualityPreset.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace Kite {
    namespace {
        constexpr std::array<RenderQualityTierBudget, 5> kQualityTierBudgets = {{
            // M30 Low: reduced AO/SSR/fog/post, M23 CSM/Local shadows, DRS 0.75, FXAA, no decals/DDGI/RT
            RenderQualityTierBudget{
                RenderQualityPreset::Low, "Low",
                true, true, true, true, 2u, 3u, false, 8u, false, 16u,
                false, 0.25f, false, true, FroxelFogQuality::Low, 0.0f,
                false, 0u, false, true, false, 1u,
                1u, 2u, 16ull * 1024ull * 1024ull,
                false, false, false,
                3u, 16u, VSMFilterMode::HardPCF, 1024u,
                GeometryVisibilityMode::Auto, true, true, false, true, 0, false, 0.75f,
                0u, 0u,
                false, 0u, 0.0f, false, 0u,
                WaterQualityTier::Low,
                TerrainQualityTier::Low,
                4096, 1.5f,
                false, 4.0f, 2u, 6.0f, 12.0f
            },
            // M30 Medium: half-res AO, SSR/decals, M23 CSM/Local shadows, DRS 0.85, FXAA, Bloom+AutoExposure
            RenderQualityTierBudget{
                RenderQualityPreset::Medium, "Medium",
                true, true, true, true, 4u, 4u, true, 8u, true, 32u,
                false, 0.35f, true, true, FroxelFogQuality::Medium, 0.50f,
                true, 6u, true, true, false, 1u,
                1u, 6u, 32ull * 1024ull * 1024ull,
                false, false, false,
                4u, 32u, VSMFilterMode::SoftPCF, 2048u,
                GeometryVisibilityMode::Auto, true, true, true, true, 0, false, 0.85f,
                1u, 4u,
                true, 16u, 8.0f, true, 8u,
                WaterQualityTier::Medium,
                TerrainQualityTier::Medium,
                4096, 1.5f,
                true, 4.0f, 3u, 8.0f, 16.0f
            },
            // M30 High (Production Default): VSM (64 MB), TAA, ACES Filmic, GTAO, Contact, SSR, Planar, Fog, Bloom, AE, Clustered/Bindless, Decals
            RenderQualityTierBudget{
                RenderQualityPreset::High, "High",
                true, true, true, true, 8u, 7u, true, 16u, true, 64u,
                true, 0.50f, true, true, FroxelFogQuality::High, 0.80f,
                true, 6u, true, false, true, 1u,
                2u, 12u, 64ull * 1024ull * 1024ull,
                false, false, false,
                4u, 64u, VSMFilterMode::SoftPCF, 4096u,
                GeometryVisibilityMode::Auto, true, true, true, true, 0, true, 1.00f,
                2u, 12u,
                true, 24u, 12.0f, true, 12u,
                WaterQualityTier::High,
                TerrainQualityTier::High,
                4096, 1.5f,
                true, 2.0f, 4u, 12.0f, 24.0f
            },
            // M30 Ultra: maximum raster budgets, VSM 6 clipmaps (96 MB, PCSS), optional experimental DDGI opt-in; RT deferred under M16
            RenderQualityTierBudget{
                RenderQualityPreset::Ultra, "Ultra",
                true, true, true, true, 8u, 8u, true, 24u, true, 96u,
                true, 0.75f, true, true, FroxelFogQuality::Ultra, 0.85f,
                true, 6u, true, false, true, 1u,
                4u, 24u, 128ull * 1024ull * 1024ull,
                false, true, false,
                6u, 96u, VSMFilterMode::PCSS, 4096u,
                GeometryVisibilityMode::Auto, true, true, true, true, 0, true, 1.00f,
                3u, 24u,
                true, 40u, 20.0f, true, 16u,
                WaterQualityTier::Ultra,
                TerrainQualityTier::Ultra,
                4096, 1.5f,
                true, 1.5f, 5u, 18.0f, 36.0f
            },
            // Custom fallback descriptor (reports declared default Tier-A raster envelopes)
            RenderQualityTierBudget{
                RenderQualityPreset::Custom, "Custom",
                true, true, true, true, 8u, 7u, true, 16u, true, 64u,
                true, 0.50f, true, true, FroxelFogQuality::High, 0.80f,
                true, 6u, true, false, true, 1u,
                2u, 12u, 64ull * 1024ull * 1024ull,
                false, true, false,
                4u, 64u, VSMFilterMode::SoftPCF, 4096u,
                GeometryVisibilityMode::Auto, true, true, true, true, 0, true, 1.00f,
                3u, 32u,
                true, 24u, 12.0f, true, 12u,
                WaterQualityTier::High,
                TerrainQualityTier::High,
                4096, 1.5f,
                true, 2.0f, 4u, 12.0f, 24.0f
            }
        }};

        uint64_t FormatBytesPerPixel(RHI::RHITextureFormat fmt) {
            switch (fmt) {
                case RHI::RHITextureFormat::R8_UNORM:     return 1ull;
                case RHI::RHITextureFormat::RG16_FLOAT:   return 4ull;
                case RHI::RHITextureFormat::R32_FLOAT:    return 4ull;
                case RHI::RHITextureFormat::D32_FLOAT:    return 4ull;
                case RHI::RHITextureFormat::RGBA8_UNORM:
                case RHI::RHITextureFormat::RGBA8_SRGB:
                case RHI::RHITextureFormat::BGRA8_UNORM:  return 4ull;
                case RHI::RHITextureFormat::RGBA16_FLOAT: return 8ull;
                case RHI::RHITextureFormat::RGBA32_FLOAT: return 16ull;
                default:                                  return 4ull;
            }
        }

        uint64_t Bytes2D(uint32_t w, uint32_t h, RHI::RHITextureFormat fmt, uint32_t samples = 1u) {
            return RHI::ComputeTextureSliceSizeBytes(fmt, w, h) * static_cast<uint64_t>(std::max(1u, samples));
        }

        bool MatchesBudget(const SceneRenderSettings& s, const RenderQualityTierBudget& b) {
            if (s.EnableShadows != b.EnableShadows ||
                s.EnableSkybox != b.EnableSkybox ||
                s.EnableGTAO != b.EnableGTAO ||
                s.GTAOSliceCount != b.GTAOSliceCount ||
                s.GTAOStepCount != b.GTAOStepCount ||
                s.EnableContactShadows != b.EnableContactShadows ||
                (b.EnableContactShadows && s.ContactShadowSteps != b.ContactShadowSteps) ||
                s.EnableSSR != b.EnableSSR ||
                (b.EnableSSR && s.SSRMaxSteps != b.SSRMaxSteps) ||
                s.EnablePlanarReflections != b.EnablePlanarReflections ||
                (b.EnablePlanarReflections && std::abs(s.PlanarReflectionResolutionScale - b.PlanarResolutionScale) > 1e-3f) ||
                s.EnableSubsurfaceScattering != b.EnableSubsurfaceScattering ||
                s.EnableVolumetricFog != b.EnableVolumetricFog ||
                s.FogQuality != b.FogQuality ||
                std::abs(s.FogTemporalWeight - b.FogTemporalWeight) > 1e-3f ||
                s.EnableBloom != b.EnableBloom ||
                s.EnableAutoExposure != b.EnableAutoExposure ||
                s.EnableTAA != b.EnableTAA ||
                s.EnableFXAA != b.EnableFXAA ||
                s.MSAASamples != b.MSAASamples ||
                s.ReflectionCaptureMaxProbesPerFrame != b.ReflectionMaxProbesPerFrame ||
                s.ReflectionCaptureMaxFacesPerFrame != b.ReflectionMaxFacesPerFrame ||
                s.ReflectionCaptureCacheBudgetBytes != b.ReflectionCacheBudgetBytes ||
                s.GeometryRouteMode != b.GeometryRouteMode ||
                s.SpatialGridExtractionThreshold != b.SpatialGridExtractionThreshold ||
                std::abs(s.DefaultMinScreenSizePx - b.DefaultMinScreenSizePx) > 1e-3f ||
                s.EnableClusteredLighting != b.EnableClusteredLighting ||
                s.EnableBindlessMaterials != b.EnableBindlessMaterials ||
                s.EnableDecals != b.EnableDecals ||
                s.EnableToneMapping != b.EnableToneMapping ||
                s.ToneMappingMode != b.ToneMappingMode ||
                s.EnableVirtualShadowMaps != b.EnableVirtualShadowMaps ||
                std::abs(s.RenderScale - b.RenderScale) > 1e-3f) {
                return false;
            }
            if (!b.SupportsOptionalDDGI && s.EnableDDGI) return false;
            if (s.EnableDDGI &&
                (s.DDGIMaxCascades != b.DDGIMaxCascades ||
                 s.DDGIMaxProbesPerFrame != b.DDGIMaxProbesPerFrame)) {
                return false;
            }
            if (b.EnableVirtualShadowMaps && s.EnableVirtualShadowMaps &&
                (s.VSMDirectionalClipmapCount != b.VSMDirectionalClipmapCount ||
                 s.VSMPhysicalPoolBudgetMB != b.VSMPhysicalPoolBudgetMB ||
                 s.VSMFilter != b.VSMFilter ||
                 s.VSMLocalLightMaxResolution != b.VSMLocalLightMaxResolution)) {
                return false;
            }
            if (!b.SupportsDOF && s.EnableDepthOfField) return false;
            if (s.EnableDepthOfField &&
                (s.DOFSampleCount != b.DOFSampleCount ||
                 std::abs(s.DOFMaxBlurRadiusPx - b.DOFMaxBlurRadiusPx) > 1e-3f)) {
                return false;
            }
            if (!b.SupportsMotionBlur && s.EnableMotionBlur) return false;
            if (s.EnableMotionBlur && s.MotionBlurSampleCount != b.MotionBlurSampleCount) {
                return false;
            }
            const SkyAtmosphereQuality expectedAtmo = (b.Preset == RenderQualityPreset::Ultra)
                ? SkyAtmosphereQuality::Ultra
                : SkyAtmosphereQuality::Standard;
            if (s.AtmosphereQuality != expectedAtmo) {
                return false;
            }
            return true;
        }
    } // namespace

    const char* RenderQualityPresetName(RenderQualityPreset preset) {
        const auto index = static_cast<size_t>(preset);
        return index < kQualityTierBudgets.size() ? kQualityTierBudgets[index].Name : "Custom";
    }

    bool ParseRenderQualityPreset(const std::string& text, RenderQualityPreset& outPreset) {
        std::string lower;
        lower.reserve(text.size());
        for (unsigned char c : text) lower.push_back(static_cast<char>(std::tolower(c)));
        if (lower == "low" || lower == "0") { outPreset = RenderQualityPreset::Low; return true; }
        if (lower == "medium" || lower == "med" || lower == "1") { outPreset = RenderQualityPreset::Medium; return true; }
        if (lower == "high" || lower == "2") { outPreset = RenderQualityPreset::High; return true; }
        if (lower == "ultra" || lower == "3") { outPreset = RenderQualityPreset::Ultra; return true; }
        if (lower == "custom" || lower == "4") { outPreset = RenderQualityPreset::Custom; return true; }
        return false;
    }

    const RenderQualityTierBudget& GetRenderQualityTierBudget(RenderQualityPreset preset) {
        const auto index = static_cast<size_t>(preset);
        return index < kQualityTierBudgets.size() ? kQualityTierBudgets[index] : kQualityTierBudgets.back();
    }

    void ApplyRenderQualityPreset(SceneRenderSettings& settings,
                                  RenderQualityPreset preset,
                                  bool enableOptionalDDGI) {
        if (preset == RenderQualityPreset::Custom) {
            settings.QualityPreset = RenderQualityPreset::Custom;
            return;
        }
        const auto& b = GetRenderQualityTierBudget(preset);
        settings.QualityPreset = b.Preset;
        settings.EnableShadows = b.EnableShadows;
        settings.EnableSkybox = b.EnableSkybox;
        settings.EnableGTAO = b.EnableGTAO;
        settings.GTAOSliceCount = b.GTAOSliceCount;
        settings.GTAOStepCount = b.GTAOStepCount;
        settings.EnableContactShadows = b.EnableContactShadows;
        settings.ContactShadowSteps = b.ContactShadowSteps;
        settings.EnableSSR = b.EnableSSR;
        settings.SSRMaxSteps = b.SSRMaxSteps;
        settings.EnablePlanarReflections = b.EnablePlanarReflections;
        settings.PlanarReflectionResolutionScale = b.PlanarResolutionScale;
        settings.EnableSubsurfaceScattering = b.EnableSubsurfaceScattering;
        settings.EnableVolumetricFog = b.EnableVolumetricFog;
        settings.FogQuality = b.FogQuality;
        settings.FogTemporalWeight = b.FogTemporalWeight;
        settings.EnableBloom = b.EnableBloom;
        settings.EnableAutoExposure = b.EnableAutoExposure;
        settings.EnableTAA = b.EnableTAA;
        settings.EnableFXAA = b.EnableFXAA;
        settings.MSAASamples = b.MSAASamples;
        settings.ReflectionCaptureMaxProbesPerFrame = b.ReflectionMaxProbesPerFrame;
        settings.ReflectionCaptureMaxFacesPerFrame = b.ReflectionMaxFacesPerFrame;
        settings.ReflectionCaptureCacheBudgetBytes = b.ReflectionCacheBudgetBytes;
        settings.EnableDDGI = b.SupportsOptionalDDGI ? enableOptionalDDGI : false;
        settings.DDGIMaxCascades = b.DDGIMaxCascades;
        settings.DDGIMaxProbesPerFrame = b.DDGIMaxProbesPerFrame;
        settings.GeometryRouteMode = b.GeometryRouteMode;
        settings.EnableClusteredLighting = b.EnableClusteredLighting;
        settings.EnableBindlessMaterials = b.EnableBindlessMaterials;
        settings.EnableDecals = b.EnableDecals;
        settings.EnableToneMapping = b.EnableToneMapping;
        settings.ToneMappingMode = b.ToneMappingMode;
        settings.EnableVirtualShadowMaps = b.EnableVirtualShadowMaps;
        settings.RenderScale = b.RenderScale;
        // Presets tune the thresholds without implicitly enabling either feature.
        settings.SpatialGridExtractionThreshold = b.SpatialGridExtractionThreshold;
        settings.DefaultMinScreenSizePx = b.DefaultMinScreenSizePx;
        settings.VSMDirectionalClipmapCount = b.VSMDirectionalClipmapCount;
        settings.VSMPhysicalPoolBudgetMB = b.VSMPhysicalPoolBudgetMB;
        settings.VSMFilter = b.VSMFilter;
        settings.VSMLocalLightMaxResolution = b.VSMLocalLightMaxResolution;
        if (!b.SupportsDOF) {
            settings.EnableDepthOfField = false;
            settings.DOFSampleCount = 0u;
            settings.DOFMaxBlurRadiusPx = 0.0f;
        } else {
            settings.DOFSampleCount = b.DOFSampleCount;
            settings.DOFMaxBlurRadiusPx = b.DOFMaxBlurRadiusPx;
        }
        if (!b.SupportsMotionBlur) {
            settings.EnableMotionBlur = false;
            settings.MotionBlurSampleCount = 0u;
        } else {
            settings.MotionBlurSampleCount = b.MotionBlurSampleCount;
        }
        settings.AtmosphereQuality = (b.Preset == RenderQualityPreset::Ultra)
            ? SkyAtmosphereQuality::Ultra
            : SkyAtmosphereQuality::Standard;
        settings.WaterQuality = b.WaterQuality;
        settings.TerrainQuality = b.TerrainQuality;
        settings.EnableNaniteTessellation = b.EnableNaniteTessellation;
        settings.NaniteTessellationTargetEdgePx = b.NaniteTessellationTargetEdgePx;
        settings.NaniteTessellationMaxSubdiv = b.NaniteTessellationMaxSubdiv;
        settings.NaniteTessellationFadeStart = b.NaniteTessellationFadeStart;
        settings.NaniteTessellationFadeEnd = b.NaniteTessellationFadeEnd;
    }

    RenderQualityPreset DetectRenderQualityPreset(const SceneRenderSettings& settings) {
        for (size_t i = 0; i < 4; ++i) {
            if (MatchesBudget(settings, kQualityTierBudgets[i])) {
                return kQualityTierBudgets[i].Preset;
            }
        }
        return RenderQualityPreset::Custom;
    }

    RenderQualityBudgetReport ComputeRenderQualityBudgetReport(
        uint32_t viewWidth,
        uint32_t viewHeight,
        const SceneRenderSettings& authored,
        const RenderBackendPolicy* policy,
        const RHI::RHIDDGIAtlasExtent* ddgiGrid) {
        RenderQualityBudgetReport report{};
        const RenderQualityPreset detected = DetectRenderQualityPreset(authored);
        report.ResolvedPreset = (detected != RenderQualityPreset::Custom) ? detected : authored.QualityPreset;
        report.PresetName = RenderQualityPresetName(report.ResolvedPreset);

        const uint32_t safeW = std::max(1u, viewWidth);
        const uint32_t safeH = std::max(1u, viewHeight);
        report.ViewWidth = safeW;
        report.ViewHeight = safeH;

        const SceneRenderSettings effective = policy ? policy->ResolveSettings(authored) : authored;
        const bool isCompat = policy && (policy->GetQualityTier() == BackendQualityTier::None);
        report.ActiveMSAASamples = std::max<uint8_t>(1u, effective.MSAASamples);

        const auto aoExtent = OcclusionContract::ComputeHalfResolution(safeW, safeH);
        if (effective.EnableGTAO) {
            report.AOWidth = aoExtent.Width;
            report.AOHeight = aoExtent.Height;
            report.GTAOSliceCount = std::clamp(effective.GTAOSliceCount, 2u, 8u);
            report.GTAOStepCount = std::clamp(effective.GTAOStepCount, 2u, 8u);
        }
        report.ContactShadowSteps = effective.EnableContactShadows ? std::clamp(effective.ContactShadowSteps, 8u, 32u) : 0u;
        report.SSRMaxSteps = effective.EnableSSR ? std::clamp(effective.SSRMaxSteps, 16u, 96u) : 0u;

        ViewTargetContract::ViewTargetPolicyInput targetInput{};
        targetInput.Width = safeW;
        targetInput.Height = safeH;
        targetInput.EnableDepth = true;
        targetInput.OwnPrimary = true;
        targetInput.IsSubCapture = false;
        targetInput.WantsSubsurface = effective.EnableSubsurfaceScattering && (report.ActiveMSAASamples == 1u) && !isCompat;
        RenderVolumetricFog syntheticFog{};
        syntheticFog.Enabled = true;
        if (effective.EnableVolumetricFog && !isCompat) {
            targetInput.VolumetricFog = &syntheticFog;
        }
        RenderDDGIProbeGrid syntheticDDGI{};
        syntheticDDGI.Enabled = true;
        if (effective.EnableDDGI && !isCompat) {
            targetInput.DDGIProbeGrid = &syntheticDDGI;
        }
        RHI::RHIViewTargetDesc desc = ViewTargetContract::BuildViewTargetDesc(effective, targetInput);
        if (isCompat) {
            desc.RenderAuxiliary = false;
            desc.HDR = false;
            desc.FXAA = false;
            desc.Samples = 1u;
            desc.EnableSubsurface = false;
            desc.EnableGTAO = false;
            desc.EnableBloom = false;
            desc.EnableAutoExposure = false;
            desc.EnableHiZ = false;
            desc.HistoryCount = 0u;
            desc.EnableVelocity = false;
            desc.EnableReactive = false;
            desc.EnablePlanarReflection = false;
            desc.EnableVolumetricFog = false;
            desc.EnableDDGI = false;
        }

        uint64_t viewBytes = 0ull;
        if (desc.OwnPrimary) viewBytes += Bytes2D(safeW, safeH, desc.ColorFormat);
        if (desc.OwnPrimary && desc.EnableDepth) viewBytes += Bytes2D(safeW, safeH, desc.DepthFormat);
        if (desc.RenderAuxiliary) {
            const auto sceneFmt = desc.HDR ? RHI::RHITextureFormat::RGBA16_FLOAT : desc.ColorFormat;
            const bool committedIntermediates = !(desc.UseTransientIntermediates && desc.Samples == 1u);
            if (committedIntermediates) viewBytes += Bytes2D(safeW, safeH, sceneFmt); // OpaqueColor
            if (desc.EnableDepth) {
                viewBytes += Bytes2D(safeW, safeH, desc.DepthFormat) * (committedIntermediates ? 2ull : 1ull); // OpaqueDepth + ParticleDepth
            }
            if (desc.Samples > 1u) {
                viewBytes += Bytes2D(safeW, safeH, sceneFmt, desc.Samples);
                if (desc.EnableDepth) viewBytes += Bytes2D(safeW, safeH, desc.DepthFormat, desc.Samples);
            }
            if (desc.HDR) viewBytes += Bytes2D(safeW, safeH, RHI::RHITextureFormat::RGBA16_FLOAT);
            if (committedIntermediates && desc.FXAA) viewBytes += Bytes2D(safeW, safeH, desc.ColorFormat);
            if (desc.EnableNormal) viewBytes += Bytes2D(safeW, safeH, desc.NormalFormat);
            if (committedIntermediates && desc.EnableScreenStorage) viewBytes += Bytes2D(safeW, safeH, sceneFmt);
            if (desc.EnableReflectionTerms) {
                viewBytes += Bytes2D(safeW, safeH, RHI::RHITextureFormat::RGBA16_FLOAT) * 2ull;
                for (uint32_t lvl = 0; committedIntermediates && lvl < 4u; ++lvl) {
                    viewBytes += Bytes2D(std::max(1u, safeW >> (lvl + 1u)),
                                         std::max(1u, safeH >> (lvl + 1u)),
                                         RHI::RHITextureFormat::RGBA16_FLOAT);
                }
            }
            if (desc.EnableHiZ) {
                report.HiZMipLevels = RHI::RHIViewTargets::ComputeAllocatedHiZLevelCount(safeW, safeH);
                for (uint32_t lvl = 0; lvl < report.HiZMipLevels; ++lvl) {
                    viewBytes += Bytes2D(std::max(1u, safeW >> lvl),
                                         std::max(1u, safeH >> lvl),
                                         RHI::RHITextureFormat::R32_FLOAT);
                }
            }
            if (desc.EnableGTAO) {
                viewBytes += Bytes2D(aoExtent.Width, aoExtent.Height, RHI::RHITextureFormat::RGBA16_FLOAT);
                viewBytes += Bytes2D(safeW, safeH, RHI::RHITextureFormat::RGBA16_FLOAT);
            }
            if (desc.EnableSubsurface) {
                viewBytes += Bytes2D(safeW, safeH, RHI::RHITextureFormat::RGBA16_FLOAT) * (committedIntermediates ? 4ull : 3ull);
            }
            if (committedIntermediates && desc.EnableBloom) {
                report.BloomLevels = 6u;
                for (uint32_t lvl = 0; lvl < 6u; ++lvl) {
                    uint32_t bw = 1u, bh = 1u;
                    RHI::RHIViewTargets::ComputeBloomExtent(safeW, safeH, lvl, bw, bh);
                    viewBytes += Bytes2D(bw, bh, RHI::RHITextureFormat::RGBA16_FLOAT);
                }
            }
            if (desc.EnableVelocity) {
                viewBytes += Bytes2D(safeW, safeH, RHI::RHITextureFormat::RG16_FLOAT);
                viewBytes += Bytes2D(safeW, safeH, RHI::RHITextureFormat::R32_FLOAT);
            }
            if (desc.EnableReactive) {
                viewBytes += Bytes2D(safeW, safeH, RHI::RHITextureFormat::R8_UNORM);
            }
            viewBytes += Bytes2D(safeW, safeH, sceneFmt) * static_cast<uint64_t>(desc.HistoryCount);
            if (desc.HistoryCount > 1u && desc.EnableDepth && desc.Samples == 1u) {
                viewBytes += Bytes2D(safeW, safeH, desc.DepthFormat);
            }
            if (desc.EnablePlanarReflection) {
                const auto pExt = PlanarReflectionContract::ComputeScaledTargetExtent(safeW, safeH, desc.PlanarResolutionScale);
                report.PlanarWidth = pExt.x;
                report.PlanarHeight = pExt.y;
                viewBytes += Bytes2D(pExt.x, pExt.y, RHI::RHITextureFormat::RGBA16_FLOAT);
                if (desc.EnableDepth) viewBytes += Bytes2D(pExt.x, pExt.y, desc.DepthFormat);
            }
        }
        report.ViewTargetEstimatedBytes = viewBytes;

        if (effective.EnableVolumetricFog && desc.EnableVolumetricFog && desc.FroxelQuality <= RHI::RHIViewTargets::MaxFroxelQualityTier) {
            const auto fq = static_cast<FroxelFogQuality>(desc.FroxelQuality);
            const auto fogBudget = FroxelFogContract::EstimateMemoryBudget(safeW, safeH, fq, false);
            report.FroxelExtent = fogBudget.Extent;
            report.FroxelMemoryBytes = fogBudget.TotalLogicalBytes;
        }

        if (isCompat) {
            report.ReflectionMaxProbesPerFrame = 0u;
            report.ReflectionMaxFacesPerFrame = 0u;
            report.ReflectionCacheBudgetBytes = 0ull;
        } else {
            report.ReflectionMaxProbesPerFrame = std::clamp(effective.ReflectionCaptureMaxProbesPerFrame, 1u, 8u);
            report.ReflectionMaxFacesPerFrame = std::clamp(effective.ReflectionCaptureMaxFacesPerFrame, 1u, 32u);
            report.ReflectionCacheBudgetBytes = effective.ReflectionCaptureCacheBudgetBytes;
        }

        if (isCompat) {
            report.DDGIPolicy = "Disabled (no active modern RHI backend)";
        } else if (effective.EnableDDGI) {
            const uint32_t tierCascades = std::clamp(effective.DDGIMaxCascades, 1u, 3u);
            const auto fallbackGrid = RHI::RHIViewTargets::ComputeDDGIAtlasExtent(4u, 2u, 4u, tierCascades);
            const auto& grid = (ddgiGrid && ddgiGrid->Valid) ? *ddgiGrid : fallbackGrid;
            report.DDGIMemoryBytes =
                Bytes2D(grid.IrradianceWidth, grid.IrradianceHeight, RHI::RHITextureFormat::RGBA16_FLOAT) +
                Bytes2D(grid.DistanceWidth, grid.DistanceHeight, RHI::RHITextureFormat::RGBA16_FLOAT);
            report.DDGIPolicy = (report.ResolvedPreset == RenderQualityPreset::Ultra)
                ? "Enabled (Ultra optional experimental DDGI)"
                : "Enabled (Experimental opt-in)";
        } else {
            report.DDGIPolicy = (report.ResolvedPreset == RenderQualityPreset::Ultra)
                ? "Opt-in available (experimental off by default)"
                : "Disabled (experimental opt-in only)";
        }

        report.RayTracingPolicy = effective.EnableRayTracing
            ? (std::string("Enabled (M47 ") + RayTracingQualityPresetName(DetectRayTracingPreset(effective)) + ")")
            : std::string("Deferred (M16 Ray Tracing fallback)");
        if (effective.EnableVirtualShadowMaps && !isCompat) {
            report.VSMPoolMemoryBytes = ComputeVSMPhysicalPoolConfig(effective.VSMPhysicalPoolBudgetMB).PoolBytes;
        }
        report.TotalEstimatedBudgetBytes =
            report.ViewTargetEstimatedBytes +
            report.FroxelMemoryBytes +
            report.DDGIMemoryBytes +
            report.ReflectionCacheBudgetBytes +
            report.VSMPoolMemoryBytes;

        char buf[512];
        const double totalMiB = static_cast<double>(report.TotalEstimatedBudgetBytes) / (1024.0 * 1024.0);
        const double targetsMiB = static_cast<double>(report.ViewTargetEstimatedBytes + report.FroxelMemoryBytes) / (1024.0 * 1024.0);
        const double probeMiB = static_cast<double>(report.ReflectionCacheBudgetBytes) / (1024.0 * 1024.0);
        std::snprintf(
            buf, sizeof(buf),
            "%s | %ux%u (DRS=%.2f) MSAA=%ux | VSM=%s | AO=%ux%u (%ux%u=%u taps) | Contact=%u | SSR=%u steps | Planar=%ux%u | Fog=%ux%ux%u (%.1f MiB targets) | Probes=%up/%uf (%.0f MiB) | Total=%.1f MiB | DDGI: %s | RT: Deferred (M16)",
            report.PresetName.c_str(),
            report.ViewWidth, report.ViewHeight, effective.RenderScale, static_cast<unsigned>(report.ActiveMSAASamples),
            effective.EnableVirtualShadowMaps ? "On" : "M23-CSM",
            report.AOWidth, report.AOHeight, report.GTAOSliceCount, report.GTAOStepCount,
            report.GTAOSliceCount * report.GTAOStepCount,
            report.ContactShadowSteps, report.SSRMaxSteps,
            report.PlanarWidth, report.PlanarHeight,
            report.FroxelExtent.Width, report.FroxelExtent.Height, report.FroxelExtent.Depth,
            targetsMiB,
            report.ReflectionMaxProbesPerFrame, report.ReflectionMaxFacesPerFrame, probeMiB,
            totalMiB,
            report.DDGIPolicy.c_str());
        report.Summary = buf;
        return report;
    }

    bool ParseRayTracingPreset(const std::string& text, RayTracingQualityPreset& outPreset) {
        std::string lower;
        lower.reserve(text.size());
        for (unsigned char c : text) lower.push_back(static_cast<char>(std::tolower(c)));
        if (lower == "off" || lower == "0" || lower == "false") { outPreset = RayTracingQualityPreset::Off; return true; }
        if (lower == "medium" || lower == "med" || lower == "1") { outPreset = RayTracingQualityPreset::Medium; return true; }
        if (lower == "high" || lower == "2") { outPreset = RayTracingQualityPreset::High; return true; }
        if (lower == "ultra" || lower == "3") { outPreset = RayTracingQualityPreset::Ultra; return true; }
        if (lower == "custom" || lower == "4") { outPreset = RayTracingQualityPreset::Custom; return true; }
        return false;
    }

    void ApplyRayTracingPreset(SceneRenderSettings& settings, RayTracingQualityPreset preset) {
        settings.RTQualityPreset = preset;
        switch (preset) {
            case RayTracingQualityPreset::Off:
                settings.EnableRayTracing = false;
                settings.ForceRayTracingRasterFallback = false;
                settings.EnableRTShadows = false;
                settings.EnableRTReflections = false;
                settings.SSRBackend = SSRBackendMode::StochasticHiZ;
                settings.RTShadowSamplesPerPixel = 1u;
                settings.RayTracingMaxInstances = 8192u;
                settings.RayTracingMaxDistance = 250.0f;
                break;
            case RayTracingQualityPreset::Medium:
                settings.EnableRayTracing = true;
                settings.ForceRayTracingRasterFallback = false;
                settings.EnableRTShadows = true;
                settings.EnableRTReflections = false;
                settings.SSRBackend = SSRBackendMode::StochasticHiZ;
                settings.RTShadowSamplesPerPixel = 1u;
                settings.RayTracingMaxInstances = 4096u;
                settings.RayTracingMaxDistance = 150.0f;
                break;
            case RayTracingQualityPreset::High:
                settings.EnableRayTracing = true;
                settings.ForceRayTracingRasterFallback = false;
                settings.EnableShadows = true;
                settings.EnableRTShadows = true;
                settings.EnableRTReflections = true;
                settings.EnableSSR = true;
                settings.SSRBackend = SSRBackendMode::RTReflection;
                settings.RTShadowSamplesPerPixel = 2u;
                settings.RayTracingMaxInstances = 8192u;
                settings.RayTracingMaxDistance = 250.0f;
                break;
            case RayTracingQualityPreset::Ultra:
                settings.EnableRayTracing = true;
                settings.ForceRayTracingRasterFallback = false;
                settings.EnableShadows = true;
                settings.EnableRTShadows = true;
                settings.EnableRTReflections = true;
                settings.EnableSSR = true;
                settings.SSRBackend = SSRBackendMode::RTReflection;
                settings.RTShadowSamplesPerPixel = 4u;
                settings.RayTracingMaxInstances = 16384u;
                settings.RayTracingMaxDistance = 400.0f;
                break;
            case RayTracingQualityPreset::Custom:
            default:
                break;
        }
    }

    RayTracingQualityPreset DetectRayTracingPreset(const SceneRenderSettings& settings) {
        if (!settings.EnableRayTracing || settings.ForceRayTracingRasterFallback) {
            return RayTracingQualityPreset::Off;
        }
        if (settings.EnableRTShadows && !settings.EnableRTReflections &&
            settings.SSRBackend == SSRBackendMode::StochasticHiZ &&
            settings.RTShadowSamplesPerPixel == 1u &&
            settings.RayTracingMaxInstances == 4096u &&
            std::abs(settings.RayTracingMaxDistance - 150.0f) < 1e-2f) {
            return RayTracingQualityPreset::Medium;
        }
        if (settings.EnableRTShadows && settings.EnableRTReflections &&
            settings.SSRBackend == SSRBackendMode::RTReflection &&
            settings.RTShadowSamplesPerPixel == 2u &&
            settings.RayTracingMaxInstances == 8192u &&
            std::abs(settings.RayTracingMaxDistance - 250.0f) < 1e-2f) {
            return RayTracingQualityPreset::High;
        }
        if (settings.EnableRTShadows && settings.EnableRTReflections &&
            settings.SSRBackend == SSRBackendMode::RTReflection &&
            settings.RTShadowSamplesPerPixel == 4u &&
            settings.RayTracingMaxInstances == 16384u &&
            std::abs(settings.RayTracingMaxDistance - 400.0f) < 1e-2f) {
            return RayTracingQualityPreset::Ultra;
        }
        return RayTracingQualityPreset::Custom;
    }

} // namespace Kite
