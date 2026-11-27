#include <Axle/SceneScriptBridge.hpp>
#include <Axle/Scene.hpp>
#include <Axle/SceneData.hpp>
#include <Axle/Entity.hpp>
#include <Axle/Components.hpp>
#include <Axle/ScriptComponents.hpp>
#include <Axle/ScriptableEntity.hpp>
#include <Axle/ScriptRegistry.hpp>
#include <Axle/ScriptHotReloadManager.hpp>
#include <algorithm>
#include <tuple>
#include <vector>

namespace Axle {

    namespace {

        struct OrderedSlotRef {
            int32_t ExecutionOrder = 0;
            u64 EntityUUID = 0;
            u64 SlotID = 0;
            entt::entity EntityHandle = entt::null;
        };

        u64 ResolveEntityUUID(const entt::registry& registry, entt::entity entityID) {
            if (registry.valid(entityID) && registry.all_of<IDComponent>(entityID)) {
                return static_cast<u64>(registry.get<IDComponent>(entityID).ID);
            }
            return static_cast<u64>(static_cast<uint32_t>(entityID));
        }

        std::vector<OrderedSlotRef> CollectOrderedSlots(entt::registry& registry) {
            std::vector<OrderedSlotRef> ordered;
            auto view = registry.view<ScriptStackComponent>();
            for (auto entityID : view) {
                const u64 entityUUID = ResolveEntityUUID(registry, entityID);
                const auto& stack = view.get<ScriptStackComponent>(entityID);
                for (const auto& slot : stack.Slots) {
                    ordered.push_back(OrderedSlotRef{
                        slot.ExecutionOrder,
                        entityUUID,
                        static_cast<u64>(slot.SlotID),
                        entityID
                    });
                }
            }
            std::sort(ordered.begin(), ordered.end(), [](const OrderedSlotRef& a, const OrderedSlotRef& b) {
                return std::tie(a.ExecutionOrder, a.EntityUUID, a.SlotID) <
                       std::tie(b.ExecutionOrder, b.EntityUUID, b.SlotID);
            });
            return ordered;
        }

        ScriptSlot* ResolveSlot(entt::registry& registry, const OrderedSlotRef& ref) {
            if (!registry.valid(ref.EntityHandle) || !registry.all_of<ScriptStackComponent>(ref.EntityHandle)) {
                return nullptr;
            }
            return registry.get<ScriptStackComponent>(ref.EntityHandle).FindSlot(UUID(ref.SlotID));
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

        void EnsureRuntimeSlotsInitialized(SceneData& scene) {
            auto& registry = scene.GetRegistry();
            auto* runtimeScene = scene.GetRuntimeScene();
            const bool isRuntime = (runtimeScene != nullptr && runtimeScene->IsRuntimeActive());
            const auto ordered = CollectOrderedSlots(registry);
            for (const auto& ref : ordered) {
                auto* slot = ResolveSlot(registry, ref);
                if (!slot) continue;

                const bool entityActive = IsEntityActive(registry, ref.EntityHandle, isRuntime);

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
                        instance->OnDisable();
                    }
                }
            }
        }

    } // namespace

    void SceneScriptBridge::OnRuntimeStart(SceneData& scene) {
        EnsureRuntimeSlotsInitialized(scene);
    }

    void SceneScriptBridge::OnUpdate(SceneData& scene, Timestep ts) {
        auto* runtimeScene = scene.GetRuntimeScene();
        if (runtimeScene && runtimeScene->IsRuntimeActive()) {
            EnsureRuntimeSlotsInitialized(scene);
        }
        SceneData::IterationScope iteration(scene);
        ScriptHotReloadManager::Get().SyncInputContext();
        auto& registry = scene.GetRegistry();
        const bool isRuntime = (runtimeScene != nullptr && runtimeScene->IsRuntimeActive());
        const auto ordered = CollectOrderedSlots(registry);
        for (const auto& ref : ordered) {
            auto* slot = ResolveSlot(registry, ref);
            if (!slot || !slot->Enabled || !IsEntityActive(registry, ref.EntityHandle, isRuntime)) continue;
            if (auto* instance = slot->GetInstance()) {
                instance->OnUpdate(ts);
            }
        }
    }

    void SceneScriptBridge::OnFixedUpdate(SceneData& scene, Timestep ts) {
        auto* runtimeScene = scene.GetRuntimeScene();
        if (runtimeScene && runtimeScene->IsRuntimeActive()) {
            EnsureRuntimeSlotsInitialized(scene);
        }
        SceneData::IterationScope iteration(scene);
        ScriptHotReloadManager::Get().SyncInputContext();
        auto& registry = scene.GetRegistry();
        const bool isRuntime = (runtimeScene != nullptr && runtimeScene->IsRuntimeActive());
        const auto ordered = CollectOrderedSlots(registry);
        for (const auto& ref : ordered) {
            auto* slot = ResolveSlot(registry, ref);
            if (!slot || !slot->Enabled || !IsEntityActive(registry, ref.EntityHandle, isRuntime)) continue;
            if (auto* instance = slot->GetInstance()) {
                instance->OnFixedUpdate(ts);
            }
        }
    }

    void SceneScriptBridge::OnLateUpdate(SceneData& scene, Timestep ts) {
        auto* runtimeScene = scene.GetRuntimeScene();
        if (runtimeScene && runtimeScene->IsRuntimeActive()) {
            EnsureRuntimeSlotsInitialized(scene);
        }
        SceneData::IterationScope iteration(scene);
        ScriptHotReloadManager::Get().SyncInputContext();
        auto& registry = scene.GetRegistry();
        const bool isRuntime = (runtimeScene != nullptr && runtimeScene->IsRuntimeActive());
        const auto ordered = CollectOrderedSlots(registry);
        for (const auto& ref : ordered) {
            auto* slot = ResolveSlot(registry, ref);
            if (!slot || !slot->Enabled || !IsEntityActive(registry, ref.EntityHandle, isRuntime)) continue;
            if (auto* instance = slot->GetInstance()) {
                instance->OnLateUpdate(ts);
            }
        }
    }

    void SceneScriptBridge::OnRuntimeStop(SceneData& scene) {
        auto& registry = scene.GetRegistry();
        auto ordered = CollectOrderedSlots(registry);
        for (auto it = ordered.rbegin(); it != ordered.rend(); ++it) {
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
        auto& registry = scene.GetRegistry();
        auto ordered = CollectOrderedSlots(registry);
        for (auto it = ordered.rbegin(); it != ordered.rend(); ++it) {
            auto* slot = ResolveSlot(registry, *it);
            if (!slot) continue;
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
        // Strict pre-FreeLibrary barrier: drop every script-owned UI callback and event bus listener.
        if (auto* runtimeScene = scene.GetRuntimeScene()) {
            runtimeScene->GetUIDataContext().ClearOwnedActions();
            runtimeScene->GetEventBus().Clear();
        }
    }

    void SceneScriptBridge::OnPostScriptReload(SceneData& scene, bool isRuntimeActive) {
        auto& registry = scene.GetRegistry();
        const auto ordered = CollectOrderedSlots(registry);
        for (const auto& ref : ordered) {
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
            for (auto it = stack.Slots.rbegin(); it != stack.Slots.rend(); ++it) {
                auto& slot = *it;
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
                    instance->OnDisable();
                }
            }
        }
    }

}