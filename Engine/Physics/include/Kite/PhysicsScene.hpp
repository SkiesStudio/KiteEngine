#pragma once
#include <Kite/PhysicsDrawSettings.hpp>
#include <Kite/PhysicsHandles.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/Types.hpp>
#include <Kite/Timestep.hpp>
#include <Kite/PhysicsLayers.hpp>
#include <Kite/PhysicsMath.hpp>
#include <Kite/PhysicsContactCollector.hpp>
#include <Kite/PhysicsShapeCache.hpp>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/BodyID.h>
#include <Jolt/Physics/Body/BodyActivationListener.h>
#include <Jolt/Core/TempAllocator.h>
#include <Kite/JobSystemEnkiTS.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <array>
#include <atomic>
#include <memory>
#include <span>
#include <mutex>
#include <vector>

namespace JPH {
    class DebugRenderer;
}

namespace Kite {

    using BodyID = JPH::BodyID;

    struct PhysicsSettings {
        u32 MaxBodies = 10240;
        u32 NumBodyMutexes = 0;
        u32 MaxBodyPairs = 10240;
        u32 MaxContactConstraints = 10240;
        u32 TempAllocatorSizeMB = 10;
        glm::vec3 Gravity{ 0.0f, -9.81f, 0.0f };
        i32 DefaultCollisionSteps = 1;
        u32 NumVelocitySteps = 10;
        u32 NumPositionSteps = 2;
        f32 BounceVelocityThreshold = 1.0f;
        f32 PenetrationSlop = 0.02f;
        bool AllowSleepingByDefault = true;
        bool DeterministicSimulation = true;
    };

    struct PhysicsStepTelemetry {
        static constexpr u32 ErrorNone = 0;
        static constexpr u32 ErrorManifoldCacheFull = 1u << 0;
        static constexpr u32 ErrorBodyPairCacheFull = 1u << 1;
        static constexpr u32 ErrorContactConstraintsFull = 1u << 2;

        u32 LastUpdateErrorFlags = ErrorNone;
        u64 TotalSteps = 0;
        u64 ManifoldCacheFullCount = 0;
        u64 BodyPairCacheFullCount = 0;
        u64 ContactConstraintsFullCount = 0;
        u64 CookedShapeRestores = 0;
        f32 LastStepTimeMs = 0.0f;
        u32 LastActiveBodies = 0;
        u32 LastTotalBodies = 0;
    };

    struct PhysicsDebugPrimitiveLine {
        glm::vec3 From{ 0.0f };
        glm::vec3 To{ 0.0f };
        glm::vec4 Color{ 0.0f, 1.0f, 1.0f, 1.0f };
        f32 RemainingSeconds = 0.0f;
        bool SingleFrame = false;
    };

    struct RayCastHit {
        BodyID HitBodyID;
        glm::vec3 Position{ 0.0f };
        glm::vec3 Normal{0.0f, 1.0f, 0.0f};
        f32 Distance = 0.0f;
        f32 Fraction = 0.0f;
        u32 SubShapeIndex = 0;
        u32 SurfaceTagId = 0;
        bool IsTrigger = false;
    };
    using ShapeCastHit = RayCastHit;

    enum class QueryTriggerMode : u8 {
        Ignore = 0,
        Include = 1,
        TriggersOnly = 2
    };

    struct PhysicsMotionTypeMask {
        static constexpr u8 None = 0;
        static constexpr u8 Static = 1u << 0;
        static constexpr u8 Kinematic = 1u << 1;
        static constexpr u8 Dynamic = 1u << 2;
        static constexpr u8 All = Static | Kinematic | Dynamic;
    };

    struct PhysicsQueryFilter {
        u32 LayerMask = 0xFFFFFFFFu;
        QueryTriggerMode TriggerMode = QueryTriggerMode::Ignore;
        u8 MotionTypeMask = PhysicsMotionTypeMask::All;
        std::span<const PhysicsBodyHandle> IgnoreBodies{};
        BodyID IgnoreBody{};
        std::span<const BodyID> AdditionalIgnoredBodies{};
        bool HitBackFaces = false;
    };

    struct PhysicsOverlapHit {
        BodyID Body;
        u32 SubShapeIndex = 0;
        u32 SurfaceTagId = 0;
        bool IsTrigger = false;
    };

    enum class PhysicsConstraintKind : u8 {
        Fixed = 0,
        Hinge,
        Slider,
        Distance,
        ConeTwist,
        SixDOF
    };

    struct FixedConstraintDesc {
        PhysicsBodyHandle BodyA{};
        PhysicsBodyHandle BodyB{}; // Invalid => constrain BodyA to fixed world frame
        bool CollideConnected = false;
        glm::vec3 WorldAnchorA{ 0.0f };
        glm::vec3 WorldAnchorB{ 0.0f };
        glm::vec3 WorldAxisX1{ 1.0f, 0.0f, 0.0f };
        glm::vec3 WorldAxisY1{ 0.0f, 1.0f, 0.0f };
        glm::vec3 WorldAxisX2{ 1.0f, 0.0f, 0.0f };
        glm::vec3 WorldAxisY2{ 0.0f, 1.0f, 0.0f };
    };

