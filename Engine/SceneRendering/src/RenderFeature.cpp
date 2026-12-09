#include <Kite/RenderFeature.hpp>
#include "RenderFeatureBuiltIns.hpp"
#include "RHISceneRendererFrameState.hpp"

#include "Passes/ClusterLightCullPass.hpp"
#include "Passes/ForwardOpaquePass.hpp"
#include "Passes/GeometrySurfacePass.hpp"
#include "Passes/SceneDrawListBuilder.hpp"
#include "Passes/SceneFrameState.hpp"
#include "Passes/VFXSimulationPass.hpp"
#include "Passes/VFXParticleLightPass.hpp"
#include "Passes/VFXTranslucentPass.hpp"
#include "Passes/VFXViewPreparePass.hpp"
#include "Passes/VSMClusterCull.hpp"
#include "Passes/VSMRenderPass.hpp"
#include "Passes/VSMShadowRaster.hpp"
#include "Passes/TerrainHeightfieldPass.hpp"
#include "Passes/VisibilityBufferScenePass.hpp"

#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/ViewContext.hpp>

#include <algorithm>

namespace Kite {

    namespace {

        void AddPass(RenderPassScheduler& scheduler, BlackboardSceneBindings& bs, IRenderPass& pass) {
            scheduler.AddBorrowed(pass);
            ++bs.RegisteredPassCount;
        }

