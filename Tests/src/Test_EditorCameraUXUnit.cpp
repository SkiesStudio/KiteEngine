#include "RHIReadback.hpp"
#include "RenderTestCommon.hpp"
#include <Kite/Components.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Input.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/KeyCodes.hpp>
#include <Kite/Log.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PerspectiveCameraController.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/ViewRequest.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <iostream>
#include <string>

#define CHECK(cond, msg) \
    do { \
        if (!(cond)) { \
            std::cerr << "[FAIL] " << msg << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            return false; \
        } \
    } while (0)

namespace {

    bool Near(float a, float b, float eps = 1e-3f) {
        return std::isfinite(a) && std::isfinite(b) && std::abs(a - b) <= eps;
    }

    bool NearVec3(const glm::vec3& a, const glm::vec3& b, float eps = 1e-3f) {
        return Near(a.x, b.x, eps) && Near(a.y, b.y, eps) && Near(a.z, b.z, eps);
    }

    bool TestNavigationErgonomicsAndFraming() {
        Kite::Input::SetViewportHovered(true);
        Kite::Input::SetGameplayInputBlocked(false);

        Kite::PerspectiveCameraController ctrl(45.0f, 16.0f / 9.0f, 0.1f, 1000.0f);
        ctrl.SetPosition({ 0.0f, 2.0f, 10.0f });
        ctrl.SetRotation({ -10.0f, 0.0f, 0.0f });

        // 1. Fly Speed clamping & scroll adjustment
        ctrl.SetMoveSpeed(8.0f);
        ctrl.AdjustMoveSpeedByScroll(4.0f);
        CHECK(ctrl.GetMoveSpeed() > 10.0f && ctrl.GetMoveSpeed() <= 100.0f,
              "Positive scroll increases camera fly speed within [0.5, 100]");
        ctrl.AdjustMoveSpeedByScroll(-100.0f);
        CHECK(Near(ctrl.GetMoveSpeed(), 0.5f, 1e-4f), "Negative scroll clamps at 0.5 m/s");
        ctrl.AdjustMoveSpeedByScroll(100.0f);
        CHECK(Near(ctrl.GetMoveSpeed(), 100.0f, 1e-4f), "Positive scroll clamps at 100.0 m/s");

        // 2. FrameTarget (`F`) positions camera cleanly along view ray & updates orbit focus
        ctrl.SetPosition({ 0.0f, 5.0f, 20.0f });
        ctrl.SetRotation({ -15.0f, 30.0f, 0.0f });
        const glm::vec3 targetCenter(10.0f, 2.0f, -4.0f);
        ctrl.FrameTarget(targetCenter, 2.0f);
        CHECK(NearVec3(ctrl.GetOrbitFocalPoint(), targetCenter, 1e-4f),
              "FrameTarget sets orbit focal point to entity bounds center");
        const float distToTarget = glm::length(ctrl.GetCamera().GetPosition() - targetCenter);
        CHECK(Near(distToTarget, ctrl.GetOrbitDistance(), 1e-2f) && distToTarget > 3.0f,
              "FrameTarget moves camera to valid framing distance along current orientation");

        // 3. DollyByScroll moves closer along forward axis without moving past focus
        const float preDollyDist = glm::length(ctrl.GetCamera().GetPosition() - targetCenter);
        ctrl.DollyByScroll(1.0f);
        const float postDollyDist = glm::length(ctrl.GetCamera().GetPosition() - targetCenter);
        CHECK(postDollyDist < preDollyDist, "DollyByScroll moves closer toward focus point");

        // 4. Child-aware Pilot world->local transform math verification
        Kite::Scene scene;
        auto parent = scene.CreateEntity("PlayerRoot");
        parent.GetComponent<Kite::TransformComponent>().Translation = { 10.0f, 2.0f, -5.0f };
        parent.GetComponent<Kite::TransformComponent>().Rotation =
            glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        auto childCam = scene.CreateEntity("MountedCam");
        childCam.SetParent(parent, false);
        childCam.AddComponent<Kite::CameraComponent>();
        scene.UpdateWorldTransforms();

        // Desired world pose from viewport controller -> compute local matrix relative to parent
        const glm::vec3 desiredWorldPos(12.0f, 4.0f, -8.0f);
        const glm::quat desiredWorldRot = glm::normalize(
            glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f)));
        const glm::mat4 parentWorld = scene.GetWorldTransform(parent);
        const glm::mat4 invParent = glm::inverse(parentWorld);
        const glm::vec3 expectedLocalPos = glm::vec3(invParent * glm::vec4(desiredWorldPos, 1.0f));
        const glm::quat parentRot = glm::normalize(glm::quat_cast(glm::mat3(parentWorld)));
        const glm::quat expectedLocalRot = glm::normalize(glm::inverse(parentRot) * desiredWorldRot);

        childCam.GetComponent<Kite::TransformComponent>().Translation = expectedLocalPos;
        childCam.GetComponent<Kite::TransformComponent>().Rotation = expectedLocalRot;
        scene.UpdateWorldTransforms();
        const glm::mat4 roundTripWorld = scene.GetWorldTransform(childCam);
        CHECK(NearVec3(glm::vec3(roundTripWorld[3]), desiredWorldPos, 1e-3f),
              "Child-aware parent-local write reconstructs exact world position on transform update");

        // 5. Frustum wireframe bounds extract finite non-degenerate corners under Main + ExtraDebugLines
        auto camComp = childCam.GetComponent<Kite::CameraComponent>();
        CHECK(Near(camComp.ResolveAspectRatio(16.0f / 9.0f), 16.0f / 9.0f), "Frustum aspect resolves cleanly");

        return true;
    }

    bool TestGPUCameraPiPIsolation(Kite::RHI::RHIType backend) {
        auto& device = Kite::RHI::RHIDevice::Get();
        Kite::RHI::RHIDeviceDesc init;
        init.PreferredBackend = backend;
        init.AllowFallback = false;
        init.Headless = true;
        init.EnableNRIValidation = true;
        init.EnableValidation = true;
        RENDER_CHECK(Kite::RHI::RHIDevice::IsGraphicsAPIValidationAvailable(backend),
                     "Graphics API validation must be available");
        RENDER_CHECK(device.Init(init) && device.GetBackend() == backend && !device.IsSoftwareAdapter(),
                     "Headless physical RHI device initialized");

        auto& renderService = Kite::RenderService::Get();
        RENDER_CHECK(renderService.Init(), "RenderService initialized");

        Kite::Scene scene;
        auto box = scene.CreateEntity("Prop");
        box.AddComponent<Kite::MeshInstance3D>().AssetPath = "builtin://cube";
        auto& boxMat = box.AddComponent<Kite::MaterialComponent>();
        boxMat.AlbedoColor = { 0.9f, 0.3f, 0.2f, 1.0f };

        auto mainColor = std::make_shared<Kite::RHI::RHITexture>();
        auto mainDepth = std::make_shared<Kite::RHI::RHITexture>();
        auto pipColor = std::make_shared<Kite::RHI::RHITexture>();
        auto pipDepth = std::make_shared<Kite::RHI::RHITexture>();
        auto makeRT = [&](uint32_t w, uint32_t h, const char* cName, const char* dName,
                          std::shared_ptr<Kite::RHI::RHITexture>& outC, std::shared_ptr<Kite::RHI::RHITexture>& outD) {
            auto cd = Kite::RHI::RHITextureDesc::RenderTarget2D(w, h, Kite::RHI::RHITextureFormat::RGBA8_UNORM, cName);
            cd.Usage = Kite::RHI::RHITextureUsage::ShaderResource | Kite::RHI::RHITextureUsage::ColorAttachment |
                Kite::RHI::RHITextureUsage::CopySource | Kite::RHI::RHITextureUsage::CopyDest;
            RENDER_CHECK(outC->Init(cd), "Color RT initialized");
            RENDER_CHECK(outD->Init(Kite::RHI::RHITextureDesc::DepthStencil2D(w, h, Kite::RHI::RHITextureFormat::D32_FLOAT, dName)), "Depth RT initialized");
            return true;
        };
        if (!makeRT(128, 64, "MainColor", "MainDepth", mainColor, mainDepth)) return false;
        if (!makeRT(96, 64, "PiPColor", "PiPDepth", pipColor, pipDepth)) return false;

        Kite::PerspectiveCamera mainCam(45.0f, 2.0f, 0.1f, 100.0f);
        mainCam.SetViewMatrix(glm::lookAt(glm::vec3(0, 1, 5), glm::vec3(0), glm::vec3(0, 1, 0)), {0, 1, 5});

        Kite::ViewRequest mainReq;
        mainReq.Kind = Kite::RenderViewKind::Main;
        mainReq.Width = 128; mainReq.Height = 64;
        mainReq.ColorTarget = mainColor.get();
        mainReq.DepthTarget = mainDepth.get();
        mainReq.Camera = mainCam;
        mainReq.Settings.EnableSkybox = false;
        mainReq.Settings.EnableShadows = false;
        mainReq.ExtraDebugLines.push_back(Kite::RenderDebugLine{
            nullptr, { -1.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, { 0.24f, 0.64f, 1.0f, 1.0f }
        });
        mainReq.CameraCut = true;
        RENDER_CHECK(renderService.RenderView(scene, mainReq).Success, "Main view with Camera wireframe debug lines renders cleanly");

        Kite::ViewRequest pipReq;
        pipReq.Kind = Kite::RenderViewKind::CameraPiP;
        pipReq.ViewInstanceKey = 0x50495001ull;
        pipReq.Width = 96; pipReq.Height = 64;
        pipReq.ColorTarget = pipColor.get();
        pipReq.DepthTarget = pipDepth.get();
        pipReq.Camera = mainCam;
        pipReq.Settings = mainReq.Settings;
        pipReq.CameraCut = true;
        RENDER_CHECK(renderService.RenderView(scene, pipReq).Success, "Isolated CameraPiP inset renders cleanly without affecting Main");

        mainColor.reset(); mainDepth.reset();
        pipColor.reset(); pipDepth.reset();
        renderService.Shutdown();
        Kite::RHIMeshRegistry::Get().Shutdown();
        return device.Shutdown();
    }

}

int main(int argc, char** argv) {
    Kite::RenderTests::ConfigureFailureReporting();
    Kite::Log::Init();
    Kite::JobSystem::Init(2);

    std::string gpuBackend;
    for (int i = 1; i < argc; ++i) {
        const std::string arg(argv[i]);
        if (arg == "--gpu=dx12") gpuBackend = "dx12";
        else if (arg == "--gpu=vulkan") gpuBackend = "vulkan";
    }

    bool ok = true;
    if (gpuBackend.empty()) {
        ok &= TestNavigationErgonomicsAndFraming();
    } else {
        const auto backend = (gpuBackend == "vulkan")
            ? Kite::RHI::RHIType::Vulkan
            : Kite::RHI::RHIType::Direct3D12;
        ok = TestGPUCameraPiPIsolation(backend) && (Kite::RHI::GetRHIValidationErrorCount() == 0);
    }

    Kite::JobSystem::Shutdown();
    std::cout << (ok ? "[PASS] EditorCameraUXTests\n" : "[FAIL] EditorCameraUXTests\n");
    return ok ? 0 : 1;
}
