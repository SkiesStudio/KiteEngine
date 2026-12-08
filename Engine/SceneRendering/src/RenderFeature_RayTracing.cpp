#include <Kite/RenderFeature.hpp>
#include "RenderFeatureBuiltIns.hpp"
#include "RHISceneRendererFrameState.hpp"
#include "Passes/SceneFrameState.hpp"

#include <Kite/RayTracingASManager.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RenderCapabilities.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/ViewContext.hpp>

#include <string>

namespace Kite {

    namespace {

        class RayTracingFeature final : public IRenderFeature {
        public:
            const char* GetName() const override { return "RayTracingFeature"; }
            RenderFeatureStage GetStage() const override { return RenderFeatureStage::VisibilityGeometry; }

            bool IsEnabled(const RenderFeatureContext& ctx) const override {
                if (!ctx.Blackboard || !ctx.World || !ctx.Settings) return false;
                const auto* bs = ctx.Blackboard->Find<BlackboardSceneBindings>();
                const auto* base = ctx.Blackboard->Find<BlackboardBaseTargets>();
                if (!bs || !base || !bs->RayTracingASManagerPtr || !bs->RayTracingASManagerPtr->IsInitialized()) {
                    return false;
                }
                if (base->CaptureActive || base->PlanarActive) {
                    return false;
                }
                return bs->EffectiveRoute &&
                       bs->EffectiveRoute->RayTracingMode == RayTracingIntegrationMode::ActiveM16RT;
            }

            void Setup(RenderFeatureContext& ctx) override {
                if (!ctx.Blackboard || !ctx.World || !ctx.Settings || !ctx.View) return;
                auto* bs = ctx.Blackboard->Find<BlackboardSceneBindings>();
                auto* fs = bs ? bs->SceneFrame : nullptr;
                if (!bs || !bs->RayTracingASManagerPtr || !fs) return;

                RayTracingBuildConfig cfg{};
                cfg.MaxTLASInstances = ctx.Settings->RayTracingMaxInstances;
                cfg.MaxRayDistanceMeters = ctx.Settings->RayTracingMaxDistance;
                cfg.FoliageCullDistanceMeters = ctx.Settings->RayTracingFoliageCullDistance;
                cfg.PreferRTPRProxy = ctx.Settings->RayTracingPreferProxy;
                cfg.IncludeSkeletalRefit = true;
                cfg.IncludeFoliageInstances = true;

                const bool deformedWritten =
                    (bs->ComputeSkinningArenaPtr && bs->ComputeSkinningArenaPtr->HasActiveDispatches());
                if (!bs->RayTracingASManagerPtr->PrepareFrame(
                        *ctx.World,
                        ctx.View->GetInput().Camera,
                        fs->DeformedSkinSlice,
                        bs->MaterialTextures,
                        cfg,
                        RHI::RHIDevice::Get().GetLastSubmittedToken(RHI::RHIQueueType::Graphics),
                        deformedWritten)) {
                    ctx.View->Diagnostics().AddFallback(
                        "rt_tlas_prepare_failed:" + bs->RayTracingASManagerPtr->GetDiagnostic());
                }
            }

            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                if (phase != RenderFrameSchedulePhase::CameraIndirectAndPreOpaque) return;
                auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                if (!bs || !bs->RayTracingASManagerPtr || !bs->RayTracingASManagerPtr->HasActiveWork()) {
                    return;
                }
                scheduler.AddBorrowed(bs->RayTracingASManagerPtr->StagePass());
                ++bs->RegisteredPassCount;
            }

            void PublishDiagnostics(RenderFeatureContext& ctx) override {
                if (!ctx.View || !ctx.Blackboard) return;
                const auto* bs = ctx.Blackboard->Find<BlackboardSceneBindings>();
                if (!bs || !bs->RayTracingASManagerPtr) return;

                const auto& rhiCaps = RHI::RHIDevice::Get().GetCapabilities();
                const auto& t = bs->RayTracingASManagerPtr->GetTelemetry();
                RenderRayTracingDiagnostic diag{};
                diag.Active = t.Active && t.TLASBuilt;
                diag.RayQuerySupported = rhiCaps.SupportsRayQuery;
                diag.PipelineSupported = rhiCaps.SupportsRayTracingPipeline;
                diag.OpacityMicromapSupported = rhiCaps.SupportsOpacityMicromap;
                diag.HardwareTier = rhiCaps.RayTracingTier;
                diag.FallbackActive = !diag.Active;
                diag.EffectiveMode = diag.Active ? "ActiveM47RayQuery" : "OffRasterFallback";
                diag.CachedStaticBLASCount = t.CachedStaticBLASCount;
                diag.ActiveDynamicBLASRefits = t.ActiveDynamicBLASRefits;
                diag.TLASInstanceCount = t.TLASInstanceCount;
                diag.CulledInstanceCount = t.CulledInstanceCount;
                diag.MaterialLUTEntryCount = t.MaterialLUTEntryCount;
                diag.PendingCompactionCount = t.PendingCompactionCount;
                diag.BLASMemoryBytes = t.BLASMemoryBytes;
                diag.TLASMemoryBytes = t.TLASMemoryBytes;
                diag.ScratchMemoryBytes = t.ScratchMemoryBytes;
                diag.Diagnostic = bs->RayTracingASManagerPtr->GetDiagnostic();
                ctx.View->Diagnostics().SetRayTracingDiagnostic(std::move(diag));
            }
        };

    } // namespace

    namespace Detail {
        std::unique_ptr<IRenderFeature> CreateRayTracingFeature() {
            return std::make_unique<RayTracingFeature>();
        }
    } // namespace Detail

} // namespace Kite
