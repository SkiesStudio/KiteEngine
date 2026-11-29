#pragma once

#include <Axle/UUID.hpp>
#include <cstdint>
#include <functional>
#include <tuple>
#include <string>
#include <unordered_map>
#include <vector>

namespace Axle {
    class SceneData;
    class ScriptableEntity;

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
        void Reset();
        void Dispatch(uint64_t tick);

        size_t GetTaskCount() const { return m_Tasks.size(); }
        uint64_t GetDispatchCount() const { return m_DispatchCount; }
        uint64_t GetLastMaxLateness() const { return m_LastMaxLateness; }

    private:
        struct Task {
            ScheduledTaskKey Key;
            SchedulerTaskInfo Info;
            std::function<void(uint64_t)> Callback;
            uint64_t RegistrationOrder = 0;
        };

        SceneData& m_Scene;
        std::unordered_map<ScheduledTaskKey, Task, ScheduledTaskKeyHash> m_Tasks;
        std::vector<ScheduledTaskKey> m_DeferredCancels;
        uint64_t m_RegistrationOrder = 0;
        uint64_t m_DispatchCount = 0;
        uint64_t m_LastMaxLateness = 0;
        bool m_Dispatching = false;
    };
}
