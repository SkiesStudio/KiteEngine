#include <Kite/JobSystemEnkiTS.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/Log.hpp>

#include <thread>
#include <chrono>
#include <algorithm>
#include <exception>

namespace Kite {

    static thread_local uint32_t t_InJobScope = 0;

    // --- PhysicsTaskRecord Implementation ---

    void JobSystemEnkiTS::PhysicsTaskRecord::ExecuteRange(enki::TaskSetPartition range, uint32_t threadnum) {
        (void)range;
        (void)threadnum;
        Detail::TaskExecutionScope scope;
        if (t_InJobScope > 0) {
            // EnkiTS can synchronously execute an enqueued task inline when its lockless pipe backs up.
            // Never nest a Jolt job on a thread already holding BodyAccess::Grant; defer until clean unwinding.
            if (m_Job) {
                Job* job = m_Job;
                m_Job = nullptr;
                if (m_Owner) {
                    m_Owner->EnqueueDeferredJob(job);
                } else {
                    job->Release();
                }
            }
            m_BodyCompleted.store(true, std::memory_order_release);
            if (m_Owner) {
                m_Owner->OnTaskBodyCompleted(this);
            }
            return;
        }
        if (m_Job) {
            Job* job = m_Job;
            m_Job = nullptr;
            job->Execute();
            job->Release();
        }
        if (m_Owner && t_InJobScope == 0) {
            m_Owner->DrainDeferredJobs();
        }
        m_BodyCompleted.store(true, std::memory_order_release);
        if (m_Owner) {
            m_Owner->OnTaskBodyCompleted(this);
        }
    }

    void JobSystemEnkiTS::PhysicsTaskRecord::ExecuteSynchronous() {
        if (m_Job) {
            Job* job = m_Job;
            m_Job = nullptr;
            job->Execute();
            job->Release();
        }
        m_BodyCompleted.store(true, std::memory_order_release);
    }

    // --- JobSystemEnkiTS Implementation ---

    JobSystemEnkiTS::JobSystemEnkiTS(JPH::uint inMaxJobs, JPH::uint inMaxBarriers) {
        Init(inMaxJobs, inMaxBarriers);
    }

    JobSystemEnkiTS::~JobSystemEnkiTS() {
        if (!Kite::JobSystem::IsMainThread() || t_InJobScope > 0 || Kite::JobSystem::GetActiveTaskDepth() > 0) {
            KITE_CORE_ERROR("JobSystemEnkiTS destructor called from non-owner thread or worker task!");
            std::terminate(); // Returning would free records that executing jobs still own.
        }
        Shutdown();
    }

    void JobSystemEnkiTS::Shutdown() {
        if (!Kite::JobSystem::IsMainThread() || t_InJobScope > 0 || Kite::JobSystem::GetActiveTaskDepth() > 0) {
            KITE_CORE_ERROR("JobSystemEnkiTS::Shutdown() rejected: called from non-owner thread or worker task!");
            return;
        }

        m_IsShutdown.store(true, std::memory_order_release);

        while (!WaitForLiveTasks(std::chrono::milliseconds(2000))) {
            KITE_CORE_ERROR("JobSystemEnkiTS drain is still waiting for live submissions; retaining their storage");
        }
    }

    void JobSystemEnkiTS::Init(JPH::uint inMaxJobs, JPH::uint inMaxBarriers) {
        JobSystemWithBarrier::Init(inMaxBarriers);

        m_MaxJobs = inMaxJobs;

        JPH::uint32 pageSize = inMaxJobs;
        if (!JPH::IsPowerOf2(pageSize)) {
            pageSize = JPH::GetNextPowerOf2(pageSize);
        }
        m_Jobs.Init(inMaxJobs, pageSize);

        {
            std::lock_guard<std::mutex> lock(m_PoolMutex);
            m_PreallocatedCapacity = std::min<u32>(inMaxJobs, 1024u);
            m_PreallocatedBlock = m_PreallocatedCapacity > 0
                ? std::make_unique<PhysicsTaskRecord[]>(m_PreallocatedCapacity)
                : nullptr;
            m_PreallocatedNextIndex = 0;
            m_OverflowRecords.clear();
            m_FreeRecords.clear();
            m_FreeRecords.reserve(m_PreallocatedCapacity);
            m_PendingReclaim.clear();
            m_PendingReclaim.reserve(m_PreallocatedCapacity);
            m_InFlightRecords.clear();
            m_InFlightRecords.reserve(m_PreallocatedCapacity);
            m_DeferredJobs.clear();
        }

        KITE_CORE_INFO("JobSystemEnkiTS initialized (MaxJobs: {0}, MaxBarriers: {1}, PreallocatedPool: {2}, Concurrency: {3})",
            inMaxJobs, inMaxBarriers, m_PreallocatedCapacity, GetMaxConcurrency());
    }

