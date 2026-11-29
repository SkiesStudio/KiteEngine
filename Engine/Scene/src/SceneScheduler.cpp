#include <Axle/SceneScheduler.hpp>

#include <Axle/Scene.hpp>
#include <Axle/SceneSignificance.hpp>
#include <algorithm>
#include <limits>
#include <tuple>

namespace Axle {
    SceneScheduler::SceneScheduler(SceneData& scene) : m_Scene(scene) {}
    SceneScheduler::~SceneScheduler() = default;

    bool SceneScheduler::Register(const ScheduledTaskKey& key, uint32_t intervalTicks,
        uint32_t maxDeferralTicks, int32_t executionOrder, std::function<void(uint64_t)> callback) {
        if (static_cast<uint64_t>(key.EntityUUID) == 0 || static_cast<uint64_t>(key.SlotID) == 0 ||
            key.Name.empty() || intervalTicks == 0 || !callback) return false;
        auto existing = m_Tasks.find(key);
        Task task{
            key,
            {1 + (std::hash<UUID>{}(key.EntityUUID) % intervalTicks), intervalTicks,
                maxDeferralTicks, executionOrder},
            std::move(callback),
            ++m_RegistrationOrder
        };
        if (existing != m_Tasks.end()) {
            existing->second = std::move(task);
        } else {
            m_Tasks.emplace(key, std::move(task));
        }
        return true;
    }

    bool SceneScheduler::Cancel(const ScheduledTaskKey& key) {
        if (m_Dispatching) {
            m_DeferredCancels.push_back(key);
            return true;
        }
        return m_Tasks.erase(key) != 0;
    }

    void SceneScheduler::PurgeOwner(UUID entityUUID, UUID slotID) {
        for (auto it = m_Tasks.begin(); it != m_Tasks.end();) {
            if (it->first.EntityUUID == entityUUID &&
                (static_cast<uint64_t>(slotID) == 0 || it->first.SlotID == slotID)) {
                it = m_Tasks.erase(it);
            } else {
                ++it;
            }
        }
    }

    void SceneScheduler::Reset() {
        m_Tasks.clear();
        m_DeferredCancels.clear();
        m_LastMaxLateness = 0;
    }

    void SceneScheduler::Dispatch(uint64_t tick) {
        if (m_Tasks.empty() || tick == 0) return;
        std::vector<Task*> due;
        due.reserve(m_Tasks.size());
        for (auto& [key, task] : m_Tasks) {
            if (task.Info.NextDueTick <= tick) due.push_back(&task);
        }
        std::sort(due.begin(), due.end(), [](const Task* a, const Task* b) {
            return std::tie(a->Info.ExecutionOrder, a->Key.EntityUUID, a->Key.SlotID,
                a->Key.Name, a->RegistrationOrder) <
                std::tie(b->Info.ExecutionOrder, b->Key.EntityUUID, b->Key.SlotID,
                    b->Key.Name, b->RegistrationOrder);
        });
        m_Dispatching = true;
        m_LastMaxLateness = 0;
        for (Task* task : due) {
            if (task->Info.NextDueTick > tick) continue;
            const uint64_t lateness = tick - task->Info.NextDueTick;
            m_LastMaxLateness = std::max(m_LastMaxLateness, lateness);
            const auto* scene = dynamic_cast<const Scene*>(&m_Scene);
            if (scene) {
                const auto decision = scene->GetSimulationDecision(
                    static_cast<entt::entity>(m_Scene.FindEntityHandleByUUID(task->Key.EntityUUID)));
                if (decision.IntervalTicks == 0) {
                    task->Info.NextDueTick = tick + task->Info.IntervalTicks;
                    continue;
                }
            }
            task->Callback(lateness);
            ++m_DispatchCount;
            task->Info.NextDueTick = tick + task->Info.IntervalTicks;
        }
        m_Dispatching = false;
        for (const auto& key : m_DeferredCancels) m_Tasks.erase(key);
        m_DeferredCancels.clear();
    }
}
