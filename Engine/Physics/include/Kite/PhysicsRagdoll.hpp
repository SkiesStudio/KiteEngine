#pragma once

#include <Kite/PhysicsHandles.hpp>
#include <Kite/Types.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    class PhysicsScene;

    enum class RagdollColliderShape : uint8_t {
        Capsule = 0,
        Box = 1,
        Sphere = 2
    };

    enum class RagdollDriveMode : uint8_t {
        Kinematic = 0,
        ActiveMotor = 1,
        DynamicFree = 2
    };

    struct RagdollPartDesc {
        std::string BoneName;
        int32_t ParentPartIndex = -1;     // Must be < current part index (topologically ordered)
        int32_t SkeletonBoneIndex = -1;
        glm::mat4 BindModelMatrix{ 1.0f }; // Bone transform in skeleton/model space (unscaled rigid or scale extracted)
        RagdollColliderShape Shape = RagdollColliderShape::Capsule;
        glm::vec3 HalfExtents{ 0.08f, 0.18f, 0.08f };
        float Radius = 0.08f;
        float HalfHeight = 0.16f;
        glm::vec3 LocalOffset{ 0.0f };
        glm::quat LocalRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        float Mass = 6.0f;
        float Friction = 0.6f;
        float Restitution = 0.05f;
        std::string SurfaceTag = "Default";
        float TwistMinDeg = -30.0f;
        float TwistMaxDeg = 30.0f;
        float NormalHalfConeDeg = 35.0f;
        float PlaneHalfConeDeg = 35.0f;
        glm::vec3 ConstraintTwistAxis{ 0.0f, 1.0f, 0.0f };
        glm::vec3 ConstraintPlaneAxis{ 1.0f, 0.0f, 0.0f };
    };

    struct RagdollCreateDesc {
        std::vector<RagdollPartDesc> Parts;
        uint8_t LayerIndex = 0;
        uint64_t UserData = 0;
        float LinearDamping = 0.08f;
        float AngularDamping = 0.12f;
        float MotorStiffness = 12.0f;
        float MotorDamping = 0.85f;
        float MaxMotorTorque = 1500.0f;
        bool StartInSimulation = true;
        RagdollDriveMode InitialDriveMode = RagdollDriveMode::Kinematic;
        bool Stabilize = true;
    };

    /// Jolt-free PIMPL wrapper around JPH::Ragdoll supporting KinematicHitboxes, ActiveRagdoll motors, and FullRagdoll simulation.
    class PhysicsRagdoll {
    public:
        PhysicsRagdoll() = default;
        ~PhysicsRagdoll();

        PhysicsRagdoll(const PhysicsRagdoll&) = delete;
        PhysicsRagdoll& operator=(const PhysicsRagdoll&) = delete;

        static std::shared_ptr<PhysicsRagdoll> Create(PhysicsScene& scene,
                                                      const RagdollCreateDesc& desc,
                                                      const glm::mat4& initialEntityWorld = glm::mat4(1.0f));

        void Destroy();
        bool IsValid() const;

        void SetInSimulation(bool inSimulation, bool activate = true);
        bool IsInSimulation() const;

        void SetDriveMode(RagdollDriveMode mode, bool activate = true);
        RagdollDriveMode GetDriveMode() const;

        void SetMotorParameters(float stiffnessHz, float dampingRatio, float maxTorque = 1500.0f);
        void SetLayerIndex(uint8_t layerIndex);
        void SetLinearAndAngularVelocity(const glm::vec3& linearVel, const glm::vec3& angularVel);
        void AddImpulse(const glm::vec3& impulse);

        /// Teleport ragdoll bodies immediately to the posed skeleton global transforms (no velocity spike).
        void SetPoseFromModelBones(const glm::mat4& entityWorld, std::span<const glm::mat4> modelBoneMatrices);

        /// Drive bodies smoothly toward skeletal poses using kinematic velocity targets (KinematicHitboxes mode).
        void DriveKinematicFromModelBones(const glm::mat4& entityWorld,
                                          std::span<const glm::mat4> modelBoneMatrices,
                                          float dt);

        /// Drive SwingTwist motors toward skeletal local joint targets (ActiveRagdoll mode).
        void DriveMotorsFromModelBones(std::span<const glm::mat4> modelBoneMatrices);

        /// Read simulated ragdoll part transforms back as world-space bone matrices (same order as Parts).
        bool ReadWorldBoneMatrices(std::vector<glm::mat4>& outWorldBoneMatrices) const;

        size_t GetPartCount() const;
        PhysicsBodyHandle GetPartBodyHandle(size_t partIndex) const;
        int32_t FindPartIndexByBody(PhysicsBodyHandle bodyHandle) const;
        int32_t GetSkeletonBoneIndex(size_t partIndex) const;
        const std::string& GetPartBoneName(size_t partIndex) const;

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };

}
