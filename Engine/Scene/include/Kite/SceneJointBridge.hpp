#pragma once
#include <Kite/Types.hpp>
#include <entt/entt.hpp>

namespace Kite {

    class PhysicsScene;
    class SceneData;

    /// Bridges ECS joint components (Fixed, Hinge, Slider, Distance, ConeTwist, SixDOF)
    /// to PhysicsScene Jolt TwoBodyConstraints, breakage telemetry, and endpoint safety.
    class SceneJointBridge {
    public:
        static void InitializeSceneJoints(SceneData& scene, PhysicsScene* physicsScene, bool resetRuntimeState = true);
        static void SyncEntityJoints(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene);
        static void SyncJointsBeforeStep(SceneData& scene, PhysicsScene* physicsScene);
        static void EvaluateBreakageAndSync(SceneData& scene, PhysicsScene* physicsScene, float fixedDt);
        static void TeardownEntityJoints(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene);
        static void TeardownJointComponent(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene, entt::id_type componentType);
        static void TeardownAllJoints(SceneData& scene, PhysicsScene* physicsScene, bool resetBrokenState = false);
    };

}
