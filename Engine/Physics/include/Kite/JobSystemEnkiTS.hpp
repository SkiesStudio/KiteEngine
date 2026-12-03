#pragma once
#include <Kite/Export.hpp>

#include <Kite/Types.hpp>
#include <Kite/JobSystem.hpp>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Core/JobSystemWithBarrier.h>
#include <Jolt/Core/FixedSizeFreeList.h>

#include <TaskScheduler.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

namespace Kite {

    /// Implementation of JPH::JobSystem bridging Jolt Physics tasks into Kite's unified enkiTS JobSystem.
    /// Eliminates thread oversubscription by routing constraint solving, collision detection, and island
    /// building into Kite::JobSystem worker threads instead of maintaining a separate OS thread pool.
    class JobSystemEnkiTS final : public JPH::JobSystemWithBarrier {
    public:
        JPH_OVERRIDE_NEW_DELETE

        /// Stable owned submission record passed to enkiTS.
        /// Has a permanent stable memory address; lifetime is decoupled from JPH::Job slot allocation.
        class PhysicsTaskRecord : public enki::ITaskSet {
        public:
            PhysicsTaskRecord() : enki::ITaskSet(1) {}

            void ExecuteRange(enki::TaskSetPartition range, uint32_t threadnum) override;
            void ExecuteSynchronous();

            JobSystemEnkiTS* m_Owner = nullptr;
            Job* m_Job = nullptr;
            size_t m_InFlightIndex = SIZE_MAX;
            std::atomic<bool> m_BodyCompleted{false};
            std::atomic<bool> m_Published{false};
        };

        KITE_API explicit JobSystemEnkiTS(JPH::uint inMaxJobs = JPH::cMaxPhysicsJobs, JPH::uint inMaxBarriers = JPH::cMaxPhysicsBarriers);
        KITE_API virtual ~JobSystemEnkiTS() override;

        KITE_API void Init(JPH::uint inMaxJobs, JPH::uint inMaxBarriers);

        // JPH::JobSystem interface overrides
        KITE_API virtual int GetMaxConcurrency() const override;
        KITE_API virtual JPH::JobHandle CreateJob(const char* inName, JPH::ColorArg inColor, const JobFunction& inJobFunction, JPH::uint32 inNumDependencies = 0) override;
        KITE_API virtual void WaitForJobs(Barrier* inBarrier) override;

        // Metrics and lifecycle inspection for verification
        KITE_API u32 GetLiveTaskCount() const;
        KITE_API u32 GetAllocatedTaskCount() const;
        KITE_API u32 GetAllocatedHighWaterMark() const;
        KITE_API bool WaitForLiveTasks(std::chrono::milliseconds timeout = std::chrono::milliseconds(2000));

        // Explicit shutdown and disposal control
        KITE_API void Shutdown();
        bool IsShutdown() const { return m_IsShutdown.load(std::memory_order_acquire); }

    protected:
        KITE_API virtual void QueueJob(Job* inJob) override;
        KITE_API virtual void QueueJobs(Job** inJobs, JPH::uint inNumJobs) override;
        KITE_API virtual void FreeJob(Job* inJob) override;

    private:
        friend class PhysicsTaskRecord;

        KITE_API void OnTaskBodyCompleted(PhysicsTaskRecord* record);
        KITE_API void EnqueueDeferredJob(Job* job);
        KITE_API void DrainDeferredJobs();
        KITE_API PhysicsTaskRecord* AcquireRecordLocked();
        KITE_API void DrainPendingReclaimLocked();
        KITE_API void ReclaimRecordLocked(PhysicsTaskRecord* record);
        KITE_API void ReclaimRecordSynchronous(PhysicsTaskRecord* record);

        class EnkiJob : public Job {
        public:
            using Job::Job;
        };

        using AvailableJobs = JPH::FixedSizeFreeList<EnkiJob>;
        AvailableJobs m_Jobs;

        JPH::uint32 m_MaxJobs = 0;

        // Thread-safe stable submission record pool (contiguous pre-allocated block + overflow)
        mutable std::mutex m_PoolMutex;
        std::unique_ptr<PhysicsTaskRecord[]> m_PreallocatedBlock;
        u32 m_PreallocatedCapacity = 0;
        u32 m_PreallocatedNextIndex = 0;
        std::vector<std::unique_ptr<PhysicsTaskRecord>> m_OverflowRecords;
        std::vector<PhysicsTaskRecord*> m_FreeRecords;
        std::vector<PhysicsTaskRecord*> m_PendingReclaim;
        std::vector<PhysicsTaskRecord*> m_InFlightRecords;
        std::vector<Job*> m_DeferredJobs;

        std::atomic<u32> m_LiveTaskCount{0};
        std::atomic<u32> m_AllocatedHighWaterMark{0};
        std::atomic<bool> m_IsShutdown{false};
    };

}
