#include <Kite/CharacterController.hpp>
#include <Kite/Log.hpp>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <algorithm>
#include <cfloat>
#include <cmath>

namespace Kite {

    namespace {
        u64 ResolveCharacterOwnerKey(const CharacterController* owner, u64 userData) {
            return (userData != 0) ? userData : static_cast<u64>(reinterpret_cast<uintptr_t>(owner));
        }

        JPH::ShapeRefC BuildStandCapsuleShape(float halfHeight, float radius) {
            const float safeHalfHeight = std::max(0.01f, halfHeight);
            const float safeRadius = std::max(0.01f, radius);
            JPH::Ref<JPH::Shape> innerCapsule = new JPH::CapsuleShape(safeHalfHeight, safeRadius);
            JPH::Ref<JPH::RotatedTranslatedShapeSettings> standShape = new JPH::RotatedTranslatedShapeSettings(
                JPH::Vec3(0.0f, safeHalfHeight + safeRadius, 0.0f),
                JPH::Quat::sIdentity(),
                innerCapsule
            );
            JPH::Shape::ShapeResult shapeResult = standShape->Create();
            if (!shapeResult.IsValid()) {
                KITE_CORE_ERROR("Failed to create CharacterController capsule shape: {0}", shapeResult.GetError().c_str());
                return nullptr;
            }
            return shapeResult.Get();
        }

        class HeadroomBodyFilter final : public JPH::BodyFilter {
        public:
            explicit HeadroomBodyFilter(JPH::BodyID selfInnerBody)
                : m_SelfInnerBody(selfInnerBody) {}

            bool ShouldCollide(const JPH::BodyID& inBodyID) const override {
                return inBodyID != m_SelfInnerBody;
            }

            bool ShouldCollideLocked(const JPH::Body& inBody) const override {
                return !inBody.IsSensor() && inBody.GetID() != m_SelfInnerBody;
            }

        private:
            JPH::BodyID m_SelfInnerBody;
        };

        class HeadroomCollideCollector final : public JPH::CollideShapeCollector {
        public:
            explicit HeadroomCollideCollector(float maxAllowedPenetration)
                : m_MaxAllowedPenetration(maxAllowedPenetration) {}

            void AddHit(const JPH::CollideShapeResult& inResult) override {
                if (inResult.mPenetrationDepth > m_MaxAllowedPenetration) {
                    Obstructed = true;
                    ForceEarlyOut();
                }
            }

            bool Obstructed = false;

        private:
            float m_MaxAllowedPenetration = 0.04f;
        };
    }

    CharacterController::CharacterController(PhysicsScene& scene,
                                             const glm::vec3& position,
                                             const glm::quat& rotation,
                                             const CharacterControllerSettings& settings)
        : CharacterController(scene, glm::dvec3(position), rotation, settings) {}

    CharacterController::CharacterController(PhysicsScene& scene,
                                             const glm::dvec3& position,
                                             const glm::quat& rotation,
                                             const CharacterControllerSettings& settings)
        : m_Scene(scene),
          m_Settings(settings),
          m_StandingHalfHeight(std::max(0.01f, settings.HalfHeight)),
          m_StandingRadius(std::max(0.01f, settings.Radius)),
          m_EnabledInSimulation(settings.StartEnabled) {
        m_Settings.HalfHeight = m_StandingHalfHeight;
        m_Settings.Radius = m_StandingRadius;
        m_Settings.LayerIndex &= 31u;
        CreateJoltCharacter(position, rotation);
    }

    CharacterController::~CharacterController() {
        const JPH::BodyID innerID = m_Character ? m_Character->GetInnerBodyID() : BodyID();
        m_Scene.GetContactCollector().NotifyCharacterRemoved(
            ResolveCharacterOwnerKey(this, m_Settings.UserData),
            innerID);
        m_Character = nullptr;
        m_ContactListener = nullptr;
    }

