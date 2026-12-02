#pragma once

#include <Kite/PhysicsHandles.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/Types.hpp>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <vector>

namespace Kite {

    class PhysicsScene;
    class SceneData;

    /// Entity-resolved, thread-safe read-only scene spatial query utilities and shared hierarchy body collector.
    class ScenePhysicsQueries {
    public:
        static void CollectHierarchyBodies(const SceneData& scene,
                                           entt::entity rootEntity,
                                           std::vector<PhysicsBodyHandle>& outBodies,
                                           bool includeAncestors = false,
                                           bool includeDescendants = true);

        static entt::entity ResolveEntityHandleForBody(const SceneData& scene, PhysicsBodyHandle bodyHandle);
        static Entity ResolveEntityForBody(SceneData& scene, PhysicsBodyHandle bodyHandle);

        static bool Raycast(SceneData& scene,
                            const PhysicsScene* physicsScene,
                            const glm::vec3& origin,
                            const glm::vec3& direction,
                            float maxDistance,
                            SceneHitResult& outHit,
                            const SceneQueryFilter& filter = {});

        static bool RaycastAll(SceneData& scene,
                               const PhysicsScene* physicsScene,
                               const glm::vec3& origin,
                               const glm::vec3& direction,
                               float maxDistance,
                               std::vector<SceneHitResult>& outHits,
                               const SceneQueryFilter& filter = {});

        static bool RaycastAny(const SceneData& scene,
                               const PhysicsScene* physicsScene,
                               const glm::vec3& origin,
                               const glm::vec3& direction,
                               float maxDistance,
                               const SceneQueryFilter& filter = {});

        static bool SphereCast(SceneData& scene,
                               const PhysicsScene* physicsScene,
                               const glm::vec3& origin,
                               float radius,
                               const glm::vec3& direction,
                               float maxDistance,
                               SceneHitResult& outHit,
                               const SceneQueryFilter& filter = {});

        static bool SphereCastAll(SceneData& scene,
                                  const PhysicsScene* physicsScene,
                                  const glm::vec3& origin,
                                  float radius,
                                  const glm::vec3& direction,
                                  float maxDistance,
                                  std::vector<SceneHitResult>& outHits,
                                  const SceneQueryFilter& filter = {});

        static bool BoxCast(SceneData& scene,
                            const PhysicsScene* physicsScene,
                            const glm::vec3& center,
                            const glm::vec3& halfExtents,
                            const glm::quat& orientation,
                            const glm::vec3& direction,
                            float maxDistance,
                            SceneHitResult& outHit,
                            const SceneQueryFilter& filter = {});

        static bool BoxCastAll(SceneData& scene,
                               const PhysicsScene* physicsScene,
                               const glm::vec3& center,
                               const glm::vec3& halfExtents,
                               const glm::quat& orientation,
                               const glm::vec3& direction,
                               float maxDistance,
                               std::vector<SceneHitResult>& outHits,
                               const SceneQueryFilter& filter = {});

        static bool CapsuleCast(SceneData& scene,
                                const PhysicsScene* physicsScene,
                                const glm::vec3& center,
                                float radius,
                                float halfHeight,
                                const glm::quat& orientation,
                                const glm::vec3& direction,
                                float maxDistance,
                                SceneHitResult& outHit,
                                const SceneQueryFilter& filter = {});

        static bool CapsuleCastAll(SceneData& scene,
                                   const PhysicsScene* physicsScene,
                                   const glm::vec3& center,
                                   float radius,
                                   float halfHeight,
                                   const glm::quat& orientation,
                                   const glm::vec3& direction,
                                   float maxDistance,
                                   std::vector<SceneHitResult>& outHits,
                                   const SceneQueryFilter& filter = {});

        static bool OverlapSphere(SceneData& scene,
                                  const PhysicsScene* physicsScene,
                                  const glm::vec3& center,
                                  float radius,
                                  std::vector<SceneOverlapResult>& outResults,
                                  const SceneQueryFilter& filter = {});

        static bool OverlapBox(SceneData& scene,
                               const PhysicsScene* physicsScene,
                               const glm::vec3& center,
                               const glm::vec3& halfExtents,
                               const glm::quat& orientation,
                               std::vector<SceneOverlapResult>& outResults,
                               const SceneQueryFilter& filter = {});

        static bool OverlapCapsule(SceneData& scene,
                                   const PhysicsScene* physicsScene,
                                   const glm::vec3& center,
                                   float radius,
                                   float halfHeight,
                                   const glm::quat& orientation,
                                   std::vector<SceneOverlapResult>& outResults,
                                   const SceneQueryFilter& filter = {});

        static bool CollidePoint(SceneData& scene,
                                 const PhysicsScene* physicsScene,
                                 const glm::vec3& point,
                                 std::vector<SceneOverlapResult>& outResults,
                                 const SceneQueryFilter& filter = {});

        static bool ClosestPoint(SceneData& scene,
                                 const PhysicsScene* physicsScene,
                                 const glm::vec3& point,
                                 float maxDistance,
                                 SceneHitResult& outHit,
                                 const SceneQueryFilter& filter = {});
    };

}
