#pragma once

#include <Kite/AnimationPose.hpp>
#include <Kite/Export.hpp>
#include <Kite/Skeleton.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <functional>
#include <string>
#include <vector>

namespace Kite {

    struct LocomotionFootConfig {
        std::string Label;
        std::string HipBoneName;
        std::string KneeBoneName;
        std::string AnkleBoneName;
        std::string LockCurveName; // Optional curve name: >= LockCurveThreshold pins ankle in LWC world space
        glm::vec3 PoleOffsetLocal{ 0.0f, 0.0f, 1.0f };
        float MaxReachRatio = 0.995f;
        float Weight = 1.0f;
    };

    struct LocomotionWarpingConfig {
        bool Enabled = true;
        std::string PelvisBoneName = "Hips";
        std::string SpineRootBoneName = "Spine";
        float ReferenceClipSpeed = 2.0f;
        float MinStrideScale = 0.25f;
        float MaxStrideScale = 2.0f;
        float StrideWeight = 1.0f;
        float OrientationWeight = 1.0f;
        float MaxOrientationWarpRadians = 0.785398f; // 45 deg
        float SpineCounterRotationRatio = 0.75f;
        float HipHeightCompensationScale = 0.15f;
        float SpeedSmoothRate = 12.0f;
        float OrientationSmoothRate = 12.0f;
        bool EnableFootLocking = true;
        float LockCurveThreshold = 0.5f;
        float LockReleaseBlendRate = 18.0f;
        float MaxFootLockDistance = 0.65f;
        float TeleportResetDistance = 2.5f;
        glm::vec3 LocalForwardAxis{ 0.0f, 0.0f, 1.0f };
        glm::vec3 LocalUpAxis{ 0.0f, 1.0f, 0.0f };
        std::vector<LocomotionFootConfig> Feet;
    };

    struct LocomotionWarpingInput {
        glm::dvec3 ActorWorldPosD{ 0.0 };
        glm::mat4 ActorWorldMatrix{ 1.0f };
        glm::vec3 GroundVelocityWorld{ 0.0f };
        bool IsGrounded = true;
        std::function<float(const std::string&)> SampleCurveFn;
    };

    struct LocomotionFootLockState {
        glm::dvec3 AnchorWorldPosD{ 0.0 };
        float LockWeight = 0.0f;
        bool Anchored = false;
    };

    struct LocomotionWarpingRuntimeState {
        float SmoothedStrideScale = 1.0f;
        float SmoothedOrientationYaw = 0.0f;
        glm::dvec3 PrevActorWorldPosD{ 0.0 };
        bool Initialized = false;
        std::vector<LocomotionFootLockState> FootStates;
        std::vector<glm::mat4> ScratchGlobals;

        void Reset() noexcept {
            SmoothedStrideScale = 1.0f;
            SmoothedOrientationYaw = 0.0f;
            PrevActorWorldPosD = glm::dvec3(0.0);
            Initialized = false;
            FootStates.clear();
        }
    };

    /// Pure-CPU Stride & Orientation Warping + LWC Plantar Foot Locking solver.
    /// Zero dependency on Scene, Physics, or RHI modules.
    class LocomotionWarpingSolver {
    public:
        KITE_API static bool Solve(AnimationPose& ioPose,
                                   const Skeleton& skeleton,
                                   const std::vector<size_t>& evalOrder,
                                   const LocomotionWarpingConfig& config,
                                   const LocomotionWarpingInput& input,
                                   float fixedDt,
                                   LocomotionWarpingRuntimeState& ioState,
                                   std::string* outDiagnostic = nullptr);
    };

} // namespace Kite
