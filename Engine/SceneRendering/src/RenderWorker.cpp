#include <Kite/RenderWorker.hpp>

#include <Kite/JobSystem.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include <stdexcept>
#include <chrono>
#include "RenderWorkerCapture.hpp"

namespace Kite {
    namespace {
        uint64_t WorkerNowNs() {
            return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        }
        bool HasAuxPhysicsScene(const std::vector<RenderWorkerAuxView>& views) {
            for (const auto& v : views) {
                if (v.Request.PhysicsScene) return true;
            }
            return false;
        }
        bool InvalidCapture(const RenderWorkerFrame& frame) {
            return frame.CaptureRgba8 && (frame.SkipMainView || frame.Request.Kind != RenderViewKind::Main ||
                frame.Request.PhysicsScene || frame.Request.ColorTarget || frame.Request.DepthTarget ||
                frame.Request.ViewTargets || !frame.Request.Width || !frame.Request.Height ||
                uint64_t(frame.Request.Width) * frame.Request.Height > RenderWorkerMaxCaptureBytes / 4);
        }
        bool ExecuteAuxViews(RenderService& service, const RenderWorld& world,
                             const std::vector<RenderWorkerAuxView>& auxViews, RenderResult& outFailure) {
            if (auxViews.empty()) return true;
            auto& rtRegistry = RuntimeRenderTargetRegistry::Get();
            for (const auto& aux : auxViews) {
                ViewRequest req = aux.Request;
                if (!aux.TargetTextureId.empty()) {
                    const auto nativeTargets = rtRegistry.AcquireNative(
                        aux.TargetTextureId, req.Width, req.Height);
                    if (!nativeTargets.Color || !nativeTargets.Color->IsValid()) {
                        outFailure = {};
                        outFailure.Success = false;
                        outFailure.ErrorMessage = "Failed to acquire native render target: " + aux.TargetTextureId;
                        return false;
                    }
                    req.ColorTarget = nativeTargets.Color.get();
                    req.DepthTarget = nativeTargets.Depth.get();
                }
                const RenderResult auxRes = service.RenderView(world, req);
                if (!auxRes.Success) {
                    outFailure = auxRes;
                    return false;
                }
            }
            return true;
        }
        void ExecuteWorkerFrame(RenderService& service, RenderWorkerFrame& frame, RenderWorkerResult& result) {
            result.Result = {};
            result.Result.Success = true;
            result.DidMainView = !frame.SkipMainView;

            if (!ExecuteAuxViews(service, frame.World, frame.PreMainViews, result.Result)) {
                return;
            }
            if (!frame.SkipMainView) {
                KITE_PROFILE_SCOPE_CAT("RenderWorker::MainView", "Render");
                if (frame.PostMainViews.empty()) {
                    result.Result = service.RenderView(std::move(frame.World), frame.Request);
                } else {
                    result.Result = service.RenderView(frame.World, frame.Request);
                }
                if (!result.Result.Success) {
                    return;
                }
            }
            if (!ExecuteAuxViews(service, frame.World, frame.PostMainViews, result.Result)) {
                return;
            }
            if (frame.PostRenderCallback) {
                KITE_PROFILE_SCOPE_CAT("RenderWorker::PostRender", "Render");
                std::string cbError;
                if (!frame.PostRenderCallback(service, result.Result, cbError)) {
                    result.Result.Success = false;
                    if (!cbError.empty()) {
                        result.Result.ErrorMessage = std::move(cbError);
                    } else if (result.Result.ErrorMessage.empty()) {
                        result.Result.ErrorMessage = "render worker post-render callback failed";
                    }
                }
            }
        }
    }

    RenderWorker::~RenderWorker() { Stop(); }

    void RenderWorker::SetState(RenderWorkerState state) {
        {
            std::lock_guard lock(m_Mutex);
            if (m_StopRequested && state == RenderWorkerState::Running) state = RenderWorkerState::Draining;
            if (m_State != state) ++m_StateEpoch;
            m_State = state;
        }
        m_StateCondition.notify_all();
    }

    RenderWorkerState RenderWorker::GetState() const {
        std::lock_guard lock(m_Mutex);
        return m_State;
    }

    uint64_t RenderWorker::GetStateEpoch() const {
        std::lock_guard lock(m_Mutex);
        return m_StateEpoch;
    }

