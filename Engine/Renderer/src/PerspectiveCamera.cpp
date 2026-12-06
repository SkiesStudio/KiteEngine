#include <Kite/PerspectiveCamera.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>

namespace Kite {

    namespace {
        glm::vec3 ExtractYXZEulerDegrees(const glm::mat3& basis) {
            const float sinPitch = std::clamp(-basis[2][1], -1.0f, 1.0f);
            const float pitchRad = std::asin(sinPitch);
            const float cosPitch = std::cos(pitchRad);
            float yawRad = 0.0f;
            float rollRad = 0.0f;
            if (std::abs(cosPitch) > 1e-4f) {
                yawRad = std::atan2(basis[2][0], basis[2][2]);
                rollRad = std::atan2(basis[0][1], basis[1][1]);
            } else {
                yawRad = std::atan2(-basis[0][2], basis[0][0]);
                rollRad = 0.0f;
            }
            return glm::degrees(glm::vec3(pitchRad, yawRad, rollRad));
        }

        glm::mat3 OrthonormalizeBasis(const glm::mat3& raw) {
            auto safeNorm = [](const glm::vec3& v, const glm::vec3& fallback) {
                const float lenSq = glm::dot(v, v);
                if (!std::isfinite(lenSq) || lenSq <= 1e-12f) return fallback;
                return v * (1.0f / std::sqrt(lenSq));
            };

            const glm::vec3 zAxis = safeNorm(raw[2], glm::vec3(0.0f, 0.0f, 1.0f));
            glm::vec3 upProj = raw[1] - zAxis * glm::dot(raw[1], zAxis);
            if (!std::isfinite(glm::dot(upProj, upProj)) || glm::dot(upProj, upProj) <= 1e-12f) {
                const glm::vec3 xCrossZ = glm::cross(zAxis, raw[0]);
                if (std::isfinite(glm::dot(xCrossZ, xCrossZ)) && glm::dot(xCrossZ, xCrossZ) > 1e-12f) {
                    upProj = xCrossZ;
                } else {
                    const glm::vec3 fallbackUp = (std::abs(zAxis.y) < 0.99f)
                        ? glm::vec3(0.0f, 1.0f, 0.0f)
                        : glm::vec3(1.0f, 0.0f, 0.0f);
                    upProj = fallbackUp - zAxis * glm::dot(fallbackUp, zAxis);
                }
            }
            glm::vec3 yAxis = safeNorm(upProj, glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::vec3 xAxis = safeNorm(glm::cross(yAxis, zAxis), glm::vec3(1.0f, 0.0f, 0.0f));
            yAxis = safeNorm(glm::cross(zAxis, xAxis), yAxis);
            return glm::mat3(xAxis, yAxis, zAxis);
        }
    }

    PerspectiveCamera::PerspectiveCamera(f32 fovDegrees, f32 aspectRatio, f32 nearClip, f32 farClip) {
        SetPerspective(fovDegrees, aspectRatio, nearClip, farClip);
        RecalculateViewMatrix();
    }

    void PerspectiveCamera::SetProjection(f32 fovDegrees, f32 aspectRatio, f32 nearClip, f32 farClip) {
        SetPerspective(fovDegrees, aspectRatio, nearClip, farClip);
    }

    void PerspectiveCamera::SetPerspective(f32 fovDegrees, f32 aspectRatio, f32 nearClip, f32 farClip) {
        m_ProjectionType = CameraProjectionType::Perspective;
        m_HasCustomProjection = false;
        m_FOV = fovDegrees;
        m_AspectRatio = aspectRatio;
        m_NearClip = nearClip;
        m_FarClip = farClip;
        m_ProjectionMatrix = glm::perspective(glm::radians(fovDegrees), aspectRatio, nearClip, farClip);
        m_ProjectionMatrixZO = glm::perspectiveRH_ZO(glm::radians(fovDegrees), aspectRatio, farClip, nearClip);
        m_UnclippedProjectionMatrixZO = m_ProjectionMatrixZO;
        m_ViewProjectionMatrix = m_ProjectionMatrix * m_ViewMatrix;
        m_ViewProjectionMatrixZO = m_ProjectionMatrixZO * m_ViewMatrix;
    }

