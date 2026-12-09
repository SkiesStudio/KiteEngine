#include "PhysicsSceneInternal.hpp"

#include <Jolt/Physics/StateRecorderImpl.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>

namespace Kite {
    using namespace PhysicsDetail;

    PhysicsScene::PhysicsScene(const PhysicsSettings& settings)
        : m_Settings(settings),
          m_ObjectLayerFilter(&m_LayerMatrix),
          m_ConstraintStorage(std::make_unique<ConstraintStorage>()),
          m_AsyncHeightFieldState(std::make_shared<AsyncHeightFieldPatchState>()) {

        if (!PhysicsEngine::IsInitialized()) {
            PhysicsEngine::Init();
        }

        const size_t initialTempBytes = (settings.TempAllocatorSizeMB > 0)
            ? static_cast<size_t>(settings.TempAllocatorSizeMB) * 1024ull * 1024ull
            : 1024ull;
        m_TempAllocator =
            std::make_unique<TrackedTempAllocator>(static_cast<JPH::uint>(initialTempBytes));

        m_JobSystem = std::make_unique<JobSystemEnkiTS>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers);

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
        if (m_AsyncHeightFieldState) {
            m_AsyncHeightFieldState->Alive.store(false, std::memory_order_release);
            std::unique_lock<std::mutex> lk(m_AsyncHeightFieldState->QueueMutex);
            m_AsyncHeightFieldState->DoneCv.wait(lk, [&]() {
                return m_AsyncHeightFieldState->InFlightCount.load(std::memory_order_acquire) == 0u;
            });
            m_AsyncHeightFieldState->ReadyPatches.clear();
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
            auto& bi = m_PhysicsSystem.GetBodyInterface();
            JPH::BodyIDVector addedIDs;
            addedIDs.reserve(bodyIDs.size());
            for (const auto& id : bodyIDs) {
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

        (void)PumpAsyncStaticHeightFieldPatches(0u);
        FlushBroadPhaseIfDirty();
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

        m_ContactCollector.PrepareForStep();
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
        OptimizeBroadPhase();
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

    void PhysicsScene::DrainContactEvents(std::vector<PhysicsContactEvent>& outEvents) {
        m_ContactCollector.DrainAndReconcile(m_PhysicsSystem, outEvents);
    }

    void PhysicsScene::SetContactValidateCallback(ContactValidateCallback callback) {
        m_ContactCollector.SetContactValidateCallback(std::move(callback));
    }

    void PhysicsScene::ClearContactValidateCallback() {
        m_ContactCollector.ClearContactValidateCallback();
    }

    JPH::ValidateResult PhysicsScene::ValidateContact(const PhysicsContactValidateQuery& query) const {
        return m_ContactCollector.ValidateContact(query);
    }

    void PhysicsScene::SetLayerCollisionMatrix(const LayerCollisionMatrix& matrix) {
        m_LayerMatrix = matrix;
        OptimizeBroadPhase();
    }

    void PhysicsScene::MarkBroadPhaseDirty() {
        m_BroadPhaseDirty.store(true, std::memory_order_release);
    }

    bool PhysicsScene::FlushBroadPhaseIfDirty() {
        if (!m_BroadPhaseDirty.exchange(false, std::memory_order_acq_rel)) {
            return false;
        }
        m_PhysicsSystem.OptimizeBroadPhase();
        m_BroadPhaseOptimizeCount.fetch_add(1u, std::memory_order_relaxed);
        return true;
    }

    void PhysicsScene::OptimizeBroadPhase() {
        m_BroadPhaseDirty.store(false, std::memory_order_release);
        m_PhysicsSystem.OptimizeBroadPhase();
        m_BroadPhaseOptimizeCount.fetch_add(1u, std::memory_order_relaxed);
    }

    u32 PhysicsScene::ApplyWindForcesBatch(std::span<const WindBodyForceEntry> entries,
                                           const std::function<glm::vec3(const glm::vec3&)>& sampleWindVelocityFn,
                                           f32 wakeForceThreshold,
                                           f32 maxWindDragForce) {
        if (entries.empty() || !sampleWindVelocityFn) {
            return 0u;
        }
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0 || m_IsStepping.load(std::memory_order_acquire)) {
            KITE_CORE_ERROR("PhysicsScene::ApplyWindForcesBatch rejected outside an owner-thread boundary or during Step");
            return 0u;
        }

        const f32 safeWakeThreshold = (std::isfinite(wakeForceThreshold) && wakeForceThreshold >= 0.0f) ? wakeForceThreshold : 0.5f;
        const f32 wakeThresholdSq = safeWakeThreshold * safeWakeThreshold;
        const f32 safeMaxForce = (std::isfinite(maxWindDragForce) && maxWindDragForce > 0.0f) ? maxWindDragForce : 1.0e5f;
        const f32 maxForceSq = safeMaxForce * safeMaxForce;

        m_WindPendingWakeScratch.clear();
        m_WindWakeIDsScratch.clear();

        u32 appliedCount = 0u;
        const auto& lockInterface = m_PhysicsSystem.GetBodyLockInterface();

        for (const WindBodyForceEntry& entry : entries) {
            if (entry.Body.IsInvalid() || !(entry.DragCoefficient > 0.0f) || !std::isfinite(entry.DragCoefficient)) {
                continue;
            }
            const BodyID bodyID(entry.Body.Raw);
            JPH::BodyLockWrite lock(lockInterface, bodyID);
            if (!lock.Succeeded()) {
                continue;
            }
            JPH::Body& body = lock.GetBody();
            if (!body.IsInBroadPhase() || !body.IsDynamic() || body.IsSensor()) {
                continue;
            }

            const glm::vec3 com = ToGlm(body.GetCenterOfMassPosition());
            if (!IsFiniteVec3Local(com)) {
                continue;
            }
            const glm::vec3 windVel = sampleWindVelocityFn(com);
            if (!IsFiniteVec3Local(windVel)) {
                continue;
            }
            const glm::vec3 bodyVel = ToGlm(body.GetLinearVelocity());
            glm::vec3 force = entry.DragCoefficient * (windVel - bodyVel);
            if (!IsFiniteVec3Local(force)) {
                continue;
            }
            const f32 forceMagSq = glm::dot(force, force);
            if (forceMagSq <= 1e-8f) {
                continue;
            }
            if (forceMagSq > maxForceSq) {
                force *= (safeMaxForce / std::sqrt(forceMagSq));
            }

            if (body.IsActive()) {
                body.AddForce(ToJolt(force));
                ++appliedCount;
            } else if (forceMagSq >= wakeThresholdSq) {
                m_WindPendingWakeScratch.push_back(PendingWindWake{ bodyID, force });
                m_WindWakeIDsScratch.push_back(bodyID);
            }
        }

        if (!m_WindPendingWakeScratch.empty()) {
            auto& bi = m_PhysicsSystem.GetBodyInterface();
            bi.ActivateBodies(m_WindWakeIDsScratch.data(), static_cast<int>(m_WindWakeIDsScratch.size()));
            for (const PendingWindWake& wake : m_WindPendingWakeScratch) {
                bi.AddForce(wake.Body, ToJolt(wake.Force));
                ++appliedCount;
            }
        }
        return appliedCount;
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

    void PhysicsScene::SetGravity(const glm::vec3& gravity) {
        m_Settings.Gravity = gravity;
        m_PhysicsSystem.SetGravity(JPH::Vec3(gravity.x, gravity.y, gravity.z));
    }

    glm::vec3 PhysicsScene::GetGravity() const {
        const JPH::Vec3 g = m_PhysicsSystem.GetGravity();
        return {g.GetX(), g.GetY(), g.GetZ()};
    }

    void PhysicsScene::AddStepListener(JPH::PhysicsStepListener* listener) {
        if (listener) {
            m_PhysicsSystem.AddStepListener(listener);
        }
    }

    void PhysicsScene::RemoveStepListener(JPH::PhysicsStepListener* listener) {
        if (listener) {
            m_PhysicsSystem.RemoveStepListener(listener);
        }
    }

} // namespace Kite