    struct HingeConstraintDesc {
        PhysicsBodyHandle BodyA{};
        PhysicsBodyHandle BodyB{};
        bool CollideConnected = false;
        glm::vec3 WorldAnchorA{ 0.0f };
        glm::vec3 WorldAnchorB{ 0.0f };
        glm::vec3 WorldHingeAxisA{ 0.0f, 1.0f, 0.0f };
        glm::vec3 WorldNormalAxisA{ 1.0f, 0.0f, 0.0f };
        glm::vec3 WorldHingeAxisB{ 0.0f, 1.0f, 0.0f };
        glm::vec3 WorldNormalAxisB{ 1.0f, 0.0f, 0.0f };
        bool UseLimits = false;
        f32 LimitsMinRad = -3.14159265f * 0.5f;
        f32 LimitsMaxRad = 3.14159265f * 0.5f;
        f32 MaxFrictionTorque = 0.0f;
        u8 MotorMode = 0; // 0 = Off, 1 = Velocity, 2 = Position
        f32 TargetVelocityRadPerSec = 0.0f;
        f32 TargetAngleRad = 0.0f;
        f32 SpringFrequency = 2.0f;
        f32 SpringDamping = 1.0f;
        f32 MaxMotorTorque = 1000.0f;
    };

    struct SliderConstraintDesc {
        PhysicsBodyHandle BodyA{};
        PhysicsBodyHandle BodyB{};
        bool CollideConnected = false;
        glm::vec3 WorldAnchorA{ 0.0f };
        glm::vec3 WorldAnchorB{ 0.0f };
        glm::vec3 WorldSliderAxisA{ 1.0f, 0.0f, 0.0f };
        glm::vec3 WorldNormalAxisA{ 0.0f, 1.0f, 0.0f };
        glm::vec3 WorldSliderAxisB{ 1.0f, 0.0f, 0.0f };
        glm::vec3 WorldNormalAxisB{ 0.0f, 1.0f, 0.0f };
        bool UseLimits = false;
        f32 LimitsMin = -1.0f;
        f32 LimitsMax = 1.0f;
        f32 MaxFrictionForce = 0.0f;
        bool MotorEnabled = false;
        bool MotorPositionMode = false;
        f32 TargetVelocity = 0.0f;
        f32 TargetPosition = 0.0f;
        f32 SpringFrequency = 2.0f;
        f32 SpringDamping = 1.0f;
        f32 MaxMotorForce = 1000.0f;
    };

    struct DistanceConstraintDesc {
        PhysicsBodyHandle BodyA{};
        PhysicsBodyHandle BodyB{};
        bool CollideConnected = false;
        glm::vec3 WorldAnchorA{ 0.0f };
        glm::vec3 WorldAnchorB{ 0.0f };
        f32 MinDistance = -1.0f; // < 0 => auto from initial anchor separation
        f32 MaxDistance = -1.0f; // < 0 => auto from initial anchor separation
        f32 SpringFrequency = 0.0f; // 0 => rigid distance constraint
        f32 SpringDamping = 0.0f;
    };

    struct ConeTwistConstraintDesc {
        PhysicsBodyHandle BodyA{};
        PhysicsBodyHandle BodyB{};
        bool CollideConnected = false;
        glm::vec3 WorldAnchorA{ 0.0f };
        glm::vec3 WorldAnchorB{ 0.0f };
        glm::vec3 WorldTwistAxisA{ 0.0f, -1.0f, 0.0f };
        glm::vec3 WorldPlaneAxisA{ 1.0f, 0.0f, 0.0f };
        glm::vec3 WorldTwistAxisB{ 0.0f, -1.0f, 0.0f };
        glm::vec3 WorldPlaneAxisB{ 1.0f, 0.0f, 0.0f };
        f32 HalfConeAngleRad = 0.78539816f;
        f32 PlaneHalfConeAngleRad = 0.78539816f;
        f32 TwistMinRad = -0.78539816f;
        f32 TwistMaxRad = 0.78539816f;
        f32 MaxFrictionTorque = 0.0f;
    };

    struct SixDOFConstraintDesc {
        PhysicsBodyHandle BodyA{};
        PhysicsBodyHandle BodyB{};
        bool CollideConnected = false;
        glm::vec3 WorldAnchorA{ 0.0f };
        glm::vec3 WorldAnchorB{ 0.0f };
        glm::vec3 WorldAxisX1{ 1.0f, 0.0f, 0.0f };
        glm::vec3 WorldAxisY1{ 0.0f, 1.0f, 0.0f };
        glm::vec3 WorldAxisX2{ 1.0f, 0.0f, 0.0f };
        glm::vec3 WorldAxisY2{ 0.0f, 1.0f, 0.0f };
        std::array<u8, 3> LinearMotion{ 0, 0, 0 };  // 0 = Locked, 1 = Limited, 2 = Free
        std::array<u8, 3> AngularMotion{ 0, 0, 0 }; // 0 = Locked, 1 = Limited, 2 = Free
        glm::vec3 LinearLimitMin{ 0.0f };
        glm::vec3 LinearLimitMax{ 0.0f };
        glm::vec3 AngularLimitMinRad{ 0.0f };
        glm::vec3 AngularLimitMaxRad{ 0.0f };
    };

    struct ConstraintImpulseInfo {
        bool Valid = false;
        f32 LinearImpulseNs = 0.0f;
        f32 AngularImpulseNms = 0.0f;
        f32 LinearForceN = 0.0f;
        f32 AngularTorqueNm = 0.0f;
    };

