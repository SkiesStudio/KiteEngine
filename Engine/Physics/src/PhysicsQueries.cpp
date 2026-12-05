#include "PhysicsSceneInternal.hpp"

#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/CompoundShape.h>
#include <Jolt/Physics/Collision/ShapeFilter.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollidePointResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/TransformedShape.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyLock.h>

#include <algorithm>
#include <cmath>

namespace Kite {
    using namespace PhysicsDetail;

    namespace {
        struct ScopedQueryGuard {
            std::atomic<u32>& Counter;
            explicit ScopedQueryGuard(std::atomic<u32>& counter) noexcept : Counter(counter) {
                Counter.fetch_add(1u, std::memory_order_relaxed);
            }
            ~ScopedQueryGuard() {
                Counter.fetch_sub(1u, std::memory_order_relaxed);
            }
        };

        PhysicsQueryFilter MakeLegacyQueryFilter(u32 layerMask,
                                                 bool ignoreTriggers,
                                                 BodyID ignoreBody,
                                                 std::span<const BodyID> additionalIgnoredBodies,
                                                 bool hitBackFaces) {
            PhysicsQueryFilter filter;
            filter.LayerMask = layerMask;
            filter.TriggerMode = ignoreTriggers ? QueryTriggerMode::Ignore : QueryTriggerMode::Include;
            filter.MotionTypeMask = PhysicsMotionTypeMask::All;
            filter.IgnoreBody = ignoreBody;
            filter.AdditionalIgnoredBodies = additionalIgnoredBodies;
            filter.HitBackFaces = hitBackFaces;
            return filter;
        }

        bool IsLeafShapeTriggerMaterial(const JPH::Shape* shape, const JPH::SubShapeID& subShapeID) {
            if (!shape) return false;
            const auto* kiteMat = JPH::DynamicCast<KiteJoltMaterial>(shape->GetMaterial(subShapeID));
            return kiteMat && kiteMat->IsTrigger();
        }

        bool ShapeContainsAnyTriggerMaterial(const JPH::Shape* shape) {
            if (!shape) return false;
            const JPH::Shape* cur = shape;
            while (cur && cur->GetType() == JPH::EShapeType::Decorated) {
                cur = static_cast<const JPH::DecoratedShape*>(cur)->GetInnerShape();
            }
            if (!cur) return false;
            if (cur->GetType() == JPH::EShapeType::Compound) {
                const auto* compound = static_cast<const JPH::CompoundShape*>(cur);
                const JPH::uint count = compound->GetNumSubShapes();
                for (JPH::uint i = 0; i < count; ++i) {
                    if (ShapeContainsAnyTriggerMaterial(compound->GetSubShape(i).mShape.GetPtr())) {
                        return true;
                    }
                }
                return false;
            }
            return IsLeafShapeTriggerMaterial(cur, JPH::SubShapeID());
        }

        class QueryBroadPhaseLayerFilter final : public JPH::BroadPhaseLayerFilter {
        public:
            explicit QueryBroadPhaseLayerFilter(const PhysicsQueryFilter& filter) : m_Filter(filter) {}

            bool ShouldCollide(JPH::BroadPhaseLayer inLayer) const override {
                if (inLayer == BroadPhaseLayers::STATIC_SENSOR &&
                    m_Filter.TriggerMode == QueryTriggerMode::Ignore) {
                    return false;
                }
                if (inLayer == BroadPhaseLayers::NON_MOVING || inLayer == BroadPhaseLayers::STATIC_SENSOR) {
                    return (m_Filter.MotionTypeMask & PhysicsMotionTypeMask::Static) != 0u;
                }
                if (inLayer == BroadPhaseLayers::MOVING || inLayer == BroadPhaseLayers::DEBRIS) {
                    return (m_Filter.MotionTypeMask & (PhysicsMotionTypeMask::Dynamic | PhysicsMotionTypeMask::Kinematic)) != 0u;
                }
                return true;
            }

        private:
            const PhysicsQueryFilter& m_Filter;
        };

        class GameLayerMaskFilter final : public JPH::ObjectLayerFilter {
        public:
            explicit GameLayerMaskFilter(u32 layerMask) : m_LayerMask(layerMask) {}

            bool ShouldCollide(JPH::ObjectLayer inLayer) const override {
                const u8 gameLayer = Layers::GetGameLayer(inLayer);
                return (m_LayerMask & (1u << gameLayer)) != 0u;
            }

        private:
            u32 m_LayerMask = 0xFFFFFFFFu;
        };

        class QueryBodyFilter final : public JPH::BodyFilter {
        public:
            explicit QueryBodyFilter(const PhysicsQueryFilter& filter) : m_Filter(filter) {}

            bool ShouldCollide(const JPH::BodyID& inBodyID) const override {
                return !IsIgnoredBody(inBodyID);
            }

            bool ShouldCollideLocked(const JPH::Body& inBody) const override {
                if (IsIgnoredBody(inBody.GetID())) return false;
                const JPH::EMotionType mt = inBody.GetMotionType();
                const u8 mtBit = (mt == JPH::EMotionType::Static)
                    ? PhysicsMotionTypeMask::Static
                    : (mt == JPH::EMotionType::Kinematic ? PhysicsMotionTypeMask::Kinematic : PhysicsMotionTypeMask::Dynamic);
                if ((m_Filter.MotionTypeMask & mtBit) == 0u) return false;

                switch (m_Filter.TriggerMode) {
                    case QueryTriggerMode::Ignore:
                        return !inBody.IsSensor();
                    case QueryTriggerMode::Include:
                        return true;
                    case QueryTriggerMode::TriggersOnly:
                        return inBody.IsSensor() || ShapeContainsAnyTriggerMaterial(inBody.GetShape());
                }
                return true;
            }