    int JobSystemEnkiTS::GetMaxConcurrency() const {
        if (!Kite::JobSystem::IsInitialized()) {
            return static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
        }
        return static_cast<int>(Kite::JobSystem::GetTotalThreadCount());
    }

    JPH::JobHandle JobSystemEnkiTS::CreateJob(const char* inName, JPH::ColorArg inColor, const JobFunction& inJobFunction, JPH::uint32 inNumDependencies) {
        if (m_IsShutdown.load(std::memory_order_acquire) && t_InJobScope == 0) {
            KITE_CORE_WARN("JobSystemEnkiTS::CreateJob rejected: bridge is shut down!");
            return JPH::JobHandle();
        }

        JobFunction wrappedFunction = [this, inJobFunction] {
            struct JobScope {
                JobScope() { t_InJobScope++; }
                ~JobScope() { t_InJobScope--; }
            };
            {
                JobScope scope;
                inJobFunction();
            }
            if (t_InJobScope == 0) {
                DrainDeferredJobs();
            }
        };

        auto index = m_Jobs.ConstructObject(inName, inColor, this, wrappedFunction, inNumDependencies);
        if (index == AvailableJobs::cInvalidObjectIndex && Kite::JobSystem::IsMainThread() &&
            Kite::JobSystem::GetActiveTaskDepth() == 0 && t_InJobScope == 0) {
            // Jolt can finish a barrier by executing its jobs itself while their
            // enki wrappers are still queued and retain job-slot references.
            // Drain those physics wrappers before diagnosing genuine capacity
            // exhaustion. Never steal unrelated work or spin on held handles.
            if (GetLiveTaskCount() > 0) WaitForLiveTasks();
            // Even a zero count needs a retry: the last wrapper may have freed
            // its slot between the failed allocation and the live-count query.
            index = m_Jobs.ConstructObject(inName, inColor, this, wrappedFunction, inNumDependencies);
        }
        if (index == AvailableJobs::cInvalidObjectIndex) {
            KITE_CORE_ERROR("JobSystemEnkiTS job capacity exhausted ({0}); submission rejected", m_MaxJobs);
            return {};
        }

        EnkiJob* job = &m_Jobs.Get(index);

        // Construct handle to keep a reference
        JPH::JobHandle handle(job);

        // If no dependencies, immediately queue the job
        if (inNumDependencies == 0)
            QueueJob(job);

        return handle;
    }

    void JobSystemEnkiTS::QueueJob(Job* inJob) {
        QueueJobs(&inJob, 1);
    }

