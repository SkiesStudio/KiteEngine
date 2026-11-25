#include <Axle/Entity.hpp>
#include <Axle/DataComponents.hpp>
#include <Axle/SceneData.hpp>
#include <algorithm>
#include <unordered_set>

namespace Axle {

    const std::string& Entity::GetName() const {
        static const std::string s_Empty = "";
        if (!*this) return s_Empty;
        if (HasComponent<TagComponent>()) {
            return GetComponent<TagComponent>().Tag;
        }
        return s_Empty;
    }

    UUID Entity::GetUUID() const {
        if (!*this) return 0;
        if (HasComponent<IDComponent>()) {
            return GetComponent<IDComponent>().ID;
        }
        return 0;
    }

    Entity Entity::GetParent() const {
        if (!*this) return {};
        if (!HasComponent<HierarchyComponent>()) return {};

        const auto& hc = GetComponent<HierarchyComponent>();
        if (hc.Parent == entt::null || !m_Scene || !m_Scene->GetRegistry().valid(hc.Parent)) {
            return {};
        }

        return Entity(hc.Parent, m_Scene);
    }

    void Entity::Destroy(PhysicsScene* physicsScene) {
        if (m_Scene && *this) {
            m_Scene->DestroyEntityWithPhysics(*this, physicsScene);
            m_EntityHandle = entt::null;
        }
    }

    void Entity::SetParent(Entity parent, bool keepWorldPosition) {
        if (!*this || !m_Scene) return;

        // Prevent cross-scene parenting
        if (parent && parent.m_Scene != m_Scene) {
            return;
        }

        // Prevent self-parenting or parenting to a descendant
        if (parent && (parent == *this || parent.IsChildOf(*this))) {
            return;
        }

        m_Scene->SetParent(*this, parent, keepWorldPosition);
    }

    std::vector<Entity> Entity::GetChildren() const {
        std::vector<Entity> result;
        if (!*this || !HasComponent<HierarchyComponent>()) return result;

        const auto& hc = GetComponent<HierarchyComponent>();
        result.reserve(hc.Children.size());

        for (auto childHandle : hc.Children) {
            if (m_Scene && m_Scene->GetRegistry().valid(childHandle)) {
                result.emplace_back(childHandle, m_Scene);
            }
        }

        return result;
    }

    size_t Entity::GetChildCount() const {
        if (!*this || !HasComponent<HierarchyComponent>()) return 0;
        return GetComponent<HierarchyComponent>().Children.size();
    }

    Entity Entity::FindChildByTag(const std::string& tag, bool recursive) const {
        if (!*this || !HasComponent<HierarchyComponent>()) return {};

        const auto& hc = GetComponent<HierarchyComponent>();
        for (auto childHandle : hc.Children) {
            if (!m_Scene || !m_Scene->GetRegistry().valid(childHandle)) continue;

            Entity child(childHandle, m_Scene);
            if (child.GetName() == tag) {
                return child;
            }

            if (recursive) {
                Entity found = child.FindChildByTag(tag, true);
                if (found) return found;
            }
        }

        return {};
    }

    void Entity::ForEachChild(const std::function<void(Entity)>& func, bool recursive) const {
        if (!*this || !HasComponent<HierarchyComponent>()) return;

        auto childrenCopy = GetComponent<HierarchyComponent>().Children;
        for (auto childHandle : childrenCopy) {
            if (!m_Scene || !m_Scene->GetRegistry().valid(childHandle)) continue;

            Entity child(childHandle, m_Scene);
            func(child);

            if (recursive && child) {
                child.ForEachChild(func, true);
            }
        }
    }

    bool Entity::IsChildOf(Entity potentialParent) const {
        if (!*this || !potentialParent) return false;

        Entity current = GetParent();
        std::unordered_set<entt::entity> visited;
        while (current && visited.insert(current).second) {
            if (current == potentialParent) return true;
            current = current.GetParent();
        }

        return false;
    }

    glm::mat4 Entity::GetWorldTransform() const {
        if (!*this || !m_Scene) return glm::mat4(1.0f);
        return m_Scene->GetWorldTransform(m_EntityHandle);
    }

    glm::mat4 Entity::RecomputeWorldTransform() {
        if (!*this || !m_Scene) return glm::mat4(1.0f);
        return m_Scene->RecomputeWorldTransform(m_EntityHandle);
    }

    void Entity::SetEnabled(bool enabled) {
        if (*this && m_Scene) m_Scene->SetEntityEnabled(*this, enabled);
    }

    bool Entity::IsEnabledSelf() const {
        if (!*this || !HasComponent<EntityStateComponent>()) return static_cast<bool>(*this);
        return GetComponent<EntityStateComponent>().EnabledSelf;
    }

    bool Entity::IsEnabledInHierarchy() const {
        if (!*this || !m_Scene) return false;
        return m_Scene->IsEntityActiveInHierarchy(*this);
    }

    void Entity::SetVisible(bool visible) {
        if (*this && m_Scene) m_Scene->SetEntityVisible(*this, visible);
    }

    bool Entity::IsVisibleSelf() const {
        if (!*this || !HasComponent<EntityStateComponent>()) return static_cast<bool>(*this);
        return GetComponent<EntityStateComponent>().VisibleSelf;
    }

    bool Entity::IsVisibleInHierarchy() const {
        if (!*this || !m_Scene) return false;
        return m_Scene->IsEntityVisibleInHierarchy(*this);
    }

    void Entity::SetHiddenInGame(bool hiddenInGame) {
        if (*this && m_Scene) m_Scene->SetEntityHiddenInGame(*this, hiddenInGame);
    }

    bool Entity::IsHiddenInGame() const {
        if (!*this || !HasComponent<EntityStateComponent>()) return false;
        return GetComponent<EntityStateComponent>().HiddenInGame;
    }

    void Entity::SetEditorOnly(bool editorOnly) {
        if (*this && m_Scene) m_Scene->SetEntityEditorOnly(*this, editorOnly);
    }

    bool Entity::IsEditorOnly() const {
        if (!*this || !HasComponent<EntityStateComponent>()) return false;
        return GetComponent<EntityStateComponent>().EditorOnly;
    }

    void Entity::SetLayer(u8 layer) {
        if (*this && m_Scene) m_Scene->SetEntityLayer(*this, layer);
    }

    u8 Entity::GetLayer() const {
        if (!*this || !m_Scene) return 0;
        return m_Scene->GetEntityLayer(*this);
    }

    bool Entity::AddGameplayTag(const std::string& tag) {
        if (!*this || !m_Scene || !m_Scene->CanMutate()) return false;
        auto& gtc = HasComponent<GameplayTagComponent>()
            ? GetComponent<GameplayTagComponent>()
            : AddComponent<GameplayTagComponent>();
        return gtc.AddTag(tag);
    }

    bool Entity::RemoveGameplayTag(std::string_view tag) {
        if (!*this || !m_Scene || !m_Scene->CanMutate() || !HasComponent<GameplayTagComponent>()) return false;
        return GetComponent<GameplayTagComponent>().RemoveTag(tag);
    }

    bool Entity::HasGameplayTag(std::string_view tag, bool includeSubtags) const {
        if (!*this || !HasComponent<GameplayTagComponent>()) return false;
        const auto& gtc = GetComponent<GameplayTagComponent>();
        return includeSubtags ? gtc.HasTagPrefix(tag) : gtc.HasTag(tag);
    }

}
