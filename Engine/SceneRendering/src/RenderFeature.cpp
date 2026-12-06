#include <Kite/RenderFeature.hpp>
#include "RHISceneRendererFrameState.hpp"

#include "Passes/ClusterLightCullPass.hpp"
#include "Passes/DDGIPass.hpp"
#include "Passes/DecalBufferPass.hpp"
#include "Passes/ForwardOpaquePass.hpp"
#include "Passes/FroxelFogPass.hpp"
#include "Passes/GTAOPass.hpp"
#include "Passes/GeometrySurfacePass.hpp"
#include "Passes/PlanarReflectionPass.hpp"
#include "Passes/PostProcessPass.hpp"
#include "Passes/ReflectionCapturePass.hpp"
#include "Passes/ScreenSpaceReflectionPass.hpp"
#include "Passes/SkyboxAndResolvePass.hpp"
#include "Passes/SubsurfaceScatteringPass.hpp"
#include "Passes/TransparentAndRefractionPass.hpp"
#include "Passes/VFXSimulationPass.hpp"
#include "Passes/VFXTranslucentPass.hpp"
#include "Passes/VFXViewPreparePass.hpp"
#include "Passes/VSMClusterCull.hpp"
#include "Passes/VSMRenderPass.hpp"
#include "Passes/VSMShadowRaster.hpp"
#include "Passes/VisibilityBufferScenePass.hpp"
#include <Kite/ComputeSkinningArena.hpp>

#include <algorithm>

namespace Kite {

    namespace {

        BlackboardSceneBindings* GetBindings(const RenderFeatureContext& ctx) {
            return ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
        }

        const BlackboardVisibility* GetVisibility(const RenderFeatureContext& ctx) {
            return ctx.Blackboard ? ctx.Blackboard->Find<BlackboardVisibility>() : nullptr;
        }

        const BlackboardShadow* GetShadow(const RenderFeatureContext& ctx) {
            return ctx.Blackboard ? ctx.Blackboard->Find<BlackboardShadow>() : nullptr;
        }

        void AddPass(RenderPassScheduler& scheduler, BlackboardSceneBindings& bs, IRenderPass& pass) {
            scheduler.AddBorrowed(pass);
            ++bs.RegisteredPassCount;
        }

        class VirtualShadowFeature final : public IRenderFeature {
        public:
            const char* GetName() const override { return "VirtualShadowFeature"; }
            RenderFeatureStage GetStage() const override { return RenderFeatureStage::Shadow; }
            bool IsEnabled(const RenderFeatureContext& ctx) const override {
                const auto* bs = GetBindings(ctx);
                const auto* sh = GetShadow(ctx);
                return bs && sh && sh->UseVSM && bs->VSMRenderPass != nullptr;
            }
            void Setup(RenderFeatureContext& ctx) override { (void)ctx; }
            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                if (phase != RenderFrameSchedulePhase::VirtualShadow) return;
                auto* bs = GetBindings(ctx);
                const auto* sh = GetShadow(ctx);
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
        };

        class VisibilityGeometryFeature final : public IRenderFeature {
        public:
            const char* GetName() const override { return "VisibilityGeometryFeature"; }
            RenderFeatureStage GetStage() const override { return RenderFeatureStage::VisibilityGeometry; }
            bool IsEnabled(const RenderFeatureContext& ctx) const override {
                return GetBindings(ctx) != nullptr;
            }
            void Setup(RenderFeatureContext& ctx) override { (void)ctx; }
            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                auto* bs = GetBindings(ctx);
                const auto* vis = GetVisibility(ctx);
                if (!bs || !vis) return;

                if (phase == RenderFrameSchedulePhase::VisibilityAndSkinning) {
                    if (bs->ComputeSkinningArenaPtr && bs->ComputeSkinningArenaPtr->HasActiveDispatches()) {
                        AddPass(scheduler, *bs, bs->ComputeSkinningArenaPtr->StagePass());
                    }
                    if (vis->UseVisibilityBuffer && bs->VisibilityBufferScenePass) {
                        AddPass(scheduler, *bs, bs->VisibilityBufferScenePass->DAGSelectStage());
                        AddPass(scheduler, *bs, bs->VisibilityBufferScenePass->Phase1CullStage());
                        AddPass(scheduler, *bs, bs->VisibilityBufferScenePass->RasterStage());
                        AddPass(scheduler, *bs, bs->VisibilityBufferScenePass->HiZMaxStage());
                        AddPass(scheduler, *bs, bs->VisibilityBufferScenePass->Phase2RetestStage());
                        AddPass(scheduler, *bs, bs->VisibilityBufferScenePass->Phase2RasterStage());
                        AddPass(scheduler, *bs, bs->VisibilityBufferScenePass->SWRasterStage());
                        AddPass(scheduler, *bs, bs->VisibilityBufferScenePass->DepthExportStage());
                        if (vis->UseDecals) {
                            AddPass(scheduler, *bs, bs->VisibilityBufferScenePass->Stage1ExtractStage());
                        }
                    }
                    return;
                }

