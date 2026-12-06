#pragma once

#include <Kite/ApplicationUI.hpp>
#include <Kite/CanvasRenderPacket.hpp>
#include <Kite/CanvasRenderer.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderWorker.hpp>
#include <Kite/RHI/RHIPresentationContext.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace Kite {
    class ImGuiLayer;

    class EditorRenderContext final : public ApplicationRenderContext {
    public:
        struct AsyncPickResult {
            uint64_t Id = 0;
            uint32_t EntityId = UINT32_MAX;
            bool Valid = false;
        };

        EditorRenderContext(const Window& window, ImGuiLayer* uiLayer, bool enableAsyncWorker = true);
        ~EditorRenderContext() override;

        bool Present(const Window& window) override;
        void RequestNextFrameCapture(FrameCaptureCallback callback) override;
        bool Flush() override;
        void OnWindowResize(uint32_t width, uint32_t height) override;
        void Shutdown() override;

        bool IsAsyncWorkerActive() const { return m_UseAsyncWorker && m_Worker && m_Worker->IsRunning(); }
        bool GetUseAsyncRenderThread() const { return m_UseAsyncWorker; }
        bool SetUseAsyncRenderThread(bool enabled);

        bool ExecuteOnOwnerThread(std::function<void()> task);
        bool DrainAndWait(uint32_t timeoutMs = 5000, bool discardQueued = false);
        void ReleaseWorkerForTeardown();

        bool AcquireRecycledWorld(RenderWorld& outWorld);
        void StageFrame(RenderWorkerFrame frame,
                        std::shared_ptr<const CanvasRenderPacket> canvasPacket = {},
                        std::shared_ptr<RHI::RHIViewTargets> canvasTargets = {});

        uint64_t QueueAsyncPick(RenderWorld world, const PerspectiveCamera& camera,
                                uint32_t width, uint32_t height, uint32_t x, uint32_t y);
        bool PollAsyncPickResult(AsyncPickResult& outResult);

        uint64_t GetSuccessfulMainViewCount() const { return m_SuccessfulMainViews.load(std::memory_order_acquire); }
        uint64_t GetFailedMainViewCount() const { return m_FailedMainViews.load(std::memory_order_acquire); }
        uint64_t GetPresentCount() const { return m_PresentCount.load(std::memory_order_acquire); }
        RenderResult GetLastMainRenderResult() const;
        const std::string& GetLastError() const { return m_LastError; }

    private:
        struct PendingPick {
            uint64_t Id = 0;
            std::shared_ptr<RenderWorld> World;
            PerspectiveCamera Camera{};
            uint32_t Width = 0;
            uint32_t Height = 0;
            uint32_t X = 0;
            uint32_t Y = 0;
        };

        bool StartWorker();
        void StopWorkerToMainThread();
        bool PollCompletedResults(bool failOnError);
        void HandleCompletedResult(const RenderWorkerResult& res);

        ImGuiLayer* m_UiLayer = nullptr;
        bool m_UseAsyncWorker = true;
        bool m_ShutdownDone = false;

        std::unique_ptr<RenderWorker> m_Worker;
        RHI::RHIPresentationContext m_Presenter;
        std::unique_ptr<CanvasRenderer> m_CanvasRenderer;

        std::optional<RenderWorkerFrame> m_StagedFrame;
        std::shared_ptr<const CanvasRenderPacket> m_StagedCanvas;
        std::shared_ptr<RHI::RHIViewTargets> m_StagedCanvasTargets;
        std::optional<PendingPick> m_PendingPick;

        std::mutex m_PickMutex;
        std::vector<AsyncPickResult> m_CompletedPicks;
        uint64_t m_NextPickId = 1;

        std::mutex m_CaptureMutex;
        FrameCaptureCallback m_PendingCapture;

        mutable std::mutex m_ResultMutex;
        RenderResult m_LastMainResult{};
        std::atomic<uint64_t> m_SuccessfulMainViews{0};
        std::atomic<uint64_t> m_FailedMainViews{0};
        std::atomic<uint64_t> m_PresentCount{0};

        uint64_t m_NextRequestId = 1;
        std::string m_LastError;
    };
} // namespace Kite
