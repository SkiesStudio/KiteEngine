#include "RHISceneRendererPasses.hpp"
#include "RHISceneRendererFrameState.hpp"
#include "Passes/CaptureCoordinator.hpp"
#include "Passes/ClusterLightCullPass.hpp"
#include "Passes/DecalBufferPass.hpp"
#include "Passes/VSMRenderPass.hpp"
#include "Passes/VSMClusterCull.hpp"
#include "Passes/VSMShadowRaster.hpp"
#include "Passes/DDGIPass.hpp"
#include "Passes/EnvironmentCoordinator.hpp"
#include "Passes/ForwardOpaquePass.hpp"
#include "Passes/FroxelFogPass.hpp"
#include "Passes/GTAOPass.hpp"
#include "Passes/GeometrySurfacePass.hpp"
#include "Passes/HiZGenerationPass.hpp"
#include "Passes/PlanarReflectionPass.hpp"
#include "Passes/PostProcessPass.hpp"
#include "Passes/ReflectionCapturePass.hpp"
#include "Passes/SceneDrawListBuilder.hpp"
#include "Passes/SceneFrameState.hpp"
#include "Passes/ScreenSpaceReflectionPass.hpp"
#include "Passes/ShadowPass.hpp"
#include "Passes/SkyboxAndResolvePass.hpp"
#include "Passes/SubsurfaceScatteringPass.hpp"
#include "Passes/TransparentAndRefractionPass.hpp"
#include "Passes/VisibilityBufferScenePass.hpp"
#include "Passes/VFXSimulationPass.hpp"
#include "Passes/VFXViewPreparePass.hpp"
#include "Passes/VFXTranslucentPass.hpp"
#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/DecalData.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RHIPhysicsDebugRenderer.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/SceneLighting.hpp>
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>

namespace Kite {
    using namespace RHI;
    static_assert(MaxLightingPointLights == MAX_POINT_LIGHTS && MaxLightingSpotLights == MAX_SPOT_LIGHTS);
    static_assert(MaxLightingRectLights == sizeof(RHIMultiLightBufferData{}.RectLights) / sizeof(RHIGPURectLight));

    namespace {
        class RendererGraphPassObserver final : public IRenderGraphPassObserver {
        public:
            using BeginFn = void(*)(void*, std::string_view);
            using EndFn = void(*)(void*, double, uint32_t, uint32_t, uint32_t, uint64_t, uint64_t);
            using NonGfxFn = void(*)(void*, std::string_view, std::string_view, double, uint32_t);

            RendererGraphPassObserver(void* ctx,
                                      RHI::RHIDevice* device,
                                      ViewContext* viewCtx,
                                      uint64_t frameIndex,
                                      bool recordTimestamps,
                                      BeginFn beginFn,
                                      EndFn endFn,
                                      NonGfxFn nonGfxFn)
                : m_Ctx(ctx),
                  m_Device(device),
                  m_ViewCtx(viewCtx),
                  m_FrameIndex(frameIndex),
                  m_RecordTimestamps(recordTimestamps),
                  m_BeginFn(beginFn),
                  m_EndFn(endFn),
                  m_NonGfxFn(nonGfxFn) {}

            void OnPassBegin(std::string_view passName, const RHI::RHICommandBuffer& commands) override {
                m_PassStartTime = std::chrono::steady_clock::now();
                m_StartCounters = commands.GetCounters();
                if (m_Device) {
                    m_Device->StampBreadcrumbBegin(commands, passName, m_FrameIndex);
                }
                if (m_ViewCtx) {
                    m_ViewCtx->Diagnostics().BeginPass(std::string(passName));
                }
                if (m_RecordTimestamps && m_BeginFn && commands.GetQueueType() == RHI::RHIQueueType::Graphics) {
                    m_BeginFn(m_Ctx, passName);
                }
            }

            void OnPassEnd(std::string_view passName, const RHI::RHICommandBuffer& commands) override {
                const double cpuMs = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - m_PassStartTime).count();
                const auto& endCounters = commands.GetCounters();
                const auto deltaU32 = [](uint32_t endVal, uint32_t startVal) -> uint32_t {
                    return (endVal >= startVal) ? (endVal - startVal) : 0u;
                };
                const auto deltaU64 = [](uint64_t endVal, uint64_t startVal) -> uint64_t {
                    return (endVal >= startVal) ? (endVal - startVal) : 0ull;
                };
                const uint32_t drawCalls = deltaU32(endCounters.DrawCalls, m_StartCounters.DrawCalls);
                const uint32_t indirectDraws = deltaU32(endCounters.IndirectDrawCalls, m_StartCounters.IndirectDrawCalls);
                const uint32_t dispatches = deltaU32(endCounters.Dispatches, m_StartCounters.Dispatches);
                const uint64_t trianglesSub = deltaU64(endCounters.TrianglesSubmitted, m_StartCounters.TrianglesSubmitted);
                const uint64_t primitivesSub = deltaU64(endCounters.PrimitivesSubmitted, m_StartCounters.PrimitivesSubmitted);

                if (m_RecordTimestamps && m_EndFn && commands.GetQueueType() == RHI::RHIQueueType::Graphics) {
                    m_EndFn(m_Ctx, cpuMs, drawCalls, indirectDraws, dispatches, trianglesSub, primitivesSub);
                } else if (m_RecordTimestamps && m_NonGfxFn && commands.GetQueueType() != RHI::RHIQueueType::Graphics) {
                    const std::string_view queueName = (commands.GetQueueType() == RHI::RHIQueueType::AsyncCompute)
                        ? std::string_view("AsyncCompute")
                        : std::string_view("AsyncCopy");
                    m_NonGfxFn(m_Ctx, passName, queueName, cpuMs, dispatches);
                }
                if (m_Device) {
                    m_Device->StampBreadcrumbEnd(commands, passName, m_FrameIndex);
                }
                if (m_ViewCtx && m_ViewCtx->Diagnostics().IsPassActive()) {
                    m_ViewCtx->Diagnostics().EndPass(
                        DiagnosticStatus::Success,
                        cpuMs,
                        0.0,
                        DiagnosticValidity::Unknown,
                        drawCalls,
                        dispatches,
                        {},
                        indirectDraws,
                        trianglesSub,
                        primitivesSub,
                        0ull);
                }
            }