                if (phase == RenderFrameSchedulePhase::DecalAndForwardDepthPrepass) {
                    if (vis->UseDecals) {
                        if (bs->DecalBufferPass) {
                            AddPass(scheduler, *bs, bs->DecalBufferPass->TileCullStage());
                            AddPass(scheduler, *bs, bs->DecalBufferPass->ProjectStage());
                        }
                    } else if (vis->NeedDecalZeroClear && bs->DecalBufferPass) {
                        AddPass(scheduler, *bs, bs->DecalBufferPass->ClearCorrespondenceStage());
                    }
                    return;
                }

                if (phase == RenderFrameSchedulePhase::VisibilityResolve) {
                    if (vis->UseVisibilityBuffer && bs->VisibilityBufferScenePass) {
                        AddPass(scheduler, *bs, bs->VisibilityBufferScenePass->BinClassifyStage());
                        AddPass(scheduler, *bs, bs->VisibilityBufferScenePass->MaterialEvaluateStage());
                        AddPass(scheduler, *bs, bs->VisibilityBufferScenePass->DeferredLightingStage());
                        AddPass(scheduler, *bs, bs->VisibilityBufferScenePass->CompositeStage());
                    }
                    return;
                }

                if (phase == RenderFrameSchedulePhase::NaniteVisualize) {
                    if (vis->UseVisibilityBuffer && bs->VisibilityBufferScenePass && vis->EnableNaniteVisualize) {
                        AddPass(scheduler, *bs, bs->VisibilityBufferScenePass->NaniteVisualizeStage());
                    }
                }
            }
        };

        class ForwardOpaqueFeature final : public IRenderFeature {
        public:
            const char* GetName() const override { return "ForwardOpaqueFeature"; }
            RenderFeatureStage GetStage() const override { return RenderFeatureStage::ForwardOpaque; }
            bool IsEnabled(const RenderFeatureContext& ctx) const override {
                const auto* bs = GetBindings(ctx);
                return bs && bs->ForwardOpaquePass != nullptr;
            }
            void Setup(RenderFeatureContext& ctx) override { (void)ctx; }
            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                auto* bs = GetBindings(ctx);
                const auto* vis = GetVisibility(ctx);
                if (!bs || !vis || !bs->ForwardOpaquePass) return;