    std::string RenderWorker::GetLastError() const {
        std::lock_guard lock(m_Mutex);
        return m_LastError;
    }

    uint64_t RenderWorker::GetAcceptedFrames() const {
        std::lock_guard lock(m_Mutex);
        return m_AcceptedFrames;
    }

    uint64_t RenderWorker::GetRejectedFrames() const {
        std::lock_guard lock(m_Mutex);
        return m_RejectedFrames;
    }

    uint64_t RenderWorker::GetInFlightCount() const {
        std::lock_guard lock(m_Mutex);
        return m_InFlight;
    }

    bool RenderWorker::IsRunning() const {
        std::lock_guard lock(m_Mutex);
        return m_Thread.joinable() && m_State == RenderWorkerState::Running && !m_StopRequested;
    }

    bool RenderWorker::IsWorkerThread() const {
        return std::this_thread::get_id() == m_Thread.get_id();
    }

    bool RenderWorker::WaitUntilReady(uint32_t timeoutMs) {
        std::unique_lock lock(m_Mutex);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        m_StateCondition.wait_until(lock, deadline, [&] {
            return m_State != RenderWorkerState::Starting;
        });
        return m_State == RenderWorkerState::Running;
    }

    bool RenderWorker::WaitForAvailableSlot(uint32_t timeoutMs) {
        std::unique_lock lock(m_Mutex);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        return m_StateCondition.wait_until(lock, deadline, [&] {
            return m_StopRequested ||
                   m_State != RenderWorkerState::Running ||
                   m_InFlight < m_Config.QueueCapacity ||
                   !m_Results.empty();
        });
    }

    bool RenderWorker::DrainAndWait(uint32_t timeoutMs, bool discardQueued) {
        if (std::this_thread::get_id() == m_Thread.get_id()) {
            auto& dev = RHI::RHIDevice::Get();
            if (dev.IsNativeReady() && dev.GetState() != RHI::RHIDeviceState::Lost) {
                const bool ok = dev.WaitIdle(timeoutMs);
                dev.GetResources().CollectAfterDrain();
                return ok;
            }
            return true;
        }

        FrameQueue retired;
        RenderWorkerState stateAfterWait = RenderWorkerState::Stopped;
        bool threadRunning = false;
        {
            std::unique_lock lock(m_Mutex);
            threadRunning = m_Thread.joinable();
            if (!threadRunning) {
                lock.unlock();
                auto& dev = RHI::RHIDevice::Get();
                if (dev.IsNativeReady() && dev.IsOwnerThread() && dev.GetState() != RHI::RHIDeviceState::Lost) {
                    const bool ok = dev.WaitIdle(timeoutMs);
                    dev.GetResources().CollectAfterDrain();
                    return ok;
                }
                return true;
            }
            if (discardQueued && m_Frames && !m_Frames->empty()) {
                CancelPendingLocked(retired);
            }
        }
        if (!retired.empty()) {
            retired.clear();
            m_StateCondition.notify_all();
        }
        {
            std::unique_lock lock(m_Mutex);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
            const bool drained = m_StateCondition.wait_until(lock, deadline, [&] {
                const bool queueEmpty = (!m_Frames || m_Frames->empty());
                return (queueEmpty && !m_ExecutingFrame) ||
                       m_StopRequested ||
                       m_State == RenderWorkerState::DeviceLost ||
                       m_State == RenderWorkerState::Failed ||
                       m_State == RenderWorkerState::Stopped;
            });
            stateAfterWait = m_State;
            if (!drained) {
                return false;
            }
        }

        if (stateAfterWait == RenderWorkerState::Running ||
            stateAfterWait == RenderWorkerState::SurfaceRebuildRequired) {
            bool gpuIdle = true;
            const bool marshaled = MarshalToOwnerThread([&] {
                auto& dev = RHI::RHIDevice::Get();
                if (dev.IsNativeReady() && dev.GetState() != RHI::RHIDeviceState::Lost) {
                    gpuIdle = dev.WaitIdle(timeoutMs);
                    dev.GetResources().CollectAfterDrain();
                }
            });
            return marshaled && gpuIdle;
        }
        return true;
    }