        private:
            void* m_Ctx = nullptr;
            RHI::RHIDevice* m_Device = nullptr;
            ViewContext* m_ViewCtx = nullptr;
            uint64_t m_FrameIndex = 0;
            bool m_RecordTimestamps = false;
            BeginFn m_BeginFn = nullptr;
            EndFn m_EndFn = nullptr;
            NonGfxFn m_NonGfxFn = nullptr;
            std::chrono::steady_clock::time_point m_PassStartTime{};
            RHI::RHICommandCounters m_StartCounters{};
        };
    } // namespace

    bool RHISceneRenderer::ExecuteAndFinalizeFrame(FrameRecordState& s) {
        const auto& [
            world, reflectionFrame, physicsScene,
            colorTarget, colorRTV, useMSAA, useToneMap, useFXAA,
            activeSampleCount, sceneTargetTexture, sceneTargetRTV, sceneDepthTexture,
            sceneDepthDSV, sceneTargetFormat, activePipeline,
            projZO, viewProjZO, unjitteredViewProjZO, giFrame, capabilities,
            clearMode, viewportPixelRect, requestRayTracing
        ] = s.inputs;
        ViewContext& viewCtx = s.viewCtx;
        const auto& viewTargets = s.viewTargets;
        RenderGraph& graph = s.graph;
        const auto& view = viewCtx.GetInput();
        const auto& camera = view.Camera;
        const auto& settings = view.Settings;
        const auto width = view.Width;
        const auto height = view.Height;
        const auto jitterX = view.Jitter.x;
        const auto jitterY = view.Jitter.y;
        const auto& viewCpuStart = s.viewCpuStart;
        const auto& captureActive = s.captureActive;
        const auto& planarActive = s.planarActive;
        const auto& allowCaptureTransparent = s.allowCaptureTransparent;
        const auto& useClusteredLighting = s.useClusteredLighting;
        const auto& useVisibilityBuffer = s.useVisibilityBuffer;
        const auto& visBinding = s.visBinding;
        const auto& useDecals = s.useDecals;
        const auto& useGTAO = s.useGTAO;
        const auto& useVSM = s.useVSM;
        const auto& useForwardDepthPrepass = s.useForwardDepthPrepass;
        const auto& useVelocity = s.useVelocity;
        const auto& useSSR = s.useSSR;
        const auto& usePlanarResolve = s.usePlanarResolve;
        const auto& useSSS = s.useSSS;
        const auto& useBloom = s.useBloom;
        const auto& useTAA = s.useTAA;
        const auto& useAutoExposure = s.useAutoExposure;
        const auto& useSurfaceNormal = s.useSurfaceNormal;
        const auto& useDDGI = s.useDDGI;
        const auto& useFog = s.useFog;
        const auto& activeVSMManager = s.activeVSMManager;
        const auto& vsmExhaustionFallback = s.vsmExhaustionFallback;
        const auto& needDecalZeroClear = s.needDecalZeroClear;
        const auto& decalHashActiveThisFrame = s.decalHashActiveThisFrame;
        const auto& decalDiag = s.decalDiag;
        const auto& stage1GeomNormalTex = s.stage1GeomNormalTex;
        const auto& stage1LayerMaskTex = s.stage1LayerMaskTex;
        const auto& decalDBufferBaseColorTex = s.decalDBufferBaseColorTex;
        const auto& decalDBufferNormalTex = s.decalDBufferNormalTex;
        const auto& decalDBufferRoughMetalTex = s.decalDBufferRoughMetalTex;
        const auto& decalCorrespondenceTex = s.decalCorrespondenceTex;
        const auto& prevDecalCorrespondenceTex = s.prevDecalCorrespondenceTex;
        const auto& nextFog = s.nextFog;
        const auto& ddgiIrradTex = s.ddgiIrradTex;
        const auto& ddgiDistTex = s.ddgiDistTex;
        const auto& ddgiHash = s.ddgiHash;
        const auto& ddgiStartMatGen = s.ddgiStartMatGen;
        const auto& historyRead = s.historyRead;
        const auto& historyWrite = s.historyWrite;
        const auto& historyDepth = s.historyDepth;
        auto& decalHist = s.decalHist;
        auto& activeTransientScope = s.activeTransientScope;
        auto& transientGuard = s.transientGuard;
        auto& computeSkinGuard = s.computeSkinGuard;
        auto& clusterCullGuard = s.clusterCullGuard;
        auto& instanceSliceGuard = s.instanceSliceGuard;
        auto& visSceneGuard = s.visSceneGuard;
        auto& fs = s.fs;
        auto& featureCtx = s.featureCtx;
        auto& passContext = s.passContext;

        if (useVisibilityBuffer) {
            using M23Pass = M23GraphContract::M23PassKind;
            std::vector<M23Pass> passOrder = { M23Pass::InstanceUploadAndAdmission };
            if (useClusteredLighting) passOrder.push_back(M23Pass::ClusterLightCulling);
            passOrder.push_back(M23Pass::ClusterCutAndPhase1Cull);
            passOrder.push_back(M23Pass::Phase1VisibilityRaster);
            passOrder.push_back(M23Pass::BuildConservativeHiZ);
            passOrder.push_back(M23Pass::Phase2RetestDeferred);
            passOrder.push_back(M23Pass::Phase2VisibilityRaster);
            if (visBinding.EnableSWRasterAndDepthExport) {
                passOrder.push_back(M23Pass::SoftwareVisibilityRaster);
                passOrder.push_back(M23Pass::VisibilityDepthExport);
            }
            passOrder.push_back(M23Pass::ForwardFallbackAndSkeletalCoverage);
            passOrder.push_back(M23Pass::ReceiverSurfacePrep);
            passOrder.push_back(M23Pass::VisibilityResolve);
            if (useSSR || usePlanarResolve) passOrder.push_back(M23Pass::SharedIndirectSpecularResolve);
            if (allowCaptureTransparent) passOrder.push_back(M23Pass::TransparentForward);
            if (useToneMap || useBloom || useFXAA || useTAA) passOrder.push_back(M23Pass::PostProcess);
            std::string orderErr;
            if (!M23GraphContract::ValidateHybridPassOrder(passOrder, m_LastEffectiveViewRoute, orderErr)) {
                KITE_CORE_ERROR("M23 hybrid pass order contract failed: {0}", orderErr);
                return false;
            }
        }
        if (useDecals || useVisibilityBuffer) {
            using P8 = M23GraphContract::M28PassKind;
            std::vector<P8> m28Order;
            if (useVisibilityBuffer && visBinding.EnableSWRasterAndDepthExport) {
                m28Order.push_back(P8::VisibilityDepthExport);
            }
            if (useDecals) {
                if (useVisibilityBuffer) {
                    m28Order.push_back(P8::Stage1VisExtract);
                }
                m28Order.push_back(P8::PreOpaqueReceiverPrep);
                if (useGTAO) m28Order.push_back(P8::GTAO);
                m28Order.push_back(P8::DecalTileCull);
                m28Order.push_back(P8::DecalProject);
            }
            m28Order.push_back(P8::ForwardOpaque);
            if (useVisibilityBuffer) {
                m28Order.push_back(P8::VisMaterialEvaluate);
                m28Order.push_back(P8::VisDeferredLighting);
            }
            if (useVelocity) {
                m28Order.push_back(P8::MotionVectors);
                if (useVisibilityBuffer) {
                    m28Order.push_back(P8::MotionVectorsVisComposite);
                }
            }
            if (allowCaptureTransparent) m28Order.push_back(P8::TransparentAndRefraction);
            if (useToneMap || useBloom || useFXAA || useTAA) m28Order.push_back(P8::PostProcess);
            std::string m28Err;
            if (!M23GraphContract::ValidateM28PassOrder(m28Order, m_LastEffectiveViewRoute, m28Err)) {
                KITE_CORE_ERROR("M28 pass order contract failed: {0}", m28Err);
                return false;
            }
        }
        if (useVSM) {
            using P9 = M23GraphContract::M29PassKind;
            std::vector<P9> m29Order;
            if (useVisibilityBuffer && visBinding.EnableSWRasterAndDepthExport) {
                m29Order.push_back(P9::VisibilityDepthExport);
            }
            if (useDecals) {
                if (useVisibilityBuffer) {
                    m29Order.push_back(P9::Stage1VisExtract);
                }
                m29Order.push_back(P9::PreOpaqueReceiverPrep);
            } else if (useForwardDepthPrepass) {
                m29Order.push_back(P9::ForwardDepthPrepass);
            }
            m29Order.push_back(P9::VSMMarkPages);
            m29Order.push_back(P9::VSMDirtyPyramid);
            if (m_VSMClusterCull && m_VSMClusterCull->IsComputeReady()) {
                m29Order.push_back(P9::VSMClusterCull);
                if (m_VSMShadowRaster && m_VSMShadowRaster->IsRasterReady()) {
                    m29Order.push_back(P9::VSMShadowRaster);
                }
            }
            m29Order.push_back(P9::ForwardOpaque);
            if (useVisibilityBuffer && m_VisibilityBufferScenePass && m_VisibilityBufferScenePass->IsTwoStageResolveAvailable()) {
                m29Order.push_back(P9::VisMaterialEvaluate);
                m29Order.push_back(P9::VisDeferredLighting);
            }
            if (useToneMap || useBloom || useFXAA || useTAA) {
                m29Order.push_back(P9::PostProcess);
            }
            std::string m29Err;
            if (!M23GraphContract::ValidateM29PassOrder(m29Order, m_LastEffectiveViewRoute, m29Err)) {
                KITE_CORE_ERROR("M29 pass order contract failed: {0}", m29Err);
                return false;
            }
        }

        RendererGraphPassObserver graphObserver(
            this,
            m_Device,
            &viewCtx,
            viewCtx.GetFrameIndex(),
            m_ActiveGPUTimestampSlot != static_cast<size_t>(-1),
            [](void* ctx, std::string_view passName) {
                static_cast<RHISceneRenderer*>(ctx)->BeginGPUTimestampPass(passName);
            },
            [](void* ctx, double cpuMs, uint32_t drawCalls, uint32_t indirectDraws,
               uint32_t dispatches, uint64_t trianglesSub, uint64_t primitivesSub) {
                static_cast<RHISceneRenderer*>(ctx)->EndGPUTimestampPass(
                    cpuMs, drawCalls, indirectDraws, dispatches, trianglesSub, primitivesSub);
            },
            [](void* ctx, std::string_view passName, std::string_view queueName, double cpuMs, uint32_t dispatches) {
                static_cast<RHISceneRenderer*>(ctx)->RecordNonGraphicsPassTiming(passName, queueName, cpuMs, dispatches);
            });
        const auto frameResult = [&]() {
            graph.SetPassObserver(&graphObserver);
            struct ClearObserverGuard {
                RenderGraph& Graph;
                ~ClearObserverGuard() {
                    Graph.EndRecording();
                    Graph.SetPassObserver(nullptr);
                }
            } clearObserver{graph};
            const bool allowAsyncCompute = settings.EnableAsyncCompute && m_Device && m_Device->HasHardwareComputeQueue();
            viewCtx.SetAllowAsyncCompute(allowAsyncCompute);
            graph.SetQueueCapabilitiesOverride(allowAsyncCompute, m_Device && m_Device->HasHardwareCopyQueue());
            return m_PassScheduler.Execute(passContext, true);
        }();
        const double cmdRecMs = m_PassScheduler.GetLastTimings().RecordMs;
        {
            const auto& schedT = m_PassScheduler.GetLastTimings();
            viewCtx.Diagnostics().SetSchedulerTimings(
                schedT.ConfigureMs,
                schedT.DeclareMs,
                schedT.PrepareMs,
                schedT.CompileMs,
                schedT.RecordMs,
                schedT.FinalizeMs,
                schedT.SlowestPreparePass,
                schedT.SlowestPrepareMs,
                schedT.SlowestRecordPass,
                schedT.SlowestRecordMs);
        }
        if (!frameResult) {
            m_ForwardOpaquePass->MarkFrameSubmitted({});
            if (viewCtx.Diagnostics().IsPassActive()) {
                viewCtx.Diagnostics().EndPass(DiagnosticStatus::Failed);
            }
            viewCtx.Diagnostics().AddError(m_PassScheduler.GetDiagnostic());
            KITE_CORE_ERROR("View pass failed: {0}", m_PassScheduler.GetDiagnostic());
            return false;
        }
        if (viewCtx.Diagnostics().IsPassActive()) {
            viewCtx.Diagnostics().EndPass();
        }
        {
            RenderSkinningRTDiagnostic skinRTDiag{};
            const auto summary = world.SummarizeSkinningRouting();
            skinRTDiag.TotalVisibleSkins = summary.TotalVisibleSkins;
            skinRTDiag.VertexShaderSkinnedCount = summary.VertexShaderSkinnedCount;
            skinRTDiag.ComputePreDeformedCount = summary.ComputePreDeformedCount;
            skinRTDiag.DeferredRTOmittedCount = summary.DeferredRTOmittedCount;
            skinRTDiag.OmissionReason = summary.OmissionReason;
            skinRTDiag.PaletteUsedJoints = m_SkinningPalettePool.GetStagedJointCount();
            skinRTDiag.PaletteCapacityJoints = m_SkinningPalettePool.GetActiveJointCapacity();
            for (const auto& item : fs.DrawList.OpaqueQueue) {
                if (item.IsSkinned) ++skinRTDiag.SkinnedDrawCount;
            }
            for (const auto& item : fs.DrawList.TransparentQueue) {
                if (item.IsSkinned) ++skinRTDiag.SkinnedDrawCount;
            }
            skinRTDiag.DDGICapturePolicy = useDDGI
                ? "DDGI_SKINNED_RASTER_CAPTURE_ACTIVE: Opaque/cutout skinned actors are rasterized into DDGI probe captures using active frame skin palettes."
                : "DDGI_INACTIVE: DDGI probe capture disabled for this view; skinned actors use IBL/SSR diffuse environment.";
            if (skinRTDiag.ComputePreDeformedCount > 0u) {
                viewCtx.Diagnostics().AddFallback(
                    "SKINNING_COMPUTE_ROUTE_FALLBACK: SkinningRoutePolicy::ComputePreDeformedVB is deferred to M16 RT/M23; executing VertexShader skinning.");
            }
            viewCtx.Diagnostics().SetSkinningRTDiagnostic(skinRTDiag);

            if (!captureActive && !planarActive && skinRTDiag.DeferredRTOmittedCount > 0u) {
                const uint64_t currentEpoch = m_Device ? m_Device->GetEpoch() : 0ull;
                const uint64_t currentRev = viewCtx.GetInput().SceneRevision;
                if (m_LastLoggedSkinningRTEpoch != currentEpoch || m_LastLoggedSkinningRTRevision != currentRev) {
                    m_LastLoggedSkinningRTEpoch = currentEpoch;
                    m_LastLoggedSkinningRTRevision = currentRev;
                    KITE_CORE_INFO("Skinned RT/DDGI policy (epoch={}, rev={}): omitted={} (VS={}), ddgi='{}'",
                                   currentEpoch, currentRev,
                                   skinRTDiag.DeferredRTOmittedCount,
                                   skinRTDiag.VertexShaderSkinnedCount,
                                   skinRTDiag.DDGICapturePolicy);
                }
            }
        }
        fs.ObserveMaterialGenerationOnce();
        graph.EndRecording();
        if (!viewCtx.EndFrameAndSubmit()) {
            KITE_CORE_ERROR("View command finalization or submit failed");
            return false;
        }
        const auto frameCompletion = viewCtx.GetCompletion();
        if (m_GeometryArena) {
            m_GeometryArena->StampPendingStaging(frameCompletion);
            m_GeometryArena->ReclaimCompletedAllocations();
        }
        if (instanceSliceGuard.Stream && instanceSliceGuard.Slice.Valid) {
            instanceSliceGuard.Stream->CommitSlice(instanceSliceGuard.Slice, frameCompletion);
            instanceSliceGuard.Committed = true;
        }
        if (activeTransientScope) {
            activeTransientScope->MarkSubmitted(frameCompletion);
            transientGuard.Submitted = true;
        }
        m_LastStage1ReceiverNormal = useDecals ? stage1GeomNormalTex : nullptr;
        m_LastStage1ReceiverMask = useDecals ? stage1LayerMaskTex : nullptr;
        m_LastDecalDBufferBaseColor = useDecals ? decalDBufferBaseColorTex : nullptr;
        m_LastDecalDBufferNormal = useDecals ? decalDBufferNormalTex : nullptr;
        m_LastDecalDBufferRoughMetal = useDecals ? decalDBufferRoughMetalTex : nullptr;
        m_LastDecalCorrespondence = decalHashActiveThisFrame ? decalCorrespondenceTex : nullptr;
        m_LastPrevDecalCorrespondence = (decalHashActiveThisFrame && prevDecalCorrespondenceTex) ? prevDecalCorrespondenceTex : nullptr;
        if (decalHashActiveThisFrame && decalHist) {
            decalHist->PrevHadActiveDecals = useDecals;
            decalHist->HasPrevValid = true;
            decalHist->CurrSlot = (decalHist->CurrSlot & 1u) ^ 1u;
        }
        m_LastDecalDBufferLayout = RHIResourceLayout::ShaderResourceStorage;
        m_LastDecalDispatchWidth = useDecals ? width : 0u;
        m_LastDecalDispatchHeight = useDecals ? height : 0u;
        m_LastOpaqueSceneNormal = useSurfaceNormal ? m_OpaqueSceneNormal : nullptr;
        m_EnvironmentCoordinator->StampCompletion(frameCompletion);
        m_ForwardOpaquePass->MarkFrameSubmitted(frameCompletion);
        if (m_DecalBufferPass && (useDecals || needDecalZeroClear)) {
            m_DecalBufferPass->StampCompletion(frameCompletion);
        }
        if (m_ComputeSkinningArena && m_ComputeSkinningArena->HasActiveDispatches()) {
            m_ComputeSkinningArena->MarkSlotSubmitted(frameCompletion);
            computeSkinGuard.Submitted = true;
        }
        if (useVSM && activeVSMManager && m_VSMRenderPass) {
            activeVSMManager->MarkSlotSubmitted(frameCompletion);
            m_VSMRenderPass->MarkSubmitted(frameCompletion);
            if (m_VSMClusterCull && m_VSMClusterCull->IsComputeReady()) {
                m_VSMClusterCull->MarkSubmitted(frameCompletion);
                if (m_VSMShadowRaster && m_VSMShadowRaster->IsRasterReady()) {
                    m_VSMShadowRaster->MarkSubmitted(frameCompletion);
                }
            }
        }
        if (m_VisibilityBufferScenePass) {
            if (useVisibilityBuffer) {
                m_VisibilityBufferScenePass->StampCompletion(frameCompletion);
                visSceneGuard.Stamped = true;
                m_LastReceiverSurfaceStats = m_VisibilityBufferScenePass->GetLastStats();
            } else {
                m_VisibilityBufferScenePass->ClearFrameInputs();
                visSceneGuard.Stamped = true;
                uint32_t skeletalDrawCount = 0u;
                for (const auto& item : fs.DrawList.OpaqueQueue) {
                    if (item.IsSkinned) ++skeletalDrawCount;
                }
                ReceiverSurfaceStats fwdStats{};
                fwdStats.Width = width;
                fwdStats.Height = height;
                fwdStats.FallbackForwardDrawCount = static_cast<uint32_t>(fs.DrawList.OpaqueQueue.size());
                fwdStats.SkeletalForwardDrawCount = skeletalDrawCount;
                fwdStats.MaterialGraphBindlessDrawCount = fs.BindlessGraphDrawCount;
                fwdStats.MaterialGraphFixedFallbackCount = fs.BindlessGraphFallbackCount;
                m_LastReceiverSurfaceStats = fwdStats;
            }
        }
        {
            RenderNaniteDiagnostic naniteDiag{};
            naniteDiag.Active = useVisibilityBuffer && (m_VisibilityBufferScenePass != nullptr);
            naniteDiag.TwoStageResolveActive = naniteDiag.Active && m_VisibilityBufferScenePass->IsTwoStageResolveAvailable();
            naniteDiag.SWRasterActive = naniteDiag.Active && m_VisibilityBufferScenePass->WasLastSWRasterActive();
            naniteDiag.SWUsesBufferFallback = naniteDiag.Active &&
                m_VisibilityBufferScenePass->WasLastSWRasterActive() &&
                (m_VisibilityBufferScenePass->UsesSWBufferFallback() ||
                 (settings.ForceNaniteSWBufferFallback && m_VisibilityBufferScenePass->SupportsSWBufferFallback()));
            naniteDiag.MeshShaderRouteActive = naniteDiag.Active && m_VisibilityBufferScenePass->WasLastMeshShaderUsed();
            naniteDiag.VisualizeMode = NaniteVisualizeModeName(settings.NaniteVisualize);
            naniteDiag.EligibleVisDrawCount = m_LastReceiverSurfaceStats.EligibleVisDrawCount;
            naniteDiag.FallbackForwardDrawCount = m_LastReceiverSurfaceStats.FallbackForwardDrawCount;
            naniteDiag.SkeletalForwardDrawCount = m_LastReceiverSurfaceStats.SkeletalForwardDrawCount;
            naniteDiag.MaterialGraphBindlessDrawCount = m_LastReceiverSurfaceStats.MaterialGraphBindlessDrawCount;
            naniteDiag.DAGCandidateInstances = naniteDiag.Active ? m_VisibilityBufferScenePass->GetLastDAGCandidateCount() : 0u;
            naniteDiag.ActiveCullBucketMask = naniteDiag.Active ? m_VisibilityBufferScenePass->GetLastActiveCullMask() : 0u;
            naniteDiag.ActiveWPOPassCount = naniteDiag.Active ? m_VisibilityBufferScenePass->GetLastActiveWPOCount() : 0u;
            naniteDiag.VisBufferBytes = m_LastReceiverSurfaceStats.VisBufferBytes;
            naniteDiag.PagePoolUsedBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::NaniteFixedSlotPagePool).CurrentBytes;
            naniteDiag.StreamingActive = (naniteDiag.PagePoolUsedBytes > 0ull);
            viewCtx.Diagnostics().SetNaniteDiagnostic(std::move(naniteDiag));

            RenderVSMDiagnostic vsmDiag{};
            vsmDiag.EffectiveShadowRoute = ShadowRouteName(m_LastEffectiveViewRoute.ShadowRoute);
            vsmDiag.PhysicalPoolBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VSMPhysicalPagePool).CurrentBytes;
            vsmDiag.PhysicalPoolBudgetBytes = static_cast<uint64_t>(settings.VSMPhysicalPoolBudgetMB) * 1024ull * 1024ull;
            if (useVSM && activeVSMManager && activeVSMManager->IsInitialized()) {
                const auto& t = activeVSMManager->GetTelemetry();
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
            }
            viewCtx.Diagnostics().SetVSMDiagnostic(std::move(vsmDiag));

            RenderSkeletalNaniteDiagnostic skelDiag{};
            skelDiag.DeformedArenaBudgetBytes = static_cast<uint64_t>(settings.SkeletalDeformedArenaBudgetMB) * 1024ull * 1024ull;
            if (m_ComputeSkinningArena && m_ComputeSkinningArena->IsInitialized()) {
                const auto st = m_ComputeSkinningArena->GetTelemetry();
                skelDiag.ActiveSkinCount = st.ActiveSkinCount;
                skelDiag.DeformedVertexCount = st.DeformedVertexCount;
                skelDiag.DeformedClusterCount = st.DeformedClusterCount;
                skelDiag.FallbackToSpace6Count = st.FallbackToSpace6Count;
                skelDiag.DeformedArenaUsedBytes = st.UsedBytes;
                skelDiag.DeformedArenaCapacityBytes = st.CapacityBytes;
                if (st.BudgetBytes > 0ull) {
                    skelDiag.DeformedArenaBudgetBytes = st.BudgetBytes;
                }
                skelDiag.Active = (st.ActiveSkinCount > 0u);
            }
            viewCtx.Diagnostics().SetSkeletalNaniteDiagnostic(std::move(skelDiag));
        }
        if (clusterCullGuard.Prepared && m_ClusterLightCuller) {
            m_ClusterLightCuller->StampCompletion(frameCompletion);
            clusterCullGuard.Stamped = true;
        }
        if (m_VFXSimulationPass) m_VFXSimulationPass->StampCompletion(frameCompletion);
        if (m_VFXViewPreparePass) m_VFXViewPreparePass->StampCompletion(frameCompletion);
        if (m_VFXTranslucentPass) m_VFXTranslucentPass->StampCompletion(frameCompletion);
        m_SkyboxAndResolvePass->StampCompletion(frameCompletion);
        m_DrawListBuilder->StampCompletion(frameCompletion);
        m_SkinningPalettePool.EndFrame(frameCompletion);
        if (m_PhysicsDebugRenderer) m_PhysicsDebugRenderer->StampCompletion(frameCompletion);
        if (m_HiZPass) m_HiZPass->StampCompletion(frameCompletion);
        if (m_GTAOPass) m_GTAOPass->StampCompletion(frameCompletion);
        if (m_SSRPass) m_SSRPass->StampCompletion(frameCompletion);
        if (m_PlanarReflectionPass) m_PlanarReflectionPass->StampCompletion(frameCompletion);
        if (m_ReflectionCapturePass) m_ReflectionCapturePass->StampCompletion(frameCompletion);
        if (m_SubsurfaceScatteringPass) m_SubsurfaceScatteringPass->StampCompletion(frameCompletion);
        if (m_FroxelFogPass) m_FroxelFogPass->StampCompletion(frameCompletion);
        if (m_DDGIPass) m_DDGIPass->StampCompletion(frameCompletion);
        if (m_PostProcessPass) m_PostProcessPass->StampCompletion(frameCompletion);

        viewCtx.CommitFroxelHistory(nextFog);
        if (fs.DDGIPlanData.Active) {
            if (!fs.DDGIPlanData.ResetSeed && ddgiStartMatGen != 0 && viewCtx.GetInput().MaterialGeneration != ddgiStartMatGen) {
                viewCtx.InvalidateDDGIHistory();
            } else {
                DDGIHistoryFrame committed{};
                committed.StateHash = fs.DDGIPlanData.StateHash;
                committed.NextProbeCursor = fs.DDGIPlanData.NextProbeCursor;
                committed.ProbeCount = fs.DDGIPlanData.ProbeCount;
                committed.UpdatedProbeCount = fs.DDGIPlanData.UpdateCount;
                committed.Valid = true;
                viewCtx.CommitDDGIHistory(committed);
            }
        } else if (!giFrame.UpdateScheduled) {
            viewCtx.InvalidateDDGIHistory();
        }

        std::vector<std::pair<TemporalObjectKey, glm::mat4>> frameObjectTransforms;
        std::vector<std::pair<TemporalObjectKey, TemporalSkinHistory>> frameSkinStates;
        if (useTAA) {
            frameObjectTransforms.reserve(world.Meshes.size() + world.Skins.size());
            frameSkinStates.reserve(world.Skins.size());
            for (const auto& meshInst : world.Meshes) {
                const auto* meshRec = world.FindMeshRecord(meshInst);
                if (meshRec && meshRec->NativeView && meshRec->NativeView->IsValid()) {
                    frameObjectTransforms.emplace_back(
                        MakeTemporalObjectKey(meshInst.EntityID, meshInst.StableUUID),
                        meshInst.WorldTransform);
                }
            }
            for (const auto& skinInst : world.Skins) {
                if (skinInst.Visible && skinInst.NativeView && skinInst.NativeView->IsValid()) {
                    const TemporalObjectKey objKey = MakeTemporalObjectKey(skinInst.EntityID, skinInst.StableUUID);
                    frameObjectTransforms.emplace_back(objKey, skinInst.WorldTransform);
                    if (!skinInst.CurrPalette.empty()) {
                        TemporalSkinHistory skinHistory{};
                        skinHistory.WorldTransform = skinInst.WorldTransform;
                        skinHistory.InstanceGeneration = skinInst.InstanceGeneration;
                        skinHistory.ContinuityEpoch = skinInst.ContinuityEpoch;
                        skinHistory.Palette = skinInst.CurrPalette;
                        frameSkinStates.emplace_back(objKey, std::move(skinHistory));
                    }
                }
            }
        }
        viewCtx.Temporal().Commit(viewProjZO, useTAA, unjitteredViewProjZO);
        viewCtx.CommitTemporalObjectTransforms(frameObjectTransforms, useTAA, std::move(frameSkinStates));
        viewCtx.CommitLODSelectionHistory();
        if (!captureActive && !planarActive) {
            if (useAutoExposure) {
                viewCtx.CommitExposureHistory({true, true});
            } else {
                viewCtx.InvalidateExposureHistory();
            }
        }
        m_ShadowPass->OnSubmitted(frameCompletion);
        m_LastDrawBatchStats = {
            fs.DrawList.Stats.TotalOpaqueCandidates,
            fs.DrawList.Stats.CulledOpaqueCount,
            fs.DrawList.Stats.TotalTransparentCandidates,
            fs.DrawList.Stats.CulledTransparentCount,
            fs.DrawList.Stats.OpaqueBatchCount,
            fs.DrawList.Stats.OpaqueInstancedDrawsSaved};

        viewCtx.Diagnostics().SetEffectiveRoute(BuildEffectiveRouteReport(
            m_LastEffectiveViewRoute,
            GetActiveProbeStorageSummary(
                m_LastEffectiveViewRoute.ProbeStorageMode == EffectiveProbeStorageMode::Octahedral
                    ? ReflectionProbeStorageMode::Octahedral
                    : ReflectionProbeStorageMode::Cubemap)));
        if (m_CaptureCoordinator->GetPlanarSession().Active) {
            m_CaptureCoordinator->GetPlanarLastCompletion() = viewCtx.GetCompletion();
            m_CaptureCoordinator->GetPlanarRenderSucceeded() = static_cast<bool>(m_CaptureCoordinator->GetPlanarLastCompletion());
            viewCtx.Diagnostics().SetCounters(m_LastDrawCallCount, fs.DispatchCount);
            return m_CaptureCoordinator->GetPlanarRenderSucceeded();
        }
        if (m_CaptureCoordinator->GetCaptureSession().Active) {
            m_CaptureCoordinator->GetCaptureLastCompletion() = viewCtx.GetCompletion();
            m_CaptureCoordinator->GetCaptureRenderSucceeded() = static_cast<bool>(m_CaptureCoordinator->GetCaptureLastCompletion());
            viewCtx.Diagnostics().SetCounters(m_LastDrawCallCount, fs.DispatchCount);
            return m_CaptureCoordinator->GetCaptureRenderSucceeded();
        }
        m_LastCompletion = viewCtx.GetCompletion();
        m_LastProductViewCompletion = m_LastCompletion;
        m_LastRenderSucceeded = static_cast<bool>(m_LastCompletion);
        if (m_LastRenderSucceeded && !captureActive && !planarActive && view.Kind == RenderViewKind::Main) {
            RenderWorld pickSnapshot;
            pickSnapshot.Camera = world.Camera;
            pickSnapshot.Meshes = world.Meshes;
            pickSnapshot.MeshTable = world.MeshTable;
            pickSnapshot.MaterialTable = world.MaterialTable;
            pickSnapshot.SubmeshMaterialIndices = world.SubmeshMaterialIndices;
            pickSnapshot.Skins = world.Skins;
            pickSnapshot.EntityToStableUUID = world.EntityToStableUUID;
            pickSnapshot.SceneRevision = world.SceneRevision;
            pickSnapshot.ViewSceneRevision = world.ViewSceneRevision;
            pickSnapshot.SceneInstanceID = world.SceneInstanceID;
            pickSnapshot.SceneLifetimeEpoch = world.SceneLifetimeEpoch;
            m_LastPresentedPickWorld = std::move(pickSnapshot);
            m_LastPresentedPickCamera = camera;
            m_LastPresentedPickLODs = viewCtx.CaptureLODPickSnapshot();
            m_LastPresentedPickWidth = width;
            m_LastPresentedPickHeight = height;
            m_LastPresentedOutputWidth = view.OutputDisplayExtent().x;
            m_LastPresentedOutputHeight = view.OutputDisplayExtent().y;
            m_LastPresentedRenderScale = settings.RenderScale;
            m_LastPresentedPickDeviceEpoch = m_Device ? m_Device->GetEpoch() : 0ull;
            m_HasLastPresentedPickWorld = true;
        }
        if (!captureActive && !planarActive && view.Kind == RenderViewKind::Main) {
            auto& memReg = MemoryTelemetryRegistry::Get();
            const RHI::RHIVideoMemoryInfo vram = RHI::RHIMemoryManager::QueryVRAMInfo(RHI::RHIMemoryLocation::Device);
            const bool vramValid = vram.BudgetBytes > 0ull;
            memReg.SetVRAMInfo(vram.UsageBytes, vram.BudgetBytes, vramValid);
            const auto transientDiag = GetTransientDiagnostics();
            memReg.SetGauge(MemoryDomain::RHITransientUnaliased, transientDiag.NativeRequestedBytes);
            memReg.SetGauge(MemoryDomain::RHITransientAliased, transientDiag.AllocatedBackingBytes);
            if (m_GeometryArena) {
                memReg.SetGauge(MemoryDomain::UnifiedGeometryArena, m_GeometryArena->GetStats().CapacityBytes);
            }

            viewCtx.Diagnostics().SetMemoryTelemetry(
                vram.UsageBytes,
                vram.BudgetBytes,
                vramValid,
                transientDiag.NativeRequestedBytes,
                transientDiag.AllocatedBackingBytes);

            if (m_LastGPUTimingFrame.ProfilerFrameIndex != 0 ||
                m_LastGPUTimingFrame.Validity != DiagnosticValidity::Unknown) {
                viewCtx.Diagnostics().SetFrameGPUTime(
                    m_LastGPUTimingFrame.Milliseconds,
                    m_LastGPUTimingFrame.Validity,
                    m_LastGPUTimingFrame.ProfilerFrameIndex);
                for (const auto& gpuPass : m_LastGPUTimingFrame.Passes) {
                    viewCtx.Diagnostics().ApplyResolvedPassGPUTime(
                        gpuPass.Name, gpuPass.Milliseconds, gpuPass.Validity);
                }
            }

            const double totalViewCpuMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - viewCpuStart).count();
            viewCtx.Diagnostics().RecordFrameTimingHistory(
                totalViewCpuMs, m_LastGPUTimingFrame.Milliseconds, m_LastGPUTimingFrame.Validity);

            if (m_LastRenderSucceeded && m_ActiveGPUTimestampSlot != static_cast<size_t>(-1)) {
                auto& slot = m_GPUTimestampSlots[m_ActiveGPUTimestampSlot];
                slot.VRAMCommittedBytes = vram.UsageBytes;
                slot.VRAMBudgetBytes = vram.BudgetBytes;
                slot.TransientAliasingRatio = viewCtx.Diagnostics().GetFrame().TransientAliasingRatio;
                slot.TransientUnaliasedBytes = transientDiag.NativeRequestedBytes;
                slot.TransientAliasedBytes = transientDiag.AllocatedBackingBytes;
                slot.CommandRecordMs = cmdRecMs;
                const uint32_t mqAsyncBatches = viewCtx.Frame().GetAsyncComputeBatchCount();
                slot.AsyncQueueOverlapRatio = (mqAsyncBatches > 0u && !slot.Passes.empty())
                    ? std::min(1.0, static_cast<double>(mqAsyncBatches) / static_cast<double>(slot.Passes.size()))
                    : 0.0;
                slot.Completion = m_LastCompletion;
                slot.Context = &viewCtx;
                slot.Pending = true;
            }
        } else if (m_LastRenderSucceeded && m_ActiveGPUTimestampSlot != static_cast<size_t>(-1)) {
            auto& slot = m_GPUTimestampSlots[m_ActiveGPUTimestampSlot];
            slot.CommandRecordMs = cmdRecMs;
            slot.Completion = m_LastCompletion;
            slot.Context = &viewCtx;
            slot.Pending = true;
        }
        m_ActiveGPUTimestampSlot = static_cast<size_t>(-1);
        const auto cmdCounters = viewCtx.Frame().GetTotalCounters();
        viewCtx.Diagnostics().SetCounters(
            std::max(m_LastDrawCallCount, cmdCounters.DrawCalls),
            std::max(fs.DispatchCount, cmdCounters.Dispatches),
            cmdCounters.IndirectDrawCalls,
            cmdCounters.TrianglesSubmitted,
            cmdCounters.PrimitivesSubmitted,
            0ull);
        {
            RenderMultiQueueDiagnostic mqDiag{};
            mqDiag.AsyncComputeSupported = m_Device && m_Device->HasHardwareComputeQueue();
            mqDiag.AsyncCopySupported = m_Device && m_Device->HasHardwareCopyQueue();
            mqDiag.AsyncComputeBatchCount = viewCtx.Frame().GetAsyncComputeBatchCount();
            mqDiag.CrossQueueFenceWaits = viewCtx.Frame().GetCrossQueueFenceWaits();
            mqDiag.AsyncComputeUsed = (mqDiag.AsyncComputeBatchCount > 0u);
            mqDiag.AsyncCopySubmissionCount = (m_Device && m_Device->HasHardwareCopyQueue())
                ? static_cast<uint32_t>(m_Device->GetQueueSubmittedValue(RHI::RHIQueueType::AsyncCopy))
                : 0u;
            const auto asyncPSO = RHI::RHIPipelineCache::Get().GetAsyncStats();
            mqDiag.AsyncPSOSubmitted = asyncPSO.Submitted;
            mqDiag.AsyncPSOCompleted = asyncPSO.Completed;
            mqDiag.AsyncPSOPending = asyncPSO.InFlight;
            mqDiag.InternalRenderWidth = view.InternalRenderExtent().x;
            mqDiag.InternalRenderHeight = view.InternalRenderExtent().y;
            mqDiag.OutputDisplayWidth = view.OutputDisplayExtent().x;
            mqDiag.OutputDisplayHeight = view.OutputDisplayExtent().y;
            mqDiag.RenderScale = settings.RenderScale;
            mqDiag.LastBreadcrumbSummary = m_Device ? m_Device->CaptureBreadcrumbReport().FormatSummary() : std::string{};
            viewCtx.Diagnostics().SetMultiQueueDiagnostic(std::move(mqDiag));
        }
        m_FeatureRegistry.PublishAllDiagnostics(featureCtx);
        return m_LastRenderSucceeded;
    }

}
