#include <Kite/RenderFeature.hpp>
#include "RenderFeatureBuiltIns.hpp"
#include "RHISceneRendererFrameState.hpp"

#include "Passes/SceneFrameState.hpp"
#include "Passes/TerrainDeformationPass.hpp"
#include "Passes/TerrainHeightfieldPass.hpp"
#include "Passes/TerrainShadowPass.hpp"
#include "Passes/VisibilityBufferScenePass.hpp"
#include "Passes/VSMClusterCull.hpp"
#include "Passes/VSMShadowRaster.hpp"

#include <Kite/RenderFrameBlackboard.hpp>
#include <Kite/ViewContext.hpp>

#include <utility>

namespace Kite {

    namespace {

        void AddPass(RenderPassScheduler& scheduler, BlackboardSceneBindings& bs, IRenderPass& pass) {
            scheduler.AddBorrowed(pass);
            ++bs.RegisteredPassCount;
        }

        class TerrainClipmapFeature final : public IRenderFeature {
        public:
            const char* GetName() const override { return "TerrainClipmapFeature"; }
            RenderFeatureStage GetStage() const override { return RenderFeatureStage::VisibilityGeometry; }

            bool IsEnabled(const RenderFeatureContext& ctx) const override {
                const auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                const auto* terrain = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardTerrainClipmap>() : nullptr;
                return bs && terrain && terrain->UseTerrainClipmap &&
                       bs->TerrainHeightfieldPass != nullptr && bs->TerrainHeightfieldPass->IsInitialized();
            }