    void PerspectiveCamera::SetOrthographic(f32 size, f32 aspectRatio, f32 nearClip, f32 farClip) {
        m_ProjectionType = CameraProjectionType::Orthographic;
        m_HasCustomProjection = false;
        m_OrthographicSize = size;
        m_AspectRatio = aspectRatio;
        m_NearClip = nearClip;
        m_FarClip = farClip;

        const float orthoLeft = -size * aspectRatio * 0.5f;
        const float orthoRight = size * aspectRatio * 0.5f;
        const float orthoBottom = -size * 0.5f;
        const float orthoTop = size * 0.5f;

        m_ProjectionMatrix = glm::ortho(orthoLeft, orthoRight, orthoBottom, orthoTop, nearClip, farClip);
        m_ProjectionMatrixZO = glm::orthoRH_ZO(orthoLeft, orthoRight, orthoBottom, orthoTop, farClip, nearClip);
        m_UnclippedProjectionMatrixZO = m_ProjectionMatrixZO;
        m_ViewProjectionMatrix = m_ProjectionMatrix * m_ViewMatrix;
        m_ViewProjectionMatrixZO = m_ProjectionMatrixZO * m_ViewMatrix;
    }

    void PerspectiveCamera::SetCustomProjection(const glm::mat4& projectionMatrix, const glm::mat4& projectionMatrixZO) {
        m_HasCustomProjection = true;
        m_ProjectionMatrix = projectionMatrix;
        m_ProjectionMatrixZO = projectionMatrixZO;
        m_ViewProjectionMatrix = m_ProjectionMatrix * m_ViewMatrix;
        m_ViewProjectionMatrixZO = m_ProjectionMatrixZO * m_ViewMatrix;
    }

    void PerspectiveCamera::SetOrthographicSize(float size) {
        m_OrthographicSize = size;
        if (m_ProjectionType == CameraProjectionType::Orthographic) {
            SetOrthographic(m_OrthographicSize, m_AspectRatio, m_NearClip, m_FarClip);
        }
    }

    void PerspectiveCamera::SetPosition(const glm::vec3& position) {
        m_Position = position;
        m_PositionD = glm::dvec3(position);
        m_AppliedViewOriginD = glm::dvec3(0.0);
        m_HasAppliedViewOrigin = false;
        RecalculateViewMatrix();
    }

    void PerspectiveCamera::SetPositionD(const glm::dvec3& positionD) {
        m_PositionD = positionD;
        m_Position = glm::vec3(positionD);
        m_AppliedViewOriginD = glm::dvec3(0.0);
        m_HasAppliedViewOrigin = false;
        RecalculateViewMatrix();
    }

    void PerspectiveCamera::SetRotation(const glm::vec3& rotation) {
        m_Rotation = rotation;
        RecalculateViewMatrix();
    }

    void PerspectiveCamera::SetOrientation(const glm::quat& orientation) {
        const float lenSq = glm::dot(orientation, orientation);
        m_Orientation = (std::isfinite(lenSq) && lenSq > 1e-12f)
            ? glm::normalize(orientation)
            : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        const glm::mat3 basis = OrthonormalizeBasis(glm::mat3_cast(m_Orientation));
        m_Orientation = glm::normalize(glm::quat_cast(basis));
        m_Rotation = ExtractYXZEulerDegrees(basis);
        const glm::mat3 rotT = glm::transpose(basis);
        m_ViewMatrix = glm::mat4(rotT);
        m_ViewMatrix[3] = glm::vec4(-(rotT * m_Position), 1.0f);
        m_ViewProjectionMatrix = m_ProjectionMatrix * m_ViewMatrix;
        m_ViewProjectionMatrixZO = m_ProjectionMatrixZO * m_ViewMatrix;
    }

    void PerspectiveCamera::SetWorldTransform(const glm::mat4& transform) {
        SetWorldTransformD(transform, glm::dvec3(glm::vec3(transform[3])));
    }