        private:
            bool IsIgnoredBody(const JPH::BodyID& id) const {
                if (!m_Filter.IgnoreBody.IsInvalid() && id == m_Filter.IgnoreBody) return true;
                for (const BodyID& ignored : m_Filter.AdditionalIgnoredBodies) {
                    if (!ignored.IsInvalid() && id == ignored) return true;
                }
                const u32 rawId = id.GetIndexAndSequenceNumber();
                for (const PhysicsBodyHandle& ignoredHandle : m_Filter.IgnoreBodies) {
                    if (!ignoredHandle.IsInvalid() && ignoredHandle.Raw == rawId) return true;
                }
                return false;
            }

            const PhysicsQueryFilter& m_Filter;
        };

        class QueryShapeFilter final : public JPH::ShapeFilter {
        public:
            explicit QueryShapeFilter(QueryTriggerMode triggerMode) : m_TriggerMode(triggerMode) {}

            bool ShouldCollide(const JPH::Shape* inShape2, const JPH::SubShapeID& inSubShapeIDOfShape2) const override {
                (void)inSubShapeIDOfShape2;
                if (m_TriggerMode != QueryTriggerMode::Ignore || !inShape2) return true;
                const JPH::Shape* leaf = inShape2;
                while (leaf && leaf->GetType() == JPH::EShapeType::Decorated) {
                    leaf = static_cast<const JPH::DecoratedShape*>(leaf)->GetInnerShape();
                }
                if (!leaf) return true;
                if (leaf->GetType() != JPH::EShapeType::Convex && leaf->GetType() != JPH::EShapeType::Plane) {
                    return true;
                }
                return !IsLeafShapeTriggerMaterial(leaf, JPH::SubShapeID());
            }

            bool ShouldCollide(const JPH::Shape* inShape1,
                               const JPH::SubShapeID& inSubShapeIDOfShape1,
                               const JPH::Shape* inShape2,
                               const JPH::SubShapeID& inSubShapeIDOfShape2) const override {
                (void)inShape1;
                (void)inSubShapeIDOfShape1;
                return ShouldCollide(inShape2, inSubShapeIDOfShape2);
            }

        private:
            QueryTriggerMode m_TriggerMode = QueryTriggerMode::Ignore;
        };

        inline BodyID ResultBodyID(const JPH::RayCastResult& r) { return r.mBodyID; }
        inline JPH::SubShapeID ResultSubShapeID(const JPH::RayCastResult& r) { return r.mSubShapeID2; }
        inline BodyID ResultBodyID(const JPH::ShapeCastResult& r) { return r.mBodyID2; }
        inline JPH::SubShapeID ResultSubShapeID(const JPH::ShapeCastResult& r) { return r.mSubShapeID2; }
        inline BodyID ResultBodyID(const JPH::CollideShapeResult& r) { return r.mBodyID2; }
        inline JPH::SubShapeID ResultSubShapeID(const JPH::CollideShapeResult& r) { return r.mSubShapeID2; }
        inline BodyID ResultBodyID(const JPH::CollidePointResult& r) { return r.mBodyID; }
        inline JPH::SubShapeID ResultSubShapeID(const JPH::CollidePointResult& r) { return r.mSubShapeID2; }

        template <typename BaseCollector>
        class TriggerModeQueryCollector final : public BaseCollector {
        public:
            using ResultType = typename BaseCollector::ResultType;

            TriggerModeQueryCollector(const JPH::BodyLockInterface& bodyLockNoLock,
                                      QueryTriggerMode triggerMode)
                : m_BodyLockNoLock(bodyLockNoLock), m_TriggerMode(triggerMode) {}

            void AddHit(const ResultType& inResult) override {
                if (m_TriggerMode == QueryTriggerMode::TriggersOnly) {
                    const JPH::Body* body = m_BodyLockNoLock.TryGetBody(ResultBodyID(inResult));
                    if (!body) return;
                    bool isTrig = body->IsSensor();
                    if (!isTrig && body->GetShape()) {
                        isTrig = IsLeafShapeTriggerMaterial(body->GetShape(), ResultSubShapeID(inResult));
                    }
                    if (!isTrig) return;
                }
                BaseCollector::AddHit(inResult);
            }

        private:
            const JPH::BodyLockInterface& m_BodyLockNoLock;
            QueryTriggerMode m_TriggerMode = QueryTriggerMode::Ignore;
        };

        void ReadBodyHitMetadata(const JPH::PhysicsSystem& system,
                                 BodyID bodyID,
                                 const JPH::SubShapeID& subShapeID,
                                 const JPH::RVec3* rayPointWorld,
                                 glm::vec3* outNormal,
                                 u32& outSurfaceTagId,
                                 bool& outIsTrigger) {
            outSurfaceTagId = 0;
            outIsTrigger = false;
            JPH::BodyLockRead lock(system.GetBodyLockInterface(), bodyID);
            if (lock.Succeeded()) {
                const JPH::Body& body = lock.GetBody();
                outIsTrigger = body.IsSensor();
                if (rayPointWorld && outNormal) {
                    *outNormal = ToGlm(body.GetWorldSpaceSurfaceNormal(subShapeID, *rayPointWorld));
                }
                if (const JPH::Shape* shape = body.GetShape()) {
                    if (const auto* kiteMat = JPH::DynamicCast<KiteJoltMaterial>(shape->GetMaterial(subShapeID))) {
                        outSurfaceTagId = kiteMat->GetSurfaceTagId();
                        outIsTrigger = outIsTrigger || kiteMat->IsTrigger();
                    }
                }
            } else if (rayPointWorld && outNormal) {
                *outNormal = ToGlm(
                    system.GetBodyInterface()
                        .GetTransformedShape(bodyID)
                        .GetWorldSpaceSurfaceNormal(subShapeID, *rayPointWorld));
            }
        }

