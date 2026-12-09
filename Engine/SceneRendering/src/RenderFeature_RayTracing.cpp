#include <Kite/RenderFeature.hpp>
#include "RenderFeatureBuiltIns.hpp"
#include "RHISceneRendererFrameState.hpp"
#include "Passes/SceneFrameState.hpp"
#include "Passes/RayTracedShadowPass.hpp"
#include "Passes/TerrainShadowPass.hpp"

#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/RayTracingASManager.hpp>
#include <Kite/RenderFrameBlackboard.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RenderCapabilities.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/ViewContext.hpp>

#include <glm/gtc/matrix_inverse.hpp>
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

                RayTracingASManager::ExternalTerrainProxyDesc terrainProxy{};
                const auto* terrain = ctx.Blackboard->Find<BlackboardTerrainClipmap>();
                if (terrain && terrain->UseTerrainClipmap && terrain->EnableRTProxy &&
                    bs->TerrainShadowPass && bs->TerrainShadowPass->IsInitialized()) {
                    const auto info = bs->TerrainShadowPass->GetRTProxyInfo();
                    if (info.Valid && info.VertexBuffer && info.IndexBuffer) {
                        terrainProxy.Valid = true;
                        terrainProxy.VertexBuffer = info.VertexBuffer;
                        terrainProxy.IndexBuffer = info.IndexBuffer;
                        terrainProxy.VertexCount = info.VertexCount;
                        terrainProxy.IndexCount = info.IndexCount;
                        terrainProxy.BuildInputWrittenInGraph = true;
                    }
                }
                bs->RayTracingASManagerPtr->SetExternalTerrainProxy(terrainProxy.Valid ? &terrainProxy : nullptr);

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

                const auto* base = ctx.Blackboard->Find<BlackboardBaseTargets>();
                auto* vis = ctx.Blackboard->Find<BlackboardVisibility>();
                auto* lt = ctx.Blackboard->Find<BlackboardLighting>();
                if (bs->RayTracedShadowPass && base && lt && lt->UseRTShadows && vis) {
                    const bool asReady = bs->RayTracingASManagerPtr->HasActiveWork();
                    const bool resetHistory = ctx.View->GetInput().CameraCut ||
                        Any(ctx.View->GetResetReasons() &
                            (ViewResetReason::Initial | ViewResetReason::Resize |
                             ViewResetReason::ViewSwitch | ViewResetReason::CameraCut |
                             ViewResetReason::SceneRevision | ViewResetReason::TargetGeneration |
                             ViewResetReason::DeviceEpoch));
                    Passes::RayTracedShadowBinding rtBind{};
                    rtBind.Enabled = asReady && (base->SceneDepthWrapper != nullptr) && base->SceneDepthWrapper->IsValid();
                    rtBind.ViewKey = base->ViewKey;
                    rtBind.Width = base->Width;
                    rtBind.Height = base->Height;
                    rtBind.FrameIndex = ctx.View->GetFrameIndex();
                    rtBind.World = ctx.World;
                    rtBind.Camera = &ctx.View->GetInput().Camera;
                    rtBind.Settings = ctx.Settings;
                    rtBind.ASManager = bs->RayTracingASManagerPtr;
                    rtBind.SceneDepth = base->SceneDepth;
                    rtBind.SceneDepthTex = base->SceneDepthWrapper;
                    if (vis->UseVisibilityBuffer && vis->VisReceiverNormalRes != UINT32_MAX && vis->VisReceiverNormalTex) {
                        rtBind.SceneNormal = vis->VisReceiverNormalRes;
                        rtBind.SceneNormalTex = vis->VisReceiverNormalTex;
                        rtBind.AfterPasses = { "VisMaterialEvaluate" };
                    } else if (vis->UseDecals && vis->Stage1GeomNormalRes != UINT32_MAX && vis->Stage1GeomNormalTex) {
                        rtBind.SceneNormal = vis->Stage1GeomNormalRes;
                        rtBind.SceneNormalTex = vis->Stage1GeomNormalTex;
                        rtBind.AfterPasses = { "PreOpaqueReceiverPrep" };
                    } else if (vis->UseSurfaceNormalPrepass && bs->OpaqueSceneNormal && bs->OpaqueSceneNormal->IsValid()) {
                        rtBind.SceneNormal = base->SceneNormal;
                        rtBind.SceneNormalTex = bs->OpaqueSceneNormal;
                        rtBind.AfterPasses = { "ForwardDepthPrepass", "SurfaceNormalPrepass" };
                    } else {
                        rtBind.SceneNormal = UINT32_MAX;
                        rtBind.SceneNormalTex = nullptr;
                        if (!vis->UseVisibilityBuffer && !vis->UseDecals && vis->UseForwardDepthPrepass) {
                            rtBind.AfterPasses = { "ForwardDepthPrepass" };
                        }
                    }
                    rtBind.OutResolvedMaskRes = &fs->RTShadowMaskRes;
                    rtBind.InvViewProj = glm::inverse(bs->ViewProjZO);
                    rtBind.ProjectionZO = bs->ProjZO;
                    rtBind.CurrentUnjitteredViewProj = bs->UnjitteredViewProjZO;
                    rtBind.ResetHistory = resetHistory;
                    rtBind.DispatchCount = &fs->DispatchCount;
                    bs->RayTracedShadowPass->SetFrameInputs(std::move(rtBind));

                    const auto& plan = bs->RayTracedShadowPass->GetActivePlan();
                    auto* maskTex = bs->RayTracedShadowPass->GetResolvedMaskTexture(base->ViewKey);
                    const bool active = plan.Enabled && maskTex && maskTex->IsValid() && maskTex->GetSRV();
                    lt->UseRTShadows = active;
                    fs->UseRTShadows = active;
                    fs->RTShadowMaskFlags = active ? plan.MaskFlags : 0u;
                    fs->RTShadowLocalKey0 = active ? plan.LocalSlotKey0 : 0xFFFFFFFFu;
                    fs->RTShadowLocalKey1 = active ? plan.LocalSlotKey1 : 0xFFFFFFFFu;
                    fs->RTShadowMaskSRV = active ? maskTex->GetSRV() : nullptr;
                }
            }

            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                const auto* vis = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardVisibility>() : nullptr;
                const auto* lt = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardLighting>() : nullptr;
                if (!bs) return;
                if (phase == RenderFrameSchedulePhase::CameraIndirectAndPreOpaque) {
                    if (bs->RayTracingASManagerPtr && bs->RayTracingASManagerPtr->HasActiveWork()) {
                        scheduler.AddBorrowed(bs->RayTracingASManagerPtr->StagePass());
                        ++bs->RegisteredPassCount;
                    }
                    return;
                }
                if (phase == RenderFrameSchedulePhase::VirtualShadow &&
                    lt && lt->UseRTShadows && vis && !vis->UseVisibilityBuffer && bs->RayTracedShadowPass) {
                    scheduler.AddBorrowed(*bs->RayTracedShadowPass);
                    ++bs->RegisteredPassCount;
                }
            }

            void PublishDiagnostics(RenderFeatureContext& ctx) override {
                if (!ctx.View || !ctx.Blackboard) return;
                const auto* bs = ctx.Blackboard->Find<BlackboardSceneBindings>();
                const auto* lt = ctx.Blackboard->Find<BlackboardLighting>();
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
                diag.EffectiveMode = diag.Active ? "ActiveM16RT" : "OffRasterFallback";
                diag.CachedStaticBLASCount = t.CachedStaticBLASCount;
                diag.ActiveDynamicBLASRefits = t.ActiveDynamicBLASRefits;
                diag.TLASInstanceCount = t.TLASInstanceCount;
                diag.CulledInstanceCount = t.CulledInstanceCount;
                diag.MaterialLUTEntryCount = t.MaterialLUTEntryCount;
                diag.PendingCompactionCount = t.PendingCompactionCount;
                diag.BLASMemoryBytes = t.BLASMemoryBytes;
                diag.TLASMemoryBytes = t.TLASMemoryBytes;
                diag.ScratchMemoryBytes = t.ScratchMemoryBytes;
                diag.ShadowPassActive = lt && lt->UseRTShadows;
                diag.ReflectionPassActive = lt && lt->UseRTReflections;
                diag.DDGIActive = lt && lt->UseDDGI && bs->SceneFrame &&
                    bs->SceneFrame->CurrentGIFrame.EffectiveBackend == DDGIBackendMode::RTDDGI;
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
