#pragma once
#include <Kite/Types.hpp>
#include <Kite/Timestep.hpp>
#include <entt/entt.hpp>
#include <glm/glm.hpp>

namespace Kite {

    class SceneData;
    class PhysicsScene;
    struct PhysicsImpactAudioComponent;

    struct SceneAudioOcclusionSettings {
        u32 MaxOcclusionQueriesPerTick = 8;
    };

    class SceneAudioBridge {
    public:
        // Initialize audio sources and trigger PlayOnAwake
        static void OnRuntimeStart(SceneData& scene);

        // Update listener velocity/transform, spatial sources, impact voice pools, and budgeted occlusion
        static void OnUpdate(SceneData& scene, Timestep ts, PhysicsScene* physicsScene = nullptr);

        // Stop all active audio sources and clear runtime impact/occlusion state
        static void OnRuntimeStop(SceneData& scene);

        // Clean up entity audio on destruction
        static void TeardownEntityAudio(SceneData& scene, entt::entity entityID);

        // Synchronize entity active state with audio playback
        static void SyncEntityState(SceneData& scene, entt::entity entityID);

        // Evaluate physics impact contact against PhysicsImpactAudioComponent cooldown/impulse/surface rules
        static bool OnPhysicsContact(SceneData& scene,
                                     entt::entity selfEntity,
                                     u64 otherPairKey,
                                     float relativeImpactSpeed,
                                     float normalImpulse,
                                     u32 otherSurfaceTagId,
                                     const glm::vec3& contactPoint,
                                     bool isTrigger);

        static void SetOcclusionSettings(SceneData& scene, const SceneAudioOcclusionSettings& settings);
        static SceneAudioOcclusionSettings GetOcclusionSettings(const SceneData& scene);
        static u32 GetLastTickOcclusionQueryCount(const SceneData& scene);
    };

}
