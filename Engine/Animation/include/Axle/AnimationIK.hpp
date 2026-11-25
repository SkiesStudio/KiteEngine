#pragma once

#include <Axle/AnimationClip.hpp>
#include <Axle/AnimationPose.hpp>
#include <Axle/Skeleton.hpp>
#include <algorithm>
#include <functional>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <string>
#include <vector>

namespace Axle {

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

    /// Pure CPU analytical two-bone Foot IK + bounded pelvis adjustment solver.
    /// Scene provides contact trace callbacks (using filtered PhysicsScene queries); Animation never depends on Physics.
    class AnimationIKSolver {
    public:
        using ContactTraceFn = std::function<bool(const TwoBoneIKChainConfig& chain,
                                                  const glm::vec3& rayOriginWorld,
                                                  const glm::vec3& rayDirWorld,
                                                  float maxDistance,
                                                  FootContactSample& outSample)>;

        static bool IsBoneAncestorOf(const Skeleton& skeleton, int potentialAncestor, int boneIndex);

        /// Solve pelvis vertical adjustment and two-bone leg IK in place on ioPose.
        static bool SolveFootIK(AnimationPose& ioPose,
                                const Skeleton& skeleton,
                                const std::vector<size_t>& evalOrder,
                                const glm::mat4& entityWorldMatrix,
                                const ContactTraceFn& traceFn,
                                const FootIKConfig& config,
                                float fixedDt,
                                FootIKRuntimeState& ioState,
                                std::string* outDiagnostic = nullptr);
    };

}
