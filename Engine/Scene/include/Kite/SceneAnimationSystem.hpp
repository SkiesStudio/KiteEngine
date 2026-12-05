#pragma once
#include <Kite/Types.hpp>
#include <Kite/Timestep.hpp>
#include <Kite/AnimationPose.hpp>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <vector>

namespace Kite {

    class SceneData;
    class PhysicsScene;

    struct WorkerPoseScratchStats {
        uint32_t ThreadSlotCount = 0;
        size_t TotalRegisterCount = 0;
        size_t TotalBoneCapacity = 0;
        size_t EstimatedBytes = 0;
    };

    struct CachedPresentationPose {
        AnimationPose Pose;
        std::vector<glm::mat4> GlobalMatrices;
        std::vector<glm::mat4> SkinningMatrices;
        std::vector<PackedBoneMatrix3x4> CurrPackedPalette;
        std::vector<PackedBoneMatrix3x4> PrevPackedPalette;
        glm::mat4 WorldTransform{ 1.0f };
        glm::mat4 PrevWorldTransform{ 1.0f };
        bool HasMotionHistory = false;
        uint64_t LODLayoutHash = 0;
    };

    struct PresentationPoseCacheStats {
        uint64_t Hits = 0;
        uint64_t Misses = 0;
        uint64_t PrevPaletteComputes = 0;
        size_t EntryCount = 0;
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

        // Shared per-frame presentation pose & packed skinning palette cache (zero double sampling).
        static const CachedPresentationPose* GetOrSamplePresentationPose(const SceneData& scene,
                                                                         entt::entity entity,
                                                                         float alpha,
                                                                         uint32_t compactPrefixBoneCount = 0);
        static PresentationPoseCacheStats GetPresentationCacheStats(const SceneData& scene);
        static void ResetPresentationCacheStats(const SceneData& scene);
        static void InvalidatePresentationPoseCache(const SceneData& scene);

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

        // Deterministic test hook to compare serial vs enkiTS-parallel Foot IK execution.
        KITE_API static void SetForceSerialFootIKForTests(bool forceSerial);
        KITE_API static bool IsForceSerialFootIKForTests();
    };

}
