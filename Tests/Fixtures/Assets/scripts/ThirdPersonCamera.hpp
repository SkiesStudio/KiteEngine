#pragma once
#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/Components.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/Input.hpp>
#include <Kite/KeyCodes.hpp>
#include <Kite/Log.hpp>
#include <Kite/Scene.hpp>
#include <algorithm>
#include <cmath>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/matrix_transform.hpp>

class ThirdPersonCamera : public Kite::ScriptableEntity {
public:
    // --- Live Inspector Tunable Fields ---
    std::string TargetTag = "Player";    // Tag of the character entity to follow
    float Distance = 3.5f;               // Spring-arm distance in meters
    float TargetHeightOffset = 1.4f;     // Vertical height above target base to focus on
    float MinElevation = 0.3f;           // Minimum world Y height to prevent ground clipping
    float MouseSensitivity = 0.20f;      // Mouse look rotation sensitivity
    float PositionLag = 12.0f;           // Position smoothing factor (s^-1)
    float RotationLag = 15.0f;           // Rotation smoothing factor (s^-1)
    float MinPitch = -35.0f;             // Minimum pitch angle (degrees)
    float MaxPitch = 75.0f;              // Maximum pitch angle (degrees)
    float FieldOfView = 65.0f;           // Camera FOV in degrees

private:
    float m_Yaw = 0.0f;                  // Orbit yaw angle in degrees
    float m_Pitch = 15.0f;               // Orbit pitch angle in degrees
    glm::vec3 m_CurrentPosition{ 0.0f, 2.0f, 5.0f };
    glm::quat m_CurrentRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
    bool m_FirstUpdate = true;
    glm::vec2 m_PrevMousePos{ 0.0f };

public:
    void OnCreate() override {
        KITE_INFO("ThirdPersonCamera: Attached to entity '{0}'", GetEntityName());
        m_PrevMousePos = glm::vec2(Kite::Input::GetMouseX(), Kite::Input::GetMouseY());
    }

    void OnLateUpdate(Kite::Timestep ts) override {
        UpdateCamera(ts);
    }

    void UpdateCamera(Kite::Timestep ts) {
        if (!HasComponent<Kite::TransformComponent>()) return;
        auto& tc = GetComponent<Kite::TransformComponent>();

        float dt = ts.GetSeconds();
        if (dt <= 0.0f) return;

        // 1. Process Mouse Look Orbit Input
        glm::vec2 currentMousePos(Kite::Input::GetMouseX(), Kite::Input::GetMouseY());
        if (m_FirstUpdate) {
            m_PrevMousePos = currentMousePos;
            m_CurrentPosition = tc.Translation;
            m_CurrentRotation = tc.Rotation;
            m_FirstUpdate = false;
        }

        glm::vec2 mouseDelta = currentMousePos - m_PrevMousePos;
        m_PrevMousePos = currentMousePos;

        // Update yaw and pitch if right mouse button is held, or if cursor is locked
        bool allowMouseLook = Kite::Input::IsMouseButtonPressed(Kite::MouseCode::ButtonRight) ||
                              Kite::Input::IsMouseButtonPressed(Kite::MouseCode::ButtonLeft);

        if (allowMouseLook) {
            m_Yaw += mouseDelta.x * MouseSensitivity;
            m_Pitch -= mouseDelta.y * MouseSensitivity;
            m_Pitch = std::clamp(m_Pitch, MinPitch, MaxPitch);
        }

        // 2. Find Chase Target Entity
        Kite::Entity target = FindTargetEntity();
        glm::vec3 targetBasePos(0.0f);
        if (target && target.HasComponent<Kite::TransformComponent>()) {
            targetBasePos = glm::vec3(target.GetWorldTransform()[3]);
        }

        glm::vec3 targetFocus = targetBasePos + glm::vec3(0.0f, TargetHeightOffset, 0.0f);

        // 3. Compute Desired Camera Orbit Position
        float pitchRad = glm::radians(m_Pitch);
        float yawRad = glm::radians(m_Yaw);

        // Camera offset relative to focus point
        glm::vec3 offset(
            std::cos(pitchRad) * std::sin(yawRad) * Distance,
            std::sin(pitchRad) * Distance,
            std::cos(pitchRad) * std::cos(yawRad) * Distance
        );

        glm::vec3 desiredPos = targetFocus + offset;
        if (desiredPos.y < MinElevation) {
            desiredPos.y = MinElevation;
        }

        // 4. Smooth Lag Interpolation (Spring-Arm)
        float posAlpha = std::min(1.0f, dt * PositionLag);
        m_CurrentPosition = glm::mix(m_CurrentPosition, desiredPos, posAlpha);

        // 5. Compute Look-At Rotation
        glm::vec3 lookDir = targetFocus - m_CurrentPosition;
        if (glm::length(lookDir) > 1e-4f) {
            lookDir = glm::normalize(lookDir);

            // Compute pitch and yaw from lookDir
            float lookYaw = std::atan2(-lookDir.x, -lookDir.z);
            float lookPitch = std::asin(std::clamp(lookDir.y, -1.0f, 1.0f));

            glm::quat targetRot = glm::angleAxis(lookYaw, glm::vec3(0.0f, 1.0f, 0.0f)) *
                                  glm::angleAxis(lookPitch, glm::vec3(1.0f, 0.0f, 0.0f));

            float rotAlpha = std::min(1.0f, dt * RotationLag);
            m_CurrentRotation = glm::slerp(m_CurrentRotation, targetRot, rotAlpha);
        }

        // 6. Write final transforms to Camera entity
        tc.Translation = m_CurrentPosition;
        tc.Rotation = m_CurrentRotation;

        // Sync Camera FOV if CameraComponent is present
        if (HasComponent<Kite::CameraComponent>()) {
            auto& cc = GetComponent<Kite::CameraComponent>();
            cc.FOV = FieldOfView;
        }
    }