    struct BoxBodyProps {
        glm::vec3 Position{ 0.0f };
        glm::vec3 HalfExtent{ 0.5f, 0.5f, 0.5f };
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        bool IsDynamic = true;
        f32 Friction = 0.5f;
        f32 Restitution = 0.0f;
        bool AllowSleeping = true;
        f32 Mass = 0.0f;
        u8 LayerIndex = 0;
        bool StartInSimulation = true;
        bool IsSensor = false;
        u64 UserData = 0;
        bool IsKinematic = false;
        glm::vec3 ShapeOffset{ 0.0f };
        glm::quat ShapeRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        f32 LinearDamping = 0.05f;
        f32 AngularDamping = 0.05f;
    };

    struct SphereBodyProps {
        glm::vec3 Position{ 0.0f };
        f32 Radius = 0.5f;
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        bool IsDynamic = true;
        f32 Friction = 0.5f;
        f32 Restitution = 0.0f;
        bool AllowSleeping = true;
        f32 Mass = 0.0f;
        u8 LayerIndex = 0;
        bool StartInSimulation = true;
        bool IsSensor = false;
        u64 UserData = 0;
        bool IsKinematic = false;
        glm::vec3 ShapeOffset{ 0.0f };
        glm::quat ShapeRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        f32 LinearDamping = 0.05f;
        f32 AngularDamping = 0.05f;
    };

    struct CylinderBodyProps {
        glm::vec3 Position{ 0.0f };
        f32 HalfHeight = 1.0f;
        f32 Radius = 0.5f;
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        bool IsDynamic = true;
        f32 Friction = 0.5f;
        f32 Restitution = 0.0f;
        bool AllowSleeping = true;
        f32 Mass = 0.0f;
        u8 LayerIndex = 0;
        bool StartInSimulation = true;
        bool IsSensor = false;
        u64 UserData = 0;
        bool IsKinematic = false;
        glm::vec3 ShapeOffset{ 0.0f };
        glm::quat ShapeRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        f32 LinearDamping = 0.05f;
        f32 AngularDamping = 0.05f;
    };

    struct ConeBodyProps {
        glm::vec3 Position{ 0.0f };
        f32 HalfHeight = 1.0f;
        f32 Radius = 0.5f;
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        bool IsDynamic = true;
        f32 Friction = 0.5f;
        f32 Restitution = 0.0f;
        bool AllowSleeping = true;
        f32 Mass = 0.0f;
        u8 LayerIndex = 0;
        bool StartInSimulation = true;
        bool IsSensor = false;
        u64 UserData = 0;
        bool IsKinematic = false;
        glm::vec3 ShapeOffset{ 0.0f };
        glm::quat ShapeRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        f32 LinearDamping = 0.05f;
        f32 AngularDamping = 0.05f;
    };

    struct PlaneBodyProps {
        glm::vec3 Position{ 0.0f };
        glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        f32 HalfExtent = 100.0f;
        f32 Friction = 0.6f;
        f32 Restitution = 0.0f;
        u8 LayerIndex = 0;
        bool StartInSimulation = true;
        bool IsSensor = false;
        u64 UserData = 0;
        glm::vec3 ShapeOffset{ 0.0f };
        glm::quat ShapeRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
    };

    struct BodyPropertiesDesc {
        bool IsDynamic = true;
        bool IsKinematic = false;
        u8 LayerIndex = 0;
        f32 Friction = 0.5f;
        f32 Restitution = 0.0f;
        f32 Mass = 1.0f;
        bool AutoMassFromDensity = false;
        f32 Density = 1000.0f;
        f32 LinearDamping = 0.05f;
        f32 AngularDamping = 0.05f;
        f32 GravityFactor = 1.0f;
        bool IsSensor = false;
        bool AllowSleeping = true;
        CollisionDetectionMode CollisionDetection = CollisionDetectionMode::Discrete;
        u8 AllowedDOFs = PhysicsDOFFlags::DOF_All;
        glm::vec3 CenterOfMassOffset{ 0.0f };
        f32 MaxLinearVelocity = 500.0f;
        f32 MaxAngularVelocity = 0.25f * 3.14159265359f * 60.0f;
    };

    struct CompoundSubShapeDesc {
        ShapeDesc Shape;
        std::span<const glm::vec3> MeshVertices;
        std::span<const u32> MeshIndices;
        std::string SurfaceTag;
        u32 SubShapeUserData = 0;
        bool IsTrigger = false;
    };

    struct BodyDesc {
        ShapeDesc Shape;
        glm::vec3 Position{ 0.0f };
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        bool IsDynamic = true;
        bool IsKinematic = false;
        f32 Friction = 0.5f;
        f32 Restitution = 0.0f;
        f32 Mass = 0.0f;
        bool AutoMassFromDensity = false;
        f32 LinearDamping = 0.05f;
        f32 AngularDamping = 0.05f;
        f32 GravityFactor = 1.0f;
        bool AllowSleeping = true;
        CollisionDetectionMode CollisionDetection = CollisionDetectionMode::Discrete;
        u8 AllowedDOFs = PhysicsDOFFlags::DOF_All;
        glm::vec3 CenterOfMassOffset{ 0.0f };
        f32 MaxLinearVelocity = 500.0f;
        f32 MaxAngularVelocity = 0.25f * 3.14159265359f * 60.0f;
        u8 LayerIndex = 0;
        bool StartInSimulation = true;
        bool IsSensor = false;
        u64 UserData = 0;
        std::string SurfaceTag;
        std::span<const glm::vec3> MeshVertices;
        std::span<const u32> MeshIndices;
        std::vector<CompoundSubShapeDesc> CompoundSubShapes;
        bool MutableCompound = false;

