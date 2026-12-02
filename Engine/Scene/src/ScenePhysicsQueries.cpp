#include <Kite/ScenePhysicsQueries.hpp>

#include <Kite/AnimationComponents.hpp>
#include <Kite/CharacterController.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsJoltInterop.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/RagdollComponent.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/SceneRagdollBridge.hpp>

#include <algorithm>
#include <unordered_set>

namespace Kite {
    namespace {

        void AppendBodyHandleIfValid(std::vector<PhysicsBodyHandle>& outBodies, PhysicsBodyHandle handle) {
            if (handle.IsInvalid()) {
                return;
            }
            if (std::find(outBodies.begin(), outBodies.end(), handle) == outBodies.end()) {
                outBodies.push_back(handle);
            }
        }

        void CollectEntityOwnBodies(const entt::registry& registry,
                                    entt::entity entityID,
                                    std::vector<PhysicsBodyHandle>& outBodies) {
            if (entityID == entt::null || !registry.valid(entityID)) {
                return;
            }
            if (const auto* ccc = registry.try_get<CharacterControllerComponent>(entityID);
                ccc && ccc->RuntimeController) {
                AppendBodyHandleIfValid(outBodies, FromJoltBodyID(ccc->RuntimeController->GetInnerBodyID()));
            }
            if (const auto* rb = registry.try_get<RigidBody3D>(entityID)) {
                AppendBodyHandleIfValid(outBodies, rb->RuntimeBodyID);
            }
            if (const auto* rag = registry.try_get<RagdollComponent>(entityID)) {
                for (const auto& binding : rag->RuntimeBoneBindings) {
                    AppendBodyHandleIfValid(outBodies, binding.RuntimeBody);
                }
            }
        }

        struct ResolvedQueryFilter {
            std::vector<PhysicsBodyHandle> IgnoredBodies;
            PhysicsQueryFilter PhysicsFilter;
        };

        QueryTriggerMode ToPhysicsTriggerMode(SceneQueryTriggerMode mode) {
            switch (mode) {
                case SceneQueryTriggerMode::Include:
                    return QueryTriggerMode::Include;
                case SceneQueryTriggerMode::TriggersOnly:
                    return QueryTriggerMode::TriggersOnly;
                case SceneQueryTriggerMode::Ignore:
                default:
                    return QueryTriggerMode::Ignore;
            }
        }

        void BuildPhysicsFilter(const SceneData& scene,
                                const SceneQueryFilter& filter,
                                ResolvedQueryFilter& outResolved) {
            outResolved.IgnoredBodies.clear();
            for (const PhysicsBodyHandle h : filter.IgnoreBodies) {
                AppendBodyHandleIfValid(outResolved.IgnoredBodies, h);
            }
            const auto& registry = scene.GetRegistry();
            for (const Entity& entity : filter.IgnoreEntities) {
                CollectEntityOwnBodies(registry, static_cast<entt::entity>(entity), outResolved.IgnoredBodies);
            }
            if (filter.IgnoreSelfHierarchy && filter.SourceEntity != entt::null) {
                ScenePhysicsQueries::CollectHierarchyBodies(
                    scene, filter.SourceEntity, outResolved.IgnoredBodies, true, true);
            }

            outResolved.PhysicsFilter = {};
            outResolved.PhysicsFilter.LayerMask = filter.LayerMask;
            outResolved.PhysicsFilter.TriggerMode = ToPhysicsTriggerMode(filter.TriggerMode);
            outResolved.PhysicsFilter.MotionTypeMask = filter.MotionTypeMask;
            outResolved.PhysicsFilter.IgnoreBodies = outResolved.IgnoredBodies;
            outResolved.PhysicsFilter.HitBackFaces = filter.HitBackFaces;
        }

        SceneHitResult ToSceneHitResult(SceneData& scene, const RayCastHit& rawHit) {
            SceneHitResult result{};
            result.HitEntity = ScenePhysicsQueries::ResolveEntityForBody(scene, FromJoltBodyID(rawHit.HitBodyID));
            result.Position = rawHit.Position;
            result.Normal = rawHit.Normal;
            result.Distance = rawHit.Distance;
            result.Fraction = rawHit.Fraction;
            result.SubShapeIndex = rawHit.SubShapeIndex;
            result.SurfaceTagId = rawHit.SurfaceTagId;
            result.IsTrigger = rawHit.IsTrigger;
            return result;
        }

        bool ConvertHitList(SceneData& scene,
                            bool hasHits,
                            const std::vector<RayCastHit>& rawHits,
                            std::vector<SceneHitResult>& outHits) {
            outHits.clear();
            if (!hasHits) {
                return false;
            }
            outHits.reserve(rawHits.size());
            for (const RayCastHit& rawHit : rawHits) {
                outHits.push_back(ToSceneHitResult(scene, rawHit));
            }
            return !outHits.empty();
        }

