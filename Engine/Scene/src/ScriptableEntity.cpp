#include <Axle/ScriptableEntity.hpp>
#include <Axle/Scene.hpp>
#include <Axle/Components.hpp>
#include <Axle/SceneCommandBuffer.hpp>
#include <cassert>

namespace Axle {

    SceneCommandBuffer& ScriptableEntity::GetCommandBuffer() {
        auto* sceneData = m_Entity.GetSceneData();
        assert(sceneData != nullptr && "ScriptableEntity::GetCommandBuffer requires a bound Entity");
        return sceneData->GetCommandBuffer();
    }

    PhysicsScene* ScriptableEntity::GetPhysicsScene() const {
        if (!m_Entity || !m_Entity.GetScene()) return nullptr;
        return m_Entity.GetScene()->GetPhysicsScene();
    }

    void ScriptableEntity::DestroySelf() {
        if (!m_Entity || !m_Entity.GetSceneData()) return;
        m_Entity.GetSceneData()->GetCommandBuffer().DestroyEntity(m_Entity);
    }

    Entity ScriptableEntity::InstantiatePrefab(const std::filesystem::path& filepath, const glm::vec3& spawnPosition) {
        if (!m_Entity || !m_Entity.GetSceneData()) return {};
        return m_Entity.GetSceneData()->InstantiatePrefab(filepath, spawnPosition);
    }

    std::vector<ScriptableEntity*> ScriptableEntity::GetAllScripts() const {
        std::vector<ScriptableEntity*> scripts;
        if (!m_Entity || !m_Entity.HasComponent<ScriptStackComponent>()) return scripts;
        const auto& stack = m_Entity.GetComponent<ScriptStackComponent>();
        scripts.reserve(stack.Slots.size());
        for (const auto& slot : stack.Slots) {
            if (auto* instance = slot.GetInstance()) {
                scripts.push_back(instance);
            }
        }
        return scripts;
    }

    UIDataContext* ScriptableEntity::GetUIDataContext() const {
        if (!m_Entity || !m_Entity.GetScene()) return nullptr;
        if (auto* runtimeScene = m_Entity.GetScene()->GetRuntimeScene()) {
            return &runtimeScene->GetUIDataContext();
        }
        return nullptr;
    }

    void ScriptableEntity::RegisterUIAction(std::string_view actionName, std::function<void()> callback) {
        if (!m_Entity || actionName.empty()) return;
        if (auto* ctx = GetUIDataContext()) {
            const UUID ownerId = (static_cast<u64>(m_SlotID) != 0) ? m_SlotID : m_Entity.GetUUID();
            ctx->RegisterAction(actionName, std::move(callback), ownerId);
        }
    }

    void ScriptableEntity::UnregisterUIActions() {
        if (!m_Entity) return;
        if (auto* ctx = GetUIDataContext()) {
            if (static_cast<u64>(m_SlotID) != 0) {
                ctx->UnregisterActionsByOwner(m_SlotID);
            }
            ctx->UnregisterActionsByOwner(m_Entity.GetUUID());
        }
    }

    void ScriptableEntity::RequestPause(bool paused) {
        if (!m_Entity || !m_Entity.GetScene()) return;
        if (auto* runtimeScene = m_Entity.GetScene()->GetRuntimeScene()) {
            runtimeScene->RequestPause(paused);
        }
    }

    bool ScriptableEntity::IsPaused() const {
        if (!m_Entity || !m_Entity.GetScene()) return false;
        if (auto* runtimeScene = m_Entity.GetScene()->GetRuntimeScene()) {
            return runtimeScene->IsPaused();
        }
        return false;
    }

    void ScriptableEntity::RequestQuit() {
        if (!m_Entity || !m_Entity.GetScene()) return;
        if (auto* runtimeScene = m_Entity.GetScene()->GetRuntimeScene()) {
            runtimeScene->RequestQuit();
        }
    }

