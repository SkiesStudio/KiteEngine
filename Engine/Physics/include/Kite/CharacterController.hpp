#pragma once
#include <Kite/Types.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PhysicsMath.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <memory>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>

namespace Kite {

    enum class CharacterGroundState {
        OnGround,
        OnSteepGround,
        NotSupported,
        InAir
    };

    struct CharacterControllerSettings {
        float Radius = 0.35f;            // Capsule cylinder radius in meters
        float HalfHeight = 0.65f;        // Capsule cylinder half height in meters (total height = 2*HalfHeight + 2*Radius = 2.0m)
        float Mass = 75.0f;              // Character mass in kg
        float MaxStrength = 2500.0f;     // Maximum push force exerted on dynamic bodies in Newtons
        float MaxSlopeAngle = 0.872665f; // Maximum walkable slope angle in radians (~50 degrees)
        float StepOffset = 0.4f;         // Maximum obstacle/stair step-up height in meters
        float StickToFloorStepDown = 0.5f; // Maximum downward projection distance for ground snapping
        glm::vec3 Gravity{ 0.0f, -19.62f, 0.0f }; // Downward gravity acceleration
        float CharacterPadding = 0.02f;
        float PredictiveContactDistance = 0.1f;
        float PenetrationRecoverySpeed = 1.0f;
        bool EnableInnerBody = true;     // Create proxy rigid body in moving layer
        u8 LayerIndex = 0;               // Game layer (0..31)
        bool StartEnabled = true;        // Whether controller starts active in simulation
        u64 UserData = 0;                // Entity UUID bound for contact attribution
        float CoyoteTimeSeconds = 0.10f; // Grace window for jumping after stepping off a ledge
        float JumpBufferSeconds = 0.10f; // Pre-landing jump input buffer window
        u32 MaxAirJumps = 0;             // Allowed mid-air jumps after leaving ground (0 = single ground jump)
        float GroundAcceleration = 40.0f;// Ground horizontal acceleration (m/s^2)
        float GroundDeceleration = 35.0f;// Ground horizontal deceleration (m/s^2)
        float AirControl = 0.35f;        // Airborne horizontal steering authority (0..1)
        float AirDrag = 0.05f;           // Exponential air velocity decay rate (s^-1) when no input is applied
    };

    class CharacterController {
    public:
        CharacterController(PhysicsScene& scene,
                            const glm::vec3& position,
                            const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                            const CharacterControllerSettings& settings = CharacterControllerSettings{});
        ~CharacterController();

        // Target movement & jump control
        void SetTargetVelocity(const glm::vec3& horizontalVelocity);
        const glm::vec3& GetTargetVelocity() const { return m_TargetHorizontalVelocity; }

        void Jump(float jumpSpeed);
        // Queue an instantaneous velocity impulse (m/s) applied on the next Update() before ExtendedUpdate
        void AddImpulse(const glm::vec3& impulse);

        // Simulation update step
        void Update(float dt, bool bypassAcceleration = false);

        // Transform queries & mutations
        glm::vec3 GetPosition() const;
        void SetPosition(const glm::vec3& position);

        glm::quat GetRotation() const;
        void SetRotation(const glm::quat& rotation);

        glm::vec3 GetLinearVelocity() const;
        void SetLinearVelocity(const glm::vec3& velocity);

        // Ground & collision state queries
        CharacterGroundState GetGroundState() const;
        bool IsOnGround() const;
        bool IsInAir() const;
        bool IsOnSteepGround() const;

        glm::vec3 GetGroundNormal() const;
        glm::vec3 GetGroundPosition() const;
        glm::vec3 GetGroundVelocity() const;
        BodyID GetGroundBodyID() const;
        BodyID GetInnerBodyID() const;

        // Settings configuration
        const CharacterControllerSettings& GetSettings() const { return m_Settings; }
        CharacterControllerSettings& GetSettings() { return m_Settings; }

        void SetMaxSlopeAngle(float radians);
        void SetStepOffset(float stepOffset);
        void SetStickToFloorStepDown(float stepDown);
        void SetEnabledInSimulation(bool enabled);
        bool IsEnabledInSimulation() const { return m_EnabledInSimulation; }
        void SetLayerIndex(u8 layerIndex);
        u8 GetLayerIndex() const { return m_Settings.LayerIndex; }

        // Capsule crouch / resize with optional ceiling clearance check
        bool CanStandUp(float standingHalfHeight = -1.0f, float standingRadius = -1.0f) const;
        bool SetCapsuleDimensions(float halfHeight, float radius, bool checkHeadroom = true);

        // Raw Jolt CharacterVirtual
        JPH::CharacterVirtual* GetJoltCharacter() { return m_Character.GetPtr(); }
        const JPH::CharacterVirtual* GetJoltCharacter() const { return m_Character.GetPtr(); }

    private:
        void CreateJoltCharacter(const glm::vec3& position, const glm::quat& rotation);

    private:
        PhysicsScene& m_Scene;
        CharacterControllerSettings m_Settings;
        float m_StandingHalfHeight = 0.65f;
        float m_StandingRadius = 0.35f;
        JPH::Ref<JPH::CharacterVirtual> m_Character;
        bool m_EnabledInSimulation = true;

        glm::vec3 m_TargetHorizontalVelocity{ 0.0f };
        glm::vec3 m_HorizontalVelocity{ 0.0f };
        glm::vec3 m_PendingImpulse{ 0.0f };
        float m_VerticalVelocity = 0.0f;
        bool m_JumpRequested = false;
        float m_PendingJumpSpeed = 0.0f;
        float m_JumpBufferRemaining = 0.0f;
        float m_TimeSinceGrounded = 999.0f;
        u32 m_AirJumpsUsed = 0;
        bool m_HasJumpedSinceGrounded = false;

        // Contact listener for dynamic body pushback and contact attribution
        class CharacterContactListenerImpl : public JPH::CharacterContactListener {
        public:
            explicit CharacterContactListenerImpl(CharacterController* owner = nullptr)
                : m_Owner(owner) {}

            virtual void OnContactAdded(const JPH::CharacterVirtual* inCharacter,
                                        const JPH::BodyID& inBodyID2,
                                        const JPH::SubShapeID& inSubShapeID2,
                                        JPH::RVec3Arg inContactPosition,
                                        JPH::Vec3Arg inContactNormal,
                                        JPH::CharacterContactSettings& ioSettings) override;
        private:
            CharacterController* m_Owner = nullptr;
        };

        std::unique_ptr<CharacterContactListenerImpl> m_ContactListener;
    };

}
