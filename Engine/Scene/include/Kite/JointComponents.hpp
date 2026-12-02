#pragma once

#include <Kite/PhysicsHandles.hpp>
#include <Kite/UUID.hpp>
#include <glm/glm.hpp>

#include <array>
#include <cstdint>

namespace Kite {

    enum class JointMotorMode : uint8_t {
        Off = 0,
        Velocity = 1,
        Position = 2
    };

    enum class SixDOFAxisMotion : uint8_t {
        Locked = 0,
        Limited = 1,
        Free = 2
    };

    struct JointCommonSettings {
        UUID ConnectedEntityUUID{ 0 }; // 0 attaches the other anchor to the static world
        glm::vec3 LocalAnchorA{ 0.0f };
        glm::vec3 LocalAnchorB{ 0.0f };
        bool AutoConfigureConnectedAnchor = true;
        bool CollideConnected = false;
        float BreakForce = 0.0f;  // <= 0 means unbreakable
        float BreakTorque = 0.0f; // <= 0 means unbreakable
        bool Broken = false;      // Runtime telemetry
        PhysicsConstraintHandle RuntimeHandle{};
    };

    struct FixedJoint3D : JointCommonSettings {
        glm::vec3 LocalAxisA{ 1.0f, 0.0f, 0.0f };
        glm::vec3 LocalAxisB{ 1.0f, 0.0f, 0.0f };
    };

    struct HingeJoint3D : JointCommonSettings {
        glm::vec3 LocalAxisA{ 0.0f, 1.0f, 0.0f };
        glm::vec3 LocalAxisB{ 0.0f, 1.0f, 0.0f };
        glm::vec3 LocalNormalA{ 1.0f, 0.0f, 0.0f };
        glm::vec3 LocalNormalB{ 1.0f, 0.0f, 0.0f };
        bool UseLimits = false;
        float LimitsMinDeg = -180.0f;
        float LimitsMaxDeg = 180.0f;
        float MaxFrictionTorque = 0.0f;
        JointMotorMode MotorMode = JointMotorMode::Off;
        float TargetVelocityDegPerSec = 0.0f;
        float TargetAngleDeg = 0.0f;
        float MaxMotorTorque = 1000.0f;
        float SpringFrequency = 2.0f;
        float SpringDamping = 0.5f;
    };

    struct SliderJoint3D : JointCommonSettings {
        glm::vec3 LocalAxisA{ 1.0f, 0.0f, 0.0f };
        glm::vec3 LocalAxisB{ 1.0f, 0.0f, 0.0f };
        glm::vec3 LocalNormalA{ 0.0f, 1.0f, 0.0f };
        glm::vec3 LocalNormalB{ 0.0f, 1.0f, 0.0f };
        bool UseLimits = false;
        float LimitsMin = -1.0f;
        float LimitsMax = 1.0f;
        float MaxFrictionForce = 0.0f;
        bool MotorEnabled = false;
        bool MotorPositionMode = false;
        float TargetVelocity = 0.0f;
        float TargetPosition = 0.0f;
        float MaxMotorForce = 1000.0f;
        float SpringFrequency = 2.0f;
        float SpringDamping = 0.5f;
    };

    struct DistanceJoint3D : JointCommonSettings {
        float MinDistance = -1.0f; // < 0 auto-computes initial separation at creation
        float MaxDistance = -1.0f;
        float SpringFrequency = 0.0f; // <= 0 creates a rigid distance constraint
        float SpringDamping = 0.0f;
    };

    struct ConeTwistJoint3D : JointCommonSettings {
        glm::vec3 LocalTwistAxisA{ 1.0f, 0.0f, 0.0f };
        glm::vec3 LocalTwistAxisB{ 1.0f, 0.0f, 0.0f };
        glm::vec3 LocalPlaneAxisA{ 0.0f, 1.0f, 0.0f };
        glm::vec3 LocalPlaneAxisB{ 0.0f, 1.0f, 0.0f };
        float HalfConeAngleDeg = 45.0f;
        float PlaneHalfConeAngleDeg = 45.0f;
        float TwistMinDeg = -45.0f;
        float TwistMaxDeg = 45.0f;
        float MaxFrictionTorque = 0.0f;
    };

    struct SixDOFJoint3D : JointCommonSettings {
        glm::vec3 LocalAxisXA{ 1.0f, 0.0f, 0.0f };
        glm::vec3 LocalAxisYA{ 0.0f, 1.0f, 0.0f };
        glm::vec3 LocalAxisXB{ 1.0f, 0.0f, 0.0f };
        glm::vec3 LocalAxisYB{ 0.0f, 1.0f, 0.0f };
        std::array<SixDOFAxisMotion, 3> LinearMotion{
            SixDOFAxisMotion::Locked, SixDOFAxisMotion::Locked, SixDOFAxisMotion::Locked
        };
        std::array<SixDOFAxisMotion, 3> AngularMotion{
            SixDOFAxisMotion::Locked, SixDOFAxisMotion::Locked, SixDOFAxisMotion::Locked
        };
        glm::vec3 LinearLimitMin{ -1.0f };
        glm::vec3 LinearLimitMax{ 1.0f };
        glm::vec3 AngularLimitMinDeg{ -45.0f };
        glm::vec3 AngularLimitMaxDeg{ 45.0f };
        glm::vec3 LinearSpringFrequency{ 0.0f };
        glm::vec3 LinearSpringDamping{ 0.0f };
    };

} // namespace Kite
