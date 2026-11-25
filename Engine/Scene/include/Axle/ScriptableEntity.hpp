#pragma once
#include <Axle/Entity.hpp>
#include <Axle/Timestep.hpp>
#include <Axle/UI/UIDataContext.hpp>
#include <functional>
#include <string_view>
#include <utility>

namespace Axle {

    class ScriptableEntity {
    public:
        virtual ~ScriptableEntity() = default;

        template<typename T>
        T& GetComponent() {
            return m_Entity.GetComponent<T>();
        }

        template<typename T>
        const T& GetComponent() const {
            return m_Entity.GetComponent<T>();
        }

        template<typename T>
        bool HasComponent() const {
            return m_Entity.HasComponent<T>();
        }

        Entity GetEntity() const { return m_Entity; }
        void SetEntity(Entity entity) { m_Entity = entity; }

        // Hierarchy Traversal & Relationship Helpers
        Entity GetParent() const { return m_Entity.GetParent(); }
        void SetParent(Entity parent, bool keepWorldPosition = true) { m_Entity.SetParent(parent, keepWorldPosition); }
        std::vector<Entity> GetChildren() const { return m_Entity.GetChildren(); }
        size_t GetChildCount() const { return m_Entity.GetChildCount(); }
        Entity FindChildByTag(const std::string& tag, bool recursive = true) const { return m_Entity.FindChildByTag(tag, recursive); }
        void ForEachChild(const std::function<void(Entity)>& func, bool recursive = true) const { m_Entity.ForEachChild(func, recursive); }
        bool IsChildOf(Entity potentialParent) const { return m_Entity.IsChildOf(potentialParent); }
        const std::string& GetName() const { return m_Entity.GetName(); }
        glm::mat4 GetWorldTransform() const { return m_Entity.GetWorldTransform(); }
        glm::mat4 RecomputeWorldTransform() { return m_Entity.RecomputeWorldTransform(); }

        // Scoped Canvas2D UI Bridge & Host Runtime Control
        UIDataContext* GetUIDataContext() const;

        template<typename T>
        void SetUI(std::string_view key, T&& value) {
            if (auto* ctx = GetUIDataContext()) {
                ctx->Set(key, std::forward<T>(value));
            }
        }

        void RegisterUIAction(std::string_view actionName, std::function<void()> callback);
        void UnregisterUIActions();
        void RequestPause(bool paused);
        bool IsPaused() const;
        void RequestQuit();

        virtual void OnCreate() {}
        virtual void OnUpdate(Timestep ts) {}
        virtual void OnFixedUpdate(Timestep ts) {}
        virtual void OnLateUpdate(Timestep ts) {}
        virtual void OnDestroy() {}

    private:
        Entity m_Entity;
        friend class Scene;
    };

}
