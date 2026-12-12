#include "RHISceneRendererPasses.hpp"
#include "Passes/ForwardOpaquePass.hpp"
#include "Passes/VisibilityBufferScenePass.hpp"
#include "Passes/VSMClusterCull.hpp"
#include "Passes/VSMShadowRaster.hpp"

#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RHI/RHIQueueTiming.hpp>
#include <Kite/Log.hpp>

#include <chrono>
#include <string>
#include <vector>

namespace Kite {
    using namespace RHI;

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
                  m_NonGfxFn(nonGfxFn) {
                m_ScratchPassName.reserve(64u);
            }

            void OnPassBegin(std::string_view passName, const RHI::RHICommandBuffer& commands) override {
                m_PassStartTime = std::chrono::steady_clock::now();
                m_StartCounters = commands.GetCounters();
                if (m_Device) {
                    m_Device->StampBreadcrumbBegin(commands, passName, m_FrameIndex);
                }
                if (m_ViewCtx) {
                    m_ScratchPassName.assign(passName);
                    m_ViewCtx->Diagnostics().BeginPass(m_ScratchPassName);
                }
                // PrepareForQueueSwitch closes the observed pass before submitting
                // its command buffer. The final graphics batch joins compute
                // before Export copies the completed query range to readback.
                m_TimedPass = m_RecordTimestamps && m_BeginFn && m_EndFn &&
                    m_ViewCtx && m_ViewCtx->Commands() == &commands &&
                    (commands.GetQueueType() == RHI::RHIQueueType::Graphics ||
                     (commands.GetQueueType() == RHI::RHIQueueType::AsyncCompute &&
                      m_Device && SupportsComputePassTimestamps(*m_Device)));
                if (m_TimedPass) {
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

                if (m_TimedPass) {
                    m_EndFn(m_Ctx, cpuMs, drawCalls, indirectDraws, dispatches, trianglesSub, primitivesSub);
                } else if (m_RecordTimestamps && m_NonGfxFn) {
                    const std::string_view queueName = commands.GetQueueType() == RHI::RHIQueueType::AsyncCompute
                        ? "AsyncCompute" : commands.GetQueueType() == RHI::RHIQueueType::Graphics ? "Graphics" : "AsyncCopy";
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
            bool m_TimedPass = false;
            BeginFn m_BeginFn = nullptr;
            EndFn m_EndFn = nullptr;
            NonGfxFn m_NonGfxFn = nullptr;
            std::chrono::steady_clock::time_point m_PassStartTime{};
            RHI::RHICommandCounters m_StartCounters{};
            std::string m_ScratchPassName;
        };
    } // namespace

    bool RHISceneRenderer::ExecuteAndFinalizeFrame(FrameRecordState& s) {
        const auto& base = s.base;
        const auto& vis = s.vis;
        const auto& sh = s.shadow;
        const auto& lt = s.lighting;
        const auto& pp = s.post;
        ViewContext& viewCtx = s.viewCtx;
        const auto& view = viewCtx.GetInput();

        if (vis.UseVisibilityBuffer) {
            using M23Pass = M23GraphContract::M23PassKind;
            std::vector<M23Pass> passOrder = { M23Pass::InstanceUploadAndAdmission };
            if (lt.UseClusteredLighting) passOrder.push_back(M23Pass::ClusterLightCulling);
            passOrder.push_back(M23Pass::ClusterCutAndPhase1Cull);
            passOrder.push_back(M23Pass::Phase1VisibilityRaster);
            passOrder.push_back(M23Pass::BuildConservativeHiZ);
            passOrder.push_back(M23Pass::Phase2RetestDeferred);
            passOrder.push_back(M23Pass::Phase2VisibilityRaster);
            if (s.visBinding.EnableSWRasterAndDepthExport) {
                passOrder.push_back(M23Pass::SoftwareVisibilityRaster);
                passOrder.push_back(M23Pass::VisibilityDepthExport);
            }
            passOrder.push_back(M23Pass::ForwardFallbackAndSkeletalCoverage);
            passOrder.push_back(M23Pass::ReceiverSurfacePrep);
            passOrder.push_back(M23Pass::VisibilityResolve);
            if (lt.UseSSR || lt.UseRTReflections || lt.UsePlanarResolve) passOrder.push_back(M23Pass::SharedIndirectSpecularResolve);
            if (base.AllowCaptureTransparent) passOrder.push_back(M23Pass::TransparentForward);
            if (base.UseToneMap || pp.UseBloom || base.UseFXAA || pp.UseTAA) passOrder.push_back(M23Pass::PostProcess);
            std::string orderErr;
            if (!M23GraphContract::ValidateHybridPassOrder(passOrder, m_LastEffectiveViewRoute, orderErr)) {
                KITE_CORE_ERROR("M23 hybrid pass order contract failed: {0}", orderErr);
                return false;
            }
        }
        if (vis.UseDecals || vis.UseVisibilityBuffer) {
            using P8 = M23GraphContract::M28PassKind;
            std::vector<P8> m28Order;
            if (vis.UseVisibilityBuffer && s.visBinding.EnableSWRasterAndDepthExport) {
                m28Order.push_back(P8::VisibilityDepthExport);
            }
            if (vis.UseDecals) {
                if (vis.UseVisibilityBuffer) m28Order.push_back(P8::Stage1VisExtract);
                m28Order.push_back(P8::PreOpaqueReceiverPrep);
                if (lt.UseGTAO) m28Order.push_back(P8::GTAO);
                m28Order.push_back(P8::DecalTileCull);
                m28Order.push_back(P8::DecalProject);
            }
            m28Order.push_back(P8::ForwardOpaque);
            if (vis.UseVisibilityBuffer) {
                m28Order.push_back(P8::VisMaterialEvaluate);
                m28Order.push_back(P8::VisDeferredLighting);
            }
            if (pp.UseVelocity) {
                m28Order.push_back(P8::MotionVectors);
                if (vis.UseVisibilityBuffer) m28Order.push_back(P8::MotionVectorsVisComposite);
            }
            if (base.AllowCaptureTransparent) m28Order.push_back(P8::TransparentAndRefraction);
            if (base.UseToneMap || pp.UseBloom || base.UseFXAA || pp.UseTAA) m28Order.push_back(P8::PostProcess);
            std::string m28Err;
            if (!M23GraphContract::ValidateM28PassOrder(m28Order, m_LastEffectiveViewRoute, m28Err)) {
                KITE_CORE_ERROR("M28 pass order contract failed: {0}", m28Err);
                return false;
            }
        }
        if (sh.UseVSM) {
            using P9 = M23GraphContract::M29PassKind;
            std::vector<P9> m29Order;
            if (vis.UseVisibilityBuffer && s.visBinding.EnableSWRasterAndDepthExport) {
                m29Order.push_back(P9::VisibilityDepthExport);
            }
            if (vis.UseDecals) {
                if (vis.UseVisibilityBuffer) m29Order.push_back(P9::Stage1VisExtract);
                m29Order.push_back(P9::PreOpaqueReceiverPrep);
            } else if (vis.UseForwardDepthPrepass) {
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
            if (vis.UseVisibilityBuffer && m_VisibilityBufferScenePass && m_VisibilityBufferScenePass->IsTwoStageResolveAvailable()) {
                m29Order.push_back(P9::VisMaterialEvaluate);
                m29Order.push_back(P9::VisDeferredLighting);
            }
            if (base.UseToneMap || pp.UseBloom || base.UseFXAA || pp.UseTAA) {
                m29Order.push_back(P9::PostProcess);
            }
            std::string m29Err;
            if (!M23GraphContract::ValidateM29PassOrder(m29Order, m_LastEffectiveViewRoute, m29Err)) {
                KITE_CORE_ERROR("M29 pass order contract failed: {0}", m29Err);
                return false;
            }
        }

        RendererGraphPassObserver graphObserver(
            this, m_Device, &viewCtx, viewCtx.GetFrameIndex(),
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
            s.graph.SetPassObserver(&graphObserver);
            struct ClearObserverGuard {
                RenderGraph& Graph;
                ~ClearObserverGuard() {
                    Graph.EndRecording();
                    Graph.SetPassObserver(nullptr);
                }
            } clearObserver{ s.graph };
            const bool allowAsyncCompute = view.Settings.EnableAsyncCompute && m_Device && m_Device->HasHardwareComputeQueue();
            viewCtx.SetAllowAsyncCompute(allowAsyncCompute);
            s.graph.SetQueueCapabilitiesOverride(allowAsyncCompute, m_Device && m_Device->HasHardwareCopyQueue());
            const bool validateBindings = !m_Device || m_Device->IsValidationEnabled();
            return m_PassScheduler.Execute(s.passContext, true, validateBindings);
        }();
        {
            const auto& schedT = m_PassScheduler.GetLastTimings();
            viewCtx.Diagnostics().SetSchedulerTimings(
                schedT.ConfigureMs, schedT.DeclareMs, schedT.PrepareMs,
                schedT.CompileMs, schedT.RecordMs, schedT.FinalizeMs,
                schedT.SlowestPreparePass, schedT.SlowestPrepareMs,
                schedT.SlowestRecordPass, schedT.SlowestRecordMs);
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
        return FinalizeSubmittedFrame(s);
    }

}