    void JobSystemEnkiTS::QueueJobs(Job** inJobs, JPH::uint inNumJobs) {
        if (inNumJobs == 0) return;

        // With no dedicated worker, run only this physics job synchronously without worker admission.
        const bool synchronous = !Kite::JobSystem::IsInitialized() ||
                                 Kite::JobSystem::GetDedicatedWorkerThreadCount() == 0;

        if (synchronous) {
            for (JPH::uint i = 0; i < inNumJobs; ++i) {
                Job* job = inJobs[i];
                job->AddRef();
                if (t_InJobScope > 0) {
                    EnqueueDeferredJob(job);
                    continue;
                }
                PhysicsTaskRecord* record = nullptr;
                {
                    std::lock_guard<std::mutex> lock(m_PoolMutex);
                    DrainPendingReclaimLocked();
                    record = AcquireRecordLocked();
                }
                record->m_Job = job;
                record->ExecuteSynchronous();
                ReclaimRecordSynchronous(record);
            }
            if (t_InJobScope == 0) {
                DrainDeferredJobs();
            }
            return;
        }

        // Batch-acquire records under one mutex lock instead of locking per job.
        for (JPH::uint offset = 0; offset < inNumJobs; ) {
            constexpr JPH::uint kBatchMax = 64u;
            PhysicsTaskRecord* batchRecords[kBatchMax]{};
            const JPH::uint batchCount = std::min<JPH::uint>(inNumJobs - offset, kBatchMax);

            {
                std::lock_guard<std::mutex> lock(m_PoolMutex);
                DrainPendingReclaimLocked();
                for (JPH::uint b = 0; b < batchCount; ++b) {
                    batchRecords[b] = AcquireRecordLocked();
                }
            }

            for (JPH::uint b = 0; b < batchCount; ++b) {
                Job* job = inJobs[offset + b];
                job->AddRef();
                PhysicsTaskRecord* record = batchRecords[b];
                record->m_Job = job;

                if (!Kite::JobSystem::TryAdmitPhysicsTaskSet(record)) {
                    if (t_InJobScope > 0) {
                        record->m_Job = nullptr;
                        EnqueueDeferredJob(job);
                    } else {
                        record->ExecuteSynchronous();
                    }
                    ReclaimRecordSynchronous(record);
                } else {
                    record->m_Published.store(true, std::memory_order_release);
                }
            }
            offset += batchCount;
        }
        if (t_InJobScope == 0) {
            DrainDeferredJobs();
        }
    }

    void JobSystemEnkiTS::FreeJob(Job* inJob) {
        m_Jobs.DestructObject(static_cast<EnkiJob*>(inJob));
    }

    void JobSystemEnkiTS::WaitForJobs(Barrier* inBarrier) {
        JobSystemWithBarrier::WaitForJobs(inBarrier);

        if (t_InJobScope == 0) {
            DrainDeferredJobs();
        }

        std::lock_guard<std::mutex> lock(m_PoolMutex);
        DrainPendingReclaimLocked();
    }

    void JobSystemEnkiTS::OnTaskBodyCompleted(PhysicsTaskRecord* record) {
        std::lock_guard<std::mutex> lock(m_PoolMutex);
        m_PendingReclaim.push_back(record);
    }

    void JobSystemEnkiTS::EnqueueDeferredJob(Job* job) {
        if (!job) return;
        std::lock_guard<std::mutex> lock(m_PoolMutex);
        m_DeferredJobs.push_back(job);
    }

    void JobSystemEnkiTS::DrainDeferredJobs() {
        static thread_local bool t_DrainingDeferred = false;
        if (t_DrainingDeferred || t_InJobScope > 0) {
            return;
        }
        struct DrainGuard {
            bool& Flag;
            explicit DrainGuard(bool& f) : Flag(f) { Flag = true; }
            ~DrainGuard() { Flag = false; }
        } guard(t_DrainingDeferred);

        while (t_InJobScope == 0) {
            Job* deferred = nullptr;
            {
                std::lock_guard<std::mutex> lock(m_PoolMutex);
                if (m_DeferredJobs.empty()) {
                    break;
                }
                deferred = m_DeferredJobs.back();
                m_DeferredJobs.pop_back();
            }
            if (deferred) {
                deferred->Execute();
                deferred->Release();
            }
        }
    }

    JobSystemEnkiTS::PhysicsTaskRecord* JobSystemEnkiTS::AcquireRecordLocked() {
        PhysicsTaskRecord* record = nullptr;
        if (!m_FreeRecords.empty()) {
            record = m_FreeRecords.back();
            m_FreeRecords.pop_back();
        } else if (m_PreallocatedBlock && m_PreallocatedNextIndex < m_PreallocatedCapacity) {
            record = &m_PreallocatedBlock[m_PreallocatedNextIndex++];
        } else {
            auto newRec = std::make_unique<PhysicsTaskRecord>();
            record = newRec.get();
            m_OverflowRecords.push_back(std::move(newRec));
        }

        const u32 live = m_LiveTaskCount.fetch_add(1, std::memory_order_relaxed) + 1;
        u32 currentHw = m_AllocatedHighWaterMark.load(std::memory_order_relaxed);
        while (live > currentHw && !m_AllocatedHighWaterMark.compare_exchange_weak(currentHw, live, std::memory_order_relaxed)) {
        }

        record->m_Owner = this;
        record->m_Job = nullptr;
        record->m_BodyCompleted.store(false, std::memory_order_relaxed);
        record->m_Published.store(false, std::memory_order_relaxed);
        record->m_InFlightIndex = m_InFlightRecords.size();
        m_InFlightRecords.push_back(record);
        return record;
    }