    bool RenderWorker::Start(const RenderWorkerConfig& config) {
        if (!config.InitializeDevice && config.AdoptExistingDevice) {
            auto& dev = RHI::RHIDevice::Get();
            auto& svc = RenderService::Get();
            if (!dev.IsInitialized() || !dev.IsOwnerThread() || (svc.IsInitialized() && !svc.IsOwnerThread())) {
                return false;
            }
        }
        {
            std::lock_guard lock(m_Mutex);
            if (m_Thread.joinable() || m_OwnsDevice || m_State != RenderWorkerState::Stopped || !config.QueueCapacity ||
                !m_Results.empty() || (m_Frames && !m_Frames->empty())) return false;
            const size_t poolCap = static_cast<size_t>(config.QueueCapacity) + 2u;
            try {
                if (!m_Frames) m_Frames = std::make_unique<FrameQueue>();
                m_Frames->reserve(poolCap);
                m_Results.reserve(poolCap);
                m_FreeFrames.clear();
                m_FreeFrames.reserve(poolCap);
                m_FreeResults.clear();
                m_FreeResults.reserve(poolCap * 2u);
                m_RecycledWorlds.clear();
                m_RecycledWorlds.reserve(poolCap);
                for (size_t i = 0; i < poolCap; ++i) {
                    auto qf = std::make_unique<QueuedFrame>();
                    qf->Result = std::make_unique<RenderWorkerResult>();
                    qf->Cancelled = std::make_unique<RenderWorkerResult>();
                    m_FreeFrames.push_back(std::move(qf));
                    m_FreeResults.push_back(std::make_unique<RenderWorkerResult>());
                }
                m_LastError.reserve(192);
            } catch (...) {
                m_FreeFrames.clear();
                m_FreeResults.clear();
                m_RecycledWorlds.clear();
                return false;
            }
            m_Config = config;
            m_StopRequested = false;
            m_ExecutingFrame = false;
            m_OwnershipTransferred = false;
            m_ReleaseDeviceOnExit = false;
            m_AdoptedFromThread = (!config.InitializeDevice && config.AdoptExistingDevice)
                ? std::this_thread::get_id()
                : std::thread::id{};
            m_AcceptedFrames = 0;
            m_RejectedFrames = 0;
            m_InFlight = 0;
            m_LastError.clear();
            m_Results.clear();
            m_Frames->clear();
            ++m_StateEpoch;
            m_State = RenderWorkerState::Starting;
            try { m_Thread = std::thread(&RenderWorker::ThreadMain, this, config); }
            catch (...) {
                m_State = RenderWorkerState::Stopped;
                ++m_StateEpoch;
                m_FreeFrames.clear();
                m_FreeResults.clear();
                m_RecycledWorlds.clear();
                return false;
            }
        }
        m_StateCondition.notify_all();

        if (!config.InitializeDevice && config.AdoptExistingDevice) {
            const std::thread::id workerId = m_Thread.get_id();
            if (!RenderService::Get().TransferOwnerThread(workerId)) {
                {
                    std::lock_guard lock(m_Mutex);
                    m_LastError = "failed to transfer RHI/RenderService ownership to RenderWorker";
                    m_StopRequested = true;
                    m_State = RenderWorkerState::Draining;
                    ++m_StateEpoch;
                }
                m_StateCondition.notify_all();
                m_Condition.notify_all();
                Stop();
                return false;
            }
            {
                std::lock_guard lock(m_Mutex);
                m_OwnershipTransferred = true;
            }
            m_StateCondition.notify_all();
        }
        return true;
    }

    bool RenderWorker::AcquireRecycledWorld(RenderWorld& outWorld) {
        std::lock_guard lock(m_Mutex);
        if (m_RecycledWorlds.empty()) {
            return false;
        }
        outWorld = std::move(m_RecycledWorlds.back());
        m_RecycledWorlds.pop_back();
        return true;
    }

    void RenderWorker::CancelPendingLocked(FrameQueue& retired) {
        // Detach first, then move prebuilt terminal values into reserved slots.
        // No payload destruction or allocation occurs while admission is locked.
        if (!m_Frames || m_Frames->empty()) return;
        retired.swap(*m_Frames);
        for (auto& queued : retired) {
            queued->Cancelled->State = m_State == RenderWorkerState::Failed ? m_State : RenderWorkerState::Draining;
            queued->Cancelled->StateEpoch = m_StateEpoch;
            queued->Cancelled->Timings.PublishedAtNs = WorkerNowNs();
            m_Results.push_back(std::move(queued->Cancelled));
        }
    }

