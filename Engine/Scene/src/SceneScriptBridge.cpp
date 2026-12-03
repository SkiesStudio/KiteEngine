#include <Kite/SceneScriptBridge.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
#include <Kite/SceneScheduler.hpp>
#include <algorithm>
#include <memory>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Kite {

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

        struct KnownSlotState {
            OrderedSlotRef Ref;
            bool Dispatchable = false;
        };

        struct ScriptDispatchIndex {
            std::vector<SlotObservation> Observed;
            std::shared_ptr<const SlotList> Ordered = std::make_shared<const SlotList>();
            std::shared_ptr<const SlotList> Active = Ordered;
            std::unordered_map<entt::entity, std::vector<KnownSlotState>> EntityKnownSlots;
            std::unordered_set<entt::entity> EntitiesNeedingLifecycle;
            entt::sparse_set NonDormantEntities;
            entt::sparse_set DirtyEntities;
            u64 OrderRebuilds = 0;
            u64 FullScanCount = 0;
            uint64_t ObservedMutationEpoch = 0;
            bool NeedsLifecycle = false;
            bool FullRefreshDirty = true;
            bool DirectSlotAuditEnabled = false;
            bool LastRuntimeState = false;
            bool SignalsConnected = false;
        };

        void OnScriptStackMutatedSignal(entt::registry& reg, entt::entity entity) {
            if (auto* index = reg.ctx().find<ScriptDispatchIndex>()) {
                if (!index->DirtyEntities.contains(entity)) index->DirtyEntities.push(entity);
            }
        }

        void OnScriptStackDestroyedSignal(entt::registry& reg, entt::entity entity) {
            if (auto* index = reg.ctx().find<ScriptDispatchIndex>()) {
                index->FullRefreshDirty = true;
                index->NonDormantEntities.remove(entity);
                index->DirtyEntities.remove(entity);
                index->EntitiesNeedingLifecycle.erase(entity);
            }
        }

        ScriptDispatchIndex& GetOrCreateIndex(SceneData& scene) {
            auto& registry = scene.GetRegistry();
            auto& index = registry.ctx().emplace<ScriptDispatchIndex>();
            if (!index.SignalsConnected) {
                registry.on_construct<ScriptStackComponent>().connect<&OnScriptStackMutatedSignal>();
                registry.on_update<ScriptStackComponent>().connect<&OnScriptStackMutatedSignal>();
                registry.on_destroy<ScriptStackComponent>().connect<&OnScriptStackDestroyedSignal>();
                index.SignalsConnected = true;
            }
            return index;
        }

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

        // Steady-state dispatch skips registry-wide slot scans unless structure, slot
        // metadata epoch, or opt-in direct-slot audit requires reconciliation.
        ScriptDispatchIndex& RefreshDispatchIndex(SceneData& scene, bool runtime) {
            auto& registry = scene.GetRegistry();
            auto* runtimeScene = scene.GetRuntimeScene();
            auto& index = GetOrCreateIndex(scene);
            const uint64_t currentEpoch = GetScriptSlotMutationEpoch().load(std::memory_order_relaxed);
            if (runtime != index.LastRuntimeState) {
                index.FullRefreshDirty = true;
                index.LastRuntimeState = runtime;
            }

            if (!index.FullRefreshDirty &&
                index.ObservedMutationEpoch == currentEpoch &&
                !index.DirectSlotAuditEnabled) {
                // Steady-state checks only non-dormant entities + dirty transition entities,
                // keeping zero allocations when dispatch/lifecycle states are unchanged and
                // avoiding O(N_dormant) scans over dormant script entities.
                bool metadataCompatible = true;
                bool activeListChanged = false;
                auto inspectEntity = [&](entt::entity entity) {
                    if (!registry.valid(entity) || !registry.all_of<ScriptStackComponent>(entity)) {
                        metadataCompatible = false;
                        return;
                    }
                    const auto& slots = registry.get<ScriptStackComponent>(entity).Slots;
                    const auto knownIt = index.EntityKnownSlots.find(entity);
                    if (knownIt == index.EntityKnownSlots.end() || knownIt->second.size() != slots.size()) {
                        metadataCompatible = false;
                        return;
                    }
                    const u64 uuid = ResolveEntityUUID(registry, entity);
                    const bool entityActive = IsEntityActive(registry, entity, runtime);
                    const bool dormant = runtime && runtimeScene && runtimeScene->IsSimulationDormant(entity);
                    bool needsLife = false;
                    for (size_t i = 0; i < slots.size(); ++i) {
                        const auto& slot = slots[i];
                        const OrderedSlotRef curRef{slot.ExecutionOrder, uuid, static_cast<u64>(slot.SlotID), entity, i};
                        if (curRef != knownIt->second[i].Ref) {
                            metadataCompatible = false;
                            return;
                        }
                        needsLife |= NeedsLifecycleUpdate(slot, entityActive);
                        const bool curDispatchable = slot.Enabled && entityActive && !dormant && slot.GetInstance();
                        if (curDispatchable != knownIt->second[i].Dispatchable) {
                            activeListChanged = true;
                        }
                    }
                    if (needsLife) index.EntitiesNeedingLifecycle.insert(entity);
                    else index.EntitiesNeedingLifecycle.erase(entity);
                };

                for (const entt::entity entity : index.NonDormantEntities) {
                    inspectEntity(entity);
                    if (!metadataCompatible) break;
                }
                if (metadataCompatible) {
                    for (const entt::entity entity : index.DirtyEntities) {
                        if (index.NonDormantEntities.contains(entity)) continue;
                        inspectEntity(entity);
                        if (!metadataCompatible) break;
                    }
                }

                if (metadataCompatible) {
                    index.NeedsLifecycle = !index.EntitiesNeedingLifecycle.empty();
                    if (activeListChanged) {
                        entt::sparse_set changedSet;
                        std::vector<OrderedSlotRef> updatedActiveRefs;
                        auto applyEntityUpdate = [&](entt::entity entity) {
                            const auto& slots = registry.get<ScriptStackComponent>(entity).Slots;
                            auto& known = index.EntityKnownSlots[entity];
                            const bool entityActive = IsEntityActive(registry, entity, runtime);
                            const bool dormant = runtime && runtimeScene && runtimeScene->IsSimulationDormant(entity);
                            bool entityChanged = false;
                            for (size_t i = 0; i < slots.size(); ++i) {
                                const auto& slot = slots[i];
                                const bool curDispatchable = slot.Enabled && entityActive && !dormant && slot.GetInstance();
                                if (curDispatchable != known[i].Dispatchable) {
                                    known[i].Dispatchable = curDispatchable;
                                    entityChanged = true;
                                }
                            }
                            if (entityChanged) {
                                if (!changedSet.contains(entity)) changedSet.push(entity);
                                for (size_t i = 0; i < slots.size(); ++i) {
                                    if (known[i].Dispatchable) {
                                        updatedActiveRefs.push_back(known[i].Ref);
                                    }
                                }
                            }
                        };
                        for (const entt::entity entity : index.NonDormantEntities) applyEntityUpdate(entity);
                        for (const entt::entity entity : index.DirtyEntities) {
                            if (!index.NonDormantEntities.contains(entity)) applyEntityUpdate(entity);
                        }

                        auto slotCmp = [](const OrderedSlotRef& a, const OrderedSlotRef& b) {
                            return std::tie(a.ExecutionOrder, a.EntityUUID, a.SlotID) <
                                   std::tie(b.ExecutionOrder, b.EntityUUID, b.SlotID);
                        };
                        auto nextActive = std::make_shared<SlotList>();
                        nextActive->reserve(index.Active->size() + updatedActiveRefs.size());
                        for (const auto& ref : *index.Active) {
                            if (!changedSet.contains(ref.EntityHandle)) {
                                nextActive->push_back(ref);
                            }
                        }
                        for (const auto& ref : updatedActiveRefs) {
                            auto pos = std::lower_bound(nextActive->begin(), nextActive->end(), ref, slotCmp);
                            nextActive->insert(pos, ref);
                        }
                        index.Active = std::move(nextActive);
                    }
                    index.DirtyEntities.clear();
                    return index;
                }

                index.FullRefreshDirty = true;
            }

            ++index.FullScanCount;
            bool orderDirty = false;
            bool activeDirty = index.FullRefreshDirty;
            index.EntitiesNeedingLifecycle.clear();
            index.EntityKnownSlots.clear();
            index.NonDormantEntities.clear();
            index.NeedsLifecycle = false;
            size_t count = 0;
            auto view = registry.view<ScriptStackComponent>();
            for (auto entity : view) {
                const u64 uuid = ResolveEntityUUID(registry, entity);
                const bool entityActive = IsEntityActive(registry, entity, runtime);
                const bool dormant = runtime && runtimeScene && runtimeScene->IsSimulationDormant(entity);
                if (!dormant) {
                    index.NonDormantEntities.push(entity);
                }
                const auto& slots = view.get<ScriptStackComponent>(entity).Slots;
                auto& known = index.EntityKnownSlots[entity];
                known.reserve(slots.size());
                bool entityNeedsLifecycle = false;
                for (size_t i = 0; i < slots.size(); ++i, ++count) {
                    const auto& slot = slots[i];
                    const OrderedSlotRef curRef{slot.ExecutionOrder, uuid, static_cast<u64>(slot.SlotID), entity, i};
                    const bool dispatchable = slot.Enabled && entityActive && !dormant && slot.GetInstance();
                    known.push_back(KnownSlotState{curRef, dispatchable});
                    const SlotObservation observed{curRef, dispatchable};
                    const bool slotNeedsLife = NeedsLifecycleUpdate(slot, entityActive);
                    entityNeedsLifecycle |= slotNeedsLife;
                    index.NeedsLifecycle |= slotNeedsLife;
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
                if (entityNeedsLifecycle) index.EntitiesNeedingLifecycle.insert(entity);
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
            index.FullRefreshDirty = false;
            index.DirtyEntities.clear();
            index.ObservedMutationEpoch = currentEpoch;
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

                SceneScriptBridge::MarkEntityDirty(scene, ref.EntityHandle);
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
                if (auto* instance = slot->GetInstance()) {
#if KITE_ENABLE_PROFILER
                    const bool profActive = ::Kite::ProfilerSession::IsEnabledFast();
                    const char* scriptCat = nullptr;
                    const char* scriptName = nullptr;
                    if (profActive) {
                        static std::atomic<const char*> s_ScriptsCat{ nullptr };
                        scriptCat = ::Kite::Detail::ResolveInternedLiteral(s_ScriptsCat, "Scripts");
                        scriptName = ::Kite::ProfilerSession::Get().InternName(slot->ScriptName);
                    }
                    ::Kite::ScopedProfileZone scriptZone(scriptName, scriptCat, profActive);
#endif
                    (instance->*callback)(ts);
                }
            }
        }

    } // namespace

    u64 SceneScriptBridge::GetSlotOrderRebuildCount(const SceneData& scene) {
        const auto* index = scene.GetRegistry().ctx().find<ScriptDispatchIndex>();
        return index ? index->OrderRebuilds : 0;
    }

    u64 SceneScriptBridge::GetFullSlotScanCount(const SceneData& scene) {
        const auto* index = scene.GetRegistry().ctx().find<ScriptDispatchIndex>();
        return index ? index->FullScanCount : 0;
    }

    void SceneScriptBridge::OnEntityDormancyChanged(SceneData& scene, entt::entity entityID, bool dormant) {
        auto& registry = scene.GetRegistry();
        if (auto* index = registry.ctx().find<ScriptDispatchIndex>()) {
            if (!registry.valid(entityID) || !registry.all_of<ScriptStackComponent>(entityID)) {
                index->NonDormantEntities.remove(entityID);
                return;
            }
            if (dormant) {
                index->NonDormantEntities.remove(entityID);
            } else if (!index->NonDormantEntities.contains(entityID)) {
                index->NonDormantEntities.push(entityID);
            }
            if (!index->DirtyEntities.contains(entityID)) {
                index->DirtyEntities.push(entityID);
            }
        }
    }

    void SceneScriptBridge::MarkEntityDirty(SceneData& scene, entt::entity entityID) {
        auto& registry = scene.GetRegistry();
        if (auto* index = registry.ctx().find<ScriptDispatchIndex>()) {
            if (registry.valid(entityID) && !index->DirtyEntities.contains(entityID)) {
                index->DirtyEntities.push(entityID);
            }
        }
    }

    void SceneScriptBridge::SetDirectSlotAuditMode(SceneData& scene, bool enabled) {
        auto& index = GetOrCreateIndex(scene);
        index.DirectSlotAuditEnabled = enabled;
        if (enabled) index.FullRefreshDirty = true;
    }

    void SceneScriptBridge::OnRuntimeStart(SceneData& scene) {
        const bool runtime = scene.IsRuntimeSimulationActive();
        GetOrCreateIndex(scene).FullRefreshDirty = true;
        const auto ordered = RefreshDispatchIndex(scene, runtime).Ordered;
        EnsureRuntimeSlotsInitialized(scene, *ordered, runtime);
        RefreshDispatchIndex(scene, runtime);
    }

    void SceneScriptBridge::OnUpdate(SceneData& scene, Timestep ts) {
        KITE_PROFILE_SCOPE_CAT("SceneScriptBridge::OnUpdate", "Scripts");
        DispatchPhase(scene, ts, &ScriptableEntity::OnUpdate);
    }

    void SceneScriptBridge::OnFixedUpdate(SceneData& scene, Timestep ts) {
        KITE_PROFILE_SCOPE_CAT("SceneScriptBridge::OnFixedUpdate", "Scripts");
        DispatchPhase(scene, ts, &ScriptableEntity::OnFixedUpdate);
    }

    void SceneScriptBridge::OnLateUpdate(SceneData& scene, Timestep ts) {
        KITE_PROFILE_SCOPE_CAT("SceneScriptBridge::OnLateUpdate", "Scripts");
        DispatchPhase(scene, ts, &ScriptableEntity::OnLateUpdate);
    }

    void SceneScriptBridge::OnRuntimeStop(SceneData& scene) {
        if (auto* runtimeScene = scene.GetRuntimeScene()) runtimeScene->GetScheduler().Reset();
        auto& registry = scene.GetRegistry();
        GetOrCreateIndex(scene).FullRefreshDirty = true;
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
        GetOrCreateIndex(scene).FullRefreshDirty = true;
    }

    void SceneScriptBridge::OnPreScriptReload(SceneData& scene) {
        auto* runtimeScene = scene.GetRuntimeScene();
        auto& registry = scene.GetRegistry();
        GetOrCreateIndex(scene).FullRefreshDirty = true;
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
        GetOrCreateIndex(scene).FullRefreshDirty = true;
    }

    void SceneScriptBridge::OnPostScriptReload(SceneData& scene, bool isRuntimeActive) {
        auto& registry = scene.GetRegistry();
        GetOrCreateIndex(scene).FullRefreshDirty = true;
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
        GetOrCreateIndex(scene).FullRefreshDirty = true;
    }

    void SceneScriptBridge::TeardownEntityScript(SceneData& scene, entt::entity entityID) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID)) return;

        if (registry.all_of<ScriptStackComponent>(entityID)) {
            if (auto* index = registry.ctx().find<ScriptDispatchIndex>()) {
                index->FullRefreshDirty = true;
                index->NonDormantEntities.remove(entityID);
                index->DirtyEntities.remove(entityID);
                index->EntitiesNeedingLifecycle.erase(entityID);
            }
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
        MarkEntityDirty(scene, entityID);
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
