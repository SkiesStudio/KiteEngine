#pragma once

#include <Kite/UUID.hpp>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Kite {
    class SceneData;
    struct SimulationDecision;

    struct ScheduledTaskKey {
        UUID EntityUUID{0};
        UUID SlotID{0};
        std::string Name;
        bool operator==(const ScheduledTaskKey&) const = default;
    };

    struct ScheduledTaskKeyHash {
        size_t operator()(const ScheduledTaskKey& key) const noexcept {
            size_t hash = std::hash<UUID>{}(key.EntityUUID);
            hash ^= std::hash<UUID>{}(key.SlotID) + 0x9e3779b9u + (hash << 6) + (hash >> 2);
            hash ^= std::hash<std::string>{}(key.Name) + 0x9e3779b9u + (hash << 6) + (hash >> 2);
            return hash;
        }
    };

    struct SchedulerTaskInfo {
        uint64_t NextDueTick = 0;
        uint32_t IntervalTicks = 1;
        uint32_t MaxDeferralTicks = 0;
        int32_t ExecutionOrder = 0;
    };

    class SceneScheduler {
    public:
        explicit SceneScheduler(SceneData& scene);
        ~SceneScheduler();
        SceneScheduler(const SceneScheduler&) = delete;
        SceneScheduler& operator=(const SceneScheduler&) = delete;

        bool Register(const ScheduledTaskKey& key, uint32_t intervalTicks, uint32_t maxDeferralTicks,
            int32_t executionOrder, std::function<void(uint64_t)> callback);
        bool Cancel(const ScheduledTaskKey& key);
        void PurgeOwner(UUID entityUUID, UUID slotID = UUID(0));
        void OnEntityDecisionChanged(UUID entityUUID, const SimulationDecision& decision, uint64_t currentTick);
        void SetWorkBudgetPerTick(uint32_t maxTasksPerTick) { m_WorkBudgetPerTick = maxTasksPerTick; }
        uint32_t GetWorkBudgetPerTick() const { return m_WorkBudgetPerTick; }
        void Reset();
        void Dispatch(uint64_t tick);

        size_t GetTaskCount() const { return m_TasksById.size(); }
        uint64_t GetDispatchCount() const { return m_DispatchCount; }
        uint64_t GetLastMaxLateness() const { return m_LastMaxLateness; }
        uint64_t GetDeferredCount() const { return m_DeferredCount; }
        uint64_t GetLastDeferredCount() const { return m_LastDeferredCount; }

    private:
        struct Task {
            uint64_t TaskID = 0;
            uint64_t ScheduleGen = 1;
            ScheduledTaskKey Key;
            SchedulerTaskInfo Info;
            uint32_t BaseIntervalTicks = 1;
            uint64_t OriginalDueTick = 0;
            uint64_t LastRunTick = 0;
            std::function<void(uint64_t)> Callback;
            uint64_t RegistrationOrder = 0;
            bool Suspended = false;
        };

        struct DueEntry {
            uint64_t TaskID = 0;
            uint64_t ScheduleGen = 0;
        };

        struct DeferredOp {
            enum class Kind : uint8_t { Register, Cancel, PurgeOwner, DecisionChanged };
            Kind Type = Kind::Cancel;
            ScheduledTaskKey Key;
            uint32_t IntervalTicks = 1;
            uint32_t MaxDeferralTicks = 0;
            int32_t ExecutionOrder = 0;
            std::function<void(uint64_t)> Callback;
            UUID EntityUUID{0};
            UUID SlotID{0};
            uint64_t Tick = 0;
            uint32_t DecisionIntervalTicks = 1;
            uint32_t DecisionMaxDeferralTicks = 0;
        };

        void ApplyRegister(const ScheduledTaskKey& key, uint32_t intervalTicks, uint32_t maxDeferralTicks,
            int32_t executionOrder, std::function<void(uint64_t)> callback);
        bool ApplyCancel(const ScheduledTaskKey& key);
        void ApplyPurgeOwner(UUID entityUUID, UUID slotID);
        void ApplyDecisionChanged(UUID entityUUID, uint32_t decisionIntervalTicks,
            uint32_t decisionMaxDeferralTicks, uint64_t currentTick);
        void EnqueueDue(Task& task, uint64_t dueTick);
        void EraseTaskById(uint64_t taskId);
        void FlushDeferredOps();

        SceneData& m_Scene;
        std::unordered_map<uint64_t, Task> m_TasksById;
        std::unordered_map<ScheduledTaskKey, uint64_t, ScheduledTaskKeyHash> m_KeyToId;
        std::unordered_map<UUID, std::vector<uint64_t>> m_EntityTasks;
        std::map<uint64_t, std::vector<DueEntry>> m_DueBuckets;
        std::unordered_set<uint64_t> m_PendingCancels;
        std::vector<DeferredOp> m_DeferredOps;
        uint64_t m_NextTaskId = 1;
        uint64_t m_RegistrationOrder = 0;
        uint64_t m_DispatchCount = 0;
        uint64_t m_LastMaxLateness = 0;
        uint64_t m_DeferredCount = 0;
        uint64_t m_LastDeferredCount = 0;
        uint32_t m_WorkBudgetPerTick = 0;
        bool m_Dispatching = false;
    };
}
