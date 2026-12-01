#include "RHIReadback.hpp"
#include "RenderTestCommon.hpp"
#include <Kite/PrefabSerializer.hpp>
#include <Kite/Components.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/ViewRequest.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <unordered_set>
#include <vector>

#define CHECK(cond, msg) \
    do { \
        if (!(cond)) { \
            std::cerr << "[FAIL] " << msg << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            return false; \
        } \
    } while (0)

namespace {

    bool Near(float a, float b, float eps = 1e-3f) {
        return std::abs(a - b) <= eps;
    }

    bool NearVec3(const glm::vec3& a, const glm::vec3& b, float eps = 1e-3f) {
        return Near(a.x, b.x, eps) && Near(a.y, b.y, eps) && Near(a.z, b.z, eps);
    }

    bool IsOrthonormalRightHanded(const glm::mat3& m, float eps = 1e-3f) {
        const glm::mat3 prod = glm::transpose(m) * m;
        for (int c = 0; c < 3; ++c) {
            for (int r = 0; r < 3; ++r) {
                const float expected = (c == r) ? 1.0f : 0.0f;
                if (!Near(prod[c][r], expected, eps)) return false;
            }
        }
        return Near(glm::determinant(m), 1.0f, eps);
    }

    bool TestPerspectiveCameraScaleSafeAndRollPreserving() {
        Kite::PerspectiveCamera cam;
        const glm::vec3 expectedPos(4.0f, 7.5f, -3.25f);
        const glm::vec3 expectedRot(-15.0f, 40.0f, 25.0f);

        // Non-uniform parent/camera scale + YXZ Euler rotation
        const glm::mat4 rot =
            glm::rotate(glm::mat4(1.0f), glm::radians(expectedRot.y), glm::vec3(0.0f, 1.0f, 0.0f)) *
            glm::rotate(glm::mat4(1.0f), glm::radians(expectedRot.x), glm::vec3(1.0f, 0.0f, 0.0f)) *
            glm::rotate(glm::mat4(1.0f), glm::radians(expectedRot.z), glm::vec3(0.0f, 0.0f, 1.0f));
        const glm::mat4 scaledWorld = glm::translate(glm::mat4(1.0f), expectedPos) *
            rot * glm::scale(glm::mat4(1.0f), glm::vec3(3.0f, 0.5f, 2.0f));

        cam.SetWorldTransform(scaledWorld);
        CHECK(NearVec3(cam.GetPosition(), expectedPos), "Position matches world translation");
        CHECK(NearVec3(cam.GetRotation(), expectedRot, 0.05f), "Roll, pitch, and yaw round-trip cleanly");

        const glm::mat3 viewBasis(cam.GetViewMatrix());
        CHECK(IsOrthonormalRightHanded(viewBasis), "View matrix rotation stays orthonormal with non-uniform scale");

        // Compare against unscaled Rigid camera transform
        Kite::PerspectiveCamera unscaledCam;
        unscaledCam.SetPosition(expectedPos);
        unscaledCam.SetRotation(expectedRot);
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                CHECK(Near(cam.GetViewMatrix()[c][r], unscaledCam.GetViewMatrix()[c][r], 1e-3f),
                      "Scaled world view matrix matches unscaled rigid inverse");
            }
        }

        // Negative scale must still yield a valid det=+1 orthonormal camera basis
        const glm::mat4 negScaleWorld = glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 2.0f, 3.0f)) *
            rot * glm::scale(glm::mat4(1.0f), glm::vec3(-2.0f, 1.0f, 1.5f));
        cam.SetWorldTransform(negScaleWorld);
        CHECK(IsOrthonormalRightHanded(glm::mat3(cam.GetViewMatrix())),
              "Negative scale yields valid right-handed orthonormal view matrix");

        // Gimbal lock (+/-90 deg pitch) must remain finite
        const glm::mat4 gimbal = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 10.0f, 0.0f)) *
            glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
        cam.SetWorldTransform(gimbal);
        const glm::vec3 gRot = cam.GetRotation();
        CHECK(std::isfinite(gRot.x) && std::isfinite(gRot.y) && std::isfinite(gRot.z),
              "Gimbal lock pitch produces finite Euler angles");

        // SetOrientation round-trip
        const glm::quat q = glm::normalize(unscaledCam.GetOrientation());
        Kite::PerspectiveCamera quatCam;
        quatCam.SetPosition(expectedPos);
        quatCam.SetOrientation(q);
        CHECK(NearVec3(quatCam.GetRotation(), expectedRot, 0.05f), "SetOrientation preserves Pitch/Yaw/Roll");
        return true;
    }

    Kite::Entity FindByName(Kite::Scene& scene, std::string_view name) {
        auto view = scene.GetRegistry().view<Kite::TagComponent>();
        for (auto entity : view) {
            if (view.get<Kite::TagComponent>(entity).Tag == name) {
                return Kite::Entity{ entity, &scene };
            }
        }
        return Kite::Entity{};
    }

    bool TestCameraComponentPersistenceAndCopy() {
        const auto workDir = std::filesystem::path(KITE_TEST_WORKSPACE_DIR) / "CameraFoundationUnit";
        std::error_code ec;
        std::filesystem::remove_all(workDir, ec);
        std::filesystem::create_directories(workDir, ec);

        auto srcScene = std::make_shared<Kite::Scene>();
        auto e = srcScene->CreateEntity("SecurityCam");
        auto& cam = e.AddComponent<Kite::CameraComponent>();
        cam.Projection = Kite::CameraProjectionType::Orthographic;
        cam.FOV = 62.5f;
        cam.OrthoSize = 18.0f;
        cam.NearClip = 0.25f;
        cam.FarClip = 450.0f;
        cam.AspectMode = Kite::CameraAspectMode::FixedAspect;
        cam.FixedAspectRatio = 2.35f;
        cam.Primary = true;
        cam.Priority = 15;
        cam.CullingMask = 0x000000A5u;
        cam.ViewportRect = glm::vec4(0.1f, 0.2f, 0.5f, 0.6f);
        cam.ClearMode = Kite::CameraClearMode::ClearDepthOnly;
        cam.TargetTextureId = "SecurityMonitor";
        cam.TargetTextureWidth = 640;
        cam.TargetTextureHeight = 360;
        cam.BlendTime = 1.25f;
        cam.BlendCurve = Kite::CameraBlendCurve::EaseInOut;
        cam.OverridePostProcess = true;
        cam.PostProcess.OverrideExposure = true;
        cam.PostProcess.Exposure = 2.4f;
        cam.PostProcess.OverrideToneMappingMode = true;
        cam.PostProcess.ToneMappingMode = 2;
        cam.PostProcess.OverrideBloomIntensity = true;
        cam.PostProcess.BloomIntensity = 1.75f;
        cam.PostProcess.OverrideBloomThreshold = true;
        cam.PostProcess.BloomThreshold = 0.65f;
        cam.PostProcess.OverrideBloomTint = true;
        cam.PostProcess.BloomTint = glm::vec3(1.1f, 0.9f, 0.7f);
        cam.PostProcess.OverrideGamma = true;
        cam.PostProcess.Gamma = 2.4f;
        cam.PostProcess.OverrideWhitePoint = true;
        cam.PostProcess.WhitePoint = 6.5f;

        const auto sceneFile = workDir / "cam_test.kitescene";
        Kite::SceneSerializer ser(srcScene.get());
        CHECK(ser.Serialize(sceneFile.string()), "SceneSerializer::Serialize succeeds");

        Kite::Scene dstScene;
        Kite::SceneSerializer deser(&dstScene);
        CHECK(deser.Deserialize(sceneFile.string()), "SceneSerializer::Deserialize succeeds");
        auto loadedE = FindByName(dstScene, "SecurityCam");
        CHECK(loadedE && loadedE.HasComponent<Kite::CameraComponent>(), "Deserialized entity has CameraComponent");

        const auto verifyCam = [&](const Kite::CameraComponent& c, const char* label) -> bool {
            CHECK(c.Projection == Kite::CameraProjectionType::Orthographic, label);
            CHECK(Near(c.FOV, 62.5f) && Near(c.OrthoSize, 18.0f), label);
            CHECK(Near(c.NearClip, 0.25f) && Near(c.FarClip, 450.0f), label);
            CHECK(c.AspectMode == Kite::CameraAspectMode::FixedAspect && Near(c.FixedAspectRatio, 2.35f), label);
            CHECK(c.Primary && c.Priority == 15 && c.CullingMask == 0x000000A5u, label);
            CHECK(Near(c.ViewportRect.x, 0.1f) && Near(c.ViewportRect.w, 0.6f), label);
            CHECK(c.ClearMode == Kite::CameraClearMode::ClearDepthOnly, label);
            CHECK(c.TargetTextureId == "SecurityMonitor" && c.TargetTextureWidth == 640 && c.TargetTextureHeight == 360, label);
            CHECK(Near(c.BlendTime, 1.25f) && c.BlendCurve == Kite::CameraBlendCurve::EaseInOut, label);
            CHECK(c.OverridePostProcess && c.PostProcess.OverrideExposure && Near(c.PostProcess.Exposure, 2.4f), label);
            CHECK(c.PostProcess.OverrideToneMappingMode && c.PostProcess.ToneMappingMode == 2, label);
            CHECK(c.PostProcess.OverrideBloomIntensity && Near(c.PostProcess.BloomIntensity, 1.75f), label);
            CHECK(c.PostProcess.OverrideBloomThreshold && Near(c.PostProcess.BloomThreshold, 0.65f), label);
            CHECK(c.PostProcess.OverrideBloomTint && NearVec3(c.PostProcess.BloomTint, {1.1f, 0.9f, 0.7f}), label);
            CHECK(c.PostProcess.OverrideGamma && Near(c.PostProcess.Gamma, 2.4f), label);
            CHECK(c.PostProcess.OverrideWhitePoint && Near(c.PostProcess.WhitePoint, 6.5f), label);
            return true;
        };
        if (!verifyCam(loadedE.GetComponent<Kite::CameraComponent>(), "SceneSerializer round-trip")) return false;

        // PrefabSerializer round-trip
        const auto asmFile = workDir / "cam_prefab.kiteasset";
        CHECK(Kite::PrefabSerializer::Serialize(asmFile, e), "PrefabSerializer::Serialize succeeds");
        Kite::Scene asmScene;
        auto inst = Kite::PrefabSerializer::Deserialize(asmFile, &asmScene);
        CHECK(inst && inst.HasComponent<Kite::CameraComponent>(), "PrefabSerializer::Deserialize preserves CameraComponent");
        if (!verifyCam(inst.GetComponent<Kite::CameraComponent>(), "PrefabSerializer round-trip")) return false;

        // Scene::Copy & DuplicateEntity
        auto copied = Kite::Scene::Copy(srcScene);
        CHECK(copied != nullptr, "Scene::Copy succeeds");
        auto copiedE = FindByName(*copied, "SecurityCam");
        if (!verifyCam(copiedE.GetComponent<Kite::CameraComponent>(), "Scene::Copy round-trip")) return false;
        auto dup = srcScene->DuplicateEntity(e);
        if (!verifyCam(dup.GetComponent<Kite::CameraComponent>(), "DuplicateEntity preserves CameraComponent")) return false;

        // ApplyToCamera & ApplyPostProcessOverrides
        Kite::PerspectiveCamera applied;
        cam.ApplyToCamera(applied, 1.0f);
        CHECK(applied.IsOrthographic() && Near(applied.GetAspectRatio(), 2.35f) && Near(applied.GetOrthographicSize(), 18.0f),
              "ApplyToCamera sets Ortho + FixedAspect");
        Kite::SceneRenderSettings rsettings;
        cam.ApplyPostProcessOverrides(rsettings);
        CHECK(Near(rsettings.Exposure, 2.4f) && rsettings.ToneMappingMode == 2 && Near(rsettings.BloomIntensity, 1.75f),
              "ApplyPostProcessOverrides writes overridden fields");

        std::filesystem::remove_all(workDir, ec);
        return true;
    }

    bool TestSceneExtractionCullingMaskAspectAndGameplayVisibility() {
        Kite::Scene scene;

        auto camLow = scene.CreateEntity("LowCam");
        auto& ccLow = camLow.AddComponent<Kite::CameraComponent>(30.0f, 0.1f, 500.0f, true);
        ccLow.Priority = 1;

        auto camHigh = scene.CreateEntity("HighCam");
        auto& ccHigh = camHigh.AddComponent<Kite::CameraComponent>(75.0f, 0.2f, 200.0f, false);
        ccHigh.Priority = 10;
        ccHigh.AspectMode = Kite::CameraAspectMode::FixedAspect;
        ccHigh.FixedAspectRatio = 2.0f;

        auto meshLayer0 = scene.CreateEntity("BoxLayer0");
        meshLayer0.SetLayer(0);
        meshLayer0.AddComponent<Kite::MeshInstance3D>().AssetPath = "builtin://cube";

        auto meshLayer2 = scene.CreateEntity("BoxLayer2");
        meshLayer2.SetLayer(2);
        meshLayer2.AddComponent<Kite::MeshInstance3D>().AssetPath = "builtin://cube";

        auto meshHiddenInGame = scene.CreateEntity("HelperBox");
        meshHiddenInGame.SetLayer(0);
        meshHiddenInGame.SetHiddenInGame(true);
        meshHiddenInGame.AddComponent<Kite::MeshInstance3D>().AssetPath = "builtin://cube";

        // 1. All layers, non-gameplay edit view, fallback camera picks Priority 10 (FixedAspect 2.0)
        {
            Kite::SceneExtractionOptions opts;
            opts.FallbackAspectRatio = 1.25f;
            opts.SkipTargetTextureId = "rt://MonitorA";
            const auto world = Kite::ExtractRenderWorld(scene, opts);
            CHECK(Near(world.Camera.FOV, 75.0f) && Near(world.Camera.AspectRatio, 2.0f),
                  "Fallback camera picks highest priority and applies FixedAspect");
            CHECK(world.Meshes.size() == 3, "Edit view includes HiddenInGame meshes");
            CHECK(world.SkipTargetTextureId == "MonitorA", "SkipTargetTextureId normalizes rt:// prefix");
        }

        // 2. Gameplay view hides HiddenInGame and CullingMask filters layer 2
        {
            Kite::SceneExtractionOptions opts;
            opts.IsGameplayViewOverride = true;
            opts.CullingMask = (1u << 2);
            const auto world = Kite::ExtractRenderWorld(scene, opts);
            CHECK(world.Meshes.size() == 1 && world.Meshes[0].Tag == "BoxLayer2",
                  "CullingMask + IsGameplayViewOverride filters to BoxLayer2 only");
        }
        return true;
    }

    bool TestViewportRectAndRuntimeRenderTargetRegistryCPU() {
        const auto full = Kite::ResolveViewportPixelRect({0.0f, 0.0f, 1.0f, 1.0f}, 1280, 720);
        CHECK(full.X == 0 && full.Y == 0 && full.Width == 1280 && full.Height == 720 && full.IsFullTarget(1280, 720),
              "Full normalized rect resolves to full pixel extent");

        const auto rightHalf = Kite::ResolveViewportPixelRect({0.5f, 0.0f, 0.5f, 1.0f}, 128, 64);
        CHECK(rightHalf.X == 64 && rightHalf.Y == 0 && rightHalf.Width == 64 && rightHalf.Height == 64 && !rightHalf.IsFullTarget(128, 64),
              "Right half split-screen resolves cleanly");

        const auto clamped = Kite::ResolveViewportPixelRect({0.75f, 0.5f, 0.8f, 0.9f}, 100, 100);
        CHECK(clamped.X == 75 && clamped.Y == 50 && clamped.Width == 25 && clamped.Height == 50,
              "Oversized normalized rect clamps inside target bounds");

        CHECK(Kite::RuntimeRenderTargetRegistry::IsRuntimeTargetPath("rt://SecCam"), "IsRuntimeTargetPath detects rt://");
        CHECK(!Kite::RuntimeRenderTargetRegistry::IsRuntimeTargetPath("textures/albedo.png"), "Normal paths return false");
        CHECK(Kite::RuntimeRenderTargetRegistry::NormalizeTargetId(" rt://SecCam ") == "SecCam", "NormalizeTargetId strips prefix & whitespace");
        CHECK(Kite::RuntimeRenderTargetRegistry::MakeTargetPath("SecCam") == "rt://SecCam", "MakeTargetPath formats URI");
        return true;
    }

    bool TestGPUMultiViewAndRenderTargets(Kite::RHI::RHIType backend) {
        auto& device = Kite::RHI::RHIDevice::Get();
        Kite::RHI::RHIDeviceDesc init;
        init.PreferredBackend = backend;
        init.AllowFallback = false;
        init.Headless = true;
        init.EnableNRIValidation = true;
        init.EnableValidation = true;
        RENDER_CHECK(Kite::RHI::RHIDevice::IsGraphicsAPIValidationAvailable(backend),
                     "Graphics API validation must be available for native camera foundation test");
        RENDER_CHECK(device.Init(init) && device.GetBackend() == backend && !device.IsSoftwareAdapter(),
                     "Headless physical RHI device initialized");

        auto& renderService = Kite::RenderService::Get();
        RENDER_CHECK(renderService.Init(), "RenderService initializes cleanly");

        // Shared target 128x64 for SplitScreen + ClearMode tests
        Kite::RHI::RHITextureDesc colorDesc = Kite::RHI::RHITextureDesc::RenderTarget2D(
            128, 64, Kite::RHI::RHITextureFormat::RGBA8_UNORM, "CamTest_Color");
        colorDesc.Usage = Kite::RHI::RHITextureUsage::ShaderResource |
            Kite::RHI::RHITextureUsage::ColorAttachment |
            Kite::RHI::RHITextureUsage::CopySource |
            Kite::RHI::RHITextureUsage::CopyDest;
        auto colorTex = std::make_shared<Kite::RHI::RHITexture>();
        RENDER_CHECK(colorTex->Init(colorDesc), "Shared color target created");

        Kite::RHI::RHITextureDesc depthDesc = Kite::RHI::RHITextureDesc::DepthStencil2D(
            128, 64, Kite::RHI::RHITextureFormat::D32_FLOAT, "CamTest_Depth");
        auto depthTex = std::make_shared<Kite::RHI::RHITexture>();
        RENDER_CHECK(depthTex->Init(depthDesc), "Shared depth target created");

        Kite::Scene emptyScene;
        Kite::PerspectiveCamera orthoCam(45.0f, 1.0f, 0.1f, 100.0f);
        orthoCam.SetViewMatrix(glm::lookAt(glm::vec3(0, 0, 4), glm::vec3(0), glm::vec3(0, 1, 0)), {0, 0, 4});

        // 1. Split-screen sub-rect clears (Left = Red, Right = Blue)
        {
            Kite::ViewRequest leftReq;
            leftReq.Kind = Kite::RenderViewKind::Main;
            leftReq.Width = 128; leftReq.Height = 64;
            leftReq.ViewportRect = { 0.0f, 0.0f, 0.5f, 1.0f };
            leftReq.ClearMode = Kite::ViewClearMode::ClearColorAndDepth;
            leftReq.ColorTarget = colorTex.get();
            leftReq.DepthTarget = depthTex.get();
            leftReq.Camera = orthoCam;
            leftReq.Settings.EnableSkybox = leftReq.Settings.EnableShadows = false;
            leftReq.Settings.ClearColor = { 1.0f, 0.0f, 0.0f, 1.0f };
            leftReq.CameraCut = true;
            RENDER_CHECK(renderService.RenderView(emptyScene, leftReq).Success, "Split-screen left view renders");

            Kite::ViewRequest rightReq;
            rightReq.Kind = Kite::RenderViewKind::SecondaryCamera;
            rightReq.ViewInstanceKey = 101;
            rightReq.Width = 128; rightReq.Height = 64;
            rightReq.ViewportRect = { 0.5f, 0.0f, 0.5f, 1.0f };
            rightReq.ClearMode = Kite::ViewClearMode::ClearColorAndDepth;
            rightReq.ColorTarget = colorTex.get();
            rightReq.DepthTarget = depthTex.get();
            rightReq.Camera = orthoCam;
            rightReq.Settings.EnableSkybox = rightReq.Settings.EnableShadows = false;
            rightReq.Settings.ClearColor = { 0.0f, 0.0f, 1.0f, 1.0f };
            rightReq.CameraCut = true;
            RENDER_CHECK(renderService.RenderView(emptyScene, rightReq).Success, "Split-screen right view renders");

            const auto pixels = Kite::RenderTests::ReadTexture(*colorTex);
            RENDER_CHECK(pixels.size() == 128 * 64 * 4, "Split-screen readback size matches");
            const size_t leftPx = (32u * 128u + 16u) * 4u;
            const size_t rightPx = (32u * 128u + 96u) * 4u;
            RENDER_CHECK(pixels[leftPx + 0] > 200 && pixels[leftPx + 2] < 30, "Left half rendered red");
            RENDER_CHECK(pixels[rightPx + 2] > 200 && pixels[rightPx + 0] < 30, "Right half rendered blue");
        }

        // 2. Overlay ClearDepthOnly + DontClear preserves background color while drawing overlay cube
        {
            Kite::ViewRequest baseReq;
            baseReq.Kind = Kite::RenderViewKind::Main;
            baseReq.Width = 128; baseReq.Height = 64;
            baseReq.ClearMode = Kite::ViewClearMode::ClearColorAndDepth;
            baseReq.ColorTarget = colorTex.get();
            baseReq.DepthTarget = depthTex.get();
            baseReq.Camera = orthoCam;
            baseReq.Settings.EnableSkybox = baseReq.Settings.EnableShadows = false;
            baseReq.Settings.ClearColor = { 0.0f, 1.0f, 0.0f, 1.0f };
            baseReq.CameraCut = true;
            RENDER_CHECK(renderService.RenderView(emptyScene, baseReq).Success, "Base green pass succeeds");

            Kite::Scene cubeScene;
            auto cube = cubeScene.CreateEntity("RedCube");
            cube.AddComponent<Kite::MeshInstance3D>().AssetPath = "builtin://cube";
            auto& mat = cube.AddComponent<Kite::MaterialComponent>();
            mat.AlbedoColor = { 1.0f, 0.0f, 0.0f, 1.0f };
            mat.EmissionColor = { 1.0f, 0.0f, 0.0f };
            mat.EmissionIntensity = 2.0f;

            Kite::ViewRequest overlayReq;
            overlayReq.Kind = Kite::RenderViewKind::SecondaryCamera;
            overlayReq.ViewInstanceKey = 202;
            overlayReq.Width = 128; overlayReq.Height = 64;
            overlayReq.ClearMode = Kite::ViewClearMode::ClearDepthOnly;
            overlayReq.ColorTarget = colorTex.get();
            overlayReq.DepthTarget = depthTex.get();
            overlayReq.Camera = Kite::PerspectiveCamera(45.0f, 2.0f, 0.1f, 100.0f);
            overlayReq.Camera.SetViewMatrix(glm::lookAt(glm::vec3(0, 0, 5), glm::vec3(0), glm::vec3(0, 1, 0)), {0, 0, 5});
            overlayReq.Settings.EnableSkybox = overlayReq.Settings.EnableShadows = false;
            overlayReq.Settings.ClearColor = { 0.0f, 0.0f, 0.0f, 1.0f };
            overlayReq.CameraCut = true;
            RENDER_CHECK(renderService.RenderView(cubeScene, overlayReq).Success, "ClearDepthOnly overlay renders");

            const auto pixels = Kite::RenderTests::ReadTexture(*colorTex);
            const size_t bgPx = (4u * 128u + 4u) * 4u;
            const size_t centerPx = (32u * 128u + 64u) * 4u;
            RENDER_CHECK(pixels[bgPx + 1] > 200 && pixels[bgPx + 0] < 30,
                         "ClearDepthOnly preserved green background color outside cube");
            RENDER_CHECK(pixels[centerPx + 0] > 180 && pixels[centerPx + 1] < 60,
                         "ClearDepthOnly overlay drew red cube over preserved green background");

            // DontClear second overlay on corner empty scene preserves both green bg and red cube
            overlayReq.ViewInstanceKey = 203;
            overlayReq.ClearMode = Kite::ViewClearMode::DontClear;
            RENDER_CHECK(renderService.RenderView(emptyScene, overlayReq).Success, "DontClear overlay renders cleanly");
            const auto afterDontClear = Kite::RenderTests::ReadTexture(*colorTex);
            RENDER_CHECK(afterDontClear[bgPx + 1] > 200 && afterDontClear[centerPx + 0] > 180,
                         "DontClear preserved prior color contents");
        }

        // 3. Isolated PiP + multiple keyed SecondaryCamera slots + RuntimeRenderTargetRegistry + Cycle Guard
        {
            auto& rtReg = Kite::RuntimeRenderTargetRegistry::Get();
            const auto rtPair = rtReg.AcquireNative("SecurityCam", 64, 64);
            RENDER_CHECK(rtPair.Color && rtPair.Color->IsValid() && rtPair.Depth && rtPair.Depth->IsValid(),
                         "RuntimeRenderTargetRegistry::AcquireNative allocates valid Color & Depth");
            RENDER_CHECK(rtReg.FindNativeColor("rt://SecurityCam") == rtPair.Color,
                         "FindNativeColor resolves normalized rt:// URI");

            // Render scene containing a mesh referencing rt://SecurityCam into SecurityCam itself -> cycle guard blocks self-sample
            Kite::Scene monitorScene;
            auto panel = monitorScene.CreateEntity("MonitorPanel");
            panel.AddComponent<Kite::MeshInstance3D>().AssetPath = "builtin://cube";
            auto& panelMat = panel.AddComponent<Kite::MaterialComponent>();
            panelMat.AlbedoPath = "rt://SecurityCam";
            panelMat.UseAlbedoMap = true;
            panelMat.AlbedoColor = { 1.0f, 1.0f, 1.0f, 1.0f };

            Kite::ViewRequest rtReq;
            rtReq.Kind = Kite::RenderViewKind::SecondaryCamera;
            rtReq.ViewInstanceKey = 301;
            rtReq.Width = 64; rtReq.Height = 64;
            rtReq.ColorTarget = rtPair.Color.get();
            rtReq.DepthTarget = rtPair.Depth.get();
            rtReq.SkipTargetTextureId = "SecurityCam";
            rtReq.Camera = Kite::PerspectiveCamera(45.0f, 1.0f, 0.1f, 100.0f);
            rtReq.Camera.SetViewMatrix(glm::lookAt(glm::vec3(0, 0, 3), glm::vec3(0), glm::vec3(0, 1, 0)), {0, 0, 3});
            rtReq.Settings.EnableSkybox = rtReq.Settings.EnableShadows = false;
            rtReq.Settings.ClearColor = { 0.1f, 0.2f, 0.8f, 1.0f };
            rtReq.CameraCut = true;
            RENDER_CHECK(renderService.RenderView(monitorScene, rtReq).Success,
                         "Rendering into RuntimeRT with self-sampling cycle guard succeeds with 0 validation errors");

            // Render Main + CameraPiP referencing SecurityCam
            Kite::ViewRequest pipReq;
            pipReq.Kind = Kite::RenderViewKind::CameraPiP;
            pipReq.ViewInstanceKey = 401;
            pipReq.Width = 64; pipReq.Height = 64;
            pipReq.ColorTarget = rtPair.Color.get(); // test PiP keyed slot independently
            pipReq.DepthTarget = rtPair.Depth.get();
            pipReq.Camera = rtReq.Camera;
            pipReq.Settings = rtReq.Settings;
            pipReq.CameraCut = true;
            RENDER_CHECK(renderService.RenderView(emptyScene, pipReq).Success, "CameraPiP keyed view renders cleanly");

            Kite::ViewRequest mainReq;
            mainReq.Kind = Kite::RenderViewKind::Main;
            mainReq.Width = 128; mainReq.Height = 64;
            mainReq.ColorTarget = colorTex.get();
            mainReq.DepthTarget = depthTex.get();
            mainReq.Camera = rtReq.Camera;
            mainReq.Settings = rtReq.Settings;
            mainReq.CameraCut = true;
            RENDER_CHECK(renderService.RenderView(monitorScene, mainReq).Success,
                         "Main view sampling rt://SecurityCam on mesh material renders cleanly");

            rtReg.PruneUnused(std::unordered_set<std::string>{});
            RENDER_CHECK(rtReg.GetNativeTargetCount() == 0, "PruneUnused reclaims unreferenced runtime targets");
        }

        colorTex.reset();
        depthTex.reset();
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
        ok &= TestPerspectiveCameraScaleSafeAndRollPreserving();
        ok &= TestCameraComponentPersistenceAndCopy();
        ok &= TestSceneExtractionCullingMaskAspectAndGameplayVisibility();
        ok &= TestViewportRectAndRuntimeRenderTargetRegistryCPU();
    } else {
        const auto backend = (gpuBackend == "vulkan")
            ? Kite::RHI::RHIType::Vulkan
            : Kite::RHI::RHIType::Direct3D12;
        ok = TestGPUMultiViewAndRenderTargets(backend) && (Kite::RHI::GetRHIValidationErrorCount() == 0);
    }

    Kite::RuntimeRenderTargetRegistry::Get().ReleaseAll();
    Kite::JobSystem::Shutdown();
    std::cout << (ok ? "[PASS] CameraFoundationTests\n" : "[FAIL] CameraFoundationTests\n");
    return ok ? 0 : 1;
}