    void RenderWorker::CancelMarshaledLocked() {
        auto pending = std::move(m_MarshaledTasks);
        m_MarshaledTasks.clear();
        for (auto& task : pending) {
            if (!task) continue;
            std::lock_guard taskLock(task->Mutex);
            task->Executed = false;
            task->Done = true;
            task->CV.notify_all();
        }
    }

    bool RenderWorker::MarshalToOwnerThread(std::function<void()> taskFn) {
        if (!taskFn) return false;
        if (std::this_thread::get_id() == m_Thread.get_id()) {
            taskFn();
            return true;
        }
        auto task = std::make_shared<MarshaledTask>();
        task->Fn = std::move(taskFn);
        bool runDirectly = false;
        {
            std::lock_guard lock(m_Mutex);
            if (!m_Thread.joinable()) {
                runDirectly = RHI::RHIDevice::Get().IsOwnerThread();
                if (!runDirectly) return false;
            } else {
                const bool stateAllowsMarshal =
                    m_State == RenderWorkerState::Running ||
                    m_State == RenderWorkerState::Starting ||
                    m_State == RenderWorkerState::SurfaceRebuildRequired ||
                    (m_Config.AdoptExistingDevice && m_State == RenderWorkerState::DeviceLost);
                if (m_StopRequested || !stateAllowsMarshal) {
                    return false;
                }
                m_MarshaledTasks.push_back(task);
            }
        }
        if (runDirectly) {
            taskFn();
            return true;
        }
        m_Condition.notify_one();
        std::unique_lock taskLock(task->Mutex);
        task->CV.wait(taskLock, [&] { return task->Done; });
        return task->Executed;
    }

    void RenderWorker::Stop() {
        FrameQueue retired;
        {
            std::unique_lock lock(m_Mutex);
            if (!m_Thread.joinable()) {
                CancelMarshaledLocked();
                if (m_OwnsDevice) {
                    if (!RHI::RHIDevice::Get().IsOwnerThread()) { m_State = RenderWorkerState::Failed; m_StateCondition.notify_all(); return; }
                    m_StopRequested = true; m_State = RenderWorkerState::Draining; ++m_StateEpoch;
                    m_StateCondition.notify_all();
                    lock.unlock();
                    RenderService::Get().Shutdown();
                    const bool closed = RHI::RHIDevice::Get().Shutdown();
                    lock.lock();
                    if (!closed) { m_State = RenderWorkerState::Failed; ++m_StateEpoch; m_StateCondition.notify_all(); return; }
                    m_OwnsDevice = false;
                }
                if (m_State != RenderWorkerState::Stopped) ++m_StateEpoch;
                m_State = RenderWorkerState::Stopped;
                m_StateCondition.notify_all();
                return;
            }
            m_StopRequested = true;
            if (m_State != RenderWorkerState::Draining) ++m_StateEpoch;
            m_State = RenderWorkerState::Draining;
            CancelPendingLocked(retired);
            CancelMarshaledLocked();
        }
        m_StateCondition.notify_all();
        m_Condition.notify_all();
        retired.clear();
        m_Thread.join();
        FrameQueue retiredFreeFrames;
        std::vector<std::unique_ptr<RenderWorkerResult>> retiredFreeResults;
        std::vector<RenderWorld> retiredWorlds;
        {
            std::lock_guard lock(m_Mutex);
            const auto state = m_OwnsDevice ? RenderWorkerState::Failed : RenderWorkerState::Stopped;
            if (m_State != state) ++m_StateEpoch;
            m_State = state;
            retiredFreeFrames.swap(m_FreeFrames);
            retiredFreeResults.swap(m_FreeResults);
            retiredWorlds.swap(m_RecycledWorlds);
        }
        m_StateCondition.notify_all();
    }

