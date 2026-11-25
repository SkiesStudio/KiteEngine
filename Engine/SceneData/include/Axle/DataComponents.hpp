#pragma once
#include <Axle/Types.hpp>
#include <Axle/UUID.hpp>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <string>
#include <vector>

namespace Axle {
    struct IDComponent {
        UUID ID;

        IDComponent() = default;
        IDComponent(const UUID& id)
            : ID(id) {}
    };

    struct TagComponent {
        std::string Tag;

        TagComponent() = default;
        TagComponent(const std::string& tag)
            : Tag(tag) {}
    };

    struct TransformComponent {
        glm::vec3 Translation{ 0.0f };
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec3 Scale{ 1.0f };

        glm::mat4 LocalMatrix{ 1.0f };
        glm::mat4 WorldMatrix{ 1.0f };

        TransformComponent() = default;
        TransformComponent(const glm::vec3& translation)
            : Translation(translation) {}
        TransformComponent(const glm::vec3& translation, const glm::vec3& scale)
            : Translation(translation), Scale(scale) {}
        TransformComponent(const glm::vec3& translation, const glm::quat& rotation, const glm::vec3& scale)
            : Translation(translation), Rotation(rotation), Scale(scale) {}

        glm::mat4 GetLocalTransform() const {
            return glm::translate(glm::mat4(1.0f), Translation)
                * glm::mat4_cast(Rotation)
                * glm::scale(glm::mat4(1.0f), Scale);
        }

        glm::mat4 GetTransform() const {
            return GetLocalTransform();
        }
    };

    struct HierarchyComponent {
        entt::entity Parent{ entt::null };
        std::vector<entt::entity> Children;
        bool InheritTransform = true;
        bool InheritScale = true;

        HierarchyComponent() = default;
        HierarchyComponent(entt::entity parent, bool inheritTransform = true, bool inheritScale = true)
            : Parent(parent), InheritTransform(inheritTransform), InheritScale(inheritScale) {}
    };
    using RelationshipComponent = HierarchyComponent; // Relationship / Scene Graph alias


    inline glm::mat4 InheritedParentTransform(const glm::mat4& parent, const HierarchyComponent& hierarchy) {
        if (!hierarchy.InheritTransform) return glm::mat4(1.0f);
        if (hierarchy.InheritScale) return parent;
        glm::mat4 rigid(1.0f);
        for (int axis = 0; axis < 3; ++axis) {
            const auto column = glm::vec3(parent[axis]);
            const float length = glm::length(column);
            rigid[axis] = glm::vec4(length > 1e-6f ? column / length : glm::vec3(axis == 0, axis == 1, axis == 2), 0.0f);
        }
        rigid[3] = parent[3];
        return rigid;
    }

    /**
     * @brief Unified actor lifecycle & visibility state with hierarchical inheritance.
     */
    struct EntityStateComponent {
        bool EnabledSelf = true;
        bool EnabledInHierarchy = true;
        bool VisibleSelf = true;
        bool VisibleInHierarchy = true;
        bool HiddenInGame = false;
        bool EditorOnly = false;

        bool IsActiveInSimulation(bool isRuntime) const {
            return EnabledInHierarchy && (!isRuntime || !EditorOnly);
        }

        bool IsVisibleInView(bool isRuntime) const {
            return EnabledInHierarchy && VisibleInHierarchy && (!isRuntime || (!HiddenInGame && !EditorOnly));
        }
    };

    /**
     * @brief User-defined gameplay/physics/selection layer index (0..31).
     */
    struct LayerComponent {
        static constexpr u8 MaxLayerIndex = 31;
        u8 Layer = 0;

        static u8 ClampLayer(u32 layer) {
            return static_cast<u8>(layer > MaxLayerIndex ? MaxLayerIndex : layer);
        }
    };

    /**
     * @brief Hierarchical dot-separated gameplay tags attached to an entity.
     */
    struct GameplayTagComponent {
        std::vector<std::string> Tags;

