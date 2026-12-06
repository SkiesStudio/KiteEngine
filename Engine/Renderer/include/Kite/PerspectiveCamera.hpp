#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace Kite {

    enum class CameraProjectionType {
        Perspective = 0,
        Orthographic = 1
    };

    class PerspectiveCamera {
    public:
        PerspectiveCamera() : PerspectiveCamera(45.0f, 16.0f / 9.0f, 0.1f, 1000.0f) {}
        KITE_API PerspectiveCamera(f32 fovDegrees, f32 aspectRatio, f32 nearClip = 0.1f, f32 farClip = 1000.0f);

        KITE_API void SetProjection(f32 fovDegrees, f32 aspectRatio, f32 nearClip = 0.1f, f32 farClip = 1000.0f);
        KITE_API void SetPerspective(f32 fovDegrees, f32 aspectRatio, f32 nearClip = 0.1f, f32 farClip = 1000.0f);
        KITE_API void SetOrthographic(f32 size, f32 aspectRatio, f32 nearClip = -1000.0f, f32 farClip = 1000.0f);

        CameraProjectionType GetProjectionType() const { return m_ProjectionType; }
        bool IsOrthographic() const { return m_ProjectionType == CameraProjectionType::Orthographic; }

        KITE_API void SetPosition(const glm::vec3& position);
        KITE_API void SetPositionD(const glm::dvec3& positionD);
        KITE_API void SetRotation(const glm::vec3& rotation); // Euler angles (Pitch, Yaw, Roll) in degrees
        KITE_API void SetOrientation(const glm::quat& orientation);
        KITE_API void SetWorldTransform(const glm::mat4& transform);
        KITE_API void SetWorldTransformD(const glm::mat4& transform, const glm::dvec3& worldPositionD);
        KITE_API void SetViewMatrix(const glm::mat4& viewMatrix, const glm::vec3& position);

        const glm::vec3& GetPosition() const { return m_Position; }
        const glm::dvec3& GetPositionD() const { return m_PositionD; }
        glm::dvec3 GetWorldPositionD() const { return m_HasAppliedViewOrigin ? (m_AppliedViewOriginD + m_PositionD) : m_PositionD; }
        const glm::dvec3& GetAppliedViewOriginD() const { return m_AppliedViewOriginD; }
        bool HasAppliedViewOrigin() const { return m_HasAppliedViewOrigin; }
        KITE_API PerspectiveCamera MakeRelativeToOrigin(const glm::dvec3& viewOriginD) const;
        const glm::vec3& GetRotation() const { return m_Rotation; }
        const glm::quat& GetOrientation() const { return m_Orientation; }

        const glm::mat4& GetProjectionMatrix() const { return m_ProjectionMatrix; }
        const glm::mat4& GetViewMatrix() const { return m_ViewMatrix; }
        const glm::mat4& GetViewProjectionMatrix() const { return m_ViewProjectionMatrix; }

        // Zero-to-One ([0, 1]) Depth Clip variants for Direct3D 12 and Vulkan
        const glm::mat4& GetProjectionMatrixZO() const { return m_ProjectionMatrixZO; }
        const glm::mat4& GetViewProjectionMatrixZO() const { return m_ViewProjectionMatrixZO; }
        const glm::mat4& GetUnclippedProjectionMatrixZO() const { return m_UnclippedProjectionMatrixZO; }
        bool HasCustomProjection() const { return m_HasCustomProjection; }
        KITE_API void SetCustomProjection(const glm::mat4& projectionMatrix, const glm::mat4& projectionMatrixZO);

        float GetNearClip() const { return m_NearClip; }
        float GetFarClip() const { return m_FarClip; }
        float GetFOV() const { return m_FOV; }
        float GetAspectRatio() const { return m_AspectRatio; }
        float GetOrthographicSize() const { return m_OrthographicSize; }
        KITE_API void SetOrthographicSize(float size);

    private:
        KITE_API void RecalculateViewMatrix();

    private:
        CameraProjectionType m_ProjectionType = CameraProjectionType::Perspective;
        glm::mat4 m_ProjectionMatrix{ 1.0f };
        glm::mat4 m_ProjectionMatrixZO{ 1.0f };
        glm::mat4 m_UnclippedProjectionMatrixZO{ 1.0f };
        glm::mat4 m_ViewMatrix{ 1.0f };
        glm::mat4 m_ViewProjectionMatrix{ 1.0f };
        glm::mat4 m_ViewProjectionMatrixZO{ 1.0f };
        bool m_HasCustomProjection = false;

        glm::vec3 m_Position{ 0.0f, 0.0f, 3.5f };
        glm::dvec3 m_PositionD{ 0.0, 0.0, 3.5 };
        glm::dvec3 m_AppliedViewOriginD{ 0.0 };
        bool m_HasAppliedViewOrigin = false;
        glm::vec3 m_Rotation{ 0.0f, 0.0f, 0.0f }; // Degrees
        glm::quat m_Orientation{ 1.0f, 0.0f, 0.0f, 0.0f };

        float m_FOV = 45.0f;
        float m_OrthographicSize = 10.0f;
        float m_AspectRatio = 1.7777778f;
        float m_NearClip = 0.1f;
        float m_FarClip = 1000.0f;
    };

}
