#include "RuntimeRenderContext.hpp"
#include <Kite/RenderService.hpp>
#include <Kite/Window.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <stdexcept>
#include <utility>

namespace Kite {
    RuntimeRenderContext::RuntimeRenderContext(const Window& window, bool syncRender, RHI::RHIDeviceDesc deviceDesc)
        : m_SyncRender(syncRender) {
        m_Worker = std::make_unique<RenderWorker>();
        RHI::RHISwapChainDesc scDesc;
        scDesc.VSync = window.IsVSync();
        scDesc.FramesInFlight = 3;

        if (m_SyncRender) {
            if (!m_Presenter.Init(window.GetNativeWindow(), scDesc)) {
                throw std::runtime_error("Runtime presentation initialization failed");
            }
            return;
        }

        RenderWorkerConfig workerCfg{};
        workerCfg.Device = std::move(deviceDesc);
        workerCfg.QueueCapacity = 2;
        workerCfg.InitializeDevice = true;
        if (!m_Worker->Start(workerCfg) || !m_Worker->WaitUntilReady(30000)) {
            const std::string err = m_Worker->GetLastError();
            m_Worker->Stop();
            throw std::runtime_error(err.empty() ? "Runtime RenderWorker failed to initialize RHI device" : err);
        }

        bool presenterReady = false;
        const bool marshaled = m_Worker->MarshalToOwnerThread([&] {
            auto& dev = RHI::RHIDevice::Get();
            dev.SetContextReady(true);
            presenterReady = m_Presenter.Init(window.GetNativeWindow(), scDesc);
            if (!presenterReady) {
                dev.SetContextReady(false);
            }
        });
        if (!marshaled || !presenterReady) {
            m_Worker->Stop();
            throw std::runtime_error("Runtime presentation initialization failed on RenderWorker");
        }
    }

    RuntimeRenderContext::~RuntimeRenderContext() {
        Shutdown();
    }

    bool RuntimeRenderContext::AcquireRecycledWorld(RenderWorld& outWorld) {
        return m_Worker ? m_Worker->AcquireRecycledWorld(outWorld) : false;
    }

    void RuntimeRenderContext::StageFrame(RenderWorkerFrame frame, std::shared_ptr<const CanvasRenderPacket> canvasPacket) {
        m_StagedFrame = std::move(frame);
        m_StagedCanvas = std::move(canvasPacket);
    }

    void RuntimeRenderContext::RequestNextFrameCapture(FrameCaptureCallback callback) {
        std::lock_guard lock(m_CaptureMutex);
        m_PendingCapture = std::move(callback);
    }

    bool RuntimeRenderContext::DrainAndWait(uint32_t timeoutMs, bool discardQueued) {
        if (m_ShutdownDone) return true;
        const bool drained = m_Worker ? m_Worker->DrainAndWait(timeoutMs, discardQueued) : true;
        PollCompletedResults(false);
        return drained;
    }

    void RuntimeRenderContext::OnWindowResize(uint32_t /*width*/, uint32_t /*height*/) {
        DrainAndWait(5000, true);
    }

    bool RuntimeRenderContext::Flush() {
        if (m_ShutdownDone || m_SyncRender || !m_Worker) return m_LastError.empty();
        const bool drained = DrainAndWait(10000, false);
        const bool polled = PollCompletedResults(true);
        return drained && polled && m_LastError.empty();
    }

    bool RuntimeRenderContext::PollCompletedResults(bool failOnError) {
        if (!m_Worker) return true;
        bool ok = true;
        RenderWorkerResult res{};
        while (m_Worker->Poll(res)) {
            if (!res.Result.Success && res.State != RenderWorkerState::Draining) {
                if (m_LastError.empty()) {
                    m_LastError = res.Diagnostic.empty() ? res.Result.ErrorMessage : res.Diagnostic;
                }
                if (failOnError) {
                    ok = false;
                }
            }
        }
        return ok;
    }