        RayCastHit BuildRayHitFromJolt(const JPH::PhysicsSystem& system,
                                       const JPH::RRayCast& ray,
                                       const glm::vec3& origin,
                                       const glm::vec3& normDir,
                                       f32 maxDistance,
                                       const JPH::RayCastResult& hit) {
            RayCastHit outHit;
            outHit.HitBodyID = hit.mBodyID;
            outHit.Fraction = std::clamp(hit.mFraction, 0.0f, 1.0f);
            outHit.Distance = maxDistance * outHit.Fraction;
            outHit.Position = origin + normDir * outHit.Distance;
            outHit.SubShapeIndex = hit.mSubShapeID2.GetValue();
            const JPH::RVec3 hitWorld = ray.GetPointOnRay(hit.mFraction);
            ReadBodyHitMetadata(system, hit.mBodyID, hit.mSubShapeID2, &hitWorld,
                &outHit.Normal, outHit.SurfaceTagId, outHit.IsTrigger);
            return outHit;
        }

        RayCastHit BuildShapeCastHitFromJolt(const JPH::PhysicsSystem& system,
                                             const glm::vec3& origin,
                                             const glm::vec3& normDir,
                                             f32 maxDistance,
                                             const JPH::ShapeCastResult& hit) {
            RayCastHit outHit;
            outHit.HitBodyID = hit.mBodyID2;
            outHit.Fraction = std::clamp(hit.mFraction, 0.0f, 1.0f);
            outHit.Distance = maxDistance * outHit.Fraction;
            outHit.Position = origin + ToGlm(hit.mContactPointOn2);
            outHit.SubShapeIndex = hit.mSubShapeID2.GetValue();
            const float penLenSq = hit.mPenetrationAxis.LengthSq();
            outHit.Normal = (penLenSq > 1e-12f) ? glm::normalize(-ToGlm(hit.mPenetrationAxis)) : -normDir;
            ReadBodyHitMetadata(system, hit.mBodyID2, hit.mSubShapeID2, nullptr,
                nullptr, outHit.SurfaceTagId, outHit.IsTrigger);
            return outHit;
        }

        bool PrepareCastRayInputs(const glm::vec3& origin,
                                  const glm::vec3& direction,
                                  f32 maxDistance,
                                  const PhysicsQueryFilter& filter,
                                  glm::vec3& outNormDir,
                                  JPH::RRayCast& outRay,
                                  JPH::RayCastSettings& outSettings) {
            if (!IsFiniteVec3Local(origin) || !IsFiniteVec3Local(direction) ||
                !std::isfinite(maxDistance) || maxDistance <= 0.0f) {
                return false;
            }
            const float dirLen = glm::length(direction);
            if (dirLen <= 1e-4f) {
                return false;
            }
            outNormDir = direction / dirLen;
            outRay = JPH::RRayCast(ToJoltRVec3(origin), ToJolt(outNormDir * maxDistance));
            outSettings.SetBackFaceMode(filter.HitBackFaces
                ? JPH::EBackFaceMode::CollideWithBackFaces
                : JPH::EBackFaceMode::IgnoreBackFaces);
            outSettings.mTreatConvexAsSolid = true;
            return true;
        }

        bool PrepareCastShapeInputs(const glm::vec3& origin,
                                    const glm::vec3& direction,
                                    f32 maxDistance,
                                    const PhysicsQueryFilter& filter,
                                    glm::vec3& outNormDir,
                                    JPH::ShapeCastSettings& outSettings) {
            if (!IsFiniteVec3Local(origin) || !IsFiniteVec3Local(direction) ||
                !std::isfinite(maxDistance) || maxDistance <= 0.0f) {
                return false;
            }
            const float dirLen = glm::length(direction);
            if (dirLen <= 1e-4f) return false;
            outNormDir = direction / dirLen;
            const JPH::EBackFaceMode bf = filter.HitBackFaces
                ? JPH::EBackFaceMode::CollideWithBackFaces
                : JPH::EBackFaceMode::IgnoreBackFaces;
            outSettings.mBackFaceModeTriangles = bf;
            outSettings.mBackFaceModeConvex = bf;
            outSettings.mReturnDeepestPoint = true;
            return true;
        }

        template <typename CollectorT>
        void CastJoltShape(const JPH::PhysicsSystem& system,
                           const JPH::Shape* shape,
                           const glm::vec3& origin,
                           const glm::quat& orientation,
                           const glm::vec3& displacement,
                           const JPH::ShapeCastSettings& settings,
                           const PhysicsQueryFilter& filter,
                           CollectorT& collector) {
            const JPH::RVec3 baseOffset = ToJoltRVec3(origin);
            const JPH::RMat44 startTransform = JPH::RMat44::sRotationTranslation(
                ToJolt(SanitizeQuatLocal(orientation)), baseOffset);
            const JPH::RShapeCast shapeCast = JPH::RShapeCast::sFromWorldTransform(
                shape, JPH::Vec3::sReplicate(1.0f), startTransform, ToJolt(displacement));
            const QueryBroadPhaseLayerFilter bpFilter(filter);
            const GameLayerMaskFilter layerFilter(filter.LayerMask);
            const QueryBodyFilter bodyFilter(filter);
            const QueryShapeFilter shapeFilter(filter.TriggerMode);
            system.GetNarrowPhaseQuery().CastShape(
                shapeCast, settings, baseOffset, collector, bpFilter, layerFilter, bodyFilter, shapeFilter);
        }

