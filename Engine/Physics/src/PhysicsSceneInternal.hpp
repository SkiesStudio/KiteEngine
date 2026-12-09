#pragma once

#include <Kite/PhysicsScene.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/KiteJoltMaterial.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PhysicsShapeSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/Log.hpp>

#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/Collision/Shape/DecoratedShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexShape.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Constraints/TwoBodyConstraint.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace Kite {

    class TrackedTempAllocator final : public JPH::TempAllocator {
    public:
        explicit TrackedTempAllocator(JPH::uint inSize)
            : m_Fixed(inSize), m_CapacityBytes(static_cast<u64>(inSize)) {
            MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::PhysicsTempAllocator, m_CapacityBytes);
        }

        ~TrackedTempAllocator() override {
            MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::PhysicsTempAllocator, m_CapacityBytes);
        }

        void* Allocate(JPH::uint inSize) override {
            if (inSize == 0) {
                return nullptr;
            }
            void* ptr = nullptr;
            if (m_Fixed.CanAllocate(inSize)) {
                ptr = m_Fixed.Allocate(inSize);
            } else {
                ptr = m_Fallback.Allocate(inSize);
                if (ptr != nullptr) {
                    m_MallocFallbackCount.fetch_add(1ull, std::memory_order_relaxed);
                    MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::PhysicsTempAllocator, inSize);
                }
            }
            if (ptr != nullptr) {
                const u64 after = m_CurrentBytes.fetch_add(inSize, std::memory_order_relaxed) + inSize;
                UpdateMaxAtomicU64(m_PeakBytes, after);
            }
            return ptr;
        }

        void Free(void* inAddress, JPH::uint inSize) override {
            if (inAddress == nullptr) {
                JPH_ASSERT(inSize == 0);
                return;
            }
            if (m_Fixed.OwnsMemory(inAddress)) {
                m_Fixed.Free(inAddress, inSize);
            } else {
                m_Fallback.Free(inAddress, inSize);
                MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::PhysicsTempAllocator, inSize);
            }
            u64 cur = m_CurrentBytes.load(std::memory_order_relaxed);
            for (;;) {
                const u64 next = (cur >= inSize) ? (cur - inSize) : 0ull;
                if (m_CurrentBytes.compare_exchange_weak(cur, next, std::memory_order_relaxed, std::memory_order_relaxed)) {
                    break;
                }
            }
        }

        PhysicsTempAllocatorStats GetStats() const noexcept {
            PhysicsTempAllocatorStats s{};
            s.CurrentBytes = m_CurrentBytes.load(std::memory_order_relaxed);
            s.PeakBytes = m_PeakBytes.load(std::memory_order_relaxed);
            s.CapacityBytes = m_CapacityBytes;
            s.MallocFallbackCount = m_MallocFallbackCount.load(std::memory_order_relaxed);
            return s;
        }

    private:
        static void UpdateMaxAtomicU64(std::atomic<u64>& target, u64 candidate) noexcept {
            u64 prev = target.load(std::memory_order_relaxed);
            while (candidate > prev &&
                   !target.compare_exchange_weak(prev, candidate, std::memory_order_relaxed, std::memory_order_relaxed)) {
            }
        }

        JPH::TempAllocatorImpl m_Fixed;
        JPH::TempAllocatorMalloc m_Fallback;
        u64 m_CapacityBytes = 0;
        std::atomic<u64> m_CurrentBytes{ 0 };
        std::atomic<u64> m_PeakBytes{ 0 };
        std::atomic<u64> m_MallocFallbackCount{ 0 };
    };

    struct PhysicsScene::ConstraintStorage {
        struct Slot {
            JPH::Ref<JPH::TwoBodyConstraint> Constraint;
            PhysicsConstraintKind Kind = PhysicsConstraintKind::Fixed;
            BodyID BodyA;
            BodyID BodyB;
            bool CollideConnected = false;
            u32 Generation = 1;
            bool Active = false;
        };

        std::vector<Slot> Slots;
        std::vector<u32> FreeIndices;
        JPH::Ref<JPH::GroupFilterTable> JointGroupFilter;
        std::vector<BodyID> FilteredBodies;
    };

    struct PhysicsScene::AsyncHeightFieldPatchState {
        struct ReadyPatch {
            PhysicsBodyHandle Handle;
            JPH::ShapeRefC ClonedShape;
            JPH::AABox WorldActivateBox;
            bool HasWorldActivateBox = false;
            u64 Seq = 0ull;
        };

        std::atomic<bool> Alive{ true };
        std::atomic<u32> InFlightCount{ 0u };
        std::mutex QueueMutex;
        std::condition_variable DoneCv;
        std::vector<ReadyPatch> ReadyPatches;
        std::unordered_map<u32, u64> LatestQueuedSeq;
        std::unordered_map<u32, u64> LatestAppliedSeq;
        u64 NextSeq = 1ull;
    };

    namespace PhysicsDetail {

        inline bool IsFiniteVec3Local(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        inline bool IsFiniteDVec3Local(const glm::dvec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        inline glm::quat SanitizeQuatLocal(const glm::quat& q) {
            if (!std::isfinite(q.w) || !std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z)) {
                return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }
            const f32 lenSq = glm::dot(q, q);
            return (lenSq > 1e-8f) ? (q / std::sqrt(lenSq)) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        }

        inline f32 ClampVelocityLimit(f32 limit, f32 fallback) {
            return (std::isfinite(limit) && limit >= 0.0f) ? limit : fallback;
        }

        inline JPH::EAllowedDOFs ToJoltAllowedDOFs(u8 flags) {
            JPH::EAllowedDOFs dofs = JPH::EAllowedDOFs::None;
            if ((flags & DOF_TranslationX) != 0) dofs |= JPH::EAllowedDOFs::TranslationX;
            if ((flags & DOF_TranslationY) != 0) dofs |= JPH::EAllowedDOFs::TranslationY;
            if ((flags & DOF_TranslationZ) != 0) dofs |= JPH::EAllowedDOFs::TranslationZ;
            if ((flags & DOF_RotationX) != 0) dofs |= JPH::EAllowedDOFs::RotationX;
            if ((flags & DOF_RotationY) != 0) dofs |= JPH::EAllowedDOFs::RotationY;
            if ((flags & DOF_RotationZ) != 0) dofs |= JPH::EAllowedDOFs::RotationZ;
            return dofs;
        }

        inline glm::vec3 SanitizeCenterOfMassOffset(const glm::vec3& offset) {
            return IsFiniteVec3Local(offset) ? offset : glm::vec3(0.0f);
        }

        inline const JPH::Shape* UnwrapCenterOfMassShape(const JPH::Shape* shape, glm::vec3* outOffset = nullptr) {
            if (!shape) {
                if (outOffset) *outOffset = glm::vec3(0.0f);
                return nullptr;
            }
            if (shape->GetSubType() == JPH::EShapeSubType::OffsetCenterOfMass) {
                const auto* ocom = static_cast<const JPH::OffsetCenterOfMassShape*>(shape);
                if (outOffset) *outOffset = ToGlm(ocom->GetOffset());
                return ocom->GetInnerShape();
            }
            if (outOffset) *outOffset = glm::vec3(0.0f);
            return shape;
        }

        inline JPH::ShapeRefC WrapCenterOfMassShape(const JPH::Shape* shape, const glm::vec3& comOffset) {
            const JPH::Shape* baseShape = UnwrapCenterOfMassShape(shape);
            if (!baseShape) {
                return nullptr;
            }
            const glm::vec3 safeOffset = SanitizeCenterOfMassOffset(comOffset);
            if (glm::length(safeOffset) <= 1e-6f) {
                return JPH::ShapeRefC(baseShape);
            }
            const JPH::ShapeSettings::ShapeResult res =
                JPH::OffsetCenterOfMassShapeSettings(ToJolt(safeOffset), baseShape).Create();
            if (res.HasError() || !res.IsValid()) {
                KITE_CORE_ERROR("Failed to apply CenterOfMassOffset: {0}", res.GetError().c_str());
                return JPH::ShapeRefC(baseShape);
            }
            return res.Get();
        }

        BodyID CreateBodyFromShape(JPH::PhysicsSystem& system,
                                   const JPH::Shape* shape,
                                   const glm::dvec3& position,
                                   const glm::quat& rotation,
                                   bool isDynamic,
                                   bool isKinematic,
                                   f32 friction,
                                   f32 restitution,
                                   bool allowSleeping,
                                   f32 mass,
                                   bool autoMassFromDensity,
                                   f32 linearDamping,
                                   f32 angularDamping,
                                   f32 gravityFactor,
                                   CollisionDetectionMode collisionDetection,
                                   u8 allowedDOFs,
                                   const glm::vec3& centerOfMassOffset,
                                   f32 maxLinearVelocity,
                                   f32 maxAngularVelocity,
                                   u8 layerIndex,
                                   bool startInSimulation,
                                   bool isSensor,
                                   u64 userData,
                                   const char* shapeLabel,
                                   bool isDebris = false);

        bool BuildCompoundLeafPoseAndShape(PhysicsShapeCache& cache,
                                           const CompoundSubShapeDesc& sub,
                                           f32 fallbackFriction,
                                           f32 fallbackRestitution,
                                           JPH::ShapeRefC& outLeafShape,
                                           glm::vec3& outOffset,
                                           glm::quat& outRotation,
                                           std::atomic<u64>* cookedRestoreCounter = nullptr);

    } // namespace PhysicsDetail

} // namespace Kite
