#include <Kite/GIService.hpp>
#include <Kite/RenderContracts.hpp>
#include <algorithm>
#include <cmath>

namespace Kite {
    GIFrame GIService::Prepare(const RenderWorld& world, const SceneRenderSettings& settings, bool computeSupported, uint64_t sceneRevision, bool rtRayQuerySupported) const {
        GIFrame frame;
        frame.SceneRevision = sceneRevision;
        if (!settings.EnableDDGI || !world.DDGIProbeGrid || !world.DDGIProbeGrid->Enabled) {
            frame.Diagnostic = "ddgi_disabled_or_no_grid: IBL diffuse fallback";
            return frame;
        }
        if (settings.DDGIMaxCascades == 0u) {
            frame.Status = GIFrameStatus::Fallback;
            frame.Diagnostic = "ddgi_disabled_by_quality_tier: IBL diffuse fallback";
            return frame;
        }
        const auto& grid = *world.DDGIProbeGrid;
        const float energy = grid.EnergyMultiplier * settings.DDGIMultiplier;
        std::string reason;
        const bool gridValid = DDGIContract::ValidateGrid(grid, &reason);
        if (gridValid && (!std::isfinite(energy) || energy < 0.0f))
            reason = "effective energy multiplier must be finite and non-negative";
        if (!reason.empty() || !computeSupported) {
            frame.Status = GIFrameStatus::Fallback;
            frame.Diagnostic = reason.empty() ? "ddgi_compute_unavailable: IBL diffuse fallback"
                                              : ("ddgi_invalid_grid: " + reason + "; IBL diffuse fallback");
            return frame;
        }
        std::string clampReason;
        const uint32_t budgetCascades = DDGIContract::ResolveEffectiveCascadeCount(grid, &clampReason);
        const uint32_t maxTierCascades = std::clamp(settings.DDGIMaxCascades, 1u, DDGIContract::MaxCascades);
        const uint32_t effectiveCascades = std::min(budgetCascades, maxTierCascades);
        if (effectiveCascades < budgetCascades) {
            if (!clampReason.empty()) clampReason += "; ";
            clampReason += "DDGI cascades capped from " + std::to_string(budgetCascades) +
                " to " + std::to_string(effectiveCascades) + " by quality tier";
        }
        const auto extent = DDGIContract::ComputeAtlasExtent(grid.GridDimensions, effectiveCascades);
        frame.GridDimensions = grid.GridDimensions;
        frame.GridSpacing = grid.GridSpacing;
        frame.GridOrigin = grid.GridOrigin;
        frame.EnergyMultiplier = energy;
        frame.ProbeCount = extent.ProbeCount;
        frame.ProbesPerCascade = extent.ProbesPerCascade;
        frame.CascadeCount = extent.CascadeCount;
        frame.RaysPerProbe = static_cast<uint32_t>(std::clamp(grid.RaysPerProbe, 32, 256));
        frame.CascadeSpacingScale = std::clamp(grid.CascadeSpacingScale, 1.5f, 8.0f);
        frame.FollowCamera = grid.FollowCamera;
        frame.CascadeBlendFraction = std::clamp(grid.CascadeBlendFraction, 0.05f, 0.45f);
        frame.EnableProbeRelocation = grid.EnableProbeRelocation;
        frame.EnableProbeClassification = grid.EnableProbeClassification;
        frame.RelocationMinFrontfaceDist = std::clamp(grid.RelocationMinFrontfaceDist, 0.02f, 2.0f);
        frame.RelocationMaxOffsetFraction = std::clamp(grid.RelocationMaxOffsetFraction, 0.0f, 0.45f);
        frame.UseCoarseLODCapture = grid.UseCoarseLODCapture;
        frame.RequestedBackend = grid.BackendMode;
        const bool useRTDDGI = (grid.BackendMode == DDGIBackendMode::RTDDGI) &&
            settings.EnableRayTracing && !settings.ForceRayTracingRasterFallback && rtRayQuerySupported;
        frame.EffectiveBackend = useRTDDGI ? DDGIBackendMode::RTDDGI : DDGIBackendMode::RasterCapture;
        const uint32_t tierMaxProbes = std::max(1u, settings.DDGIMaxProbesPerFrame);
        frame.MaxProbesPerFrame = std::clamp(
            std::min(static_cast<uint32_t>(grid.MaxProbesPerFrame), tierMaxProbes),
            1u, DDGIContract::HardMaxProbesPerFrame);
        frame.UpdateFraction = std::clamp(grid.UpdateFraction, 0.01f, 1.0f);
        frame.Hysteresis = std::clamp(grid.Hysteresis, 0.0f, 0.99f);
        frame.ViewBias = std::max(0.0f, grid.ViewBias);
        frame.NormalBias = std::max(0.0f, grid.NormalBias);
        const auto budget = DDGIContract::EstimateMemoryBudget(
            grid.GridDimensions, frame.MaxProbesPerFrame, false, frame.CascadeCount);
        frame.AtlasBytes = budget.IrradianceBytes + budget.DistanceBytes;
        frame.Status = GIFrameStatus::Experimental;
        frame.UpdateScheduled = true;
        frame.Diagnostic = useRTDDGI ? "ddgi_rt_rayquery_update_scheduled" : "ddgi_experimental_update_scheduled";
        if (grid.BackendMode == DDGIBackendMode::RTDDGI && !useRTDDGI) {
            frame.Diagnostic += "; rt_ddgi_deferred_fallback: RasterCapture";
        }
        if (!clampReason.empty()) {
            frame.Diagnostic += "; " + clampReason;
        }
        return frame;
    }
}
