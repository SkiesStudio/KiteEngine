#include "EditorRenderContext.hpp"
#include <Kite/ImGuiLayer.hpp>
#include <Kite/Log.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHIObjectPicker.hpp>
#include <Kite/Window.hpp>
#include <stdexcept>
#include <thread>
#include <utility>

namespace Kite {

    EditorRenderContext::EditorRenderContext(const Window& window, ImGuiLayer* uiLayer, bool enableAsyncWorker)
        : m_UiLayer(uiLayer), m_UseAsyncWorker(enableAsyncWorker) {
        m_Worker = std::make_unique<RenderWorker>();

        RHI::RHISwapChainDesc scDesc;
        scDesc.VSync = window.IsVSync();
        scDesc.FramesInFlight = 3;
        if (!m_Presenter.Init(window.GetNativeWindow(), scDesc)) {
            throw std::runtime_error("Editor presentation initialization failed");
        }

        if (m_UiLayer) {
            m_UiLayer->SetComposedPresentation(true);
            m_UiLayer->SetDrainCallback([this] { (void)DrainAndWait(5000u, true); });
        }

        if (m_UseAsyncWorker && !StartWorker()) {
            m_Presenter.Shutdown();
            if (m_UiLayer) {
                m_UiLayer->SetOwnerThreadExecutor({});
                m_UiLayer->SetDrainCallback({});
                m_UiLayer->SetComposedPresentation(false);
            }
            throw std::runtime_error(m_LastError.empty() ? "Editor RenderWorker failed to start" : m_LastError);
        }

        KITE_INFO("Editor render context: Native ImGui composition ({0}, {1})",
                  (RHI::RHIDevice::Get().GetBackend() == RHI::RHIType::Vulkan) ? "Vulkan 1.3" : "Direct3D 12",
                  m_UseAsyncWorker ? "async RenderWorker QueueCapacity=2" : "--sync-render");
    }

    EditorRenderContext::~EditorRenderContext() {
        Shutdown();
    }

    bool EditorRenderContext::StartWorker() {
        if (!m_Worker) m_Worker = std::make_unique<RenderWorker>();
        if (m_Worker->IsRunning()) return true;

        RenderWorkerConfig cfg{};
        cfg.QueueCapacity = 2;
        cfg.InitializeDevice = false;
        cfg.AdoptExistingDevice = true;
        if (!m_Worker->Start(cfg) || !m_Worker->WaitUntilReady(30000u)) {
            m_LastError = m_Worker->GetLastError();
            m_Worker->Stop();
            return false;
        }
        if (m_UiLayer) {
            m_UiLayer->SetOwnerThreadExecutor([this](std::function<void()> task) {
                return ExecuteOnOwnerThread(std::move(task));
            });
            m_UiLayer->SetDrainCallback([this] { (void)DrainAndWait(5000u, true); });
        }
        return true;
    }

    void EditorRenderContext::StopWorkerToMainThread() {
        if (m_Worker && m_Worker->IsRunning()) {
            m_Worker->DrainAndWait(5000u, true);
            PollCompletedResults(false);
            if (m_CanvasRenderer) {
                (void)m_Worker->MarshalToOwnerThread([this] { m_CanvasRenderer.reset(); });
            }
            (void)m_Worker->StopAndReleaseDevice(std::this_thread::get_id());
        } else {
            m_CanvasRenderer.reset();
        }
        if (m_UiLayer) {
            m_UiLayer->SetOwnerThreadExecutor({});
        }
    }

    bool EditorRenderContext::SetUseAsyncRenderThread(bool enabled) {
        if (m_ShutdownDone) return false;
        if (enabled == m_UseAsyncWorker && (!enabled || (m_Worker && m_Worker->IsRunning()))) {
            return true;
        }

        m_StagedFrame.reset();
        if (!enabled) {
            StopWorkerToMainThread();
            m_UseAsyncWorker = false;
            KITE_INFO("Editor render context switched to synchronous Main Thread rendering");
            return true;
        }

        auto& device = RHI::RHIDevice::Get();
        if (device.IsNativeReady() && device.IsOwnerThread()) {
            device.WaitIdle();
        }
        m_UseAsyncWorker = true;
        if (!StartWorker()) {
            m_UseAsyncWorker = false;
            return false;
        }
        KITE_INFO("Editor render context switched to async RenderWorker (QueueCapacity=2)");
        return true;
    }

