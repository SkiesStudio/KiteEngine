#include <Axle/SceneScheduler.hpp>

#include <Axle/Scene.hpp>
#include <Axle/SceneSignificance.hpp>
#include <Axle/ScriptComponents.hpp>
#include <Axle/DataComponents.hpp>
#include <algorithm>
#include <tuple>

namespace Axle {
    SceneScheduler::SceneScheduler(SceneData& scene) : m_Scene(scene) {}
    SceneScheduler::~SceneScheduler() = default;

    void SceneScheduler::EnqueueDue(Task& task, uint64_t dueTick) {
        task.Info.NextDueTick = dueTick;
        ++task.ScheduleGen;
        m_DueBuckets[dueTick].push_back(DueEntry{task.TaskID, task.ScheduleGen});
    }

    void SceneScheduler::EraseTaskById(uint64_t taskId) {
        const auto it = m_TasksById.find(taskId);
        if (it == m_TasksById.end()) return;
        const ScheduledTaskKey key = it->second.Key;
        m_KeyToId.erase(key);
        if (auto entityIt = m_EntityTasks.find(key.EntityUUID); entityIt != m_EntityTasks.end()) {
            auto& ids = entityIt->second;
            ids.erase(std::remove(ids.begin(), ids.end(), taskId), ids.end());
            if (ids.empty()) m_EntityTasks.erase(entityIt);
        }
        m_TasksById.erase(it);
    }

    bool SceneScheduler::Register(const ScheduledTaskKey& key, uint32_t intervalTicks,
        uint32_t maxDeferralTicks, int32_t executionOrder, std::function<void(uint64_t)> callback) {
        if (static_cast<uint64_t>(key.EntityUUID) == 0 || static_cast<uint64_t>(key.SlotID) == 0 ||
            key.Name.empty() || intervalTicks == 0 || !callback) return false;
        if (m_Dispatching) {
            if (const auto existing = m_KeyToId.find(key); existing != m_KeyToId.end()) {
                m_PendingCancels.insert(existing->second);
            }
            DeferredOp op;
            op.Type = DeferredOp::Kind::Register;
            op.Key = key;
            op.IntervalTicks = intervalTicks;
            op.MaxDeferralTicks = maxDeferralTicks;
            op.ExecutionOrder = executionOrder;
            op.Callback = std::move(callback);
            m_DeferredOps.push_back(std::move(op));
            return true;
        }
        ApplyRegister(key, intervalTicks, maxDeferralTicks, executionOrder, std::move(callback));
        return true;
    }

    void SceneScheduler::ApplyRegister(const ScheduledTaskKey& key, uint32_t intervalTicks,
        uint32_t maxDeferralTicks, int32_t executionOrder, std::function<void(uint64_t)> callback) {
        if (const auto existing = m_KeyToId.find(key); existing != m_KeyToId.end()) {
            EraseTaskById(existing->second);
        }

        uint64_t baseTick = 0;
        uint32_t tierInterval = 1;
        uint32_t tierMaxDeferral = 0;
        bool suspended = false;
        if (const auto* scene = dynamic_cast<const Scene*>(&m_Scene)) {
            if (const auto* active = scene->GetActiveFixedTickContext()) {
                baseTick = active->TickIndex;
            } else {
                baseTick = scene->GetLastCommittedTickId();
            }
            const auto entityHandle = m_Scene.FindEntityHandleByUUID(key.EntityUUID);
            if (entityHandle != entt::null) {
                const bool active = IsEntityActive(m_Scene.GetRegistry(), entityHandle,
                    m_Scene.IsRuntimeSimulationActive());
                const auto decision = scene->GetSimulationDecision(entityHandle);
                if (!active) {
                    suspended = true;
                } else if (decision.Reason != SimulationTierReason::Inactive) {
                    if (decision.IntervalTicks == 0) {
                        suspended = true;
                    } else {
                        tierInterval = decision.IntervalTicks;
                    }
                    tierMaxDeferral = decision.MaxDeferralTicks;
                }
            }
        }

        const uint32_t effectiveInterval = std::max(intervalTicks, tierInterval);
        const uint32_t effectiveDeferral = maxDeferralTicks > 0 ? maxDeferralTicks : tierMaxDeferral;
        const uint64_t phaseOffset = std::hash<UUID>{}(key.EntityUUID) % effectiveInterval;
        const uint64_t firstDueTick = baseTick + 1 + phaseOffset;

        const uint64_t taskId = m_NextTaskId++;
        Task task;
        task.TaskID = taskId;
        task.ScheduleGen = 1;
        task.Key = key;
        task.BaseIntervalTicks = intervalTicks;
        task.Info = {firstDueTick, effectiveInterval, effectiveDeferral, executionOrder};
        task.OriginalDueTick = firstDueTick;
        task.LastRunTick = baseTick;
        task.Callback = std::move(callback);
        task.RegistrationOrder = ++m_RegistrationOrder;
        task.Suspended = suspended;

        auto [it, inserted] = m_TasksById.emplace(taskId, std::move(task));
        (void)inserted;
        m_KeyToId.emplace(key, taskId);
        m_EntityTasks[key.EntityUUID].push_back(taskId);
        if (!suspended) {
            EnqueueDue(it->second, firstDueTick);
        }
    }

