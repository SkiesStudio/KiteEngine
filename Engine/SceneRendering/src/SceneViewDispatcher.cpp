#include <Axle/SceneViewDispatcher.hpp>
#include <Axle/CameraDirector.hpp>
#include <Axle/Scene.hpp>
#include <Axle/RenderService.hpp>
#include <Axle/RuntimeRenderTargetRegistry.hpp>
#include <Axle/RHI/RHIDevice.hpp>

namespace Axle {

    RenderResult SceneViewDispatcher::SubmitViews(Scene& scene, const ViewDispatchParams& params) {
        RenderResult mainResult;
        auto& director = scene.GetCameraDirector();
        auto& renderService = RenderService::Get();
        auto& rtRegistry = RuntimeRenderTargetRegistry::Get();
        const bool isNative = RHI::RHIDevice::Get().IsNativeReady();

        const auto& targetTextureViews = director.GetTargetTextureViews();
        const auto& viewportOverlayViews = director.GetViewportOverlayViews();

        // 1. Render all TargetTextureId cameras BEFORE Main so 3D screens & 2D minimaps sample live textures
        if (!params.RenderTargetTexturesOnlyWhenActive || scene.IsRuntimeSimulationActive() || !targetTextureViews.empty()) {
            for (const auto& rtView : targetTextureViews) {
                ViewRequest req;
                req.Kind = RenderViewKind::SecondaryCamera;
                req.Width = rtView.TargetTextureWidth;
                req.Height = rtView.TargetTextureHeight;
                req.Camera = rtView.Camera;
                req.Settings = params.BaseSettings;
                req.Settings.ShowPhysicsDebug = false;
                if (rtView.OverridePostProcess) {
                    rtView.PostProcess.ApplyTo(req.Settings);
                }
                req.ViewportRect = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
                req.ClearMode = rtView.ClearMode;
                req.CullingMask = rtView.CullingMask;
                req.IsGameplayView = params.IsGameplayView;
                req.ViewInstanceKey = static_cast<uint64_t>(rtView.CameraUUID) ^ 0x525443414D000000ull;
                req.SkipTargetTextureId = rtView.TargetTextureId;
                req.PhysicsScene = params.Physics;
                req.Name = "RenderTarget:" + rtView.TargetTextureId;
                req.CameraCut = params.ForceMainCameraCut;
                req.TransformsCurrent = params.TransformsCurrent;
                req.DeltaTime = params.DeltaTime;

                if (isNative) {
                    const auto nativeTargets = rtRegistry.AcquireNative(
                        rtView.TargetTextureId, rtView.TargetTextureWidth, rtView.TargetTextureHeight);
                    if (!nativeTargets.Color || !nativeTargets.Color->IsValid()) {
                        RenderResult err;
                        err.Success = false;
                        err.ErrorMessage = "Failed to acquire native render target: " + rtView.TargetTextureId;
                        return err;
                    }
                    req.ColorTarget = nativeTargets.Color.get();
                    req.DepthTarget = nativeTargets.Depth.get();
                } else {
                    const auto glFBO = rtRegistry.AcquireGL(
                        rtView.TargetTextureId, rtView.TargetTextureWidth, rtView.TargetTextureHeight);
                    if (!glFBO) {
                        RenderResult err;
                        err.Success = false;
                        err.ErrorMessage = "Failed to acquire GL render target: " + rtView.TargetTextureId;
                        return err;
                    }
                    req.GLTargetFBO = glFBO;
                }

                const RenderResult rtRes = renderService.RenderView(scene, req);
                if (!rtRes.Success) {
                    return rtRes;
                }
            }
        }

        // 2. Render Main view
        ViewRequest mainReq;
        mainReq.Kind = RenderViewKind::Main;
        mainReq.Width = params.Width;
        mainReq.Height = params.Height;
        mainReq.Camera = params.MainCameraOverride ? *params.MainCameraOverride : director.GetBlendedCamera();
        mainReq.Settings = params.BaseSettings;
        if (!params.MainCameraOverride && director.HasMainPostProcessOverride()) {
            director.GetMainPostProcessOverrides().ApplyTo(mainReq.Settings);
        }
        mainReq.ViewportRect = params.MainCameraOverride ? glm::vec4(0.0f, 0.0f, 1.0f, 1.0f) : director.GetMainViewportRect();
        mainReq.ClearMode = params.MainCameraOverride ? ViewClearMode::ClearColorAndDepth : director.GetMainClearMode();
        mainReq.CullingMask = params.MainCameraOverride ? 0xFFFFFFFFu : director.GetMainCullingMask();
        mainReq.IsGameplayView = params.IsGameplayView;
        mainReq.ViewInstanceKey = 0;
        mainReq.ViewTargets = params.MainViewTargets;
        mainReq.ColorTarget = params.MainColorTarget;
        mainReq.DepthTarget = params.MainDepthTarget;
        mainReq.GLTargetFBO = params.MainGLTargetFBO;
        mainReq.PhysicsScene = params.Physics;
        if (params.MainExtraDebugLines && !params.MainExtraDebugLines->empty()) {
            mainReq.ExtraDebugLines = *params.MainExtraDebugLines;
        }
        mainReq.Name = "MainView";
        const bool directorCut = director.ConsumeCameraCut();
        mainReq.CameraCut = params.ForceMainCameraCut || (!params.MainCameraOverride && directorCut);
        mainReq.TransformsCurrent = params.TransformsCurrent;
        mainReq.DeltaTime = params.DeltaTime;

        mainResult = renderService.RenderView(scene, mainReq);
        if (!mainResult.Success) {
            return mainResult;
        }

        // 3. Render secondary sub-rect ViewportRect overlays (when not overridden by Editor/Eject camera)
        if (!params.MainCameraOverride) {
            for (const auto& ov : viewportOverlayViews) {
                ViewRequest ovReq;
                ovReq.Kind = RenderViewKind::SecondaryCamera;
                ovReq.Width = params.Width;
                ovReq.Height = params.Height;
                ovReq.Camera = ov.Camera;
                ovReq.Settings = params.BaseSettings;
                ovReq.Settings.ShowPhysicsDebug = false;
                if (ov.OverridePostProcess) {
                    ov.PostProcess.ApplyTo(ovReq.Settings);
                }
                ovReq.ViewportRect = ov.ViewportRect;
                ovReq.ClearMode = ov.ClearMode;
                ovReq.CullingMask = ov.CullingMask;
                ovReq.IsGameplayView = params.IsGameplayView;
                ovReq.ViewInstanceKey = static_cast<uint64_t>(ov.CameraUUID) ^ 0x4F564C5900000000ull;
                ovReq.ViewTargets = nullptr; // Do not alias MainViewTargets onto secondary overlay policies
                ovReq.ColorTarget = params.MainColorTarget;
                ovReq.DepthTarget = params.MainDepthTarget;
                ovReq.GLTargetFBO = params.MainGLTargetFBO;
                ovReq.PhysicsScene = params.Physics;
                ovReq.Name = "OverlayCamera";
                ovReq.CameraCut = params.ForceMainCameraCut;
                ovReq.TransformsCurrent = params.TransformsCurrent;
                ovReq.DeltaTime = params.DeltaTime;

                const RenderResult ovRes = renderService.RenderView(scene, ovReq);
                if (!ovRes.Success) {
                    return ovRes;
                }
            }
        }

        return mainResult;
    }

} // namespace Axle
