#pragma once

#include <Kite/PhysicsHandles.hpp>
#include <Kite/UUID.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <string>
#include <vector>

namespace Kite {

    enum class CollisionShapeType {
        Box = 0,
        Sphere = 1,
        Capsule = 2,
        Cylinder = 3,
        Cone = 4,
        Plane = 5,
        ConvexHull = 6,
        Mesh = 7
    };
    using BodyShapeType = CollisionShapeType; // Backward compatibility alias

    struct CollisionShape3D {
        CollisionShapeType ShapeType = CollisionShapeType::Box;
        glm::vec3 HalfExtent{ 0.5f };
        float Radius = 0.5f;
        float HalfHeight = 0.5f;
        uint8_t CapsuleAxis = 1; // 0=X, 1=Y, 2=Z
        glm::vec3 Offset{ 0.0f };
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        float Friction = 0.5f;
        float Restitution = 0.0f;
        float Density = 1000.0f;
        PhysicsCombineMode FrictionCombine = PhysicsCombineMode::Average;
        PhysicsCombineMode RestitutionCombine = PhysicsCombineMode::Max;
        std::string SurfaceTag = "Default";
        std::string PhysicsMaterialPath;
        UUID PhysicsMaterialAsset{ 0 };
        std::string CookedShapePath;
        bool IsTrigger = false;
        bool AutoFitToMesh = false;

        CollisionShape3D() = default;
        explicit CollisionShape3D(CollisionShapeType shape)
            : ShapeType(shape) {}

        // Box / Plane: 2 args (shape, halfExtent) and 4 args (shape, halfExtent, friction, restitution)
        CollisionShape3D(CollisionShapeType shape, const glm::vec3& halfExtent)
            : ShapeType(shape), HalfExtent(halfExtent) {
            Radius = (glm::max)(halfExtent.x, 0.01f);
            HalfHeight = (glm::max)(halfExtent.y, 0.01f);
        }
        CollisionShape3D(CollisionShapeType shape, const glm::vec3& halfExtent, float friction, float restitution)
            : ShapeType(shape), HalfExtent(halfExtent), Friction(friction), Restitution(restitution) {
            Radius = (glm::max)(halfExtent.x, 0.01f);
            HalfHeight = (glm::max)(halfExtent.y, 0.01f);
        }

        // Sphere: 2 args (shape, radius) and 4 args (shape, radius, friction, restitution)
        CollisionShape3D(CollisionShapeType shape, float radius)
            : ShapeType(shape), Radius(radius), HalfExtent(glm::vec3(radius)) {}
        CollisionShape3D(CollisionShapeType shape, float radius, float friction, float restitution)
            : ShapeType(shape), Radius(radius), HalfExtent(glm::vec3(radius)), Friction(friction), Restitution(restitution) {}

        // Cylinder / Cone: 3 args (shape, halfHeight, radius) and 5 args (shape, halfHeight, radius, friction, restitution)
        CollisionShape3D(CollisionShapeType shape, float halfHeight, float radius)
            : ShapeType(shape), HalfHeight(halfHeight), Radius(radius), HalfExtent(glm::vec3(radius, halfHeight, radius)) {}
        CollisionShape3D(CollisionShapeType shape, float halfHeight, float radius, float friction, float restitution)
            : ShapeType(shape), HalfHeight(halfHeight), Radius(radius), HalfExtent(glm::vec3(radius, halfHeight, radius)), Friction(friction), Restitution(restitution) {}
    };

    enum class BodyMotionType {
        Static = 0,
        Kinematic = 1,
        Dynamic = 2
    };

    struct RigidBody3D {
        PhysicsBodyHandle RuntimeBodyID;
        BodyMotionType MotionType = BodyMotionType::Dynamic;
        bool IsDynamic = true;
        CollisionDetectionMode CollisionDetection = CollisionDetectionMode::Discrete;
        uint8_t AllowedDOFs = PhysicsDOFFlags::DOF_All;
        float Mass = 1.0f;
        bool AutoMassFromDensity = false;
        glm::vec3 CenterOfMassOffset{ 0.0f };
        float LinearDamping = 0.05f;
        float AngularDamping = 0.05f;
        float GravityFactor = 1.0f;
        float MaxLinearVelocity = 500.0f;
        float MaxAngularVelocity = 0.25f * 3.14159265359f * 60.0f;
        bool AllowSleeping = true;
        bool IsDebris = false;
        float WindDragCoefficient = 0.0f;