    bool SceneScheduler::Cancel(const ScheduledTaskKey& key) {
        if (m_Dispatching) {
            if (const auto existing = m_KeyToId.find(key); existing != m_KeyToId.end()) {
                m_PendingCancels.insert(existing->second);
            }
            DeferredOp op;
            op.Type = DeferredOp::Kind::Cancel;
            op.Key = key;
            m_DeferredOps.push_back(std::move(op));
            return true;
        }
        return ApplyCancel(key);
    }

    bool SceneScheduler::ApplyCancel(const ScheduledTaskKey& key) {
        const auto it = m_KeyToId.find(key);
        if (it == m_KeyToId.end()) return false;
        EraseTaskById(it->second);
        return true;
    }

    void SceneScheduler::PurgeOwner(UUID entityUUID, UUID slotID) {
        if (m_Dispatching) {
            if (const auto entityIt = m_EntityTasks.find(entityUUID); entityIt != m_EntityTasks.end()) {
                for (uint64_t taskId : entityIt->second) {
                    const auto taskIt = m_TasksById.find(taskId);
                    if (taskIt != m_TasksById.end() &&
                        (static_cast<uint64_t>(slotID) == 0 || taskIt->second.Key.SlotID == slotID)) {
                        m_PendingCancels.insert(taskId);
                    }
                }
            }
            DeferredOp op;
            op.Type = DeferredOp::Kind::PurgeOwner;
            op.EntityUUID = entityUUID;
            op.SlotID = slotID;
            m_DeferredOps.push_back(std::move(op));
            return;
        }
        ApplyPurgeOwner(entityUUID, slotID);
    }

    void SceneScheduler::ApplyPurgeOwner(UUID entityUUID, UUID slotID) {
        const auto entityIt = m_EntityTasks.find(entityUUID);
        if (entityIt == m_EntityTasks.end()) return;
        const std::vector<uint64_t> ids = entityIt->second;
        for (uint64_t taskId : ids) {
            const auto taskIt = m_TasksById.find(taskId);
            if (taskIt != m_TasksById.end() &&
                (static_cast<uint64_t>(slotID) == 0 || taskIt->second.Key.SlotID == slotID)) {
                EraseTaskById(taskId);
            }
        }
    }

    void SceneScheduler::OnEntityDecisionChanged(UUID entityUUID, const SimulationDecision& decision, uint64_t currentTick) {
        if (static_cast<uint64_t>(entityUUID) == 0) return;
        if (m_Dispatching) {
            DeferredOp op;
            op.Type = DeferredOp::Kind::DecisionChanged;
            op.EntityUUID = entityUUID;
            op.Tick = currentTick;
            op.DecisionIntervalTicks = decision.IntervalTicks;
            op.DecisionMaxDeferralTicks = decision.MaxDeferralTicks;
            m_DeferredOps.push_back(std::move(op));
            return;
        }
        ApplyDecisionChanged(entityUUID, decision.IntervalTicks, decision.MaxDeferralTicks, currentTick);
    }

