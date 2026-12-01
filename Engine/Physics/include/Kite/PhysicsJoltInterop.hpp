#pragma once

#include <Kite/PhysicsHandles.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyID.h>
#include <Jolt/Physics/Constraints/Constraint.h>

namespace Kite {

    static_assert(sizeof(PhysicsBodyHandle) == sizeof(JPH::BodyID),
                  "PhysicsBodyHandle must match JPH::BodyID representation size");

    inline JPH::BodyID ToJoltBodyID(PhysicsBodyHandle handle) noexcept {
        return JPH::BodyID(handle.Raw);
    }

    inline PhysicsBodyHandle FromJoltBodyID(JPH::BodyID id) noexcept {
        return PhysicsBodyHandle{ id.GetIndexAndSequenceNumber() };
    }

    inline JPH::PhysicsSystem& GetJoltSystem(PhysicsScene& scene) noexcept {
        return scene.GetSystem();
    }

    inline const JPH::PhysicsSystem& GetJoltSystem(const PhysicsScene& scene) noexcept {
        return scene.GetSystem();
    }

    inline JPH::BodyInterface& GetJoltBodyInterface(PhysicsScene& scene) noexcept {
        return scene.GetBodyInterface();
    }

    inline const JPH::BodyInterface& GetJoltBodyInterface(const PhysicsScene& scene) noexcept {
        return scene.GetBodyInterface();
    }

    inline void AddJoltConstraint(PhysicsScene& scene, JPH::Constraint* constraint) {
        scene.AddConstraint(constraint);
    }

    inline void RemoveJoltConstraint(PhysicsScene& scene, JPH::Constraint* constraint) {
        scene.RemoveConstraint(constraint);
    }

} // namespace Kite
