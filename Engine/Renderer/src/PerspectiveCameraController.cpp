#include <Axle/PerspectiveCameraController.hpp>
#include <Axle/Input.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>

namespace Axle {

    namespace {
        glm::vec3 ComputeForward(const glm::vec3& rotationDeg) {
            const f32 yawRad = glm::radians(rotationDeg.y);
            const f32 pitchRad = glm::radians(rotationDeg.x);
            glm::vec3 forward;
            forward.x = -std::sin(yawRad) * std::cos(pitchRad);
            forward.y = std::sin(pitchRad);
            forward.z = -std::cos(yawRad) * std::cos(pitchRad);
            const float len = glm::length(forward);
            return (len > 1e-6f) ? (forward / len) : glm::vec3(0.0f, 0.0f, -1.0f);
        }
    }

    PerspectiveCameraController::PerspectiveCameraController(f32 fovDegrees, f32 aspectRatio, f32 nearClip, f32 farClip)
        : m_AspectRatio(aspectRatio), m_FOV(fovDegrees), m_Camera(fovDegrees, aspectRatio, nearClip, farClip) {
        m_Camera.SetPosition(m_CameraPosition);
        m_Camera.SetRotation(m_CameraRotation);
        m_OrbitFocalPoint = m_CameraPosition + ComputeForward(m_CameraRotation) * m_OrbitDistance;
    }

    void PerspectiveCameraController::SetMoveSpeed(f32 speed) {
        m_TranslationSpeed = std::clamp(std::isfinite(speed) ? speed : 8.0f, 0.5f, 100.0f);
    }

    void PerspectiveCameraController::AdjustMoveSpeedByScroll(f32 wheelDelta) {
        if (!std::isfinite(wheelDelta) || wheelDelta == 0.0f) return;
        const float factor = std::pow(1.15f, wheelDelta);
        m_TranslationSpeed = std::clamp(m_TranslationSpeed * factor, 0.5f, 100.0f);
    }

    void PerspectiveCameraController::DollyByScroll(f32 wheelDelta) {
        if (!std::isfinite(wheelDelta) || wheelDelta == 0.0f || m_Is2DMode) return;
        const glm::vec3 forward = ComputeForward(m_CameraRotation);
        f32 step = wheelDelta * std::clamp(m_TranslationSpeed * 0.2f, 0.5f, 12.0f);
        if (step > 0.0f) {
            step = std::min(step, std::max(0.0f, m_OrbitDistance - 0.5f));
        }
        m_CameraPosition += forward * step;
        m_OrbitDistance = std::max(0.5f, m_OrbitDistance - step);
        m_OrbitFocalPoint = m_CameraPosition + forward * m_OrbitDistance;
        m_Camera.SetPosition(m_CameraPosition);
    }

    void PerspectiveCameraController::SetOrbitFocalPoint(const glm::vec3& point) {
        m_OrbitFocalPoint = point;
        m_HasExplicitOrbitTarget = true;
        const float d = glm::length(m_CameraPosition - point);
        if (std::isfinite(d) && d > 0.25f) {
            m_OrbitDistance = d;
        }
    }

    void PerspectiveCameraController::FrameTarget(const glm::vec3& worldCenter, f32 radius) {
        m_OrbitFocalPoint = worldCenter;
        m_HasExplicitOrbitTarget = true;
        const f32 safeRadius = std::clamp(std::isfinite(radius) ? radius : 1.0f, 0.25f, 5000.0f);
        if (m_Is2DMode) {
            m_CameraPosition.x = worldCenter.x;
            m_CameraPosition.y = worldCenter.y;
            SetOrthographicSize(std::clamp(safeRadius * 2.5f, 1.0f, 2000.0f));
        } else {
            const f32 halfFovRad = glm::radians(std::clamp(m_FOV, 10.0f, 150.0f) * 0.5f);
            m_OrbitDistance = std::clamp(safeRadius / std::max(std::sin(halfFovRad), 0.1f) * 1.15f, 1.5f, 5000.0f);
            const glm::vec3 forward = ComputeForward(m_CameraRotation);
            m_CameraPosition = worldCenter - forward * m_OrbitDistance;
        }
        m_Camera.SetPosition(m_CameraPosition);
        m_Camera.SetRotation(m_CameraRotation);
    }