        bool HasTag(std::string_view tag) const {
            if (tag.empty()) return false;
            for (const auto& entry : Tags) {
                if (entry == tag) return true;
            }
            return false;
        }

        bool HasTagPrefix(std::string_view prefix) const {
            if (prefix.empty()) return false;
            for (const auto& entry : Tags) {
                if (entry == prefix) return true;
                if (entry.size() > prefix.size() &&
                    entry.compare(0, prefix.size(), prefix) == 0 &&
                    entry[prefix.size()] == '.') {
                    return true;
                }
            }
            return false;
        }

        bool AddTag(const std::string& tag) {
            if (tag.empty() || HasTag(tag)) return false;
            Tags.push_back(tag);
            return true;
        }

        bool RemoveTag(std::string_view tag) {
            for (size_t i = 0; i < Tags.size(); ++i) {
                if (Tags[i] == tag) {
                    Tags.erase(Tags.begin() + static_cast<std::ptrdiff_t>(i));
                    return true;
                }
            }
            return false;
        }
    };

    inline bool IsEntityActive(const entt::registry& registry, entt::entity id, bool isRuntime) {
        if (!registry.valid(id)) return false;
        if (const auto* state = registry.try_get<EntityStateComponent>(id)) {
            return state->IsActiveInSimulation(isRuntime);
        }
        return true;
    }

    inline bool IsEntityVisible(const entt::registry& registry, entt::entity id, bool isRuntime) {
        if (!registry.valid(id)) return false;
        if (const auto* state = registry.try_get<EntityStateComponent>(id)) {
            return state->IsVisibleInView(isRuntime);
        }
        return true;
    }

    inline u8 GetEntityLayerIndex(const entt::registry& registry, entt::entity id) {
        if (!registry.valid(id)) return 0;
        if (const auto* lc = registry.try_get<LayerComponent>(id)) {
            return LayerComponent::ClampLayer(lc->Layer);
        }
        return 0;
    }

    /**
     * @brief Pure-data movement & action buffer populated by PlayerControllerComponent.
     */
    struct PawnControlInputComponent {
        glm::vec2 MoveAxis{ 0.0f };
        glm::vec2 LookDelta{ 0.0f };
        glm::vec3 ControlEulerDeg{ 0.0f };
        bool JumpRequested = false;
        bool SprintHeld = false;
        u32 ActionMask = 0;

        void ResetTransient() {
            MoveAxis = glm::vec2(0.0f);
            LookDelta = glm::vec2(0.0f);
            JumpRequested = false;
            SprintHeld = false;
            ActionMask = 0;
        }
    };

    /**
     * @brief Player controller routing InputActionMap into a possessed Pawn entity.
     */
    struct PlayerControllerComponent {
        UUID PossessedPawnUUID{ 0 };
        bool AutoPossessOnStart = true;
        u8 PlayerIndex = 0;
        float LookSensitivity = 0.15f;
        float MinPitchDeg = -85.0f;
        float MaxPitchDeg = 85.0f;
        bool ConsumeInput = true;
        glm::vec3 ControlEulerDeg{ 0.0f };
    };

    /**
     * @brief Prefab instance provenance tracking (source asset & node identity for M21 variants).
     */
    struct PrefabInstanceComponent {
        std::string SourceAssetPath;
        UUID SourceUUID{ 0 };
        UUID InstanceNodeUUID{ 0 };
        bool IsRoot = false;

        PrefabInstanceComponent() = default;
        PrefabInstanceComponent(std::string sourcePath, UUID sourceUUID = UUID(0), UUID instanceNodeUUID = UUID(0), bool isRoot = false)
            : SourceAssetPath(std::move(sourcePath)), SourceUUID(sourceUUID), InstanceNodeUUID(instanceNodeUUID), IsRoot(isRoot) {}
    };
}