        RigidBody3D() = default;
        RigidBody3D(PhysicsBodyHandle bodyId, bool isDynamic = true)
            : RuntimeBodyID(bodyId), IsDynamic(isDynamic), MotionType(isDynamic ? BodyMotionType::Dynamic : BodyMotionType::Static) {}
        RigidBody3D(PhysicsBodyHandle bodyId, BodyMotionType motionType)
            : RuntimeBodyID(bodyId), MotionType(motionType), IsDynamic(motionType == BodyMotionType::Dynamic) {}
        // Backward compatibility constructor overload (shape moved to CollisionShape3D)
        RigidBody3D(PhysicsBodyHandle bodyId, bool isDynamic, CollisionShapeType /*shape*/, const glm::vec3& /*halfExtent*/, float /*friction*/ = 0.5f, float /*restitution*/ = 0.0f)
            : RuntimeBodyID(bodyId), IsDynamic(isDynamic), MotionType(isDynamic ? BodyMotionType::Dynamic : BodyMotionType::Static) {}
    };
    using RigidBodyComponent = RigidBody3D; // Backward compatibility alias

    struct CompoundSubShapeEntry {
        CollisionShapeType ShapeType = CollisionShapeType::Box;
        glm::vec3 HalfExtent{ 0.5f };
        float Radius = 0.5f;
        float HalfHeight = 0.5f;
        uint8_t CapsuleAxis = 1; // 0=X, 1=Y, 2=Z
        glm::vec3 Offset{ 0.0f };
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        float Friction = 0.5f;
        float Restitution = 0.0f;
        float Density = 1000.0f;
        PhysicsCombineMode FrictionCombine = PhysicsCombineMode::Average;
        PhysicsCombineMode RestitutionCombine = PhysicsCombineMode::Max;
        std::string SurfaceTag = "Default";
        std::string PhysicsMaterialPath;
        UUID PhysicsMaterialAsset{ 0 };
        std::string CookedShapePath;
        bool IsTrigger = false;
        std::string SubShapeTag;

        CollisionShape3D ToCollisionShape3D() const {
            CollisionShape3D out(ShapeType);
            out.HalfExtent = HalfExtent;
            out.Radius = Radius;
            out.HalfHeight = HalfHeight;
            out.CapsuleAxis = CapsuleAxis;
            out.Offset = Offset;
            out.Rotation = Rotation;
            out.Friction = Friction;
            out.Restitution = Restitution;
            out.Density = Density;
            out.FrictionCombine = FrictionCombine;
            out.RestitutionCombine = RestitutionCombine;
            out.SurfaceTag = SurfaceTag;
            out.PhysicsMaterialPath = PhysicsMaterialPath;
            out.PhysicsMaterialAsset = PhysicsMaterialAsset;
            out.CookedShapePath = CookedShapePath;
            out.IsTrigger = IsTrigger;
            return out;
        }

        static CompoundSubShapeEntry FromCollisionShape3D(const CollisionShape3D& cs, std::string subShapeTag = {}) {
            CompoundSubShapeEntry entry;
            entry.ShapeType = cs.ShapeType;
            entry.HalfExtent = cs.HalfExtent;
            entry.Radius = cs.Radius;
            entry.HalfHeight = cs.HalfHeight;
            entry.CapsuleAxis = cs.CapsuleAxis;
            entry.Offset = cs.Offset;
            entry.Rotation = cs.Rotation;
            entry.Friction = cs.Friction;
            entry.Restitution = cs.Restitution;
            entry.Density = cs.Density;
            entry.FrictionCombine = cs.FrictionCombine;
            entry.RestitutionCombine = cs.RestitutionCombine;
            entry.SurfaceTag = cs.SurfaceTag;
            entry.PhysicsMaterialPath = cs.PhysicsMaterialPath;
            entry.PhysicsMaterialAsset = cs.PhysicsMaterialAsset;
            entry.CookedShapePath = cs.CookedShapePath;
            entry.IsTrigger = cs.IsTrigger;
            entry.SubShapeTag = std::move(subShapeTag);
            return entry;
        }
    };

    struct CompoundCollider3D {
        using SubShapeEntry = CompoundSubShapeEntry;
        std::vector<SubShapeEntry> SubShapes;
        bool AllowRuntimeShapeMutation = false;
    };

} // namespace Kite
