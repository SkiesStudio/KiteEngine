#include <Kite/RenderFeature.hpp>
#include "RenderFeatureBuiltIns.hpp"
#include "RHISceneRendererFrameState.hpp"

#include "Passes/FroxelFogPass.hpp"
#include "Passes/SceneFrameState.hpp"
#include "Passes/UnderwaterPass.hpp"
#include "Passes/WaterCausticsPass.hpp"
#include "Passes/WaterReflectionPass.hpp"
#include "Passes/WaterRenderPass.hpp"
#include "Passes/WaterSimulationPass.hpp"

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

                const RenderWaterBody* primaryBody = nullptr;
                for (const auto& wb : ctx.World->WaterBodies) {
                    if ((wb.Flags & RenderWaterFlags::Visible) != 0u) {
                        primaryBody = &wb;
                        break;
                    }
                }
                const RenderWaterBody defaultBody{};
                const RenderWaterBody& pBody = primaryBody ? *primaryBody : defaultBody;

                const glm::dvec3 viewOriginD = ctx.World->HasViewOrigin ? ctx.World->ViewOriginD : glm::dvec3(0.0);
                const glm::vec3 camRelPos = ctx.World->HasViewOrigin
                    ? view.Camera.MakeRelativeToOrigin(viewOriginD).GetPosition()
                    : view.Camera.GetPosition();
                const glm::vec2 windXZ = (ctx.World->Wind.Enabled != 0u)
                    ? glm::vec2(ctx.World->Wind.GlobalDirAndSpeed.x, ctx.World->Wind.GlobalDirAndSpeed.z) *
                        ctx.World->Wind.GlobalDirAndSpeed.w
                    : glm::vec2(2.0f, 1.5f);

                // 1. Wave 2 AsyncCompute FFT Ocean + Rolling 512x512 SWE Shallow-Water Wake Grid
                Passes::WaterSimulationFrameOutput simOut{};
                if (bs->WaterSimulationPass && bs->WaterSimulationPass->IsInitialized() &&
                    (water->UseFFT || water->UseWakeSim)) {
                    simOut = bs->WaterSimulationPass->EnsureAndPrepareViewTargets(
                        base->ViewKey,
                        water->FFTResolution,
                        water->WakeGridResolution,
                        viewOriginD,
                        camRelPos,
                        static_cast<double>(water->WakeCoverageMeters),
                        view.CameraCut,
                        water->UseFFT,
                        water->UseWakeSim);

                    Passes::WaterSimulationBinding simBind{};
                    simBind.RunFFT = water->UseFFT && simOut.FFTDisplacementTex && simOut.FFTNormalJacobianTex;
                    simBind.RunWake = water->UseWakeSim && simOut.WakeWriteTex;
                    simBind.Enabled = simBind.RunFFT || simBind.RunWake;
                    simBind.AllowAsyncCompute = water->ActiveAsyncCompute;
                    simBind.CameraCut = view.CameraCut;
                    simBind.ViewKey = base->ViewKey;
                    simBind.FFTResolution = water->FFTResolution;
                    simBind.WakeResolution = water->WakeGridResolution;
                    simBind.DeltaTime = view.DeltaTime > 0.0f ? view.DeltaTime : 0.016f;
                    simBind.SimTime = ctx.World->SceneTime;
                    simBind.PrimaryWaterSurfaceY = pBody.Position.y;
                    simBind.PrimarySwellAmp = pBody.SwellAmplitude;
                    simBind.PrimarySwellWavelength = pBody.SwellWavelength;
                    simBind.PrimaryChoppiness = pBody.Choppiness;
                    simBind.WakeWorldSpanMeters = simOut.WakeGridWorldSpan;
                    simBind.WindXZ = windXZ;
                    simBind.PreparedTargets = simOut;
                    simBind.World = ctx.World;
                    simBind.DispatchCount = dispatchPtr;

                    if (simBind.RunFFT) {
                        water->FFTDisplacementTex = simOut.FFTDisplacementTex;
                        water->FFTNormalJacobianTex = simOut.FFTNormalJacobianTex;
                        water->FFTDisplacementRes = ctx.Graph->Import(
                            "WaterFFTDisp", simOut.FFTDisplacementTex->GetNative(), false);
                        water->FFTNormalJacobianRes = ctx.Graph->Import(
                            "WaterFFTNorm", simOut.FFTNormalJacobianTex->GetNative(), false);
                        simBind.FFTDisplacementRes = water->FFTDisplacementRes;
                        simBind.FFTNormalJacobianRes = water->FFTNormalJacobianRes;
                    }
                    if (simBind.RunWake) {
                        water->WakeGridTex = simOut.WakeWriteTex;
                        if (simOut.HasPrevWake && simOut.WakePrevReadTex) {
                            simBind.WakeReadRes = ctx.Graph->Import(
                                "WaterWakePrev", simOut.WakePrevReadTex->GetNative(), true);
                        }
                        water->WakeGridWriteRes = ctx.Graph->Import(
                            "WaterWakeCurr", simOut.WakeWriteTex->GetNative(), false);
                        water->WakeGridReadRes = water->WakeGridWriteRes;
                        simBind.WakeWriteRes = water->WakeGridWriteRes;
                    }
                    bs->WaterSimulationPass->SetFrameInputs(std::move(simBind));
                }

                // 2. Submerged Sun Caustics Pass (before WaterBackdropCopy so refractions see caustics)
                if (bs->WaterCausticsPass && bs->WaterCausticsPass->IsInitialized()) {
                    Passes::WaterCausticsBinding causticsBind{};
                    causticsBind.Enabled = water->UseCaustics && water->NeedsBackdropCopy && base->OpaqueDepth != UINT32_MAX;
                    causticsBind.NeedsDepthCopy = water->CausticsNeedsDepthCopy;
                    causticsBind.SceneColor = base->BaseSceneColorRes;
                    causticsBind.SceneDepth = base->SceneDepth;
                    causticsBind.OpaqueDepth = base->OpaqueDepth;
                    causticsBind.SceneTargetRTV = base->BaseSceneTargetRTV;
                    causticsBind.SceneDepthTexture = bs->SceneDepthTexture;
                    causticsBind.OpaqueSceneDepth = base->OpaqueSceneDepthTex;
                    causticsBind.ColorFormat = base->SceneTargetFormat;
                    causticsBind.Width = base->Width;
                    causticsBind.Height = base->Height;
                    causticsBind.ViewportPixelRect = bs->ViewportPixelRect;
                    causticsBind.PrimaryWaterSurfaceY = water->PrimaryWaterSurfaceY;
                    causticsBind.CausticsIntensity = pBody.CausticsIntensity;
                    causticsBind.Turbidity = water->PrimaryWaterTurbidity;
                    causticsBind.WaveAmp = water->PrimaryWaterSwellAmp;
                    causticsBind.AbsorptionRGB = water->PrimaryAbsorptionRGB;
                    causticsBind.ViewProjZO = bs->ViewProjZO;
                    causticsBind.World = ctx.World;
                    causticsBind.Lighting = fs ? &fs->Lighting.Scene : nullptr;
                    causticsBind.DrawCallCount = bs->LastDrawCallCount;
                    bs->WaterCausticsPass->SetFrameInputs(std::move(causticsBind));
                }

                // 3. Wave 1 Backdrop Copy + Water Reflection Pass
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

                // 4. Water Surface Pass + Velocity/TAA Reactive
                const glm::mat4 prevUnjitteredVP = (bs->TemporalSelection && bs->TemporalSelection->HistoryValid)
                    ? ctx.View->Temporal().GetRebasedPreviousUnjitteredViewProjection(view.ViewOriginD)
                    : bs->UnjitteredViewProjZO;

                Passes::WaterRenderBinding surfBind{};
                surfBind.Enabled = water->UseWater;
                surfBind.HasBackdrop = water->NeedsBackdropCopy;
                surfBind.HasReflection = water->HasWaterReflectionTex;
                surfBind.HasAtmoLUT = hasAtmo;
                surfBind.HasWakeMap = (water->WakeGridTex && water->WakeGridTex->IsValid() && water->WakeGridReadRes != UINT32_MAX);
                surfBind.HasFFT = (water->FFTDisplacementTex && water->FFTDisplacementTex->IsValid() &&
                    water->FFTNormalJacobianTex && water->FFTNormalJacobianTex->IsValid() &&
                    water->FFTDisplacementRes != UINT32_MAX && water->FFTNormalJacobianRes != UINT32_MAX);
                surfBind.HasCaustics = water->UseCaustics;
                surfBind.HasFroxelFog = pp && pp->UseFog && fs && fs->FroxelIntegratedTex && fs->FroxelIntegratedTex->IsValid() &&
                    pp->FogIntegrated != UINT32_MAX;
                surfBind.DebugViewMode = ctx.Settings ? static_cast<uint32_t>(ctx.Settings->WaterDebugView) : 0u;
                surfBind.SceneColor = base->BaseSceneColorRes;
                surfBind.SceneDepth = base->SceneDepth;
                surfBind.OpaqueColor = base->OpaqueColor;
                surfBind.OpaqueDepth = base->OpaqueDepth;
                surfBind.WaterReflectionRes = water->WaterReflectionRes;
                surfBind.WakeGridReadRes = water->WakeGridReadRes;
                surfBind.FFTDisplacementRes = water->FFTDisplacementRes;
                surfBind.FFTNormalJacobianRes = water->FFTNormalJacobianRes;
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
                surfBind.FFTDisplacementTex = water->FFTDisplacementTex;
                surfBind.FFTNormalJacobianTex = water->FFTNormalJacobianTex;
                surfBind.WakeGridOriginRelXZ = simOut.WakeGridOriginRelXZ;
                surfBind.WakeGridWorldSpan = simOut.WakeGridWorldSpan;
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

                // 5. Wave 2 Underwater Split-Line / Absorption / God-Ray / Snell's Window Pass
                if (bs->UnderwaterPass && bs->UnderwaterPass->IsInitialized()) {
                    Passes::UnderwaterBinding uwBind{};
                    uwBind.Enabled = water->UseUnderwater && water->NeedsBackdropCopy &&
                        base->OpaqueColor != UINT32_MAX && base->OpaqueSceneColorTex != nullptr;
                    uwBind.HasOpaqueDepth = base->OpaqueDepth != UINT32_MAX && base->OpaqueSceneDepthTex != nullptr;
                    uwBind.HasFFT = (water->FFTDisplacementTex && water->FFTDisplacementTex->IsValid() &&
                        water->FFTDisplacementRes != UINT32_MAX);
                    uwBind.HasSkyLUT = hasAtmo;
                    uwBind.DebugViewMode = ctx.Settings ? static_cast<uint32_t>(ctx.Settings->WaterDebugView) : 0u;
                    uwBind.SceneColor = base->BaseSceneColorRes;
                    uwBind.OpaqueColor = base->OpaqueColor;
                    uwBind.OpaqueDepth = base->OpaqueDepth;
                    uwBind.FFTDisplacementRes = water->FFTDisplacementRes;
                    uwBind.SkyViewRes = hasAtmo ? atmo->SkyViewRes : UINT32_MAX;
                    uwBind.SceneTargetTexture = base->BaseSceneTargetTexture;
                    uwBind.SceneTargetRTV = base->BaseSceneTargetRTV;
                    uwBind.ColorFormat = base->SceneTargetFormat;
                    uwBind.Width = base->Width;
                    uwBind.Height = base->Height;
                    uwBind.ViewportPixelRect = bs->ViewportPixelRect;
                    uwBind.OpaqueSceneColor = base->OpaqueSceneColorTex;
                    uwBind.OpaqueSceneDepth = base->OpaqueSceneDepthTex;
                    uwBind.FFTDisplacementTex = water->FFTDisplacementTex;
                    uwBind.SkyViewLUT = hasAtmo ? atmo->SkyViewLUT : nullptr;
                    uwBind.ViewProjZO = bs->ViewProjZO;
                    uwBind.World = ctx.World;
                    uwBind.Camera = &view.Camera;
                    uwBind.Lighting = fs ? &fs->Lighting.Scene : nullptr;
                    uwBind.DrawCallCount = bs->LastDrawCallCount;
                    bs->UnderwaterPass->SetFrameInputs(std::move(uwBind));
                }
            }

            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                if (!bs || !bs->WaterReflectionPass || !bs->WaterRenderPass) return;

                switch (phase) {
                    case RenderFrameSchedulePhase::WaterSimulation:
                        if (bs->WaterSimulationPass) {
                            AddPass(scheduler, *bs, *bs->WaterSimulationPass);
                        }
                        break;
                    case RenderFrameSchedulePhase::WaterSurface:
                        if (bs->WaterCausticsPass) {
                            AddPass(scheduler, *bs, *bs->WaterCausticsPass);
                        }
                        AddPass(scheduler, *bs, *bs->WaterReflectionPass);
                        AddPass(scheduler, *bs, *bs->WaterRenderPass);
                        break;
                    case RenderFrameSchedulePhase::WaterPostReactive:
                        AddPass(scheduler, *bs, bs->WaterRenderPass->VelocityReactiveStage());
                        if (bs->UnderwaterPass) {
                            AddPass(scheduler, *bs, *bs->UnderwaterPass);
                        }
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