        bool ConvertOverlapList(SceneData& scene,
                                bool hasHits,
                                const std::vector<PhysicsOverlapHit>& rawHits,
                                std::vector<SceneOverlapResult>& outResults) {
            outResults.clear();
            if (!hasHits) {
                return false;
            }
            outResults.reserve(rawHits.size());
            for (const PhysicsOverlapHit& raw : rawHits) {
                const PhysicsBodyHandle bodyHandle = FromJoltBodyID(raw.Body);
                SceneOverlapResult res{};
                res.HitEntity = ScenePhysicsQueries::ResolveEntityForBody(scene, bodyHandle);
                res.Body = bodyHandle;
                res.SubShapeIndex = raw.SubShapeIndex;
                res.SurfaceTagId = raw.SurfaceTagId;
                res.IsTrigger = raw.IsTrigger;
                outResults.push_back(res);
            }
            return !outResults.empty();
        }

    } // namespace

    void ScenePhysicsQueries::CollectHierarchyBodies(const SceneData& scene,
                                                     entt::entity rootEntity,
                                                     std::vector<PhysicsBodyHandle>& outBodies,
                                                     bool includeAncestors,
                                                     bool includeDescendants) {
        const auto& registry = scene.GetRegistry();
        if (rootEntity == entt::null || !registry.valid(rootEntity)) {
            return;
        }

        std::unordered_set<entt::entity> visited;
        if (includeAncestors) {
            entt::entity cur = rootEntity;
            for (int depth = 0; depth < 64 && cur != entt::null && registry.valid(cur); ++depth) {
                if (visited.insert(cur).second) {
                    CollectEntityOwnBodies(registry, cur, outBodies);
                }
                const auto* hc = registry.try_get<HierarchyComponent>(cur);
                if (!hc) {
                    break;
                }
                cur = hc->Parent;
            }
        }

        std::vector<entt::entity> stack;
        stack.push_back(rootEntity);
        while (!stack.empty()) {
            const entt::entity curr = stack.back();
            stack.pop_back();
            if (curr == entt::null || !registry.valid(curr)) {
                continue;
            }
            if (visited.insert(curr).second) {
                CollectEntityOwnBodies(registry, curr, outBodies);
            }
            if (!includeDescendants) {
                continue;
            }
            if (const auto* hc = registry.try_get<HierarchyComponent>(curr)) {
                for (entt::entity child : hc->Children) {
                    if (child != entt::null && registry.valid(child) && visited.find(child) == visited.end()) {
                        stack.push_back(child);
                    }
                }
            }
        }
    }

    entt::entity ScenePhysicsQueries::ResolveEntityHandleForBody(const SceneData& scene, PhysicsBodyHandle bodyHandle) {
        if (bodyHandle.IsInvalid()) {
            return entt::null;
        }
        if (const entt::entity rigidEntity = ScenePhysicsBridge::FindEntityHandleByBodyID(scene, bodyHandle);
            rigidEntity != entt::null) {
            return rigidEntity;
        }

        const auto& registry = scene.GetRegistry();
        const auto ccView = registry.view<const CharacterControllerComponent>();
        for (const entt::entity entityID : ccView) {
            const auto& ccc = ccView.get<const CharacterControllerComponent>(entityID);
            if (ccc.RuntimeController && FromJoltBodyID(ccc.RuntimeController->GetInnerBodyID()) == bodyHandle) {
                return entityID;
            }
        }
        return SceneRagdollBridge::FindEntityAndBoneByBody(scene, bodyHandle);
    }

    Entity ScenePhysicsQueries::ResolveEntityForBody(SceneData& scene, PhysicsBodyHandle bodyHandle) {
        const entt::entity entityID = ResolveEntityHandleForBody(scene, bodyHandle);
        return entityID != entt::null ? Entity{entityID, &scene} : Entity{};
    }

    bool ScenePhysicsQueries::Raycast(SceneData& scene,
                                      const PhysicsScene* physicsScene,
                                      const glm::vec3& origin,
                                      const glm::vec3& direction,
                                      float maxDistance,
                                      SceneHitResult& outHit,
                                      const SceneQueryFilter& filter) {
        outHit = {};
        if (!physicsScene) return false;
        ResolvedQueryFilter resolved;
        BuildPhysicsFilter(scene, filter, resolved);
        RayCastHit rawHit{};
        if (!physicsScene->CastRay(origin, direction, maxDistance, rawHit, resolved.PhysicsFilter)) {
            return false;
        }
        outHit = ToSceneHitResult(scene, rawHit);
        return true;
    }