    bool RenderWorker::StopAndReleaseDevice(std::thread::id nextOwner) {
        if (nextOwner == std::thread::id{} || std::this_thread::get_id() == m_Thread.get_id()) {
            return false;
        }
        {
            std::lock_guard lock(m_Mutex);
            if (!m_Thread.joinable()) {
                if (RHI::RHIDevice::Get().IsInitialized() && RHI::RHIDevice::Get().IsOwnerThread()) {
                    m_OwnsDevice = false;
                    return RenderService::Get().TransferOwnerThread(nextOwner);
                }
                return true;
            }
        }

        DrainAndWait(5000, true);

        bool transferred = false;
        const bool marshaled = MarshalToOwnerThread([&] {
            transferred = RenderService::Get().TransferOwnerThread(nextOwner);
        });
        if (!marshaled || !transferred) {
            return false;
        }

        {
            std::lock_guard lock(m_Mutex);
            m_ReleaseDeviceOnExit = true;
            m_OwnsDevice = false;
        }
        Stop();
        return true;
    }

    bool RenderWorker::Submit(RenderWorkerFrame frame) {
        std::lock_guard lock(m_Mutex);
        const bool invalidPhysics = frame.Request.PhysicsScene || HasAuxPhysicsScene(frame.PreMainViews) || HasAuxPhysicsScene(frame.PostMainViews);
        const bool invalidExternalTarget = !frame.AllowOwnerManagedTargets &&
            (frame.Request.ColorTarget || frame.Request.DepthTarget || frame.Request.ViewTargets);
        if (invalidPhysics || invalidExternalTarget || InvalidCapture(frame)) {
            ++m_RejectedFrames;
            if (m_LastError.empty()) m_LastError = InvalidCapture(frame) ? "CPU image export requires a worker-owned main view within the RGBA8 byte limit" :
                "worker frames require worker-created offscreen targets; external targets and PhysicsScene are rejected";
            return false;
        }
        if (m_State != RenderWorkerState::Running || m_StopRequested || m_InFlight >= m_Config.QueueCapacity) {
            ++m_RejectedFrames;
            return false;
        }
        std::unique_ptr<QueuedFrame> queued;
        if (!m_FreeFrames.empty()) {
            queued = std::move(m_FreeFrames.back());
            m_FreeFrames.pop_back();
        }
        auto takeResultSlot = [&]() -> std::unique_ptr<RenderWorkerResult> {
            if (!m_FreeResults.empty()) {
                auto ptr = std::move(m_FreeResults.back());
                m_FreeResults.pop_back();
                ptr->Result = {};
                ptr->Diagnostic.clear();
                ptr->Image.Width = 0;
                ptr->Image.Height = 0;
                ptr->Image.Rgba8.clear();
                ptr->Timings = {};
                ptr->DidMainView = false;
                return ptr;
            }
            return std::make_unique<RenderWorkerResult>();
        };
        try {
            if (!queued) {
                queued = std::make_unique<QueuedFrame>();
            }
            if (!queued->Result) {
                queued->Result = takeResultSlot();
            } else {
                queued->Result->Result = {};
                queued->Result->Diagnostic.clear();
                queued->Result->Image.Width = 0;
                queued->Result->Image.Height = 0;
                queued->Result->Image.Rgba8.clear();
                queued->Result->Timings = {};
                queued->Result->DidMainView = false;
            }
            if (!queued->Cancelled) {
                queued->Cancelled = takeResultSlot();
            } else {
                queued->Cancelled->Result = {};
                queued->Cancelled->Image.Width = 0;
                queued->Cancelled->Image.Height = 0;
                queued->Cancelled->Image.Rgba8.clear();
                queued->Cancelled->Timings = {};
                queued->Cancelled->DidMainView = false;
            }
            queued->Cancelled->RequestId = frame.RequestId;
            queued->Cancelled->Diagnostic = "render worker cancelled before completion";
            queued->Cancelled->Result.ErrorMessage = queued->Cancelled->Diagnostic;
        } catch (...) { ++m_RejectedFrames; return false; }
        queued->Frame = std::move(frame);
        queued->Result->Timings.Sequence = m_AcceptedFrames + 1;
        queued->Result->Timings.EnqueuedAtNs = WorkerNowNs();
        queued->Result->Timings.InFlightAtAdmission = static_cast<uint32_t>(m_InFlight + 1);
        queued->Cancelled->Timings = queued->Result->Timings;
        m_Frames->push_back(std::move(queued));
        ++m_AcceptedFrames;
        ++m_InFlight;
        m_Condition.notify_one();
        return true;
    }

