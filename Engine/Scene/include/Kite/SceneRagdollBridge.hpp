#pragma once

#include <Kite/PhysicsHandles.hpp>
#include <entt/entt.hpp>
#include <cstdint>
#include <string>

namespace Kite {

    class PhysicsScene;
    class SceneData;

    /// Lifecycle and simulation bridge between ECS RagdollComponent / AnimatorComponent and PhysicsRagdoll (Jolt-free header).
    class SceneRagdollBridge {
    public:
        static void InitializeSceneRagdolls(SceneData& scene, PhysicsScene* physicsScene, bool resetRuntimeState = true);
        static void SyncEntityRagdoll(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene);
        static void SyncEntityState(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene);

        /// Drive kinematic hitboxes or ActiveRagdoll motor targets from pre-physics animated skeleton poses.
        static void DrivePrePhysicsPoses(SceneData& scene, PhysicsScene* physicsScene, float dt);

        /// Read simulated ragdoll bone poses back after PhysicsScene::Step and apply them to Animator/Transform.
        static void WriteBackRagdollPoses(SceneData& scene, PhysicsScene* physicsScene);

        /// Re-apply FullRagdoll bone overrides after Animator evaluation before CurrTickPose / BoneSocket commit.
        static void ApplyPostAnimationOverrides(SceneData& scene);

        static bool IsEntityDrivenByFullRagdoll(const SceneData& scene, entt::entity entityID);

        static void TeardownEntityRagdoll(SceneData& scene, entt::entity entityID);
        static void TeardownAllRagdolls(SceneData& scene, bool resetModeState = false);

        /// Resolve which ragdoll entity and skeleton bone index own the hit PhysicsBodyHandle.
        static entt::entity FindEntityAndBoneByBody(const SceneData& scene,
                                                    PhysicsBodyHandle bodyHandle,
                                                    int32_t* outSkeletonBoneIndex = nullptr,
                                                    std::string* outBoneName = nullptr);
    };

}
