#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/PhysicsScene.hpp>
#include <entt/entt.hpp>

namespace Kite {

    class SceneData;
    class Entity;

    struct PhysicsSyncStats {
        uint32_t ActiveBodiesSynced = 0;
        uint32_t JustDeactivatedSynced = 0;
        uint32_t TotalRegisteredBodies = 0;
    };

    struct ContactDispatchKey {
        u64 LowUUID = 0;
        u64 HighUUID = 0;
        u8 Type = 0;
        u8 IsTrigger = 0;

        bool operator==(const ContactDispatchKey& other) const = default;
    };

    class ScenePhysicsBridge {
    public:
        KITE_API static void InitializeBodyIndex(SceneData& scene);
        KITE_API static PhysicsSyncStats GetLastSyncStats(const SceneData& scene);

        // Drive kinematic physics bodies toward their authored/scripted world poses via MoveKinematic before simulation
        KITE_API static void SyncKinematicBodies(SceneData& scene, PhysicsScene* physicsScene, float fixedDt);

        // Apply relative wind aerodynamic drag forces to opted-in dynamic rigid bodies
        KITE_API static void ApplyWindForces(SceneData& scene, PhysicsScene* physicsScene);

        // Synchronize Jolt dynamic physics simulation body transforms into TransformComponents
        KITE_API static void SynchronizeTransforms(SceneData& scene, PhysicsScene* physicsScene);

        // Zero-drift physics restoration for pristine scene reset
        KITE_API static void RestoreBodies(SceneData& scene, PhysicsScene* physicsScene);

        // Atomically relocate an entity in world or local space, syncing ECS transform, physics body, character controller, and interpolation history
        KITE_API static bool TeleportEntity(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene,
                                   const glm::vec3& worldPosition, const glm::quat& worldRotation,
                                   bool resetVelocity = true);
        KITE_API static bool TeleportEntityLocal(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene,
                                        const glm::vec3& localTranslation, const glm::quat& localRotation,
                                        const glm::vec3& localScale, bool resetVelocity = true);

        // Clean up entity physics body and spatial index on destruction
        KITE_API static void TeardownEntityPhysics(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene);

        // Find entity associated with a given physics body handle / Jolt BodyID
        KITE_API static entt::entity FindEntityHandleByBodyID(const SceneData& scene, PhysicsBodyHandle handle);
        KITE_API static Entity FindEntityByBodyID(SceneData& scene, PhysicsBodyHandle handle);
        KITE_API static Entity FindEntityByBodyID(SceneData& scene, BodyID bodyID);

        // Bind a body created by the bridge or an external scene loader.
        KITE_API static void SetRuntimeBody(SceneData& scene, entt::entity entityID, PhysicsBodyHandle handle);
        KITE_API static void SetRuntimeBody(SceneData& scene, entt::entity entityID, BodyID bodyID);

        // Create, rebuild, or synchronize runtime body properties and transforms for an entity
        KITE_API static entt::entity FindOwningRigidBodyEntity(const SceneData& scene, entt::entity entityID);
        KITE_API static bool HasAnyColliderShape(const SceneData& scene, entt::entity entityID);
        KITE_API static void CreateBodyForEntity(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene);
        KITE_API static void RebuildBodyForEntity(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene);
        KITE_API static void SyncBodyProperties(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene);
        KITE_API static void SyncBodyTransformFromECS(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene);

        // Synchronize entity active state and collision layer with Jolt PhysicsScene
        KITE_API static void SyncEntityState(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene);
        KITE_API static void SyncEntityLayer(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene, u8 newLayer);

        // Drain queued contact/trigger events from PhysicsScene and dispatch deterministically
        KITE_API static void DispatchContactEvents(SceneData& scene, PhysicsScene* physicsScene);
    };

}
