#include <Axle/SceneScriptBridge.hpp>
#include <Axle/Scene.hpp>
#include <Axle/SceneData.hpp>
#include <Axle/Entity.hpp>
#include <Axle/Components.hpp>
#include <Axle/ScriptComponents.hpp>
#include <Axle/ScriptableEntity.hpp>
#include <Axle/ScriptRegistry.hpp>
#include <Axle/ScriptHotReloadManager.hpp>
#include <Axle/SceneScheduler.hpp>
#include <algorithm>
#include <memory>
#include <tuple>
#include <vector>

namespace Axle {

    namespace {

        struct OrderedSlotRef {
            int32_t ExecutionOrder = 0;
            u64 EntityUUID = 0;
            u64 SlotID = 0;
            entt::entity EntityHandle = entt::null;
            size_t SlotIndex = size_t(-1);
            bool operator==(const OrderedSlotRef&) const = default;
        };

        using SlotList = std::vector<OrderedSlotRef>;

        struct SlotObservation {
            OrderedSlotRef Ref;
            bool Dispatchable;
        };

        struct ScriptDispatchIndex {
            std::vector<SlotObservation> Observed;
            std::shared_ptr<const SlotList> Ordered = std::make_shared<const SlotList>();
            std::shared_ptr<const SlotList> Active = Ordered;
            u64 OrderRebuilds = 0;
            bool NeedsLifecycle = false;
        };

        u64 ResolveEntityUUID(const entt::registry& registry, entt::entity entityID) {
            if (registry.valid(entityID) && registry.all_of<IDComponent>(entityID)) {
                return static_cast<u64>(registry.get<IDComponent>(entityID).ID);
            }
            return static_cast<u64>(static_cast<uint32_t>(entityID));
        }

        ScriptSlot* ResolveSlot(entt::registry& registry, const OrderedSlotRef& ref) {
            if (!registry.valid(ref.EntityHandle) || !registry.all_of<ScriptStackComponent>(ref.EntityHandle)) {
                return nullptr;
            }
            auto& stack = registry.get<ScriptStackComponent>(ref.EntityHandle);
            if (ref.SlotIndex < stack.Slots.size() && stack.Slots[ref.SlotIndex].SlotID == UUID(ref.SlotID)) {
                return &stack.Slots[ref.SlotIndex];
            }
            return stack.FindSlot(UUID(ref.SlotID));
        }

        bool NeedsLifecycleUpdate(const ScriptSlot& slot, bool entityActive) {
            const bool shouldRun = slot.Enabled && entityActive;
            if (!slot.Runtime) return shouldRun && slot.InstantiateScript;
            return (!slot.Created && entityActive) || (slot.ActiveEnabled != shouldRun);
        }