    bool ScenePhysicsQueries::RaycastAll(SceneData& scene,
                                         const PhysicsScene* physicsScene,
                                         const glm::vec3& origin,
                                         const glm::vec3& direction,
                                         float maxDistance,
                                         std::vector<SceneHitResult>& outHits,
                                         const SceneQueryFilter& filter) {
        outHits.clear();
        if (!physicsScene) return false;
        ResolvedQueryFilter resolved;
        BuildPhysicsFilter(scene, filter, resolved);
        std::vector<RayCastHit> rawHits;
        const bool ok = physicsScene->CastRayAll(origin, direction, maxDistance, rawHits, resolved.PhysicsFilter);
        return ConvertHitList(scene, ok, rawHits, outHits);
    }

    bool ScenePhysicsQueries::RaycastAny(const SceneData& scene,
                                         const PhysicsScene* physicsScene,
                                         const glm::vec3& origin,
                                         const glm::vec3& direction,
                                         float maxDistance,
                                         const SceneQueryFilter& filter) {
        if (!physicsScene) return false;
        ResolvedQueryFilter resolved;
        BuildPhysicsFilter(scene, filter, resolved);
        return physicsScene->CastRayAny(origin, direction, maxDistance, resolved.PhysicsFilter);
    }

    bool ScenePhysicsQueries::SphereCast(SceneData& scene,
                                         const PhysicsScene* physicsScene,
                                         const glm::vec3& origin,
                                         float radius,
                                         const glm::vec3& direction,
                                         float maxDistance,
                                         SceneHitResult& outHit,
                                         const SceneQueryFilter& filter) {
        outHit = {};
        if (!physicsScene) return false;
        ResolvedQueryFilter resolved;
        BuildPhysicsFilter(scene, filter, resolved);
        RayCastHit rawHit{};
        if (!physicsScene->SphereCast(origin, radius, direction, maxDistance, rawHit, resolved.PhysicsFilter)) {
            return false;
        }
        outHit = ToSceneHitResult(scene, rawHit);
        return true;
    }

    bool ScenePhysicsQueries::SphereCastAll(SceneData& scene,
                                            const PhysicsScene* physicsScene,
                                            const glm::vec3& origin,
                                            float radius,
                                            const glm::vec3& direction,
                                            float maxDistance,
                                            std::vector<SceneHitResult>& outHits,
                                            const SceneQueryFilter& filter) {
        outHits.clear();
        if (!physicsScene) return false;
        ResolvedQueryFilter resolved;
        BuildPhysicsFilter(scene, filter, resolved);
        std::vector<RayCastHit> rawHits;
        const bool ok = physicsScene->SphereCastAll(origin, radius, direction, maxDistance, rawHits, resolved.PhysicsFilter);
        return ConvertHitList(scene, ok, rawHits, outHits);
    }

    bool ScenePhysicsQueries::BoxCast(SceneData& scene,
                                      const PhysicsScene* physicsScene,
                                      const glm::vec3& center,
                                      const glm::vec3& halfExtents,
                                      const glm::quat& orientation,
                                      const glm::vec3& direction,
                                      float maxDistance,
                                      SceneHitResult& outHit,
                                      const SceneQueryFilter& filter) {
        outHit = {};
        if (!physicsScene) return false;
        ResolvedQueryFilter resolved;
        BuildPhysicsFilter(scene, filter, resolved);
        RayCastHit rawHit{};
        if (!physicsScene->BoxCast(center, halfExtents, orientation, direction, maxDistance, rawHit, resolved.PhysicsFilter)) {
            return false;
        }
        outHit = ToSceneHitResult(scene, rawHit);
        return true;
    }

    bool ScenePhysicsQueries::BoxCastAll(SceneData& scene,
                                         const PhysicsScene* physicsScene,
                                         const glm::vec3& center,
                                         const glm::vec3& halfExtents,
                                         const glm::quat& orientation,
                                         const glm::vec3& direction,
                                         float maxDistance,
                                         std::vector<SceneHitResult>& outHits,
                                         const SceneQueryFilter& filter) {
        outHits.clear();
        if (!physicsScene) return false;
        ResolvedQueryFilter resolved;
        BuildPhysicsFilter(scene, filter, resolved);
        std::vector<RayCastHit> rawHits;
        const bool ok = physicsScene->BoxCastAll(center, halfExtents, orientation, direction, maxDistance, rawHits, resolved.PhysicsFilter);
        return ConvertHitList(scene, ok, rawHits, outHits);
    }

    bool ScenePhysicsQueries::CapsuleCast(SceneData& scene,
                                          const PhysicsScene* physicsScene,
                                          const glm::vec3& center,
                                          float radius,
                                          float halfHeight,
                                          const glm::quat& orientation,
                                          const glm::vec3& direction,
                                          float maxDistance,
                                          SceneHitResult& outHit,
                                          const SceneQueryFilter& filter) {
        outHit = {};
        if (!physicsScene) return false;
        ResolvedQueryFilter resolved;
        BuildPhysicsFilter(scene, filter, resolved);
        RayCastHit rawHit{};
        if (!physicsScene->CapsuleCast(center, radius, halfHeight, orientation, direction, maxDistance, rawHit, resolved.PhysicsFilter)) {
            return false;
        }
        outHit = ToSceneHitResult(scene, rawHit);
        return true;
    }

