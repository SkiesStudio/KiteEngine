#pragma once
#include <Axle/Types.hpp>
#include <Axle/Timestep.hpp>
#include <Axle/AnimationPose.hpp>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <vector>

namespace Axle {

    class SceneData;
    class PhysicsScene;

    struct WorkerPoseScratchStats {
        uint32_t ThreadSlotCount = 0;
        size_t TotalRegisterCount = 0;
        size_t TotalBoneCapacity = 0;
        size_t EstimatedBytes = 0;
    };

    class SceneAnimationSystem {
    public:
        // Gate 1 (FixedControls, pre-physics): opt-in zero-cost early-out unless active actors set RequiresPrePhysicsPose.
        static void PreparePrePhysicsTargetPoses(SceneData& scene, Timestep fixedDt);

        // Gate 2 (AnimationVFX, post-physics): parallel Pose VM eval + RootMotion + FootIK + Commit + Sockets + Events + VFX.
        static void ExecuteAnimationVFXPhase(SceneData& scene, Timestep fixedDt, PhysicsScene* physicsScene = nullptr);

        // Post-pose topological BoneSocket resolution.
        static void ResolveBoneSockets(SceneData& scene);

        // Read-only telemetry for shared worker PoseEvalScratch arenas.
        static WorkerPoseScratchStats GetWorkerScratchStats();

        // Pure read-only presentation interpolation at alpha in [0, 1] without mutating simulation clocks.
        static bool SamplePresentationPose(const SceneData& scene,
                                           entt::entity entity,
                                           float alpha,
                                           AnimationPose& outPose,
                                           std::vector<glm::mat4>& outGlobalMatrices,
                                           std::vector<glm::mat4>& outSkinningMatrices,
                                           glm::mat4* outWorldTransform = nullptr);

        // Pure read-only presentation-interpolated BoneSocket world transform resolution.
        static bool ResolvePresentationSocketTransform(const SceneData& scene,
                                                       entt::entity socketEntity,
                                                       float alpha,
                                                       glm::mat4& outWorldTransform);
    };

}