            void Setup(RenderFeatureContext& ctx) override {
                auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                const auto* base = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardBaseTargets>() : nullptr;
                const auto* vis = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardVisibility>() : nullptr;
                const auto* water = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardWater>() : nullptr;
                auto* terrain = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardTerrainClipmap>() : nullptr;
                if (!bs || !base || !vis || !terrain || !ctx.View || !ctx.World || !bs->TerrainHeightfieldPass) {
                    return;
                }

                auto* fs = bs->SceneFrame;
                const auto& view = ctx.View->GetInput();
                uint32_t dummyDispatch = 0u;
                uint32_t* dispatchPtr = fs ? &fs->DispatchCount : &dummyDispatch;

                if (terrain->UseAsyncDeform && ctx.Graph &&
                    bs->TerrainDeformationPass && bs->TerrainDeformationPass->IsInitialized()) {
                    const glm::dvec3 viewOriginD = ctx.World->HasViewOrigin ? ctx.World->ViewOriginD : glm::dvec3(0.0);
                    const glm::vec3 camRelPos = ctx.World->HasViewOrigin
                        ? view.Camera.MakeRelativeToOrigin(viewOriginD).GetPosition()
                        : view.Camera.GetPosition();
                    const auto dfOut = bs->TerrainDeformationPass->EnsureAndPrepareViewTargets(
                        base->ViewKey, terrain->DeformResolution, viewOriginD, camRelPos,
                        static_cast<double>(terrain->DeformGridMeters), view.CameraCut);
                    if (dfOut.DeformWriteTex && dfOut.DeformWriteTex->IsValid()) {
                        terrain->HasDeformGridTex = true;
                        terrain->DeformGridTex = dfOut.DeformWriteTex;
                        terrain->DeformOriginXZ = dfOut.GridOriginRelXZ;
                        terrain->PrevDeformOriginXZ = dfOut.PrevGridOriginRelXZ;
                        terrain->DeformGridWriteRes = ctx.Graph->Import(
                            "TerrainDeformCurr", dfOut.DeformWriteTex->GetNative(), false);
                        terrain->DeformGridReadRes = terrain->DeformGridWriteRes;

                        Passes::TerrainDeformationBinding dfBind{};
                        dfBind.Enabled = true;
                        dfBind.AllowAsyncCompute = terrain->ActiveAsyncCompute;
                        dfBind.CameraCut = view.CameraCut;
                        dfBind.ViewKey = base->ViewKey;
                        dfBind.Resolution = dfOut.Resolution;
                        dfBind.GridWorldSpan = dfOut.GridWorldSpan;
                        dfBind.GridOriginRelXZ = dfOut.GridOriginRelXZ;
                        dfBind.ScrollDeltaTexelsX = dfOut.ScrollDeltaTexelsX;
                        dfBind.ScrollDeltaTexelsZ = dfOut.ScrollDeltaTexelsZ;
                        dfBind.ResetGrid = dfOut.ResetGrid;
                        dfBind.ActiveStampCountOut = &terrain->ActiveStampCount;
                        if (dfOut.HasPrevGrid && dfOut.DeformPrevReadTex && dfOut.DeformPrevReadTex->IsValid()) {
                            dfBind.DeformReadRes = ctx.Graph->Import(
                                "TerrainDeformPrev", dfOut.DeformPrevReadTex->GetNative(), true);
                        }
                        dfBind.DeformWriteRes = terrain->DeformGridWriteRes;
                        dfBind.PreparedTargets = dfOut;
                        dfBind.World = ctx.World;
                        dfBind.DispatchCount = dispatchPtr;
                        bs->TerrainDeformationPass->SetFrameInputs(std::move(dfBind));
                    }
                }

                Passes::TerrainHeightfieldBinding thBind{};
                thBind.Enabled = terrain->UseTerrainClipmap;
                thBind.UseVisibilityBuffer = vis->UseVisibilityBuffer;
                thBind.ReverseWinding = base->ReverseWinding;
                thBind.World = ctx.World;
                thBind.DebugViewMode = terrain->DebugViewMode;
                thBind.StagingRingUtilization = terrain->StagingRingUtilization;
                thBind.Width = base->Width;
                thBind.Height = base->Height;
                thBind.ViewportPixelRect = bs->ViewportPixelRect;
                thBind.ColorFormat = base->SceneTargetFormat;
                thBind.VisFormat = nri::Format::R32_UINT;
                thBind.DepthFormat = base->DepthFormat;
                thBind.SampleCount = base->SampleCount;
                thBind.SceneDepth = base->SceneDepth;
                thBind.SceneDepthTexture = bs->SceneDepthTexture;
                thBind.SceneDepthDSV = bs->SceneDepthDSV;
                thBind.SceneDepthWrapper = base->SceneDepthWrapper;
                thBind.SceneColor = base->ForwardOutSlot.Res;
                thBind.SceneTargetTexture = base->ForwardOutSlot.Native;
                thBind.SceneTargetRTV = base->ForwardOutSlot.RTV;
                thBind.ViewProjZO = bs->ViewProjZO;
                thBind.UnjitteredViewProjZO = bs->UnjitteredViewProjZO;
                thBind.PrevUnjitteredViewProjZO = (bs->TemporalSelection && bs->TemporalSelection->HistoryValid)
                    ? ctx.View->Temporal().GetRebasedPreviousUnjitteredViewProjection(view.ViewOriginD)
                    : bs->UnjitteredViewProjZO;
                thBind.SceneTimeSeconds = ctx.World->SceneTime;
                if (water && water->UseWater) {
                    thBind.HasWaterWetness = true;
                    thBind.WetnessWaterY = water->PrimaryWaterSurfaceY;
                    thBind.WetnessBandHeight = (std::max)(0.05f, water->PrimaryWaterWetnessHeight);
                } else {
                    for (const auto& wb : ctx.World->WaterBodies) {
                        if ((wb.Flags & RenderWaterFlags::Visible) != 0u) {
                            thBind.HasWaterWetness = true;
                            thBind.WetnessWaterY = wb.Position.y;
                            thBind.WetnessBandHeight = (std::max)(
                                0.05f, (wb.ShorelineWetnessHeight > 0.0f) ? wb.ShorelineWetnessHeight : 0.45f);
                            break;
                        }
                    }
                }
                thBind.HasDeformGrid = terrain->HasDeformGridTex && terrain->DeformGridTex && terrain->DeformGridTex->IsValid();
                thBind.DeformGridTex = terrain->DeformGridTex;
                thBind.DeformGridRes = terrain->DeformGridReadRes;
                thBind.DeformOriginRelXZ = terrain->DeformOriginXZ;
                thBind.DeformSpanMeters = terrain->DeformGridMeters;
                thBind.DispatchCount = fs ? &fs->DispatchCount : nullptr;
                thBind.DrawCallCount = bs->LastDrawCallCount;

                if (thBind.UseVisibilityBuffer && bs->VisBinding && bs->VisibilityBufferScenePass) {
                    auto* viewVis = bs->VisibilityBufferScenePass->EnsureViewResources(
                        base->ViewKey, base->Width, base->Height, base->DeviceEpoch);
                    if (viewVis && viewVis->IsValidFor(base->Width, base->Height, base->DeviceEpoch)) {
                        const auto* vb = bs->VisBinding;
                        thBind.VisBufferTarget = vb->VisBufferTarget;
                        thBind.VisBufferWrapper = &viewVis->VisBuffer;
                        thBind.VisTargetTexture = viewVis->VisBuffer.GetNative();
                        thBind.VisTargetRTV = viewVis->VisBuffer.GetRTV();
                        for (size_t gi = 0u; gi < 4u; ++gi) {
                            thBind.GBufferRes[gi] = vb->GBufferRes[gi];
                            thBind.GBufferTex[gi] = (vis->VisGBufferTex[gi] && vis->VisGBufferTex[gi]->IsValid())
                                ? vis->VisGBufferTex[gi]
                                : &viewVis->FallbackGBuffer[gi];
                        }
                        const uint32_t currSlot = viewVis->CorrespondenceSlot & 1u;
                        const uint32_t prevSlot = currSlot ^ 1u;
                        thBind.WriteReceiverOutputs = vb->Enabled;
                        thBind.ReceiverNormal = vb->ReceiverNormal;
                        thBind.ReceiverNormalTex = &viewVis->ReceiverNormal;
                        thBind.ReceiverMaterial = vb->ReceiverMaterial;
                        thBind.ReceiverMaterialTex = &viewVis->ReceiverMaterial;
                        thBind.ReceiverMotionValidity = vb->ReceiverMotionValidity;
                        thBind.ReceiverMotionTex = &viewVis->ReceiverMotionValidity;
                        thBind.CurrCorrespondence = vb->CurrCorrespondence;
                        thBind.CurrCorrTex = &viewVis->Correspondence[currSlot];
                        thBind.HasPrevCorrespondence =
                            viewVis->HasPrevCorrespondence && (vb->PrevCorrespondence != vb->CurrCorrespondence);
                        thBind.PrevCorrespondence = thBind.HasPrevCorrespondence ? vb->PrevCorrespondence : UINT32_MAX;
                        thBind.PrevCorrTex = thBind.HasPrevCorrespondence ? &viewVis->Correspondence[prevSlot] : nullptr;
                        thBind.VisAfterPasses = {
                            (vb->EnableSWRasterAndDepthExport && bs->SceneDepthDSV != nullptr)
                                ? "VisBufferDepthExport"
                                : "VisBufferRaster"
                        };
                    } else {
                        thBind.UseVisibilityBuffer = false;
                    }
                }
                thBind.ForwardAfterPasses = { "OpaqueAndSky" };
                bs->TerrainHeightfieldPass->SetFrameInputs(std::move(thBind));

                if (bs->TerrainShadowPass && bs->TerrainShadowPass->IsInitialized()) {
                    Passes::TerrainShadowBinding shBind{};
                    shBind.Enabled = terrain->UseTerrainClipmap && (terrain->UpdateVSMShadows || terrain->EnableRTProxy);
                    shBind.EnableVSMShadow = terrain->UpdateVSMShadows;
                    shBind.EnableRTProxy = terrain->EnableRTProxy;
                    shBind.World = ctx.World;
                    shBind.VSMManager = bs->ActiveVSMManager;
                    shBind.HasDeformGrid = terrain->HasDeformGridTex && terrain->DeformGridTex && terrain->DeformGridTex->IsValid();
                    shBind.DeformGridTex = terrain->DeformGridTex;
                    shBind.DeformGridRes = terrain->DeformGridReadRes;
                    shBind.DeformOriginRelXZ = terrain->DeformOriginXZ;
                    shBind.DeformSpanMeters = terrain->DeformGridMeters;
                    shBind.MaxRaySteps = 8u;
                    const bool shadowRasterActive =
                        bs->VSMShadowRaster && bs->VSMShadowRaster->IsRasterReady() &&
                        bs->VSMClusterCull && bs->VSMClusterCull->IsComputeReady();
                    shBind.VSMAfterPasses = { shadowRasterActive ? "VSMShadowRaster" : "VSMDirtyPyramid" };
                    shBind.DispatchCount = fs ? &fs->DispatchCount : nullptr;
                    bs->TerrainShadowPass->SetFrameInputs(std::move(shBind));
                }
            }