        bool CollectOverlapShapeHits(const JPH::PhysicsSystem& system,
                                     const JPH::Shape* shape,
                                     const glm::vec3& center,
                                     const glm::quat& orientation,
                                     const PhysicsQueryFilter& filter,
                                     std::vector<PhysicsOverlapHit>& outHits) {
            outHits.clear();
            if (!shape || !IsFiniteVec3Local(center)) return false;

            const JPH::RVec3 baseOffset = ToJoltRVec3(center);
            const JPH::RMat44 transform = JPH::RMat44::sRotationTranslation(
                ToJolt(SanitizeQuatLocal(orientation)), baseOffset);
            JPH::CollideShapeSettings settings;
            settings.mBackFaceMode = filter.HitBackFaces
                ? JPH::EBackFaceMode::CollideWithBackFaces
                : JPH::EBackFaceMode::IgnoreBackFaces;

            TriggerModeQueryCollector<JPH::AllHitCollisionCollector<JPH::CollideShapeCollector>> collector(
                system.GetBodyLockInterfaceNoLock(), filter.TriggerMode);
            const QueryBroadPhaseLayerFilter bpFilter(filter);
            const GameLayerMaskFilter layerFilter(filter.LayerMask);
            const QueryBodyFilter bodyFilter(filter);
            const QueryShapeFilter shapeFilter(filter.TriggerMode);

            system.GetNarrowPhaseQuery().CollideShape(
                shape, JPH::Vec3::sReplicate(1.0f), transform, settings, baseOffset,
                collector, bpFilter, layerFilter, bodyFilter, shapeFilter);

            if (!collector.HadHit()) return false;
            outHits.reserve(collector.mHits.size());
            for (const auto& rawHit : collector.mHits) {
                PhysicsOverlapHit hit;
                hit.Body = rawHit.mBodyID2;
                hit.SubShapeIndex = rawHit.mSubShapeID2.GetValue();
                ReadBodyHitMetadata(system, rawHit.mBodyID2, rawHit.mSubShapeID2, nullptr,
                    nullptr, hit.SurfaceTagId, hit.IsTrigger);
                outHits.push_back(hit);
            }
            std::sort(outHits.begin(), outHits.end(), [](const PhysicsOverlapHit& a, const PhysicsOverlapHit& b) {
                const u32 ida = a.Body.GetIndexAndSequenceNumber();
                const u32 idb = b.Body.GetIndexAndSequenceNumber();
                if (ida != idb) return ida < idb;
                return a.SubShapeIndex < b.SubShapeIndex;
            });
            outHits.erase(std::unique(outHits.begin(), outHits.end(), [](const PhysicsOverlapHit& a, const PhysicsOverlapHit& b) {
                return a.Body == b.Body && a.SubShapeIndex == b.SubShapeIndex;
            }), outHits.end());
            return !outHits.empty();
        }

        JPH::RefConst<JPH::Shape> MakeQueryBoxShape(const glm::vec3& halfExtents) {
            const glm::vec3 safeHe(
                std::clamp(std::isfinite(halfExtents.x) ? halfExtents.x : 0.5f, 0.01f, 500.0f),
                std::clamp(std::isfinite(halfExtents.y) ? halfExtents.y : 0.5f, 0.01f, 500.0f),
                std::clamp(std::isfinite(halfExtents.z) ? halfExtents.z : 0.5f, 0.01f, 500.0f));
            const float minHalf = std::min({ safeHe.x, safeHe.y, safeHe.z });
            const float convexRadius = std::min(JPH::cDefaultConvexRadius, minHalf * 0.5f);
            const auto res = JPH::BoxShapeSettings(ToJolt(safeHe), convexRadius).Create();
            return res.IsValid() ? res.Get() : JPH::RefConst<JPH::Shape>{};
        }

        JPH::RefConst<JPH::Shape> MakeQueryCapsuleShape(f32 radius, f32 halfHeight) {
            const float r = std::clamp(std::isfinite(radius) ? radius : 0.25f, 0.01f, 100.0f);
            const float hh = std::clamp(std::isfinite(halfHeight) ? halfHeight : 0.5f, 0.005f, 500.0f);
            const auto res = JPH::CapsuleShapeSettings(hh, r).Create();
            return res.IsValid() ? res.Get() : JPH::RefConst<JPH::Shape>{};
        }
    } // namespace

    bool PhysicsScene::CastRay(const glm::vec3& origin,
                               const glm::vec3& direction,
                               f32 maxDistance,
                               RayCastHit& outHit,
                               u32 layerMask,
                               bool ignoreTriggers,
                               BodyID ignoreBody,
                               std::span<const BodyID> additionalIgnoredBodies) const {
        return CastRay(origin, direction, maxDistance, outHit,
            MakeLegacyQueryFilter(layerMask, ignoreTriggers, ignoreBody, additionalIgnoredBodies, true));
    }

    bool PhysicsScene::CastRay(const glm::vec3& origin,
                               const glm::vec3& direction,
                               f32 maxDistance,
                               RayCastHit& outHit,
                               const PhysicsQueryFilter& filter) const {
        const ScopedQueryGuard queryGuard(m_ActiveBroadPhaseQueries);
        glm::vec3 normDir(0.0f);
        JPH::RRayCast ray;
        JPH::RayCastSettings raySettings;
        if (!PrepareCastRayInputs(origin, direction, maxDistance, filter, normDir, ray, raySettings)) {
            return false;
        }
        TriggerModeQueryCollector<JPH::ClosestHitCollisionCollector<JPH::CastRayCollector>> collector(
            m_PhysicsSystem.GetBodyLockInterfaceNoLock(), filter.TriggerMode);
        const QueryBroadPhaseLayerFilter bpFilter(filter);
        const GameLayerMaskFilter layerFilter(filter.LayerMask);
        const QueryBodyFilter bodyFilter(filter);
        const QueryShapeFilter shapeFilter(filter.TriggerMode);

        m_PhysicsSystem.GetNarrowPhaseQuery().CastRay(
            ray, raySettings, collector, bpFilter, layerFilter, bodyFilter, shapeFilter);
        if (!collector.HadHit()) return false;
        outHit = BuildRayHitFromJolt(m_PhysicsSystem, ray, origin, normDir, maxDistance, collector.mHit);
        return true;
    }