    void PerspectiveCamera::SetWorldTransformD(const glm::mat4& transform, const glm::dvec3& worldPositionD) {
        m_PositionD = worldPositionD;
        m_Position = glm::vec3(worldPositionD);
        m_AppliedViewOriginD = glm::dvec3(0.0);
        m_HasAppliedViewOrigin = false;
        const glm::mat3 basis = OrthonormalizeBasis(glm::mat3(transform));
        m_Orientation = glm::normalize(glm::quat_cast(basis));
        m_Rotation = ExtractYXZEulerDegrees(basis);
        const glm::mat3 rotT = glm::transpose(basis);
        m_ViewMatrix = glm::mat4(rotT);
        m_ViewMatrix[3] = glm::vec4(-(rotT * m_Position), 1.0f);
        m_ViewProjectionMatrix = m_ProjectionMatrix * m_ViewMatrix;
        m_ViewProjectionMatrixZO = m_ProjectionMatrixZO * m_ViewMatrix;
    }

    void PerspectiveCamera::SetViewMatrix(const glm::mat4& viewMatrix, const glm::vec3& position) {
        m_Position = position;
        m_PositionD = glm::dvec3(position);
        m_AppliedViewOriginD = glm::dvec3(0.0);
        m_HasAppliedViewOrigin = false;
        m_ViewMatrix = viewMatrix;
        m_ViewProjectionMatrix = m_ProjectionMatrix * m_ViewMatrix;
        m_ViewProjectionMatrixZO = m_ProjectionMatrixZO * m_ViewMatrix;
        const glm::mat3 basis = OrthonormalizeBasis(glm::transpose(glm::mat3(viewMatrix)));
        m_Orientation = glm::normalize(glm::quat_cast(basis));
        m_Rotation = ExtractYXZEulerDegrees(basis);
    }

    PerspectiveCamera PerspectiveCamera::MakeRelativeToOrigin(const glm::dvec3& viewOriginD) const {
        PerspectiveCamera copy = *this;
        const glm::dvec3 worldPosD = GetWorldPositionD();
        const glm::dvec3 relPosD = worldPosD - viewOriginD;
        copy.m_PositionD = relPosD;
        copy.m_Position = glm::vec3(relPosD);
        copy.m_AppliedViewOriginD = viewOriginD;
        copy.m_HasAppliedViewOrigin = true;
        const glm::mat3 rotT = glm::mat3(copy.m_ViewMatrix);
        copy.m_ViewMatrix = glm::mat4(rotT);
        copy.m_ViewMatrix[3] = glm::vec4(-(rotT * copy.m_Position), 1.0f);
        copy.m_ViewProjectionMatrix = copy.m_ProjectionMatrix * copy.m_ViewMatrix;
        copy.m_ViewProjectionMatrixZO = copy.m_ProjectionMatrixZO * copy.m_ViewMatrix;
        return copy;
    }

    void PerspectiveCamera::RecalculateViewMatrix() {
        const glm::mat4 rotMat = glm::rotate(glm::mat4(1.0f), glm::radians(m_Rotation.y), glm::vec3(0.0f, 1.0f, 0.0f))
            * glm::rotate(glm::mat4(1.0f), glm::radians(m_Rotation.x), glm::vec3(1.0f, 0.0f, 0.0f))
            * glm::rotate(glm::mat4(1.0f), glm::radians(m_Rotation.z), glm::vec3(0.0f, 0.0f, 1.0f));
        const glm::mat3 basis = OrthonormalizeBasis(glm::mat3(rotMat));
        m_Orientation = glm::normalize(glm::quat_cast(basis));
        const glm::mat3 rotT = glm::transpose(basis);
        m_ViewMatrix = glm::mat4(rotT);
        m_ViewMatrix[3] = glm::vec4(-(rotT * m_Position), 1.0f);
        m_ViewProjectionMatrix = m_ProjectionMatrix * m_ViewMatrix;
        m_ViewProjectionMatrixZO = m_ProjectionMatrixZO * m_ViewMatrix;
    }

}