    bool EditorRenderContext::ExecuteOnOwnerThread(std::function<void()> task) {
        if (!task) return true;
        if (RHI::RHIDevice::Get().IsOwnerThread()) {
            task();
            return true;
        }
        if (m_Worker && m_Worker->IsRunning()) {
            return m_Worker->MarshalToOwnerThread(std::move(task));
        }
        task();
        return true;
    }

    bool EditorRenderContext::DrainAndWait(uint32_t timeoutMs, bool discardQueued) {
        if (m_ShutdownDone || !IsAsyncWorkerActive()) return true;
        const bool drained = m_Worker->DrainAndWait(timeoutMs, discardQueued);
        PollCompletedResults(false);
        return drained;
    }

    void EditorRenderContext::ReleaseWorkerForTeardown() {
        m_StagedFrame.reset();
        m_StagedCanvas.reset();
        m_StagedCanvasTargets.reset();
        m_PendingPick.reset();
        if (!IsAsyncWorkerActive()) return;
        StopWorkerToMainThread();
        m_UseAsyncWorker = false;
    }

    bool EditorRenderContext::AcquireRecycledWorld(RenderWorld& outWorld) {
        return m_Worker ? m_Worker->AcquireRecycledWorld(outWorld) : false;
    }

    void EditorRenderContext::StageFrame(RenderWorkerFrame frame,
                                         std::shared_ptr<const CanvasRenderPacket> canvasPacket,
                                         std::shared_ptr<RHI::RHIViewTargets> canvasTargets) {
        m_StagedFrame = std::move(frame);
        m_StagedCanvas = std::move(canvasPacket);
        m_StagedCanvasTargets = std::move(canvasTargets);
    }

    uint64_t EditorRenderContext::QueueAsyncPick(RenderWorld world, const PerspectiveCamera& camera,
                                                 uint32_t width, uint32_t height, uint32_t x, uint32_t y) {
        PendingPick pick;
        pick.Id = m_NextPickId++;
        pick.World = std::make_shared<RenderWorld>(std::move(world));
        pick.Camera = camera;
        pick.Width = width;
        pick.Height = height;
        pick.X = x;
        pick.Y = y;
        const uint64_t id = pick.Id;
        m_PendingPick = std::move(pick);
        return id;
    }

    bool EditorRenderContext::PollAsyncPickResult(AsyncPickResult& outResult) {
        std::lock_guard<std::mutex> lock(m_PickMutex);
        if (m_CompletedPicks.empty()) return false;
        outResult = m_CompletedPicks.front();
        m_CompletedPicks.erase(m_CompletedPicks.begin());
        return true;
    }

    RenderResult EditorRenderContext::GetLastMainRenderResult() const {
        std::lock_guard<std::mutex> lock(m_ResultMutex);
        return m_LastMainResult;
    }

    void EditorRenderContext::RequestNextFrameCapture(FrameCaptureCallback callback) {
        std::lock_guard<std::mutex> lock(m_CaptureMutex);
        m_PendingCapture = std::move(callback);
    }

    void EditorRenderContext::OnWindowResize(uint32_t width, uint32_t height) {
        DrainAndWait(5000u, width == 0u || height == 0u);
    }

    bool EditorRenderContext::Flush() {
        if (m_ShutdownDone || !IsAsyncWorkerActive()) return m_LastError.empty();
        const bool drained = DrainAndWait(60000u, false);
        const bool polled = PollCompletedResults(true);
        return drained && polled && m_LastError.empty();
    }

    void EditorRenderContext::HandleCompletedResult(const RenderWorkerResult& res) {
        if (res.DidMainView) {
            {
                std::lock_guard<std::mutex> lock(m_ResultMutex);
                m_LastMainResult = res.Result;
            }
            if (res.Result.Success) {
                m_SuccessfulMainViews.fetch_add(1u, std::memory_order_relaxed);
            } else if (res.State != RenderWorkerState::Draining) {
                m_FailedMainViews.fetch_add(1u, std::memory_order_relaxed);
            }
        }
    }

