#pragma once

#include <Kite/AnimationPose.hpp>
#include <Kite/Export.hpp>
#include <Kite/Skeleton.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Kite {

    struct SpringBoneJointConfig {
        std::string BoneName;
        std::string ChildTipBoneName; // Optional: if empty, uses LocalAimAxis * TipBoneLength
        glm::vec3 LocalAimAxis{ 0.0f, 1.0f, 0.0f };
        float TipBoneLength = 0.15f;
        float Stiffness = 40.0f;          // Restoring spring rate (s^-2)
        float Damping = 8.0f;             // Velocity damping (s^-1)
        float GravityFactor = 1.0f;
        float WindDrag = 1.0f;
        float MaxConeAngleRadians = 1.047198f; // 60 deg max bend from animated pose
        float ColliderRadius = 0.03f;
        float Weight = 1.0f;
    };

    struct SpringBoneCapsuleCollider {
        std::string BoneName; // Optional: empty means actor root space
        glm::vec3 OffsetA{ 0.0f };
        glm::vec3 OffsetB{ 0.0f, 0.2f, 0.0f };
        float Radius = 0.08f;
    };

    struct SpringBoneConfig {
        bool Enabled = true;
        std::vector<SpringBoneJointConfig> Joints;
        std::vector<SpringBoneCapsuleCollider> Colliders;
        glm::vec3 Gravity{ 0.0f, -9.81f, 0.0f };
        float MaxSubstepDt = 1.0f / 120.0f;
        float MaxTipSpeed = 25.0f;
        float TeleportResetDistance = 2.5f;
        uint32_t WindLayerMask = 0xFFFFFFFFu;
    };

    struct SpringBoneJointState {
        glm::dvec3 TipWorldPosD{ 0.0 };
        glm::vec3 TipWorldVel{ 0.0f };
        bool Initialized = false;
    };

    struct SpringBoneRuntimeState {
        std::vector<SpringBoneJointState> JointStates;
        glm::dvec3 PrevActorWorldPosD{ 0.0 };
        bool ActorInitialized = false;
        std::vector<glm::mat4> ScratchGlobals;

        void Reset() noexcept {
            JointStates.clear();
            PrevActorWorldPosD = glm::dvec3(0.0);
            ActorInitialized = false;
        }
    };

    /// Pure-CPU spring/jiggle bone solver (0 Scene / Physics module dependencies).
    /// Wind is injected via callback sampled from Scene's M32 WindField.
    class SpringBoneSolver {
    public:
        using WindSampleFn = std::function<glm::vec3(const glm::dvec3& worldPosD)>;

        KITE_API static bool Solve(AnimationPose& ioPose,
                                   const Skeleton& skeleton,
                                   const std::vector<size_t>& evalOrder,
                                   const glm::dvec3& actorWorldPosD,
                                   const glm::mat4& actorWorldMatrix,
                                   const SpringBoneConfig& config,
                                   float fixedDt,
                                   const WindSampleFn& windSampleFn,
                                   SpringBoneRuntimeState& ioState,
                                   std::string* outDiagnostic = nullptr);
    };

} // namespace Kite