    void OnDestroy() override {
        KITE_INFO("ThirdPersonCamera: Detached from entity '{0}'", GetEntityName());
    }

    void SetYawPitch(float yawDeg, float pitchDeg) {
        m_Yaw = yawDeg;
        m_Pitch = std::clamp(pitchDeg, MinPitch, MaxPitch);
    }

    float GetYaw() const { return m_Yaw; }
    float GetPitch() const { return m_Pitch; }

    std::string GetEntityName() const {
        return HasComponent<Kite::TagComponent>() ? GetComponent<Kite::TagComponent>().Tag : "Camera";
    }

private:
    Kite::Entity FindTargetEntity() {
        if (GetEntity() && GetEntity().GetScene()) {
            auto* scene = GetEntity().GetScene();

            // First priority: Match by TargetTag
            auto tagView = scene->GetRegistry().view<Kite::TagComponent>();
            for (auto ent : tagView) {
                if (tagView.get<Kite::TagComponent>(ent).Tag == TargetTag) {
                    return Kite::Entity{ ent, scene };
                }
            }

            // Second priority: Any entity holding CharacterControllerComponent
            auto ccView = scene->GetRegistry().view<Kite::CharacterControllerComponent>();
            for (auto ent : ccView) {
                return Kite::Entity{ ent, scene };
            }
        }
        return {};
    }

public:
    KITE_SCRIPT_FIELDS(ThirdPersonCamera,
        KITE_FIELD(TargetTag, "Tag of the target character entity to follow"),
        KITE_FIELD(Distance, 1.0f, 15.0f, "Spring-arm camera distance in meters"),
        KITE_FIELD(TargetHeightOffset, 0.0f, 3.0f, "Focus point vertical elevation above character base"),
        KITE_FIELD(MinElevation, 0.0f, 5.0f, "Minimum camera world height to prevent ground clipping"),
        KITE_FIELD(MouseSensitivity, 0.01f, 1.0f, "Mouse look orbit sensitivity"),
        KITE_FIELD(PositionLag, 1.0f, 30.0f, "Spring-arm position tracking smoothing speed"),
        KITE_FIELD(RotationLag, 1.0f, 30.0f, "Look-at rotation smoothing speed"),
        KITE_FIELD(MinPitch, -80.0f, 0.0f, "Minimum pitch limit in degrees"),
        KITE_FIELD(MaxPitch, 0.0f, 85.0f, "Maximum pitch limit in degrees"),
        KITE_FIELD(FieldOfView, 30.0f, 120.0f, "Camera perspective field of view in degrees")
    )
};

KITE_REGISTER_SCRIPT(ThirdPersonCamera);