    bool PhysicsScene::CastRayD(const glm::dvec3& origin,
                                const glm::vec3& direction,
                                double maxDistance,
                                RayCastHitD& outHit,
                                const PhysicsQueryFilter& filter) const {
        const ScopedQueryGuard queryGuard(m_ActiveBroadPhaseQueries);
        if (!IsFiniteDVec3Local(origin) || !IsFiniteVec3Local(direction) ||
            !std::isfinite(maxDistance) || maxDistance <= 0.0) {
            return false;
        }
        const float dirLen = glm::length(direction);
        if (dirLen <= 1e-4f) {
            return false;
        }
        const glm::vec3 normDir = direction / dirLen;
        const JPH::RRayCast ray(ToJoltRVec3(origin), ToJolt(normDir * static_cast<f32>(maxDistance)));
        JPH::RayCastSettings raySettings;
        raySettings.SetBackFaceMode(filter.HitBackFaces
            ? JPH::EBackFaceMode::CollideWithBackFaces
            : JPH::EBackFaceMode::IgnoreBackFaces);
        raySettings.mTreatConvexAsSolid = true;

        TriggerModeQueryCollector<JPH::ClosestHitCollisionCollector<JPH::CastRayCollector>> collector(
            m_PhysicsSystem.GetBodyLockInterfaceNoLock(), filter.TriggerMode);
        const QueryBroadPhaseLayerFilter bpFilter(filter);
        const GameLayerMaskFilter layerFilter(filter.LayerMask);
        const QueryBodyFilter bodyFilter(filter);
        const QueryShapeFilter shapeFilter(filter.TriggerMode);

        m_PhysicsSystem.GetNarrowPhaseQuery().CastRay(
            ray, raySettings, collector, bpFilter, layerFilter, bodyFilter, shapeFilter);
        if (!collector.HadHit()) return false;

        const JPH::RayCastResult& hit = collector.mHit;
        outHit.HitBodyID = hit.mBodyID;
        outHit.Fraction = std::clamp(hit.mFraction, 0.0f, 1.0f);
        outHit.Distance = maxDistance * static_cast<double>(outHit.Fraction);
        const JPH::RVec3 hitWorld = ray.GetPointOnRay(hit.mFraction);
        outHit.Position = ToGlmDVec3(hitWorld);
        outHit.SubShapeIndex = hit.mSubShapeID2.GetValue();
        ReadBodyHitMetadata(m_PhysicsSystem, hit.mBodyID, hit.mSubShapeID2, &hitWorld,
            &outHit.Normal, outHit.SurfaceTagId, outHit.IsTrigger);
        return true;
    }

    bool PhysicsScene::CastRayAll(const glm::vec3& origin,
                                  const glm::vec3& direction,
                                  f32 maxDistance,
                                  std::vector<RayCastHit>& outHits,
                                  const PhysicsQueryFilter& filter) const {
        const ScopedQueryGuard queryGuard(m_ActiveBroadPhaseQueries);
        outHits.clear();
        glm::vec3 normDir(0.0f);
        JPH::RRayCast ray;
        JPH::RayCastSettings raySettings;
        if (!PrepareCastRayInputs(origin, direction, maxDistance, filter, normDir, ray, raySettings)) {
            return false;
        }
        TriggerModeQueryCollector<JPH::AllHitCollisionCollector<JPH::CastRayCollector>> collector(
            m_PhysicsSystem.GetBodyLockInterfaceNoLock(), filter.TriggerMode);
        const QueryBroadPhaseLayerFilter bpFilter(filter);
        const GameLayerMaskFilter layerFilter(filter.LayerMask);
        const QueryBodyFilter bodyFilter(filter);
        const QueryShapeFilter shapeFilter(filter.TriggerMode);

        m_PhysicsSystem.GetNarrowPhaseQuery().CastRay(
            ray, raySettings, collector, bpFilter, layerFilter, bodyFilter, shapeFilter);
        if (!collector.HadHit()) return false;
        collector.Sort();
        outHits.reserve(collector.mHits.size());
        for (const auto& h : collector.mHits) {
            outHits.push_back(BuildRayHitFromJolt(m_PhysicsSystem, ray, origin, normDir, maxDistance, h));
        }
        return !outHits.empty();
    }

    bool PhysicsScene::CastRayAny(const glm::vec3& origin,
                                  const glm::vec3& direction,
                                  f32 maxDistance,
                                  const PhysicsQueryFilter& filter) const {
        const ScopedQueryGuard queryGuard(m_ActiveBroadPhaseQueries);
        glm::vec3 normDir(0.0f);
        JPH::RRayCast ray;
        JPH::RayCastSettings raySettings;
        if (!PrepareCastRayInputs(origin, direction, maxDistance, filter, normDir, ray, raySettings)) {
            return false;
        }
        TriggerModeQueryCollector<JPH::AnyHitCollisionCollector<JPH::CastRayCollector>> collector(
            m_PhysicsSystem.GetBodyLockInterfaceNoLock(), filter.TriggerMode);
        const QueryBroadPhaseLayerFilter bpFilter(filter);
        const GameLayerMaskFilter layerFilter(filter.LayerMask);
        const QueryBodyFilter bodyFilter(filter);
        const QueryShapeFilter shapeFilter(filter.TriggerMode);

        m_PhysicsSystem.GetNarrowPhaseQuery().CastRay(
            ray, raySettings, collector, bpFilter, layerFilter, bodyFilter, shapeFilter);
        return collector.HadHit();
    }

