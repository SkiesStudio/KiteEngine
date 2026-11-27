#pragma once

#include <Axle/Components.hpp>
#include <Axle/CameraComponents.hpp>
#include <Axle/PerspectiveCamera.hpp>
#include <Axle/SceneRenderSettings.hpp>
#include <Axle/RenderWorld.hpp>
#include <Axle/ViewRequest.hpp>
#include <Axle/UUID.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Axle {

    class Scene;
    class PhysicsScene;
    class Framebuffer;

    namespace RHI {
        class RHITexture;
        class RHIViewTargets;
    }

    /**
     * Evaluates CameraFollowComponent, SpringArmComponent, and CameraShakeComponent
     * during SimulationPhase::LatePresentation prior to world transform propagation.
     */
    class CameraRigSystem {
    public:
        static void Update(Scene& scene, float dt, PhysicsScene* physicsScene);
        static void ResetState(Scene& scene);
    };

    struct CameraPose {
        bool Valid = false;
        glm::vec3 Position{ 0.0f };
        glm::quat Orientation{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec3 Forward{ 0.0f, 0.0f, -1.0f };
        glm::vec3 Up{ 0.0f, 1.0f, 0.0f };
        glm::vec3 Velocity{ 0.0f };
        float FOV = 45.0f;
        float OrthoSize = 10.0f;
        float NearClip = 0.1f;
        float FarClip = 1000.0f;
        float AspectRatio = 16.0f / 9.0f;
        bool IsOrthographic = false;
        UUID SourceCameraUUID{ 0 };
    };

    struct DirectedCameraView {
        UUID CameraUUID{ 0 };
        int Priority = 0;
        bool Primary = false;
        PerspectiveCamera Camera;
        uint32_t CullingMask = 0xFFFFFFFFu;
        glm::vec4 ViewportRect{ 0.0f, 0.0f, 1.0f, 1.0f };
        ViewClearMode ClearMode = ViewClearMode::ClearColorAndDepth;
        std::string TargetTextureId;
        uint32_t TargetTextureWidth = 512;
        uint32_t TargetTextureHeight = 512;
        bool OverridePostProcess = false;
        CameraPostProcessOverrides PostProcess;
    };

    /**
     * Authoritative per-scene camera resolver, blend state machine, and multi-view dispatcher.
     * Both EditorLayer (Play Mode) and RuntimeLayer dispatch views through CameraDirector so
     * priority switching, transitions, post-process overrides, offscreen render targets, and
     * split-screen/overlay ViewportRects behave identically across Editor and shipped builds.
     */
    class CameraDirector {
    public:
        void Reset();

        void SetDefaultViewportAspect(float aspect) {
            if (std::isfinite(aspect) && aspect > 0.01f) m_DefaultViewportAspect = aspect;
        }
        float GetDefaultViewportAspect() const { return m_DefaultViewportAspect; }

        void Evaluate(Scene& scene, float dt, float defaultViewportAspect = -1.0f);

        bool HasActiveCamera() const { return m_HasActiveCamera && m_ActivePose.Valid; }
        UUID GetActiveCameraUUID() const { return m_ActiveCameraUUID; }
        const CameraPose& GetActivePose() const { return m_ActivePose; }
        const PerspectiveCamera& GetBlendedCamera() const { return m_BlendedCamera; }
        bool IsBlending() const { return m_Blending; }
        bool ConsumeCameraCut();
        bool PeekCameraCut() const { return m_PendingCameraCut; }
        bool HasMainPostProcessOverride() const { return m_HasMainPostProcess; }
        const CameraPostProcessOverrides& GetMainPostProcessOverrides() const { return m_MainPostProcess; }
        uint32_t GetMainCullingMask() const { return m_MainCullingMask; }
        const glm::vec4& GetMainViewportRect() const { return m_MainViewportRect; }
        ViewClearMode GetMainClearMode() const { return m_MainClearMode; }

        const std::vector<DirectedCameraView>& GetTargetTextureViews() const { return m_TargetTextureViews; }
        const std::vector<DirectedCameraView>& GetViewportOverlayViews() const { return m_ViewportOverlayViews; }

        struct ViewDispatchParams {
            uint32_t Width = 1280;
            uint32_t Height = 720;
            SceneRenderSettings BaseSettings;
            PhysicsScene* Physics = nullptr;
            RHI::RHITexture* MainColorTarget = nullptr;
            RHI::RHITexture* MainDepthTarget = nullptr;
            std::shared_ptr<RHI::RHIViewTargets> MainViewTargets;
            std::shared_ptr<Framebuffer> MainGLTargetFBO;
            bool IsGameplayView = true;
            bool TransformsCurrent = true;
            float DeltaTime = 1.0f / 60.0f;
            const PerspectiveCamera* MainCameraOverride = nullptr;
            bool ForceMainCameraCut = false;
            const std::vector<RenderDebugLine>* MainExtraDebugLines = nullptr;
            bool RenderTargetTexturesOnlyWhenActive = false;
        };

        RenderResult SubmitViews(Scene& scene, const ViewDispatchParams& params);

    private:
        struct BlendSnapshot {
            bool Valid = false;
            glm::vec3 Position{ 0.0f };
            glm::quat Orientation{ 1.0f, 0.0f, 0.0f, 0.0f };
            float FOV = 45.0f;
            float OrthoSize = 10.0f;
            float NearClip = 0.1f;
            float FarClip = 1000.0f;
            float AspectRatio = 16.0f / 9.0f;
            bool IsOrthographic = false;
            glm::mat4 ProjectionMatrix{ 1.0f };
            glm::mat4 ProjectionMatrixZO{ 1.0f };
        };

        UUID m_ActiveCameraUUID{ 0 };
        bool m_HasActiveCamera = false;
        CameraPose m_ActivePose{};
        PerspectiveCamera m_BlendedCamera{};
        BlendSnapshot m_LastSnapshot{};
        BlendSnapshot m_FromSnapshot{};
        bool m_Blending = false;
        float m_BlendElapsed = 0.0f;
        float m_BlendDuration = 0.0f;
        CameraBlendCurve m_BlendCurve = CameraBlendCurve::SmoothStep;
        bool m_PendingCameraCut = true;
        float m_DefaultViewportAspect = 16.0f / 9.0f;
        float m_LastViewportAspect = 16.0f / 9.0f;

        uint32_t m_MainCullingMask = 0xFFFFFFFFu;
        glm::vec4 m_MainViewportRect{ 0.0f, 0.0f, 1.0f, 1.0f };
        ViewClearMode m_MainClearMode = ViewClearMode::ClearColorAndDepth;
        bool m_HasMainPostProcess = false;
        CameraPostProcessOverrides m_MainPostProcess{};

        std::vector<DirectedCameraView> m_TargetTextureViews;
        std::vector<DirectedCameraView> m_ViewportOverlayViews;
    };

}