        // Existing native scripts can edit the public Slots vector and its fields
        // directly. Observe slot metadata at each phase boundary so these changes
        // remain visible with the v5 component layout. Rebuild only on changes.
        ScriptDispatchIndex& RefreshDispatchIndex(SceneData& scene, bool runtime) {
            auto& registry = scene.GetRegistry();
            auto* runtimeScene = scene.GetRuntimeScene();
            auto& index = registry.ctx().emplace<ScriptDispatchIndex>();
            bool orderDirty = false;
            bool activeDirty = false;
            index.NeedsLifecycle = false;
            size_t count = 0;
            auto view = registry.view<ScriptStackComponent>();
            for (auto entity : view) {
                const u64 uuid = ResolveEntityUUID(registry, entity);
                const bool entityActive = IsEntityActive(registry, entity, runtime);
                const bool dormant = runtime && runtimeScene && runtimeScene->IsSimulationDormant(entity);
                const auto& slots = view.get<ScriptStackComponent>(entity).Slots;
                for (size_t i = 0; i < slots.size(); ++i, ++count) {
                    const auto& slot = slots[i];
                    const SlotObservation observed{
                        {slot.ExecutionOrder, uuid, static_cast<u64>(slot.SlotID), entity, i},
                        slot.Enabled && entityActive && !dormant && slot.GetInstance()
                    };
                    index.NeedsLifecycle |= NeedsLifecycleUpdate(slot, entityActive);
                    if (count == index.Observed.size()) {
                        orderDirty = true;
                        index.Observed.push_back(observed);
                        continue;
                    }
                    auto& previous = index.Observed[count];
                    orderDirty |= previous.Ref != observed.Ref;
                    activeDirty |= previous.Dispatchable != observed.Dispatchable;
                    previous = observed;
                }
            }
            if (count < index.Observed.size()) {
                index.Observed.resize(count);
                orderDirty = true;
            }
            if (orderDirty) {
                auto ordered = std::make_shared<SlotList>();
                ordered->reserve(count);
                for (const auto& observation : index.Observed) ordered->push_back(observation.Ref);
                std::sort(ordered->begin(), ordered->end(), [](const OrderedSlotRef& a, const OrderedSlotRef& b) {
                    return std::tie(a.ExecutionOrder, a.EntityUUID, a.SlotID) <
                           std::tie(b.ExecutionOrder, b.EntityUUID, b.SlotID);
                });
                index.Ordered = std::move(ordered);
                ++index.OrderRebuilds;
            }
            if (orderDirty || activeDirty) {
                auto active = std::make_shared<SlotList>();
                active->reserve(count);
                for (const auto& ref : *index.Ordered) {
                    const auto* slot = ResolveSlot(registry, ref);
                    const bool dormant = runtime && runtimeScene && runtimeScene->IsSimulationDormant(ref.EntityHandle);
                    if (slot && slot->Enabled && !dormant && slot->GetInstance() &&
                        IsEntityActive(registry, ref.EntityHandle, runtime)) active->push_back(ref);
                }
                index.Active = std::move(active);
            }
            return index;
        }

        void UnregisterSlotAndEntityUIActions(SceneData& scene, entt::entity entityID, UUID slotID) {
            auto* runtimeScene = scene.GetRuntimeScene();
            if (!runtimeScene) return;
            auto& uiCtx = runtimeScene->GetUIDataContext();
            auto& bus = runtimeScene->GetEventBus();
            if (static_cast<u64>(slotID) != 0) {
                uiCtx.UnregisterActionsByOwner(slotID);
                bus.UnsubscribeByOwner(slotID);
            }
            auto& registry = scene.GetRegistry();
            if (registry.valid(entityID) && registry.all_of<IDComponent>(entityID)) {
                const UUID entUUID = registry.get<IDComponent>(entityID).ID;
                uiCtx.UnregisterActionsByOwner(entUUID);
                bus.UnsubscribeByOwner(entUUID);
            }
        }