    bool ScenePhysicsQueries::CapsuleCastAll(SceneData& scene,
                                             const PhysicsScene* physicsScene,
                                             const glm::vec3& center,
                                             float radius,
                                             float halfHeight,
                                             const glm::quat& orientation,
                                             const glm::vec3& direction,
                                             float maxDistance,
                                             std::vector<SceneHitResult>& outHits,
                                             const SceneQueryFilter& filter) {
        outHits.clear();
        if (!physicsScene) return false;
        ResolvedQueryFilter resolved;
        BuildPhysicsFilter(scene, filter, resolved);
        std::vector<RayCastHit> rawHits;
        const bool ok = physicsScene->CapsuleCastAll(
            center, radius, halfHeight, orientation, direction, maxDistance, rawHits, resolved.PhysicsFilter);
        return ConvertHitList(scene, ok, rawHits, outHits);
    }

    bool ScenePhysicsQueries::OverlapSphere(SceneData& scene,
                                            const PhysicsScene* physicsScene,
                                            const glm::vec3& center,
                                            float radius,
                                            std::vector<SceneOverlapResult>& outResults,
                                            const SceneQueryFilter& filter) {
        outResults.clear();
        if (!physicsScene) return false;
        ResolvedQueryFilter resolved;
        BuildPhysicsFilter(scene, filter, resolved);
        std::vector<PhysicsOverlapHit> rawHits;
        const bool ok = physicsScene->OverlapSphere(center, radius, rawHits, resolved.PhysicsFilter);
        return ConvertOverlapList(scene, ok, rawHits, outResults);
    }

    bool ScenePhysicsQueries::OverlapBox(SceneData& scene,
                                         const PhysicsScene* physicsScene,
                                         const glm::vec3& center,
                                         const glm::vec3& halfExtents,
                                         const glm::quat& orientation,
                                         std::vector<SceneOverlapResult>& outResults,
                                         const SceneQueryFilter& filter) {
        outResults.clear();
        if (!physicsScene) return false;
        ResolvedQueryFilter resolved;
        BuildPhysicsFilter(scene, filter, resolved);
        std::vector<PhysicsOverlapHit> rawHits;
        const bool ok = physicsScene->OverlapBox(center, halfExtents, orientation, rawHits, resolved.PhysicsFilter);
        return ConvertOverlapList(scene, ok, rawHits, outResults);
    }

    bool ScenePhysicsQueries::OverlapCapsule(SceneData& scene,
                                             const PhysicsScene* physicsScene,
                                             const glm::vec3& center,
                                             float radius,
                                             float halfHeight,
                                             const glm::quat& orientation,
                                             std::vector<SceneOverlapResult>& outResults,
                                             const SceneQueryFilter& filter) {
        outResults.clear();
        if (!physicsScene) return false;
        ResolvedQueryFilter resolved;
        BuildPhysicsFilter(scene, filter, resolved);
        std::vector<PhysicsOverlapHit> rawHits;
        const bool ok = physicsScene->OverlapCapsule(center, radius, halfHeight, orientation, rawHits, resolved.PhysicsFilter);
        return ConvertOverlapList(scene, ok, rawHits, outResults);
    }

    bool ScenePhysicsQueries::CollidePoint(SceneData& scene,
                                           const PhysicsScene* physicsScene,
                                           const glm::vec3& point,
                                           std::vector<SceneOverlapResult>& outResults,
                                           const SceneQueryFilter& filter) {
        outResults.clear();
        if (!physicsScene) return false;
        ResolvedQueryFilter resolved;
        BuildPhysicsFilter(scene, filter, resolved);
        std::vector<PhysicsOverlapHit> rawHits;
        const bool ok = physicsScene->CollidePoint(point, rawHits, resolved.PhysicsFilter);
        return ConvertOverlapList(scene, ok, rawHits, outResults);
    }

    bool ScenePhysicsQueries::ClosestPoint(SceneData& scene,
                                           const PhysicsScene* physicsScene,
                                           const glm::vec3& point,
                                           float maxDistance,
                                           SceneHitResult& outHit,
                                           const SceneQueryFilter& filter) {
        outHit = {};
        if (!physicsScene) return false;
        ResolvedQueryFilter resolved;
        BuildPhysicsFilter(scene, filter, resolved);
        RayCastHit rawHit{};
        if (!physicsScene->ClosestPoint(point, maxDistance, rawHit, resolved.PhysicsFilter)) {
            return false;
        }
        outHit = ToSceneHitResult(scene, rawHit);
        return true;
    }

}
