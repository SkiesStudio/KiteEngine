#pragma once

#include <Kite/Export.hpp>
#include <Kite/AnimationClip.hpp>
#include <Kite/AnimationPose.hpp>
#include <Kite/Skeleton.hpp>
#include <algorithm>
#include <functional>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    struct TwoBoneIKChainConfig {
        AnimationId Id;
        std::string Label;
        std::string HipBoneName;
        std::string KneeBoneName;
        std::string AnkleBoneName;
        glm::vec3 PoleOffsetLocal{ 0.0f, 0.0f, 1.0f };
        float FootSoleHeight = 0.08f;
        float TraceStartAboveAnkle = 0.45f;
        float TraceMaxDistance = 1.1f;
        float SphereRadius = 0.05f;
        float MaxSlopeRadians = 0.872665f; // ~50 deg
        float Weight = 1.0f;
    };

    struct FootContactSample {
        bool HasHit = false;
        bool Walkable = false;
        glm::vec3 ContactWorldPoint{ 0.0f };
        glm::vec3 ContactWorldNormal{ 0.0f, 1.0f, 0.0f };
        float FootTargetWorldY = 0.0f;
        float RequiredVerticalShift = 0.0f;
    };

    struct FootIKConfig {
        bool Enabled = true;
        std::string PelvisBoneName = "Hips";
        float MaxPelvisStepDown = 0.4f;
        float MaxPelvisStepUp = 0.1f;
        float PelvisSmoothSpeed = 16.0f;
        float FootSmoothSpeed = 20.0f;
        float MaxReachRatio = 0.995f;
        std::vector<TwoBoneIKChainConfig> Feet;
    };

    struct FootIKResolvedChain {
        bool Valid = false;
        int HipIdx = -1;
        int KneeIdx = -1;
        int AnkleIdx = -1;
        glm::vec3 BaseAnkleObjPos{ 0.0f };
        glm::vec3 TargetAnkleObjPos{ 0.0f };
        float DesiredFootDeltaObjY = 0.0f;
    };

    struct FootIKRuntimeState {
        float SmoothedPelvisOffsetY = 0.0f;
        std::vector<float> SmoothedFootOffsetY;
        std::vector<FootContactSample> LastContacts;
        std::vector<glm::mat4> ScratchGlobals;
        std::vector<FootIKResolvedChain> ScratchChains;
        bool ContinuityValid = false;

        void Reset() {
            SmoothedPelvisOffsetY = 0.0f;
            std::fill(SmoothedFootOffsetY.begin(), SmoothedFootOffsetY.end(), 0.0f);
            std::fill(LastContacts.begin(), LastContacts.end(), FootContactSample{});
            ContinuityValid = false;
        }
    };

    struct LookAtBoneEntry {
        std::string BoneName;
        float Weight = 0.25f;
        float MaxYawRadians = 0.785398f;   // 45 deg
        float MaxPitchRadians = 0.523599f; // 30 deg
    };

    struct LookAtIKConfig {
        bool Enabled = true;
        std::vector<LookAtBoneEntry> Bones;
        glm::vec3 LocalForwardAxis{ 0.0f, 0.0f, 1.0f };
        glm::vec3 LocalUpAxis{ 0.0f, 1.0f, 0.0f };
        float SmoothSpeed = 14.0f;
        float MasterWeight = 1.0f;
    };

    struct LookAtIKRuntimeState {
        glm::vec3 SmoothedTargetLocalPos{ 0.0f, 0.0f, 1.0f };
        bool ContinuityValid = false;
        std::vector<glm::mat4> ScratchGlobals;

        void Reset() noexcept {
            SmoothedTargetLocalPos = glm::vec3(0.0f, 0.0f, 1.0f);
            ContinuityValid = false;
        }
    };

    struct HandIKChainConfig {
        std::string Label;
        std::string UpperArmBoneName;
        std::string ForearmBoneName;
        std::string HandBoneName;
        glm::vec3 PoleOffsetLocal{ 0.0f, 0.0f, -1.0f };
        float MaxReachRatio = 0.995f;
        float SmoothSpeed = 20.0f;
        float PositionWeight = 1.0f;
        float RotationWeight = 0.0f;
    };

    struct HandIKTargetInput {
        bool Active = false;
        glm::vec3 TargetActorLocalPos{ 0.0f };
        glm::quat TargetActorLocalRot{ 1.0f, 0.0f, 0.0f, 0.0f };
        bool HasPoleTarget = false;
        glm::vec3 PoleActorLocalPos{ 0.0f };
    };

    struct HandIKRuntimeState {
        std::vector<glm::vec3> SmoothedTargetPos;
        std::vector<uint8_t> ContinuityValid;
        std::vector<glm::mat4> ScratchGlobals;

        void Reset() noexcept {
            std::fill(ContinuityValid.begin(), ContinuityValid.end(), uint8_t{ 0 });
        }
    };

    enum class ChainIKAlgorithm : uint8_t {
        FABRIK = 0,
        CCD = 1
    };

    struct ChainIKConfig {
        std::string Label;
        std::string RootBoneName; // Optional: if empty, climbs ChainLength parent links from TipBoneName
        std::string TipBoneName;
        uint32_t ChainLength = 3u;
        ChainIKAlgorithm Algorithm = ChainIKAlgorithm::FABRIK;
        uint32_t MaxIterations = 12u;
        float Tolerance = 1e-3f;
        float Weight = 1.0f;
        float SmoothSpeed = 20.0f;
        float MaxBoneBendRadians = 3.14159265f;
    };

    struct ChainIKTargetInput {
        bool Active = false;
        glm::vec3 TargetActorLocalPos{ 0.0f };
        bool HasPoleTarget = false;
        glm::vec3 PoleActorLocalPos{ 0.0f };
    };

    struct ChainIKRuntimeState {
        std::vector<glm::vec3> SmoothedTargetPos;
        std::vector<uint8_t> ContinuityValid;
        std::vector<glm::mat4> ScratchGlobals;

        void Reset() noexcept {
            std::fill(ContinuityValid.begin(), ContinuityValid.end(), uint8_t{ 0 });
        }
    };

    /// Pure CPU analytical two-bone Foot IK, Look-At / Aim IK, Hand IK, and Multi-Bone FABRIK/CCD solver.
    /// Scene provides contact trace callbacks (using filtered PhysicsScene queries); Animation never depends on Physics.
    class AnimationIKSolver {
    public:
        using ContactTraceFn = std::function<bool(const TwoBoneIKChainConfig& chain,
                                                  const glm::vec3& rayOriginWorld,
                                                  const glm::vec3& rayDirWorld,
                                                  float maxDistance,
                                                  FootContactSample& outSample)>;

        KITE_API static bool IsBoneAncestorOf(const Skeleton& skeleton, int potentialAncestor, int boneIndex);

        /// Solve pelvis vertical adjustment and two-bone leg IK in place on ioPose.
        KITE_API static bool SolveFootIK(AnimationPose& ioPose,
                                         const Skeleton& skeleton,
                                         const std::vector<size_t>& evalOrder,
                                         const glm::mat4& entityWorldMatrix,
                                         const ContactTraceFn& traceFn,
                                         const FootIKConfig& config,
                                         float fixedDt,
                                         FootIKRuntimeState& ioState,
                                         std::string* outDiagnostic = nullptr);

        /// M38-B1.1: Distributed Look-At / Aim Offset IK across weighted spine/neck/head chains.
        KITE_API static bool SolveLookAtIK(AnimationPose& ioPose,
                                           const Skeleton& skeleton,
                                           const std::vector<size_t>& evalOrder,
                                           const glm::vec3& targetActorLocalPos,
                                           bool targetActive,
                                           const LookAtIKConfig& config,
                                           float fixedDt,
                                           LookAtIKRuntimeState& ioState,
                                           std::string* outDiagnostic = nullptr);

        /// M38-B1.1: Analytical Two-Bone Arm / Hand IK with pole-vector orientation and optional wrist rotation match.
        KITE_API static bool SolveHandIK(AnimationPose& ioPose,
                                         const Skeleton& skeleton,
                                         const std::vector<size_t>& evalOrder,
                                         std::span<const HandIKChainConfig> chains,
                                         std::span<const HandIKTargetInput> targets,
                                         float fixedDt,
                                         HandIKRuntimeState& ioState,
                                         std::string* outDiagnostic = nullptr);

        /// M38-B1.2: Multi-bone FABRIK / CCD chain IK solver for tails, tentacles, spines, and robot arms.
        KITE_API static bool SolveChainIK(AnimationPose& ioPose,
                                          const Skeleton& skeleton,
                                          const std::vector<size_t>& evalOrder,
                                          std::span<const ChainIKConfig> chains,
                                          std::span<const ChainIKTargetInput> targets,
                                          float fixedDt,
                                          ChainIKRuntimeState& ioState,
                                          std::string* outDiagnostic = nullptr);
    };

}