        class VirtualShadowFeature final : public IRenderFeature {
        public:
            const char* GetName() const override { return "VirtualShadowFeature"; }
            RenderFeatureStage GetStage() const override { return RenderFeatureStage::Shadow; }
            bool IsEnabled(const RenderFeatureContext& ctx) const override {
                const auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                const auto* sh = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardShadow>() : nullptr;
                return bs && sh && sh->UseVSM && bs->VSMRenderPass != nullptr;
            }
            void Setup(RenderFeatureContext& ctx) override {
                auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                const auto* base = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardBaseTargets>() : nullptr;
                const auto* vis = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardVisibility>() : nullptr;
                const auto* sh = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardShadow>() : nullptr;
                const auto* terrain = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardTerrainClipmap>() : nullptr;
                if (!bs || !base || !vis || !sh || !ctx.Settings) return;

                auto* fs = bs->SceneFrame;
                auto* mgr = bs->ActiveVSMManager;
                const bool shadowRasterActive =
                    bs->VSMShadowRaster && bs->VSMShadowRaster->IsRasterReady() &&
                    bs->VSMClusterCull && bs->VSMClusterCull->IsComputeReady();

                if (bs->VSMRenderPass) {
                    Passes::VSMMarkPagesBinding vsmBind{};
                    vsmBind.Enabled = sh->UseVSM && (mgr != nullptr);
                    if (vsmBind.Enabled) {
                        vsmBind.ShadowRasterActive = shadowRasterActive;
                        vsmBind.Manager = mgr;
                        vsmBind.SceneDepthTex = base->SceneDepthWrapper;
                        vsmBind.SceneDepthRes = base->SceneDepth;
                        vsmBind.Width = base->Width;
                        vsmBind.Height = base->Height;
                        vsmBind.DispatchCount = fs ? &fs->DispatchCount : nullptr;
                        if (vis->UseVisibilityBuffer) {
                            const bool hasTerrainVis =
                                (terrain && terrain->UseTerrainClipmap && bs->TerrainHeightfieldPass != nullptr &&
                                 bs->TerrainHeightfieldPass->IsInitialized());
                            if (hasTerrainVis) {
                                vsmBind.AfterPasses.emplace_back("TerrainHeightfieldVis");
                            } else {
                                vsmBind.AfterPasses.emplace_back(
                                    (bs->VisBinding && bs->VisBinding->EnableSWRasterAndDepthExport && bs->SceneDepthDSV != nullptr)
                                        ? "VisBufferDepthExport"
                                        : "VisBufferRaster");
                            }
                        }
                        if (vis->UseDecals) {
                            vsmBind.AfterPasses.emplace_back("DecalProject");
                        } else if (vis->UseForwardDepthPrepass) {
                            vsmBind.AfterPasses.emplace_back("ForwardDepthPrepass");
                        }
                    }
                    bs->VSMRenderPass->SetFrameInputs(vsmBind);
                }
                if (bs->VSMClusterCull) {
                    Passes::VSMClusterCullBinding cullBind{};
                    cullBind.Enabled = sh->UseVSM && (mgr != nullptr) && bs->VSMClusterCull->IsComputeReady();
                    if (cullBind.Enabled && fs) {
                        cullBind.Manager = mgr;
                        cullBind.GeometryArenaBuffer = (fs->GeometryArena && fs->GeometryArena->IsValid())
                            ? fs->GeometryArena->GetBuffer() : nullptr;
                        cullBind.DeformedArenaBuffer = fs->DeformedSkinSlice.DeformedArenaBuffer;
                        cullBind.InstancesBuffer = fs->InstanceSlice.Valid ? fs->InstanceSlice.Buffer : nullptr;
                        cullBind.FoliageMetaBuffer = fs->InstanceSlice.Valid ? fs->InstanceSlice.FoliageMetaBuffer : nullptr;
                        cullBind.InstanceCount = fs->InstanceSlice.Valid ? fs->InstanceSlice.InstanceCount : 0u;
                        cullBind.SWThresholdPx = ctx.Settings->NaniteSWThresholdPx;
                        const uint32_t arenaDepth = (fs->GeometryArena && fs->GeometryArena->IsValid())
                            ? fs->GeometryArena->GetMaxAdmittedBVHDepth() : 0u;
                        const uint32_t minDepth = fs->DeformedSkinSlice.DeformedArenaBuffer ? 5u : 1u;
                        cullBind.MaxActiveBVHDepth = std::clamp(std::max(arenaDepth + 1u, minDepth), 1u, kVSMMaxBVHDepth);
                        cullBind.VPAGPageRequestBuffer = nullptr;
                        cullBind.VGBindings = fs->VGBindings.Active ? &fs->VGBindings : nullptr;
                        cullBind.DispatchCount = &fs->DispatchCount;
                    }
                    bs->VSMClusterCull->SetFrameInputs(cullBind);
                }
                if (bs->VSMShadowRaster) {
                    Passes::VSMShadowRasterBinding rastBind{};
                    rastBind.Enabled = sh->UseVSM && (mgr != nullptr) && shadowRasterActive;
                    if (rastBind.Enabled && fs && ctx.World) {
                        rastBind.Manager = mgr;
                        rastBind.ClusterCull = bs->VSMClusterCull;
                        rastBind.World = ctx.World;
                        rastBind.InstanceSlice = &fs->InstanceSlice;
                        rastBind.GeometryArenaBuffer = (fs->GeometryArena && fs->GeometryArena->IsValid())
                            ? fs->GeometryArena->GetBuffer() : nullptr;
                        rastBind.DeformedArenaBuffer = fs->DeformedSkinSlice.DeformedArenaBuffer;
                        rastBind.InstancesBuffer = fs->InstanceSlice.Valid ? fs->InstanceSlice.Buffer : nullptr;
                        rastBind.WindCBV = fs->ForwardPass ? fs->ForwardPass->GetWindConstantBuffer().GetCBV() : nullptr;
                        rastBind.ProgramCache = fs->ProgramCache;
                        rastBind.MaterialTextures = fs->MaterialTextures;
                        rastBind.InstanceCount = fs->InstanceSlice.Valid ? fs->InstanceSlice.InstanceCount : 0u;
                        rastBind.TimeSeconds = ctx.World->SceneTime;
                        rastBind.ForceHWIndexedFallback = bs->ForceVSMHWIndexedFallback;
                        rastBind.VGPagePoolBuffer = fs->VGBindings.Active ? fs->VGBindings.PagePool : nullptr;
                        rastBind.DispatchCount = &fs->DispatchCount;
                    }
                    bs->VSMShadowRaster->SetFrameInputs(rastBind);
                }
            }
            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                if (phase != RenderFrameSchedulePhase::VirtualShadow) return;
                auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                const auto* sh = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardShadow>() : nullptr;
                if (!bs || !sh || !sh->UseVSM || !bs->VSMRenderPass) return;
                AddPass(scheduler, *bs, bs->VSMRenderPass->MarkPagesStage());
                AddPass(scheduler, *bs, bs->VSMRenderPass->DirtyPyramidStage());
                if (bs->VSMClusterCull && bs->VSMClusterCull->IsComputeReady()) {
                    AddPass(scheduler, *bs, bs->VSMClusterCull->StagePass());
                    if (bs->VSMShadowRaster && bs->VSMShadowRaster->IsRasterReady()) {
                        AddPass(scheduler, *bs, bs->VSMShadowRaster->StagePass());
                    }
                }
            }
            void PublishDiagnostics(RenderFeatureContext& ctx) override {
                if (!ctx.View || !ctx.Settings || !ctx.Blackboard) return;
                const auto* bs = ctx.Blackboard->Find<BlackboardSceneBindings>();
                const auto* sh = ctx.Blackboard->Find<BlackboardShadow>();
                if (!bs || !sh || !sh->UseVSM || !bs->ActiveVSMManager || !bs->ActiveVSMManager->IsInitialized()) return;
                RenderVSMDiagnostic vsmDiag{};
                if (bs->EffectiveRoute) {
                    vsmDiag.EffectiveShadowRoute = ShadowRouteName(bs->EffectiveRoute->ShadowRoute);
                }
                vsmDiag.PhysicalPoolBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VSMPhysicalPagePool).CurrentBytes;
                vsmDiag.PhysicalPoolBudgetBytes = static_cast<uint64_t>(ctx.Settings->VSMPhysicalPoolBudgetMB) * 1024ull * 1024ull;
                const auto& t = bs->ActiveVSMManager->GetTelemetry();
                vsmDiag.Active = t.Active;
                vsmDiag.ActiveDirectionalClipmaps = t.ActiveDirectionalClipmaps;
                vsmDiag.ActiveLocalVSMViews = t.ActiveLocalVSMViews;
                vsmDiag.RequestedPages = t.RequestedPagesThisFrame;
                vsmDiag.CachedPagesReused = t.CachedPagesReused;
                vsmDiag.DirtyPagesInvalidated = t.DirtyPagesInvalidated;
                vsmDiag.PhysicalPagesAllocated = t.PhysicalPagesAllocated;
                vsmDiag.PhysicalPoolCapacityPages = t.PhysicalPagesCapacity;
                vsmDiag.OverflowDowngradedPages = t.OverflowDowngradedPages;
                vsmDiag.CacheHitRate = t.CacheHitRate;
                vsmDiag.PhysicalPoolBudgetBytes = static_cast<uint64_t>(t.PhysicalPoolBudgetMB) * 1024ull * 1024ull;
                ctx.View->Diagnostics().SetVSMDiagnostic(std::move(vsmDiag));
            }
        };

        class ForwardOpaqueFeature final : public IRenderFeature {
        public:
            const char* GetName() const override { return "ForwardOpaqueFeature"; }
            RenderFeatureStage GetStage() const override { return RenderFeatureStage::ForwardOpaque; }
            bool IsEnabled(const RenderFeatureContext& ctx) const override {
                const auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                return bs && bs->ForwardOpaquePass != nullptr;
            }
            void DeclareTransients(RenderFeatureContext& ctx) override {
                if (!ctx.Blackboard) return;
                auto* tp = ctx.Blackboard->Find<BlackboardTransientPlan>();
                const auto* base = ctx.Blackboard->Find<BlackboardBaseTargets>();
                if (!tp || !tp->Graph || !base) return;
                if (base->NeedsTransientOpaqueColor) {
                    auto desc = RHI::RHITextureDesc::RenderTarget2D(
                        tp->Width, tp->Height, tp->SceneColorFormat, "Transient_OpaqueColor");
                    desc.Usage = RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::ColorAttachment |
                                 RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::CopyDest;
                    tp->ResOpaqueColor = tp->AddTexture("OpaqueColor", std::move(desc));
                }
                if (base->NeedsTransientOpaqueDepth) {
                    auto desc = RHI::RHITextureDesc::DepthStencil2D(
                        tp->Width, tp->Height, tp->DepthFormat, "Transient_OpaqueDepth");
                    desc.Usage = RHI::RHITextureUsage::DepthStencil | RHI::RHITextureUsage::ShaderResource |
                                 RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::CopyDest;
                    tp->ResOpaqueDepth = tp->AddTexture("OpaqueDepth", std::move(desc));
                }
            }
            void BindRealizedTransients(RenderFeatureContext& ctx) override {
                if (!ctx.Blackboard) return;
                const auto* tp = ctx.Blackboard->Find<BlackboardTransientPlan>();
                auto* base = ctx.Blackboard->Find<BlackboardBaseTargets>();
                if (!tp || !tp->Scope || !base) return;
                if (tp->ResOpaqueColor != UINT32_MAX) base->OpaqueSceneColorTex = tp->Scope->GetTexture(tp->ResOpaqueColor);
                if (tp->ResOpaqueDepth != UINT32_MAX) base->OpaqueSceneDepthTex = tp->Scope->GetTexture(tp->ResOpaqueDepth);
            }
            void Setup(RenderFeatureContext& ctx) override {
                auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                const auto* base = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardBaseTargets>() : nullptr;
                const auto* vis = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardVisibility>() : nullptr;
                const auto* lt = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardLighting>() : nullptr;
                if (!bs || !base || !vis || !lt || !bs->ForwardOpaquePass || !ctx.Settings) return;

                auto* fs = bs->SceneFrame;
                if (fs) {
                    bs->ForwardOpaquePass->LightingAndShadowsStage().SetFrameInputs({
                        fs, bs->MaterialTextures, bs->LightingSvc, bs->ReflectionSvc,
                        bs->Reflection, bs->OutLightingFrame, bs->OutReflectionFrame,
                        bs->EffectiveReflectionSource, bs->LightTextures
                    });
                }
                if (bs->ClusterLightCullPass && fs) {
                    bs->ClusterLightCullPass->SetFrameInputs({
                        lt->UseClusteredLighting,
                        bs->ClusterCuller,
                        &fs->DispatchCount
                    });
                }
                if (bs->GeometrySurfacePass && fs) {
                    const bool copyVisNormalsToSurface =
                        vis->UsePostOpaqueSurfaceNormal && vis->UseVisibilityBuffer && vis->VisReceiverNormalTex != nullptr;
                    bs->GeometrySurfacePass->SurfaceNormalStage().SetFrameInputs({
                        Passes::GeometrySurfaceMode::SurfaceNormals, vis->UseSurfaceNormal, vis->NormalPassName,
                        base->SceneDepth, vis->UseSurfaceNormalPrepass ? lt->GTAODepth : base->SceneDepth,
                        base->SceneNormal, {}, {}, {},
                        vis->UseSurfaceNormalPrepass, &fs->DrawList, bs->DrawListBuilder,
                        bs->OpaqueSceneNormal, base->OpaqueSceneDepthTex, nullptr, nullptr, nullptr,
                        bs->SceneDepthDSV, base->DepthFormat, base->SampleCount, base->Width, base->Height,
                        vis->UseSurfaceNormalPrepass, base->ReverseWinding, ctx.Settings->EnableParticles, bs->VFXTranslucentPass,
                        bs->ViewProjZO, bs->UnjitteredViewProjZO,
                        bs->TemporalSelection ? *bs->TemporalSelection : TemporalHistorySelection{},
                        &bs->ForwardOpaquePass->GetDescriptorPool(), bs->ForwardOpaquePass->GetDefaultDescriptorSet(),
                        bs->ForwardOpaquePass->GetSceneConstantBuffer().GetCBV(),
                        bs->ForwardOpaquePass->GetDefaultInstanceBuffer().GetCBV(), bs->LastDrawCallCount, fs,
                        nullptr, nullptr, nullptr, nullptr, nullptr,
                        vis->UseVisibilityBuffer && (vis->UseDecals || !lt->UseGTAO),
                        copyVisNormalsToSurface,
                        copyVisNormalsToSurface,
                        vis->VisReceiverNormalRes,
                        vis->VisReceiverNormalTex
                    });
                }
                if (fs) {
                    const bool hasInstancedFoliage = ctx.World && !ctx.World->InstancedBatches.empty();
                    const bool enableCamIndirect =
                        bs->EffectiveRoute &&
                        ((!vis->UseVisibilityBuffer &&
                          bs->EffectiveRoute->GeometryRoute == EffectiveGeometryRoute::GPUCulledIndexedIndirectLOD) ||
                         (vis->UseVisibilityBuffer && hasInstancedFoliage));
                    const bool camIndirectFoliageOnly = vis->UseVisibilityBuffer && hasInstancedFoliage;
                    bs->ForwardOpaquePass->SetFrameInputs({
                        fs, base->ForwardOutSlot.Native, base->ForwardOutSlot.RTV,
                        bs->SceneDepthTexture, bs->SceneDepthDSV, bs->ActivePipeline,
                        base->ForwardOutSlot.Res, base->SceneDepth, lt->ReflectionEnvironment, lt->ReflectionResponse,
                        lt->SSSDiffuseRes, lt->SSSControlRes, lt->SSSCrispRes, lt->DDGIOutput, lt->DDGIDistanceOutput, base->Output,
                        base->SceneTargetFormat, base->DepthFormat, base->SampleCount, base->Width, base->Height,
                        bs->ViewportPixelRect, base->PreserveColor, base->PreserveDepth || vis->UseVisibilityBuffer,
                        base->ClearDepthSubRect && !vis->UseVisibilityBuffer,
                        (lt->UseSSR || lt->UseRTReflections), lt->UsePlanarResolve, lt->UseSSS, lt->UseDDGI, vis->UseSurfaceNormal,
                        bs->OpaqueSceneNormal && bs->OpaqueSceneNormal->IsValid() && vis->GeometrySurfaceReady,
                        enableCamIndirect,
                        vis->UseDecals,
                        vis->UseForwardDepthPrepass,
                        camIndirectFoliageOnly
                    });
                }
            }
            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                const auto* vis = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardVisibility>() : nullptr;
                const auto* terrain = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardTerrainClipmap>() : nullptr;
                if (!bs || !vis || !bs->ForwardOpaquePass) return;

                switch (phase) {
                    case RenderFrameSchedulePhase::EarlyLightingCull:
                        AddPass(scheduler, *bs, bs->ForwardOpaquePass->LightingAndShadowsStage());
                        if (bs->VFXParticleLightPass) {
                            AddPass(scheduler, *bs, *bs->VFXParticleLightPass);
                        }
                        if (bs->ClusterLightCullPass) {
                            AddPass(scheduler, *bs, *bs->ClusterLightCullPass);
                        }
                        break;
                    case RenderFrameSchedulePhase::CameraIndirectAndPreOpaque:
                        AddPass(scheduler, *bs, bs->ForwardOpaquePass->CameraIndirectCullStage());
                        if (vis->UseDecals) {
                            AddPass(scheduler, *bs, bs->ForwardOpaquePass->PreOpaqueStage());
                        } else if (vis->UseForwardDepthPrepass) {
                            AddPass(scheduler, *bs, bs->ForwardOpaquePass->ForwardDepthPrepassStage());
                        }
                        break;
                    case RenderFrameSchedulePhase::OpaqueForward:
                        AddPass(scheduler, *bs, *bs->ForwardOpaquePass);
                        if (!vis->UseVisibilityBuffer && terrain && terrain->UseTerrainClipmap &&
                            bs->TerrainHeightfieldPass && bs->TerrainHeightfieldPass->IsInitialized()) {
                            AddPass(scheduler, *bs, bs->TerrainHeightfieldPass->ForwardStage());
                        }
                        break;
                    case RenderFrameSchedulePhase::PostOpaqueSurfaceNormal:
                        if (!vis->UseSurfaceNormalPrepass && bs->GeometrySurfacePass) {
                            AddPass(scheduler, *bs, bs->GeometrySurfacePass->SurfaceNormalStage());
                        }
                        break;
                    default:
                        break;
                }
            }
        };

        class VFXFeature final : public IRenderFeature {
        public:
            const char* GetName() const override { return "VFXFeature"; }
            RenderFeatureStage GetStage() const override { return RenderFeatureStage::VFX; }
            bool IsEnabled(const RenderFeatureContext& ctx) const override {
                const auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                return bs && (bs->VFXSimulationPass || bs->VFXViewPreparePass || bs->VFXTranslucentPass);
            }
            void Setup(RenderFeatureContext& ctx) override {
                auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                const auto* base = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardBaseTargets>() : nullptr;
                const auto* lt = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardLighting>() : nullptr;
                const auto* pp = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardPostProcess>() : nullptr;
                if (!bs || !base || !lt || !pp || !ctx.Settings) return;

                auto* fs = bs->SceneFrame;
                if (bs->VFXSimulationPass && fs) {
                    bs->VFXSimulationPass->SetFrameInputs({
                        ctx.Settings->EnableParticles && bs->VFXSimulationPass->HasPendingOrActiveGpuWork(),
                        &fs->DispatchCount
                    });
                    const uint64_t vfxViewKey = (fs->ActiveVFXViewKey != 0ull)
                        ? fs->ActiveVFXViewKey
                        : static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ctx.View));
                    const bool wantsFallbackDepthCopy =
                        ctx.Settings->EnableParticles &&
                        !base->CaptureActive &&
                        !base->PlanarActive &&
                        base->SampleCount == 1u &&
                        bs->SceneDepthTexture &&
                        base->SceneDepth != UINT32_MAX &&
                        bs->VFXSimulationPass->HasAnyDepthCollisionEmitter() &&
                        !pp->UseTAA;
                    if (wantsFallbackDepthCopy && vfxViewKey != 0ull) {
                        RHI::RHITexture* fallbackDepthTex = bs->VFXSimulationPass->EnsureFallbackDepthHistory(
                            vfxViewKey,
                            base->Width,
                            base->Height,
                            RHI::FromNRIFormat(base->DepthFormat));
                        bs->VFXSimulationPass->DepthCopyStage().SetFrameInputs({
                            fallbackDepthTex != nullptr,
                            base->SceneDepth,
                            bs->SceneDepthTexture,
                            fallbackDepthTex,
                            &fs->VFXDepthHistoryCopied
                        });
                    } else {
                        bs->VFXSimulationPass->DepthCopyStage().SetFrameInputs({});
                    }
                }
                if (bs->VFXViewPreparePass && fs) {
                    bs->VFXViewPreparePass->SetFrameInputs({
                        ctx.Settings->EnableParticles && bs->VFXViewPreparePass->HasPendingWork(),
                        &fs->DispatchCount
                    });
                }
                if (bs->VFXParticleLightPass && fs) {
                    const bool enableLights = lt->UseClusteredLighting &&
                        ctx.Settings->EnableParticles &&
                        bs->ClusterCuller &&
                        bs->ClusterCuller->UsesMergedBuffers();
                    bs->VFXParticleLightPass->SetFrameInputs({
                        enableLights,
                        &fs->DispatchCount
                    });
                }
                if (bs->VFXTranslucentPass) {
                    const bool allowOffscreenRes = ctx.World && base->SampleCount == 1u;
                    const bool preHalf = allowOffscreenRes &&
                        ctx.World->VFX.HasOffscreenTranslucent(true, VFXRenderResolution::Half);
                    const bool preQuarter = allowOffscreenRes &&
                        ctx.World->VFX.HasOffscreenTranslucent(true, VFXRenderResolution::Quarter);
                    const bool postHalf = allowOffscreenRes &&
                        ctx.World->VFX.HasOffscreenTranslucent(false, VFXRenderResolution::Half);
                    const bool postQuarter = allowOffscreenRes &&
                        ctx.World->VFX.HasOffscreenTranslucent(false, VFXRenderResolution::Quarter);
                    bs->VFXTranslucentPass->ResetViewPreparation();
                    bs->VFXTranslucentPass->PreTransparentStage().SetFrameInputs({
                        pp->HasVFXPre, true, pp->VFXPreCopyDepth, base->CopyVFXDepth, pp->UseFog,
                        preHalf, preQuarter,
                        base->SampleCount, base->Width, base->Height, bs->ViewportPixelRect, base->SceneTargetFormat, base->DepthFormat,
                        base->BaseSceneColorRes, base->SceneDepth, pp->VFXPreDepthRes, pp->FogIntegrated, pp->FogResolved,
                        lt->DDGIOutput, lt->DDGIDistanceOutput,
                        base->BaseSceneTargetRTV, bs->SceneDepthDSV, bs->SceneDepthTexture, pp->VFXPreDepthTex,
                        fs, bs->LastDrawCallCount
                    });
                    bs->VFXTranslucentPass->PostTransparentStage().SetFrameInputs({
                        pp->HasVFXPost, false, pp->VFXPostCopyDepth, base->CopyVFXDepth, pp->UseFog,
                        postHalf, postQuarter,
                        base->SampleCount, base->Width, base->Height, bs->ViewportPixelRect, base->SceneTargetFormat, base->DepthFormat,
                        base->BaseSceneColorRes, base->SceneDepth, pp->VFXPostDepthRes, pp->FogIntegrated, pp->FogResolved,
                        lt->DDGIOutput, lt->DDGIDistanceOutput,
                        base->BaseSceneTargetRTV, bs->SceneDepthDSV, bs->SceneDepthTexture, pp->VFXPostDepthTex,
                        fs, bs->LastDrawCallCount
                    });
                }
            }
            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                if (!bs) return;

                switch (phase) {
                    case RenderFrameSchedulePhase::EarlyVFXCompute:
                        if (bs->VFXSimulationPass) {
                            AddPass(scheduler, *bs, *bs->VFXSimulationPass);
                        }
                        if (bs->VFXViewPreparePass) {
                            AddPass(scheduler, *bs, *bs->VFXViewPreparePass);
                        }
                        break;
                    case RenderFrameSchedulePhase::PreTransparentVFX:
                        if (bs->VFXTranslucentPass) {
                            AddPass(scheduler, *bs, bs->VFXTranslucentPass->PreTransparentStage());
                        }
                        break;
                    case RenderFrameSchedulePhase::PostTransparentVFX:
                        if (bs->VFXTranslucentPass) {
                            AddPass(scheduler, *bs, bs->VFXTranslucentPass->PostTransparentStage());
                        }
                        if (bs->VFXSimulationPass) {
                            AddPass(scheduler, *bs, bs->VFXSimulationPass->DepthCopyStage());
                        }
                        break;
                    default:
                        break;
                }
            }
        };

    } // namespace

    namespace Detail {
        std::unique_ptr<IRenderFeature> CreateVirtualShadowFeature() {
            return std::make_unique<VirtualShadowFeature>();
        }
        std::unique_ptr<IRenderFeature> CreateForwardOpaqueFeature() {
            return std::make_unique<ForwardOpaqueFeature>();
        }
        std::unique_ptr<IRenderFeature> CreateVFXFeature() {
            return std::make_unique<VFXFeature>();
        }
    } // namespace Detail

    void RenderFeatureRegistry::Register(std::unique_ptr<IRenderFeature> feature) {
        if (!feature) return;
        const uint32_t order = m_NextOrder++;
        m_Entries.push_back(Entry{ order, std::move(feature) });
        std::stable_sort(m_Entries.begin(), m_Entries.end(), [](const Entry& a, const Entry& b) {
            const uint8_t stageA = static_cast<uint8_t>(a.Feature->GetStage());
            const uint8_t stageB = static_cast<uint8_t>(b.Feature->GetStage());
            if (stageA != stageB) {
                return stageA < stageB;
            }
            return a.Order < b.Order;
        });
    }

    void RenderFeatureRegistry::Clear() {
        m_Entries.clear();
        m_NextOrder = 0;
    }

    size_t RenderFeatureRegistry::Size() const {
        return m_Entries.size();
    }

    const IRenderFeature* RenderFeatureRegistry::FindByName(std::string_view name) const {
        for (const auto& entry : m_Entries) {
            if (entry.Feature && entry.Feature->GetName() == name) {
                return entry.Feature.get();
            }
        }
        return nullptr;
    }

    std::vector<std::string> RenderFeatureRegistry::GetRegisteredFeatureNames() const {
        std::vector<std::string> names;
        names.reserve(m_Entries.size());
        for (const auto& entry : m_Entries) {
            if (entry.Feature) {
                names.emplace_back(entry.Feature->GetName());
            }
        }
        return names;
    }

    void RenderFeatureRegistry::DeclareAllTransients(RenderFeatureContext& ctx) const {
        for (const auto& entry : m_Entries) {
            if (entry.Feature) {
                entry.Feature->DeclareTransients(ctx);
            }
        }
    }

    void RenderFeatureRegistry::BindAllTransients(RenderFeatureContext& ctx) const {
        for (const auto& entry : m_Entries) {
            if (entry.Feature) {
                entry.Feature->BindRealizedTransients(ctx);
            }
        }
    }

    void RenderFeatureRegistry::SetupAll(RenderFeatureContext& ctx) const {
        for (const auto& entry : m_Entries) {
            if (entry.Feature && entry.Feature->IsEnabled(ctx)) {
                entry.Feature->Setup(ctx);
            }
        }
    }

    void RenderFeatureRegistry::RegisterAllPasses(RenderFeatureContext& ctx, RenderPassScheduler& scheduler) const {
        for (uint8_t phaseIdx = 0; phaseIdx < static_cast<uint8_t>(RenderFrameSchedulePhase::Count); ++phaseIdx) {
            const auto phase = static_cast<RenderFrameSchedulePhase>(phaseIdx);
            for (const auto& entry : m_Entries) {
                if (entry.Feature && entry.Feature->IsEnabled(ctx)) {
                    entry.Feature->RegisterPhasePasses(phase, ctx, scheduler);
                }
            }
        }
    }

    void RenderFeatureRegistry::PublishAllDiagnostics(RenderFeatureContext& ctx) const {
        for (const auto& entry : m_Entries) {
            if (entry.Feature && entry.Feature->IsEnabled(ctx)) {
                entry.Feature->PublishDiagnostics(ctx);
            }
        }
    }

    void RegisterBuiltInRenderFeatures(RenderFeatureRegistry& registry) {
        registry.Clear();
        registry.Register(Detail::CreateVirtualShadowFeature());
        registry.Register(Detail::CreateTerrainClipmapFeature());
        registry.Register(Detail::CreateRayTracingFeature());
        registry.Register(Detail::CreateVisibilityGeometryFeature());
        registry.Register(Detail::CreateForwardOpaqueFeature());
        registry.Register(Detail::CreateLightingReflectionsFeature());
        registry.Register(Detail::CreateVFXFeature());
        registry.Register(Detail::CreateWaterFeature());
        registry.Register(Detail::CreateAtmospherePostFeature());
    }

} // namespace Kite
