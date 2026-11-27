#include "SoldierControlScript.hpp"

#include <Axle/Components.hpp>
#include <Axle/ScriptComponents.hpp>
#include <Axle/AnimationComponents.hpp>
#include <Axle/Input.hpp>
#include <Axle/KeyCodes.hpp>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>

void SoldierControlScript::RegisterFields(Axle::ScriptFieldRegistry& reg) {
    reg.AddField("AutoPatrol", &SoldierControlScript::AutoPatrol, "Automatically patrol Idle -> Walk -> Run until WASD/Space input");
    reg.AddField("WalkSpeed", &SoldierControlScript::WalkSpeed, 0.5f, 8.0f, "Walking speed (m/s)");
    reg.AddField("RunSpeed", &SoldierControlScript::RunSpeed, 1.0f, 12.0f, "Sprinting speed (m/s)");
    reg.AddField("TurnSpeed", &SoldierControlScript::TurnSpeed, 1.0f, 30.0f, "Facing slerp rate (1/s)");
    reg.AddField("MouseSensitivity", &SoldierControlScript::MouseSensitivity, 0.02f, 2.0f, "Right-mouse camera orbit sensitivity");
    reg.AddField("MeshFacesNegZ", &SoldierControlScript::MeshFacesNegZ, "Flip visual model +180 deg when skeletal rest pose faces -Z");
}

void SoldierControlScript::OnCreate() {
    m_PatrolTime = 0.0f;
    m_CurrentDesiredDir = glm::vec3(-0.55f, 0.0f, -0.835f);

    if (HasComponent<Axle::CharacterControllerComponent>()) {
        auto& ccc = GetComponent<Axle::CharacterControllerComponent>();
        ccc.WalkSpeed = WalkSpeed;
        ccc.RunSpeed = RunSpeed;
        ccc.TurnSmoothing = TurnSpeed;
        ccc.OrientRotationToMovement = false;
    }
    if (!HasComponent<Axle::PawnControlInputComponent>()) {
        auto& pawn = GetEntity().AddComponent<Axle::PawnControlInputComponent>();
        pawn.ControlEulerDeg = { -16.0f, 35.0f, 0.0f };
    }
}

