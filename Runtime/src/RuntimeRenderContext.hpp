#pragma once
#include <Kite/ApplicationUI.hpp>
#include <Kite/RenderWorker.hpp>
#include <Kite/RHI/RHIPresentationContext.hpp>
#include <Kite/CanvasRenderPacket.hpp>
#include <Kite/CanvasRenderer.hpp>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace Kite {
    class RuntimeRenderContext final : public ApplicationRenderContext {
    public:
        RuntimeRenderContext(const Window& window, bool syncRender = false, RHI::RHIDeviceDesc deviceDesc = {});
        ~RuntimeRenderContext() override;

        bool Present(const Window& window) override;
        void RequestNextFrameCapture(FrameCaptureCallback callback) override;
        bool Flush() override;
        void OnWindowResize(uint32_t width, uint32_t height) override;
        void Shutdown() override;

        bool IsAsyncWorkerActive() const { return !m_SyncRender && m_Worker && m_Worker->IsRunning(); }
        bool IsSyncMode() const { return m_SyncRender; }
        bool AcquireRecycledWorld(RenderWorld& outWorld);
        void StageFrame(RenderWorkerFrame frame, std::shared_ptr<const CanvasRenderPacket> canvasPacket);
        bool DrainAndWait(uint32_t timeoutMs = 5000, bool discardQueued = false);
        uint64_t GetPresentCount() const { return m_PresentCount.load(std::memory_order_acquire); }
        const std::string& GetLastError() const { return m_LastError; }

    private:
        bool PollCompletedResults(bool failOnError);
        void CleanupOwnerResources();

        bool m_SyncRender = false;
        std::unique_ptr<RenderWorker> m_Worker;
        RHI::RHIPresentationContext m_Presenter;
        std::unique_ptr<CanvasRenderer> m_CanvasRenderer;
        std::optional<RenderWorkerFrame> m_StagedFrame;
        std::shared_ptr<const CanvasRenderPacket> m_StagedCanvas;
        std::mutex m_CaptureMutex;
        FrameCaptureCallback m_PendingCapture;
        std::atomic<uint64_t> m_PresentCount{0};
        uint64_t m_NextRequestId = 1;
        std::string m_LastError;
        bool m_ShutdownDone = false;
    };
}