                switch (phase) {
                    case RenderFrameSchedulePhase::EarlyLightingCull:
                        AddPass(scheduler, *bs, bs->ForwardOpaquePass->LightingAndShadowsStage());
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

        class LightingReflectionsFeature final : public IRenderFeature {
        public:
            const char* GetName() const override { return "LightingReflectionsFeature"; }
            RenderFeatureStage GetStage() const override { return RenderFeatureStage::LightingReflections; }
            bool IsEnabled(const RenderFeatureContext& ctx) const override {
                return GetBindings(ctx) != nullptr;
            }
            void Setup(RenderFeatureContext& ctx) override { (void)ctx; }
            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                auto* bs = GetBindings(ctx);
                const auto* vis = GetVisibility(ctx);
                const auto* lt = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardLighting>() : nullptr;
                const auto* pp = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardPostProcess>() : nullptr;
                if (!bs || !vis || !lt || !pp) return;

                switch (phase) {
                    case RenderFrameSchedulePhase::PrePassAOAndGI:
                        if (!vis->UseDecals) {
                            if (lt->UseGTAO && bs->GeometrySurfacePass) {
                                AddPass(scheduler, *bs, bs->GeometrySurfacePass->SurfaceNormalStage());
                            }
                            if (bs->GTAOPass) {
                                AddPass(scheduler, *bs, *bs->GTAOPass);
                            }
                        }
                        if (bs->DDGIPass) {
                            AddPass(scheduler, *bs, *bs->DDGIPass);
                        }
                        break;
                    case RenderFrameSchedulePhase::CameraIndirectAndPreOpaque:
                        if (vis->UseDecals && bs->GTAOPass) {
                            AddPass(scheduler, *bs, *bs->GTAOPass);
                        }
                        break;
                    case RenderFrameSchedulePhase::LightingAndReflections:
                        if (bs->GeometrySurfacePass) {
                            AddPass(scheduler, *bs, bs->GeometrySurfacePass->MotionVectorsStage());
                            if (pp->UseVelocity && vis->UseVisibilityBuffer && bs->VisibilityBufferScenePass) {
                                AddPass(scheduler, *bs, bs->GeometrySurfacePass->MotionVectorsVisCompositeStage());
                            }
                        }
                        if (bs->SubsurfaceScatteringPass) {
                            AddPass(scheduler, *bs, *bs->SubsurfaceScatteringPass);
                        }
                        if (bs->SSRPass) {
                            AddPass(scheduler, *bs, *bs->SSRPass);
                        }
                        if (bs->PlanarReflectionPass) {
                            AddPass(scheduler, *bs, *bs->PlanarReflectionPass);
                        }
                        break;
                    case RenderFrameSchedulePhase::PhysicsDebugAndCapture:
                        if (bs->ReflectionCapturePass) {
                            AddPass(scheduler, *bs, *bs->ReflectionCapturePass);
                        }
                        break;
                    default:
                        break;
                }
            }
        };

        class AtmospherePostFeature final : public IRenderFeature {
        public:
            const char* GetName() const override { return "AtmospherePostFeature"; }
            RenderFeatureStage GetStage() const override { return RenderFeatureStage::AtmospherePost; }
            bool IsEnabled(const RenderFeatureContext& ctx) const override {
                return GetBindings(ctx) != nullptr;
            }
            void Setup(RenderFeatureContext& ctx) override { (void)ctx; }
            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                auto* bs = GetBindings(ctx);
                if (!bs) return;

                switch (phase) {
                    case RenderFrameSchedulePhase::VolumetricsFog:
                        if (bs->FroxelFogPass) {
                            AddPass(scheduler, *bs, *bs->FroxelFogPass);
                        }
                        break;
                    case RenderFrameSchedulePhase::TransparentAndRefraction:
                        if (bs->TransparentAndRefractionPass) {
                            AddPass(scheduler, *bs, *bs->TransparentAndRefractionPass);
                        }
                        break;
                    case RenderFrameSchedulePhase::ParticlesAndPost:
                        if (bs->SkyboxAndResolvePass) {
                            AddPass(scheduler, *bs, bs->SkyboxAndResolvePass->ParticlesAndResolveStage());
                        }
                        if (bs->GeometrySurfacePass) {
                            AddPass(scheduler, *bs, bs->GeometrySurfacePass->ReactiveMaskStage());
                        }
                        if (bs->PostProcessPass) {
                            AddPass(scheduler, *bs, *bs->PostProcessPass);
                        }
                        break;
                    case RenderFrameSchedulePhase::PhysicsDebugAndCapture:
                        if (bs->SkyboxAndResolvePass) {
                            AddPass(scheduler, *bs, bs->SkyboxAndResolvePass->PhysicsDebugOverlayStage());
                        }
                        break;
                    case RenderFrameSchedulePhase::Export:
                        if (bs->SkyboxAndResolvePass) {
                            AddPass(scheduler, *bs, bs->SkyboxAndResolvePass->ExportStage());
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
                const auto* bs = GetBindings(ctx);
                return bs && (bs->VFXSimulationPass || bs->VFXViewPreparePass || bs->VFXTranslucentPass);
            }
            void Setup(RenderFeatureContext& ctx) override { (void)ctx; }
            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                auto* bs = GetBindings(ctx);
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
                        break;
                    default:
                        break;
                }
            }
        };

    } // namespace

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
        registry.Register(std::make_unique<VirtualShadowFeature>());
        registry.Register(std::make_unique<VisibilityGeometryFeature>());
        registry.Register(std::make_unique<ForwardOpaqueFeature>());
        registry.Register(std::make_unique<LightingReflectionsFeature>());
        registry.Register(std::make_unique<AtmospherePostFeature>());
        registry.Register(std::make_unique<VFXFeature>());
    }

} // namespace Kite
