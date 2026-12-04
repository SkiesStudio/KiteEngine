#include <Kite/PhysicsScene.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/KiteJoltMaterial.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PhysicsShapeSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#ifdef JPH_DEBUG_RENDERER
#include <Jolt/Renderer/DebugRenderer.h>
#endif
#include <Kite/Log.hpp>

#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/TaperedCylinderShape.h>
#include <Jolt/Physics/Collision/Shape/PlaneShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/MutableCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/DecoratedShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexShape.h>
#include <Jolt/Physics/Collision/ShapeFilter.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollidePointResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/TransformedShape.h>
#include <Jolt/Physics/Collision/CollisionGroup.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Constraints/Constraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/Constraints/SixDOFConstraint.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Body/BodyLockMulti.h>
#include <Jolt/Physics/StateRecorderImpl.h>

#include <thread>
#include <algorithm>
#include <chrono>
#include <exception>
#include <cmath>
#include <unordered_map>

namespace Kite {

    namespace {
        void UpdateMaxAtomicU64(std::atomic<u64>& target, u64 candidate) noexcept {
            u64 prev = target.load(std::memory_order_relaxed);
            while (candidate > prev &&
                   !target.compare_exchange_weak(prev, candidate, std::memory_order_relaxed, std::memory_order_relaxed)) {
            }
        }

        struct ScopedQueryGuard {
            std::atomic<u32>& Counter;
            explicit ScopedQueryGuard(std::atomic<u32>& counter) noexcept : Counter(counter) {
                Counter.fetch_add(1u, std::memory_order_relaxed);
            }
            ~ScopedQueryGuard() {
                Counter.fetch_sub(1u, std::memory_order_relaxed);
            }
        };
    }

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

    PhysicsScene::PhysicsScene(const PhysicsSettings &settings)
        : m_Settings(settings),
          m_ObjectLayerFilter(&m_LayerMatrix),
          m_ConstraintStorage(std::make_unique<ConstraintStorage>()) {

        // Ensure core Jolt physics engine is initialized
        if (!PhysicsEngine::IsInitialized()) {
            PhysicsEngine::Init();
        }

        // 1. Allocate temporary buffer for physics updates with safe malloc fallback on overflow
        const size_t initialTempBytes = (settings.TempAllocatorSizeMB > 0)
            ? static_cast<size_t>(settings.TempAllocatorSizeMB) * 1024ull * 1024ull
            : 1024ull;
        m_TempAllocator =
            std::make_unique<TrackedTempAllocator>(static_cast<JPH::uint>(initialTempBytes));

        // 2. Initialize multithreaded job system bridged to Kite::JobSystem (enkiTS)
        m_JobSystem = std::make_unique<JobSystemEnkiTS>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers);

        // 3. Initialize Jolt PhysicsSystem
        m_PhysicsSystem.Init(settings.MaxBodies, settings.NumBodyMutexes, settings.MaxBodyPairs,
                             settings.MaxContactConstraints, m_BPLayerInterface, m_ObjectVsBPFilter,
                             m_ObjectLayerFilter);
        m_PhysicsSystem.SetContactListener(&m_ContactCollector);
        m_PhysicsSystem.SetBodyActivationListener(&m_ActivationListener);

        JPH::PhysicsSettings joltSettings = m_PhysicsSystem.GetPhysicsSettings();
        joltSettings.mNumVelocitySteps = std::clamp(settings.NumVelocitySteps, 2u, 64u);
        joltSettings.mNumPositionSteps = std::clamp(settings.NumPositionSteps, 1u, 32u);
        joltSettings.mMinVelocityForRestitution = std::max(0.0f, settings.BounceVelocityThreshold);
        joltSettings.mPenetrationSlop = std::clamp(settings.PenetrationSlop, 1.0e-4f, 0.5f);
        joltSettings.mAllowSleeping = settings.AllowSleepingByDefault;
        joltSettings.mDeterministicSimulation = settings.DeterministicSimulation;
        m_PhysicsSystem.SetPhysicsSettings(joltSettings);

        SetGravity(settings.Gravity);

