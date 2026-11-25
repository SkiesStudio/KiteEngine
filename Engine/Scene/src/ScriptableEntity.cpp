#include <Axle/ScriptableEntity.hpp>
#include <Axle/Scene.hpp>

namespace Axle {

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
            ctx->RegisterAction(actionName, std::move(callback), m_Entity.GetUUID());
        }
    }

    void ScriptableEntity::UnregisterUIActions() {
        if (!m_Entity) return;
        if (auto* ctx = GetUIDataContext()) {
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

}