        void EnsureRuntimeSlotsInitialized(SceneData& scene, const SlotList& ordered, bool isRuntime) {
            auto& registry = scene.GetRegistry();
            for (const auto& ref : ordered) {
                auto* slot = ResolveSlot(registry, ref);
                if (!slot) continue;

                const bool entityActive = IsEntityActive(registry, ref.EntityHandle, isRuntime);
                if (!NeedsLifecycleUpdate(*slot, entityActive)) continue;

                if (!slot->Runtime && slot->InstantiateScript) {
                    if (!slot->Enabled || !entityActive) {
                        continue;
                    }
                    ScriptableEntity* raw = slot->InstantiateScript();
                    if (raw) {
                        slot->Runtime = ScriptRuntimeHandle(raw, slot->DestroyScript);
                        raw->SetEntity(Entity{ ref.EntityHandle, &scene });
                        raw->SetSlotID(slot->SlotID);
                        slot->SyncFieldsToInstance();
                        raw->OnCreate();
                        slot = ResolveSlot(registry, ref);
                        if (!slot) continue;
                        slot->Created = true;
                        if (slot->Enabled && IsEntityActive(registry, ref.EntityHandle, isRuntime) && slot->GetInstance()) {
                            slot->ActiveEnabled = true;
                            slot->GetInstance()->OnEnable();
                        }
                    }
                    continue;
                }

                if (auto* instance = slot->GetInstance()) {
                    instance->SetEntity(Entity{ ref.EntityHandle, &scene });
                    instance->SetSlotID(slot->SlotID);
                    if (!slot->Created && entityActive) {
                        slot->SyncFieldsToInstance();
                        slot->Created = true;
                        instance->OnCreate();
                        slot = ResolveSlot(registry, ref);
                        if (!slot || !slot->Runtime) continue;
                        instance = slot->GetInstance();
                    }
                    const bool shouldRun = slot->Enabled && IsEntityActive(registry, ref.EntityHandle, isRuntime);
                    if (shouldRun && !slot->ActiveEnabled) {
                        slot->ActiveEnabled = true;
                        instance->OnEnable();
                    } else if (!shouldRun && slot->ActiveEnabled) {
                        slot->ActiveEnabled = false;
                        if (auto* runtimeScene = scene.GetRuntimeScene()) {
                            runtimeScene->GetScheduler().PurgeOwner(UUID(ref.EntityUUID), slot->SlotID);
                        }
                        instance->OnDisable();
                    }
                }
            }
        }

        void DispatchPhase(SceneData& scene, Timestep ts, void (ScriptableEntity::*callback)(Timestep)) {
            const bool runtime = scene.IsRuntimeSimulationActive();
            auto* runtimeScene = scene.GetRuntimeScene();
            auto& index = RefreshDispatchIndex(scene, runtime);
            if (runtime && index.NeedsLifecycle) {
                const auto ordered = index.Ordered;
                EnsureRuntimeSlotsInitialized(scene, *ordered, runtime);
                RefreshDispatchIndex(scene, runtime);
            }
            const auto active = index.Active;
            SceneData::IterationScope iteration(scene);
            ScriptHotReloadManager::Get().SyncInputContext();
            auto& registry = scene.GetRegistry();
            for (const auto& ref : *active) {
                if (runtime && runtimeScene && runtimeScene->IsSimulationDormant(ref.EntityHandle)) continue;
                auto* slot = ResolveSlot(registry, ref);
                if (!slot || !slot->Enabled || !IsEntityActive(registry, ref.EntityHandle, runtime)) continue;
                if (auto* instance = slot->GetInstance()) (instance->*callback)(ts);
            }
        }

    } // namespace

    u64 SceneScriptBridge::GetSlotOrderRebuildCount(const SceneData& scene) {
        const auto* index = scene.GetRegistry().ctx().find<ScriptDispatchIndex>();
        return index ? index->OrderRebuilds : 0;
    }

    void SceneScriptBridge::OnRuntimeStart(SceneData& scene) {
        const bool runtime = scene.IsRuntimeSimulationActive();
        const auto ordered = RefreshDispatchIndex(scene, runtime).Ordered;
        EnsureRuntimeSlotsInitialized(scene, *ordered, runtime);
    }

    void SceneScriptBridge::OnUpdate(SceneData& scene, Timestep ts) {
        DispatchPhase(scene, ts, &ScriptableEntity::OnUpdate);
    }

    void SceneScriptBridge::OnFixedUpdate(SceneData& scene, Timestep ts) {
        DispatchPhase(scene, ts, &ScriptableEntity::OnFixedUpdate);
    }

    void SceneScriptBridge::OnLateUpdate(SceneData& scene, Timestep ts) {
        DispatchPhase(scene, ts, &ScriptableEntity::OnLateUpdate);
    }