    void PerspectiveCameraController::SetPosition(const glm::vec3& position) {
        m_CameraPosition = position;
        m_Camera.SetPosition(position);
        if (!m_HasExplicitOrbitTarget) {
            m_OrbitFocalPoint = m_CameraPosition + ComputeForward(m_CameraRotation) * m_OrbitDistance;
        }
    }

    void PerspectiveCameraController::SetRotation(const glm::vec3& rotation) {
        m_CameraRotation = rotation;
        m_Camera.SetRotation(rotation);
    }

    void PerspectiveCameraController::Set2DMode(bool enabled) {
        if (m_Is2DMode == enabled) return;
        m_Is2DMode = enabled;

        if (m_Is2DMode) {
            // 1. Cache current 3D camera pose before entering 2D mode
            m_Saved3DPosition = m_CameraPosition;
            m_Saved3DRotation = m_CameraRotation;

            // 2. Lock view orientation to face active XY canvas plane (Pitch = 0, Yaw = 0, Roll = 0)
            m_CameraRotation = glm::vec3(0.0f, 0.0f, 0.0f);
            m_CameraPosition = glm::vec3(0.0f, 0.0f, 10.0f);

            // 3. Switch to Orthographic projection
            m_Camera.SetOrthographic(m_OrthographicSize, m_AspectRatio, -1000.0f, 1000.0f);
            m_Camera.SetPosition(m_CameraPosition);
            m_Camera.SetRotation(m_CameraRotation);
        } else {
            // 1. Restore 3D Perspective projection
            m_Camera.SetPerspective(m_FOV, m_AspectRatio, 0.1f, 1000.0f);

            // 2. Restore saved 3D camera pose
            m_CameraPosition = m_Saved3DPosition;
            m_CameraRotation = m_Saved3DRotation;
            m_Camera.SetPosition(m_CameraPosition);
            m_Camera.SetRotation(m_CameraRotation);
        }
    }

    void PerspectiveCameraController::SetOrthographicSize(f32 size) {
        m_OrthographicSize = std::max(1.0f, size);
        if (m_Is2DMode) {
            m_Camera.SetOrthographic(m_OrthographicSize, m_AspectRatio, -1000.0f, 1000.0f);
        }
    }