    bool RenderWorker::Poll(RenderWorkerResult& result) {
        std::unique_ptr<RenderWorkerResult> recycled;
        {
            std::lock_guard lock(m_Mutex);
            if (m_Results.empty()) return false;
            recycled = std::move(m_Results.front());
            m_Results.erase(m_Results.begin());
            result = std::move(*recycled);
            recycled->Result = {};
            recycled->Diagnostic.clear();
            recycled->Image.Width = 0;
            recycled->Image.Height = 0;
            recycled->Image.Rgba8.clear();
            recycled->Timings = {};
            recycled->DidMainView = false;
            if (m_FreeResults.size() < static_cast<size_t>(m_Config.QueueCapacity) * 2u + 4u) {
                m_FreeResults.push_back(std::move(recycled));
            }
            if (m_InFlight) --m_InFlight;
        }
        m_StateCondition.notify_all();
        return true;
    }

    bool RenderWorker::RenderSynchronously(RenderWorkerFrame frame, RenderWorkerResult& result) {
        result = {};
        if (InvalidCapture(frame)) { result.Result.ErrorMessage = "Invalid synchronous RGBA8 export request"; return false; }
        if (m_Thread.joinable()) Stop();
        const auto state = GetState();
        if (state != RenderWorkerState::Stopped && state != RenderWorkerState::Failed) return false;
        bool initializedFallbackDevice = false;
        auto& device = RHI::RHIDevice::Get();
        if (!device.IsInitialized()) {
            if (!device.Init(m_Config.Device)) return false;
            initializedFallbackDevice = true;
            m_OwnsDevice = true;
        }
        auto& service = RenderService::Get();
        if (!service.Init()) {
            if (initializedFallbackDevice) {
                device.Shutdown();
                m_OwnsDevice = false;
            }
            return false;
        }
        result.RequestId = frame.RequestId;
        result.Timings.EnqueuedAtNs = result.Timings.StartedAtNs = WorkerNowNs();
        ExecuteWorkerFrame(service, frame, result);
        result.Timings.RenderFinishedAtNs = WorkerNowNs();
        if (result.Result.Success && frame.CaptureRgba8 &&
            !Detail::CaptureWorkerRgba8(service, result.Image, result.Result.CompletionToken)) {
            result.Result.Success = false; result.Result.CompletionToken = {};
            result.Result.ErrorMessage = "synchronous RGBA8 export failed";
        }
        frame.PostRenderCallback = {};
        frame.PreMainViews.clear();
        frame.PostMainViews.clear();
        frame.LeaseAnchor.reset();
        frame.World.ResetForReuse();
        frame.Request.ExtraDebugLines.clear();
        result.Timings.ExportFinishedAtNs = WorkerNowNs();
        result.State = GetState();
        result.StateEpoch = GetStateEpoch();
        result.Diagnostic = result.Result.ErrorMessage;
        result.Timings.PublishedAtNs = WorkerNowNs();
        return result.Result.Success;
    }