    bool PhysicsScene::SphereCast(const glm::vec3& origin,
                                  f32 radius,
                                  const glm::vec3& direction,
                                  f32 maxDistance,
                                  RayCastHit& outHit,
                                  u32 layerMask,
                                  bool ignoreTriggers,
                                  BodyID ignoreBody,
                                  std::span<const BodyID> additionalIgnoredBodies) const {
        return SphereCast(origin, radius, direction, maxDistance, outHit,
            MakeLegacyQueryFilter(layerMask, ignoreTriggers, ignoreBody, additionalIgnoredBodies, false));
    }

    bool PhysicsScene::SphereCast(const glm::vec3& origin,
                                  f32 radius,
                                  const glm::vec3& direction,
                                  f32 maxDistance,
                                  RayCastHit& outHit,
                                  const PhysicsQueryFilter& filter) const {
        const ScopedQueryGuard queryGuard(m_ActiveBroadPhaseQueries);
        glm::vec3 normDir(0.0f);
        JPH::ShapeCastSettings settings;
        if (!PrepareCastShapeInputs(origin, direction, maxDistance, filter, normDir, settings)) return false;
        const float clampedRadius = std::clamp(std::isfinite(radius) ? radius : 0.25f, 0.01f, 50.0f);
        const JPH::SphereShape sphere(clampedRadius);
        TriggerModeQueryCollector<JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector>> collector(
            m_PhysicsSystem.GetBodyLockInterfaceNoLock(), filter.TriggerMode);
        CastJoltShape(m_PhysicsSystem, &sphere, origin, glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
            normDir * maxDistance, settings, filter, collector);
        if (!collector.HadHit()) return false;
        outHit = BuildShapeCastHitFromJolt(m_PhysicsSystem, origin, normDir, maxDistance, collector.mHit);
        return true;
    }

    bool PhysicsScene::SphereCastAll(const glm::vec3& origin,
                                     f32 radius,
                                     const glm::vec3& direction,
                                     f32 maxDistance,
                                     std::vector<RayCastHit>& outHits,
                                     const PhysicsQueryFilter& filter) const {
        const ScopedQueryGuard queryGuard(m_ActiveBroadPhaseQueries);
        outHits.clear();
        glm::vec3 normDir(0.0f);
        JPH::ShapeCastSettings settings;
        if (!PrepareCastShapeInputs(origin, direction, maxDistance, filter, normDir, settings)) return false;
        const float clampedRadius = std::clamp(std::isfinite(radius) ? radius : 0.25f, 0.01f, 50.0f);
        const JPH::SphereShape sphere(clampedRadius);
        TriggerModeQueryCollector<JPH::AllHitCollisionCollector<JPH::CastShapeCollector>> collector(
            m_PhysicsSystem.GetBodyLockInterfaceNoLock(), filter.TriggerMode);
        CastJoltShape(m_PhysicsSystem, &sphere, origin, glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
            normDir * maxDistance, settings, filter, collector);
        if (!collector.HadHit()) return false;
        collector.Sort();
        outHits.reserve(collector.mHits.size());
        for (const auto& h : collector.mHits) {
            outHits.push_back(BuildShapeCastHitFromJolt(m_PhysicsSystem, origin, normDir, maxDistance, h));
        }
        return !outHits.empty();
    }

    bool PhysicsScene::BoxCast(const glm::vec3& center,
                               const glm::vec3& halfExtents,
                               const glm::quat& orientation,
                               const glm::vec3& direction,
                               f32 maxDistance,
                               RayCastHit& outHit,
                               const PhysicsQueryFilter& filter) const {
        const ScopedQueryGuard queryGuard(m_ActiveBroadPhaseQueries);
        glm::vec3 normDir(0.0f);
        JPH::ShapeCastSettings settings;
        if (!PrepareCastShapeInputs(center, direction, maxDistance, filter, normDir, settings)) return false;
        const auto boxShape = MakeQueryBoxShape(halfExtents);
        if (!boxShape) return false;
        TriggerModeQueryCollector<JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector>> collector(
            m_PhysicsSystem.GetBodyLockInterfaceNoLock(), filter.TriggerMode);
        CastJoltShape(m_PhysicsSystem, boxShape.GetPtr(), center, orientation,
            normDir * maxDistance, settings, filter, collector);
        if (!collector.HadHit()) return false;
        outHit = BuildShapeCastHitFromJolt(m_PhysicsSystem, center, normDir, maxDistance, collector.mHit);
        return true;
    }

    bool PhysicsScene::BoxCastAll(const glm::vec3& center,
                                  const glm::vec3& halfExtents,
                                  const glm::quat& orientation,
                                  const glm::vec3& direction,
                                  f32 maxDistance,
                                  std::vector<RayCastHit>& outHits,
                                  const PhysicsQueryFilter& filter) const {
        const ScopedQueryGuard queryGuard(m_ActiveBroadPhaseQueries);
        outHits.clear();
        glm::vec3 normDir(0.0f);
        JPH::ShapeCastSettings settings;
        if (!PrepareCastShapeInputs(center, direction, maxDistance, filter, normDir, settings)) return false;
        const auto boxShape = MakeQueryBoxShape(halfExtents);
        if (!boxShape) return false;
        TriggerModeQueryCollector<JPH::AllHitCollisionCollector<JPH::CastShapeCollector>> collector(
            m_PhysicsSystem.GetBodyLockInterfaceNoLock(), filter.TriggerMode);
        CastJoltShape(m_PhysicsSystem, boxShape.GetPtr(), center, orientation,
            normDir * maxDistance, settings, filter, collector);
        if (!collector.HadHit()) return false;
        collector.Sort();
        outHits.reserve(collector.mHits.size());
        for (const auto& h : collector.mHits) {
            outHits.push_back(BuildShapeCastHitFromJolt(m_PhysicsSystem, center, normDir, maxDistance, h));
        }
        return !outHits.empty();
    }