    void JobSystemEnkiTS::ReclaimRecordLocked(PhysicsTaskRecord* record) {
        const size_t idx = record->m_InFlightIndex;
        if (idx < m_InFlightRecords.size() && m_InFlightRecords[idx] == record) {
            PhysicsTaskRecord* back = m_InFlightRecords.back();
            m_InFlightRecords[idx] = back;
            back->m_InFlightIndex = idx;
            m_InFlightRecords.pop_back();
        }
        record->m_InFlightIndex = SIZE_MAX;
        record->m_Job = nullptr;
        record->m_BodyCompleted.store(false, std::memory_order_relaxed);
        m_FreeRecords.push_back(record);
        m_LiveTaskCount.fetch_sub(1, std::memory_order_release);
    }

    void JobSystemEnkiTS::DrainPendingReclaimLocked() {
        if (m_PendingReclaim.empty()) return;

        // O(N) in-place compaction eliminates O(N^2) vector::erase shifts.
        size_t writeIdx = 0;
        for (size_t i = 0; i < m_PendingReclaim.size(); ++i) {
            PhysicsTaskRecord* record = m_PendingReclaim[i];
            if (record->m_Published.load(std::memory_order_acquire) && record->GetIsComplete()) {
                ReclaimRecordLocked(record);
            } else {
                m_PendingReclaim[writeIdx++] = record;
            }
        }
        m_PendingReclaim.resize(writeIdx);
    }

    void JobSystemEnkiTS::ReclaimRecordSynchronous(PhysicsTaskRecord* record) {
        std::lock_guard<std::mutex> lock(m_PoolMutex);
        ReclaimRecordLocked(record);
    }

    u32 JobSystemEnkiTS::GetLiveTaskCount() const {
        std::lock_guard<std::mutex> lock(m_PoolMutex);
        const_cast<JobSystemEnkiTS*>(this)->DrainPendingReclaimLocked();
        return m_LiveTaskCount.load(std::memory_order_relaxed);
    }

    u32 JobSystemEnkiTS::GetAllocatedTaskCount() const {
        std::lock_guard<std::mutex> lock(m_PoolMutex);
        return m_PreallocatedNextIndex + static_cast<u32>(m_OverflowRecords.size());
    }

    u32 JobSystemEnkiTS::GetAllocatedHighWaterMark() const {
        return m_AllocatedHighWaterMark.load(std::memory_order_relaxed);
    }

    bool JobSystemEnkiTS::WaitForLiveTasks(std::chrono::milliseconds timeout) {
        if (!Kite::JobSystem::IsMainThread() || t_InJobScope > 0 || Kite::JobSystem::GetActiveTaskDepth() > 0) return false;
        const auto start = std::chrono::steady_clock::now();
        DrainDeferredJobs();
        while (GetLiveTaskCount() > 0) {
            DrainDeferredJobs();
            if (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start) > timeout) {
                return false;
            }
            PhysicsTaskRecord* pending = nullptr;
            {
                std::lock_guard<std::mutex> lock(m_PoolMutex);
                for (PhysicsTaskRecord* record : m_InFlightRecords) {
                    if (record->m_Published.load(std::memory_order_acquire) && !record->GetIsComplete()) {
                        pending = record;
                        break;
                    }
                }
            }
            // The reserved high lane contains only physics wrappers. It cannot
            // steal general work even when every dedicated worker is occupied.
            if (pending) Kite::JobSystem::WaitPhysicsTask(pending);
            else std::this_thread::yield();
        }
        DrainDeferredJobs();
        return true;
    }

}