    void RenderWorker::ThreadMain(RenderWorkerConfig config) {
        JobSystem::ScopedExternalThread externalJobThread;
        RHI::RHIDevice* device = nullptr;
        RenderService* service = nullptr;
        std::unique_ptr<QueuedFrame> active;
        bool terminalPublished = false;
        try {
            device = &RHI::RHIDevice::Get();
            service = &RenderService::Get();
            if (!config.InitializeDevice) {
                if (!config.AdoptExistingDevice || !device->IsInitialized()) {
                    {
                        std::lock_guard lock(m_Mutex);
                        m_LastError = "RenderWorker requires InitializeDevice=true to establish worker-thread RHI ownership";
                        m_State = RenderWorkerState::Failed; ++m_StateEpoch;
                    }
                    m_StateCondition.notify_all();
                    return;
                }
                {
                    std::unique_lock lock(m_Mutex);
                    m_StateCondition.wait(lock, [&] { return m_StopRequested || m_OwnershipTransferred; });
                    if (m_StopRequested) {
                        m_State = RenderWorkerState::Stopped; ++m_StateEpoch;
                        m_StateCondition.notify_all();
                        return;
                    }
                }
                if (!device->IsOwnerThread()) {
                    std::lock_guard lock(m_Mutex);
                    m_LastError = "RenderWorker failed to adopt RHI device ownership";
                    m_State = RenderWorkerState::Failed; ++m_StateEpoch;
                    m_StateCondition.notify_all();
                    return;
                }
                m_OwnsDevice = true;
                device->MarkRenderWorkerOwnershipSupported();
                if (!service->Init()) throw std::runtime_error("RenderService initialization failed after device adoption");
            } else {
                if (device->IsInitialized()) {
                    {
                        std::lock_guard lock(m_Mutex);
                        m_LastError = "RenderWorker cannot attach to an RHI initialized by another thread";
                        m_State = RenderWorkerState::Failed; ++m_StateEpoch;
                    }
                    m_StateCondition.notify_all();
                    return;
                }
                if (!device->Init(config.Device)) {
                    {
                        std::lock_guard lock(m_Mutex);
                        m_LastError = "worker-thread RHI initialization failed";
                        m_State = RenderWorkerState::Failed; ++m_StateEpoch;
                    }
                    m_StateCondition.notify_all();
                    return;
                }
                m_OwnsDevice = true;
                device->MarkRenderWorkerOwnershipSupported();
                if (!service->Init()) throw std::runtime_error("RenderService initialization failed on worker thread");
            }
            SetState(RenderWorkerState::Running);
            for (;;) {
                FrameQueue retired;
                std::shared_ptr<MarshaledTask> marshaledTask;
                {
                    std::unique_lock lock(m_Mutex);
                    m_Condition.wait(lock, [&] {
                        return m_StopRequested || !m_MarshaledTasks.empty() || (m_Frames && !m_Frames->empty());
                    });
                    if (m_StopRequested) {
                        CancelPendingLocked(retired);
                        CancelMarshaledLocked();
                        break;
                    }
                    if (!m_MarshaledTasks.empty()) {
                        marshaledTask = std::move(m_MarshaledTasks.front());
                        m_MarshaledTasks.erase(m_MarshaledTasks.begin());
                    } else {
                        active = std::move(m_Frames->front());
                        m_Frames->erase(m_Frames->begin());
                        m_ExecutingFrame = true;
                        terminalPublished = false;
                    }
                }
                if (marshaledTask) {
                    bool executed = false;
                    try {
                        if (marshaledTask->Fn) {
                            marshaledTask->Fn();
                        }
                        executed = true;
                    } catch (...) {
                        executed = false;
                    }
                    {
                        std::lock_guard taskLock(marshaledTask->Mutex);
                        marshaledTask->Executed = executed;
                        marshaledTask->Done = true;
                        marshaledTask->CV.notify_all();
                    }
                    const auto rhiState = device->GetState();
                    if (rhiState == RHI::RHIDeviceState::Lost) {
                        SetState(RenderWorkerState::DeviceLost);
                    } else if (GetState() == RenderWorkerState::SurfaceRebuildRequired &&
                               rhiState == RHI::RHIDeviceState::Ready) {
                        SetState(RenderWorkerState::Running);
                    }
                    continue;
                }
                auto& result = *active->Result;
                result.RequestId = active->Frame.RequestId;
                result.Timings.StartedAtNs = WorkerNowNs();
                ExecuteWorkerFrame(*service, active->Frame, result);
                result.Timings.RenderFinishedAtNs = WorkerNowNs();
                if (result.Result.Success && active->Frame.CaptureRgba8 &&
                    !Detail::CaptureWorkerRgba8(*service, result.Image, result.Result.CompletionToken)) {
                    result.Result.Success = false; result.Result.CompletionToken = {};
                    result.Result.ErrorMessage = "render worker RGBA8 export failed";
                }
                result.Timings.ExportFinishedAtNs = WorkerNowNs();
                const auto ownership = service->GetOwnershipReport();
                if (ownership.RHIState.State == RHI::RHIDeviceState::Lost) SetState(RenderWorkerState::DeviceLost);
                else if (ownership.RHIState.State == RHI::RHIDeviceState::SurfaceRebuildRequired) SetState(RenderWorkerState::SurfaceRebuildRequired);
                else if (ownership.RHIState.State == RHI::RHIDeviceState::Stopping) SetState(RenderWorkerState::Draining);
                else SetState(RenderWorkerState::Running);
                result.State = GetState(); result.StateEpoch = GetStateEpoch();
                result.Diagnostic = result.Result.ErrorMessage;
                const bool successfulProbe = result.Result.Success;
                // Release frame payloads (including ImGui snapshots and code/UI leases)
                // outside lock BEFORE DrainAndWait/Poll can observe completion.
                active->Frame.PostRenderCallback = {};
                active->Frame.PreMainViews.clear();
                active->Frame.PostMainViews.clear();
                active->Frame.LeaseAnchor.reset();
                active->Frame.World.ResetForReuse();
                active->Frame.Request.ExtraDebugLines.clear();

                bool stop = false;
                bool discardForRebuild = false;
                {
                    std::lock_guard lock(m_Mutex);
                    m_ExecutingFrame = false;
                    if (!result.Result.Success && m_LastError.empty()) m_LastError = result.Result.ErrorMessage;
                    result.Timings.PublishedAtNs = WorkerNowNs();
                    m_Results.push_back(std::move(active->Result)); terminalPublished = true;
                    if (successfulProbe) device->MarkRenderWorkerOwnershipSupported();
                    stop = (!config.AdoptExistingDevice && m_State == RenderWorkerState::DeviceLost) ||
                           m_State == RenderWorkerState::Draining;
                    discardForRebuild = (m_State == RenderWorkerState::SurfaceRebuildRequired);
                    if (stop) {
                        CancelPendingLocked(retired);
                        CancelMarshaledLocked();
                    } else if (m_State == RenderWorkerState::DeviceLost || discardForRebuild) {
                        CancelPendingLocked(retired);
                    }
                    if (m_RecycledWorlds.size() < static_cast<size_t>(config.QueueCapacity) + 2u) {
                        m_RecycledWorlds.push_back(std::move(active->Frame.World));
                    }
                    if (!m_FreeResults.empty()) {
                        active->Result = std::move(m_FreeResults.back());
                        m_FreeResults.pop_back();
                    }
                    if (!active->Cancelled && !m_FreeResults.empty()) {
                        active->Cancelled = std::move(m_FreeResults.back());
                        m_FreeResults.pop_back();
                    }
                    if (m_FreeFrames.size() < static_cast<size_t>(config.QueueCapacity) + 2u) {
                        m_FreeFrames.push_back(std::move(active));
                    }
                }
                retired.clear();
                active.reset();
                m_StateCondition.notify_all();
                if (stop) break;
            }
        } catch (...) {
            FrameQueue retired;
            {
                std::lock_guard lock(m_Mutex);
                m_ExecutingFrame = false;
                if (m_LastError.empty()) m_LastError = "render worker exception; pending work cancelled";
                m_State = RenderWorkerState::Failed; ++m_StateEpoch;
                if (active && !terminalPublished) {
                    active->Cancelled->Timings = active->Result->Timings;
                    active->Cancelled->State = m_State; active->Cancelled->StateEpoch = m_StateEpoch;
                    active->Cancelled->Timings.PublishedAtNs = WorkerNowNs();
                    m_Results.push_back(std::move(active->Cancelled));
                }
                CancelPendingLocked(retired);
                CancelMarshaledLocked();
            }
            retired.clear();
            m_StateCondition.notify_all();
        }
        active.reset();
        bool releaseWithoutShutdown = false;
        {
            std::lock_guard lock(m_Mutex);
            releaseWithoutShutdown = m_ReleaseDeviceOnExit;
        }
        if (!releaseWithoutShutdown) {
            if (config.AdoptExistingDevice) {
                std::thread::id returnToThread;
                {
                    std::lock_guard lock(m_Mutex);
                    returnToThread = m_AdoptedFromThread;
                }
                if (service && device && device->IsOwnerThread() && returnToThread != std::thread::id{}) {
                    (void)service->TransferOwnerThread(returnToThread);
                }
                m_OwnsDevice = false;
            } else {
                if (service) service->Shutdown();
                if (m_OwnsDevice && device) {
                    if (!device->Shutdown()) {
                        std::lock_guard lock(m_Mutex);
                        if (m_LastError.empty()) m_LastError = "render worker shutdown retained unresolved native owners";
                        m_State = RenderWorkerState::Failed; ++m_StateEpoch;
                        m_StateCondition.notify_all();
                        return;
                    }
                    m_OwnsDevice = false;
                }
            }
        }
        SetState(RenderWorkerState::Stopped);
    }

}