    float ScriptableEntity::GetUnscaledDeltaTime() const {
        if (!m_Entity || !m_Entity.GetScene()) return 0.0f;
        if (auto* runtimeScene = m_Entity.GetScene()->GetRuntimeScene()) {
            return runtimeScene->GetUnscaledDeltaTime();
        }
        return 0.0f;
    }

    float ScriptableEntity::GetTimeScale() const {
        if (!m_Entity || !m_Entity.GetScene()) return 1.0f;
        if (auto* runtimeScene = m_Entity.GetScene()->GetRuntimeScene()) {
            return runtimeScene->GetTimeScale();
        }
        return 1.0f;
    }

    void ScriptableEntity::SetTimeScale(float timeScale) {
        if (!m_Entity || !m_Entity.GetScene()) return;
        if (auto* runtimeScene = m_Entity.GetScene()->GetRuntimeScene()) {
            runtimeScene->SetTimeScale(timeScale);
        }
    }

    void ScriptableEntity::RequestSceneLoad(const std::filesystem::path& scenePath) {
        if (!m_Entity || !m_Entity.GetScene()) return;
        if (auto* runtimeScene = m_Entity.GetScene()->GetRuntimeScene()) {
            runtimeScene->RequestSceneLoad(scenePath);
        }
    }

    std::vector<Entity> ScriptableEntity::FindEntitiesByGameplayTag(std::string_view tag, bool includeSubtags) const {
        if (!m_Entity || !m_Entity.GetSceneData()) return {};
        return m_Entity.GetSceneData()->FindEntitiesByGameplayTag(tag, includeSubtags);
    }

    std::vector<Entity> ScriptableEntity::FindEntitiesInLayer(u8 layer) const {
        if (!m_Entity || !m_Entity.GetSceneData()) return {};
        return m_Entity.GetSceneData()->FindEntitiesInLayer(layer);
    }

    u64 ScriptableEntity::SubscribeEvent(std::string eventName, SceneEventBus::CallbackFn callback) {
        if (!m_Entity || !m_Entity.GetScene()) return 0;
        if (auto* runtimeScene = m_Entity.GetScene()->GetRuntimeScene()) {
            const UUID ownerId = (static_cast<u64>(m_SlotID) != 0) ? m_SlotID : m_Entity.GetUUID();
            return runtimeScene->GetEventBus().Subscribe(std::move(eventName), ownerId, std::move(callback));
        }
        return 0;
    }

    bool ScriptableEntity::UnsubscribeEvent(u64 subscriptionId) {
        if (!m_Entity || !m_Entity.GetScene()) return false;
        if (auto* runtimeScene = m_Entity.GetScene()->GetRuntimeScene()) {
            return runtimeScene->GetEventBus().Unsubscribe(subscriptionId);
        }
        return false;
    }

    void ScriptableEntity::PublishEvent(SceneEvent event) {
        if (!m_Entity || !m_Entity.GetScene()) return;
        if (auto* runtimeScene = m_Entity.GetScene()->GetRuntimeScene()) {
            if (static_cast<u64>(event.SenderUUID) == 0) {
                event.SenderUUID = m_Entity.GetUUID();
            }
            runtimeScene->GetEventBus().Publish(std::move(event));
        }
    }

    void ScriptableEntity::PossessPawn(Entity pawn) {
        if (!m_Entity || !m_Entity.GetScene()) return;
        if (auto* runtimeScene = m_Entity.GetScene()->GetRuntimeScene()) {
            runtimeScene->PossessPawn(m_Entity, pawn);
        }
    }

    void ScriptableEntity::UnpossessPawn() {
        if (!m_Entity || !m_Entity.GetScene()) return;
        if (auto* runtimeScene = m_Entity.GetScene()->GetRuntimeScene()) {
            runtimeScene->UnpossessPawn(m_Entity);
        }
    }

    Entity ScriptableEntity::GetPossessedPawn() const {
        if (!m_Entity || !m_Entity.GetScene()) return {};
        if (auto* runtimeScene = m_Entity.GetScene()->GetRuntimeScene()) {
            return runtimeScene->GetPossessedPawn(m_Entity);
        }
        return {};
    }

}