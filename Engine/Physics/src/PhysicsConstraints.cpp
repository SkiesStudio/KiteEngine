#include "PhysicsSceneInternal.hpp"

#include <Jolt/Physics/Body/BodyLockMulti.h>
#include <Jolt/Physics/Constraints/Constraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/Constraints/SixDOFConstraint.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <unordered_map>

namespace Kite {
    using namespace PhysicsDetail;

    void PhysicsScene::AddConstraint(JPH::Constraint* constraint) {
        if (constraint) {
            m_PhysicsSystem.AddConstraint(constraint);
        }
    }

    void PhysicsScene::RemoveConstraint(JPH::Constraint* constraint) {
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

} // namespace Kite
