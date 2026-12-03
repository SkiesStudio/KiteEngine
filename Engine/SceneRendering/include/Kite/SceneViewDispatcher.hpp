#pragma once
#include <Kite/Export.hpp>

#include <Kite/PerspectiveCamera.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/ViewRequest.hpp>

#include <cstdint>
#include <memory>
#include <vector>

namespace Kite {

    class Scene;
    class PhysicsScene;

    namespace RHI {
        class RHITexture;
        class RHIViewTargets;
    }

    struct ViewDispatchParams {
        uint32_t Width = 1280;
        uint32_t Height = 720;
        SceneRenderSettings BaseSettings;
        PhysicsScene* Physics = nullptr;
        RHI::RHITexture* MainColorTarget = nullptr;
        RHI::RHITexture* MainDepthTarget = nullptr;
        std::shared_ptr<RHI::RHIViewTargets> MainViewTargets;
        bool IsGameplayView = true;
        bool TransformsCurrent = true;
        float DeltaTime = 1.0f / 60.0f;
        const PerspectiveCamera* MainCameraOverride = nullptr;
        bool ForceMainCameraCut = false;
        const std::vector<RenderDebugLine>* MainExtraDebugLines = nullptr;
        bool RenderTargetTexturesOnlyWhenActive = false;
        uint64_t ProfilerFrameIndex = 0;
    };

    /**
     * Consumes pure-simulation CameraDirector descriptors from Engine/Scene,
     * acquires GPU/offscreen render targets from RuntimeRenderTargetRegistry,
     * and dispatches ordered views through RenderService::RenderView().
     */
    class SceneViewDispatcher {
    public:
        KITE_API static RenderResult SubmitViews(Scene& scene, const ViewDispatchParams& params);
    };

} // namespace Kite