    bool RuntimeRenderContext::Present(const Window& window) {
        if (m_ShutdownDone) return false;

        u32 width = 0, height = 0;
        window.GetFramebufferSize(width, height);
        const bool vsync = window.IsVSync();

        FrameCaptureCallback captureCb;
        {
            std::lock_guard lock(m_CaptureMutex);
            captureCb = std::exchange(m_PendingCapture, {});
        }

        RenderWorkerFrame frame;
        if (m_StagedFrame) {
            frame = std::move(*m_StagedFrame);
            m_StagedFrame.reset();
        } else {
            frame.SkipMainView = true;
        }
        auto canvasPacket = std::move(m_StagedCanvas);
        if (width == 0u || height == 0u) {
            frame.SkipMainView = true;
            frame.PreMainViews.clear();
            frame.PostMainViews.clear();
        } else if (!frame.SkipMainView) {
            frame.Request.Width = width;
            frame.Request.Height = height;
        }
        frame.RequestId = m_NextRequestId++;
        frame.PostRenderCallback = [this, canvasPacket = std::move(canvasPacket), width, height, vsync,
                                    captureCb = std::move(captureCb)](RenderService& service,
                                                                      const RenderResult& /*mainResult*/,
                                                                      std::string& outError) mutable -> bool {
            if (width == 0u || height == 0u) {
                const auto skipped = m_Presenter.RenderFrame(0u, 0u, vsync);
                m_PresentCount.store(m_Presenter.GetPresentCount(), std::memory_order_release);
                if (skipped == RHI::RHIPresentOutcome::Failed) {
                    outError = "Minimized swapchain update failed";
                    return false;
                }
                return true;
            }

            auto* target = service.GetDefaultMainColorTarget();
            if (!target || !target->IsValid()) {
                outError = "Default main color target is unavailable for presentation";
                return false;
            }

            if (canvasPacket && !canvasPacket->Batches.empty()) {
                if (!m_CanvasRenderer) {
                    m_CanvasRenderer = std::make_unique<CanvasRenderer>();
                }
                const auto canvasSub = m_CanvasRenderer->Submit(*canvasPacket, target);
                if (!canvasSub.Success) {
                    outError = "Runtime Canvas submission failed";
                    return false;
                }
            }

            if (captureCb) {
                m_Presenter.RequestNextFrameCapture(std::move(captureCb));
            }

            auto outcome = m_Presenter.RenderFrame(width, height, vsync, {}, {}, target->GetNative());
            if (outcome == RHI::RHIPresentOutcome::RebuildRequired) {
                outcome = m_Presenter.RenderFrame(width, height, vsync, {}, {}, target->GetNative());
            }
            m_PresentCount.store(m_Presenter.GetPresentCount(), std::memory_order_release);
            if (outcome == RHI::RHIPresentOutcome::Failed || outcome == RHI::RHIPresentOutcome::RebuildRequired) {
                outError = "SwapChain presentation failed";
                return false;
            }
            return true;
        };

        if (m_SyncRender) {
            RenderWorkerResult syncRes{};
            const bool ok = m_Worker->RenderSynchronously(std::move(frame), syncRes);
            if (!ok && m_LastError.empty()) {
                m_LastError = syncRes.Diagnostic.empty() ? syncRes.Result.ErrorMessage : syncRes.Diagnostic;
            }
            return ok;
        }

        if (!PollCompletedResults(true)) return false;
        while (m_Worker->GetInFlightCount() >= 2u) {
            if (!m_Worker->WaitForAvailableSlot(5000u)) {
                return PollCompletedResults(true) && m_Worker->GetInFlightCount() < 2u;
            }
            if (!PollCompletedResults(true)) return false;
            if (!m_Worker->IsRunning()) break;
        }
        if (!m_Worker->IsRunning()) {
            if (m_LastError.empty()) m_LastError = m_Worker->GetLastError();
            return false;
        }
        if (!m_Worker->Submit(std::move(frame))) {
            if (m_LastError.empty()) m_LastError = m_Worker->GetLastError();
            return false;
        }
        return true;
    }

    void RuntimeRenderContext::CleanupOwnerResources() {
        m_CanvasRenderer.reset();
        m_Presenter.Shutdown();
    }

    void RuntimeRenderContext::Shutdown() {
        if (m_ShutdownDone) return;
        m_ShutdownDone = true;
        m_StagedFrame.reset();
        m_StagedCanvas.reset();

        if (!m_Worker) {
            CleanupOwnerResources();
            return;
        }

        if (m_SyncRender) {
            CleanupOwnerResources();
            return;
        }

        m_Worker->DrainAndWait(5000u, true);
        PollCompletedResults(false);
        (void)m_Worker->MarshalToOwnerThread([this] { CleanupOwnerResources(); });
        m_Worker->Stop();
    }
}