    void SceneScheduler::ApplyDecisionChanged(UUID entityUUID, uint32_t decisionIntervalTicks,
        uint32_t decisionMaxDeferralTicks, uint64_t currentTick) {
        const auto entityIt = m_EntityTasks.find(entityUUID);
        if (entityIt == m_EntityTasks.end()) return;
        for (uint64_t taskId : entityIt->second) {
            const auto taskIt = m_TasksById.find(taskId);
            if (taskIt == m_TasksById.end()) continue;
            Task& task = taskIt->second;
            if (decisionIntervalTicks == 0) {
                if (!task.Suspended) {
                    task.Suspended = true;
                    ++task.ScheduleGen;
                }
                continue;
            }
            const uint32_t newInterval = std::max(task.BaseIntervalTicks, decisionIntervalTicks);
            const bool wasSuspended = task.Suspended;
            task.Suspended = false;
            task.Info.IntervalTicks = newInterval;
            if (task.Info.MaxDeferralTicks == 0 && decisionMaxDeferralTicks > 0) {
                task.Info.MaxDeferralTicks = decisionMaxDeferralTicks;
            }
            if (wasSuspended) {
                const uint64_t wakeDue = std::max<uint64_t>(1, currentTick);
                task.OriginalDueTick = wakeDue;
                EnqueueDue(task, wakeDue);
            } else {
                const uint64_t targetDue = (task.LastRunTick > 0)
                    ? std::max<uint64_t>(std::max<uint64_t>(1, currentTick), task.LastRunTick + newInterval)
                    : (std::max<uint64_t>(1, currentTick) + (std::hash<UUID>{}(entityUUID) % newInterval));
                if (targetDue != task.Info.NextDueTick) {
                    task.OriginalDueTick = targetDue;
                    EnqueueDue(task, targetDue);
                }
            }
        }
    }

    void SceneScheduler::FlushDeferredOps() {
        while (!m_DeferredOps.empty()) {
            std::vector<DeferredOp> ops;
            ops.swap(m_DeferredOps);
            for (auto& op : ops) {
                switch (op.Type) {
                    case DeferredOp::Kind::Register:
                        ApplyRegister(op.Key, op.IntervalTicks, op.MaxDeferralTicks,
                            op.ExecutionOrder, std::move(op.Callback));
                        break;
                    case DeferredOp::Kind::Cancel:
                        ApplyCancel(op.Key);
                        break;
                    case DeferredOp::Kind::PurgeOwner:
                        ApplyPurgeOwner(op.EntityUUID, op.SlotID);
                        break;
                    case DeferredOp::Kind::DecisionChanged:
                        ApplyDecisionChanged(op.EntityUUID, op.DecisionIntervalTicks,
                            op.DecisionMaxDeferralTicks, op.Tick);
                        break;
                }
            }
        }
        m_PendingCancels.clear();
    }

    void SceneScheduler::Reset() {
        if (m_Dispatching) {
            for (const auto& [taskId, task] : m_TasksById) {
                (void)task;
                m_PendingCancels.insert(taskId);
            }
            m_DeferredOps.clear();
            return;
        }
        m_TasksById.clear();
        m_KeyToId.clear();
        m_EntityTasks.clear();
        m_DueBuckets.clear();
        m_PendingCancels.clear();
        m_DeferredOps.clear();
        m_LastMaxLateness = 0;
        m_DeferredCount = 0;
        m_LastDeferredCount = 0;
    }