        static u64 ComputeGeometryHash(std::span<const glm::vec3> vertices, std::span<const u32> indices);

        void ApplyMaterial(const PhysicsMaterial& mat, u64 assetID = 0) {
            Friction = mat.Friction;
            Restitution = mat.Restitution;
            SurfaceTag = mat.SurfaceTag;
            Shape.HasCustomMaterial = true;
            Shape.MaterialAssetID = assetID;
            Shape.SurfaceTagId = SurfaceTagRegistry::ComputeTagId(mat.SurfaceTag);
            Shape.Friction = mat.Friction;
            Shape.Restitution = mat.Restitution;
            Shape.Density = mat.Density;
            Shape.FrictionCombine = mat.FrictionCombine;
            Shape.RestitutionCombine = mat.RestitutionCombine;
        }
    };

    struct BodyPoseResult {
        glm::vec3 Position{ 0.0f };
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        bool Valid = false;
    };

    class PhysicsScene {
    public:
        PhysicsScene(const PhysicsSettings& settings = PhysicsSettings());
        ~PhysicsScene();

        // Step simulation by delta time (collisionSteps < 0 uses PhysicsSettings::DefaultCollisionSteps)
        void Step(Timestep ts, i32 collisionSteps = -1);
        const PhysicsSettings& GetSettings() const { return m_Settings; }

        // Emit vendor debug primitives into a caller-owned consumer, without graphics dependencies.
        void DrawDebug(JPH::DebugRenderer& renderer, const PhysicsDrawSettings& settings = PhysicsDrawSettings());

        static bool IsDebugToolsEnabled();
        void DrawDebugLine(const glm::vec3& from, const glm::vec3& to,
                           const glm::vec4& color = { 0.0f, 1.0f, 1.0f, 1.0f },
                           f32 durationSeconds = 0.0f);
        void DrawDebugRay(const glm::vec3& origin, const glm::vec3& direction, f32 length,
                          const glm::vec4& color = { 0.2f, 1.0f, 0.4f, 1.0f },
                          f32 durationSeconds = 0.0f);
        void DrawDebugBox(const glm::vec3& center, const glm::vec3& halfExtents,
                          const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                          const glm::vec4& color = { 1.0f, 0.8f, 0.2f, 1.0f },
                          f32 durationSeconds = 0.0f);
        void DrawDebugSphere(const glm::vec3& center, f32 radius,
                             const glm::vec4& color = { 0.3f, 0.8f, 1.0f, 1.0f },
                             f32 durationSeconds = 0.0f, i32 segments = 16);
        void DrawDebugCapsule(const glm::vec3& baseCenter, const glm::vec3& tipCenter, f32 radius,
                              const glm::vec4& color = { 0.8f, 0.4f, 1.0f, 1.0f },
                              f32 durationSeconds = 0.0f, i32 segments = 12);
        void TickDebugDraws(f32 deltaTimeSeconds);
        void ClearDebugDraws();
        u32 GetActiveDebugDrawCount() const;
        u64 GetJobHighWaterMark() const { return m_JobSystem ? m_JobSystem->GetAllocatedHighWaterMark() : 0; }

        // Unified shape-cached body creation & legacy primitive convenience forwards
        PhysicsBodyHandle CreateBody(const BodyDesc& desc);
        JPH::ShapeRefC RestoreCookedShape(std::string_view vfsPath,
                                            const ShapeDesc* overrideDesc = nullptr,
                                            std::string* outDiagnostic = nullptr) const;
        bool BatchReadBodyPoses(std::span<const PhysicsBodyHandle> bodies, std::span<BodyPoseResult> outPoses) const;

        PhysicsShapeCache& GetShapeCache() { return m_ShapeCache; }
        const PhysicsShapeCache& GetShapeCache() const { return m_ShapeCache; }
        PhysicsShapeCacheStats GetShapeCacheStats() const { return m_ShapeCache.GetStats(); }

        BodyID CreateBox(const BoxBodyProps& props);
        BodyID CreateBox(const glm::vec3& position, const glm::vec3& halfExtent, bool isDynamic = true, f32 friction = 0.5f, f32 restitution = 0.0f, f32 mass = 0.0f);

        BodyID CreateSphere(const SphereBodyProps& props);
        BodyID CreateSphere(const glm::vec3& position, f32 radius, bool isDynamic = true, f32 friction = 0.5f, f32 restitution = 0.0f, f32 mass = 0.0f);

        BodyID CreateCylinder(const CylinderBodyProps& props);
        BodyID CreateCylinder(const glm::vec3& position, f32 halfHeight, f32 radius, bool isDynamic = true, f32 friction = 0.5f, f32 restitution = 0.0f, f32 mass = 0.0f);

        BodyID CreateCone(const ConeBodyProps& props);
        BodyID CreateCone(const glm::vec3& position, f32 halfHeight, f32 radius, bool isDynamic = true, f32 friction = 0.5f, f32 restitution = 0.0f, f32 mass = 0.0f);

        BodyID CreatePlane(const PlaneBodyProps& props);
        BodyID CreatePlane(const glm::vec3& position, const glm::vec3& normal = glm::vec3(0.0f, 1.0f, 0.0f), f32 halfExtent = 100.0f, f32 friction = 0.6f, f32 restitution = 0.0f);