        KITE_CORE_INFO("PhysicsScene initialized with JobSystemEnkiTS (Concurrency: {0}, MaxBodies: {1})",
                       m_JobSystem->GetMaxConcurrency(), settings.MaxBodies);
    }

    PhysicsScene::~PhysicsScene() {
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0) {
            KITE_CORE_ERROR("PhysicsScene destruction requires an owner-thread boundary");
            std::terminate();
        }
        if (m_AliveToken) {
            m_AliveToken->store(false, std::memory_order_release);
        }
        m_PhysicsSystem.SetContactListener(nullptr);
        m_PhysicsSystem.SetBodyActivationListener(nullptr);
        m_ContactCollector.Clear();
        if (m_JobSystem) {
            m_JobSystem->Shutdown();
        }
        if (m_ConstraintStorage) {
            for (auto& slot : m_ConstraintStorage->Slots) {
                if (slot.Active && slot.Constraint) {
                    m_PhysicsSystem.RemoveConstraint(slot.Constraint.GetPtr());
                }
                slot.Constraint = nullptr;
                slot.Active = false;
            }
            m_ConstraintStorage->Slots.clear();
            m_ConstraintStorage->FreeIndices.clear();
            m_ConstraintStorage->FilteredBodies.clear();
            m_ConstraintStorage->JointGroupFilter = nullptr;
        }
        JPH::BodyIDVector bodyIDs;
        m_PhysicsSystem.GetBodies(bodyIDs);
        if (!bodyIDs.empty()) {
            auto &bi = m_PhysicsSystem.GetBodyInterface();
            JPH::BodyIDVector addedIDs;
            addedIDs.reserve(bodyIDs.size());
            for (const auto &id : bodyIDs) {
                if (bi.IsAdded(id)) {
                    addedIDs.push_back(id);
                }
            }
            if (!addedIDs.empty()) {
                bi.RemoveBodies(addedIDs.data(), static_cast<int>(addedIDs.size()));
            }
            bi.DestroyBodies(bodyIDs.data(), static_cast<int>(bodyIDs.size()));
        }
        m_ShapeCache.Clear();
        KITE_CORE_INFO("PhysicsScene destroyed");
    }

    void PhysicsScene::Step(Timestep ts, i32 collisionSteps) {
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0) {
            KITE_CORE_ERROR("PhysicsScene::Step rejected outside an owner-thread boundary");
            return;
        }
        const f32 dt = ts.GetSeconds();
        const i32 effectiveCollisionSteps = (collisionSteps < 0)
            ? std::clamp(m_Settings.DefaultCollisionSteps, 1, 4)
            : collisionSteps;
        if (!std::isfinite(dt) || dt <= 0.0f || effectiveCollisionSteps <= 0)
            return;

        ApplyQueuedImpulses();

        struct SteppingGuard {
            std::atomic<bool>& Flag;
            explicit SteppingGuard(std::atomic<bool>& flag) : Flag(flag) {
                Flag.store(true, std::memory_order_release);
            }
            ~SteppingGuard() {
                Flag.store(false, std::memory_order_release);
            }
        } steppingGuard(m_IsStepping);

        // Jolt physics simulation update
        m_ContactCollector.BeginDebugStep();
        const auto stepStart = std::chrono::steady_clock::now();
        const JPH::EPhysicsUpdateError updateErr =
            m_PhysicsSystem.Update(dt, effectiveCollisionSteps, m_TempAllocator.get(), m_JobSystem.get());
        const auto stepEnd = std::chrono::steady_clock::now();

        ++m_StepTelemetry.TotalSteps;
        m_StepTelemetry.LastStepTimeMs = std::chrono::duration<f32, std::milli>(stepEnd - stepStart).count();
        m_StepTelemetry.LastActiveBodies = GetNumActiveBodies();
        m_StepTelemetry.LastTotalBodies = GetNumBodies();
        m_StepTelemetry.CookedShapeRestores = m_CookedShapeRestores.load(std::memory_order_relaxed);
        m_StepTelemetry.LastUpdateErrorFlags = static_cast<u32>(updateErr);

        if (updateErr != JPH::EPhysicsUpdateError::None) {
            constexpr u64 kWarningThrottleSteps = 120;
            const u64 stepIdx = m_StepTelemetry.TotalSteps;
            auto shouldLog = [&](size_t slot) {
                if (m_LastErrorLogStep[slot] == 0 || (stepIdx - m_LastErrorLogStep[slot]) >= kWarningThrottleSteps) {
                    m_LastErrorLogStep[slot] = stepIdx;
                    return true;
                }
                return false;
            };
            if ((updateErr & JPH::EPhysicsUpdateError::ManifoldCacheFull) != JPH::EPhysicsUpdateError::None) {
                ++m_StepTelemetry.ManifoldCacheFullCount;
                if (shouldLog(0)) {
                    KITE_CORE_WARN("PhysicsScene::Step [step={0}]: ManifoldCacheFull (increase MaxContactConstraints, currently {1})",
                                   stepIdx, m_Settings.MaxContactConstraints);
                }
            }
            if ((updateErr & JPH::EPhysicsUpdateError::BodyPairCacheFull) != JPH::EPhysicsUpdateError::None) {
                ++m_StepTelemetry.BodyPairCacheFullCount;
                if (shouldLog(1)) {
                    KITE_CORE_WARN("PhysicsScene::Step [step={0}]: BodyPairCacheFull (increase MaxBodyPairs, currently {1})",
                                   stepIdx, m_Settings.MaxBodyPairs);
                }
            }
            if ((updateErr & JPH::EPhysicsUpdateError::ContactConstraintsFull) != JPH::EPhysicsUpdateError::None) {
                ++m_StepTelemetry.ContactConstraintsFullCount;
                if (shouldLog(2)) {
                    KITE_CORE_WARN("PhysicsScene::Step [step={0}]: ContactConstraintsFull (increase MaxContactConstraints, currently {1})",
                                   stepIdx, m_Settings.MaxContactConstraints);
                }
            }
        }
    }

    bool PhysicsScene::SaveState(std::vector<u8>& outBytes) const {
        outBytes.clear();
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0 || m_IsStepping.load(std::memory_order_acquire)) {
            KITE_CORE_ERROR("PhysicsScene::SaveState rejected outside an owner-thread boundary or during Step");
            return false;
        }
        JPH::StateRecorderImpl recorder;
        m_PhysicsSystem.SaveState(recorder, JPH::EStateRecorderState::All);
        if (recorder.IsFailed()) {
            KITE_CORE_ERROR("PhysicsScene::SaveState failed inside Jolt StateRecorder");
            return false;
        }
        const std::string data = recorder.GetData();
        outBytes.assign(reinterpret_cast<const u8*>(data.data()), reinterpret_cast<const u8*>(data.data() + data.size()));
        return true;
    }

    bool PhysicsScene::RestoreState(std::span<const u8> bytes) {
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0 || m_IsStepping.load(std::memory_order_acquire)) {
            KITE_CORE_ERROR("PhysicsScene::RestoreState rejected outside an owner-thread boundary or during Step");
            return false;
        }
        if (bytes.empty()) {
            return false;
        }
        JPH::StateRecorderImpl recorder;
        recorder.WriteBytes(bytes.data(), bytes.size());
        recorder.Rewind();
        const bool restored = m_PhysicsSystem.RestoreState(recorder);
        if (!restored || recorder.IsFailed()) {
            KITE_CORE_ERROR("PhysicsScene::RestoreState failed to restore snapshot ({0} bytes)", bytes.size());
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(m_ImpulseMutex);
            m_PendingImpulses.clear();
        }
        m_ContactCollector.Clear();
        ClearDebugDraws();
        std::vector<BodyID> discardedActivations;
        m_ActivationListener.Drain(discardedActivations);
        m_PhysicsSystem.OptimizeBroadPhase();
        return true;
    }

    bool PhysicsScene::IsDoublePrecisionEnabled() {
#ifdef JPH_DOUBLE_PRECISION
        return true;
#else
        return false;
#endif
    }

    bool PhysicsScene::IsDeterministicBuildEnabled() {
#ifdef JPH_CROSS_PLATFORM_DETERMINISTIC
        return true;
#else
        return false;
#endif
    }

    void PhysicsScene::DrawDebug(JPH::DebugRenderer &renderer, const PhysicsDrawSettings &settings) {
#ifndef JPH_DEBUG_RENDERER
        (void)renderer;
        (void)settings;
        return;
#else
        // Serialize global JPH::DebugRenderer::sInstance across multiple viewports and restore on exit.
        static std::mutex s_DebugRendererInstanceMutex;
        std::lock_guard<std::mutex> instanceLock(s_DebugRendererInstanceMutex);
        struct ScopedDebugRendererInstance {
            JPH::DebugRenderer* Prev = JPH::DebugRenderer::sInstance;
            explicit ScopedDebugRendererInstance(JPH::DebugRenderer* current) {
                JPH::DebugRenderer::sInstance = current;
            }
            ~ScopedDebugRendererInstance() {
                JPH::DebugRenderer::sInstance = Prev;
            }
        } scopedInstance(&renderer);

        JPH::BodyManager::DrawSettings joltSettings;
        joltSettings.mDrawShape = settings.DrawShapes;
        joltSettings.mDrawShapeWireframe = settings.DrawWireframe;
        joltSettings.mDrawBoundingBox = settings.DrawBoundingBoxes;
        joltSettings.mDrawVelocity = settings.DrawVelocity;
        joltSettings.mDrawCenterOfMassTransform = settings.DrawCenterOfMass;
        joltSettings.mDrawWorldTransform = settings.DrawWorldTransforms;
        if (settings.DrawSleepState) {
            joltSettings.mDrawShapeColor = JPH::BodyManager::EShapeColor::SleepColor;
        } else if (settings.DrawMaterialColors) {
            joltSettings.mDrawShapeColor = JPH::BodyManager::EShapeColor::MaterialColor;
        } else {
            joltSettings.mDrawShapeColor = JPH::BodyManager::EShapeColor::MotionTypeColor;
        }

        if (settings.DrawShapes || settings.DrawWireframe || settings.DrawBoundingBoxes ||
            settings.DrawVelocity || settings.DrawCenterOfMass || settings.DrawWorldTransforms) {
            m_PhysicsSystem.DrawBodies(joltSettings, &renderer);
        }

        if (settings.DrawConstraints) {
            m_PhysicsSystem.DrawConstraints(&renderer);
        }
        if (settings.DrawConstraintLimits) {
            m_PhysicsSystem.DrawConstraintLimits(&renderer);
        }

        if (settings.DrawContacts) {
            m_DebugContactScratch.clear();
            m_ContactCollector.CopyDebugContacts(m_DebugContactScratch);
            for (const auto& c : m_DebugContactScratch) {
                const JPH::Color col = c.IsTrigger ? JPH::Color(255, 210, 60, 255) : JPH::Color(80, 255, 120, 255);
                const glm::vec3 n = glm::length(c.Normal) > 1e-4f
                    ? glm::normalize(c.Normal)
                    : glm::vec3(0.0f, 1.0f, 0.0f);
                renderer.DrawLine(ToJoltRVec3(c.Point), ToJoltRVec3(c.Point + n * 0.35f), col);
                constexpr float r = 0.06f;
                renderer.DrawLine(ToJoltRVec3(c.Point - glm::vec3(r, 0.0f, 0.0f)), ToJoltRVec3(c.Point + glm::vec3(r, 0.0f, 0.0f)), col);
                renderer.DrawLine(ToJoltRVec3(c.Point - glm::vec3(0.0f, r, 0.0f)), ToJoltRVec3(c.Point + glm::vec3(0.0f, r, 0.0f)), col);
                renderer.DrawLine(ToJoltRVec3(c.Point - glm::vec3(0.0f, 0.0f, r)), ToJoltRVec3(c.Point + glm::vec3(0.0f, 0.0f, r)), col);
            }
        }

        if (settings.DrawQueryDebug) {
            auto toJoltColor = [](const glm::vec4& col) -> JPH::Color {
                auto byte = [](f32 c) -> JPH::uint8 {
                    return static_cast<JPH::uint8>(std::clamp(c, 0.0f, 1.0f) * 255.0f + 0.5f);
                };
                return JPH::Color(byte(col.r), byte(col.g), byte(col.b), byte(col.a));
            };
            std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
            for (const auto& prim : m_DebugDrawPrimitives) {
                renderer.DrawLine(ToJoltRVec3(prim.From), ToJoltRVec3(prim.To), toJoltColor(prim.Color));
            }
        }
#endif
    }

    namespace {
        constexpr size_t kMaxTimedDebugLines = 16384;

        bool IsFiniteVec3Debug(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        void AppendDebugLineLocked(std::vector<PhysicsDebugPrimitiveLine>& dst,
                                   const glm::vec3& from,
                                   const glm::vec3& to,
                                   const glm::vec4& color,
                                   f32 durationSeconds) {
            if (!IsFiniteVec3Debug(from) || !IsFiniteVec3Debug(to) || dst.size() >= kMaxTimedDebugLines) {
                return;
            }
            const f32 ttl = std::isfinite(durationSeconds) && durationSeconds > 0.0f ? durationSeconds : 0.0f;
            dst.push_back(PhysicsDebugPrimitiveLine{
                from,
                to,
                color,
                ttl,
                ttl <= 0.0f
            });
        }

        void BuildOrthonormalBasis(const glm::vec3& axis, glm::vec3& outRight, glm::vec3& outForward) {
            const glm::vec3 ref = std::abs(axis.y) < 0.99f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
            outRight = glm::normalize(glm::cross(ref, axis));
            outForward = glm::normalize(glm::cross(axis, outRight));
        }
    }

    bool PhysicsScene::IsDebugToolsEnabled() {
#ifdef JPH_DEBUG_RENDERER
        return true;
#else
        return false;
#endif
    }

    void PhysicsScene::DrawDebugLine(const glm::vec3& from, const glm::vec3& to, const glm::vec4& color, f32 durationSeconds) {
        std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
        AppendDebugLineLocked(m_DebugDrawPrimitives, from, to, color, durationSeconds);
    }

    void PhysicsScene::DrawDebugRay(const glm::vec3& origin, const glm::vec3& direction, f32 length,
                                    const glm::vec4& color, f32 durationSeconds) {
        if (!IsFiniteVec3Debug(origin) || !IsFiniteVec3Debug(direction) || !std::isfinite(length) || length <= 1e-5f) {
            return;
        }
        const f32 dirLen = glm::length(direction);
        if (!std::isfinite(dirLen) || dirLen <= 1e-6f) {
            return;
        }
        const glm::vec3 nDir = direction / dirLen;
        const glm::vec3 tip = origin + nDir * length;
        glm::vec3 right(0.0f), fwd(0.0f);
        BuildOrthonormalBasis(nDir, right, fwd);
        const f32 headSize = std::clamp(length * 0.08f, 0.03f, 0.25f);
        const glm::vec3 headBase = tip - nDir * headSize;

        std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
        AppendDebugLineLocked(m_DebugDrawPrimitives, origin, tip, color, durationSeconds);
        AppendDebugLineLocked(m_DebugDrawPrimitives, tip, headBase + right * (headSize * 0.5f), color, durationSeconds);
        AppendDebugLineLocked(m_DebugDrawPrimitives, tip, headBase - right * (headSize * 0.5f), color, durationSeconds);
    }

    void PhysicsScene::DrawDebugBox(const glm::vec3& center, const glm::vec3& halfExtents, const glm::quat& rotation,
                                    const glm::vec4& color, f32 durationSeconds) {
        if (!IsFiniteVec3Debug(center) || !IsFiniteVec3Debug(halfExtents)) {
            return;
        }
        const glm::vec3 h = glm::max(halfExtents, glm::vec3(0.001f));
        const glm::quat safeRot = glm::length(rotation) > 1e-5f ? glm::normalize(rotation) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        std::array<glm::vec3, 8> corners{};
        for (int i = 0; i < 8; ++i) {
            const glm::vec3 local(
                (i & 1) ? h.x : -h.x,
                (i & 2) ? h.y : -h.y,
                (i & 4) ? h.z : -h.z);
            corners[static_cast<size_t>(i)] = center + (safeRot * local);
        }
        static constexpr int kEdges[12][2] = {
            {0,1},{1,3},{3,2},{2,0},
            {4,5},{5,7},{7,6},{6,4},
            {0,4},{1,5},{2,6},{3,7}
        };
        std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
        for (const auto& edge : kEdges) {
            AppendDebugLineLocked(m_DebugDrawPrimitives, corners[edge[0]], corners[edge[1]], color, durationSeconds);
        }
    }

    void PhysicsScene::DrawDebugSphere(const glm::vec3& center, f32 radius, const glm::vec4& color,
                                       f32 durationSeconds, i32 segments) {
        if (!IsFiniteVec3Debug(center) || !std::isfinite(radius) || radius <= 0.0f) {
            return;
        }
        const i32 segs = std::clamp(segments, 6, 48);
        const f32 r = std::max(radius, 0.001f);
        constexpr f32 kTwoPi = 6.28318530718f;
        std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
        for (i32 i = 0; i < segs; ++i) {
            const f32 a0 = (static_cast<f32>(i) / static_cast<f32>(segs)) * kTwoPi;
            const f32 a1 = (static_cast<f32>(i + 1) / static_cast<f32>(segs)) * kTwoPi;
            const f32 c0 = std::cos(a0) * r, s0 = std::sin(a0) * r;
            const f32 c1 = std::cos(a1) * r, s1 = std::sin(a1) * r;
            AppendDebugLineLocked(m_DebugDrawPrimitives, center + glm::vec3(c0, s0, 0.0f), center + glm::vec3(c1, s1, 0.0f), color, durationSeconds);
            AppendDebugLineLocked(m_DebugDrawPrimitives, center + glm::vec3(c0, 0.0f, s0), center + glm::vec3(c1, 0.0f, s1), color, durationSeconds);
            AppendDebugLineLocked(m_DebugDrawPrimitives, center + glm::vec3(0.0f, c0, s0), center + glm::vec3(0.0f, c1, s1), color, durationSeconds);
        }
    }

    void PhysicsScene::DrawDebugCapsule(const glm::vec3& baseCenter, const glm::vec3& tipCenter, f32 radius,
                                        const glm::vec4& color, f32 durationSeconds, i32 segments) {
        if (!IsFiniteVec3Debug(baseCenter) || !IsFiniteVec3Debug(tipCenter) || !std::isfinite(radius) || radius <= 0.0f) {
            return;
        }
        const glm::vec3 delta = tipCenter - baseCenter;
        const f32 len = glm::length(delta);
        if (len <= 1e-4f) {
            DrawDebugSphere(baseCenter, radius, color, durationSeconds, segments);
            return;
        }
        const glm::vec3 up = delta / len;
        glm::vec3 right(0.0f), fwd(0.0f);
        BuildOrthonormalBasis(up, right, fwd);
        const f32 r = std::max(radius, 0.001f);
        const i32 segs = std::clamp(segments, 6, 32);
        constexpr f32 kPi = 3.14159265359f;
        constexpr f32 kTwoPi = 6.28318530718f;

        std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
        // Side rails
        AppendDebugLineLocked(m_DebugDrawPrimitives, baseCenter + right * r, tipCenter + right * r, color, durationSeconds);
        AppendDebugLineLocked(m_DebugDrawPrimitives, baseCenter - right * r, tipCenter - right * r, color, durationSeconds);
        AppendDebugLineLocked(m_DebugDrawPrimitives, baseCenter + fwd * r, tipCenter + fwd * r, color, durationSeconds);
        AppendDebugLineLocked(m_DebugDrawPrimitives, baseCenter - fwd * r, tipCenter - fwd * r, color, durationSeconds);
        // Equator rings & hemisphere arcs
        for (i32 i = 0; i < segs; ++i) {
            const f32 a0 = (static_cast<f32>(i) / static_cast<f32>(segs)) * kTwoPi;
            const f32 a1 = (static_cast<f32>(i + 1) / static_cast<f32>(segs)) * kTwoPi;
            const glm::vec3 p0 = (right * std::cos(a0) + fwd * std::sin(a0)) * r;
            const glm::vec3 p1 = (right * std::cos(a1) + fwd * std::sin(a1)) * r;
            AppendDebugLineLocked(m_DebugDrawPrimitives, baseCenter + p0, baseCenter + p1, color, durationSeconds);
            AppendDebugLineLocked(m_DebugDrawPrimitives, tipCenter + p0, tipCenter + p1, color, durationSeconds);
        }
        const i32 halfSegs = std::max(4, segs / 2);
        for (i32 i = 0; i < halfSegs; ++i) {
            const f32 t0 = (static_cast<f32>(i) / static_cast<f32>(halfSegs)) * kPi;
            const f32 t1 = (static_cast<f32>(i + 1) / static_cast<f32>(halfSegs)) * kPi;
            const glm::vec3 topR0 = tipCenter + (right * std::cos(t0) + up * std::sin(t0)) * r;
            const glm::vec3 topR1 = tipCenter + (right * std::cos(t1) + up * std::sin(t1)) * r;
            const glm::vec3 topF0 = tipCenter + (fwd * std::cos(t0) + up * std::sin(t0)) * r;
            const glm::vec3 topF1 = tipCenter + (fwd * std::cos(t1) + up * std::sin(t1)) * r;
            const glm::vec3 botR0 = baseCenter + (right * std::cos(t0) - up * std::sin(t0)) * r;
            const glm::vec3 botR1 = baseCenter + (right * std::cos(t1) - up * std::sin(t1)) * r;
            const glm::vec3 botF0 = baseCenter + (fwd * std::cos(t0) - up * std::sin(t0)) * r;
            const glm::vec3 botF1 = baseCenter + (fwd * std::cos(t1) - up * std::sin(t1)) * r;
            AppendDebugLineLocked(m_DebugDrawPrimitives, topR0, topR1, color, durationSeconds);
            AppendDebugLineLocked(m_DebugDrawPrimitives, topF0, topF1, color, durationSeconds);
            AppendDebugLineLocked(m_DebugDrawPrimitives, botR0, botR1, color, durationSeconds);
            AppendDebugLineLocked(m_DebugDrawPrimitives, botF0, botF1, color, durationSeconds);
        }
    }

    void PhysicsScene::TickDebugDraws(f32 deltaTimeSeconds) {
        const f32 dt = std::isfinite(deltaTimeSeconds) && deltaTimeSeconds > 0.0f ? deltaTimeSeconds : 0.0f;
        std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
        std::erase_if(m_DebugDrawPrimitives, [dt](PhysicsDebugPrimitiveLine& prim) {
            if (prim.SingleFrame) {
                return true;
            }
            if (dt > 0.0f) {
                prim.RemainingSeconds -= dt;
            }
            return prim.RemainingSeconds <= 0.0f;
        });
    }

    void PhysicsScene::ClearDebugDraws() {
        std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
        m_DebugDrawPrimitives.clear();
    }

    u32 PhysicsScene::GetActiveDebugDrawCount() const {
        std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
        return static_cast<u32>(m_DebugDrawPrimitives.size());
    }

    namespace {
        bool IsFiniteVec3Local(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        glm::quat SanitizeQuatLocal(const glm::quat& q) {
            if (!std::isfinite(q.w) || !std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z)) {
                return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }
            const f32 lenSq = glm::dot(q, q);
            return (lenSq > 1e-8f) ? (q / std::sqrt(lenSq)) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        }

        JPH::ShapeRefC WrapShapeWithOffsetRotation(const JPH::Shape* innerShape,
                                                   const glm::vec3& rawOffset,
                                                   const glm::quat& rawRotation,
                                                   const char* shapeLabel) {
            if (!innerShape) return nullptr;
            const glm::vec3 offset = IsFiniteVec3Local(rawOffset) ? rawOffset : glm::vec3(0.0f);
            const glm::quat rot = SanitizeQuatLocal(rawRotation);
            const bool hasOffset = glm::dot(offset, offset) > 1e-10f;
            const bool hasRotation = std::abs(rot.w) < (1.0f - 1e-6f);
            if (!hasOffset && !hasRotation) {
                return JPH::ShapeRefC(innerShape);
            }

            JPH::RotatedTranslatedShapeSettings rtSettings(ToJolt(offset), ToJolt(rot), innerShape);
            JPH::ShapeSettings::ShapeResult rtResult = rtSettings.Create();
            if (rtResult.HasError()) {
                KITE_CORE_ERROR("Failed to apply offset/rotation to {0} shape: {1}",
                                shapeLabel, rtResult.GetError().c_str());
                return JPH::ShapeRefC(innerShape);
            }
            return rtResult.Get();
        }

        const char* ShapeKindLabel(PhysicsShapeKind kind) {
            switch (kind) {
                case PhysicsShapeKind::Box: return "Box";
                case PhysicsShapeKind::Sphere: return "Sphere";
                case PhysicsShapeKind::Capsule: return "Capsule";
                case PhysicsShapeKind::Cylinder: return "Cylinder";
                case PhysicsShapeKind::Cone: return "Cone";
                case PhysicsShapeKind::Plane: return "Plane";
                case PhysicsShapeKind::ConvexHull: return "ConvexHull";
                case PhysicsShapeKind::Mesh: return "Mesh";
                case PhysicsShapeKind::HeightField: return "HeightField";
            }
            return "Shape";
        }

        JPH::ShapeRefC WrapShapeWithScaleOffsetRotation(const JPH::Shape* innerShape,
                                                        const glm::vec3& rawScale,
                                                        const glm::vec3& rawOffset,
                                                        const glm::quat& rawRotation,
                                                        const char* shapeLabel) {
            if (!innerShape) return nullptr;
            JPH::ShapeRefC currentShape(innerShape);
            const glm::vec3 safeScale(
                std::max(0.005f, std::isfinite(rawScale.x) ? std::abs(rawScale.x) : 1.0f),
                std::max(0.005f, std::isfinite(rawScale.y) ? std::abs(rawScale.y) : 1.0f),
                std::max(0.005f, std::isfinite(rawScale.z) ? std::abs(rawScale.z) : 1.0f));
            if (glm::any(glm::greaterThan(glm::abs(safeScale - glm::vec3(1.0f)), glm::vec3(1e-4f)))) {
                JPH::ScaledShapeSettings scaledSettings(currentShape.GetPtr(), ToJolt(safeScale));
                JPH::ShapeSettings::ShapeResult scaledRes = scaledSettings.Create();
                if (scaledRes.HasError()) {
                    KITE_CORE_ERROR("Failed to scale {0} shape: {1}", shapeLabel, scaledRes.GetError().c_str());
                } else {
                    currentShape = scaledRes.Get();
                }
            }
            return WrapShapeWithOffsetRotation(currentShape.GetPtr(), rawOffset, rawRotation, shapeLabel);
        }

        JPH::RefConst<KiteJoltMaterial> BuildJoltMaterialFromDesc(const ShapeDesc& s) {
            if (!s.HasCustomMaterial && !s.IsTrigger && std::abs(s.Density - 1000.0f) <= 1e-4f) {
                return nullptr;
            }
            PhysicsMaterial mat;
            std::string resolvedTag = SurfaceTagRegistry::Get().Resolve(s.SurfaceTagId);
            if (resolvedTag.empty()) {
                resolvedTag = "Default";
            }
            mat.Name = resolvedTag;
            mat.SurfaceTag = resolvedTag;
            mat.Friction = s.Friction;
            mat.Restitution = s.Restitution;
            mat.Density = s.Density;
            mat.FrictionCombine = s.FrictionCombine;
            mat.RestitutionCombine = s.RestitutionCombine;
            return new KiteJoltMaterial(mat, s.MaterialAssetID, s.SurfaceTagId, s.IsTrigger);
        }

        const JPH::Shape* UnwrapDecoratedLeaf(const JPH::Shape* shape) {
            while (shape && shape->GetType() == JPH::EShapeType::Decorated) {
                shape = static_cast<const JPH::DecoratedShape*>(shape)->GetInnerShape();
            }
            return shape;
        }

        void ApplyRuntimeMaterialToRestoredLeaf(const JPH::Shape* rootShape, const ShapeDesc& s) {
            const JPH::Shape* leafConst = UnwrapDecoratedLeaf(rootShape);
            if (!leafConst) return;
            const auto joltMat = BuildJoltMaterialFromDesc(s);
            if (!joltMat) return;
            JPH::PhysicsMaterialRefC matList[1] = { JPH::PhysicsMaterialRefC(joltMat.GetPtr()) };
            auto* leaf = const_cast<JPH::Shape*>(leafConst);
            if (leaf->GetType() == JPH::EShapeType::Convex || leaf->GetType() == JPH::EShapeType::Mesh) {
                leaf->RestoreMaterialState(matList, 1u);
            }
        }

        JPH::ShapeRefC RestoreCookedShapeInternal(std::string_view vfsPath,
                                                  const ShapeDesc* overrideDesc,
                                                  std::string* outDiagnostic) {
            if (vfsPath.empty()) {
                if (outDiagnostic) *outDiagnostic = "Empty cooked physics shape path";
                return nullptr;
            }
            const std::filesystem::path fsPath = PathFromUtf8(std::string(vfsPath));
            const std::vector<uint8_t> bytes = FileSystem::ReadBinaryFile(fsPath);
            if (bytes.empty()) {
                if (outDiagnostic) *outDiagnostic = "Cooked physics shape file missing or empty: " + std::string(vfsPath);
                return nullptr;
            }
            CookedPhysicsShapeMetaV1 meta{};
            JPH::ShapeRefC restored = PhysicsShapeSerializer::DeserializeShapeFromKTDC(bytes, &meta, outDiagnostic);
            if (!restored) {
                return nullptr;
            }
            if (overrideDesc) {
                if (overrideDesc->Kind == PhysicsShapeKind::ConvexHull &&
                    meta.ShapeKind != static_cast<uint32_t>(PhysicsShapeKind::ConvexHull)) {
                    if (outDiagnostic) *outDiagnostic = "Cooked physics shape kind mismatch (expected ConvexHull)";
                    return nullptr;
                }
                if (overrideDesc->Kind == PhysicsShapeKind::Mesh &&
                    meta.ShapeKind != static_cast<uint32_t>(PhysicsShapeKind::Mesh)) {
                    if (outDiagnostic) *outDiagnostic = "Cooked physics shape kind mismatch (expected Mesh)";
                    return nullptr;
                }
                ApplyRuntimeMaterialToRestoredLeaf(restored.GetPtr(), *overrideDesc);
                const char* label = ShapeKindLabel(overrideDesc->Kind);
                return WrapShapeWithScaleOffsetRotation(
                    restored.GetPtr(), overrideDesc->Scale, overrideDesc->Offset, overrideDesc->Rotation, label);
            }
            return restored;
        }

        JPH::ShapeRefC BuildShapeFromDesc(const ShapeDesc& s,
                                          std::span<const glm::vec3> meshVertices = {},
                                          std::span<const u32> meshIndices = {},
                                          std::atomic<u64>* cookedRestoreCounter = nullptr) {
            const char* label = ShapeKindLabel(s.Kind);
            if (!s.CookedShapePath.empty() &&
                (s.Kind == PhysicsShapeKind::ConvexHull || s.Kind == PhysicsShapeKind::Mesh)) {
                std::string cookedDiag;
                if (JPH::ShapeRefC cooked = RestoreCookedShapeInternal(s.CookedShapePath, &s, &cookedDiag)) {
                    if (cookedRestoreCounter) {
                        cookedRestoreCounter->fetch_add(1, std::memory_order_relaxed);
                    }
                    return cooked;
                }
                if (FileSystem::IsStrictPackageMode()) {
                    KITE_CORE_ERROR("Strict package mode rejected invalid/missing cooked physics shape '{0}': {1}",
                                    s.CookedShapePath, cookedDiag);
                    return nullptr;
                }
                KITE_CORE_WARN("Cooked physics shape '{0}' fallback rebuild ({1})",
                               s.CookedShapePath, cookedDiag);
            }

            JPH::ShapeSettings::ShapeResult innerResult;
            glm::quat effectiveRotation = s.Rotation;

            JPH::RefConst<JPH::PhysicsMaterial> joltMaterial = BuildJoltMaterialFromDesc(s).GetPtr();

            const float safeDensity = (std::isfinite(s.Density) && s.Density > 0.0f) ? s.Density : 1000.0f;
            switch (s.Kind) {
                case PhysicsShapeKind::Box: {
                    const float minHalfExtent = std::min({ s.HalfExtent.x, s.HalfExtent.y, s.HalfExtent.z });
                    const float convexRadius = std::min(JPH::cDefaultConvexRadius, std::max(0.0f, minHalfExtent * 0.5f));
                    JPH::BoxShapeSettings settings(ToJolt(s.HalfExtent), convexRadius, joltMaterial.GetPtr());
                    settings.SetDensity(safeDensity);
                    innerResult = settings.Create();
                    break;
                }
                case PhysicsShapeKind::Sphere: {
                    JPH::SphereShapeSettings settings(s.Radius, joltMaterial.GetPtr());
                    settings.SetDensity(safeDensity);
                    innerResult = settings.Create();
                    break;
                }
                case PhysicsShapeKind::Capsule: {
                    JPH::CapsuleShapeSettings settings(s.HalfHeight, s.Radius, joltMaterial.GetPtr());
                    settings.SetDensity(safeDensity);
                    innerResult = settings.Create();
                    if (s.CapsuleAxis == 0) {
                        effectiveRotation = effectiveRotation * glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 0.0f, -1.0f));
                    } else if (s.CapsuleAxis == 2) {
                        effectiveRotation = effectiveRotation * glm::angleAxis(glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f));
                    }
                    break;
                }
                case PhysicsShapeKind::Cylinder: {
                    const float minDim = std::min(s.HalfHeight, s.Radius);
                    const float convexRadius = std::min(JPH::cDefaultConvexRadius, std::max(0.0f, minDim * 0.5f));
                    JPH::CylinderShapeSettings settings(
                        s.HalfHeight, s.Radius, convexRadius, joltMaterial.GetPtr());
                    settings.SetDensity(safeDensity);
                    innerResult = settings.Create();
                    break;
                }
                case PhysicsShapeKind::Cone: {
                    JPH::TaperedCylinderShapeSettings settings(
                        s.HalfHeight, 0.0f, s.Radius, 0.0f, joltMaterial.GetPtr());
                    settings.SetDensity(safeDensity);
                    innerResult = settings.Create();
                    break;
                }
                case PhysicsShapeKind::Plane:
                    innerResult = JPH::PlaneShapeSettings(
                        JPH::Plane(ToJolt(s.PlaneNormal), 0.0f), joltMaterial.GetPtr(), s.PlaneHalfExtent).Create();
                    break;
                case PhysicsShapeKind::ConvexHull:
                    innerResult = PhysicsShapeSerializer::BuildConvexHullResult(
                        meshVertices, s.MaxConvexRadius, s.HullTolerance, safeDensity, joltMaterial.GetPtr());
                    break;
                case PhysicsShapeKind::Mesh:
                    innerResult = PhysicsShapeSerializer::BuildMeshResult(meshVertices, meshIndices, joltMaterial.GetPtr());
                    break;
                default:
                    KITE_CORE_ERROR("PhysicsScene::CreateBody unsupported ShapeKind {0}", label);
                    return nullptr;
            }

            if (innerResult.HasError()) {
                KITE_CORE_ERROR("Failed to create {0} shape: {1}", label, innerResult.GetError().c_str());
                return nullptr;
            }

            if (s.Kind == PhysicsShapeKind::ConvexHull || s.Kind == PhysicsShapeKind::Mesh) {
                return WrapShapeWithScaleOffsetRotation(innerResult.Get(), s.Scale, s.Offset, effectiveRotation, label);
            }
            return WrapShapeWithOffsetRotation(innerResult.Get(), s.Offset, effectiveRotation, label);
        }

        JPH::EAllowedDOFs ToJoltAllowedDOFs(u8 flags) {
            JPH::EAllowedDOFs dofs = JPH::EAllowedDOFs::None;
            if ((flags & DOF_TranslationX) != 0) dofs |= JPH::EAllowedDOFs::TranslationX;
            if ((flags & DOF_TranslationY) != 0) dofs |= JPH::EAllowedDOFs::TranslationY;
            if ((flags & DOF_TranslationZ) != 0) dofs |= JPH::EAllowedDOFs::TranslationZ;
            if ((flags & DOF_RotationX) != 0) dofs |= JPH::EAllowedDOFs::RotationX;
            if ((flags & DOF_RotationY) != 0) dofs |= JPH::EAllowedDOFs::RotationY;
            if ((flags & DOF_RotationZ) != 0) dofs |= JPH::EAllowedDOFs::RotationZ;
            return dofs;
        }

        glm::vec3 SanitizeCenterOfMassOffset(const glm::vec3& offset) {
            return IsFiniteVec3Local(offset) ? offset : glm::vec3(0.0f);
        }

        const JPH::Shape* UnwrapCenterOfMassShape(const JPH::Shape* shape, glm::vec3* outOffset = nullptr) {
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

        JPH::ShapeRefC WrapCenterOfMassShape(const JPH::Shape* shape, const glm::vec3& comOffset) {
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

        f32 ClampVelocityLimit(f32 limit, f32 fallback) {
            return (std::isfinite(limit) && limit >= 0.0f) ? limit : fallback;
        }

        BodyID CreateBodyFromShape(JPH::PhysicsSystem& system,
                                   const JPH::Shape* shape,
                                   const glm::vec3& position,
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
                                   const char* shapeLabel) {
            if (!shape || !IsFiniteVec3Local(position)) {
                KITE_CORE_ERROR("Cannot create {0} body with invalid shape or non-finite position!", shapeLabel);
                return BodyID();
            }

            JPH::EAllowedDOFs joltDofs = ToJoltAllowedDOFs(allowedDOFs);
            JPH::EMotionType motionType = isKinematic
                ? JPH::EMotionType::Kinematic
                : (isDynamic ? JPH::EMotionType::Dynamic : JPH::EMotionType::Static);
            if (motionType != JPH::EMotionType::Static && joltDofs == JPH::EAllowedDOFs::None) {
                KITE_CORE_WARN("PhysicsScene: AllowedDOFs == None on Dynamic/Kinematic {0} body; coercing to Static to preserve Jolt stability.", shapeLabel);
                motionType = JPH::EMotionType::Static;
                joltDofs = JPH::EAllowedDOFs::All;
            }
            const JPH::ShapeRefC finalShape = WrapCenterOfMassShape(shape, centerOfMassOffset);
            if (!finalShape) {
                KITE_CORE_ERROR("Cannot create {0} body with null final shape!", shapeLabel);
                return BodyID();
            }
            const bool isMoving = (motionType != JPH::EMotionType::Static);
            const JPH::ObjectLayer layer = Layers::Make(isMoving, layerIndex);

            JPH::BodyCreationSettings bodySettings(finalShape.GetPtr(), ToJoltRVec3(position),
                                                   ToJolt(SanitizeQuatLocal(rotation)), motionType, layer);
            bodySettings.mFriction = std::max(0.0f, std::isfinite(friction) ? friction : 0.5f);
            bodySettings.mRestitution = std::clamp(std::isfinite(restitution) ? restitution : 0.0f, 0.0f, 1.0f);
            bodySettings.mLinearDamping = std::max(0.0f, std::isfinite(linearDamping) ? linearDamping : 0.05f);
            bodySettings.mAngularDamping = std::max(0.0f, std::isfinite(angularDamping) ? angularDamping : 0.05f);
            bodySettings.mGravityFactor = std::isfinite(gravityFactor) ? gravityFactor : 1.0f;
            bodySettings.mAllowSleeping = allowSleeping;
            bodySettings.mMotionQuality = (collisionDetection == CollisionDetectionMode::LinearCast)
                ? JPH::EMotionQuality::LinearCast
                : JPH::EMotionQuality::Discrete;
            bodySettings.mAllowedDOFs = joltDofs;
            bodySettings.mMaxLinearVelocity = ClampVelocityLimit(maxLinearVelocity, 500.0f);
            bodySettings.mMaxAngularVelocity = ClampVelocityLimit(maxAngularVelocity, 0.25f * 3.14159265359f * 60.0f);
            bodySettings.mIsSensor = isSensor;
            bodySettings.mUserData = userData;
            if (!autoMassFromDensity && mass > 0.0f && std::isfinite(mass) && motionType == JPH::EMotionType::Dynamic) {
                bodySettings.mMassPropertiesOverride.mMass = std::max(0.001f, mass);
                bodySettings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
            }

            auto& bi = system.GetBodyInterface();
            BodyID bodyID;
            if (startInSimulation) {
                const JPH::EActivation activation =
                    isMoving ? JPH::EActivation::Activate : JPH::EActivation::DontActivate;
                bodyID = bi.CreateAndAddBody(bodySettings, activation);
            } else {
                JPH::Body* created = bi.CreateBody(bodySettings);
                if (created) bodyID = created->GetID();
            }
            if (bodyID.IsInvalid()) {
                KITE_CORE_ERROR("Failed to create {0} body in physics system!", shapeLabel);
            }
            return bodyID;
        }
    } // namespace

    u64 BodyDesc::ComputeGeometryHash(std::span<const glm::vec3> vertices, std::span<const u32> indices) {
        u64 h = 14695981039346656037ull;
        auto appendBytes = [&](const void* ptr, size_t size) {
            const auto* bytes = static_cast<const uint8_t*>(ptr);
            for (size_t i = 0; i < size; ++i) {
                h ^= bytes[i];
                h *= 1099511628211ull;
            }
        };
        const u64 vCount = static_cast<u64>(vertices.size());
        const u64 iCount = static_cast<u64>(indices.size());
        appendBytes(&vCount, sizeof(vCount));
        if (!vertices.empty()) {
            appendBytes(vertices.data(), vertices.size() * sizeof(glm::vec3));
        }
        appendBytes(&iCount, sizeof(iCount));
        if (!indices.empty()) {
            appendBytes(indices.data(), indices.size() * sizeof(u32));
        }
        return (h == 0ull) ? 1ull : h;
    }

    namespace {
        ShapeDesc PrepareShapeDesc(const ShapeDesc& rawShape,
                                   std::span<const glm::vec3> verts,
                                   std::span<const u32> indices,
                                   const std::string& surfaceTag,
                                   f32 fallbackFriction,
                                   f32 fallbackRestitution,
                                   bool isTrigger) {
            ShapeDesc shapeDesc = rawShape;
            shapeDesc.IsTrigger = shapeDesc.IsTrigger || isTrigger;
            if (!surfaceTag.empty()) {
                const u32 tagId = SurfaceTagRegistry::Get().Register(surfaceTag);
                if (!shapeDesc.HasCustomMaterial) {
                    shapeDesc.HasCustomMaterial = true;
                    shapeDesc.Friction = fallbackFriction;
                    shapeDesc.Restitution = fallbackRestitution;
                }
                if (shapeDesc.SurfaceTagId == 0u) {
                    shapeDesc.SurfaceTagId = tagId;
                }
            }
            if ((shapeDesc.Kind == PhysicsShapeKind::ConvexHull || shapeDesc.Kind == PhysicsShapeKind::Mesh) &&
                shapeDesc.GeometryHash == 0ull) {
                shapeDesc.GeometryHash = BodyDesc::ComputeGeometryHash(verts, indices);
            }
            return shapeDesc;
        }

        bool BuildCompoundLeafPoseAndShape(PhysicsShapeCache& cache,
                                             const CompoundSubShapeDesc& sub,
                                             f32 fallbackFriction,
                                             f32 fallbackRestitution,
                                             JPH::ShapeRefC& outLeafShape,
                                             glm::vec3& outOffset,
                                             glm::quat& outRotation,
                                             std::atomic<u64>* cookedRestoreCounter = nullptr) {
            ShapeDesc leafDesc = PrepareShapeDesc(
                sub.Shape,
                sub.MeshVertices,
                sub.MeshIndices,
                sub.SurfaceTag,
                fallbackFriction,
                fallbackRestitution,
                sub.IsTrigger);
            outOffset = IsFiniteVec3Local(leafDesc.Offset) ? leafDesc.Offset : glm::vec3(0.0f);
            outRotation = SanitizeQuatLocal(leafDesc.Rotation);
            if (leafDesc.Kind == PhysicsShapeKind::Capsule) {
                if (leafDesc.CapsuleAxis == 0) {
                    outRotation = outRotation * glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 0.0f, -1.0f));
                } else if (leafDesc.CapsuleAxis == 2) {
                    outRotation = outRotation * glm::angleAxis(glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f));
                }
                leafDesc.CapsuleAxis = 1;
            }
            leafDesc.Offset = glm::vec3(0.0f);
            leafDesc.Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

            outLeafShape = cache.GetOrCreate(leafDesc, [&](const ShapeDesc& s) {
                return BuildShapeFromDesc(s, sub.MeshVertices, sub.MeshIndices, cookedRestoreCounter);
            });
            return static_cast<bool>(outLeafShape);
        }
    } // namespace

    JPH::ShapeRefC PhysicsScene::RestoreCookedShape(std::string_view vfsPath,
                                                    const ShapeDesc* overrideDesc,
                                                    std::string* outDiagnostic) const {
        std::string localDiag;
        JPH::ShapeRefC restored = RestoreCookedShapeInternal(vfsPath, overrideDesc, &localDiag);
        if (!restored) {
            if (outDiagnostic) *outDiagnostic = localDiag;
            if (FileSystem::IsStrictPackageMode()) {
                KITE_CORE_ERROR("PhysicsScene::RestoreCookedShape failed in strict package mode for '{0}': {1}",
                                vfsPath, localDiag);
            } else {
                KITE_CORE_WARN("PhysicsScene::RestoreCookedShape failed for '{0}': {1}", vfsPath, localDiag);
            }
        } else {
            m_CookedShapeRestores.fetch_add(1, std::memory_order_relaxed);
            m_StepTelemetry.CookedShapeRestores = m_CookedShapeRestores.load(std::memory_order_relaxed);
        }
        return restored;
    }

    PhysicsBodyHandle PhysicsScene::CreateBody(const BodyDesc& desc) {
        if (!IsFiniteVec3Local(desc.Position) ||
            !std::isfinite(desc.Rotation.w) || !std::isfinite(desc.Rotation.x) ||
            !std::isfinite(desc.Rotation.y) || !std::isfinite(desc.Rotation.z) ||
            glm::dot(desc.Rotation, desc.Rotation) <= 1e-12f) {
            KITE_CORE_ERROR("PhysicsScene::CreateBody rejected non-finite or degenerate transform.");
            return PhysicsBodyHandle{};
        }
        if (desc.CompoundSubShapes.empty()) {
            if ((desc.Shape.Kind == PhysicsShapeKind::Mesh || desc.Shape.Kind == PhysicsShapeKind::HeightField) &&
                (desc.IsDynamic || desc.IsKinematic)) {
                KITE_CORE_ERROR("PhysicsScene::CreateBody rejected Dynamic/Kinematic Mesh/HeightField collider; supports Static motion only.");
                return PhysicsBodyHandle{};
            }

            const ShapeDesc shapeDesc = PrepareShapeDesc(
                desc.Shape,
                desc.MeshVertices,
                desc.MeshIndices,
                desc.SurfaceTag,
                desc.Friction,
                desc.Restitution,
                desc.IsSensor);

            const JPH::ShapeRefC cachedShape = m_ShapeCache.GetOrCreate(shapeDesc, [&](const ShapeDesc& s) {
                return BuildShapeFromDesc(s, desc.MeshVertices, desc.MeshIndices, &m_CookedShapeRestores);
            });
            m_StepTelemetry.CookedShapeRestores = m_CookedShapeRestores.load(std::memory_order_relaxed);
            if (!cachedShape) {
                return PhysicsBodyHandle{};
            }

            const BodyID id = CreateBodyFromShape(
                m_PhysicsSystem,
                cachedShape.GetPtr(),
                desc.Position,
                desc.Rotation,
                desc.IsDynamic,
                desc.IsKinematic,
                desc.Friction,
                desc.Restitution,
                desc.AllowSleeping,
                desc.Mass,
                desc.AutoMassFromDensity,
                desc.LinearDamping,
                desc.AngularDamping,
                desc.GravityFactor,
                desc.CollisionDetection,
                desc.AllowedDOFs,
                desc.CenterOfMassOffset,
                desc.MaxLinearVelocity,
                desc.MaxAngularVelocity,
                desc.LayerIndex,
                desc.StartInSimulation,
                desc.IsSensor,
                desc.UserData,
                ShapeKindLabel(desc.Shape.Kind));
            return PhysicsBodyHandle{ id.GetIndexAndSequenceNumber() };
        }

        for (const auto& sub : desc.CompoundSubShapes) {
            if (sub.Shape.Kind == PhysicsShapeKind::Mesh && (desc.IsDynamic || desc.IsKinematic)) {
                KITE_CORE_ERROR("PhysicsScene::CreateBody rejected Dynamic/Kinematic compound containing a Mesh subshape; Mesh shapes support Static motion only.");
                return PhysicsBodyHandle{};
            }
        }

        JPH::MutableCompoundShapeSettings mutableSettings;
        JPH::StaticCompoundShapeSettings staticSettings;
        JPH::CompoundShapeSettings& activeSettings = desc.MutableCompound
            ? static_cast<JPH::CompoundShapeSettings&>(mutableSettings)
            : static_cast<JPH::CompoundShapeSettings&>(staticSettings);

        bool allSubShapesTrigger = true;
        size_t addedCount = 0;
        for (const auto& sub : desc.CompoundSubShapes) {
            JPH::ShapeRefC leafShape;
            glm::vec3 subPos(0.0f);
            glm::quat subRot(1.0f, 0.0f, 0.0f, 0.0f);
            if (!BuildCompoundLeafPoseAndShape(m_ShapeCache, sub, desc.Friction, desc.Restitution, leafShape, subPos, subRot, &m_CookedShapeRestores)) {
                continue;
            }
            allSubShapesTrigger = allSubShapesTrigger && (sub.IsTrigger || sub.Shape.IsTrigger);
            activeSettings.AddShape(ToJolt(subPos), ToJolt(subRot), leafShape.GetPtr(), sub.SubShapeUserData);
            ++addedCount;
        }
        if (addedCount == 0) {
            KITE_CORE_ERROR("PhysicsScene::CreateBody compound collider produced zero valid subshapes.");
            return PhysicsBodyHandle{};
        }

        const JPH::ShapeSettings::ShapeResult compoundRes = desc.MutableCompound
            ? mutableSettings.Create()
            : staticSettings.Create(*m_TempAllocator);
        if (compoundRes.HasError() || !compoundRes.IsValid()) {
            KITE_CORE_ERROR("Failed to create Compound shape: {0}", compoundRes.GetError().c_str());
            return PhysicsBodyHandle{};
        }

        const BodyID id = CreateBodyFromShape(
            m_PhysicsSystem,
            compoundRes.Get().GetPtr(),
            desc.Position,
            desc.Rotation,
            desc.IsDynamic,
            desc.IsKinematic,
            desc.Friction,
            desc.Restitution,
            desc.AllowSleeping,
            desc.Mass,
            desc.AutoMassFromDensity,
            desc.LinearDamping,
            desc.AngularDamping,
            desc.GravityFactor,
            desc.CollisionDetection,
            desc.AllowedDOFs,
            desc.CenterOfMassOffset,
            desc.MaxLinearVelocity,
            desc.MaxAngularVelocity,
            desc.LayerIndex,
            desc.StartInSimulation,
            desc.IsSensor || allSubShapesTrigger,
            desc.UserData,
            "Compound");
        return PhysicsBodyHandle{ id.GetIndexAndSequenceNumber() };
    }

    bool PhysicsScene::BatchReadBodyPoses(std::span<const PhysicsBodyHandle> bodies, std::span<BodyPoseResult> outPoses) const {
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0 || m_IsStepping.load(std::memory_order_acquire)) {
            JPH_ASSERT(false && "PhysicsScene::BatchReadBodyPoses requires owner thread outside Step()");
            KITE_CORE_ERROR("PhysicsScene::BatchReadBodyPoses rejected outside owner-thread boundary or during Step");
            for (auto& p : outPoses) p = {};
            return false;
        }

        const JPH::BodyInterface& biNoLock = m_PhysicsSystem.GetBodyInterfaceNoLock();
        const size_t count = std::min(bodies.size(), outPoses.size());
        for (size_t i = 0; i < count; ++i) {
            outPoses[i] = {};
            const PhysicsBodyHandle handle = bodies[i];
            if (handle.IsInvalid()) continue;
            const JPH::BodyID jid(handle.Raw);
            if (!biNoLock.IsAdded(jid)) continue;
            JPH::RVec3 pos;
            JPH::Quat rot;
            biNoLock.GetPositionAndRotation(jid, pos, rot);
            outPoses[i].Position = ToGlm(pos);
            outPoses[i].Rotation = ToGlm(rot);
            outPoses[i].Valid = true;
        }
        return true;
    }

    BodyID PhysicsScene::CreateBox(const BoxBodyProps &props) {
        BodyDesc desc;
        desc.Shape.Kind = PhysicsShapeKind::Box;
        desc.Shape.HalfExtent = props.HalfExtent;
        desc.Shape.Offset = props.ShapeOffset;
        desc.Shape.Rotation = props.ShapeRotation;
        desc.Position = props.Position;
        desc.Rotation = props.Rotation;
        desc.IsDynamic = props.IsDynamic;
        desc.IsKinematic = props.IsKinematic;
        desc.Friction = props.Friction;
        desc.Restitution = props.Restitution;
        desc.AllowSleeping = props.AllowSleeping;
        desc.Mass = props.Mass;
        desc.LinearDamping = props.LinearDamping;
        desc.AngularDamping = props.AngularDamping;
        desc.LayerIndex = props.LayerIndex;
        desc.StartInSimulation = props.StartInSimulation;
        desc.IsSensor = props.IsSensor;
        desc.UserData = props.UserData;
        return BodyID(CreateBody(desc).Raw);
    }

    BodyID PhysicsScene::CreateBox(const glm::vec3 &position, const glm::vec3 &halfExtent, bool isDynamic,
                                   f32 friction, f32 restitution, f32 mass) {
        BoxBodyProps props;
        props.Position = position;
        props.HalfExtent = halfExtent;
        props.IsDynamic = isDynamic;
        props.Friction = friction;
        props.Restitution = restitution;
        props.Mass = mass;
        return CreateBox(props);
    }

    BodyID PhysicsScene::CreateSphere(const SphereBodyProps &props) {
        BodyDesc desc;
        desc.Shape.Kind = PhysicsShapeKind::Sphere;
        desc.Shape.Radius = props.Radius;
        desc.Shape.Offset = props.ShapeOffset;
        desc.Shape.Rotation = props.ShapeRotation;
        desc.Position = props.Position;
        desc.Rotation = props.Rotation;
        desc.IsDynamic = props.IsDynamic;
        desc.IsKinematic = props.IsKinematic;
        desc.Friction = props.Friction;
        desc.Restitution = props.Restitution;
        desc.AllowSleeping = props.AllowSleeping;
        desc.Mass = props.Mass;
        desc.LinearDamping = props.LinearDamping;
        desc.AngularDamping = props.AngularDamping;
        desc.LayerIndex = props.LayerIndex;
        desc.StartInSimulation = props.StartInSimulation;
        desc.IsSensor = props.IsSensor;
        desc.UserData = props.UserData;
        return BodyID(CreateBody(desc).Raw);
    }

    BodyID PhysicsScene::CreateSphere(const glm::vec3 &position, f32 radius, bool isDynamic, f32 friction,
                                      f32 restitution, f32 mass) {
        SphereBodyProps props;
        props.Position = position;
        props.Radius = radius;
        props.IsDynamic = isDynamic;
        props.Friction = friction;
        props.Restitution = restitution;
        props.Mass = mass;
        return CreateSphere(props);
    }

    BodyID PhysicsScene::CreateCylinder(const CylinderBodyProps &props) {
        BodyDesc desc;
        desc.Shape.Kind = PhysicsShapeKind::Cylinder;
        desc.Shape.HalfHeight = props.HalfHeight;
        desc.Shape.Radius = props.Radius;
        desc.Shape.Offset = props.ShapeOffset;
        desc.Shape.Rotation = props.ShapeRotation;
        desc.Position = props.Position;
        desc.Rotation = props.Rotation;
        desc.IsDynamic = props.IsDynamic;
        desc.IsKinematic = props.IsKinematic;
        desc.Friction = props.Friction;
        desc.Restitution = props.Restitution;
        desc.AllowSleeping = props.AllowSleeping;
        desc.Mass = props.Mass;
        desc.LinearDamping = props.LinearDamping;
        desc.AngularDamping = props.AngularDamping;
        desc.LayerIndex = props.LayerIndex;
        desc.StartInSimulation = props.StartInSimulation;
        desc.IsSensor = props.IsSensor;
        desc.UserData = props.UserData;
        return BodyID(CreateBody(desc).Raw);
    }

    BodyID PhysicsScene::CreateCylinder(const glm::vec3 &position, f32 halfHeight, f32 radius, bool isDynamic,
                                        f32 friction, f32 restitution, f32 mass) {
        CylinderBodyProps props;
        props.Position = position;
        props.HalfHeight = halfHeight;
        props.Radius = radius;
        props.IsDynamic = isDynamic;
        props.Friction = friction;
        props.Restitution = restitution;
        props.Mass = mass;
        return CreateCylinder(props);
    }

    BodyID PhysicsScene::CreateCone(const ConeBodyProps &props) {
        BodyDesc desc;
        desc.Shape.Kind = PhysicsShapeKind::Cone;
        desc.Shape.HalfHeight = props.HalfHeight;
        desc.Shape.Radius = props.Radius;
        desc.Shape.Offset = props.ShapeOffset;
        desc.Shape.Rotation = props.ShapeRotation;
        desc.Position = props.Position;
        desc.Rotation = props.Rotation;
        desc.IsDynamic = props.IsDynamic;
        desc.IsKinematic = props.IsKinematic;
        desc.Friction = props.Friction;
        desc.Restitution = props.Restitution;
        desc.AllowSleeping = props.AllowSleeping;
        desc.Mass = props.Mass;
        desc.LinearDamping = props.LinearDamping;
        desc.AngularDamping = props.AngularDamping;
        desc.LayerIndex = props.LayerIndex;
        desc.StartInSimulation = props.StartInSimulation;
        desc.IsSensor = props.IsSensor;
        desc.UserData = props.UserData;
        return BodyID(CreateBody(desc).Raw);
    }

    BodyID PhysicsScene::CreateCone(const glm::vec3 &position, f32 halfHeight, f32 radius, bool isDynamic,
                                    f32 friction, f32 restitution, f32 mass) {
        ConeBodyProps props;
        props.Position = position;
        props.HalfHeight = halfHeight;
        props.Radius = radius;
        props.IsDynamic = isDynamic;
        props.Friction = friction;
        props.Restitution = restitution;
        props.Mass = mass;
        return CreateCone(props);
    }

    BodyID PhysicsScene::CreatePlane(const PlaneBodyProps &props) {
        BodyDesc desc;
        desc.Shape.Kind = PhysicsShapeKind::Plane;
        desc.Shape.PlaneNormal = props.Normal;
        desc.Shape.PlaneHalfExtent = props.HalfExtent;
        desc.Shape.Offset = props.ShapeOffset;
        desc.Shape.Rotation = props.ShapeRotation;
        desc.Position = props.Position;
        desc.Rotation = props.Rotation;
        desc.IsDynamic = false;
        desc.IsKinematic = false;
        desc.Friction = props.Friction;
        desc.Restitution = props.Restitution;
        desc.AllowSleeping = true;
        desc.Mass = 0.0f;
        desc.LinearDamping = 0.05f;
        desc.AngularDamping = 0.05f;
        desc.LayerIndex = props.LayerIndex;
        desc.StartInSimulation = props.StartInSimulation;
        desc.IsSensor = props.IsSensor;
        desc.UserData = props.UserData;
        return BodyID(CreateBody(desc).Raw);
    }

    BodyID PhysicsScene::CreatePlane(const glm::vec3 &position, const glm::vec3 &normal, f32 halfExtent,
                                     f32 friction, f32 restitution) {
        PlaneBodyProps props;
        props.Position = position;
        props.Normal = normal;
        props.HalfExtent = halfExtent;
        props.Friction = friction;
        props.Restitution = restitution;
        return CreatePlane(props);
    }

    void PhysicsScene::DestroyBody(BodyID bodyID) {
        if (bodyID.IsInvalid())
            return;
        ClearQueuedImpulses(bodyID);
        RemoveConstraintsReferencingBody(bodyID);
        m_ContactCollector.NotifyBodyRemoved(bodyID);
        if (!IsBodyAlive(bodyID))
            return;
        auto &bi = m_PhysicsSystem.GetBodyInterface();
        if (bi.IsAdded(bodyID)) {
            bi.RemoveBody(bodyID);
        }
        bi.DestroyBody(bodyID);
    }

    bool PhysicsScene::SetBodyInSimulation(BodyID bodyID, bool inSimulation, bool activate) {
        if (bodyID.IsInvalid() || !IsBodyAlive(bodyID))
            return false;
        auto &bi = m_PhysicsSystem.GetBodyInterface();
        const bool isAdded = bi.IsAdded(bodyID);
        if (inSimulation && !isAdded) {
            bi.AddBody(bodyID, activate ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
        } else if (!inSimulation && isAdded) {
            RemoveConstraintsReferencingBody(bodyID);
            m_ContactCollector.NotifyBodyRemoved(bodyID);
            bi.RemoveBody(bodyID);
        }
        return bi.IsAdded(bodyID) == inSimulation;
    }

    void PhysicsScene::EnqueueAction(BodyID bodyID,
                                     PendingActionKind kind,
                                     const glm::vec3& value,
                                     const glm::vec3& worldPosition) {
        if (bodyID.IsInvalid() || !IsBodyAlive(bodyID) ||
            !IsFiniteVec3Local(value) || !IsFiniteVec3Local(worldPosition))
            return;
        std::lock_guard<std::mutex> lock(m_ImpulseMutex);
        m_PendingImpulses.push_back(PendingImpulse{ bodyID, value, worldPosition, kind });
    }

    void PhysicsScene::QueueForce(BodyID bodyID, const glm::vec3& force) {
        EnqueueAction(bodyID, PendingActionKind::Force, force);
    }

    void PhysicsScene::QueueForceAtPosition(BodyID bodyID, const glm::vec3& force, const glm::vec3& worldPosition) {
        EnqueueAction(bodyID, PendingActionKind::ForceAtPosition, force, worldPosition);
    }

    void PhysicsScene::QueueTorque(BodyID bodyID, const glm::vec3& torque) {
        EnqueueAction(bodyID, PendingActionKind::Torque, torque);
    }

    void PhysicsScene::QueueLinearImpulse(BodyID bodyID, const glm::vec3& impulse) {
        EnqueueAction(bodyID, PendingActionKind::LinearImpulse, impulse);
    }

    void PhysicsScene::QueueImpulseAtPosition(BodyID bodyID, const glm::vec3& impulse, const glm::vec3& worldPosition) {
        EnqueueAction(bodyID, PendingActionKind::ImpulseAtPosition, impulse, worldPosition);
    }

    void PhysicsScene::QueueAngularImpulse(BodyID bodyID, const glm::vec3& angularImpulse) {
        EnqueueAction(bodyID, PendingActionKind::AngularImpulse, angularImpulse);
    }

    void PhysicsScene::ClearQueuedImpulses(BodyID bodyID) {
        if (bodyID.IsInvalid()) return;
        std::lock_guard<std::mutex> lock(m_ImpulseMutex);
        std::erase_if(m_PendingImpulses, [bodyID](const PendingImpulse& pending) {
            return pending.Body == bodyID;
        });
    }

    size_t PhysicsScene::GetPendingImpulseCount() const {
        std::lock_guard<std::mutex> lock(m_ImpulseMutex);
        return m_PendingImpulses.size();
    }

    void PhysicsScene::ApplyQueuedImpulses() {
        std::vector<PendingImpulse> pending;
        {
            std::lock_guard<std::mutex> lock(m_ImpulseMutex);
            pending.swap(m_PendingImpulses);
        }

        if (pending.empty()) return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        std::vector<PendingImpulse> deferred;
        deferred.reserve(pending.size());
        for (const auto& request : pending) {
            if (!IsBodyAlive(request.Body)) continue;
            if (!bi.IsAdded(request.Body)) {
                deferred.push_back(request);
                continue;
            }
            switch (request.Kind) {
                case PendingActionKind::Force:
                    bi.AddForce(request.Body, ToJolt(request.Impulse));
                    break;
                case PendingActionKind::ForceAtPosition:
                    bi.AddForce(request.Body, ToJolt(request.Impulse), ToJoltRVec3(request.WorldPosition));
                    break;
                case PendingActionKind::Torque:
                    bi.AddTorque(request.Body, ToJolt(request.Impulse));
                    break;
                case PendingActionKind::LinearImpulse:
                    bi.AddImpulse(request.Body, ToJolt(request.Impulse));
                    break;
                case PendingActionKind::ImpulseAtPosition:
                    bi.AddImpulse(request.Body, ToJolt(request.Impulse), ToJoltRVec3(request.WorldPosition));
                    break;
                case PendingActionKind::AngularImpulse:
                    bi.AddAngularImpulse(request.Body, ToJolt(request.Impulse));
                    break;
            }
        }
        if (!deferred.empty()) {
            std::lock_guard<std::mutex> lock(m_ImpulseMutex);
            m_PendingImpulses.insert(m_PendingImpulses.end(), deferred.begin(), deferred.end());
        }
    }

    void PhysicsScene::DrainContactEvents(std::vector<PhysicsContactEvent> &outEvents) {
        m_ContactCollector.DrainAndReconcile(m_PhysicsSystem, outEvents);
    }

    void PhysicsScene::SetContactValidateCallback(ContactValidateCallback callback) {
        m_ContactCollector.SetContactValidateCallback(std::move(callback));
    }

    void PhysicsScene::ClearContactValidateCallback() {
        m_ContactCollector.ClearContactValidateCallback();
    }

    JPH::ValidateResult PhysicsScene::ValidateContact(const PhysicsContactValidateQuery &query) const {
        return m_ContactCollector.ValidateContact(query);
    }

    void PhysicsScene::SetBodyLayer(BodyID bodyID, u8 layerIndex, bool isDynamic) {
        if (bodyID.IsInvalid())
            return;
        m_PhysicsSystem.GetBodyInterface().SetObjectLayer(bodyID, Layers::Make(isDynamic, layerIndex));
    }

    bool PhysicsScene::UpdateBodyProperties(BodyID bodyID, const BodyPropertiesDesc &desc) {
        if (bodyID.IsInvalid())
            return false;

        JPH::EAllowedDOFs joltDofs = ToJoltAllowedDOFs(desc.AllowedDOFs);
        JPH::EMotionType targetMotion = desc.IsKinematic
            ? JPH::EMotionType::Kinematic
            : (desc.IsDynamic ? JPH::EMotionType::Dynamic : JPH::EMotionType::Static);
        if (targetMotion != JPH::EMotionType::Static && joltDofs == JPH::EAllowedDOFs::None) {
            KITE_CORE_WARN("PhysicsScene::UpdateBodyProperties: AllowedDOFs == None on Dynamic/Kinematic body; coercing to Static.");
            targetMotion = JPH::EMotionType::Static;
            joltDofs = JPH::EAllowedDOFs::All;
        }
        const bool isMoving = (targetMotion != JPH::EMotionType::Static);
        const glm::vec3 safeComOffset = SanitizeCenterOfMassOffset(desc.CenterOfMassOffset);

        JPH::EMotionType prevMotion = JPH::EMotionType::Static;
        bool canBeDynamicOrKinematic = false;
        const JPH::Shape* currentBaseShape = nullptr;
        glm::vec3 currentComOffset(0.0f);
        {
            JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
            if (!lock.Succeeded())
                return false;
            const JPH::Body& body = lock.GetBody();
            prevMotion = body.GetMotionType();
            canBeDynamicOrKinematic = body.CanBeKinematicOrDynamic();
            currentBaseShape = UnwrapCenterOfMassShape(body.GetShape(), &currentComOffset);
        }

        if (isMoving && !canBeDynamicOrKinematic) {
            return false;
        }

        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (currentBaseShape && glm::length(safeComOffset - currentComOffset) > 1e-5f) {
            const JPH::ShapeRefC updatedShape = WrapCenterOfMassShape(currentBaseShape, safeComOffset);
            if (updatedShape) {
                bi.SetShape(bodyID, updatedShape.GetPtr(), false, JPH::EActivation::DontActivate);
            }
        }

        const bool isAdded = bi.IsAdded(bodyID);
        if (prevMotion != targetMotion) {
            const JPH::EActivation act = (isMoving && isAdded)
                ? JPH::EActivation::Activate
                : JPH::EActivation::DontActivate;
            bi.SetMotionType(bodyID, targetMotion, act);
        }

        bi.SetObjectLayer(bodyID, Layers::Make(isMoving, desc.LayerIndex));
        if (isMoving) {
            const JPH::EMotionQuality targetQuality = (desc.CollisionDetection == CollisionDetectionMode::LinearCast)
                ? JPH::EMotionQuality::LinearCast
                : JPH::EMotionQuality::Discrete;
            bi.SetMotionQuality(bodyID, targetQuality);
        }

        const f32 safeMaxLin = ClampVelocityLimit(desc.MaxLinearVelocity, 500.0f);
        const f32 safeMaxAng = ClampVelocityLimit(desc.MaxAngularVelocity, 0.25f * 3.14159265359f * 60.0f);

        {
            JPH::BodyLockWrite lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
            if (!lock.Succeeded())
                return false;
            JPH::Body& body = lock.GetBody();
            body.SetFriction(std::max(0.0f, std::isfinite(desc.Friction) ? desc.Friction : 0.5f));
            body.SetRestitution(std::clamp(std::isfinite(desc.Restitution) ? desc.Restitution : 0.0f, 0.0f, 1.0f));
            body.SetIsSensor(desc.IsSensor);

            if (!body.IsStatic()) {
                body.SetAllowSleeping(desc.AllowSleeping);
                if (auto* mp = body.GetMotionPropertiesUnchecked()) {
                    mp->SetGravityFactor(std::isfinite(desc.GravityFactor) ? desc.GravityFactor : 1.0f);
                    mp->SetLinearDamping(std::max(0.0f, std::isfinite(desc.LinearDamping) ? desc.LinearDamping : 0.05f));
                    mp->SetAngularDamping(std::max(0.0f, std::isfinite(desc.AngularDamping) ? desc.AngularDamping : 0.05f));
                    mp->SetMaxLinearVelocity(safeMaxLin);
                    mp->SetMaxAngularVelocity(safeMaxAng);
                    body.SetLinearVelocityClamped(body.GetLinearVelocity());
                    body.SetAngularVelocityClamped(body.GetAngularVelocity());

                    const JPH::Shape* rootShape = body.GetShape();
                    const JPH::Shape* leafShape = rootShape;
                    while (leafShape && leafShape->GetType() == JPH::EShapeType::Decorated) {
                        leafShape = static_cast<const JPH::DecoratedShape*>(leafShape)->GetInnerShape();
                    }
                    JPH::MassProperties mprops = rootShape ? rootShape->GetMassProperties() : JPH::MassProperties{};
                    if (targetMotion == JPH::EMotionType::Dynamic) {
                        if (desc.AutoMassFromDensity) {
                            if (mprops.mMass > 1e-6f) {
                                float shapeDensity = 1000.0f;
                                if (leafShape && leafShape->GetType() == JPH::EShapeType::Convex) {
                                    shapeDensity = std::max(1e-3f, static_cast<const JPH::ConvexShape*>(leafShape)->GetDensity());
                                }
                                const float targetDensity = (std::isfinite(desc.Density) && desc.Density > 0.0f)
                                    ? desc.Density
                                    : shapeDensity;
                                const float scaledMass = mprops.mMass * (targetDensity / shapeDensity);
                                mprops.ScaleToMass(std::max(0.001f, scaledMass));
                            }
                        } else if (desc.Mass > 0.0f && std::isfinite(desc.Mass) && mprops.mMass > 1e-6f) {
                            mprops.ScaleToMass(std::max(0.001f, desc.Mass));
                        }
                        if (mprops.mMass > 1e-6f) {
                            mp->SetMassProperties(joltDofs, mprops);
                        }
                    } else if (mp->GetAllowedDOFs() != joltDofs) {
                        if (mprops.mMass <= 1e-6f) {
                            mprops.mMass = 1.0f;
                        }
                        mp->SetMassProperties(joltDofs, mprops);
                    }
                }
            } else if (auto* mp = body.GetMotionPropertiesUnchecked()) {
                mp->SetLinearVelocity(JPH::Vec3::sZero());
                mp->SetAngularVelocity(JPH::Vec3::sZero());
            }
        }

        if (isMoving && isAdded) {
            bi.ActivateBody(bodyID);
        }
        return true;
    }

    void PhysicsScene::SetBodyGravityFactor(BodyID bodyID, f32 gravityFactor) {
        if (!IsBodyAlive(bodyID))
            return;
        m_PhysicsSystem.GetBodyInterface().SetGravityFactor(
            bodyID, std::isfinite(gravityFactor) ? gravityFactor : 1.0f);
    }

    bool PhysicsScene::GetBodyAllowSleeping(BodyID bodyID) const {
        if (bodyID.IsInvalid())
            return true;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded() || lock.GetBody().IsStatic() || !lock.GetBody().GetMotionPropertiesUnchecked())
            return true;
        return lock.GetBody().GetAllowSleeping();
    }

    void PhysicsScene::SetBodyAllowSleeping(BodyID bodyID, bool allowSleeping) {
        if (bodyID.IsInvalid())
            return;
        JPH::BodyLockWrite lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded() || lock.GetBody().IsStatic() || !lock.GetBody().GetMotionPropertiesUnchecked())
            return;
        lock.GetBody().SetAllowSleeping(allowSleeping);
    }

    bool PhysicsScene::IsBodyDynamic(BodyID bodyID) const {
        if (bodyID.IsInvalid())
            return false;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded())
            return false;
        return lock.GetBody().GetMotionType() == JPH::EMotionType::Dynamic;
    }

    bool PhysicsScene::SetBodyMotionType(BodyID bodyID, bool isDynamic, bool isKinematic, bool activate) {
        if (bodyID.IsInvalid())
            return false;
        const JPH::EMotionType targetMotion = isKinematic
            ? JPH::EMotionType::Kinematic
            : (isDynamic ? JPH::EMotionType::Dynamic : JPH::EMotionType::Static);
        const bool isMoving = (targetMotion != JPH::EMotionType::Static);

        JPH::ObjectLayer layer = Layers::Make(isMoving, 0);
        {
            JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
            if (!lock.Succeeded())
                return false;
            const JPH::Body& body = lock.GetBody();
            if (isMoving && !body.CanBeKinematicOrDynamic())
                return false;
            layer = Layers::Make(isMoving, Layers::GetGameLayer(body.GetObjectLayer()));
        }

        auto& bi = m_PhysicsSystem.GetBodyInterface();
        const JPH::EActivation act = (activate && isMoving && bi.IsAdded(bodyID))
            ? JPH::EActivation::Activate
            : JPH::EActivation::DontActivate;
        bi.SetMotionType(bodyID, targetMotion, act);
        bi.SetObjectLayer(bodyID, layer);
        return true;
    }

    f32 PhysicsScene::GetBodyFriction(BodyID bodyID) const {
        if (bodyID.IsInvalid())
            return 0.5f;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded())
            return 0.5f;
        return lock.GetBody().GetFriction();
    }

    f32 PhysicsScene::GetBodyRestitution(BodyID bodyID) const {
        if (bodyID.IsInvalid())
            return 0.0f;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded())
            return 0.0f;
        return lock.GetBody().GetRestitution();
    }

    f32 PhysicsScene::GetBodyMass(BodyID bodyID) const {
        if (bodyID.IsInvalid())
            return 0.0f;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded())
            return 0.0f;
        const JPH::Body& body = lock.GetBody();
        if (!body.IsDynamic())
            return 0.0f;
        const auto* mp = body.GetMotionPropertiesUnchecked();
        if (!mp)
            return 0.0f;
        const float invMass = mp->GetInverseMass();
        return (invMass > 1e-9f) ? (1.0f / invMass) : 0.0f;
    }

    bool PhysicsScene::DoesBodyMaterialMatch(PhysicsBodyHandle handle, const PhysicsMaterial& mat, u64 assetID) const {
        const JPH::BodyID bodyID(handle.Raw);
        if (bodyID.IsInvalid())
            return false;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded())
            return false;
        const JPH::Shape* shape = lock.GetBody().GetShape();
        if (!shape)
            return false;
        const JPH::Shape* leafShape = shape;
        while (leafShape && leafShape->GetType() == JPH::EShapeType::Decorated) {
            leafShape = static_cast<const JPH::DecoratedShape*>(leafShape)->GetInnerShape();
        }
        const KiteJoltMaterial* km = nullptr;
        if (leafShape && (leafShape->GetType() == JPH::EShapeType::Convex || leafShape->GetType() == JPH::EShapeType::Plane)) {
            km = JPH::DynamicCast<KiteJoltMaterial>(leafShape->GetMaterial(JPH::SubShapeID()));
        } else if (leafShape && leafShape->GetType() == JPH::EShapeType::Mesh) {
            const auto& mats = static_cast<const JPH::MeshShape*>(leafShape)->GetMaterialList();
            if (!mats.empty()) {
                km = JPH::DynamicCast<KiteJoltMaterial>(mats.front().GetPtr());
            }
        }
        const u32 targetTagId = SurfaceTagRegistry::Get().Find(mat.SurfaceTag);
        const float safeDensity = (std::isfinite(mat.Density) && mat.Density > 0.0f) ? mat.Density : 1000.0f;
        const float safeFriction = std::max(0.0f, std::isfinite(mat.Friction) ? mat.Friction : 0.5f);
        const float safeRestitution = std::clamp(std::isfinite(mat.Restitution) ? mat.Restitution : 0.0f, 0.0f, 1.0f);
        if (!km) {
            return assetID == 0 && targetTagId == 0 &&
                mat.FrictionCombine == PhysicsCombineMode::Average &&
                mat.RestitutionCombine == PhysicsCombineMode::Max &&
                std::abs(safeDensity - 1000.0f) <= 1e-3f;
        }
        return km->GetAssetID() == assetID &&
            km->GetSurfaceTagId() == targetTagId &&
            km->GetFrictionCombine() == mat.FrictionCombine &&
            km->GetRestitutionCombine() == mat.RestitutionCombine &&
            std::abs(km->GetDensity() - safeDensity) <= 1e-2f &&
            std::abs(km->GetFriction() - safeFriction) <= 1e-4f &&
            std::abs(km->GetRestitution() - safeRestitution) <= 1e-4f;
    }

    bool PhysicsScene::IsCompoundBody(PhysicsBodyHandle handle) const {
        const JPH::BodyID bodyID(handle.Raw);
        if (bodyID.IsInvalid()) return false;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded()) return false;
        const JPH::Shape* shape = lock.GetBody().GetShape();
        return shape && shape->GetType() == JPH::EShapeType::Compound;
    }

    u32 PhysicsScene::GetCompoundSubShapeCount(PhysicsBodyHandle handle) const {
        const JPH::BodyID bodyID(handle.Raw);
        if (bodyID.IsInvalid()) return 0u;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded()) return 0u;
        const JPH::Shape* shape = lock.GetBody().GetShape();
        if (!shape || shape->GetType() != JPH::EShapeType::Compound) return 0u;
        return static_cast<u32>(static_cast<const JPH::CompoundShape*>(shape)->GetNumSubShapes());
    }

    u32 PhysicsScene::GetCompoundSubShapeUserData(PhysicsBodyHandle handle, u32 subShapeIndex) const {
        const JPH::BodyID bodyID(handle.Raw);
        if (bodyID.IsInvalid()) return 0u;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded()) return 0u;
        const JPH::Shape* shape = lock.GetBody().GetShape();
        if (!shape || shape->GetType() != JPH::EShapeType::Compound) return 0u;
        const auto* comp = static_cast<const JPH::CompoundShape*>(shape);
        if (subShapeIndex >= comp->GetNumSubShapes()) return 0u;
        return comp->GetCompoundUserData(subShapeIndex);
    }

    bool PhysicsScene::AddCompoundSubShape(PhysicsBodyHandle handle, const CompoundSubShapeDesc& subShape) {
        const JPH::BodyID bodyID(handle.Raw);
        if (bodyID.IsInvalid()) return false;

        JPH::Ref<JPH::MutableCompoundShape> cloned;
        bool isDynamicOrKinematic = false;
        {
            JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
            if (!lock.Succeeded()) return false;
            const JPH::Body& body = lock.GetBody();
            isDynamicOrKinematic = !body.IsStatic();
            const JPH::Shape* shape = body.GetShape();
            if (!shape || shape->GetType() != JPH::EShapeType::Compound ||
                shape->GetSubType() != JPH::EShapeSubType::MutableCompound) {
                return false;
            }
            if (subShape.Shape.Kind == PhysicsShapeKind::Mesh && isDynamicOrKinematic) {
                KITE_CORE_ERROR("PhysicsScene::AddCompoundSubShape rejected Mesh subshape on Dynamic/Kinematic body.");
                return false;
            }
            cloned = static_cast<const JPH::MutableCompoundShape*>(shape)->Clone();
        }
        if (!cloned) return false;

        JPH::ShapeRefC leafShape;
        glm::vec3 subPos(0.0f);
        glm::quat subRot(1.0f, 0.0f, 0.0f, 0.0f);
        if (!BuildCompoundLeafPoseAndShape(
                m_ShapeCache, subShape, subShape.Shape.Friction, subShape.Shape.Restitution,
                leafShape, subPos, subRot)) {
            return false;
        }
        cloned->AddShape(ToJolt(subPos), ToJolt(subRot), leafShape.GetPtr(), subShape.SubShapeUserData);
        cloned->AdjustCenterOfMass();
        m_PhysicsSystem.GetBodyInterface().SetShape(
            bodyID, cloned.GetPtr(), true,
            isDynamicOrKinematic ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
        return true;
    }

    bool PhysicsScene::RemoveCompoundSubShape(PhysicsBodyHandle handle, u32 subShapeIndex) {
        const JPH::BodyID bodyID(handle.Raw);
        if (bodyID.IsInvalid()) return false;

        JPH::Ref<JPH::MutableCompoundShape> cloned;
        bool isDynamicOrKinematic = false;
        {
            JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
            if (!lock.Succeeded()) return false;
            const JPH::Body& body = lock.GetBody();
            isDynamicOrKinematic = !body.IsStatic();
            const JPH::Shape* shape = body.GetShape();
            if (!shape || shape->GetType() != JPH::EShapeType::Compound ||
                shape->GetSubType() != JPH::EShapeSubType::MutableCompound) {
                return false;
            }
            const auto* mutComp = static_cast<const JPH::MutableCompoundShape*>(shape);
            if (subShapeIndex >= mutComp->GetNumSubShapes() || mutComp->GetNumSubShapes() <= 1u) {
                return false;
            }
            cloned = mutComp->Clone();
        }
        if (!cloned) return false;

        cloned->RemoveShape(subShapeIndex);
        cloned->AdjustCenterOfMass();
        m_PhysicsSystem.GetBodyInterface().SetShape(
            bodyID, cloned.GetPtr(), true,
            isDynamicOrKinematic ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
        return true;
    }

    bool PhysicsScene::UpdateCompoundSubShapeTransform(PhysicsBodyHandle handle,
                                                       u32 subShapeIndex,
                                                       const glm::vec3& offset,
                                                       const glm::quat& rotation) {
        const JPH::BodyID bodyID(handle.Raw);
        if (bodyID.IsInvalid() || !IsFiniteVec3Local(offset)) return false;

        JPH::Ref<JPH::MutableCompoundShape> cloned;
        bool isDynamicOrKinematic = false;
        {
            JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
            if (!lock.Succeeded()) return false;
            const JPH::Body& body = lock.GetBody();
            isDynamicOrKinematic = !body.IsStatic();
            const JPH::Shape* shape = body.GetShape();
            if (!shape || shape->GetType() != JPH::EShapeType::Compound ||
                shape->GetSubType() != JPH::EShapeSubType::MutableCompound) {
                return false;
            }
            const auto* mutComp = static_cast<const JPH::MutableCompoundShape*>(shape);
            if (subShapeIndex >= mutComp->GetNumSubShapes()) return false;
            cloned = mutComp->Clone();
        }
        if (!cloned) return false;

        cloned->ModifyShape(subShapeIndex, ToJolt(offset), ToJolt(SanitizeQuatLocal(rotation)));
        cloned->AdjustCenterOfMass();
        m_PhysicsSystem.GetBodyInterface().SetShape(
            bodyID, cloned.GetPtr(), true,
            isDynamicOrKinematic ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
        return true;
    }

    bool PhysicsScene::IsBodyDynamic(PhysicsBodyHandle handle) const { return IsBodyDynamic(JPH::BodyID(handle.Raw)); }
    bool PhysicsScene::SetBodyMotionType(PhysicsBodyHandle handle, bool isDynamic, bool isKinematic, bool activate) {
        return SetBodyMotionType(JPH::BodyID(handle.Raw), isDynamic, isKinematic, activate);
    }
    f32 PhysicsScene::GetBodyFriction(PhysicsBodyHandle handle) const { return GetBodyFriction(JPH::BodyID(handle.Raw)); }
    f32 PhysicsScene::GetBodyRestitution(PhysicsBodyHandle handle) const { return GetBodyRestitution(JPH::BodyID(handle.Raw)); }
    f32 PhysicsScene::GetBodyMass(PhysicsBodyHandle handle) const { return GetBodyMass(JPH::BodyID(handle.Raw)); }
    void PhysicsScene::DestroyBody(PhysicsBodyHandle handle) { DestroyBody(JPH::BodyID(handle.Raw)); }
    glm::vec3 PhysicsScene::GetBodyPosition(PhysicsBodyHandle handle) const { return GetBodyPosition(JPH::BodyID(handle.Raw)); }
    glm::vec3 PhysicsScene::GetCenterOfMassPosition(PhysicsBodyHandle handle) const { return GetCenterOfMassPosition(JPH::BodyID(handle.Raw)); }
    glm::quat PhysicsScene::GetBodyRotation(PhysicsBodyHandle handle) const { return GetBodyRotation(JPH::BodyID(handle.Raw)); }
    glm::mat4 PhysicsScene::GetBodyTransform(PhysicsBodyHandle handle) const { return GetBodyTransform(JPH::BodyID(handle.Raw)); }
    void PhysicsScene::SetBodyPositionAndRotation(PhysicsBodyHandle handle, const glm::vec3& position, const glm::quat& rotation, bool activate) {
        SetBodyPositionAndRotation(JPH::BodyID(handle.Raw), position, rotation, activate);
    }
    void PhysicsScene::MoveKinematic(PhysicsBodyHandle handle, const glm::vec3& targetPosition, const glm::quat& targetRotation, f32 deltaTime) {
        MoveKinematic(JPH::BodyID(handle.Raw), targetPosition, targetRotation, deltaTime);
    }
    glm::vec3 PhysicsScene::GetLinearVelocity(PhysicsBodyHandle handle) const { return GetLinearVelocity(JPH::BodyID(handle.Raw)); }
    glm::vec3 PhysicsScene::GetAngularVelocity(PhysicsBodyHandle handle) const { return GetAngularVelocity(JPH::BodyID(handle.Raw)); }
    glm::vec3 PhysicsScene::GetPointVelocity(PhysicsBodyHandle handle, const glm::vec3& worldPosition) const {
        return GetPointVelocity(JPH::BodyID(handle.Raw), worldPosition);
    }
    void PhysicsScene::SetLinearVelocity(PhysicsBodyHandle handle, const glm::vec3& velocity) { SetLinearVelocity(JPH::BodyID(handle.Raw), velocity); }
    void PhysicsScene::SetAngularVelocity(PhysicsBodyHandle handle, const glm::vec3& velocity) { SetAngularVelocity(JPH::BodyID(handle.Raw), velocity); }
    void PhysicsScene::AddForce(PhysicsBodyHandle handle, const glm::vec3& force) { AddForce(JPH::BodyID(handle.Raw), force); }
    void PhysicsScene::AddForceAtPosition(PhysicsBodyHandle handle, const glm::vec3& force, const glm::vec3& worldPosition) {
        AddForceAtPosition(JPH::BodyID(handle.Raw), force, worldPosition);
    }
    void PhysicsScene::AddTorque(PhysicsBodyHandle handle, const glm::vec3& torque) { AddTorque(JPH::BodyID(handle.Raw), torque); }
    void PhysicsScene::AddLinearImpulse(PhysicsBodyHandle handle, const glm::vec3& impulse) { AddLinearImpulse(JPH::BodyID(handle.Raw), impulse); }
    void PhysicsScene::AddImpulseAtPosition(PhysicsBodyHandle handle, const glm::vec3& impulse, const glm::vec3& worldPosition) {
        AddImpulseAtPosition(JPH::BodyID(handle.Raw), impulse, worldPosition);
    }
    void PhysicsScene::AddAngularImpulse(PhysicsBodyHandle handle, const glm::vec3& angularImpulse) {
        AddAngularImpulse(JPH::BodyID(handle.Raw), angularImpulse);
    }
    bool PhysicsScene::IsBodyAlive(PhysicsBodyHandle handle) const { return IsBodyAlive(JPH::BodyID(handle.Raw)); }
    bool PhysicsScene::IsBodyValid(PhysicsBodyHandle handle) const { return IsBodyValid(JPH::BodyID(handle.Raw)); }
    bool PhysicsScene::IsBodyInSimulation(PhysicsBodyHandle handle) const { return IsBodyInSimulation(JPH::BodyID(handle.Raw)); }
    bool PhysicsScene::SetBodyInSimulation(PhysicsBodyHandle handle, bool inSimulation, bool activate) {
        return SetBodyInSimulation(JPH::BodyID(handle.Raw), inSimulation, activate);
    }
    void PhysicsScene::QueueForce(PhysicsBodyHandle handle, const glm::vec3& force) { QueueForce(JPH::BodyID(handle.Raw), force); }
    void PhysicsScene::QueueForceAtPosition(PhysicsBodyHandle handle, const glm::vec3& force, const glm::vec3& worldPosition) {
        QueueForceAtPosition(JPH::BodyID(handle.Raw), force, worldPosition);
    }
    void PhysicsScene::QueueTorque(PhysicsBodyHandle handle, const glm::vec3& torque) { QueueTorque(JPH::BodyID(handle.Raw), torque); }
    void PhysicsScene::QueueLinearImpulse(PhysicsBodyHandle handle, const glm::vec3& impulse) { QueueLinearImpulse(JPH::BodyID(handle.Raw), impulse); }
    void PhysicsScene::QueueImpulseAtPosition(PhysicsBodyHandle handle, const glm::vec3& impulse, const glm::vec3& worldPosition) {
        QueueImpulseAtPosition(JPH::BodyID(handle.Raw), impulse, worldPosition);
    }
    void PhysicsScene::QueueAngularImpulse(PhysicsBodyHandle handle, const glm::vec3& angularImpulse) {
        QueueAngularImpulse(JPH::BodyID(handle.Raw), angularImpulse);
    }
    void PhysicsScene::ClearQueuedImpulses(PhysicsBodyHandle handle) { ClearQueuedImpulses(JPH::BodyID(handle.Raw)); }
    void PhysicsScene::SetBodyLayer(PhysicsBodyHandle handle, u8 layerIndex, bool isDynamic) { SetBodyLayer(JPH::BodyID(handle.Raw), layerIndex, isDynamic); }
    bool PhysicsScene::UpdateBodyProperties(PhysicsBodyHandle handle, const BodyPropertiesDesc& desc) { return UpdateBodyProperties(JPH::BodyID(handle.Raw), desc); }
    void PhysicsScene::SetBodyGravityFactor(PhysicsBodyHandle handle, f32 gravityFactor) { SetBodyGravityFactor(JPH::BodyID(handle.Raw), gravityFactor); }
    bool PhysicsScene::GetBodyAllowSleeping(PhysicsBodyHandle handle) const { return GetBodyAllowSleeping(JPH::BodyID(handle.Raw)); }
    void PhysicsScene::SetBodyAllowSleeping(PhysicsBodyHandle handle, bool allowSleeping) { SetBodyAllowSleeping(JPH::BodyID(handle.Raw), allowSleeping); }
    bool PhysicsScene::IsActive(PhysicsBodyHandle handle) const { return IsActive(JPH::BodyID(handle.Raw)); }
    void PhysicsScene::ActivateBody(PhysicsBodyHandle handle) { ActivateBody(JPH::BodyID(handle.Raw)); }
    void PhysicsScene::DeactivateBody(PhysicsBodyHandle handle) { DeactivateBody(JPH::BodyID(handle.Raw)); }

    void PhysicsScene::SetLayerCollisionMatrix(const LayerCollisionMatrix &matrix) {
        m_LayerMatrix = matrix;
        m_PhysicsSystem.OptimizeBroadPhase();
    }

    void PhysicsScene::OptimizeBroadPhase() {
        m_PhysicsSystem.OptimizeBroadPhase();
    }

    bool PhysicsScene::IsBodyAlive(BodyID bodyID) const {
        if (bodyID.IsInvalid())
            return false;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        return lock.Succeeded();
    }

    bool PhysicsScene::IsBodyInSimulation(BodyID bodyID) const {
        if (!IsBodyAlive(bodyID)) return false;
        return m_PhysicsSystem.GetBodyInterface().IsAdded(bodyID);
    }

    void PhysicsScene::GetActiveBodyIDs(std::vector<BodyID>& outBodies) const {
        m_ActiveBodyIDs.clear();
        m_PhysicsSystem.GetActiveBodies(JPH::EBodyType::RigidBody, m_ActiveBodyIDs);
        outBodies.assign(m_ActiveBodyIDs.begin(), m_ActiveBodyIDs.end());
    }

    void PhysicsScene::DrainJustDeactivatedBodies(std::vector<BodyID>& outBodies) {
        m_ActivationListener.Drain(outBodies);
    }

    glm::vec3 PhysicsScene::GetBodyPosition(BodyID bodyID) const {
        if (!IsBodyAlive(bodyID))
            return glm::vec3(0.0f);
        return ToGlm(m_PhysicsSystem.GetBodyInterface().GetPosition(bodyID));
    }

    glm::vec3 PhysicsScene::GetCenterOfMassPosition(BodyID bodyID) const {
        if (!IsBodyAlive(bodyID))
            return glm::vec3(0.0f);
        return ToGlm(m_PhysicsSystem.GetBodyInterface().GetCenterOfMassPosition(bodyID));
    }

    glm::quat PhysicsScene::GetBodyRotation(BodyID bodyID) const {
        if (!IsBodyAlive(bodyID))
            return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        return ToGlm(m_PhysicsSystem.GetBodyInterface().GetRotation(bodyID));
    }

    glm::mat4 PhysicsScene::GetBodyTransform(BodyID bodyID) const {
        if (!IsBodyAlive(bodyID))
            return glm::mat4(1.0f);
        return ToGlm(m_PhysicsSystem.GetBodyInterface().GetWorldTransform(bodyID));
    }

    void PhysicsScene::SetBodyPositionAndRotation(BodyID bodyID, const glm::vec3 &position,
                                                  const glm::quat &rotation, bool activate) {
        if (!IsBodyAlive(bodyID))
            return;
        auto &bi = m_PhysicsSystem.GetBodyInterface();
        const JPH::EActivation activationMode =
            (activate && bi.IsAdded(bodyID)) ? JPH::EActivation::Activate : JPH::EActivation::DontActivate;
        bi.SetPositionAndRotation(bodyID, ToJoltRVec3(position), ToJolt(rotation), activationMode);
    }

    void PhysicsScene::MoveKinematic(BodyID bodyID, const glm::vec3 &targetPosition,
                                     const glm::quat &targetRotation, f32 deltaTime) {
        if (!IsBodyAlive(bodyID) || !IsFiniteVec3Local(targetPosition) || !std::isfinite(deltaTime) || deltaTime <= 0.0f)
            return;
        auto &bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(bodyID))
            return;
        {
            JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
            if (!lock.Succeeded() || lock.GetBody().IsStatic())
                return;
        }
        bi.MoveKinematic(bodyID, ToJoltRVec3(targetPosition), ToJolt(SanitizeQuatLocal(targetRotation)), deltaTime);
    }

    glm::vec3 PhysicsScene::GetLinearVelocity(BodyID bodyID) const {
        if (!IsBodyAlive(bodyID))
            return glm::vec3(0.0f);
        return ToGlm(m_PhysicsSystem.GetBodyInterface().GetLinearVelocity(bodyID));
    }

    glm::vec3 PhysicsScene::GetAngularVelocity(BodyID bodyID) const {
        if (!IsBodyAlive(bodyID))
            return glm::vec3(0.0f);
        return ToGlm(m_PhysicsSystem.GetBodyInterface().GetAngularVelocity(bodyID));
    }

    glm::vec3 PhysicsScene::GetPointVelocity(BodyID bodyID, const glm::vec3& worldPosition) const {
        if (!IsBodyAlive(bodyID) || !IsFiniteVec3Local(worldPosition))
            return glm::vec3(0.0f);
        return ToGlm(m_PhysicsSystem.GetBodyInterface().GetPointVelocity(bodyID, ToJoltRVec3(worldPosition)));
    }

    void PhysicsScene::AddForce(BodyID bodyID, const glm::vec3& force) {
        if (bodyID.IsInvalid() || !IsBodyAlive(bodyID) || !IsFiniteVec3Local(force))
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(bodyID)) {
            EnqueueAction(bodyID, PendingActionKind::Force, force);
            return;
        }
        bi.AddForce(bodyID, ToJolt(force));
    }

    void PhysicsScene::AddForceAtPosition(BodyID bodyID, const glm::vec3& force, const glm::vec3& worldPosition) {
        if (bodyID.IsInvalid() || !IsBodyAlive(bodyID) || !IsFiniteVec3Local(force) || !IsFiniteVec3Local(worldPosition))
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(bodyID)) {
            EnqueueAction(bodyID, PendingActionKind::ForceAtPosition, force, worldPosition);
            return;
        }
        bi.AddForce(bodyID, ToJolt(force), ToJoltRVec3(worldPosition));
    }

    void PhysicsScene::AddTorque(BodyID bodyID, const glm::vec3& torque) {
        if (bodyID.IsInvalid() || !IsBodyAlive(bodyID) || !IsFiniteVec3Local(torque))
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(bodyID)) {
            EnqueueAction(bodyID, PendingActionKind::Torque, torque);
            return;
        }
        bi.AddTorque(bodyID, ToJolt(torque));
    }

    void PhysicsScene::AddLinearImpulse(BodyID bodyID, const glm::vec3& impulse) {
        if (bodyID.IsInvalid() || !IsBodyAlive(bodyID) || !IsFiniteVec3Local(impulse))
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(bodyID)) {
            EnqueueAction(bodyID, PendingActionKind::LinearImpulse, impulse);
            return;
        }
        bi.AddImpulse(bodyID, ToJolt(impulse));
    }

    void PhysicsScene::AddImpulseAtPosition(BodyID bodyID, const glm::vec3& impulse, const glm::vec3& worldPosition) {
        if (bodyID.IsInvalid() || !IsBodyAlive(bodyID) || !IsFiniteVec3Local(impulse) || !IsFiniteVec3Local(worldPosition))
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(bodyID)) {
            EnqueueAction(bodyID, PendingActionKind::ImpulseAtPosition, impulse, worldPosition);
            return;
        }
        bi.AddImpulse(bodyID, ToJolt(impulse), ToJoltRVec3(worldPosition));
    }

    void PhysicsScene::AddAngularImpulse(BodyID bodyID, const glm::vec3& angularImpulse) {
        if (bodyID.IsInvalid() || !IsBodyAlive(bodyID) || !IsFiniteVec3Local(angularImpulse))
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(bodyID)) {
            EnqueueAction(bodyID, PendingActionKind::AngularImpulse, angularImpulse);
            return;
        }
        bi.AddAngularImpulse(bodyID, ToJolt(angularImpulse));
    }

    void PhysicsScene::SetLinearVelocity(BodyID bodyID, const glm::vec3 &velocity) {
        if (!IsFiniteVec3Local(velocity) || !IsBodyAlive(bodyID))
            return;
        auto &bi = m_PhysicsSystem.GetBodyInterface();
        if (bi.IsAdded(bodyID)) {
            bi.SetLinearVelocity(bodyID, ToJolt(velocity));
            return;
        }

        // A detached body has no broad-phase entry, so Jolt's BodyInterface
        // activation path cannot be used. Mutate its motion properties while
        // holding the body lock and defer activation until AddBody.
        JPH::BodyLockWrite lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (lock.Succeeded() && !lock.GetBody().IsStatic())
            lock.GetBody().SetLinearVelocityClamped(ToJolt(velocity));
    }

    void PhysicsScene::SetAngularVelocity(BodyID bodyID, const glm::vec3 &velocity) {
        if (!IsFiniteVec3Local(velocity) || !IsBodyAlive(bodyID))
            return;
        auto &bi = m_PhysicsSystem.GetBodyInterface();
        if (bi.IsAdded(bodyID)) {
            bi.SetAngularVelocity(bodyID, ToJolt(velocity));
            return;
        }

        JPH::BodyLockWrite lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (lock.Succeeded() && !lock.GetBody().IsStatic())
            lock.GetBody().SetAngularVelocityClamped(ToJolt(velocity));
    }

    bool PhysicsScene::IsActive(BodyID bodyID) const {
        if (!IsBodyAlive(bodyID))
            return false;
        return m_PhysicsSystem.GetBodyInterface().IsActive(bodyID);
    }

    void PhysicsScene::ActivateBody(BodyID bodyID) {
        if (!IsBodyValid(bodyID))
            return;
        m_PhysicsSystem.GetBodyInterface().ActivateBody(bodyID);
    }

    void PhysicsScene::DeactivateBody(BodyID bodyID) {
        if (!IsBodyValid(bodyID))
            return;
        m_PhysicsSystem.GetBodyInterface().DeactivateBody(bodyID);
    }

    u32 PhysicsScene::GetNumBodies() const {
        return m_PhysicsSystem.GetNumBodies();
    }

    u32 PhysicsScene::GetNumActiveBodies() const {
        return m_PhysicsSystem.GetNumActiveBodies(JPH::EBodyType::RigidBody);
    }

    u32 PhysicsScene::GetActiveBroadPhaseQueryCount() const {
        return m_ActiveBroadPhaseQueries.load(std::memory_order_acquire);
    }

    PhysicsTempAllocatorStats PhysicsScene::GetTempAllocatorStats() const {
        return m_TempAllocator ? m_TempAllocator->GetStats() : PhysicsTempAllocatorStats{};
    }

    JPH::TempAllocator* PhysicsScene::GetTempAllocator() {
        return m_TempAllocator.get();
    }

    const JPH::TempAllocator* PhysicsScene::GetTempAllocator() const {
        return m_TempAllocator.get();
    }

    void PhysicsScene::SetGravity(const glm::vec3 &gravity) {
        m_Settings.Gravity = gravity;
        m_PhysicsSystem.SetGravity(JPH::Vec3(gravity.x, gravity.y, gravity.z));
    }

    glm::vec3 PhysicsScene::GetGravity() const {
        const JPH::Vec3 g = m_PhysicsSystem.GetGravity();
        return {g.GetX(), g.GetY(), g.GetZ()};
    }

    void PhysicsScene::AddConstraint(JPH::Constraint *constraint) {
        if (constraint) {
            m_PhysicsSystem.AddConstraint(constraint);
        }
    }

    void PhysicsScene::RemoveConstraint(JPH::Constraint *constraint) {
        if (constraint) {
            m_PhysicsSystem.RemoveConstraint(constraint);
        }
    }

    namespace {
        glm::vec3 SafeFiniteOrDefault(const glm::vec3& v, const glm::vec3& fallback) {
            return (std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z)) ? v : fallback;
        }

        glm::vec3 NormalizeOrDefault(const glm::vec3& v, const glm::vec3& fallback) {
            const glm::vec3 safe = SafeFiniteOrDefault(v, fallback);
            const f32 lenSq = glm::dot(safe, safe);
            return (lenSq > 1e-8f) ? (safe / std::sqrt(lenSq)) : fallback;
        }

        void OrthonormalizeAxes(const glm::vec3& rawPrimary,
                                const glm::vec3& rawSecondary,
                                const glm::vec3& fallbackPrimary,
                                const glm::vec3& fallbackSecondary,
                                glm::vec3& outPrimary,
                                glm::vec3& outSecondary) {
            outPrimary = NormalizeOrDefault(rawPrimary, fallbackPrimary);
            glm::vec3 cand = SafeFiniteOrDefault(rawSecondary, fallbackSecondary);
            cand -= outPrimary * glm::dot(cand, outPrimary);
            if (glm::dot(cand, cand) <= 1e-8f) {
                const glm::vec3 alt = (std::abs(outPrimary.x) < 0.9f)
                    ? glm::vec3(1.0f, 0.0f, 0.0f)
                    : glm::vec3(0.0f, 1.0f, 0.0f);
                cand = alt - outPrimary * glm::dot(alt, outPrimary);
            }
            outSecondary = glm::normalize(cand);
        }

        void ConfigureHingeMotorSettings(JPH::HingeConstraint* hinge,
                                         u8 motorMode,
                                         f32 targetVelocityRadPerSec,
                                         f32 targetAngleRad,
                                         f32 springFrequency,
                                         f32 springDamping,
                                         f32 maxMotorTorque,
                                         f32 minLimitRad,
                                         f32 maxLimitRad) {
            if (!hinge) return;
            JPH::MotorSettings& ms = hinge->GetMotorSettings();
            const f32 torqueLimit = (std::isfinite(maxMotorTorque) && maxMotorTorque >= 0.0f) ? maxMotorTorque : 1000.0f;
            ms.SetTorqueLimit(torqueLimit);
            ms.mSpringSettings.mMode = JPH::ESpringMode::FrequencyAndDamping;
            ms.mSpringSettings.mFrequency = (std::isfinite(springFrequency) && springFrequency > 0.0f) ? springFrequency : 2.0f;
            ms.mSpringSettings.mDamping = (std::isfinite(springDamping) && springDamping >= 0.0f) ? springDamping : 1.0f;
            if (motorMode == 1) {
                hinge->SetMotorState(JPH::EMotorState::Velocity);
                hinge->SetTargetAngularVelocity(std::isfinite(targetVelocityRadPerSec) ? targetVelocityRadPerSec : 0.0f);
            } else if (motorMode == 2) {
                hinge->SetMotorState(JPH::EMotorState::Position);
                const f32 safeAngle = std::isfinite(targetAngleRad) ? targetAngleRad : 0.0f;
                hinge->SetTargetAngle(std::clamp(safeAngle, minLimitRad, maxLimitRad));
            } else {
                hinge->SetMotorState(JPH::EMotorState::Off);
            }
        }

        void ConfigureSliderMotorSettings(JPH::SliderConstraint* slider,
                                          bool enabled,
                                          bool positionMode,
                                          f32 targetVelocity,
                                          f32 targetPosition,
                                          f32 springFrequency,
                                          f32 springDamping,
                                          f32 maxMotorForce,
                                          f32 minLimit,
                                          f32 maxLimit) {
            if (!slider) return;
            JPH::MotorSettings& ms = slider->GetMotorSettings();
            const f32 forceLimit = (std::isfinite(maxMotorForce) && maxMotorForce >= 0.0f) ? maxMotorForce : 1000.0f;
            ms.SetForceLimit(forceLimit);
            ms.mSpringSettings.mMode = JPH::ESpringMode::FrequencyAndDamping;
            ms.mSpringSettings.mFrequency = (std::isfinite(springFrequency) && springFrequency > 0.0f) ? springFrequency : 2.0f;
            ms.mSpringSettings.mDamping = (std::isfinite(springDamping) && springDamping >= 0.0f) ? springDamping : 1.0f;
            if (!enabled) {
                slider->SetMotorState(JPH::EMotorState::Off);
            } else if (positionMode) {
                slider->SetMotorState(JPH::EMotorState::Position);
                const f32 safePos = std::isfinite(targetPosition) ? targetPosition : 0.0f;
                slider->SetTargetPosition(std::clamp(safePos, minLimit, maxLimit));
            } else {
                slider->SetMotorState(JPH::EMotorState::Velocity);
                slider->SetTargetVelocity(std::isfinite(targetVelocity) ? targetVelocity : 0.0f);
            }
        }
    } // namespace

    void PhysicsScene::RemoveConstraintsReferencingBody(BodyID bodyID) {
        if (!m_ConstraintStorage || bodyID.IsInvalid()) return;
        bool needsRefresh = false;
        for (size_t i = 0; i < m_ConstraintStorage->Slots.size(); ++i) {
            auto& slot = m_ConstraintStorage->Slots[i];
            if (!slot.Active) continue;
            if (slot.BodyA != bodyID && slot.BodyB != bodyID) continue;
            if (slot.Constraint) {
                m_PhysicsSystem.RemoveConstraint(slot.Constraint.GetPtr());
            }
            if (!slot.CollideConnected && !slot.BodyB.IsInvalid()) {
                needsRefresh = true;
            }
            slot.Constraint = nullptr;
            slot.BodyA = BodyID();
            slot.BodyB = BodyID();
            slot.Active = false;
            ++slot.Generation;
            if (slot.Generation == 0) ++slot.Generation;
            m_ConstraintStorage->FreeIndices.push_back(static_cast<u32>(i));
        }
        if (needsRefresh) {
            RefreshConstraintCollisionGroups();
        }
    }

    void PhysicsScene::RefreshConstraintCollisionGroups() {
        if (!m_ConstraintStorage) return;

        std::vector<BodyID> newFiltered;
        for (const auto& slot : m_ConstraintStorage->Slots) {
            if (!slot.Active || slot.CollideConnected || slot.BodyA.IsInvalid() || slot.BodyB.IsInvalid()) {
                continue;
            }
            if (!IsBodyAlive(slot.BodyA) || !IsBodyAlive(slot.BodyB)) {
                continue;
            }
            newFiltered.push_back(slot.BodyA);
            newFiltered.push_back(slot.BodyB);
        }
        std::sort(newFiltered.begin(), newFiltered.end(), [](const BodyID& a, const BodyID& b) {
            return a.GetIndexAndSequenceNumber() < b.GetIndexAndSequenceNumber();
        });
        newFiltered.erase(std::unique(newFiltered.begin(), newFiltered.end()), newFiltered.end());

        std::vector<BodyID> bodiesToInvalidate;
        for (const BodyID& oldBody : m_ConstraintStorage->FilteredBodies) {
            if (!std::binary_search(newFiltered.begin(), newFiltered.end(), oldBody, [](const BodyID& a, const BodyID& b) {
                return a.GetIndexAndSequenceNumber() < b.GetIndexAndSequenceNumber();
            })) {
                if (IsBodyAlive(oldBody)) {
                    JPH::BodyLockWrite lock(m_PhysicsSystem.GetBodyLockInterface(), oldBody);
                    if (lock.Succeeded()) {
                        lock.GetBody().SetCollisionGroup(JPH::CollisionGroup());
                    }
                    bodiesToInvalidate.push_back(oldBody);
                }
            }
        }

        if (newFiltered.empty()) {
            m_ConstraintStorage->JointGroupFilter = nullptr;
            m_ConstraintStorage->FilteredBodies.clear();
        } else {
            JPH::Ref<JPH::GroupFilterTable> table = new JPH::GroupFilterTable(static_cast<JPH::uint>(newFiltered.size()));
            std::unordered_map<u32, JPH::CollisionGroup::SubGroupID> subGroups;
            subGroups.reserve(newFiltered.size());
            for (size_t i = 0; i < newFiltered.size(); ++i) {
                subGroups.emplace(newFiltered[i].GetIndexAndSequenceNumber(), static_cast<JPH::CollisionGroup::SubGroupID>(i));
            }
            for (const auto& slot : m_ConstraintStorage->Slots) {
                if (!slot.Active || slot.CollideConnected || slot.BodyA.IsInvalid() || slot.BodyB.IsInvalid()) {
                    continue;
                }
                const auto itA = subGroups.find(slot.BodyA.GetIndexAndSequenceNumber());
                const auto itB = subGroups.find(slot.BodyB.GetIndexAndSequenceNumber());
                if (itA != subGroups.end() && itB != subGroups.end()) {
                    table->DisableCollision(itA->second, itB->second);
                }
            }
            for (size_t i = 0; i < newFiltered.size(); ++i) {
                JPH::BodyLockWrite lock(m_PhysicsSystem.GetBodyLockInterface(), newFiltered[i]);
                if (lock.Succeeded()) {
                    lock.GetBody().SetCollisionGroup(
                        JPH::CollisionGroup(table.GetPtr(), 1u, static_cast<JPH::CollisionGroup::SubGroupID>(i)));
                }
                bodiesToInvalidate.push_back(newFiltered[i]);
            }
            m_ConstraintStorage->JointGroupFilter = table;
            m_ConstraintStorage->FilteredBodies = std::move(newFiltered);
        }

        auto& bi = m_PhysicsSystem.GetBodyInterface();
        for (const BodyID& bodyID : bodiesToInvalidate) {
            if (IsBodyAlive(bodyID)) {
                bi.InvalidateContactCache(bodyID);
            }
        }
    }

    PhysicsConstraintHandle PhysicsScene::StoreConstraintSlot(void* constraintPtr,
                                                                PhysicsConstraintKind kind,
                                                                BodyID bodyA,
                                                                BodyID bodyB,
                                                                bool collideConnected) {
        if (!m_ConstraintStorage || !constraintPtr) return {};
        auto* rawConstraint = static_cast<JPH::TwoBodyConstraint*>(constraintPtr);
        u32 idx = 0;
        if (!m_ConstraintStorage->FreeIndices.empty()) {
            idx = m_ConstraintStorage->FreeIndices.back();
            m_ConstraintStorage->FreeIndices.pop_back();
        } else {
            idx = static_cast<u32>(m_ConstraintStorage->Slots.size());
            m_ConstraintStorage->Slots.emplace_back();
        }
        auto& slot = m_ConstraintStorage->Slots[idx];
        slot.Constraint = rawConstraint;
        slot.Kind = kind;
        slot.BodyA = bodyA;
        slot.BodyB = bodyB;
        slot.CollideConnected = collideConnected;
        if (slot.Generation == 0) slot.Generation = 1;
        slot.Active = true;
        if (!collideConnected && !bodyB.IsInvalid()) {
            RefreshConstraintCollisionGroups();
        }
        return PhysicsConstraintHandle{ idx, slot.Generation };
    }

    namespace {
        template <typename BuildFn>
        bool BuildAndAddTwoBodyConstraint(PhysicsScene& scene,
                                          JPH::PhysicsSystem& physicsSystem,
                                          PhysicsBodyHandle handleA,
                                          PhysicsBodyHandle handleB,
                                          BuildFn&& buildFn,
                                          JPH::Ref<JPH::TwoBodyConstraint>& outConstraint,
                                          BodyID& outBodyA,
                                          BodyID& outBodyB) {
            const BodyID bodyA(handleA.Raw);
            const BodyID bodyB(handleB.Raw);
            if (bodyA.IsInvalid() || !scene.IsBodyInSimulation(bodyA)) {
                return false;
            }
            const bool hasBodyB = !bodyB.IsInvalid();
            if (hasBodyB && (bodyB == bodyA || !scene.IsBodyInSimulation(bodyB))) {
                return false;
            }
            BodyID ids[2] = { bodyA, bodyB };
            const int idCount = hasBodyB ? 2 : 1;
            bool activateA = false;
            bool activateB = false;
            JPH::Ref<JPH::TwoBodyConstraint> created;
            {
                JPH::BodyLockMultiWrite lock(physicsSystem.GetBodyLockInterface(), ids, idCount);
                JPH::Body* jBodyA = lock.GetBody(0);
                JPH::Body* jBodyB = hasBodyB ? lock.GetBody(1) : &JPH::Body::sFixedToWorld;
                if (!jBodyA || !jBodyB) return false;
                const bool movingA = !jBodyA->IsStatic();
                const bool movingB = hasBodyB && !jBodyB->IsStatic();
                if (!movingA && !movingB) {
                    return false;
                }
                activateA = movingA;
                activateB = movingB;
                created = buildFn(*jBodyA, *jBodyB);
            }
            if (!created) return false;
            physicsSystem.AddConstraint(created.GetPtr());
            auto& bi = physicsSystem.GetBodyInterface();
            if (activateA) bi.ActivateBody(bodyA);
            if (activateB) bi.ActivateBody(bodyB);
            outConstraint = created;
            outBodyA = bodyA;
            outBodyB = hasBodyB ? bodyB : BodyID();
            return true;
        }
    } // namespace

    PhysicsConstraintHandle PhysicsScene::CreateFixedConstraint(const FixedConstraintDesc& desc) {
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0 || m_IsStepping.load(std::memory_order_acquire) || !m_ConstraintStorage) {
            return {};
        }
        glm::vec3 x1, y1, x2, y2;
        OrthonormalizeAxes(desc.WorldAxisX1, desc.WorldAxisY1, glm::vec3(1, 0, 0), glm::vec3(0, 1, 0), x1, y1);
        OrthonormalizeAxes(desc.WorldAxisX2, desc.WorldAxisY2, glm::vec3(1, 0, 0), glm::vec3(0, 1, 0), x2, y2);

        JPH::FixedConstraintSettings settings;
        settings.mSpace = JPH::EConstraintSpace::WorldSpace;
        settings.mAutoDetectPoint = false;
        settings.mPoint1 = ToJoltRVec3(SafeFiniteOrDefault(desc.WorldAnchorA, glm::vec3(0.0f)));
        settings.mAxisX1 = ToJolt(x1);
        settings.mAxisY1 = ToJolt(y1);
        settings.mPoint2 = ToJoltRVec3(SafeFiniteOrDefault(desc.WorldAnchorB, glm::vec3(0.0f)));
        settings.mAxisX2 = ToJolt(x2);
        settings.mAxisY2 = ToJolt(y2);

        JPH::Ref<JPH::TwoBodyConstraint> constraint;
        BodyID bodyA, bodyB;
        if (!BuildAndAddTwoBodyConstraint(*this, m_PhysicsSystem, desc.BodyA, desc.BodyB,
            [&](JPH::Body& b1, JPH::Body& b2) { return settings.Create(b1, b2); },
            constraint, bodyA, bodyB)) {
            return {};
        }
        return StoreConstraintSlot(constraint.GetPtr(), PhysicsConstraintKind::Fixed, bodyA, bodyB, desc.CollideConnected);
    }

    PhysicsConstraintHandle PhysicsScene::CreateHingeConstraint(const HingeConstraintDesc& desc) {
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0 || m_IsStepping.load(std::memory_order_acquire) || !m_ConstraintStorage) {
            return {};
        }
        glm::vec3 hingeA, normA, hingeB, normB;
        OrthonormalizeAxes(desc.WorldHingeAxisA, desc.WorldNormalAxisA, glm::vec3(0, 1, 0), glm::vec3(1, 0, 0), hingeA, normA);
        OrthonormalizeAxes(desc.WorldHingeAxisB, desc.WorldNormalAxisB, glm::vec3(0, 1, 0), glm::vec3(1, 0, 0), hingeB, normB);

        constexpr f32 kPi = 3.14159265359f;
        const f32 minRad = desc.UseLimits
            ? std::clamp(std::isfinite(desc.LimitsMinRad) ? desc.LimitsMinRad : -kPi * 0.5f, -kPi, 0.0f)
            : -kPi;
        const f32 maxRad = desc.UseLimits
            ? std::clamp(std::isfinite(desc.LimitsMaxRad) ? desc.LimitsMaxRad : kPi * 0.5f, 0.0f, kPi)
            : kPi;

        JPH::HingeConstraintSettings settings;
        settings.mSpace = JPH::EConstraintSpace::WorldSpace;
        settings.mPoint1 = ToJoltRVec3(SafeFiniteOrDefault(desc.WorldAnchorA, glm::vec3(0.0f)));
        settings.mHingeAxis1 = ToJolt(hingeA);
        settings.mNormalAxis1 = ToJolt(normA);
        settings.mPoint2 = ToJoltRVec3(SafeFiniteOrDefault(desc.WorldAnchorB, glm::vec3(0.0f)));
        settings.mHingeAxis2 = ToJolt(hingeB);
        settings.mNormalAxis2 = ToJolt(normB);
        settings.mLimitsMin = minRad;
        settings.mLimitsMax = maxRad;
        settings.mMaxFrictionTorque = (std::isfinite(desc.MaxFrictionTorque) && desc.MaxFrictionTorque >= 0.0f) ? desc.MaxFrictionTorque : 0.0f;

        JPH::Ref<JPH::TwoBodyConstraint> constraint;
        BodyID bodyA, bodyB;
        if (!BuildAndAddTwoBodyConstraint(*this, m_PhysicsSystem, desc.BodyA, desc.BodyB,
            [&](JPH::Body& b1, JPH::Body& b2) { return settings.Create(b1, b2); },
            constraint, bodyA, bodyB)) {
            return {};
        }
        auto* hinge = static_cast<JPH::HingeConstraint*>(constraint.GetPtr());
        ConfigureHingeMotorSettings(hinge, desc.MotorMode, desc.TargetVelocityRadPerSec, desc.TargetAngleRad,
            desc.SpringFrequency, desc.SpringDamping, desc.MaxMotorTorque, minRad, maxRad);
        return StoreConstraintSlot(constraint.GetPtr(), PhysicsConstraintKind::Hinge, bodyA, bodyB, desc.CollideConnected);
    }

    PhysicsConstraintHandle PhysicsScene::CreateSliderConstraint(const SliderConstraintDesc& desc) {
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0 || m_IsStepping.load(std::memory_order_acquire) || !m_ConstraintStorage) {
            return {};
        }
        glm::vec3 axisA, normA, axisB, normB;
        OrthonormalizeAxes(desc.WorldSliderAxisA, desc.WorldNormalAxisA, glm::vec3(1, 0, 0), glm::vec3(0, 1, 0), axisA, normA);
        OrthonormalizeAxes(desc.WorldSliderAxisB, desc.WorldNormalAxisB, glm::vec3(1, 0, 0), glm::vec3(0, 1, 0), axisB, normB);

        const f32 minLimit = desc.UseLimits
            ? std::min(0.0f, std::isfinite(desc.LimitsMin) ? desc.LimitsMin : -1.0f)
            : -FLT_MAX;
        const f32 maxLimit = desc.UseLimits
            ? std::max(0.0f, std::isfinite(desc.LimitsMax) ? desc.LimitsMax : 1.0f)
            : FLT_MAX;

        JPH::SliderConstraintSettings settings;
        settings.mSpace = JPH::EConstraintSpace::WorldSpace;
        settings.mAutoDetectPoint = false;
        settings.mPoint1 = ToJoltRVec3(SafeFiniteOrDefault(desc.WorldAnchorA, glm::vec3(0.0f)));
        settings.mSliderAxis1 = ToJolt(axisA);
        settings.mNormalAxis1 = ToJolt(normA);
        settings.mPoint2 = ToJoltRVec3(SafeFiniteOrDefault(desc.WorldAnchorB, glm::vec3(0.0f)));
        settings.mSliderAxis2 = ToJolt(axisB);
        settings.mNormalAxis2 = ToJolt(normB);
        settings.mLimitsMin = minLimit;
        settings.mLimitsMax = maxLimit;
        settings.mMaxFrictionForce = (std::isfinite(desc.MaxFrictionForce) && desc.MaxFrictionForce >= 0.0f) ? desc.MaxFrictionForce : 0.0f;

        JPH::Ref<JPH::TwoBodyConstraint> constraint;
        BodyID bodyA, bodyB;
        if (!BuildAndAddTwoBodyConstraint(*this, m_PhysicsSystem, desc.BodyA, desc.BodyB,
            [&](JPH::Body& b1, JPH::Body& b2) { return settings.Create(b1, b2); },
            constraint, bodyA, bodyB)) {
            return {};
        }
        auto* slider = static_cast<JPH::SliderConstraint*>(constraint.GetPtr());
        ConfigureSliderMotorSettings(slider, desc.MotorEnabled, desc.MotorPositionMode, desc.TargetVelocity,
            desc.TargetPosition, desc.SpringFrequency, desc.SpringDamping, desc.MaxMotorForce, minLimit, maxLimit);
        return StoreConstraintSlot(constraint.GetPtr(), PhysicsConstraintKind::Slider, bodyA, bodyB, desc.CollideConnected);
    }

    PhysicsConstraintHandle PhysicsScene::CreateDistanceConstraint(const DistanceConstraintDesc& desc) {
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0 || m_IsStepping.load(std::memory_order_acquire) || !m_ConstraintStorage) {
            return {};
        }
        const glm::vec3 p1 = SafeFiniteOrDefault(desc.WorldAnchorA, glm::vec3(0.0f));
        const glm::vec3 p2 = SafeFiniteOrDefault(desc.WorldAnchorB, glm::vec3(0.0f));
        const f32 initialDist = glm::length(p2 - p1);
        f32 minDist = (std::isfinite(desc.MinDistance) && desc.MinDistance >= 0.0f) ? desc.MinDistance : initialDist;
        f32 maxDist = (std::isfinite(desc.MaxDistance) && desc.MaxDistance >= 0.0f) ? desc.MaxDistance : initialDist;
        if (maxDist < minDist) maxDist = minDist;

        JPH::DistanceConstraintSettings settings;
        settings.mSpace = JPH::EConstraintSpace::WorldSpace;
        settings.mPoint1 = ToJoltRVec3(p1);
        settings.mPoint2 = ToJoltRVec3(p2);
        settings.mMinDistance = minDist;
        settings.mMaxDistance = maxDist;
        if (std::isfinite(desc.SpringFrequency) && desc.SpringFrequency > 0.0f) {
            settings.mLimitsSpringSettings = JPH::SpringSettings(
                JPH::ESpringMode::FrequencyAndDamping,
                desc.SpringFrequency,
                (std::isfinite(desc.SpringDamping) && desc.SpringDamping >= 0.0f) ? desc.SpringDamping : 0.0f);
        } else {
            settings.mLimitsSpringSettings.mFrequency = 0.0f;
        }

        JPH::Ref<JPH::TwoBodyConstraint> constraint;
        BodyID bodyA, bodyB;
        if (!BuildAndAddTwoBodyConstraint(*this, m_PhysicsSystem, desc.BodyA, desc.BodyB,
            [&](JPH::Body& b1, JPH::Body& b2) { return settings.Create(b1, b2); },
            constraint, bodyA, bodyB)) {
            return {};
        }
        return StoreConstraintSlot(constraint.GetPtr(), PhysicsConstraintKind::Distance, bodyA, bodyB, desc.CollideConnected);
    }

    PhysicsConstraintHandle PhysicsScene::CreateConeTwistConstraint(const ConeTwistConstraintDesc& desc) {
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0 || m_IsStepping.load(std::memory_order_acquire) || !m_ConstraintStorage) {
            return {};
        }
        glm::vec3 twistA, planeA, twistB, planeB;
        OrthonormalizeAxes(desc.WorldTwistAxisA, desc.WorldPlaneAxisA, glm::vec3(0, -1, 0), glm::vec3(1, 0, 0), twistA, planeA);
        OrthonormalizeAxes(desc.WorldTwistAxisB, desc.WorldPlaneAxisB, glm::vec3(0, -1, 0), glm::vec3(1, 0, 0), twistB, planeB);

        constexpr f32 kPi = 3.14159265359f;
        const f32 twistMin = std::clamp(std::isfinite(desc.TwistMinRad) ? desc.TwistMinRad : -kPi * 0.25f, -kPi, kPi);
        const f32 twistMax = std::clamp(std::isfinite(desc.TwistMaxRad) ? desc.TwistMaxRad : kPi * 0.25f, twistMin, kPi);

        JPH::SwingTwistConstraintSettings settings;
        settings.mSpace = JPH::EConstraintSpace::WorldSpace;
        settings.mPosition1 = ToJoltRVec3(SafeFiniteOrDefault(desc.WorldAnchorA, glm::vec3(0.0f)));
        settings.mTwistAxis1 = ToJolt(twistA);
        settings.mPlaneAxis1 = ToJolt(planeA);
        settings.mPosition2 = ToJoltRVec3(SafeFiniteOrDefault(desc.WorldAnchorB, glm::vec3(0.0f)));
        settings.mTwistAxis2 = ToJolt(twistB);
        settings.mPlaneAxis2 = ToJolt(planeB);
        settings.mNormalHalfConeAngle = std::clamp(std::isfinite(desc.HalfConeAngleRad) ? desc.HalfConeAngleRad : kPi * 0.25f, 0.0f, kPi);
        settings.mPlaneHalfConeAngle = std::clamp(std::isfinite(desc.PlaneHalfConeAngleRad) ? desc.PlaneHalfConeAngleRad : kPi * 0.25f, 0.0f, kPi);
        settings.mTwistMinAngle = twistMin;
        settings.mTwistMaxAngle = twistMax;
        settings.mMaxFrictionTorque = (std::isfinite(desc.MaxFrictionTorque) && desc.MaxFrictionTorque >= 0.0f) ? desc.MaxFrictionTorque : 0.0f;

        JPH::Ref<JPH::TwoBodyConstraint> constraint;
        BodyID bodyA, bodyB;
        if (!BuildAndAddTwoBodyConstraint(*this, m_PhysicsSystem, desc.BodyA, desc.BodyB,
            [&](JPH::Body& b1, JPH::Body& b2) { return settings.Create(b1, b2); },
            constraint, bodyA, bodyB)) {
            return {};
        }
        return StoreConstraintSlot(constraint.GetPtr(), PhysicsConstraintKind::ConeTwist, bodyA, bodyB, desc.CollideConnected);
    }

    PhysicsConstraintHandle PhysicsScene::CreateSixDOFConstraint(const SixDOFConstraintDesc& desc) {
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0 || m_IsStepping.load(std::memory_order_acquire) || !m_ConstraintStorage) {
            return {};
        }
        glm::vec3 x1, y1, x2, y2;
        OrthonormalizeAxes(desc.WorldAxisX1, desc.WorldAxisY1, glm::vec3(1, 0, 0), glm::vec3(0, 1, 0), x1, y1);
        OrthonormalizeAxes(desc.WorldAxisX2, desc.WorldAxisY2, glm::vec3(1, 0, 0), glm::vec3(0, 1, 0), x2, y2);

        JPH::SixDOFConstraintSettings settings;
        settings.mSpace = JPH::EConstraintSpace::WorldSpace;
        settings.mPosition1 = ToJoltRVec3(SafeFiniteOrDefault(desc.WorldAnchorA, glm::vec3(0.0f)));
        settings.mAxisX1 = ToJolt(x1);
        settings.mAxisY1 = ToJolt(y1);
        settings.mPosition2 = ToJoltRVec3(SafeFiniteOrDefault(desc.WorldAnchorB, glm::vec3(0.0f)));
        settings.mAxisX2 = ToJolt(x2);
        settings.mAxisY2 = ToJolt(y2);

        constexpr f32 kPi = 3.14159265359f;
        for (int a = 0; a < 3; ++a) {
            const auto axis = static_cast<JPH::SixDOFConstraintSettings::EAxis>(JPH::SixDOFConstraintSettings::TranslationX + a);
            if (desc.LinearMotion[a] == 0) {
                settings.MakeFixedAxis(axis);
            } else if (desc.LinearMotion[a] == 1) {
                const f32 lo = std::isfinite(desc.LinearLimitMin[a]) ? desc.LinearLimitMin[a] : 0.0f;
                const f32 hi = std::max(lo, std::isfinite(desc.LinearLimitMax[a]) ? desc.LinearLimitMax[a] : 0.0f);
                settings.SetLimitedAxis(axis, lo, hi);
            } else {
                settings.MakeFreeAxis(axis);
            }
        }
        for (int a = 0; a < 3; ++a) {
            const auto axis = static_cast<JPH::SixDOFConstraintSettings::EAxis>(JPH::SixDOFConstraintSettings::RotationX + a);
            if (desc.AngularMotion[a] == 0) {
                settings.MakeFixedAxis(axis);
            } else if (desc.AngularMotion[a] == 1) {
                const f32 lo = std::clamp(std::isfinite(desc.AngularLimitMinRad[a]) ? desc.AngularLimitMinRad[a] : 0.0f, -kPi, kPi);
                const f32 hi = std::clamp(std::isfinite(desc.AngularLimitMaxRad[a]) ? desc.AngularLimitMaxRad[a] : 0.0f, lo, kPi);
                settings.SetLimitedAxis(axis, lo, hi);
            } else {
                settings.MakeFreeAxis(axis);
            }
        }

        JPH::Ref<JPH::TwoBodyConstraint> constraint;
        BodyID bodyA, bodyB;
        if (!BuildAndAddTwoBodyConstraint(*this, m_PhysicsSystem, desc.BodyA, desc.BodyB,
            [&](JPH::Body& b1, JPH::Body& b2) { return settings.Create(b1, b2); },
            constraint, bodyA, bodyB)) {
            return {};
        }
        return StoreConstraintSlot(constraint.GetPtr(), PhysicsConstraintKind::SixDOF, bodyA, bodyB, desc.CollideConnected);
    }

    bool PhysicsScene::IsConstraintValid(PhysicsConstraintHandle handle) const {
        if (!m_ConstraintStorage || !handle.IsValid()) return false;
        if (handle.Index >= m_ConstraintStorage->Slots.size()) return false;
        const auto& slot = m_ConstraintStorage->Slots[handle.Index];
        return slot.Active && slot.Generation == handle.Generation && slot.Constraint != nullptr;
    }

    bool PhysicsScene::DestroyConstraint(PhysicsConstraintHandle handle) {
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0 || m_IsStepping.load(std::memory_order_acquire)) {
            return false;
        }
        if (!IsConstraintValid(handle)) return false;
        auto& slot = m_ConstraintStorage->Slots[handle.Index];
        const bool needsGroupRefresh = !slot.CollideConnected && !slot.BodyB.IsInvalid();
        if (slot.Constraint) {
            m_PhysicsSystem.RemoveConstraint(slot.Constraint.GetPtr());
        }
        slot.Constraint = nullptr;
        slot.BodyA = BodyID();
        slot.BodyB = BodyID();
        slot.Active = false;
        ++slot.Generation;
        if (slot.Generation == 0) ++slot.Generation;
        m_ConstraintStorage->FreeIndices.push_back(handle.Index);
        if (needsGroupRefresh) {
            RefreshConstraintCollisionGroups();
        }
        return true;
    }

    bool PhysicsScene::SetHingeConstraintMotor(PhysicsConstraintHandle handle,
                                               u8 motorMode,
                                               f32 targetVelocityRadPerSec,
                                               f32 targetAngleRad,
                                               f32 springFrequency,
                                               f32 springDamping,
                                               f32 maxMotorTorque) {
        if (!IsConstraintValid(handle)) return false;
        auto& slot = m_ConstraintStorage->Slots[handle.Index];
        if (slot.Kind != PhysicsConstraintKind::Hinge || !slot.Constraint) return false;
        auto* hinge = static_cast<JPH::HingeConstraint*>(slot.Constraint.GetPtr());
        ConfigureHingeMotorSettings(hinge, motorMode, targetVelocityRadPerSec, targetAngleRad,
            springFrequency, springDamping, maxMotorTorque, hinge->GetLimitsMin(), hinge->GetLimitsMax());
        if (motorMode != 0) {
            auto& bi = m_PhysicsSystem.GetBodyInterface();
            if (!slot.BodyA.IsInvalid() && IsBodyAlive(slot.BodyA) && bi.GetMotionType(slot.BodyA) != JPH::EMotionType::Static) bi.ActivateBody(slot.BodyA);
            if (!slot.BodyB.IsInvalid() && IsBodyAlive(slot.BodyB) && bi.GetMotionType(slot.BodyB) != JPH::EMotionType::Static) bi.ActivateBody(slot.BodyB);
        }
        return true;
    }

    bool PhysicsScene::SetSliderConstraintMotor(PhysicsConstraintHandle handle,
                                                bool enabled,
                                                bool positionMode,
                                                f32 targetVelocity,
                                                f32 targetPosition,
                                                f32 springFrequency,
                                                f32 springDamping,
                                                f32 maxMotorForce) {
        if (!IsConstraintValid(handle)) return false;
        auto& slot = m_ConstraintStorage->Slots[handle.Index];
        if (slot.Kind != PhysicsConstraintKind::Slider || !slot.Constraint) return false;
        auto* slider = static_cast<JPH::SliderConstraint*>(slot.Constraint.GetPtr());
        ConfigureSliderMotorSettings(slider, enabled, positionMode, targetVelocity, targetPosition,
            springFrequency, springDamping, maxMotorForce, slider->GetLimitsMin(), slider->GetLimitsMax());
        if (enabled) {
            auto& bi = m_PhysicsSystem.GetBodyInterface();
            if (!slot.BodyA.IsInvalid() && IsBodyAlive(slot.BodyA) && bi.GetMotionType(slot.BodyA) != JPH::EMotionType::Static) bi.ActivateBody(slot.BodyA);
            if (!slot.BodyB.IsInvalid() && IsBodyAlive(slot.BodyB) && bi.GetMotionType(slot.BodyB) != JPH::EMotionType::Static) bi.ActivateBody(slot.BodyB);
        }
        return true;
    }

    ConstraintImpulseInfo PhysicsScene::GetConstraintImpulse(PhysicsConstraintHandle handle, f32 fixedDt) const {
        ConstraintImpulseInfo info;
        if (!IsConstraintValid(handle)) return info;
        const auto& slot = m_ConstraintStorage->Slots[handle.Index];
        if (!slot.Constraint) return info;

        f32 linImp = 0.0f;
        f32 angImp = 0.0f;
        switch (slot.Kind) {
            case PhysicsConstraintKind::Fixed: {
                const auto* c = static_cast<const JPH::FixedConstraint*>(slot.Constraint.GetPtr());
                linImp = c->GetTotalLambdaPosition().Length();
                angImp = c->GetTotalLambdaRotation().Length();
                break;
            }
            case PhysicsConstraintKind::Hinge: {
                const auto* c = static_cast<const JPH::HingeConstraint*>(slot.Constraint.GetPtr());
                linImp = c->GetTotalLambdaPosition().Length();
                const auto rot = c->GetTotalLambdaRotation();
                const f32 lim = c->GetTotalLambdaRotationLimits();
                const f32 mot = c->GetTotalLambdaMotor();
                angImp = std::sqrt(rot.LengthSq() + lim * lim + mot * mot);
                break;
            }
            case PhysicsConstraintKind::Slider: {
                const auto* c = static_cast<const JPH::SliderConstraint*>(slot.Constraint.GetPtr());
                const auto pos = c->GetTotalLambdaPosition();
                const f32 lim = c->GetTotalLambdaPositionLimits();
                const f32 mot = c->GetTotalLambdaMotor();
                linImp = std::sqrt(pos.LengthSq() + lim * lim + mot * mot);
                angImp = c->GetTotalLambdaRotation().Length();
                break;
            }
            case PhysicsConstraintKind::Distance: {
                const auto* c = static_cast<const JPH::DistanceConstraint*>(slot.Constraint.GetPtr());
                linImp = std::abs(c->GetTotalLambdaPosition());
                angImp = 0.0f;
                break;
            }
            case PhysicsConstraintKind::ConeTwist: {
                const auto* c = static_cast<const JPH::SwingTwistConstraint*>(slot.Constraint.GetPtr());
                linImp = c->GetTotalLambdaPosition().Length();
                const f32 tw = c->GetTotalLambdaTwist();
                const f32 sy = c->GetTotalLambdaSwingY();
                const f32 sz = c->GetTotalLambdaSwingZ();
                const f32 motSq = c->GetTotalLambdaMotor().LengthSq();
                angImp = std::sqrt(tw * tw + sy * sy + sz * sz + motSq);
                break;
            }
            case PhysicsConstraintKind::SixDOF: {
                const auto* c = static_cast<const JPH::SixDOFConstraint*>(slot.Constraint.GetPtr());
                linImp = c->GetTotalLambdaPosition().Length() + c->GetTotalLambdaMotorTranslation().Length();
                angImp = c->GetTotalLambdaRotation().Length() + c->GetTotalLambdaMotorRotation().Length();
                break;
            }
        }

        const f32 invDt = (std::isfinite(fixedDt) && fixedDt > 1e-6f) ? (1.0f / fixedDt) : 60.0f;
        info.Valid = true;
        info.LinearImpulseNs = linImp;
        info.AngularImpulseNms = angImp;
        info.LinearForceN = linImp * invDt;
        info.AngularTorqueNm = angImp * invDt;
        return info;
    }

    void PhysicsScene::AddStepListener(JPH::PhysicsStepListener *listener) {
        if (listener) {
            m_PhysicsSystem.AddStepListener(listener);
        }
    }

    void PhysicsScene::RemoveStepListener(JPH::PhysicsStepListener *listener) {
        if (listener) {
            m_PhysicsSystem.RemoveStepListener(listener);
        }
    }

    namespace {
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
            const GameLayerMaskFilter layerFilter(filter.LayerMask);
            const QueryBodyFilter bodyFilter(filter);
            const QueryShapeFilter shapeFilter(filter.TriggerMode);
            system.GetNarrowPhaseQuery().CastShape(
                shapeCast, settings, baseOffset, collector, {}, layerFilter, bodyFilter, shapeFilter);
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
            const GameLayerMaskFilter layerFilter(filter.LayerMask);
            const QueryBodyFilter bodyFilter(filter);
            const QueryShapeFilter shapeFilter(filter.TriggerMode);

            system.GetNarrowPhaseQuery().CollideShape(
                shape, JPH::Vec3::sReplicate(1.0f), transform, settings, baseOffset,
                collector, {}, layerFilter, bodyFilter, shapeFilter);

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

    bool PhysicsScene::CastRay(const glm::vec3 &origin,
                               const glm::vec3 &direction,
                               f32 maxDistance,
                               RayCastHit &outHit,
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
        const GameLayerMaskFilter layerFilter(filter.LayerMask);
        const QueryBodyFilter bodyFilter(filter);
        const QueryShapeFilter shapeFilter(filter.TriggerMode);

        m_PhysicsSystem.GetNarrowPhaseQuery().CastRay(
            ray, raySettings, collector, {}, layerFilter, bodyFilter, shapeFilter);
        if (!collector.HadHit()) return false;
        outHit = BuildRayHitFromJolt(m_PhysicsSystem, ray, origin, normDir, maxDistance, collector.mHit);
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
        const GameLayerMaskFilter layerFilter(filter.LayerMask);
        const QueryBodyFilter bodyFilter(filter);
        const QueryShapeFilter shapeFilter(filter.TriggerMode);

        m_PhysicsSystem.GetNarrowPhaseQuery().CastRay(
            ray, raySettings, collector, {}, layerFilter, bodyFilter, shapeFilter);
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
        const GameLayerMaskFilter layerFilter(filter.LayerMask);
        const QueryBodyFilter bodyFilter(filter);
        const QueryShapeFilter shapeFilter(filter.TriggerMode);

        m_PhysicsSystem.GetNarrowPhaseQuery().CastRay(
            ray, raySettings, collector, {}, layerFilter, bodyFilter, shapeFilter);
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
        const GameLayerMaskFilter layerFilter(filter.LayerMask);
        const QueryBodyFilter bodyFilter(filter);
        const QueryShapeFilter shapeFilter(filter.TriggerMode);

        m_PhysicsSystem.GetNarrowPhaseQuery().CollidePoint(
            ToJoltRVec3(point), collector, {}, layerFilter, bodyFilter, shapeFilter);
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
        const GameLayerMaskFilter layerFilter(filter.LayerMask);
        const QueryBodyFilter bodyFilter(filter);
        const QueryShapeFilter shapeFilter(filter.TriggerMode);

        m_PhysicsSystem.GetNarrowPhaseQuery().CollideShape(
            &probe, JPH::Vec3::sReplicate(1.0f), transform, settings, baseOffset,
            collector, {}, layerFilter, bodyFilter, shapeFilter);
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

    namespace {
        JPH::PhysicsMaterialList BuildStaticSurfaceMaterialList(std::span<const u32> surfaceTagIds,
                                                                f32 friction,
                                                                f32 restitution) {
            JPH::PhysicsMaterialList list;
            const size_t count = std::max<size_t>(1u, std::min<size_t>(255u, surfaceTagIds.size()));
            list.reserve(count);
            for (size_t i = 0; i < count; ++i) {
                const u32 tagId = (i < surfaceTagIds.size()) ? surfaceTagIds[i] : 0u;
                std::string resolvedTag = (tagId != 0u) ? SurfaceTagRegistry::Get().Resolve(tagId) : "Default";
                if (resolvedTag.empty()) resolvedTag = "Default";
                PhysicsMaterial mat{};
                mat.Name = resolvedTag;
                mat.SurfaceTag = resolvedTag;
                mat.Friction = std::max(0.0f, std::isfinite(friction) ? friction : 0.6f);
                mat.Restitution = std::clamp(std::isfinite(restitution) ? restitution : 0.0f, 0.0f, 1.0f);
                mat.Density = 1000.0f;
                list.emplace_back(new JoltDetail::KiteJoltMaterial(mat, 0u, tagId, false));
            }
            return list;
        }

        bool HasAnyHeightFieldHole(const StaticHeightFieldBodyDesc& desc) {
            if (desc.SampleCount < 2u || desc.HoleMask.empty()) return false;
            const size_t quadCount = static_cast<size_t>(desc.SampleCount - 1u) * (desc.SampleCount - 1u);
            const size_t checkCount = std::min(desc.HoleMask.size(), quadCount);
            for (size_t i = 0; i < checkCount; ++i) {
                if (desc.HoleMask[i] != 0u) return true;
            }
            return false;
        }

        JPH::ShapeRefC BuildStaticHeightFieldOrHoleShape(const StaticHeightFieldBodyDesc& desc, bool& outAllHoles) {
            outAllHoles = false;
            if (desc.SampleCount < 2u || desc.Heights.size() < static_cast<size_t>(desc.SampleCount) * desc.SampleCount) {
                return nullptr;
            }
            if (!IsFiniteVec3Local(desc.Scale) || desc.Scale.x <= 1e-4f || desc.Scale.y <= 1e-4f || desc.Scale.z <= 1e-4f) {
                return nullptr;
            }

            const JPH::PhysicsMaterialList materials = BuildStaticSurfaceMaterialList(
                desc.SurfaceTagIds, desc.Friction, desc.Restitution);
            const u32 n = desc.SampleCount;
            const u32 quads = n - 1u;
            const f32 activeEdgeCos = std::clamp(
                std::isfinite(desc.ActiveEdgeCosThreshold) ? desc.ActiveEdgeCosThreshold : 0.9659258f,
                0.0f,
                0.9999f);

            if (!HasAnyHeightFieldHole(desc)) {
                JPH::HeightFieldShapeSettings settings;
                settings.mOffset = JPH::Vec3(0.0f, 0.0f, 0.0f);
                settings.mScale = JPH::Vec3(desc.Scale.x, desc.Scale.y, desc.Scale.z);
                settings.mSampleCount = n;
                settings.mBlockSize = 2u;
                settings.mBitsPerSample = 8u;
                settings.mMinHeightValue = std::isfinite(desc.MinHeight) ? desc.MinHeight : -1000.0f;
                settings.mMaxHeightValue = (std::isfinite(desc.MaxHeight) && desc.MaxHeight > settings.mMinHeightValue)
                    ? desc.MaxHeight
                    : (settings.mMinHeightValue + 1.0f);
                settings.mMaterialsCapacity = static_cast<JPH::uint32>(std::max<size_t>(8u, materials.size()));
                settings.mActiveEdgeCosThresholdAngle = activeEdgeCos;
                settings.mMaterials = materials;
                settings.mHeightSamples.resize(static_cast<size_t>(n) * n);
                for (size_t i = 0; i < static_cast<size_t>(n) * n; ++i) {
                    const float h = desc.Heights[i];
                    settings.mHeightSamples[i] = std::isfinite(h) ? h : JPH::HeightFieldShapeConstants::cNoCollisionValue;
                }
                if (materials.size() > 1u || !desc.MaterialIndices.empty()) {
                    settings.mMaterialIndices.resize(static_cast<size_t>(quads) * quads, 0u);
                    const size_t copyCount = std::min(desc.MaterialIndices.size(), settings.mMaterialIndices.size());
                    for (size_t i = 0; i < copyCount; ++i) {
                        settings.mMaterialIndices[i] = (desc.MaterialIndices[i] < materials.size()) ? desc.MaterialIndices[i] : 0u;
                    }
                }
                const JPH::ShapeSettings::ShapeResult res = settings.Create();
                if (res.HasError() || !res.IsValid()) {
                    KITE_CORE_ERROR("PhysicsScene: HeightFieldShapeSettings::Create failed: {0}", res.GetError().c_str());
                    return nullptr;
                }
                return res.Get();
            }

            // Hole fallback: build an exact per-quad MeshShape omitting holed quads while preserving CCW +Y-up winding.
            JPH::VertexList joltVerts;
            joltVerts.reserve(static_cast<size_t>(n) * n);
            for (u32 z = 0; z < n; ++z) {
                for (u32 x = 0; x < n; ++x) {
                    const float rawH = desc.Heights[static_cast<size_t>(z) * n + x];
                    const float safeH = std::isfinite(rawH) ? rawH : 0.0f;
                    joltVerts.emplace_back(
                        static_cast<float>(x) * desc.Scale.x,
                        safeH * desc.Scale.y,
                        static_cast<float>(z) * desc.Scale.z);
                }
            }
            JPH::IndexedTriangleList joltTris;
            joltTris.reserve(static_cast<size_t>(quads) * quads * 2u);
            for (u32 qz = 0; qz < quads; ++qz) {
                for (u32 qx = 0; qx < quads; ++qx) {
                    const size_t qIdx = static_cast<size_t>(qz) * quads + qx;
                    if (qIdx < desc.HoleMask.size() && desc.HoleMask[qIdx] != 0u) {
                        continue;
                    }
                    const u32 i00 = qz * n + qx;
                    const u32 i10 = i00 + 1u;
                    const u32 i01 = i00 + n;
                    const u32 i11 = i01 + 1u;
                    u32 matIdx = 0u;
                    if (qIdx < desc.MaterialIndices.size() && desc.MaterialIndices[qIdx] < materials.size()) {
                        matIdx = desc.MaterialIndices[qIdx];
                    }
                    joltTris.emplace_back(i00, i01, i11, matIdx);
                    joltTris.emplace_back(i00, i11, i10, matIdx);
                }
            }
            if (joltTris.empty()) {
                outAllHoles = true;
                return nullptr;
            }
            JPH::MeshShapeSettings meshSettings(std::move(joltVerts), std::move(joltTris), materials);
            meshSettings.mActiveEdgeCosThresholdAngle = activeEdgeCos;
            const JPH::ShapeSettings::ShapeResult res = meshSettings.Create();
            if (res.HasError() || !res.IsValid()) {
                KITE_CORE_ERROR("PhysicsScene: HeightField hole fallback MeshShape failed: {0}", res.GetError().c_str());
                return nullptr;
            }
            return res.Get();
        }
    } // namespace

    PhysicsBodyHandle PhysicsScene::CreateStaticHeightFieldBody(const StaticHeightFieldBodyDesc& desc) {
        if (!IsFiniteVec3Local(desc.Position)) {
            return PhysicsBodyHandle{};
        }
        bool allHoles = false;
        const JPH::ShapeRefC shape = BuildStaticHeightFieldOrHoleShape(desc, allHoles);
        if (!shape) {
            return PhysicsBodyHandle{};
        }
        const BodyID id = CreateBodyFromShape(
            m_PhysicsSystem,
            shape.GetPtr(),
            desc.Position,
            glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
            false,
            false,
            desc.Friction,
            desc.Restitution,
            true,
            0.0f,
            false,
            0.05f,
            0.05f,
            1.0f,
            CollisionDetectionMode::Discrete,
            DOF_All,
            glm::vec3(0.0f),
            500.0f,
            0.25f * 3.14159265359f * 60.0f,
            desc.LayerIndex,
            true,
            false,
            desc.UserData,
            "HeightField");
        return PhysicsBodyHandle{ id.GetIndexAndSequenceNumber() };
    }

    bool PhysicsScene::UpdateStaticHeightFieldRegion(PhysicsBodyHandle handle,
                                                     const StaticHeightFieldBodyDesc& desc,
                                                     u32 startX,
                                                     u32 startZ,
                                                     u32 sizeX,
                                                     u32 sizeZ) {
        if (handle.IsInvalid() || desc.SampleCount < 2u ||
            desc.Heights.size() < static_cast<size_t>(desc.SampleCount) * desc.SampleCount) {
            return false;
        }
        const BodyID jid(handle.Raw);
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(jid) && bi.GetShape(jid) == nullptr) {
            return false;
        }

        const bool hasHoles = HasAnyHeightFieldHole(desc);
        const JPH::ShapeRefC currentShape = bi.GetShape(jid);
        if (!hasHoles && currentShape && currentShape->GetSubType() == JPH::EShapeSubType::HeightField &&
            sizeX > 0u && sizeZ > 0u && m_TempAllocator) {
            const auto* hf = static_cast<const JPH::HeightFieldShape*>(currentShape.GetPtr());
            const u32 hfSamples = hf->GetSampleCount();
            const u32 blockSize = std::max(1u, static_cast<u32>(hf->GetBlockSize()));
            if (hfSamples >= desc.SampleCount && startX < desc.SampleCount && startZ < desc.SampleCount) {
                const u32 clEndX = std::min(desc.SampleCount, startX + sizeX);
                const u32 clEndZ = std::min(desc.SampleCount, startZ + sizeZ);
                const u32 alignedX = (startX / blockSize) * blockSize;
                const u32 alignedZ = (startZ / blockSize) * blockSize;
                const u32 alignedEndX = std::min(hfSamples, ((clEndX + blockSize - 1u) / blockSize) * blockSize);
                const u32 alignedEndZ = std::min(hfSamples, ((clEndZ + blockSize - 1u) / blockSize) * blockSize);
                const u32 alignedW = alignedEndX - alignedX;
                const u32 alignedH = alignedEndZ - alignedZ;
                if (alignedW > 0u && alignedH > 0u) {
                    std::vector<float> patch(static_cast<size_t>(alignedW) * alignedH,
                                             JPH::HeightFieldShapeConstants::cNoCollisionValue);
                    for (u32 z = 0; z < alignedH; ++z) {
                        const u32 srcZ = alignedZ + z;
                        if (srcZ >= desc.SampleCount) continue;
                        for (u32 x = 0; x < alignedW; ++x) {
                            const u32 srcX = alignedX + x;
                            if (srcX >= desc.SampleCount) continue;
                            const float h = desc.Heights[static_cast<size_t>(srcZ) * desc.SampleCount + srcX];
                            if (std::isfinite(h)) {
                                patch[static_cast<size_t>(z) * alignedW + x] = h;
                            }
                        }
                    }

                    JPH::Ref<JPH::HeightFieldShape> cloned = hf->Clone();
                    const f32 activeEdgeCos = std::clamp(
                        std::isfinite(desc.ActiveEdgeCosThreshold) ? desc.ActiveEdgeCosThreshold : 0.9659258f,
                        0.0f, 0.9999f);
                    cloned->SetHeights(
                        alignedX, alignedZ, alignedW, alignedH,
                        patch.data(), static_cast<intptr_t>(alignedW),
                        *m_TempAllocator, activeEdgeCos);

                    if (!desc.MaterialIndices.empty() && hfSamples >= 2u) {
                        const u32 hfQuads = hfSamples - 1u;
                        const u32 srcQuads = desc.SampleCount - 1u;
                        const u32 matX = std::min(alignedX, hfQuads - 1u);
                        const u32 matZ = std::min(alignedZ, hfQuads - 1u);
                        const u32 matW = std::min(alignedW, hfQuads - matX);
                        const u32 matH = std::min(alignedH, hfQuads - matZ);
                        if (matW > 0u && matH > 0u) {
                            const JPH::PhysicsMaterialList mats = BuildStaticSurfaceMaterialList(
                                desc.SurfaceTagIds, desc.Friction, desc.Restitution);
                            std::vector<JPH::uint8> matPatch(static_cast<size_t>(matW) * matH, 0u);
                            for (u32 z = 0; z < matH; ++z) {
                                const u32 qz = matZ + z;
                                if (qz >= srcQuads) continue;
                                for (u32 x = 0; x < matW; ++x) {
                                    const u32 qx = matX + x;
                                    if (qx >= srcQuads) continue;
                                    const size_t qIdx = static_cast<size_t>(qz) * srcQuads + qx;
                                    if (qIdx < desc.MaterialIndices.size() && desc.MaterialIndices[qIdx] < mats.size()) {
                                        matPatch[static_cast<size_t>(z) * matW + x] = desc.MaterialIndices[qIdx];
                                    }
                                }
                            }
                            cloned->SetMaterials(
                                matX, matZ, matW, matH,
                                matPatch.data(), static_cast<intptr_t>(matW),
                                &mats, *m_TempAllocator);
                        }
                    }

                    bi.SetShape(jid, cloned.GetPtr(), true, JPH::EActivation::DontActivate);
                    if (!bi.IsAdded(jid)) {
                        bi.AddBody(jid, JPH::EActivation::DontActivate);
                    }
                    return true;
                }
            }
        }

        bool allHoles = false;
        const JPH::ShapeRefC rebuilt = BuildStaticHeightFieldOrHoleShape(desc, allHoles);
        if (!rebuilt) {
            if (allHoles) {
                if (bi.IsAdded(jid)) {
                    bi.RemoveBody(jid);
                }
                return true;
            }
            return false;
        }
        bi.SetShape(jid, rebuilt.GetPtr(), true, JPH::EActivation::DontActivate);
        if (!bi.IsAdded(jid)) {
            bi.AddBody(jid, JPH::EActivation::DontActivate);
        }
        return true;
    }

    PhysicsBodyHandle PhysicsScene::CreateStaticMeshBody(const StaticMeshBodyDesc& desc) {
        if (!IsFiniteVec3Local(desc.Position) ||
            !std::isfinite(desc.Rotation.w) || !std::isfinite(desc.Rotation.x) ||
            !std::isfinite(desc.Rotation.y) || !std::isfinite(desc.Rotation.z) ||
            glm::dot(desc.Rotation, desc.Rotation) <= 1e-12f ||
            desc.Vertices.empty() || desc.Indices.size() < 3u) {
            return PhysicsBodyHandle{};
        }

        std::vector<u32> uniqueTagIds;
        std::unordered_map<u32, u32> tagToMatIndex;
        auto resolveMatIndex = [&](u32 tagId) -> u32 {
            if (const auto it = tagToMatIndex.find(tagId); it != tagToMatIndex.end()) {
                return it->second;
            }
            if (uniqueTagIds.size() >= 255u) {
                return 0u;
            }
            const u32 idx = static_cast<u32>(uniqueTagIds.size());
            uniqueTagIds.push_back(tagId);
            tagToMatIndex.emplace(tagId, idx);
            return idx;
        };
        if (desc.PerTriangleSurfaceTagIds.empty()) {
            resolveMatIndex(0u);
        }

        JPH::VertexList joltVerts;
        joltVerts.reserve(desc.Vertices.size());
        std::vector<bool> validVert(desc.Vertices.size(), false);
        for (size_t i = 0; i < desc.Vertices.size(); ++i) {
            const glm::vec3& v = desc.Vertices[i];
            if (IsFiniteVec3Local(v)) {
                joltVerts.emplace_back(v.x, v.y, v.z);
                validVert[i] = true;
            } else {
                joltVerts.emplace_back(0.0f, 0.0f, 0.0f);
            }
        }

        JPH::IndexedTriangleList joltTris;
        joltTris.reserve(desc.Indices.size() / 3u);
        const size_t triCount = desc.Indices.size() / 3u;
        for (size_t t = 0; t < triCount; ++t) {
            const u32 i0 = desc.Indices[t * 3u];
            const u32 i1 = desc.Indices[t * 3u + 1u];
            const u32 i2 = desc.Indices[t * 3u + 2u];
            if (i0 >= desc.Vertices.size() || i1 >= desc.Vertices.size() || i2 >= desc.Vertices.size()) continue;
            if (!validVert[i0] || !validVert[i1] || !validVert[i2]) continue;
            if (i0 == i1 || i1 == i2 || i0 == i2) continue;
            const glm::vec3 e1 = desc.Vertices[i1] - desc.Vertices[i0];
            const glm::vec3 e2 = desc.Vertices[i2] - desc.Vertices[i0];
            if (glm::length(glm::cross(e1, e2)) <= 1e-8f) continue;
            const u32 tagId = (t < desc.PerTriangleSurfaceTagIds.size()) ? desc.PerTriangleSurfaceTagIds[t] : 0u;
            const u32 matIdx = resolveMatIndex(tagId);
            joltTris.emplace_back(i0, i1, i2, matIdx);
        }
        if (joltTris.empty()) {
            return PhysicsBodyHandle{};
        }

        const JPH::PhysicsMaterialList materials = BuildStaticSurfaceMaterialList(
            uniqueTagIds, desc.Friction, desc.Restitution);
        JPH::MeshShapeSettings settings(std::move(joltVerts), std::move(joltTris), materials);
        settings.mActiveEdgeCosThresholdAngle = std::clamp(
            std::isfinite(desc.ActiveEdgeCosThreshold) ? desc.ActiveEdgeCosThreshold : 0.9659258f,
            0.0f, 0.9999f);
        const JPH::ShapeSettings::ShapeResult res = settings.Create();
        if (res.HasError() || !res.IsValid()) {
            KITE_CORE_ERROR("PhysicsScene: CreateStaticMeshBody MeshShapeSettings::Create failed: {0}", res.GetError().c_str());
            return PhysicsBodyHandle{};
        }

        const BodyID id = CreateBodyFromShape(
            m_PhysicsSystem,
            res.Get().GetPtr(),
            desc.Position,
            desc.Rotation,
            false,
            false,
            desc.Friction,
            desc.Restitution,
            true,
            0.0f,
            false,
            0.05f,
            0.05f,
            1.0f,
            CollisionDetectionMode::Discrete,
            DOF_All,
            glm::vec3(0.0f),
            500.0f,
            0.25f * 3.14159265359f * 60.0f,
            desc.LayerIndex,
            true,
            desc.IsTrigger,
            desc.UserData,
            "StaticMesh");
        return PhysicsBodyHandle{ id.GetIndexAndSequenceNumber() };
    }

} // namespace Kite