    void PerspectiveCameraController::OnUpdate(Timestep ts) {
        const auto [mouseX, mouseY] = Input::GetMousePosition();
        const glm::vec2 currentMousePos{ mouseX, mouseY };

        if (m_FirstMouseUpdate) {
            m_LastMousePosition = currentMousePos;
            m_FirstMouseUpdate = false;
        }

        const bool altHeld = Input::IsKeyPressed(KeyCode::LeftAlt) || Input::IsKeyPressed(KeyCode::RightAlt);
        const bool lmbOrbit = !m_Is2DMode && altHeld && Input::IsMouseButtonPressed(MouseCode::ButtonLeft);
        const bool mmbPan = Input::IsMouseButtonPressed(MouseCode::ButtonMiddle);
        const bool rmbFly = Input::IsMouseButtonPressed(MouseCode::ButtonRight) || (Input::GetCursorMode() == CursorMode::Locked);
        const bool isInteracting = lmbOrbit || mmbPan || rmbFly;

        if (isInteracting) {
            if (!m_WasInteracting) {
                m_LastMousePosition = currentMousePos;
                m_WasInteracting = true;
            }
            const glm::vec2 delta = currentMousePos - m_LastMousePosition;

            if (m_Is2DMode) {
                m_CameraRotation = glm::vec3(0.0f, 0.0f, 0.0f);
                const f32 panSpeed = (m_OrthographicSize / 720.0f) * 1.5f;
                m_CameraPosition.x -= delta.x * panSpeed;
                m_CameraPosition.y += delta.y * panSpeed;
            } else if (lmbOrbit) {
                const glm::vec3 preForward = ComputeForward(m_CameraRotation);
                if (!m_WasOrbiting) {
                    if (!m_HasExplicitOrbitTarget) {
                        m_OrbitFocalPoint = m_CameraPosition + preForward * std::max(0.5f, m_OrbitDistance);
                    }
                    m_OrbitDistance = std::max(0.5f, glm::length(m_OrbitFocalPoint - m_CameraPosition));
                    m_WasOrbiting = true;
                }
                m_CameraRotation.y -= delta.x * m_RotationSpeed;
                m_CameraRotation.x = std::clamp(m_CameraRotation.x - delta.y * m_RotationSpeed, -89.0f, 89.0f);
                const glm::vec3 newForward = ComputeForward(m_CameraRotation);
                m_CameraPosition = m_OrbitFocalPoint - newForward * m_OrbitDistance;
            } else if (mmbPan) {
                m_WasOrbiting = false;
                const glm::vec3 forward = ComputeForward(m_CameraRotation);
                const glm::vec3 worldUp(0.0f, 1.0f, 0.0f);
                const glm::vec3 right = glm::normalize(glm::cross(forward, worldUp));
                const glm::vec3 camUp = glm::normalize(glm::cross(right, forward));
                const f32 panScale = std::clamp(m_OrbitDistance * 0.0018f, 0.004f, 0.25f);
                const glm::vec3 panOffset = (-right * delta.x + camUp * delta.y) * panScale;
                m_CameraPosition += panOffset;
                m_OrbitFocalPoint += panOffset;
            } else {
                m_WasOrbiting = false;
                m_CameraRotation.y -= delta.x * m_RotationSpeed;
                m_CameraRotation.x = std::clamp(m_CameraRotation.x - delta.y * m_RotationSpeed, -89.0f, 89.0f);
            }
        } else {
            m_WasInteracting = false;
            m_WasOrbiting = false;
        }

        m_LastMousePosition = currentMousePos;

        if (m_Is2DMode) {
            m_CameraRotation = glm::vec3(0.0f, 0.0f, 0.0f);
            if (isInteracting) {
                const f32 speedMultiplier = Input::IsKeyPressed(KeyCode::LeftShift) ? 2.5f : 1.0f;
                const f32 speed = m_TranslationSpeed * speedMultiplier * ts.GetSeconds();

                if (Input::IsKeyPressed(KeyCode::A)) m_CameraPosition.x -= speed;
                if (Input::IsKeyPressed(KeyCode::D)) m_CameraPosition.x += speed;
                if (Input::IsKeyPressed(KeyCode::W)) m_CameraPosition.y += speed;
                if (Input::IsKeyPressed(KeyCode::S)) m_CameraPosition.y -= speed;

                if (Input::IsKeyPressed(KeyCode::Q)) {
                    SetOrthographicSize(m_OrthographicSize * (1.0f + 1.5f * ts.GetSeconds()));
                }
                if (Input::IsKeyPressed(KeyCode::E)) {
                    SetOrthographicSize(m_OrthographicSize * (1.0f - 1.5f * ts.GetSeconds()));
                }
            }
        } else {
            const glm::vec3 forward = ComputeForward(m_CameraRotation);
            const glm::vec3 right = glm::normalize(glm::cross(forward, glm::vec3(0.0f, 1.0f, 0.0f)));
            const glm::vec3 up = glm::vec3(0.0f, 1.0f, 0.0f);

            if (rmbFly) {
                const f32 speedMultiplier = Input::IsKeyPressed(KeyCode::LeftShift) ? 2.5f : 1.0f;
                const f32 speed = m_TranslationSpeed * speedMultiplier * ts.GetSeconds();

                if (Input::IsKeyPressed(KeyCode::W)) m_CameraPosition += forward * speed;
                if (Input::IsKeyPressed(KeyCode::S)) m_CameraPosition -= forward * speed;
                if (Input::IsKeyPressed(KeyCode::A)) m_CameraPosition -= right * speed;
                if (Input::IsKeyPressed(KeyCode::D)) m_CameraPosition += right * speed;
                if (Input::IsKeyPressed(KeyCode::E)) m_CameraPosition += up * speed;
                if (Input::IsKeyPressed(KeyCode::Q)) m_CameraPosition -= up * speed;
                m_OrbitFocalPoint = m_CameraPosition + forward * m_OrbitDistance;
            }
        }

        m_Camera.SetPosition(m_CameraPosition);
        m_Camera.SetRotation(m_CameraRotation);
    }

    void PerspectiveCameraController::OnResize(u32 width, u32 height) {
        if (width > 0 && height > 0) {
            m_AspectRatio = static_cast<f32>(width) / static_cast<f32>(height);
            if (m_Is2DMode) {
                m_Camera.SetOrthographic(m_OrthographicSize, m_AspectRatio, -1000.0f, 1000.0f);
            } else {
                m_Camera.SetPerspective(m_FOV, m_AspectRatio, m_Camera.GetNearClip(), m_Camera.GetFarClip());
            }
        }
    }

}