    void SceneScriptBridge::OnRuntimeStop(SceneData& scene) {
        if (auto* runtimeScene = scene.GetRuntimeScene()) runtimeScene->GetScheduler().Reset();
        auto& registry = scene.GetRegistry();
        const auto ordered = RefreshDispatchIndex(scene, scene.IsRuntimeSimulationActive()).Ordered;
        for (auto it = ordered->rbegin(); it != ordered->rend(); ++it) {
            auto* slot = ResolveSlot(registry, *it);
            if (!slot) continue;
            if (auto* instance = slot->GetInstance()) {
                if (slot->ActiveEnabled) {
                    slot->ActiveEnabled = false;
                    instance->OnDisable();
                    slot = ResolveSlot(registry, *it);
                    if (!slot || !slot->Runtime) continue;
                    instance = slot->GetInstance();
                }
                instance->OnDestroy();
                slot = ResolveSlot(registry, *it);
                if (!slot) continue;
                slot->DestroyInstance();
            }
            UnregisterSlotAndEntityUIActions(scene, it->EntityHandle, slot->SlotID);
        }
        if (auto* runtimeScene = scene.GetRuntimeScene()) {
            runtimeScene->GetUIDataContext().ClearOwnedActions();
            runtimeScene->GetEventBus().Clear();
        }
    }

    void SceneScriptBridge::OnPreScriptReload(SceneData& scene) {
        auto* runtimeScene = scene.GetRuntimeScene();
        auto& registry = scene.GetRegistry();
        const auto ordered = RefreshDispatchIndex(scene, scene.IsRuntimeSimulationActive()).Ordered;
        for (auto it = ordered->rbegin(); it != ordered->rend(); ++it) {
            auto* slot = ResolveSlot(registry, *it);
            if (!slot) continue;
            if (runtimeScene && registry.all_of<IDComponent>(it->EntityHandle)) {
                runtimeScene->GetScheduler().PurgeOwner(
                    registry.get<IDComponent>(it->EntityHandle).ID, slot->SlotID);
            }
            if (auto* instance = slot->GetInstance()) {
                slot->SyncFieldsFromInstance();
                if (slot->ActiveEnabled) {
                    slot->ActiveEnabled = false;
                    instance->OnDisable();
                    slot = ResolveSlot(registry, *it);
                    if (!slot) continue;
                    instance = slot->GetInstance();
                }
                if (instance) {
                    instance->OnDestroy();
                }
                slot = ResolveSlot(registry, *it);
                if (!slot) continue;
                slot->DestroyInstance();
            }
            UnregisterSlotAndEntityUIActions(scene, it->EntityHandle, slot->SlotID);
            slot->InstantiateScript = nullptr;
            slot->DestroyScript = nullptr;
        }
        // Strict pre-FreeLibrary barrier: drop every script-owned UI callback, event bus listener, and scheduled task.
        if (auto* runtimeScene = scene.GetRuntimeScene()) {
            runtimeScene->GetScheduler().Reset();
            runtimeScene->GetUIDataContext().ClearOwnedActions();
            runtimeScene->GetEventBus().Clear();
        }
    }

    void SceneScriptBridge::OnPostScriptReload(SceneData& scene, bool isRuntimeActive) {
        auto& registry = scene.GetRegistry();
        const auto ordered = RefreshDispatchIndex(scene, isRuntimeActive).Ordered;
        for (const auto& ref : *ordered) {
            auto* slot = ResolveSlot(registry, ref);
            if (!slot) continue;
            if (!slot->ScriptName.empty() && ScriptRegistry::Has(slot->ScriptName)) {
                slot->Bind(slot->ScriptName, false);
                if (isRuntimeActive && slot->Enabled && IsEntityActive(registry, ref.EntityHandle, true) && slot->InstantiateScript) {
                    ScriptableEntity* raw = slot->InstantiateScript();
                    if (raw) {
                        slot->Runtime = ScriptRuntimeHandle(raw, slot->DestroyScript);
                        raw->SetEntity(Entity{ ref.EntityHandle, &scene });
                        raw->SetSlotID(slot->SlotID);
                        slot->SyncFieldsToInstance();
                        raw->OnCreate();
                        slot = ResolveSlot(registry, ref);
                        if (!slot) continue;
                        slot->Created = true;
                        if (slot->Enabled && IsEntityActive(registry, ref.EntityHandle, true) && slot->GetInstance()) {
                            slot->ActiveEnabled = true;
                            slot->GetInstance()->OnEnable();
                        }
                    }
                }
            } else {
                slot->DestroyInstance();
                slot->InstantiateScript = nullptr;
                slot->DestroyScript = nullptr;
            }
        }
    }