void SoldierControlScript::OnFixedUpdate(Axle::Timestep ts) {
    const float dt = std::max(0.0f, ts.GetSeconds());
    if (!HasComponent<Axle::CharacterControllerComponent>() || !HasComponent<Axle::TransformComponent>()) {
        return;
    }

    auto& ccc = GetComponent<Axle::CharacterControllerComponent>();
    auto& tc = GetComponent<Axle::TransformComponent>();
    ccc.WalkSpeed = WalkSpeed;
    ccc.RunSpeed = RunSpeed;
    ccc.OrientRotationToMovement = false;

    if (!HasComponent<Axle::PawnControlInputComponent>()) {
        auto& created = GetEntity().AddComponent<Axle::PawnControlInputComponent>();
        created.ControlEulerDeg = { -16.0f, 35.0f, 0.0f };
    }
    auto& pawn = GetComponent<Axle::PawnControlInputComponent>();

    if (Axle::Input::IsKeyJustPressed(Axle::KeyCode::P)) {
        AutoPatrol = !AutoPatrol;
    }

    // Camera orbit via Right Mouse drag or Q/E keys
    if (Axle::Input::IsMouseButtonPressed(Axle::MouseCode::ButtonRight)) {
        const auto delta = Axle::Input::GetMouseDelta();
        pawn.ControlEulerDeg.y -= delta.first * MouseSensitivity;
        pawn.ControlEulerDeg.x = std::clamp(pawn.ControlEulerDeg.x - delta.second * MouseSensitivity, -55.0f, 20.0f);
    }
    if (Axle::Input::IsKeyPressed(Axle::KeyCode::Q)) {
        pawn.ControlEulerDeg.y += 90.0f * dt;
    }
    if (Axle::Input::IsKeyPressed(Axle::KeyCode::E)) {
        pawn.ControlEulerDeg.y -= 90.0f * dt;
    }

    // Manual movement keys (WASD / Arrow keys + Shift + Space)
    float forwardInput = 0.0f;
    float rightInput = 0.0f;
    if (Axle::Input::IsKeyPressed(Axle::KeyCode::W) || Axle::Input::IsKeyPressed(Axle::KeyCode::Up)) forwardInput += 1.0f;
    if (Axle::Input::IsKeyPressed(Axle::KeyCode::S) || Axle::Input::IsKeyPressed(Axle::KeyCode::Down)) forwardInput -= 1.0f;
    if (Axle::Input::IsKeyPressed(Axle::KeyCode::D) || Axle::Input::IsKeyPressed(Axle::KeyCode::Right)) rightInput += 1.0f;
    if (Axle::Input::IsKeyPressed(Axle::KeyCode::A) || Axle::Input::IsKeyPressed(Axle::KeyCode::Left)) rightInput -= 1.0f;

    const bool sprintInput = Axle::Input::IsKeyPressed(Axle::KeyCode::LeftShift) || Axle::Input::IsKeyPressed(Axle::KeyCode::RightShift);
    const bool jumpPressed = Axle::Input::IsKeyJustPressed(Axle::KeyCode::Space);
    const bool hasManualInput = (std::abs(forwardInput) > 0.01f) || (std::abs(rightInput) > 0.01f) || jumpPressed;

    if (hasManualInput) {
        AutoPatrol = false;
    }

    const float yawRad = glm::radians(pawn.ControlEulerDeg.y);
    const glm::vec3 camForwardPlusZ(std::sin(yawRad), 0.0f, std::cos(yawRad));
    const glm::vec3 camRight(std::cos(yawRad), 0.0f, -std::sin(yawRad));
    const glm::vec3 camViewForward(-std::sin(yawRad), 0.0f, -std::cos(yawRad));

    glm::vec3 faceDir(0.0f);

    if (!AutoPatrol) {
        glm::vec2 moveAxis(rightInput, -forwardInput);
        if (glm::length(moveAxis) > 1.0f) {
            moveAxis = glm::normalize(moveAxis);
        }
        pawn.MoveAxis = moveAxis;
        pawn.SprintHeld = sprintInput;
        if (jumpPressed) {
            pawn.JumpRequested = true;
        }
        faceDir = camRight * rightInput + camViewForward * forwardInput;
    } else {
        // Smooth 10-second loop: Idle -> Walk -> Run -> Walk -> Idle along a clear visible arena curve
        m_PatrolTime = std::fmod(m_PatrolTime + dt, 10.0f);
        bool shouldMove = false;
        bool shouldSprint = false;

        if (m_PatrolTime >= 0.45f && m_PatrolTime < 3.40f) {
            shouldMove = true;
            shouldSprint = false;
        } else if (m_PatrolTime >= 3.40f && m_PatrolTime < 7.60f) {
            shouldMove = true;
            shouldSprint = true;
        } else if (m_PatrolTime >= 7.60f && m_PatrolTime < 9.20f) {
            shouldMove = true;
            shouldSprint = false;
        }

        if (shouldMove) {
            const float moveAngle = 2.35f - m_PatrolTime * 0.55f;
            const glm::vec3 desiredWorldDir = glm::normalize(glm::vec3(std::sin(moveAngle), 0.0f, std::cos(moveAngle)));
            pawn.MoveAxis = {
                glm::dot(desiredWorldDir, camRight),
                glm::dot(desiredWorldDir, camForwardPlusZ)
            };
            pawn.SprintHeld = shouldSprint;
            faceDir = desiredWorldDir;
            m_CurrentDesiredDir = desiredWorldDir;
        } else {
            pawn.MoveAxis = { 0.0f, 0.0f };
            pawn.SprintHeld = false;
            faceDir = m_CurrentDesiredDir;
        }
    }

    // Align character facing smoothly toward horizontal velocity or desired travel direction
    const glm::vec3 horizVel(ccc.Velocity.x, 0.0f, ccc.Velocity.z);
    glm::vec3 activeFace(0.0f);
    if (glm::length(horizVel) > 0.15f) {
        activeFace = glm::normalize(horizVel);
    } else if (glm::length(faceDir) > 0.05f) {
        activeFace = glm::normalize(faceDir);
    }

    if (glm::length(activeFace) > 0.05f) {
        constexpr float kPi = 3.14159265358979323846f;
        const float targetYaw = std::atan2(activeFace.x, activeFace.z) + (MeshFacesNegZ ? kPi : 0.0f);
        const glm::quat targetRot = glm::angleAxis(targetYaw, glm::vec3(0.0f, 1.0f, 0.0f));
        tc.Rotation = glm::normalize(glm::slerp(tc.Rotation, targetRot, std::min(1.0f, dt * TurnSpeed)));
        if (ccc.RuntimeController) {
            ccc.RuntimeController->SetRotation(tc.Rotation);
        }
    }
}

AXLE_REGISTER_SCRIPT(SoldierControlScript)