        void DestroyBody(BodyID bodyID);
        void OptimizeBroadPhase();

        // Transform and motion queries / mutations
        glm::vec3 GetBodyPosition(BodyID bodyID) const;
        glm::vec3 GetCenterOfMassPosition(BodyID bodyID) const;
        glm::quat GetBodyRotation(BodyID bodyID) const;
        glm::mat4 GetBodyTransform(BodyID bodyID) const;

        void SetBodyPositionAndRotation(BodyID bodyID, const glm::vec3& position, const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f), bool activate = true);
        void MoveKinematic(BodyID bodyID, const glm::vec3& targetPosition, const glm::quat& targetRotation, f32 deltaTime);
        glm::vec3 GetLinearVelocity(BodyID bodyID) const;
        glm::vec3 GetAngularVelocity(BodyID bodyID) const;
        glm::vec3 GetPointVelocity(BodyID bodyID, const glm::vec3& worldPosition) const;
        void SetLinearVelocity(BodyID bodyID, const glm::vec3& velocity);
        void SetAngularVelocity(BodyID bodyID, const glm::vec3& velocity);

        void AddForce(BodyID bodyID, const glm::vec3& force);
        void AddForceAtPosition(BodyID bodyID, const glm::vec3& force, const glm::vec3& worldPosition);
        void AddTorque(BodyID bodyID, const glm::vec3& torque);
        void AddLinearImpulse(BodyID bodyID, const glm::vec3& impulse);
        void AddImpulseAtPosition(BodyID bodyID, const glm::vec3& impulse, const glm::vec3& worldPosition);
        void AddAngularImpulse(BodyID bodyID, const glm::vec3& angularImpulse);

        bool IsBodyAlive(BodyID bodyID) const;
        bool IsBodyValid(BodyID bodyID) const { return IsBodyInSimulation(bodyID); }
        bool IsBodyInSimulation(BodyID bodyID) const;
        bool SetBodyInSimulation(BodyID bodyID, bool inSimulation, bool activate = true);
        void QueueForce(BodyID bodyID, const glm::vec3& force);
        void QueueForceAtPosition(BodyID bodyID, const glm::vec3& force, const glm::vec3& worldPosition);
        void QueueTorque(BodyID bodyID, const glm::vec3& torque);
        void QueueLinearImpulse(BodyID bodyID, const glm::vec3& impulse);
        void QueueImpulseAtPosition(BodyID bodyID, const glm::vec3& impulse, const glm::vec3& worldPosition);
        void QueueAngularImpulse(BodyID bodyID, const glm::vec3& angularImpulse);
        void ClearQueuedImpulses(BodyID bodyID);
        size_t GetPendingImpulseCount() const;
        void GetActiveBodyIDs(std::vector<BodyID>& outBodies) const;
        void DrainJustDeactivatedBodies(std::vector<BodyID>& outBodies);
        void SetBodyLayer(BodyID bodyID, u8 layerIndex, bool isDynamic);
        bool UpdateBodyProperties(BodyID bodyID, const BodyPropertiesDesc& desc);
        void SetBodyGravityFactor(BodyID bodyID, f32 gravityFactor);
        bool GetBodyAllowSleeping(BodyID bodyID) const;
        void SetBodyAllowSleeping(BodyID bodyID, bool allowSleeping);
        void SetLayerCollisionMatrix(const LayerCollisionMatrix& matrix);
        const LayerCollisionMatrix& GetLayerCollisionMatrix() const { return m_LayerMatrix; }

        void DrainContactEvents(std::vector<PhysicsContactEvent>& outEvents);
        void SetContactValidateCallback(ContactValidateCallback callback);
        void ClearContactValidateCallback();
        JPH::ValidateResult ValidateContact(const PhysicsContactValidateQuery& query) const;
        PhysicsContactCollector& GetContactCollector() { return m_ContactCollector; }
        const PhysicsContactCollector& GetContactCollector() const { return m_ContactCollector; }
        bool IsActive(BodyID bodyID) const;
        void ActivateBody(BodyID bodyID);
        void DeactivateBody(BodyID bodyID);

        // Jolt-free PhysicsBodyHandle helpers and overloads for UI/Scene/Editor callers
        bool IsBodyDynamic(BodyID bodyID) const;
        bool IsBodyDynamic(PhysicsBodyHandle handle) const;
        bool SetBodyMotionType(BodyID bodyID, bool isDynamic, bool isKinematic = false, bool activate = false);
        bool SetBodyMotionType(PhysicsBodyHandle handle, bool isDynamic, bool isKinematic = false, bool activate = false);
        f32 GetBodyFriction(BodyID bodyID) const;
        f32 GetBodyFriction(PhysicsBodyHandle handle) const;
        f32 GetBodyRestitution(BodyID bodyID) const;
        f32 GetBodyRestitution(PhysicsBodyHandle handle) const;
        f32 GetBodyMass(BodyID bodyID) const;
        f32 GetBodyMass(PhysicsBodyHandle handle) const;
        bool DoesBodyMaterialMatch(PhysicsBodyHandle handle, const PhysicsMaterial& mat, u64 assetID = 0) const;
        bool IsCompoundBody(PhysicsBodyHandle handle) const;
        u32 GetCompoundSubShapeCount(PhysicsBodyHandle handle) const;
        u32 GetCompoundSubShapeUserData(PhysicsBodyHandle handle, u32 subShapeIndex) const;
        bool AddCompoundSubShape(PhysicsBodyHandle handle, const CompoundSubShapeDesc& subShape);
        bool RemoveCompoundSubShape(PhysicsBodyHandle handle, u32 subShapeIndex);
        bool UpdateCompoundSubShapeTransform(PhysicsBodyHandle handle,
                                             u32 subShapeIndex,
                                             const glm::vec3& offset,
                                             const glm::quat& rotation);

