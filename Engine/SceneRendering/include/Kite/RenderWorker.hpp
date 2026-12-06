#pragma once

#include <Kite/Export.hpp>
#include <Kite/RenderService.hpp>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace Kite {

    enum class RenderWorkerState { Stopped, Starting, Running, SurfaceRebuildRequired, DeviceLost, Draining, Failed };

    struct RenderWorkerConfig {
        RHI::RHIDeviceDesc Device;
        uint32_t QueueCapacity = 3;
        bool InitializeDevice = true;
        bool AdoptExistingDevice = false;
    };

    struct RenderWorkerAuxView {
        ViewRequest Request;
        std::string TargetTextureId;
    };

    struct RenderWorkerFrame {
        RenderWorld World;
        ViewRequest Request;
        std::vector<RenderWorkerAuxView> PreMainViews;
        std::vector<RenderWorkerAuxView> PostMainViews;
        std::function<bool(RenderService& service, const RenderResult& mainResult, std::string& outError)> PostRenderCallback;
        uint64_t RequestId = 0;
        // Explicit CPU image export only; ordinary frames add no capture waits.
        bool CaptureRgba8 = false;
        bool SkipMainView = false;
        bool AllowOwnerManagedTargets = false;
        // CPU payload/module retention, matching RenderSnapshotTicket::LeaseAnchor.
        // Ends after recording or cancellation; native uses need independent GPU
        // submission leases (e.g. RenderDebugLine::OwnerLease).
        std::shared_ptr<const void> LeaseAnchor;
    };

    inline constexpr uint64_t RenderWorkerMaxCaptureBytes = 16ull * 1024 * 1024;
    struct RenderCpuImage {
        uint32_t Width = 0, Height = 0;
        std::vector<uint8_t> Rgba8;
    };
    struct RenderWorkerTimings {
        // Steady-clock nanoseconds within this process; CPU wall timings include
        // existing frame-slot retirement, not GPU timestamp measurements.
        uint64_t Sequence = 0, EnqueuedAtNs = 0, StartedAtNs = 0;
        uint64_t RenderFinishedAtNs = 0, ExportFinishedAtNs = 0, PublishedAtNs = 0;
        uint32_t InFlightAtAdmission = 0;
    };

    struct RenderWorkerResult {
        uint64_t RequestId = 0;
        RenderResult Result;
        RenderWorkerState State = RenderWorkerState::Stopped;
        uint64_t StateEpoch = 0;
        std::string Diagnostic;
        RenderWorkerTimings Timings;
        RenderCpuImage Image;
        bool DidMainView = false;
    };

    // Owns the RenderService/RHIDevice calls on its dedicated thread. The
    // producer only submits immutable frame values and polls value results.
    // Start/Stop/synchronous fallback are serialized lifecycle operations;
    // Submit/Poll/diagnostic queries may run concurrently with Stop.
    class RenderWorker {
    public:
        RenderWorker() = default;
        KITE_API ~RenderWorker();

        RenderWorker(const RenderWorker&) = delete;
        RenderWorker& operator=(const RenderWorker&) = delete;

        KITE_API bool Start(const RenderWorkerConfig& config = {});
        KITE_API void Stop();
        KITE_API bool StopAndReleaseDevice(std::thread::id nextOwner = std::this_thread::get_id());
        KITE_API bool WaitUntilReady(uint32_t timeoutMs = 30000);
        KITE_API bool WaitForAvailableSlot(uint32_t timeoutMs = 5000);
        KITE_API bool DrainAndWait(uint32_t timeoutMs = 5000, bool discardQueued = false);
        KITE_API bool Submit(RenderWorkerFrame frame);
        KITE_API bool Poll(RenderWorkerResult& result);
        KITE_API bool RenderSynchronously(RenderWorkerFrame frame, RenderWorkerResult& result);
        KITE_API bool AcquireRecycledWorld(RenderWorld& outWorld);
        KITE_API bool MarshalToOwnerThread(std::function<void()> task);

        KITE_API RenderWorkerState GetState() const;
        KITE_API uint64_t GetStateEpoch() const;
        KITE_API std::string GetLastError() const;
        KITE_API uint64_t GetAcceptedFrames() const;
        KITE_API uint64_t GetRejectedFrames() const;
        KITE_API uint64_t GetInFlightCount() const;
        KITE_API bool IsRunning() const;
        KITE_API bool IsWorkerThread() const;

    private:
        struct QueuedFrame {
            RenderWorkerFrame Frame;
            std::unique_ptr<RenderWorkerResult> Result, Cancelled;
        };
        struct MarshaledTask {
            std::function<void()> Fn;
            std::mutex Mutex;
            std::condition_variable CV;
            bool Done = false;
            bool Executed = false;
        };
        using FrameQueue = std::vector<std::unique_ptr<QueuedFrame>>;
        void ThreadMain(RenderWorkerConfig config);
        void SetState(RenderWorkerState state);
        void CancelPendingLocked(FrameQueue& retired);
        void CancelMarshaledLocked();

        mutable std::mutex m_Mutex;
        std::condition_variable m_Condition;
        std::condition_variable m_StateCondition;
        // Capacity allocated at Start; cancellation/Stop never allocates.
        std::unique_ptr<FrameQueue> m_Frames;
        FrameQueue m_FreeFrames;
        std::vector<std::unique_ptr<RenderWorkerResult>> m_Results;
        std::vector<std::unique_ptr<RenderWorkerResult>> m_FreeResults;
        std::vector<RenderWorld> m_RecycledWorlds;
        std::vector<std::shared_ptr<MarshaledTask>> m_MarshaledTasks;
        std::thread m_Thread;
        RenderWorkerState m_State = RenderWorkerState::Stopped;
        RenderWorkerConfig m_Config{};
        bool m_StopRequested = false;
        bool m_ExecutingFrame = false;
        bool m_OwnershipTransferred = false;
        bool m_ReleaseDeviceOnExit = false;
        std::thread::id m_AdoptedFromThread;
        uint64_t m_AcceptedFrames = 0;
        uint64_t m_RejectedFrames = 0;
        uint64_t m_InFlight = 0;
        uint64_t m_StateEpoch = 0;
        std::string m_LastError;
        bool m_OwnsDevice = false;
    };

}
