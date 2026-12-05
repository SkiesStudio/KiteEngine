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

        RHISceneRendererFeatureFrameState* GetState(const RenderFeatureContext& ctx) {
            return static_cast<RHISceneRendererFeatureFrameState*>(ctx.FrameState);
        }

        void AddPass(RenderPassScheduler& scheduler, RHISceneRendererFeatureFrameState& fs, IRenderPass& pass) {
            scheduler.AddBorrowed(pass);
            ++fs.RegisteredPassCount;
        }

        class VirtualShadowFeature final : public IRenderFeature {
        public:
            const char* GetName() const override { return "VirtualShadowFeature"; }
            RenderFeatureStage GetStage() const override { return RenderFeatureStage::Shadow; }
            bool IsEnabled(const RenderFeatureContext& ctx) const override {
                const auto* fs = GetState(ctx);
                return fs && fs->UseVSM && fs->VSMRenderPass != nullptr;
            }
            void Setup(RenderFeatureContext& ctx) override { (void)ctx; }
            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                if (phase != RenderFrameSchedulePhase::VirtualShadow) return;
                auto* fs = GetState(ctx);
                if (!fs || !fs->UseVSM || !fs->VSMRenderPass) return;
                AddPass(scheduler, *fs, fs->VSMRenderPass->MarkPagesStage());
                AddPass(scheduler, *fs, fs->VSMRenderPass->DirtyPyramidStage());
                if (fs->VSMClusterCull && fs->VSMClusterCull->IsComputeReady()) {
                    AddPass(scheduler, *fs, fs->VSMClusterCull->StagePass());
                    if (fs->VSMShadowRaster && fs->VSMShadowRaster->IsRasterReady()) {
                        AddPass(scheduler, *fs, fs->VSMShadowRaster->StagePass());
                    }
                }
            }
        };

        class VisibilityGeometryFeature final : public IRenderFeature {
        public:
            const char* GetName() const override { return "VisibilityGeometryFeature"; }
            RenderFeatureStage GetStage() const override { return RenderFeatureStage::VisibilityGeometry; }
            bool IsEnabled(const RenderFeatureContext& ctx) const override {
                const auto* fs = GetState(ctx);
                return fs != nullptr;
            }
            void Setup(RenderFeatureContext& ctx) override { (void)ctx; }
            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                auto* fs = GetState(ctx);
                if (!fs) return;

                if (phase == RenderFrameSchedulePhase::VisibilityAndSkinning) {
                    if (fs->ComputeSkinningArenaPtr && fs->ComputeSkinningArenaPtr->HasActiveDispatches()) {
                        AddPass(scheduler, *fs, fs->ComputeSkinningArenaPtr->StagePass());
                    }
                    if (fs->UseVisibilityBuffer && fs->VisibilityBufferScenePass) {
                        AddPass(scheduler, *fs, fs->VisibilityBufferScenePass->DAGSelectStage());
                        AddPass(scheduler, *fs, fs->VisibilityBufferScenePass->Phase1CullStage());
                        AddPass(scheduler, *fs, fs->VisibilityBufferScenePass->RasterStage());
                        AddPass(scheduler, *fs, fs->VisibilityBufferScenePass->HiZMaxStage());
                        AddPass(scheduler, *fs, fs->VisibilityBufferScenePass->Phase2RetestStage());
                        AddPass(scheduler, *fs, fs->VisibilityBufferScenePass->Phase2RasterStage());
                        AddPass(scheduler, *fs, fs->VisibilityBufferScenePass->SWRasterStage());
                        AddPass(scheduler, *fs, fs->VisibilityBufferScenePass->DepthExportStage());
                        if (fs->UseDecals) {
                            AddPass(scheduler, *fs, fs->VisibilityBufferScenePass->Stage1ExtractStage());
                        }
                    }
                    return;
                }

                if (phase == RenderFrameSchedulePhase::DecalAndForwardDepthPrepass) {
                    if (fs->UseDecals) {
                        if (fs->DecalBufferPass) {
                            AddPass(scheduler, *fs, fs->DecalBufferPass->TileCullStage());
                            AddPass(scheduler, *fs, fs->DecalBufferPass->ProjectStage());
                        }
                    } else if (fs->NeedDecalZeroClear && fs->DecalBufferPass) {
                        AddPass(scheduler, *fs, fs->DecalBufferPass->ClearCorrespondenceStage());
                    }
                    return;
                }

                if (phase == RenderFrameSchedulePhase::VisibilityResolve) {
                    if (fs->UseVisibilityBuffer && fs->VisibilityBufferScenePass) {
                        AddPass(scheduler, *fs, fs->VisibilityBufferScenePass->BinClassifyStage());
                        if (fs->VisibilityBufferScenePass->IsTwoStageResolveAvailable()) {
                            AddPass(scheduler, *fs, fs->VisibilityBufferScenePass->MaterialEvaluateStage());
                            AddPass(scheduler, *fs, fs->VisibilityBufferScenePass->DeferredLightingStage());
                        } else {
                            AddPass(scheduler, *fs, fs->VisibilityBufferScenePass->ResolveStage());
                        }
                        AddPass(scheduler, *fs, fs->VisibilityBufferScenePass->CompositeStage());
                    }
                    return;
                }

                if (phase == RenderFrameSchedulePhase::NaniteVisualize) {
                    if (fs->UseVisibilityBuffer && fs->VisibilityBufferScenePass && fs->EnableNaniteVisualize) {
                        AddPass(scheduler, *fs, fs->VisibilityBufferScenePass->NaniteVisualizeStage());
                    }
                }
            }
        };

        class ForwardOpaqueFeature final : public IRenderFeature {
        public:
            const char* GetName() const override { return "ForwardOpaqueFeature"; }
            RenderFeatureStage GetStage() const override { return RenderFeatureStage::ForwardOpaque; }
            bool IsEnabled(const RenderFeatureContext& ctx) const override {
                const auto* fs = GetState(ctx);
                return fs && fs->ForwardOpaquePass != nullptr;
            }
            void Setup(RenderFeatureContext& ctx) override { (void)ctx; }
            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                auto* fs = GetState(ctx);
                if (!fs || !fs->ForwardOpaquePass) return;

                switch (phase) {
                    case RenderFrameSchedulePhase::EarlyLightingCull:
                        AddPass(scheduler, *fs, fs->ForwardOpaquePass->LightingAndShadowsStage());
                        if (fs->ClusterLightCullPass) {
                            AddPass(scheduler, *fs, *fs->ClusterLightCullPass);
                        }
                        break;
                    case RenderFrameSchedulePhase::CameraIndirectAndPreOpaque:
                        AddPass(scheduler, *fs, fs->ForwardOpaquePass->CameraIndirectCullStage());
                        if (fs->UseDecals) {
                            AddPass(scheduler, *fs, fs->ForwardOpaquePass->PreOpaqueStage());
                        } else if (fs->UseForwardDepthPrepass) {
                            AddPass(scheduler, *fs, fs->ForwardOpaquePass->ForwardDepthPrepassStage());
                        }
                        break;
                    case RenderFrameSchedulePhase::OpaqueForward:
                        AddPass(scheduler, *fs, *fs->ForwardOpaquePass);
                        break;
                    case RenderFrameSchedulePhase::PostOpaqueSurfaceNormal:
                        if (!fs->UseSurfaceNormalPrepass && fs->GeometrySurfacePass) {
                            AddPass(scheduler, *fs, fs->GeometrySurfacePass->SurfaceNormalStage());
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
                return GetState(ctx) != nullptr;
            }
            void Setup(RenderFeatureContext& ctx) override { (void)ctx; }
            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                auto* fs = GetState(ctx);
                if (!fs) return;

                switch (phase) {
                    case RenderFrameSchedulePhase::PrePassAOAndGI:
                        if (!fs->UseDecals) {
                            if (fs->UseGTAO && fs->GeometrySurfacePass) {
                                AddPass(scheduler, *fs, fs->GeometrySurfacePass->SurfaceNormalStage());
                            }
                            if (fs->GTAOPass) {
                                AddPass(scheduler, *fs, *fs->GTAOPass);
                            }
                        }
                        if (fs->DDGIPass) {
                            AddPass(scheduler, *fs, *fs->DDGIPass);
                        }
                        break;
                    case RenderFrameSchedulePhase::CameraIndirectAndPreOpaque:
                        if (fs->UseDecals && fs->GTAOPass) {
                            AddPass(scheduler, *fs, *fs->GTAOPass);
                        }
                        break;
                    case RenderFrameSchedulePhase::LightingAndReflections:
                        if (fs->GeometrySurfacePass) {
                            AddPass(scheduler, *fs, fs->GeometrySurfacePass->MotionVectorsStage());
                            if (fs->UseVelocity && fs->UseVisibilityBuffer && fs->VisibilityBufferScenePass) {
                                AddPass(scheduler, *fs, fs->GeometrySurfacePass->MotionVectorsVisCompositeStage());
                            }
                        }
                        if (fs->SubsurfaceScatteringPass) {
                            AddPass(scheduler, *fs, *fs->SubsurfaceScatteringPass);
                        }
                        if (fs->SSRPass) {
                            AddPass(scheduler, *fs, *fs->SSRPass);
                        }
                        if (fs->PlanarReflectionPass) {
                            AddPass(scheduler, *fs, *fs->PlanarReflectionPass);
                        }
                        break;
                    case RenderFrameSchedulePhase::PhysicsDebugAndCapture:
                        if (fs->ReflectionCapturePass) {
                            AddPass(scheduler, *fs, *fs->ReflectionCapturePass);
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
                return GetState(ctx) != nullptr;
            }
            void Setup(RenderFeatureContext& ctx) override { (void)ctx; }
            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                auto* fs = GetState(ctx);
                if (!fs) return;

                switch (phase) {
                    case RenderFrameSchedulePhase::VolumetricsFog:
                        if (fs->FroxelFogPass) {
                            AddPass(scheduler, *fs, *fs->FroxelFogPass);
                        }
                        break;
                    case RenderFrameSchedulePhase::TransparentAndRefraction:
                        if (fs->TransparentAndRefractionPass) {
                            AddPass(scheduler, *fs, *fs->TransparentAndRefractionPass);
                        }
                        break;
                    case RenderFrameSchedulePhase::ParticlesAndPost:
                        if (fs->SkyboxAndResolvePass) {
                            AddPass(scheduler, *fs, fs->SkyboxAndResolvePass->ParticlesAndResolveStage());
                        }
                        if (fs->GeometrySurfacePass) {
                            AddPass(scheduler, *fs, fs->GeometrySurfacePass->ReactiveMaskStage());
                        }
                        if (fs->PostProcessPass) {
                            AddPass(scheduler, *fs, *fs->PostProcessPass);
                        }
                        break;
                    case RenderFrameSchedulePhase::PhysicsDebugAndCapture:
                        if (fs->SkyboxAndResolvePass) {
                            AddPass(scheduler, *fs, fs->SkyboxAndResolvePass->PhysicsDebugOverlayStage());
                        }
                        break;
                    case RenderFrameSchedulePhase::Export:
                        if (fs->SkyboxAndResolvePass) {
                            AddPass(scheduler, *fs, fs->SkyboxAndResolvePass->ExportStage());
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
                const auto* fs = GetState(ctx);
                return fs && (fs->VFXSimulationPass || fs->VFXViewPreparePass || fs->VFXTranslucentPass);
            }
            void Setup(RenderFeatureContext& ctx) override { (void)ctx; }
            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                auto* fs = GetState(ctx);
                if (!fs) return;

                switch (phase) {
                    case RenderFrameSchedulePhase::EarlyVFXCompute:
                        if (fs->VFXSimulationPass) {
                            AddPass(scheduler, *fs, *fs->VFXSimulationPass);
                        }
                        if (fs->VFXViewPreparePass) {
                            AddPass(scheduler, *fs, *fs->VFXViewPreparePass);
                        }
                        break;
                    case RenderFrameSchedulePhase::PreTransparentVFX:
                        if (fs->VFXTranslucentPass) {
                            AddPass(scheduler, *fs, fs->VFXTranslucentPass->PreTransparentStage());
                        }
                        break;
                    case RenderFrameSchedulePhase::PostTransparentVFX:
                        if (fs->VFXTranslucentPass) {
                            AddPass(scheduler, *fs, fs->VFXTranslucentPass->PostTransparentStage());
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
