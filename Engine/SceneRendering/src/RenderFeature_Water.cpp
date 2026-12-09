#include <Kite/RenderFeature.hpp>
#include "RenderFeatureBuiltIns.hpp"
#include "RHISceneRendererFrameState.hpp"

#include "Passes/FroxelFogPass.hpp"
#include "Passes/SceneFrameState.hpp"
#include "Passes/WaterReflectionPass.hpp"
#include "Passes/WaterRenderPass.hpp"

#include <Kite/RayTracingASManager.hpp>
#include <Kite/ViewContext.hpp>

namespace Kite {
    namespace {
        void AddPass(RenderPassScheduler& scheduler, BlackboardSceneBindings& bs, IRenderPass& pass) {
            scheduler.AddBorrowed(pass);
            ++bs.RegisteredPassCount;
        }

        class WaterFeature final : public IRenderFeature {
        public:
            const char* GetName() const override { return "WaterFeature"; }
            RenderFeatureStage GetStage() const override { return RenderFeatureStage::Water; }

            bool IsEnabled(const RenderFeatureContext& ctx) const override {
                const auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                const auto* water = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardWater>() : nullptr;
                return bs && water && water->UseWater && bs->WaterReflectionPass && bs->WaterRenderPass;
            }

            void Setup(RenderFeatureContext& ctx) override {
                auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                const auto* base = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardBaseTargets>() : nullptr;
                const auto* atmo = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardAtmosphere>() : nullptr;
                const auto* pp = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardPostProcess>() : nullptr;
                auto* water = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardWater>() : nullptr;
                if (!bs || !base || !water || !ctx.Graph || !ctx.View || !ctx.World || !ctx.Settings) return;

                auto* fs = bs->SceneFrame;
                const auto& view = ctx.View->GetInput();
                uint32_t dummyDispatch = 0u;
                uint32_t* dispatchPtr = fs ? &fs->DispatchCount : &dummyDispatch;

                RHI::RHITexture* reflTex = bs->WaterReflectionPass->EnsureViewReflectionTarget(
                    base->ViewKey, base->Width, base->Height);
                water->WaterReflectionTex = reflTex;
                water->HasWaterReflectionTex = (reflTex && reflTex->IsValid());
                water->WaterReflectionRes = water->HasWaterReflectionTex
                    ? ctx.Graph->Import("WaterReflection", reflTex->GetNative(), false)
                    : UINT32_MAX;

                if (water->UsePlanarReflection && water->PlanarColorTex && water->PlanarColorTex->IsValid()) {
                    water->PlanarColorRes = ctx.Graph->Import("WaterPlanarColor", water->PlanarColorTex->GetNative(), true);
                } else {
                    water->PlanarColorRes = UINT32_MAX;
                }

                const bool hasAtmo = atmo && atmo->UsePhysicalAtmosphere &&
                    atmo->SkyViewLUT && atmo->SkyViewLUT->IsValid() &&
                    atmo->TransmittanceLUT && atmo->TransmittanceLUT->IsValid();

                Passes::WaterReflectionBinding reflBind{};
                reflBind.Enabled = water->UseWater && water->HasWaterReflectionTex;
                reflBind.NeedsBackdropCopy = water->NeedsBackdropCopy;
                reflBind.NeedsDepthCopy = water->BackdropNeedsDepthCopy;
                reflBind.UsePlanar = water->UsePlanarReflection && water->PlanarColorRes != UINT32_MAX;
                reflBind.UseRayQuery = water->UseWaterRTReflection &&
                    bs->RayTracingASManagerPtr && bs->RayTracingASManagerPtr->IsInitialized() &&
                    bs->RayTracingASManagerPtr->GetTLAS().IsValid();
                reflBind.HasAtmoLUT = hasAtmo;
                reflBind.ViewKey = base->ViewKey;
                reflBind.FrameIndex = ctx.View->GetFrameIndex();
                reflBind.FullWidth = base->Width;
                reflBind.FullHeight = base->Height;
                reflBind.PrimaryWaterSurfaceY = water->PrimaryWaterSurfaceY;
                reflBind.SceneColor = base->BaseSceneColorRes;
                reflBind.SceneDepth = base->SceneDepth;
                reflBind.OpaqueColor = base->OpaqueColor;
                reflBind.OpaqueDepth = base->OpaqueDepth;
                reflBind.PlanarColorRes = water->PlanarColorRes;
                reflBind.SkyViewRes = hasAtmo ? atmo->SkyViewRes : UINT32_MAX;
                reflBind.TransmittanceRes = hasAtmo ? atmo->TransmittanceRes : UINT32_MAX;
                reflBind.WaterReflectionRes = water->WaterReflectionRes;
                if (reflBind.UseRayQuery && bs->RayTracingASManagerPtr) {
                    reflBind.TLASPassName = bs->RayTracingASManagerPtr->StagePass().GetName();
                }
                reflBind.SceneTargetTexture = base->BaseSceneTargetTexture;
                reflBind.SceneDepthTexture = bs->SceneDepthTexture;
                reflBind.OpaqueSceneColor = base->OpaqueSceneColorTex;
                reflBind.OpaqueSceneDepth = base->OpaqueSceneDepthTex;
                reflBind.PlanarColorTex = water->PlanarColorTex;
                reflBind.SkyViewLUT = hasAtmo ? atmo->SkyViewLUT : nullptr;
                reflBind.TransmittanceLUT = hasAtmo ? atmo->TransmittanceLUT : nullptr;
                reflBind.WaterReflectionOutTex = reflTex;
                reflBind.ViewProjZO = bs->ViewProjZO;
                reflBind.ProjZO = bs->ProjZO;
                reflBind.PlanarReflectedViewProj = water->PlanarReflectedViewProj;
                reflBind.World = ctx.World;
                reflBind.Camera = &view.Camera;
                reflBind.Settings = ctx.Settings;
                reflBind.Lighting = fs ? &fs->Lighting.Scene : nullptr;
                reflBind.ASManager = bs->RayTracingASManagerPtr;
                reflBind.EnvCoordinator = bs->EnvCoordinator;
                reflBind.DispatchCount = dispatchPtr;
                bs->WaterReflectionPass->SetFrameInputs(std::move(reflBind));

                const glm::mat4 prevUnjitteredVP = (bs->TemporalSelection && bs->TemporalSelection->HistoryValid)
                    ? ctx.View->Temporal().GetRebasedPreviousUnjitteredViewProjection(view.ViewOriginD)
                    : bs->UnjitteredViewProjZO;

                Passes::WaterRenderBinding surfBind{};
                surfBind.Enabled = water->UseWater;
                surfBind.HasBackdrop = water->NeedsBackdropCopy;
                surfBind.HasReflection = water->HasWaterReflectionTex;
                surfBind.HasAtmoLUT = hasAtmo;
                surfBind.HasWakeMap = (water->WakeGridTex && water->WakeGridTex->IsValid() && water->WakeGridReadRes != UINT32_MAX);
                surfBind.HasFroxelFog = pp && pp->UseFog && fs && fs->FroxelIntegratedTex && fs->FroxelIntegratedTex->IsValid() &&
                    pp->FogIntegrated != UINT32_MAX;
                surfBind.DebugViewMode = 0u;
                surfBind.SceneColor = base->BaseSceneColorRes;
                surfBind.SceneDepth = base->SceneDepth;
                surfBind.OpaqueColor = base->OpaqueColor;
                surfBind.OpaqueDepth = base->OpaqueDepth;
                surfBind.WaterReflectionRes = water->WaterReflectionRes;
                surfBind.WakeGridReadRes = water->WakeGridReadRes;
                surfBind.SkyViewRes = hasAtmo ? atmo->SkyViewRes : UINT32_MAX;
                surfBind.TransmittanceRes = hasAtmo ? atmo->TransmittanceRes : UINT32_MAX;
                surfBind.FogIntegratedRes = pp ? pp->FogIntegrated : UINT32_MAX;
                surfBind.SceneTargetTexture = base->BaseSceneTargetTexture;
                surfBind.SceneTargetRTV = base->BaseSceneTargetRTV;
                surfBind.SceneDepthTexture = bs->SceneDepthTexture;
                surfBind.SceneDepthDSV = bs->SceneDepthDSV;
                surfBind.ColorFormat = base->SceneTargetFormat;
                surfBind.DepthFormat = base->DepthFormat;
                surfBind.SampleCount = base->SampleCount;
                surfBind.Width = base->Width;
                surfBind.Height = base->Height;
                surfBind.ViewportPixelRect = bs->ViewportPixelRect;
                surfBind.OpaqueSceneColor = base->OpaqueSceneColorTex;
                surfBind.OpaqueSceneDepth = base->OpaqueSceneDepthTex;
                surfBind.WaterReflectionTex = reflTex;
                surfBind.WakeGridTex = water->WakeGridTex;
                surfBind.SkyViewLUT = hasAtmo ? atmo->SkyViewLUT : nullptr;
                surfBind.TransmittanceLUT = hasAtmo ? atmo->TransmittanceLUT : nullptr;
                surfBind.FroxelIntegratedTex = fs ? fs->FroxelIntegratedTex : nullptr;
                surfBind.ViewProjZO = bs->ViewProjZO;
                surfBind.UnjitteredViewProjZO = bs->UnjitteredViewProjZO;
                surfBind.PrevUnjitteredViewProjZO = prevUnjitteredVP;
                surfBind.ProjZO = bs->ProjZO;
                surfBind.World = ctx.World;
                surfBind.Camera = &view.Camera;
                surfBind.Lighting = fs ? &fs->Lighting.Scene : nullptr;
                surfBind.DrawCallCount = bs->LastDrawCallCount;
                bs->WaterRenderPass->SetFrameInputs(std::move(surfBind));

                Passes::WaterVelocityReactiveBinding vrBind{};
                vrBind.Enabled = water->UseWater && pp && pp->UseTAA && pp->UseVelocity &&
                    pp->VelocityTex && pp->VelocityTex->IsValid() && bs->SceneDepthDSV != nullptr;
                vrBind.SceneDepth = base->SceneDepth;
                vrBind.VelocityTarget = pp ? pp->VelocityTarget : UINT32_MAX;
                vrBind.ReactiveTarget = pp ? pp->ReactiveTarget : UINT32_MAX;
                vrBind.VelocityTex = pp ? pp->VelocityTex : nullptr;
                vrBind.ReactiveTex = pp ? pp->ReactiveTex : nullptr;
                vrBind.SceneDepthDSV = bs->SceneDepthDSV;
                vrBind.DepthFormat = base->DepthFormat;
                vrBind.SampleCount = base->SampleCount;
                vrBind.Width = base->Width;
                vrBind.Height = base->Height;
                vrBind.ViewportPixelRect = bs->ViewportPixelRect;
                vrBind.DrawCallCount = bs->LastDrawCallCount;
                bs->WaterRenderPass->VelocityReactiveStage().SetFrameInputs(std::move(vrBind));
            }

            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                if (!bs || !bs->WaterReflectionPass || !bs->WaterRenderPass) return;

                switch (phase) {
                    case RenderFrameSchedulePhase::WaterSurface:
                        AddPass(scheduler, *bs, *bs->WaterReflectionPass);
                        AddPass(scheduler, *bs, *bs->WaterRenderPass);
                        break;
                    case RenderFrameSchedulePhase::WaterPostReactive:
                        AddPass(scheduler, *bs, bs->WaterRenderPass->VelocityReactiveStage());
                        break;
                    default:
                        break;
                }
            }
        };
    } // namespace

    namespace Detail {
        std::unique_ptr<IRenderFeature> CreateWaterFeature() {
            return std::make_unique<WaterFeature>();
        }
    } // namespace Detail

} // namespace Kite