    void CharacterController::CharacterContactListenerImpl::OnContactAdded(
        const JPH::CharacterVirtual* inCharacter,
        const JPH::BodyID& inBodyID2,
        const JPH::SubShapeID& /*inSubShapeID2*/,
        JPH::RVec3Arg inContactPosition,
        JPH::Vec3Arg inContactNormal,
        JPH::CharacterContactSettings& ioSettings) {
        ioSettings.mCanPushCharacter = true;
        ioSettings.mCanReceiveImpulses = true;
        if (!m_Owner || !inCharacter || inBodyID2.IsInvalid()) return;
        if (inBodyID2 == inCharacter->GetInnerBodyID()) return;

        u64 otherUserData = 0;
        bool isTrigger = false;
        {
            JPH::BodyLockRead lock(m_Owner->m_Scene.GetSystem().GetBodyLockInterface(), inBodyID2);
            if (!lock.Succeeded()) return;
            const JPH::Body& otherBody = lock.GetBody();
            otherUserData = otherBody.GetUserData();
            isTrigger = otherBody.IsSensor();
        }

        const u64 characterKey = ResolveCharacterOwnerKey(m_Owner, m_Owner->m_Settings.UserData);
        m_Owner->m_Scene.GetContactCollector().PushCharacterContact(
            characterKey,
            inCharacter->GetInnerBodyID(),
            m_Owner->m_Settings.UserData,
            inBodyID2,
            otherUserData,
            ToGlm(inContactPosition),
            ToGlm(inContactNormal),
            isTrigger);
    }

    void CharacterController::CreateJoltCharacter(const glm::dvec3& position, const glm::quat& rotation) {
        JPH::ShapeRefC standShape = BuildStandCapsuleShape(m_Settings.HalfHeight, m_Settings.Radius);
        if (!standShape) {
            return;
        }

        JPH::CharacterVirtualSettings charSettings;
        charSettings.mMass = m_Settings.Mass;
        charSettings.mMaxStrength = m_Settings.MaxStrength;
        charSettings.mShape = standShape;
        charSettings.mMaxSlopeAngle = m_Settings.MaxSlopeAngle;
        charSettings.mCharacterPadding = m_Settings.CharacterPadding;
        charSettings.mPenetrationRecoverySpeed = m_Settings.PenetrationRecoverySpeed;
        charSettings.mPredictiveContactDistance = m_Settings.PredictiveContactDistance;
        charSettings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
        charSettings.mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -m_Settings.Radius);
        charSettings.mEnhancedInternalEdgeRemoval = true;

        if (m_Settings.EnableInnerBody) {
            charSettings.mInnerBodyShape = standShape;
            charSettings.mInnerBodyLayer = Layers::Make(true, m_Settings.LayerIndex);
        }

