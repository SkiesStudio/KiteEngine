#pragma once

#include <Kite/AssetSerializer.hpp>
#include <Kite/PhysicsHandles.hpp>
#include <Kite/UUID.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Kite {

    class PhysicsRagdoll;

    enum class RagdollMode : uint8_t {
        Disabled = 0,
        KinematicHitboxes = 1,
        FullRagdoll = 2,
        ActiveRagdoll = 3
    };

    struct RagdollBoneBinding {
        std::string BoneName;
        int32_t PartIndex = -1;
        int32_t SkeletonBoneIndex = -1;
        PhysicsBodyHandle RuntimeBody{};
    };

    /// Jolt-free ECS component driving skeletal hitboxes, active motor ragdolls, and full dynamic ragdolls.
    struct RagdollComponent {
        RagdollMode Mode = RagdollMode::Disabled;
        std::string AssetPath;
        UUID RagdollAsset{ 0 };
        bool AutoGenerateFromSkeleton = true;
        bool Stabilize = true;
        bool DisableCharacterControllerInFullRagdoll = true;
        uint8_t LayerIndex = 0;
        float MotorStiffness = 12.0f;
        float MotorDamping = 0.85f;
        float MaxMotorTorque = 1500.0f;
        float DefaultBoneRadius = 0.08f;
        float DefaultTotalMass = 70.0f;
        std::string PhysicsMaterialPath;
        UUID PhysicsMaterialAsset{ 0 };
        KitePhysicsRagdollAsset InlineDefinition;

        // Transient runtime state (excluded from serialization)
        std::shared_ptr<PhysicsRagdoll> RuntimeRagdoll;
        std::vector<RagdollBoneBinding> RuntimeBoneBindings;
        std::vector<glm::mat4> CachedWorldBoneMatrices;
        std::vector<glm::mat4> BindModelBoneMatrices;
        RagdollMode AppliedMode = RagdollMode::Disabled;
        bool HasValidWorldPoseCache = false;
        bool CharacterWasDisabledByRagdoll = false;
        bool NeedsPoseSnap = true;
        std::string LastDiagnostic;
    };

}
