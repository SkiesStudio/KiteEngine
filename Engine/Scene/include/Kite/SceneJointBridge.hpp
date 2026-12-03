#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <entt/entt.hpp>

namespace Kite {

    class PhysicsScene;
    class SceneData;

    /// Bridges ECS joint components (Fixed, Hinge, Slider, Distance, ConeTwist, SixDOF)
    /// to PhysicsScene Jolt TwoBodyConstraints, breakage telemetry, and endpoint safety.
    class SceneJointBridge {
    public:
        KITE_API static void InitializeSceneJoints(SceneData& scene, PhysicsScene* physicsScene, bool resetRuntimeState = true);
        KITE_API static void SyncEntityJoints(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene);
        KITE_API static void SyncJointsBeforeStep(SceneData& scene, PhysicsScene* physicsScene);
        KITE_API static void EvaluateBreakageAndSync(SceneData& scene, PhysicsScene* physicsScene, float fixedDt);
        KITE_API static void TeardownEntityJoints(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene);
        KITE_API static void TeardownJointComponent(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene, entt::id_type componentType);
        KITE_API static void TeardownAllJoints(SceneData& scene, PhysicsScene* physicsScene, bool resetBrokenState = false);
    };

}