        m_ContactListener = std::make_unique<CharacterContactListenerImpl>(this);
        m_Character = new JPH::CharacterVirtual(&charSettings, ToJoltRVec3(position), ToJolt(rotation), m_Settings.UserData, &m_Scene.GetSystem());
        m_Character->SetListener(m_ContactListener.get());
        if (m_Character && !m_Character->GetInnerBodyID().IsInvalid()) {
            auto& bi = m_Scene.GetBodyInterface();
            bi.SetUserData(m_Character->GetInnerBodyID(), m_Settings.UserData);
            if (!m_EnabledInSimulation && bi.IsAdded(m_Character->GetInnerBodyID())) {
                bi.RemoveBody(m_Character->GetInnerBodyID());
            }
        }
    }

    namespace {
        glm::vec3 MoveTowardsHoriz(const glm::vec3& current, const glm::vec3& target, float maxDelta) {
            glm::vec3 diff = target - current;
            diff.y = 0.0f;
            const float dist = glm::length(diff);
            if (dist <= maxDelta || dist <= 1e-6f) {
                return glm::vec3(target.x, 0.0f, target.z);
            }
            return glm::vec3(current.x, 0.0f, current.z) + (diff / dist) * maxDelta;
        }
    }

    void CharacterController::SetTargetVelocity(const glm::vec3& horizontalVelocity) {
        m_TargetHorizontalVelocity = horizontalVelocity;
        m_TargetHorizontalVelocity.y = 0.0f; // Only horizontal plane
    }

    void CharacterController::Jump(float jumpSpeed) {
        if (!std::isfinite(jumpSpeed) || jumpSpeed <= 0.0f) return;
        m_JumpRequested = true;
        m_PendingJumpSpeed = jumpSpeed;
        m_JumpBufferRemaining = std::max(0.0f, m_Settings.JumpBufferSeconds);
    }

    void CharacterController::AddImpulse(const glm::vec3& impulse) {
        if (!std::isfinite(impulse.x) || !std::isfinite(impulse.y) || !std::isfinite(impulse.z)) return;
        m_PendingImpulse += impulse;
    }

    void CharacterController::Update(float dt, bool bypassAcceleration) {
        if (!m_EnabledInSimulation || !m_Character || dt <= 0.0f || !std::isfinite(dt)) return;

        const auto groundState = m_Character->GetGroundState();
        const JPH::Vec3 groundVelocityJolt = m_Character->GetGroundVelocity();
        const glm::vec3 groundVelocity = ToGlm(groundVelocityJolt);
        const glm::vec3 groundHoriz(groundVelocity.x, 0.0f, groundVelocity.z);
        const glm::vec3 currentLinearVel = ToGlm(m_Character->GetLinearVelocity());

        const bool isOnGround = (groundState == JPH::CharacterVirtual::EGroundState::OnGround) &&
                                ((currentLinearVel.y - groundVelocity.y) < 0.1f);

        if (isOnGround) {
            m_TimeSinceGrounded = 0.0f;
            m_AirJumpsUsed = 0;
            m_HasJumpedSinceGrounded = false;
        } else {
            m_TimeSinceGrounded += dt;
        }

        const bool hasBufferedJump = m_JumpRequested && (m_JumpBufferRemaining > 0.0f || isOnGround);
        const bool allowCoyoteJump = !isOnGround && !m_HasJumpedSinceGrounded &&
                                     (m_TimeSinceGrounded <= std::max(0.0f, m_Settings.CoyoteTimeSeconds));
        const bool allowAirJump = !isOnGround && !allowCoyoteJump && (m_AirJumpsUsed < m_Settings.MaxAirJumps);
        bool jumpedThisStep = false;

        glm::vec3 newVelocity{ 0.0f };
        if (isOnGround) {
            glm::vec3 relHoriz(currentLinearVel.x - groundHoriz.x, 0.0f, currentLinearVel.z - groundHoriz.z);
            const bool hasInput = glm::dot(m_TargetHorizontalVelocity, m_TargetHorizontalVelocity) > 1e-6f;
            const float accelRate = hasInput ? m_Settings.GroundAcceleration : m_Settings.GroundDeceleration;
            relHoriz = (!bypassAcceleration && accelRate > 0.0f)
                ? MoveTowardsHoriz(relHoriz, m_TargetHorizontalVelocity, accelRate * dt)
                : m_TargetHorizontalVelocity;

            newVelocity.x = groundHoriz.x + relHoriz.x;
            newVelocity.z = groundHoriz.z + relHoriz.z;
            m_HorizontalVelocity = glm::vec3(newVelocity.x, 0.0f, newVelocity.z);
            m_VerticalVelocity = 0.0f;

            if (m_JumpRequested) {
                newVelocity.y = groundVelocity.y + m_PendingJumpSpeed;
                m_VerticalVelocity = newVelocity.y;
                jumpedThisStep = true;
                m_HasJumpedSinceGrounded = true;
                m_JumpRequested = false;
                m_JumpBufferRemaining = 0.0f;
            } else {
                newVelocity.y = groundVelocity.y + m_Settings.Gravity.y * dt;
            }
        } else {
            glm::vec3 airHoriz(currentLinearVel.x, 0.0f, currentLinearVel.z);
            const bool hasInput = glm::dot(m_TargetHorizontalVelocity, m_TargetHorizontalVelocity) > 1e-6f;
            if (hasInput) {
                const float airControl = std::clamp(m_Settings.AirControl, 0.0f, 1.0f);
                if (m_Settings.GroundAcceleration > 0.0f) {
                    const float airAccel = m_Settings.GroundAcceleration * airControl;
                    airHoriz = MoveTowardsHoriz(airHoriz, m_TargetHorizontalVelocity, airAccel * dt);
                } else {
                    airHoriz = glm::mix(airHoriz, m_TargetHorizontalVelocity, airControl);
                }
            } else if (m_Settings.AirDrag > 0.0f) {
                airHoriz *= std::exp(-m_Settings.AirDrag * dt);
            }

            newVelocity.x = airHoriz.x;
            newVelocity.z = airHoriz.z;
            m_HorizontalVelocity = airHoriz;

            if (hasBufferedJump && (allowCoyoteJump || allowAirJump)) {
                m_VerticalVelocity = m_PendingJumpSpeed;
                newVelocity.y = m_PendingJumpSpeed;
                jumpedThisStep = true;
                m_HasJumpedSinceGrounded = true;
                if (!allowCoyoteJump) {
                    ++m_AirJumpsUsed;
                }
                m_JumpRequested = false;
                m_JumpBufferRemaining = 0.0f;
            } else {
                if (m_JumpRequested) {
                    m_JumpBufferRemaining = std::max(0.0f, m_JumpBufferRemaining - dt);
                    if (m_JumpBufferRemaining <= 0.0f) {
                        m_JumpRequested = false;
                    }
                }
                m_VerticalVelocity += m_Settings.Gravity.y * dt;
                newVelocity.y = m_VerticalVelocity;
            }
        }

        const bool hadUpwardImpulse = (m_PendingImpulse.y > 0.1f);
        if (glm::dot(m_PendingImpulse, m_PendingImpulse) > 1e-8f) {
            newVelocity += m_PendingImpulse;
            m_HorizontalVelocity = glm::vec3(newVelocity.x, 0.0f, newVelocity.z);
            if (hadUpwardImpulse) {
                m_VerticalVelocity = newVelocity.y;
                m_HasJumpedSinceGrounded = true;
            } else if (!isOnGround) {
                m_VerticalVelocity = newVelocity.y;
            }
            m_PendingImpulse = glm::vec3(0.0f);
        }

        // Cancel movement into slopes steeper than max walkable angle
        if (m_Character->IsSlopeTooSteep(m_Character->GetGroundNormal())) {
            newVelocity = ToGlm(m_Character->CancelVelocityTowardsSteepSlopes(ToJolt(newVelocity)));
        }

        m_Character->SetLinearVelocity(ToJolt(newVelocity));

        // Configure extended settings for stair stepping & ground snapping
        JPH::CharacterVirtual::ExtendedUpdateSettings updateSettings;
        const float stickDown = (jumpedThisStep || hadUpwardImpulse || newVelocity.y > 0.0f)
            ? 0.0f
            : m_Settings.StickToFloorStepDown;
        updateSettings.mStickToFloorStepDown = JPH::Vec3(0.0f, -stickDown, 0.0f);
        updateSettings.mWalkStairsStepUp = JPH::Vec3(0.0f, m_Settings.StepOffset, 0.0f);
        updateSettings.mWalkStairsMinStepForward = 0.02f;
        updateSettings.mWalkStairsStepForwardTest = 0.15f;
        updateSettings.mWalkStairsStepDownExtra = JPH::Vec3::sZero();

        JPH::TempAllocator* allocator = m_Scene.GetTempAllocator();
        if (!allocator) {
            KITE_CORE_ERROR("CharacterController::Update skipped: PhysicsScene has no TempAllocator");
            return;
        }

        auto& physicsSystem = m_Scene.GetSystem();
        const JPH::ObjectLayer moveLayer = Layers::Make(true, m_Settings.LayerIndex);

        m_Character->ExtendedUpdate(
            dt,
            ToJolt(m_Settings.Gravity),
            updateSettings,
            physicsSystem.GetDefaultBroadPhaseLayerFilter(moveLayer),
            physicsSystem.GetDefaultLayerFilter(moveLayer),
            { },
            { },
            *allocator
        );
    }

    glm::vec3 CharacterController::GetPosition() const {
        return m_Character ? ToGlm(m_Character->GetPosition()) : glm::vec3(0.0f);
    }

    glm::dvec3 CharacterController::GetPositionD() const {
        return m_Character ? ToGlmDVec3(m_Character->GetPosition()) : glm::dvec3(0.0);
    }

    void CharacterController::SetPosition(const glm::vec3& position) {
        SetPositionD(glm::dvec3(position));
    }

    void CharacterController::SetPositionD(const glm::dvec3& position) {
        m_TimeSinceGrounded = 999.0f;
        m_HasJumpedSinceGrounded = false;
        if (m_Character) {
            m_Character->SetPosition(ToJoltRVec3(position));
        }
    }

    glm::quat CharacterController::GetRotation() const {
        return m_Character ? ToGlm(m_Character->GetRotation()) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    }

    void CharacterController::SetRotation(const glm::quat& rotation) {
        if (m_Character) {
            m_Character->SetRotation(ToJolt(rotation));
        }
    }

    glm::vec3 CharacterController::GetLinearVelocity() const {
        return m_Character ? ToGlm(m_Character->GetLinearVelocity()) : glm::vec3(0.0f);
    }

    void CharacterController::SetLinearVelocity(const glm::vec3& velocity) {
        m_TargetHorizontalVelocity = glm::vec3(velocity.x, 0.0f, velocity.z);
        m_HorizontalVelocity = glm::vec3(velocity.x, 0.0f, velocity.z);
        m_VerticalVelocity = velocity.y;
        if (glm::dot(velocity, velocity) <= 1e-8f) {
            m_JumpRequested = false;
            m_PendingJumpSpeed = 0.0f;
            m_JumpBufferRemaining = 0.0f;
            m_PendingImpulse = glm::vec3(0.0f);
            m_AirJumpsUsed = 0;
        }
        if (m_Character) {
            m_Character->SetLinearVelocity(ToJolt(velocity));
        }
    }

    CharacterGroundState CharacterController::GetGroundState() const {
        if (!m_Character) return CharacterGroundState::InAir;
        switch (m_Character->GetGroundState()) {
            case JPH::CharacterVirtual::EGroundState::OnGround: return CharacterGroundState::OnGround;
            case JPH::CharacterVirtual::EGroundState::OnSteepGround: return CharacterGroundState::OnSteepGround;
            case JPH::CharacterVirtual::EGroundState::NotSupported: return CharacterGroundState::NotSupported;
            case JPH::CharacterVirtual::EGroundState::InAir:
            default: return CharacterGroundState::InAir;
        }
    }

    bool CharacterController::IsOnGround() const {
        return GetGroundState() == CharacterGroundState::OnGround;
    }

    bool CharacterController::IsInAir() const {
        return GetGroundState() == CharacterGroundState::InAir;
    }

    bool CharacterController::IsOnSteepGround() const {
        return GetGroundState() == CharacterGroundState::OnSteepGround;
    }

    glm::vec3 CharacterController::GetGroundNormal() const {
        return m_Character ? ToGlm(m_Character->GetGroundNormal()) : glm::vec3(0.0f, 1.0f, 0.0f);
    }

    glm::vec3 CharacterController::GetGroundPosition() const {
        return m_Character ? ToGlm(m_Character->GetGroundPosition()) : glm::vec3(0.0f);
    }

    glm::vec3 CharacterController::GetGroundVelocity() const {
        return m_Character ? ToGlm(m_Character->GetGroundVelocity()) : glm::vec3(0.0f);
    }

    BodyID CharacterController::GetGroundBodyID() const {
        return m_Character ? m_Character->GetGroundBodyID() : BodyID();
    }

    BodyID CharacterController::GetInnerBodyID() const {
        return m_Character ? m_Character->GetInnerBodyID() : BodyID();
    }

    void CharacterController::SetMaxSlopeAngle(float radians) {
        m_Settings.MaxSlopeAngle = radians;
        if (m_Character) {
            m_Character->SetMaxSlopeAngle(radians);
        }
    }

    void CharacterController::SetStepOffset(float stepOffset) {
        m_Settings.StepOffset = stepOffset;
    }

    void CharacterController::SetStickToFloorStepDown(float stepDown) {
        m_Settings.StickToFloorStepDown = stepDown;
    }

    void CharacterController::SetEnabledInSimulation(bool enabled) {
        m_EnabledInSimulation = enabled;
        if (!m_Character) return;
        const BodyID innerID = m_Character->GetInnerBodyID();
        if (!enabled) {
            m_Scene.GetContactCollector().NotifyCharacterRemoved(
                ResolveCharacterOwnerKey(this, m_Settings.UserData), innerID);
        }
        if (innerID.IsInvalid()) return;
        auto& bi = m_Scene.GetBodyInterface();
        const bool isAdded = bi.IsAdded(innerID);
        if (enabled && !isAdded) {
            bi.AddBody(innerID, JPH::EActivation::Activate);
        } else if (!enabled && isAdded) {
            bi.RemoveBody(innerID);
        }
    }

    void CharacterController::SetLayerIndex(u8 layerIndex) {
        m_Settings.LayerIndex = static_cast<u8>(layerIndex > 31 ? 31 : layerIndex);
        if (!m_Character || m_Character->GetInnerBodyID().IsInvalid()) return;
        m_Scene.GetBodyInterface().SetObjectLayer(
            m_Character->GetInnerBodyID(), Layers::Make(true, m_Settings.LayerIndex));
    }

    bool CharacterController::CanStandUp(float standingHalfHeight, float standingRadius) const {
        if (!m_Character) return false;
        const float targetHalfHeight = std::max(0.01f,
            (standingHalfHeight > 0.0f && std::isfinite(standingHalfHeight)) ? standingHalfHeight : m_StandingHalfHeight);
        const float targetRadius = std::max(0.01f,
            (standingRadius > 0.0f && std::isfinite(standingRadius)) ? standingRadius : m_StandingRadius);

        JPH::ShapeRefC standShape = BuildStandCapsuleShape(targetHalfHeight, targetRadius);
        if (!standShape) return false;

        const JPH::RVec3 basePos = m_Character->GetPosition();
        const JPH::Quat rot = m_Character->GetRotation();
        const JPH::RVec3 comPos = basePos + rot * standShape->GetCenterOfMass();
        const JPH::RMat44 comTransform = JPH::RMat44::sRotationTranslation(rot, comPos);

        JPH::CollideShapeSettings settings;
        settings.mMaxSeparationDistance = 0.0f;
        settings.mBackFaceMode = JPH::EBackFaceMode::IgnoreBackFaces;
        settings.mActiveEdgeMode = JPH::EActiveEdgeMode::CollideOnlyWithActive;

        const float maxAllowedPen = std::max(0.02f, m_Settings.CharacterPadding * 1.5f + 0.01f);
        HeadroomCollideCollector collector(maxAllowedPen);
        HeadroomBodyFilter bodyFilter(m_Character->GetInnerBodyID());
        const JPH::ObjectLayer moveLayer = Layers::Make(true, m_Settings.LayerIndex);
        const auto& physicsSystem = m_Scene.GetSystem();

        physicsSystem.GetNarrowPhaseQuery().CollideShape(
            standShape,
            JPH::Vec3::sReplicate(1.0f),
            comTransform,
            settings,
            basePos,
            collector,
            physicsSystem.GetDefaultBroadPhaseLayerFilter(moveLayer),
            physicsSystem.GetDefaultLayerFilter(moveLayer),
            bodyFilter);

        return !collector.Obstructed;
    }

    bool CharacterController::SetCapsuleDimensions(float halfHeight, float radius, bool checkHeadroom) {
        if (!m_Character || !std::isfinite(halfHeight) || !std::isfinite(radius)) return false;
        const float targetHalfHeight = std::max(0.01f, halfHeight);
        const float targetRadius = std::max(0.01f, radius);

        if (std::abs(targetHalfHeight - m_Settings.HalfHeight) <= 1e-5f &&
            std::abs(targetRadius - m_Settings.Radius) <= 1e-5f) {
            return true;
        }

        const bool expanding = (targetHalfHeight > m_Settings.HalfHeight + 1e-4f) ||
                               (targetRadius > m_Settings.Radius + 1e-4f);
        if (checkHeadroom && expanding && !CanStandUp(targetHalfHeight, targetRadius)) {
            return false;
        }

        JPH::TempAllocator* allocator = m_Scene.GetTempAllocator();
        if (!allocator) return false;

        JPH::ShapeRefC newShape = BuildStandCapsuleShape(targetHalfHeight, targetRadius);
        if (!newShape) return false;

        const auto& physicsSystem = m_Scene.GetSystem();
        const JPH::ObjectLayer moveLayer = Layers::Make(true, m_Settings.LayerIndex);
        const float maxPenetration = checkHeadroom
            ? std::max(0.03f, m_Settings.CharacterPadding * 1.5f + 0.01f)
            : FLT_MAX;

        if (!m_Character->SetShape(
                newShape,
                maxPenetration,
                physicsSystem.GetDefaultBroadPhaseLayerFilter(moveLayer),
                physicsSystem.GetDefaultLayerFilter(moveLayer),
                {},
                {},
                *allocator)) {
            return false;
        }

        const bool radiusChanged = std::abs(targetRadius - m_Settings.Radius) > 1e-4f;
        m_Settings.HalfHeight = targetHalfHeight;
        m_Settings.Radius = targetRadius;

        if (radiusChanged) {
            const glm::vec3 savedPos = GetPosition();
            const glm::quat savedRot = GetRotation();
            const glm::vec3 savedVel = GetLinearVelocity();
            if (m_Character && !m_Character->GetInnerBodyID().IsInvalid()) {
                m_Scene.GetContactCollector().NotifyCharacterRemoved(
                    ResolveCharacterOwnerKey(this, m_Settings.UserData),
                    m_Character->GetInnerBodyID());
            }
            CreateJoltCharacter(savedPos, savedRot);
            if (m_Character) {
                m_Character->SetLinearVelocity(ToJolt(savedVel));
            }
        } else if (m_Settings.EnableInnerBody) {
            m_Character->SetInnerBodyShape(newShape);
        }

        return true;
    }

}