    bool PhysicsScene::CapsuleCast(const glm::vec3& center,
                                   f32 radius,
                                   f32 halfHeight,
                                   const glm::quat& orientation,
                                   const glm::vec3& direction,
                                   f32 maxDistance,
                                   RayCastHit& outHit,
                                   const PhysicsQueryFilter& filter) const {
        const ScopedQueryGuard queryGuard(m_ActiveBroadPhaseQueries);
        glm::vec3 normDir(0.0f);
        JPH::ShapeCastSettings settings;
        if (!PrepareCastShapeInputs(center, direction, maxDistance, filter, normDir, settings)) return false;
        const auto capsuleShape = MakeQueryCapsuleShape(radius, halfHeight);
        if (!capsuleShape) return false;
        TriggerModeQueryCollector<JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector>> collector(
            m_PhysicsSystem.GetBodyLockInterfaceNoLock(), filter.TriggerMode);
        CastJoltShape(m_PhysicsSystem, capsuleShape.GetPtr(), center, orientation,
            normDir * maxDistance, settings, filter, collector);
        if (!collector.HadHit()) return false;
        outHit = BuildShapeCastHitFromJolt(m_PhysicsSystem, center, normDir, maxDistance, collector.mHit);
        return true;
    }

    bool PhysicsScene::CapsuleCastAll(const glm::vec3& center,
                                      f32 radius,
                                      f32 halfHeight,
                                      const glm::quat& orientation,
                                      const glm::vec3& direction,
                                      f32 maxDistance,
                                      std::vector<RayCastHit>& outHits,
                                      const PhysicsQueryFilter& filter) const {
        const ScopedQueryGuard queryGuard(m_ActiveBroadPhaseQueries);
        outHits.clear();
        glm::vec3 normDir(0.0f);
        JPH::ShapeCastSettings settings;
        if (!PrepareCastShapeInputs(center, direction, maxDistance, filter, normDir, settings)) return false;
        const auto capsuleShape = MakeQueryCapsuleShape(radius, halfHeight);
        if (!capsuleShape) return false;
        TriggerModeQueryCollector<JPH::AllHitCollisionCollector<JPH::CastShapeCollector>> collector(
            m_PhysicsSystem.GetBodyLockInterfaceNoLock(), filter.TriggerMode);
        CastJoltShape(m_PhysicsSystem, capsuleShape.GetPtr(), center, orientation,
            normDir * maxDistance, settings, filter, collector);
        if (!collector.HadHit()) return false;
        collector.Sort();
        outHits.reserve(collector.mHits.size());
        for (const auto& h : collector.mHits) {
            outHits.push_back(BuildShapeCastHitFromJolt(m_PhysicsSystem, center, normDir, maxDistance, h));
        }
        return !outHits.empty();
    }

    bool PhysicsScene::OverlapSphere(const glm::vec3& center,
                                     f32 radius,
                                     std::vector<BodyID>& outBodies,
                                     u32 layerMask,
                                     bool ignoreTriggers,
                                     BodyID ignoreBody,
                                     std::span<const BodyID> additionalIgnoredBodies) const {
        outBodies.clear();
        std::vector<PhysicsOverlapHit> hits;
        if (!OverlapSphere(center, radius, hits,
            MakeLegacyQueryFilter(layerMask, ignoreTriggers, ignoreBody, additionalIgnoredBodies, true))) {
            return false;
        }
        outBodies.reserve(hits.size());
        for (const auto& h : hits) outBodies.push_back(h.Body);
        outBodies.erase(std::unique(outBodies.begin(), outBodies.end()), outBodies.end());
        return !outBodies.empty();
    }