    bool EditorRenderContext::PollCompletedResults(bool failOnError) {
        if (!m_Worker) return true;
        bool ok = true;
        RenderWorkerResult res{};
        while (m_Worker->Poll(res)) {
            HandleCompletedResult(res);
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

    bool EditorRenderContext::Present(const Window& window) {
        if (m_ShutdownDone) return false;

        u32 width = 0, height = 0;
        window.GetFramebufferSize(width, height);
        const bool vsync = window.IsVSync();

        FrameCaptureCallback captureCb;
        {
            std::lock_guard<std::mutex> lock(m_CaptureMutex);
            captureCb = std::exchange(m_PendingCapture, {});
        }

        std::shared_ptr<ImGuiDrawDataSnapshot> snapshot = m_UiLayer ? m_UiLayer->TakeLastSnapshot() : nullptr;
        std::optional<PendingPick> pendingPick = std::exchange(m_PendingPick, std::nullopt);

        RenderWorkerFrame frame;
        if (m_StagedFrame) {
            frame = std::move(*m_StagedFrame);
            m_StagedFrame.reset();
        } else {
            frame.SkipMainView = true;
        }
        auto canvasPacket = std::move(m_StagedCanvas);
        auto canvasTargets = std::move(m_StagedCanvasTargets);
        if (width == 0u || height == 0u) {
            frame.SkipMainView = true;
            frame.PreMainViews.clear();
            frame.PostMainViews.clear();
            canvasPacket.reset();
            canvasTargets.reset();
        }
        frame.RequestId = m_NextRequestId++;
        const bool runningAsync = IsAsyncWorkerActive();

        frame.PostRenderCallback = [this, snapshot = std::move(snapshot), pendingPick = std::move(pendingPick),
                                    canvasPacket = std::move(canvasPacket), canvasTargets = std::move(canvasTargets),
                                    width, height, vsync, runningAsync,
                                    captureCb = std::move(captureCb)](RenderService& service,
                                                                      const RenderResult& mainResult,
                                                                      std::string& outError) mutable -> bool {
            if (mainResult.Success && canvasPacket && !canvasPacket->Batches.empty() && canvasTargets) {
                if (auto* target = canvasTargets->Get(RHI::RHIViewTarget::Color)) {
                    if (!m_CanvasRenderer) {
                        m_CanvasRenderer = std::make_unique<CanvasRenderer>();
                    }
                    const auto canvasSub = m_CanvasRenderer->Submit(*canvasPacket, target);
                    if (!canvasSub.Success) {
                        outError = "Editor GPU Canvas2D submission failed";
                        return false;
                    }
                }
            }
            if (pendingPick && pendingPick->World) {
                uint32_t pickedId = RHIObjectPicker::InvalidEntityID;
                if (service.CanPickEntity()) {
                    pickedId = service.PickEntity(*pendingPick->World, pendingPick->Camera,
                                                  pendingPick->Width, pendingPick->Height,
                                                  pendingPick->X, pendingPick->Y);
                }
                std::lock_guard<std::mutex> pickLock(m_PickMutex);
                m_CompletedPicks.push_back({pendingPick->Id, pickedId, true});
            }

            if (width == 0u || height == 0u) {
                const auto skipped = m_Presenter.RenderFrame(0u, 0u, vsync);
                m_PresentCount.store(m_Presenter.GetPresentCount(), std::memory_order_release);
                if (skipped == RHI::RHIPresentOutcome::Failed) {
                    outError = "Minimized Editor swapchain update failed";
                    return false;
                }
                return true;
            }

            if (captureCb) {
                m_Presenter.RequestNextFrameCapture(std::move(captureCb));
            }

            RHI::RHIPresentationContext::Recorder prepareRecorder;
            RHI::RHIPresentationContext::Recorder drawRecorder;
            if (m_UiLayer && snapshot && snapshot->IsValid()) {
                prepareRecorder = [layer = m_UiLayer, snapshot](RHI::RHICommandBuffer& cmds, nri::Format) {
                    return layer->PrepareSnapshotTextures(*snapshot, &cmds);
                };
                drawRecorder = [layer = m_UiLayer, snapshot](RHI::RHICommandBuffer& cmds, nri::Format fmt) {
                    return layer->RenderSnapshot(*snapshot, &cmds, fmt);
                };
            } else if (m_UiLayer && !runningAsync) {
                prepareRecorder = [layer = m_UiLayer](RHI::RHICommandBuffer& cmds, nri::Format) {
                    return layer->PrepareGuiTextures(&cmds);
                };
                drawRecorder = [layer = m_UiLayer](RHI::RHICommandBuffer& cmds, nri::Format fmt) {
                    return layer->Render(&cmds, fmt);
                };
            }

            RHI::RHIPresentOutcome outcome{};
            {
                KITE_PROFILE_SCOPE_CAT("Editor::PresentSwapChain", "Render");
                outcome = m_Presenter.RenderFrame(width, height, vsync, prepareRecorder, drawRecorder);
                if (outcome == RHI::RHIPresentOutcome::RebuildRequired) {
                    outcome = m_Presenter.RenderFrame(width, height, vsync, prepareRecorder, drawRecorder);
                }
            }
            m_PresentCount.store(m_Presenter.GetPresentCount(), std::memory_order_release);
            if (outcome == RHI::RHIPresentOutcome::Failed || outcome == RHI::RHIPresentOutcome::RebuildRequired) {
                outError = "Editor SwapChain presentation failed";
                return false;
            }
            return true;
        };

        if (!runningAsync) {
            RenderWorkerResult syncRes{};
            const bool ok = m_Worker->RenderSynchronously(std::move(frame), syncRes);
            HandleCompletedResult(syncRes);
            if (m_UiLayer) {
                m_UiLayer->FinishGuiFrame(true);
            }
            if (!ok && m_LastError.empty()) {
                m_LastError = syncRes.Diagnostic.empty() ? syncRes.Result.ErrorMessage : syncRes.Diagnostic;
            }
            return ok;
        }

        if (!PollCompletedResults(true)) return false;
        constexpr uint32_t kWaitSliceMs = 5000u;
        constexpr uint32_t kMaxWaitMs = 120000u;
        uint32_t waitedMs = 0u;
        while (m_Worker->GetInFlightCount() >= 2u) {
            KITE_PROFILE_SCOPE_CAT("Editor::WaitForRenderSlot", "Render");
            const bool slotAvailable = m_Worker->WaitForAvailableSlot(kWaitSliceMs);
            if (!PollCompletedResults(true)) return false;
            if (!m_Worker->IsRunning()) break;
            if (!slotAvailable && m_Worker->GetInFlightCount() >= 2u) {
                waitedMs += kWaitSliceMs;
                KITE_WARN("EditorRenderContext::Present waiting {0}ms for RenderWorker frame slot (inFlight={1})",
                          waitedMs, m_Worker->GetInFlightCount());
                if (waitedMs >= kMaxWaitMs) {
                    m_LastError = "Timed out waiting for RenderWorker frame slot after 120s";
                    KITE_ERROR("EditorRenderContext::Present aborting: {0}", m_LastError);
                    return false;
                }
            }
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

    void EditorRenderContext::Shutdown() {
        if (m_ShutdownDone) return;
        m_ShutdownDone = true;
        m_StagedFrame.reset();
        m_StagedCanvas.reset();
        m_StagedCanvasTargets.reset();
        m_PendingPick.reset();

        if (m_Worker && m_Worker->IsRunning()) {
            DrainAndWait(5000u, true);
            (void)m_Worker->MarshalToOwnerThread([this] {
                m_CanvasRenderer.reset();
                m_Presenter.Shutdown();
            });
            (void)m_Worker->StopAndReleaseDevice(std::this_thread::get_id());
        } else {
            m_CanvasRenderer.reset();
            m_Presenter.Shutdown();
        }
        m_Worker.reset();

        if (m_UiLayer) {
            m_UiLayer->SetOwnerThreadExecutor({});
            m_UiLayer->SetDrainCallback({});
            m_UiLayer->SetComposedPresentation(false);
        }
    }

} // namespace Kite