    void SceneScheduler::Dispatch(uint64_t tick) {
        m_LastDeferredCount = 0;
        m_LastMaxLateness = 0;
        if (m_DueBuckets.empty() || tick == 0) return;

        struct Candidate {
            uint64_t TaskID = 0;
            int32_t ExecutionOrder = 0;
            UUID EntityUUID{0};
            UUID SlotID{0};
            std::string Name;
            uint64_t RegistrationOrder = 0;
            uint64_t Lateness = 0;
            bool MustRun = true;
        };

        std::vector<Candidate> mustRun;
        std::vector<Candidate> elastic;
        const auto* scene = dynamic_cast<const Scene*>(&m_Scene);
        const auto& registry = m_Scene.GetRegistry();
        const bool isRuntime = m_Scene.IsRuntimeSimulationActive();

        while (!m_DueBuckets.empty() && m_DueBuckets.begin()->first <= tick) {
            auto bucketNode = m_DueBuckets.extract(m_DueBuckets.begin());
            for (const DueEntry& entry : bucketNode.mapped()) {
                const auto taskIt = m_TasksById.find(entry.TaskID);
                if (taskIt == m_TasksById.end()) continue;
                Task& task = taskIt->second;
                if (task.Suspended || task.ScheduleGen != entry.ScheduleGen) continue;

                const entt::entity entityHandle = m_Scene.FindEntityHandleByUUID(task.Key.EntityUUID);
                if (entityHandle == entt::null || !registry.valid(entityHandle) ||
                    !IsEntityActive(registry, entityHandle, isRuntime)) {
                    continue;
                }
                if (const auto* stack = registry.try_get<ScriptStackComponent>(entityHandle)) {
                    const auto* slot = stack->FindSlot(task.Key.SlotID);
                    if (slot && !slot->Enabled) continue;
                }

                SimulationDecision decision{};
                if (scene) {
                    if (scene->IsSimulationDormant(entityHandle)) continue;
                    decision = scene->GetSimulationDecision(entityHandle);
                    if (decision.IntervalTicks == 0) continue;
                }

                const uint64_t lateness = tick >= task.OriginalDueTick ? (tick - task.OriginalDueTick) : 0;
                const bool protectedReason =
                    decision.Reason == SimulationTierReason::AuthoredPin ||
                    decision.Reason == SimulationTierReason::ProtectedWork ||
                    decision.Reason == SimulationTierReason::ExplicitWake;
                const bool must = (m_WorkBudgetPerTick == 0) ||
                    (task.Info.MaxDeferralTicks == 0) ||
                    (lateness >= task.Info.MaxDeferralTicks) ||
                    protectedReason;

                Candidate cand{
                    task.TaskID,
                    task.Info.ExecutionOrder,
                    task.Key.EntityUUID,
                    task.Key.SlotID,
                    task.Key.Name,
                    task.RegistrationOrder,
                    lateness,
                    must
                };
                if (must) mustRun.push_back(std::move(cand));
                else elastic.push_back(std::move(cand));
            }
        }

        auto cmp = [](const Candidate& a, const Candidate& b) {
            return std::tie(a.ExecutionOrder, a.EntityUUID, a.SlotID, a.Name, a.RegistrationOrder) <
                   std::tie(b.ExecutionOrder, b.EntityUUID, b.SlotID, b.Name, b.RegistrationOrder);
        };
        std::sort(mustRun.begin(), mustRun.end(), cmp);
        std::sort(elastic.begin(), elastic.end(), cmp);

        std::vector<Candidate> toExecute;
        toExecute.reserve(mustRun.size() + elastic.size());
        for (auto& c : mustRun) toExecute.push_back(std::move(c));

        size_t elasticBudget = elastic.size();
        if (m_WorkBudgetPerTick > 0) {
            elasticBudget = (toExecute.size() < m_WorkBudgetPerTick)
                ? (m_WorkBudgetPerTick - toExecute.size())
                : 0;
        }
        for (size_t i = 0; i < elastic.size(); ++i) {
            if (i < elasticBudget) {
                toExecute.push_back(std::move(elastic[i]));
            } else {
                const auto taskIt = m_TasksById.find(elastic[i].TaskID);
                if (taskIt != m_TasksById.end() && !taskIt->second.Suspended) {
                    EnqueueDue(taskIt->second, tick + 1);
                    ++m_DeferredCount;
                    ++m_LastDeferredCount;
                }
            }
        }

        m_Dispatching = true;
        for (const auto& cand : toExecute) {
            if (m_PendingCancels.contains(cand.TaskID)) continue;
            const auto taskIt = m_TasksById.find(cand.TaskID);
            if (taskIt == m_TasksById.end()) continue;
            Task& task = taskIt->second;
            if (task.Suspended) continue;

            const uint64_t expectedGen = task.ScheduleGen;
            const uint64_t elapsedTicks = (task.LastRunTick < tick)
                ? (tick - task.LastRunTick)
                : 1;
            m_LastMaxLateness = std::max(m_LastMaxLateness, cand.Lateness);
            auto callback = task.Callback;
            task.LastRunTick = tick;

            callback(elapsedTicks);
            ++m_DispatchCount;

            if (m_PendingCancels.contains(cand.TaskID)) continue;
            const auto afterIt = m_TasksById.find(cand.TaskID);
            if (afterIt == m_TasksById.end()) continue;
            Task& afterTask = afterIt->second;
            if (afterTask.Suspended || afterTask.ScheduleGen != expectedGen) continue;

            const uint64_t nextDue = tick + std::max<uint32_t>(1, afterTask.Info.IntervalTicks);
            afterTask.OriginalDueTick = nextDue;
            EnqueueDue(afterTask, nextDue);
        }
        m_Dispatching = false;
        FlushDeferredOps();
    }
}