    void SceneScriptBridge::TeardownEntityScript(SceneData& scene, entt::entity entityID) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID)) return;

        if (registry.all_of<ScriptStackComponent>(entityID)) {
            auto& stack = registry.get<ScriptStackComponent>(entityID);
            auto* runtimeScene = scene.GetRuntimeScene();
            const auto entityUUID = registry.all_of<IDComponent>(entityID)
                ? registry.get<IDComponent>(entityID).ID : UUID(0);
            for (auto it = stack.Slots.rbegin(); it != stack.Slots.rend(); ++it) {
                auto& slot = *it;
                if (runtimeScene) runtimeScene->GetScheduler().PurgeOwner(entityUUID, slot.SlotID);
                if (auto* instance = slot.GetInstance()) {
                    if (slot.ActiveEnabled) {
                        slot.ActiveEnabled = false;
                        instance->OnDisable();
                    }
                    instance->OnDestroy();
                    slot.DestroyInstance();
                }
                UnregisterSlotAndEntityUIActions(scene, entityID, slot.SlotID);
            }
        }
    }

    void SceneScriptBridge::SyncEntityState(SceneData& scene, entt::entity entityID) {
        auto* runtimeScene = scene.GetRuntimeScene();
        if (!runtimeScene || !runtimeScene->IsRuntimeActive()) return;
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID) || !registry.all_of<ScriptStackComponent>(entityID)) return;

        const bool entityActive = IsEntityActive(registry, entityID, true);
        std::vector<UUID> slotIDs;
        {
            const auto& stack = registry.get<ScriptStackComponent>(entityID);
            slotIDs.reserve(stack.Slots.size());
            for (const auto& s : stack.Slots) slotIDs.push_back(s.SlotID);
        }

        for (const UUID slotID : slotIDs) {
            const OrderedSlotRef slotRef{ 0, 0, static_cast<u64>(slotID), entityID };
            auto* slot = ResolveSlot(registry, slotRef);
            if (!slot) continue;
            if (!slot->Runtime && slot->InstantiateScript) {
                if (!slot->Enabled || !entityActive) continue;
                ScriptableEntity* raw = slot->InstantiateScript();
                if (raw) {
                    slot->Runtime = ScriptRuntimeHandle(raw, slot->DestroyScript);
                    raw->SetEntity(Entity{ entityID, &scene });
                    raw->SetSlotID(slot->SlotID);
                    slot->SyncFieldsToInstance();
                    raw->OnCreate();
                    slot = ResolveSlot(registry, slotRef);
                    if (!slot) continue;
                    slot->Created = true;
                    if (slot->Enabled && IsEntityActive(registry, entityID, true) && slot->GetInstance()) {
                        slot->ActiveEnabled = true;
                        slot->GetInstance()->OnEnable();
                    }
                }
                continue;
            }
            if (auto* instance = slot->GetInstance()) {
                const bool shouldRun = slot->Enabled && IsEntityActive(registry, entityID, true);
                if (shouldRun && !slot->ActiveEnabled) {
                    slot->ActiveEnabled = true;
                    instance->OnEnable();
                } else if (!shouldRun && slot->ActiveEnabled) {
                    slot->ActiveEnabled = false;
                    const UUID entityUUID = registry.all_of<IDComponent>(entityID)
                        ? registry.get<IDComponent>(entityID).ID : UUID(0);
                    runtimeScene->GetScheduler().PurgeOwner(entityUUID, slot->SlotID);
                    instance->OnDisable();
                }
            }
        }
    }

}