        void DestroyBody(PhysicsBodyHandle handle);
        glm::vec3 GetBodyPosition(PhysicsBodyHandle handle) const;
        glm::vec3 GetCenterOfMassPosition(PhysicsBodyHandle handle) const;
        glm::quat GetBodyRotation(PhysicsBodyHandle handle) const;
        glm::mat4 GetBodyTransform(PhysicsBodyHandle handle) const;
        void SetBodyPositionAndRotation(PhysicsBodyHandle handle, const glm::vec3& position, const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f), bool activate = true);
        void MoveKinematic(PhysicsBodyHandle handle, const glm::vec3& targetPosition, const glm::quat& targetRotation, f32 deltaTime);
        glm::vec3 GetLinearVelocity(PhysicsBodyHandle handle) const;
        glm::vec3 GetAngularVelocity(PhysicsBodyHandle handle) const;
        glm::vec3 GetPointVelocity(PhysicsBodyHandle handle, const glm::vec3& worldPosition) const;
        void SetLinearVelocity(PhysicsBodyHandle handle, const glm::vec3& velocity);
        void SetAngularVelocity(PhysicsBodyHandle handle, const glm::vec3& velocity);
        void AddForce(PhysicsBodyHandle handle, const glm::vec3& force);
        void AddForceAtPosition(PhysicsBodyHandle handle, const glm::vec3& force, const glm::vec3& worldPosition);
        void AddTorque(PhysicsBodyHandle handle, const glm::vec3& torque);
        void AddLinearImpulse(PhysicsBodyHandle handle, const glm::vec3& impulse);
        void AddImpulseAtPosition(PhysicsBodyHandle handle, const glm::vec3& impulse, const glm::vec3& worldPosition);
        void AddAngularImpulse(PhysicsBodyHandle handle, const glm::vec3& angularImpulse);
        bool IsBodyAlive(PhysicsBodyHandle handle) const;
        bool IsBodyValid(PhysicsBodyHandle handle) const;
        bool IsBodyInSimulation(PhysicsBodyHandle handle) const;
        bool SetBodyInSimulation(PhysicsBodyHandle handle, bool inSimulation, bool activate = true);
        void QueueForce(PhysicsBodyHandle handle, const glm::vec3& force);
        void QueueForceAtPosition(PhysicsBodyHandle handle, const glm::vec3& force, const glm::vec3& worldPosition);
        void QueueTorque(PhysicsBodyHandle handle, const glm::vec3& torque);
        void QueueLinearImpulse(PhysicsBodyHandle handle, const glm::vec3& impulse);
        void QueueImpulseAtPosition(PhysicsBodyHandle handle, const glm::vec3& impulse, const glm::vec3& worldPosition);
        void QueueAngularImpulse(PhysicsBodyHandle handle, const glm::vec3& angularImpulse);
        void ClearQueuedImpulses(PhysicsBodyHandle handle);
        void SetBodyLayer(PhysicsBodyHandle handle, u8 layerIndex, bool isDynamic);
        bool UpdateBodyProperties(PhysicsBodyHandle handle, const BodyPropertiesDesc& desc);
        void SetBodyGravityFactor(PhysicsBodyHandle handle, f32 gravityFactor);
        bool GetBodyAllowSleeping(PhysicsBodyHandle handle) const;
        void SetBodyAllowSleeping(PhysicsBodyHandle handle, bool allowSleeping);
        bool IsActive(PhysicsBodyHandle handle) const;
        void ActivateBody(PhysicsBodyHandle handle);
        void DeactivateBody(PhysicsBodyHandle handle);

        // Raycasting & Shape Queries
        bool CastRay(const glm::vec3& origin,
                     const glm::vec3& direction,
                     f32 maxDistance,
                     RayCastHit& outHit,
                     u32 layerMask = 0xFFFFFFFFu,
                     bool ignoreTriggers = true,
                     BodyID ignoreBody = BodyID(),
                     std::span<const BodyID> additionalIgnoredBodies = {}) const;

        bool CastRay(const glm::vec3& origin,
                     const glm::vec3& direction,
                     f32 maxDistance,
                     RayCastHit& outHit,
                     const PhysicsQueryFilter& filter) const;

        bool CastRayAll(const glm::vec3& origin,
                        const glm::vec3& direction,
                        f32 maxDistance,
                        std::vector<RayCastHit>& outHits,
                        const PhysicsQueryFilter& filter = {}) const;

        bool CastRayAny(const glm::vec3& origin,
                        const glm::vec3& direction,
                        f32 maxDistance,
                        const PhysicsQueryFilter& filter = {}) const;

        bool SphereCast(const glm::vec3& origin,
                        f32 radius,
                        const glm::vec3& direction,
                        f32 maxDistance,
                        RayCastHit& outHit,
                        u32 layerMask = 0xFFFFFFFFu,
                        bool ignoreTriggers = true,
                        BodyID ignoreBody = BodyID(),
                        std::span<const BodyID> additionalIgnoredBodies = {}) const;

        bool SphereCast(const glm::vec3& origin,
                        f32 radius,
                        const glm::vec3& direction,
                        f32 maxDistance,
                        RayCastHit& outHit,
                        const PhysicsQueryFilter& filter) const;

        bool SphereCastAll(const glm::vec3& origin,
                           f32 radius,
                           const glm::vec3& direction,
                           f32 maxDistance,
                           std::vector<RayCastHit>& outHits,
                           const PhysicsQueryFilter& filter = {}) const;

        bool BoxCast(const glm::vec3& center,
                     const glm::vec3& halfExtents,
                     const glm::quat& orientation,
                     const glm::vec3& direction,
                     f32 maxDistance,
                     RayCastHit& outHit,
                     const PhysicsQueryFilter& filter = {}) const;

        bool BoxCastAll(const glm::vec3& center,
                        const glm::vec3& halfExtents,
                        const glm::quat& orientation,
                        const glm::vec3& direction,
                        f32 maxDistance,
                        std::vector<RayCastHit>& outHits,
                        const PhysicsQueryFilter& filter = {}) const;

        bool CapsuleCast(const glm::vec3& center,
                         f32 radius,
                         f32 halfHeight,
                         const glm::quat& orientation,
                         const glm::vec3& direction,
                         f32 maxDistance,
                         RayCastHit& outHit,
                         const PhysicsQueryFilter& filter = {}) const;

        bool CapsuleCastAll(const glm::vec3& center,
                            f32 radius,
                            f32 halfHeight,
                            const glm::quat& orientation,
                            const glm::vec3& direction,
                            f32 maxDistance,
                            std::vector<RayCastHit>& outHits,
                            const PhysicsQueryFilter& filter = {}) const;

        bool OverlapSphere(const glm::vec3& center,
                           f32 radius,
                           std::vector<BodyID>& outBodies,
                           u32 layerMask = 0xFFFFFFFFu,
                           bool ignoreTriggers = true,
                           BodyID ignoreBody = BodyID(),
                           std::span<const BodyID> additionalIgnoredBodies = {}) const;

        bool OverlapSphere(const glm::vec3& center,
                           f32 radius,
                           std::vector<PhysicsOverlapHit>& outHits,
                           const PhysicsQueryFilter& filter) const;

        bool OverlapBox(const glm::vec3& center,
                        const glm::vec3& halfExtents,
                        const glm::quat& orientation,
                        std::vector<PhysicsOverlapHit>& outHits,
                        const PhysicsQueryFilter& filter = {}) const;

        bool OverlapCapsule(const glm::vec3& center,
                            f32 radius,
                            f32 halfHeight,
                            const glm::quat& orientation,
                            std::vector<PhysicsOverlapHit>& outHits,
                            const PhysicsQueryFilter& filter = {}) const;

        bool CollidePoint(const glm::vec3& point,
                          std::vector<PhysicsOverlapHit>& outHits,
                          const PhysicsQueryFilter& filter = {}) const;

        bool ClosestPoint(const glm::vec3& point,
                          f32 maxDistance,
                          RayCastHit& outHit,
                          const PhysicsQueryFilter& filter = {}) const;

        // Scene statistics & step telemetry
        u32 GetNumBodies() const;
        u32 GetNumActiveBodies() const;
        u64 GetCookedShapeRestoreCount() const { return m_CookedShapeRestores.load(std::memory_order_relaxed); }
        const PhysicsStepTelemetry& GetLastStepTelemetry() const { return m_StepTelemetry; }
        void ResetStepTelemetry() {
            m_StepTelemetry = {};
            m_StepTelemetry.CookedShapeRestores = m_CookedShapeRestores.load(std::memory_order_relaxed);
            m_LastErrorLogStep.fill(0);
        }

        // Raw Jolt accessors
        JPH::PhysicsSystem& GetSystem() { return m_PhysicsSystem; }
        const JPH::PhysicsSystem& GetSystem() const { return m_PhysicsSystem; }

        JPH::BodyInterface& GetBodyInterface() { return m_PhysicsSystem.GetBodyInterface(); }
        const JPH::BodyInterface& GetBodyInterface() const { return m_PhysicsSystem.GetBodyInterface(); }

        // Constraints & Step Listeners
        void AddConstraint(JPH::Constraint* constraint);
        void RemoveConstraint(JPH::Constraint* constraint);
        PhysicsConstraintHandle CreateFixedConstraint(const FixedConstraintDesc& desc);
        PhysicsConstraintHandle CreateHingeConstraint(const HingeConstraintDesc& desc);
        PhysicsConstraintHandle CreateSliderConstraint(const SliderConstraintDesc& desc);
        PhysicsConstraintHandle CreateDistanceConstraint(const DistanceConstraintDesc& desc);
        PhysicsConstraintHandle CreateConeTwistConstraint(const ConeTwistConstraintDesc& desc);
        PhysicsConstraintHandle CreateSixDOFConstraint(const SixDOFConstraintDesc& desc);
        bool IsConstraintValid(PhysicsConstraintHandle handle) const;
        bool DestroyConstraint(PhysicsConstraintHandle handle);
        bool SetHingeConstraintMotor(PhysicsConstraintHandle handle,
                                     u8 motorMode,
                                     f32 targetVelocityRadPerSec,
                                     f32 targetAngleRad,
                                     f32 springFrequency,
                                     f32 springDamping,
                                     f32 maxMotorTorque);
        bool SetSliderConstraintMotor(PhysicsConstraintHandle handle,
                                      bool enabled,
                                      bool positionMode,
                                      f32 targetVelocity,
                                      f32 targetPosition,
                                      f32 springFrequency,
                                      f32 springDamping,
                                      f32 maxMotorForce);
        ConstraintImpulseInfo GetConstraintImpulse(PhysicsConstraintHandle handle, f32 fixedDt) const;

        void AddStepListener(JPH::PhysicsStepListener* listener);
        void RemoveStepListener(JPH::PhysicsStepListener* listener);

        void SetGravity(const glm::vec3& gravity);
        glm::vec3 GetGravity() const;

        JobSystemEnkiTS* GetJobSystem() { return m_JobSystem.get(); }
        const JobSystemEnkiTS* GetJobSystem() const { return m_JobSystem.get(); }

        JPH::TempAllocator* GetTempAllocator() { return m_TempAllocator.get(); }
        const JPH::TempAllocator* GetTempAllocator() const { return m_TempAllocator.get(); }

        std::weak_ptr<std::atomic<bool>> GetAliveToken() const { return m_AliveToken; }
        u32 AllocateCollisionGroupID() { return m_NextCollisionGroupID.fetch_add(1u, std::memory_order_relaxed); }

        /// Serializes full deterministic Jolt PhysicsSystem state (bodies, contacts, constraints, warm-start impulses).
        bool SaveState(std::vector<u8>& outBytes) const;

        /// Restores full PhysicsSystem state captured by SaveState(). Returns false if deserialization fails.
        bool RestoreState(std::span<const u8> bytes);

        static bool IsDoublePrecisionEnabled();
        static bool IsDeterministicBuildEnabled();

    private:
        enum class PendingActionKind : u8 {
            Force = 0,
            ForceAtPosition,
            Torque,
            LinearImpulse,
            ImpulseAtPosition,
            AngularImpulse
        };

        struct PendingImpulse {
            BodyID Body;
            glm::vec3 Impulse{ 0.0f };
            glm::vec3 WorldPosition{ 0.0f };
            PendingActionKind Kind = PendingActionKind::LinearImpulse;
        };

        void EnqueueAction(BodyID bodyID,
                           PendingActionKind kind,
                           const glm::vec3& value,
                           const glm::vec3& worldPosition = glm::vec3(0.0f));
        void ApplyQueuedImpulses();

        class ActivationListener final : public JPH::BodyActivationListener {
        public:
            void OnBodyActivated(const JPH::BodyID&, JPH::uint64) override {}
            void OnBodyDeactivated(const JPH::BodyID& bodyID, JPH::uint64) override {
                std::lock_guard<std::mutex> lock(Mutex);
                JustDeactivated.push_back(bodyID);
            }
            void Drain(std::vector<BodyID>& output) {
                std::lock_guard<std::mutex> lock(Mutex);
                output.insert(output.end(), JustDeactivated.begin(), JustDeactivated.end());
                JustDeactivated.clear();
            }
        private:
            std::mutex Mutex;
            std::vector<BodyID> JustDeactivated;
        };

        PhysicsSettings m_Settings;

        // Jolt physics memory & unified job system
        std::unique_ptr<JPH::TempAllocatorImplWithMallocFallback> m_TempAllocator;
        std::unique_ptr<JobSystemEnkiTS> m_JobSystem;

        // Broadphase and collision filters
        LayerCollisionMatrix m_LayerMatrix;
        BPLayerInterfaceImpl m_BPLayerInterface;
        ObjectVsBroadPhaseLayerFilterImpl m_ObjectVsBPFilter;
        ObjectLayerPairFilterImpl m_ObjectLayerFilter;
        PhysicsContactCollector m_ContactCollector;
        PhysicsShapeCache m_ShapeCache;

        // Main Physics System
        JPH::PhysicsSystem m_PhysicsSystem;
        ActivationListener m_ActivationListener;
        mutable JPH::BodyIDVector m_ActiveBodyIDs;
        mutable std::mutex m_ImpulseMutex;
        std::vector<PendingImpulse> m_PendingImpulses;
        std::atomic<bool> m_IsStepping{ false };
        std::shared_ptr<std::atomic<bool>> m_AliveToken = std::make_shared<std::atomic<bool>>(true);
        std::atomic<u32> m_NextCollisionGroupID{ 100000u };
        mutable std::atomic<u64> m_CookedShapeRestores{ 0 };
        mutable PhysicsStepTelemetry m_StepTelemetry{};
        std::array<u64, 3> m_LastErrorLogStep{};
        mutable std::mutex m_DebugDrawMutex;
        std::vector<PhysicsDebugPrimitiveLine> m_DebugDrawPrimitives;
        mutable std::vector<PhysicsDebugContactSample> m_DebugContactScratch;

        struct ConstraintStorage;
        std::unique_ptr<ConstraintStorage> m_ConstraintStorage;

        void RemoveConstraintsReferencingBody(BodyID bodyID);
        void RefreshConstraintCollisionGroups();
        PhysicsConstraintHandle StoreConstraintSlot(void* constraintPtr,
                                                    PhysicsConstraintKind kind,
                                                    BodyID bodyA,
                                                    BodyID bodyB,
                                                    bool collideConnected);
    };

}
