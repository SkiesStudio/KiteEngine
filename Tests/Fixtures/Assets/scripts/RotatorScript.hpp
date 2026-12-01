#pragma once
#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/Components.hpp>
#include <Kite/Log.hpp>
#include <glm/gtc/quaternion.hpp>

class RotatorScript : public Kite::ScriptableEntity {
public:
    float RotationSpeed = 90.0f; // degrees per second
    glm::vec3 Axis = glm::vec3(0.0f, 1.0f, 0.0f);
    bool Enabled = true;

    void OnCreate() override {
        KITE_INFO("RotatorScript::OnCreate() initialized for Entity '{0}'", GetEntity().GetName());
    }

    void OnUpdate(Kite::Timestep ts) override {
        if (!Enabled) return;
        auto& tc = GetComponent<Kite::TransformComponent>();
        float deltaAngle = glm::radians(RotationSpeed * (float)ts);
        glm::quat deltaRot = glm::angleAxis(deltaAngle, glm::normalize(Axis));
        tc.Rotation = deltaRot * tc.Rotation;
    }

    void OnDestroy() override {
        KITE_INFO("RotatorScript::OnDestroy() called for Entity '{0}'", GetEntity().GetName());
    }

    KITE_SCRIPT_FIELDS(RotatorScript,
        KITE_FIELD(RotationSpeed, -360.0f, 360.0f, "Rotation speed in deg/s"),
        KITE_FIELD(Axis, "Rotation axis vector"),
        KITE_FIELD(Enabled, "Enable continuous rotation")
    )
};

KITE_REGISTER_SCRIPT(RotatorScript);
