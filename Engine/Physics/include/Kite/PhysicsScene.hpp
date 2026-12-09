#pragma once
#include <Kite/Export.hpp>
#include <Kite/PhysicsDrawSettings.hpp>
#include <Kite/PhysicsHandles.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/PhysicsScalePreset.hpp>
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

    class TrackedTempAllocator;

    struct PhysicsSettings {
        PhysicsWorldScalePreset ScalePreset = PhysicsWorldScalePreset::Standard;
        u32 MaxBodies = 10240;
        u32 NumBodyMutexes = 0;
        u32 MaxBodyPairs = 65536;
        u32 MaxContactConstraints = 20480;
        u32 TempAllocatorSizeMB = 32;
        glm::vec3 Gravity{ 0.0f, -9.81f, 0.0f };
        i32 DefaultCollisionSteps = 1;
        u32 NumVelocitySteps = 10;
        u32 NumPositionSteps = 2;
        f32 BounceVelocityThreshold = 1.0f;
        f32 PenetrationSlop = 0.02f;
        bool AllowSleepingByDefault = true;
        bool DeterministicSimulation = true;

        void ApplyScalePreset(PhysicsWorldScalePreset preset) noexcept {
            ScalePreset = preset;
            if (preset == PhysicsWorldScalePreset::Custom) {
                return;
            }
            const PhysicsScaleBudget budget = GetPhysicsScaleBudget(preset);
            MaxBodies = budget.MaxBodies;
            MaxBodyPairs = budget.MaxBodyPairs;
            MaxContactConstraints = budget.MaxContactConstraints;
            TempAllocatorSizeMB = budget.TempAllocatorSizeMB;
        }
    };

    struct StaticHeightFieldBodyDesc {
        glm::vec3 Position{ 0.0f };
        glm::vec3 Scale{ 1.0f, 1.0f, 1.0f };
        u32 SampleCount = 0;
        f32 MinHeight = -1000.0f;
        f32 MaxHeight = 1000.0f;
        f32 ActiveEdgeCosThreshold = 0.9659258f; // cos(15 deg) for smooth cross-chunk wheel traversal
        std::span<const f32> Heights{};
        std::span<const u8> HoleMask{};
        std::span<const u8> MaterialIndices{};
        std::span<const u32> SurfaceTagIds{};
        f32 Friction = 0.6f;
        f32 Restitution = 0.0f;
        u8 LayerIndex = 0;
        u64 UserData = 0;
    };

    struct StaticMeshBodyDesc {
        glm::vec3 Position{ 0.0f };
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        std::span<const glm::vec3> Vertices{};
        std::span<const u32> Indices{};
        std::span<const u32> PerTriangleSurfaceTagIds{};
        f32 ActiveEdgeCosThreshold = 0.9659258f;
        f32 Friction = 0.6f;
        f32 Restitution = 0.0f;
        u8 LayerIndex = 0;
        bool IsTrigger = false;
        u64 UserData = 0;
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

    struct PhysicsTempAllocatorStats {
        u64 CurrentBytes = 0;
        u64 PeakBytes = 0;
        u64 CapacityBytes = 0;
        u64 MallocFallbackCount = 0;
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

    struct RayCastHitD {
        BodyID HitBodyID;
        glm::dvec3 Position{ 0.0 };
        glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
        double Distance = 0.0;
        f32 Fraction = 0.0f;
        u32 SubShapeIndex = 0;
        u32 SurfaceTagId = 0;
        bool IsTrigger = false;
    };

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
        bool IsDebris = false;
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
        bool IsDebris = false;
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
        bool IsDebris = false;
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
        bool IsDebris = false;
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
        bool IsDebris = false;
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
        glm::dvec3 PositionD{ 0.0 };
        bool UseDoublePosition = false;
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
        bool IsDebris = false;
        u64 UserData = 0;
        std::string SurfaceTag;
        std::span<const glm::vec3> MeshVertices;
        std::span<const u32> MeshIndices;
        std::vector<CompoundSubShapeDesc> CompoundSubShapes;
        bool MutableCompound = false;

        KITE_API static u64 ComputeGeometryHash(std::span<const glm::vec3> vertices, std::span<const u32> indices);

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
        glm::dvec3 PositionD{ 0.0 };
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        bool Valid = false;
    };

    struct WindBodyForceEntry {
        PhysicsBodyHandle Body;
        f32 DragCoefficient = 1.0f;
    };

    struct PhysicsDebugLineSegment {
        glm::vec3 From{ 0.0f };
        glm::vec3 To{ 0.0f };
        glm::vec4 Color{ 1.0f };
    };

    class PhysicsScene {
    public:
        KITE_API PhysicsScene(const PhysicsSettings& settings = PhysicsSettings());
        KITE_API ~PhysicsScene();

        // Step simulation by delta time (collisionSteps < 0 uses PhysicsSettings::DefaultCollisionSteps)
        KITE_API void Step(Timestep ts, i32 collisionSteps = -1);
        const PhysicsSettings& GetSettings() const { return m_Settings; }

        // Emit vendor debug primitives into a caller-owned consumer, without graphics dependencies.
        KITE_API void DrawDebug(JPH::DebugRenderer& renderer, const PhysicsDrawSettings& settings = PhysicsDrawSettings());
        KITE_API void CollectDebugLines(std::vector<PhysicsDebugLineSegment>& outLines,
                                        const glm::vec3& cameraPos,
                                        const PhysicsDrawSettings& settings = PhysicsDrawSettings());

        KITE_API static bool IsDebugToolsEnabled();
        KITE_API void DrawDebugLine(const glm::vec3& from, const glm::vec3& to,
                           const glm::vec4& color = { 0.0f, 1.0f, 1.0f, 1.0f },
                           f32 durationSeconds = 0.0f);
        KITE_API void DrawDebugRay(const glm::vec3& origin, const glm::vec3& direction, f32 length,
                          const glm::vec4& color = { 0.2f, 1.0f, 0.4f, 1.0f },
                          f32 durationSeconds = 0.0f);
        KITE_API void DrawDebugBox(const glm::vec3& center, const glm::vec3& halfExtents,
                          const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                          const glm::vec4& color = { 1.0f, 0.8f, 0.2f, 1.0f },
                          f32 durationSeconds = 0.0f);
        KITE_API void DrawDebugSphere(const glm::vec3& center, f32 radius,
                             const glm::vec4& color = { 0.3f, 0.8f, 1.0f, 1.0f },
                             f32 durationSeconds = 0.0f, i32 segments = 16);
        KITE_API void DrawDebugCapsule(const glm::vec3& baseCenter, const glm::vec3& tipCenter, f32 radius,
                              const glm::vec4& color = { 0.8f, 0.4f, 1.0f, 1.0f },
                              f32 durationSeconds = 0.0f, i32 segments = 12);
        KITE_API void TickDebugDraws(f32 deltaTimeSeconds);
        KITE_API void ClearDebugDraws();
        KITE_API u32 GetActiveDebugDrawCount() const;
        u64 GetJobHighWaterMark() const { return m_JobSystem ? m_JobSystem->GetAllocatedHighWaterMark() : 0; }

        // Unified shape-cached body creation & legacy primitive convenience forwards
        KITE_API PhysicsBodyHandle CreateBody(const BodyDesc& desc);
        KITE_API JPH::ShapeRefC RestoreCookedShape(std::string_view vfsPath,
                                            const ShapeDesc* overrideDesc = nullptr,
                                            std::string* outDiagnostic = nullptr) const;
        KITE_API bool BatchReadBodyPoses(std::span<const PhysicsBodyHandle> bodies, std::span<BodyPoseResult> outPoses) const;

        PhysicsShapeCache& GetShapeCache() { return m_ShapeCache; }
        const PhysicsShapeCache& GetShapeCache() const { return m_ShapeCache; }
        PhysicsShapeCacheStats GetShapeCacheStats() const { return m_ShapeCache.GetStats(); }

        KITE_API BodyID CreateBox(const BoxBodyProps& props);
        KITE_API BodyID CreateBox(const glm::vec3& position, const glm::vec3& halfExtent, bool isDynamic = true, f32 friction = 0.5f, f32 restitution = 0.0f, f32 mass = 0.0f);

        KITE_API BodyID CreateSphere(const SphereBodyProps& props);
        KITE_API BodyID CreateSphere(const glm::vec3& position, f32 radius, bool isDynamic = true, f32 friction = 0.5f, f32 restitution = 0.0f, f32 mass = 0.0f);

        KITE_API BodyID CreateCylinder(const CylinderBodyProps& props);
        KITE_API BodyID CreateCylinder(const glm::vec3& position, f32 halfHeight, f32 radius, bool isDynamic = true, f32 friction = 0.5f, f32 restitution = 0.0f, f32 mass = 0.0f);

        KITE_API BodyID CreateCone(const ConeBodyProps& props);
        KITE_API BodyID CreateCone(const glm::vec3& position, f32 halfHeight, f32 radius, bool isDynamic = true, f32 friction = 0.5f, f32 restitution = 0.0f, f32 mass = 0.0f);

        KITE_API BodyID CreatePlane(const PlaneBodyProps& props);
        KITE_API BodyID CreatePlane(const glm::vec3& position, const glm::vec3& normal = glm::vec3(0.0f, 1.0f, 0.0f), f32 halfExtent = 100.0f, f32 friction = 0.6f, f32 restitution = 0.0f);

        KITE_API void DestroyBody(BodyID bodyID);
        KITE_API void MarkBroadPhaseDirty();
        KITE_API bool FlushBroadPhaseIfDirty();
        KITE_API void OptimizeBroadPhase();
        u64 GetBroadPhaseOptimizeCount() const { return m_BroadPhaseOptimizeCount.load(std::memory_order_acquire); }
        KITE_API u32 ApplyWindForcesBatch(std::span<const WindBodyForceEntry> entries,
                                          const std::function<glm::vec3(const glm::vec3&)>& sampleWindVelocityFn,
                                          f32 wakeForceThreshold = 0.5f,
                                          f32 maxWindDragForce = 1.0e5f);

        // Transform and motion queries / mutations
        KITE_API glm::vec3 GetBodyPosition(BodyID bodyID) const;
        KITE_API glm::dvec3 GetBodyPositionD(BodyID bodyID) const;
        KITE_API glm::vec3 GetCenterOfMassPosition(BodyID bodyID) const;
        KITE_API glm::quat GetBodyRotation(BodyID bodyID) const;
        KITE_API glm::mat4 GetBodyTransform(BodyID bodyID) const;

        KITE_API void SetBodyPositionAndRotation(BodyID bodyID, const glm::vec3& position, const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f), bool activate = true);
        KITE_API void SetBodyPositionAndRotationD(BodyID bodyID, const glm::dvec3& position, const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f), bool activate = true);
        KITE_API void MoveKinematic(BodyID bodyID, const glm::vec3& targetPosition, const glm::quat& targetRotation, f32 deltaTime);
        KITE_API void MoveKinematicD(BodyID bodyID, const glm::dvec3& targetPosition, const glm::quat& targetRotation, f32 deltaTime);
        KITE_API glm::vec3 GetLinearVelocity(BodyID bodyID) const;
        KITE_API glm::vec3 GetAngularVelocity(BodyID bodyID) const;
        KITE_API glm::vec3 GetPointVelocity(BodyID bodyID, const glm::vec3& worldPosition) const;
        KITE_API void SetLinearVelocity(BodyID bodyID, const glm::vec3& velocity);
        KITE_API void SetAngularVelocity(BodyID bodyID, const glm::vec3& velocity);

        KITE_API void AddForce(BodyID bodyID, const glm::vec3& force);
        KITE_API void AddForceAtPosition(BodyID bodyID, const glm::vec3& force, const glm::vec3& worldPosition);
        KITE_API void AddTorque(BodyID bodyID, const glm::vec3& torque);
        KITE_API void AddLinearImpulse(BodyID bodyID, const glm::vec3& impulse);
        KITE_API void AddImpulseAtPosition(BodyID bodyID, const glm::vec3& impulse, const glm::vec3& worldPosition);
        KITE_API void AddAngularImpulse(BodyID bodyID, const glm::vec3& angularImpulse);

        KITE_API bool IsBodyAlive(BodyID bodyID) const;
        bool IsBodyValid(BodyID bodyID) const { return IsBodyInSimulation(bodyID); }
        KITE_API bool IsBodyInSimulation(BodyID bodyID) const;
        KITE_API bool SetBodyInSimulation(BodyID bodyID, bool inSimulation, bool activate = true);
        KITE_API void QueueForce(BodyID bodyID, const glm::vec3& force);
        KITE_API void QueueForceAtPosition(BodyID bodyID, const glm::vec3& force, const glm::vec3& worldPosition);
        KITE_API void QueueTorque(BodyID bodyID, const glm::vec3& torque);
        KITE_API void QueueLinearImpulse(BodyID bodyID, const glm::vec3& impulse);
        KITE_API void QueueImpulseAtPosition(BodyID bodyID, const glm::vec3& impulse, const glm::vec3& worldPosition);
        KITE_API void QueueAngularImpulse(BodyID bodyID, const glm::vec3& angularImpulse);
        KITE_API void ClearQueuedImpulses(BodyID bodyID);
        KITE_API size_t GetPendingImpulseCount() const;
        KITE_API void GetActiveBodyIDs(std::vector<BodyID>& outBodies) const;
        KITE_API void DrainJustDeactivatedBodies(std::vector<BodyID>& outBodies);
        KITE_API void SetBodyLayer(BodyID bodyID, u8 layerIndex, bool isDynamic);
        KITE_API bool UpdateBodyProperties(BodyID bodyID, const BodyPropertiesDesc& desc);
        KITE_API void SetBodyGravityFactor(BodyID bodyID, f32 gravityFactor);
        KITE_API bool GetBodyAllowSleeping(BodyID bodyID) const;
        KITE_API void SetBodyAllowSleeping(BodyID bodyID, bool allowSleeping);
        KITE_API void SetLayerCollisionMatrix(const LayerCollisionMatrix& matrix);
        const LayerCollisionMatrix& GetLayerCollisionMatrix() const { return m_LayerMatrix; }

        KITE_API void DrainContactEvents(std::vector<PhysicsContactEvent>& outEvents);
        KITE_API void SetContactValidateCallback(ContactValidateCallback callback);
        KITE_API void ClearContactValidateCallback();
        KITE_API JPH::ValidateResult ValidateContact(const PhysicsContactValidateQuery& query) const;
        PhysicsContactCollector& GetContactCollector() { return m_ContactCollector; }
        const PhysicsContactCollector& GetContactCollector() const { return m_ContactCollector; }
        KITE_API bool IsActive(BodyID bodyID) const;
        KITE_API void ActivateBody(BodyID bodyID);
        KITE_API void DeactivateBody(BodyID bodyID);

        // Jolt-free PhysicsBodyHandle helpers and overloads for UI/Scene/Editor callers
        KITE_API bool IsBodyDynamic(BodyID bodyID) const;
        KITE_API bool IsBodyDynamic(PhysicsBodyHandle handle) const;
        KITE_API bool SetBodyMotionType(BodyID bodyID, bool isDynamic, bool isKinematic = false, bool activate = false);
        KITE_API bool SetBodyMotionType(PhysicsBodyHandle handle, bool isDynamic, bool isKinematic = false, bool activate = false);
        KITE_API f32 GetBodyFriction(BodyID bodyID) const;
        KITE_API f32 GetBodyFriction(PhysicsBodyHandle handle) const;
        KITE_API f32 GetBodyRestitution(BodyID bodyID) const;
        KITE_API f32 GetBodyRestitution(PhysicsBodyHandle handle) const;
        KITE_API f32 GetBodyMass(BodyID bodyID) const;
        KITE_API f32 GetBodyMass(PhysicsBodyHandle handle) const;
        KITE_API bool DoesBodyMaterialMatch(PhysicsBodyHandle handle, const PhysicsMaterial& mat, u64 assetID = 0) const;
        KITE_API bool IsCompoundBody(PhysicsBodyHandle handle) const;
        KITE_API u32 GetCompoundSubShapeCount(PhysicsBodyHandle handle) const;
        KITE_API u32 GetCompoundSubShapeUserData(PhysicsBodyHandle handle, u32 subShapeIndex) const;
        KITE_API bool AddCompoundSubShape(PhysicsBodyHandle handle, const CompoundSubShapeDesc& subShape);
        KITE_API bool RemoveCompoundSubShape(PhysicsBodyHandle handle, u32 subShapeIndex);
        KITE_API bool UpdateCompoundSubShapeTransform(PhysicsBodyHandle handle,
                                             u32 subShapeIndex,
                                             const glm::vec3& offset,
                                             const glm::quat& rotation);

        KITE_API void DestroyBody(PhysicsBodyHandle handle);
        KITE_API PhysicsBodyHandle CreateStaticHeightFieldBody(const StaticHeightFieldBodyDesc& desc);
        KITE_API bool UpdateStaticHeightFieldRegion(PhysicsBodyHandle handle,
                                                    const StaticHeightFieldBodyDesc& desc,
                                                    u32 startX,
                                                    u32 startZ,
                                                    u32 sizeX,
                                                    u32 sizeZ);
        KITE_API bool QueueAsyncStaticHeightFieldRegion(PhysicsBodyHandle handle,
                                                         const StaticHeightFieldBodyDesc& desc,
                                                         u32 startX,
                                                         u32 startZ,
                                                         u32 sizeX,
                                                         u32 sizeZ);
        KITE_API u32 PumpAsyncStaticHeightFieldPatches(u32 maxApplyPerStep = 0u);
        KITE_API u32 WaitForAsyncHeightFieldPatches();
        KITE_API u32 GetPendingAsyncHeightFieldPatchCount() const noexcept;
        KITE_API u64 GetAsyncHeightFieldPatchesQueuedCount() const noexcept;
        KITE_API u64 GetAsyncHeightFieldPatchesAppliedCount() const noexcept;
        KITE_API PhysicsBodyHandle CreateStaticMeshBody(const StaticMeshBodyDesc& desc);
        KITE_API glm::vec3 GetBodyPosition(PhysicsBodyHandle handle) const;
        KITE_API glm::dvec3 GetBodyPositionD(PhysicsBodyHandle handle) const;
        KITE_API glm::vec3 GetCenterOfMassPosition(PhysicsBodyHandle handle) const;
        KITE_API glm::quat GetBodyRotation(PhysicsBodyHandle handle) const;
        KITE_API glm::mat4 GetBodyTransform(PhysicsBodyHandle handle) const;
        KITE_API void SetBodyPositionAndRotation(PhysicsBodyHandle handle, const glm::vec3& position, const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f), bool activate = true);
        KITE_API void SetBodyPositionAndRotationD(PhysicsBodyHandle handle, const glm::dvec3& position, const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f), bool activate = true);
        KITE_API void MoveKinematic(PhysicsBodyHandle handle, const glm::vec3& targetPosition, const glm::quat& targetRotation, f32 deltaTime);
        KITE_API void MoveKinematicD(PhysicsBodyHandle handle, const glm::dvec3& targetPosition, const glm::quat& targetRotation, f32 deltaTime);
        KITE_API glm::vec3 GetLinearVelocity(PhysicsBodyHandle handle) const;
        KITE_API glm::vec3 GetAngularVelocity(PhysicsBodyHandle handle) const;
        KITE_API glm::vec3 GetPointVelocity(PhysicsBodyHandle handle, const glm::vec3& worldPosition) const;
        KITE_API void SetLinearVelocity(PhysicsBodyHandle handle, const glm::vec3& velocity);
        KITE_API void SetAngularVelocity(PhysicsBodyHandle handle, const glm::vec3& velocity);
        KITE_API void AddForce(PhysicsBodyHandle handle, const glm::vec3& force);
        KITE_API void AddForceAtPosition(PhysicsBodyHandle handle, const glm::vec3& force, const glm::vec3& worldPosition);
        KITE_API void AddTorque(PhysicsBodyHandle handle, const glm::vec3& torque);
        KITE_API void AddLinearImpulse(PhysicsBodyHandle handle, const glm::vec3& impulse);
        KITE_API void AddImpulseAtPosition(PhysicsBodyHandle handle, const glm::vec3& impulse, const glm::vec3& worldPosition);
        KITE_API void AddAngularImpulse(PhysicsBodyHandle handle, const glm::vec3& angularImpulse);
        KITE_API bool IsBodyAlive(PhysicsBodyHandle handle) const;
        KITE_API bool IsBodyValid(PhysicsBodyHandle handle) const;
        KITE_API bool IsBodyInSimulation(PhysicsBodyHandle handle) const;
        KITE_API bool SetBodyInSimulation(PhysicsBodyHandle handle, bool inSimulation, bool activate = true);
        KITE_API void QueueForce(PhysicsBodyHandle handle, const glm::vec3& force);
        KITE_API void QueueForceAtPosition(PhysicsBodyHandle handle, const glm::vec3& force, const glm::vec3& worldPosition);
        KITE_API void QueueTorque(PhysicsBodyHandle handle, const glm::vec3& torque);
        KITE_API void QueueLinearImpulse(PhysicsBodyHandle handle, const glm::vec3& impulse);
        KITE_API void QueueImpulseAtPosition(PhysicsBodyHandle handle, const glm::vec3& impulse, const glm::vec3& worldPosition);
        KITE_API void QueueAngularImpulse(PhysicsBodyHandle handle, const glm::vec3& angularImpulse);
        KITE_API void ClearQueuedImpulses(PhysicsBodyHandle handle);
        KITE_API void SetBodyLayer(PhysicsBodyHandle handle, u8 layerIndex, bool isDynamic);
        KITE_API bool UpdateBodyProperties(PhysicsBodyHandle handle, const BodyPropertiesDesc& desc);
        KITE_API void SetBodyGravityFactor(PhysicsBodyHandle handle, f32 gravityFactor);
        KITE_API bool GetBodyAllowSleeping(PhysicsBodyHandle handle) const;
        KITE_API void SetBodyAllowSleeping(PhysicsBodyHandle handle, bool allowSleeping);
        KITE_API bool IsActive(PhysicsBodyHandle handle) const;
        KITE_API void ActivateBody(PhysicsBodyHandle handle);
        KITE_API void DeactivateBody(PhysicsBodyHandle handle);

        // Raycasting & Shape Queries
        KITE_API bool CastRay(const glm::vec3& origin,
                     const glm::vec3& direction,
                     f32 maxDistance,
                     RayCastHit& outHit,
                     u32 layerMask = 0xFFFFFFFFu,
                     bool ignoreTriggers = true,
                     BodyID ignoreBody = BodyID(),
                     std::span<const BodyID> additionalIgnoredBodies = {}) const;

        KITE_API bool CastRay(const glm::vec3& origin,
                     const glm::vec3& direction,
                     f32 maxDistance,
                     RayCastHit& outHit,
                     const PhysicsQueryFilter& filter) const;

        KITE_API bool CastRayD(const glm::dvec3& origin,
                      const glm::vec3& direction,
                      double maxDistance,
                      RayCastHitD& outHit,
                      const PhysicsQueryFilter& filter = {}) const;

        KITE_API bool CastRayAll(const glm::vec3& origin,
                        const glm::vec3& direction,
                        f32 maxDistance,
                        std::vector<RayCastHit>& outHits,
                        const PhysicsQueryFilter& filter = {}) const;

        KITE_API bool CastRayAny(const glm::vec3& origin,
                        const glm::vec3& direction,
                        f32 maxDistance,
                        const PhysicsQueryFilter& filter = {}) const;

        KITE_API bool SphereCast(const glm::vec3& origin,
                        f32 radius,
                        const glm::vec3& direction,
                        f32 maxDistance,
                        RayCastHit& outHit,
                        u32 layerMask = 0xFFFFFFFFu,
                        bool ignoreTriggers = true,
                        BodyID ignoreBody = BodyID(),
                        std::span<const BodyID> additionalIgnoredBodies = {}) const;

        KITE_API bool SphereCast(const glm::vec3& origin,
                        f32 radius,
                        const glm::vec3& direction,
                        f32 maxDistance,
                        RayCastHit& outHit,
                        const PhysicsQueryFilter& filter) const;

        KITE_API bool SphereCastAll(const glm::vec3& origin,
                           f32 radius,
                           const glm::vec3& direction,
                           f32 maxDistance,
                           std::vector<RayCastHit>& outHits,
                           const PhysicsQueryFilter& filter = {}) const;

        KITE_API bool BoxCast(const glm::vec3& center,
                     const glm::vec3& halfExtents,
                     const glm::quat& orientation,
                     const glm::vec3& direction,
                     f32 maxDistance,
                     RayCastHit& outHit,
                     const PhysicsQueryFilter& filter = {}) const;

        KITE_API bool BoxCastAll(const glm::vec3& center,
                        const glm::vec3& halfExtents,
                        const glm::quat& orientation,
                        const glm::vec3& direction,
                        f32 maxDistance,
                        std::vector<RayCastHit>& outHits,
                        const PhysicsQueryFilter& filter = {}) const;

        KITE_API bool CapsuleCast(const glm::vec3& center,
                         f32 radius,
                         f32 halfHeight,
                         const glm::quat& orientation,
                         const glm::vec3& direction,
                         f32 maxDistance,
                         RayCastHit& outHit,
                         const PhysicsQueryFilter& filter = {}) const;

        KITE_API bool CapsuleCastAll(const glm::vec3& center,
                            f32 radius,
                            f32 halfHeight,
                            const glm::quat& orientation,
                            const glm::vec3& direction,
                            f32 maxDistance,
                            std::vector<RayCastHit>& outHits,
                            const PhysicsQueryFilter& filter = {}) const;

        KITE_API bool OverlapSphere(const glm::vec3& center,
                           f32 radius,
                           std::vector<BodyID>& outBodies,
                           u32 layerMask = 0xFFFFFFFFu,
                           bool ignoreTriggers = true,
                           BodyID ignoreBody = BodyID(),
                           std::span<const BodyID> additionalIgnoredBodies = {}) const;

        KITE_API bool OverlapSphere(const glm::vec3& center,
                           f32 radius,
                           std::vector<PhysicsOverlapHit>& outHits,
                           const PhysicsQueryFilter& filter) const;

        KITE_API bool OverlapBox(const glm::vec3& center,
                        const glm::vec3& halfExtents,
                        const glm::quat& orientation,
                        std::vector<PhysicsOverlapHit>& outHits,
                        const PhysicsQueryFilter& filter = {}) const;

        KITE_API bool OverlapCapsule(const glm::vec3& center,
                            f32 radius,
                            f32 halfHeight,
                            const glm::quat& orientation,
                            std::vector<PhysicsOverlapHit>& outHits,
                            const PhysicsQueryFilter& filter = {}) const;

        KITE_API bool CollidePoint(const glm::vec3& point,
                          std::vector<PhysicsOverlapHit>& outHits,
                          const PhysicsQueryFilter& filter = {}) const;

        KITE_API bool ClosestPoint(const glm::vec3& point,
                          f32 maxDistance,
                          RayCastHit& outHit,
                          const PhysicsQueryFilter& filter = {}) const;

        // Scene statistics & step telemetry
        KITE_API u32 GetNumBodies() const;
        KITE_API u32 GetNumActiveBodies() const;
        KITE_API u32 GetActiveBroadPhaseQueryCount() const;
        KITE_API PhysicsTempAllocatorStats GetTempAllocatorStats() const;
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
        KITE_API void AddConstraint(JPH::Constraint* constraint);
        KITE_API void RemoveConstraint(JPH::Constraint* constraint);
        KITE_API PhysicsConstraintHandle CreateFixedConstraint(const FixedConstraintDesc& desc);
        KITE_API PhysicsConstraintHandle CreateHingeConstraint(const HingeConstraintDesc& desc);
        KITE_API PhysicsConstraintHandle CreateSliderConstraint(const SliderConstraintDesc& desc);
        KITE_API PhysicsConstraintHandle CreateDistanceConstraint(const DistanceConstraintDesc& desc);
        KITE_API PhysicsConstraintHandle CreateConeTwistConstraint(const ConeTwistConstraintDesc& desc);
        KITE_API PhysicsConstraintHandle CreateSixDOFConstraint(const SixDOFConstraintDesc& desc);
        KITE_API bool IsConstraintValid(PhysicsConstraintHandle handle) const;
        KITE_API bool DestroyConstraint(PhysicsConstraintHandle handle);
        KITE_API bool SetHingeConstraintMotor(PhysicsConstraintHandle handle,
                                     u8 motorMode,
                                     f32 targetVelocityRadPerSec,
                                     f32 targetAngleRad,
                                     f32 springFrequency,
                                     f32 springDamping,
                                     f32 maxMotorTorque);
        KITE_API bool SetSliderConstraintMotor(PhysicsConstraintHandle handle,
                                      bool enabled,
                                      bool positionMode,
                                      f32 targetVelocity,
                                      f32 targetPosition,
                                      f32 springFrequency,
                                      f32 springDamping,
                                      f32 maxMotorForce);
        KITE_API ConstraintImpulseInfo GetConstraintImpulse(PhysicsConstraintHandle handle, f32 fixedDt) const;

        KITE_API void AddStepListener(JPH::PhysicsStepListener* listener);
        KITE_API void RemoveStepListener(JPH::PhysicsStepListener* listener);

        KITE_API void SetGravity(const glm::vec3& gravity);
        KITE_API glm::vec3 GetGravity() const;

        JobSystemEnkiTS* GetJobSystem() { return m_JobSystem.get(); }
        const JobSystemEnkiTS* GetJobSystem() const { return m_JobSystem.get(); }

        KITE_API JPH::TempAllocator* GetTempAllocator();
        KITE_API const JPH::TempAllocator* GetTempAllocator() const;

        std::weak_ptr<std::atomic<bool>> GetAliveToken() const { return m_AliveToken; }
        u32 AllocateCollisionGroupID() { return m_NextCollisionGroupID.fetch_add(1u, std::memory_order_relaxed); }

        /// Serializes full deterministic Jolt PhysicsSystem state (bodies, contacts, constraints, warm-start impulses).
        KITE_API bool SaveState(std::vector<u8>& outBytes) const;

        /// Restores full PhysicsSystem state captured by SaveState(). Returns false if deserialization fails.
        KITE_API bool RestoreState(std::span<const u8> bytes);

        KITE_API static bool IsDoublePrecisionEnabled();
        KITE_API static bool IsDeterministicBuildEnabled();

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

        KITE_API void EnqueueAction(BodyID bodyID,
                           PendingActionKind kind,
                           const glm::vec3& value,
                           const glm::vec3& worldPosition = glm::vec3(0.0f));
        KITE_API void ApplyQueuedImpulses();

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
        std::unique_ptr<TrackedTempAllocator> m_TempAllocator;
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
        std::atomic<bool> m_BroadPhaseDirty{ false };
        std::atomic<u64> m_BroadPhaseOptimizeCount{ 0 };
        struct PendingWindWake {
            BodyID Body;
            glm::vec3 Force{ 0.0f };
        };
        std::vector<PendingWindWake> m_WindPendingWakeScratch;
        std::vector<BodyID> m_WindWakeIDsScratch;
        std::shared_ptr<std::atomic<bool>> m_AliveToken = std::make_shared<std::atomic<bool>>(true);
        std::atomic<u32> m_NextCollisionGroupID{ 100000u };
        mutable std::atomic<u64> m_CookedShapeRestores{ 0 };
        mutable std::atomic<u32> m_ActiveBroadPhaseQueries{ 0 };
        mutable PhysicsStepTelemetry m_StepTelemetry{};
        std::array<u64, 3> m_LastErrorLogStep{};
        mutable std::mutex m_DebugDrawMutex;
        std::vector<PhysicsDebugPrimitiveLine> m_DebugDrawPrimitives;
        mutable std::vector<PhysicsDebugContactSample> m_DebugContactScratch;

        struct ConstraintStorage;
        std::unique_ptr<ConstraintStorage> m_ConstraintStorage;

        struct AsyncHeightFieldPatchState;
        std::shared_ptr<AsyncHeightFieldPatchState> m_AsyncHeightFieldState;
        std::atomic<u64> m_AsyncHeightFieldPatchesQueued{ 0 };
        std::atomic<u64> m_AsyncHeightFieldPatchesApplied{ 0 };

        KITE_API void RemoveConstraintsReferencingBody(BodyID bodyID);
        KITE_API void RefreshConstraintCollisionGroups();
        KITE_API PhysicsConstraintHandle StoreConstraintSlot(void* constraintPtr,
                                                    PhysicsConstraintKind kind,
                                                    BodyID bodyA,
                                                    BodyID bodyB,
                                                    bool collideConnected);
    };

}