    bool PhysicsScene::OverlapSphere(const glm::vec3& center,
                                     f32 radius,
                                     std::vector<PhysicsOverlapHit>& outHits,
                                     const PhysicsQueryFilter& filter) const {
        const ScopedQueryGuard queryGuard(m_ActiveBroadPhaseQueries);
        outHits.clear();
        if (!std::isfinite(radius) || radius <= 0.0f) return false;
        const float clampedRadius = std::clamp(radius, 0.005f, 100.0f);
        const JPH::SphereShape sphere(clampedRadius);
        return CollectOverlapShapeHits(
            m_PhysicsSystem, &sphere, center, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), filter, outHits);
    }

    bool PhysicsScene::OverlapBox(const glm::vec3& center,
                                  const glm::vec3& halfExtents,
                                  const glm::quat& orientation,
                                  std::vector<PhysicsOverlapHit>& outHits,
                                  const PhysicsQueryFilter& filter) const {
        const ScopedQueryGuard queryGuard(m_ActiveBroadPhaseQueries);
        outHits.clear();
        const auto boxShape = MakeQueryBoxShape(halfExtents);
        if (!boxShape) return false;
        return CollectOverlapShapeHits(m_PhysicsSystem, boxShape.GetPtr(), center, orientation, filter, outHits);
    }

    bool PhysicsScene::OverlapCapsule(const glm::vec3& center,
                                      f32 radius,
                                      f32 halfHeight,
                                      const glm::quat& orientation,
                                      std::vector<PhysicsOverlapHit>& outHits,
                                      const PhysicsQueryFilter& filter) const {
        const ScopedQueryGuard queryGuard(m_ActiveBroadPhaseQueries);
        outHits.clear();
        const auto capsuleShape = MakeQueryCapsuleShape(radius, halfHeight);
        if (!capsuleShape) return false;
        return CollectOverlapShapeHits(m_PhysicsSystem, capsuleShape.GetPtr(), center, orientation, filter, outHits);
    }

    bool PhysicsScene::CollidePoint(const glm::vec3& point,
                                    std::vector<PhysicsOverlapHit>& outHits,
                                    const PhysicsQueryFilter& filter) const {
        const ScopedQueryGuard queryGuard(m_ActiveBroadPhaseQueries);
        outHits.clear();
        if (!IsFiniteVec3Local(point)) return false;

        TriggerModeQueryCollector<JPH::AllHitCollisionCollector<JPH::CollidePointCollector>> collector(
            m_PhysicsSystem.GetBodyLockInterfaceNoLock(), filter.TriggerMode);
        const QueryBroadPhaseLayerFilter bpFilter(filter);
        const GameLayerMaskFilter layerFilter(filter.LayerMask);
        const QueryBodyFilter bodyFilter(filter);
        const QueryShapeFilter shapeFilter(filter.TriggerMode);

        m_PhysicsSystem.GetNarrowPhaseQuery().CollidePoint(
            ToJoltRVec3(point), collector, bpFilter, layerFilter, bodyFilter, shapeFilter);
        if (!collector.HadHit()) return false;

        outHits.reserve(collector.mHits.size());
        for (const auto& rawHit : collector.mHits) {
            PhysicsOverlapHit hit;
            hit.Body = rawHit.mBodyID;
            hit.SubShapeIndex = rawHit.mSubShapeID2.GetValue();
            ReadBodyHitMetadata(m_PhysicsSystem, rawHit.mBodyID, rawHit.mSubShapeID2, nullptr,
                nullptr, hit.SurfaceTagId, hit.IsTrigger);
            outHits.push_back(hit);
        }
        std::sort(outHits.begin(), outHits.end(), [](const PhysicsOverlapHit& a, const PhysicsOverlapHit& b) {
            const u32 ida = a.Body.GetIndexAndSequenceNumber();
            const u32 idb = b.Body.GetIndexAndSequenceNumber();
            if (ida != idb) return ida < idb;
            return a.SubShapeIndex < b.SubShapeIndex;
        });
        outHits.erase(std::unique(outHits.begin(), outHits.end(), [](const PhysicsOverlapHit& a, const PhysicsOverlapHit& b) {
            return a.Body == b.Body && a.SubShapeIndex == b.SubShapeIndex;
        }), outHits.end());
        return !outHits.empty();
    }

    bool PhysicsScene::ClosestPoint(const glm::vec3& point,
                                    f32 maxDistance,
                                    RayCastHit& outHit,
                                    const PhysicsQueryFilter& filter) const {
        const ScopedQueryGuard queryGuard(m_ActiveBroadPhaseQueries);
        if (!IsFiniteVec3Local(point) || !std::isfinite(maxDistance) || maxDistance < 0.0f) return false;

        constexpr float kProbeRadius = 0.001f;
        const JPH::SphereShape probe(kProbeRadius);
        const JPH::RVec3 baseOffset = ToJoltRVec3(point);
        const JPH::RMat44 transform = JPH::RMat44::sTranslation(baseOffset);
        JPH::CollideShapeSettings settings;
        settings.mMaxSeparationDistance = maxDistance;
        settings.mBackFaceMode = filter.HitBackFaces
            ? JPH::EBackFaceMode::CollideWithBackFaces
            : JPH::EBackFaceMode::IgnoreBackFaces;

        TriggerModeQueryCollector<JPH::ClosestHitCollisionCollector<JPH::CollideShapeCollector>> collector(
            m_PhysicsSystem.GetBodyLockInterfaceNoLock(), filter.TriggerMode);
        const QueryBroadPhaseLayerFilter bpFilter(filter);
        const GameLayerMaskFilter layerFilter(filter.LayerMask);
        const QueryBodyFilter bodyFilter(filter);
        const QueryShapeFilter shapeFilter(filter.TriggerMode);

        m_PhysicsSystem.GetNarrowPhaseQuery().CollideShape(
            &probe, JPH::Vec3::sReplicate(1.0f), transform, settings, baseOffset,
            collector, bpFilter, layerFilter, bodyFilter, shapeFilter);
        if (!collector.HadHit()) return false;

        const JPH::CollideShapeResult& raw = collector.mHit;
        outHit.HitBodyID = raw.mBodyID2;
        outHit.Position = point + ToGlm(raw.mContactPointOn2);
        const float rawDist = glm::length(outHit.Position - point);
        outHit.Distance = (raw.mPenetrationDepth > kProbeRadius) ? 0.0f : rawDist;
        outHit.Fraction = (maxDistance > 1e-6f) ? std::clamp(outHit.Distance / maxDistance, 0.0f, 1.0f) : 0.0f;
        outHit.SubShapeIndex = raw.mSubShapeID2.GetValue();
        const float penLenSq = raw.mPenetrationAxis.LengthSq();
        outHit.Normal = (penLenSq > 1e-12f) ? glm::normalize(-ToGlm(raw.mPenetrationAxis)) : glm::vec3(0.0f, 1.0f, 0.0f);
        ReadBodyHitMetadata(m_PhysicsSystem, raw.mBodyID2, raw.mSubShapeID2, nullptr,
            nullptr, outHit.SurfaceTagId, outHit.IsTrigger);
        return true;
    }

} // namespace Kite