            void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                     RenderFeatureContext& ctx,
                                     RenderPassScheduler& scheduler) override {
                auto* bs = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardSceneBindings>() : nullptr;
                const auto* vis = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardVisibility>() : nullptr;
                const auto* terrain = ctx.Blackboard ? ctx.Blackboard->Find<BlackboardTerrainClipmap>() : nullptr;
                if (!bs || !vis || !terrain || !terrain->UseTerrainClipmap) {
                    return;
                }

                switch (phase) {
                    case RenderFrameSchedulePhase::WaterSimulation:
                        if (terrain->UseAsyncDeform && bs->TerrainDeformationPass && bs->TerrainDeformationPass->IsInitialized()) {
                            AddPass(scheduler, *bs, *bs->TerrainDeformationPass);
                        }
                        break;
                    case RenderFrameSchedulePhase::VisibilityAndSkinning:
                        if (terrain->EnableRTProxy && bs->TerrainShadowPass && bs->TerrainShadowPass->IsInitialized()) {
                            AddPass(scheduler, *bs, bs->TerrainShadowPass->RTProxyStage());
                        }
                        break;
                    case RenderFrameSchedulePhase::VirtualShadow:
                        if (terrain->UpdateVSMShadows && bs->TerrainShadowPass && bs->TerrainShadowPass->IsInitialized()) {
                            AddPass(scheduler, *bs, bs->TerrainShadowPass->VSMStage());
                        }
                        break;
                    default:
                        break;
                }
            }
        };

    } // namespace

    namespace Detail {
        std::unique_ptr<IRenderFeature> CreateTerrainClipmapFeature() {
            return std::make_unique<TerrainClipmapFeature>();
        }
    } // namespace Detail

} // namespace Kite
