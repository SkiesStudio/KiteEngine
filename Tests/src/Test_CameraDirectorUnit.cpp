#include "RHIReadback.hpp"
#include "RenderTestCommon.hpp"
#include <Kite/PrefabSerializer.hpp>
#include <Kite/AudioListener.hpp>
#include <Kite/CameraDirector.hpp>
#include <Kite/SceneViewDispatcher.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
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
        return std::isfinite(a) && std::isfinite(b) && std::abs(a - b) <= eps;
    }

    bool NearVec3(const glm::vec3& a, const glm::vec3& b, float eps = 1e-3f) {
        return Near(a.x, b.x, eps) && Near(a.y, b.y, eps) && Near(a.z, b.z, eps);
    }

    bool TestPhysicsLayerFilteredRayAndSphereCast() {
        Kite::PhysicsEngine::Init();
        auto ps = std::make_unique<Kite::PhysicsScene>();

        Kite::BoxBodyProps playerProps;
        playerProps.Position = { 0.0f, 0.0f, 0.0f };
        playerProps.HalfExtent = { 0.5f, 0.5f, 0.5f };
        playerProps.IsDynamic = false;
        playerProps.LayerIndex = 0;
        const Kite::BodyID playerBody = ps->CreateBox(playerProps);

        Kite::BoxBodyProps triggerProps;
        triggerProps.Position = { 0.0f, 0.0f, 2.0f };
        triggerProps.HalfExtent = { 0.5f, 0.5f, 0.25f };
        triggerProps.IsDynamic = false;
        triggerProps.IsSensor = true;
        triggerProps.LayerIndex = 0;
        const Kite::BodyID triggerBody = ps->CreateBox(triggerProps);

        Kite::BoxBodyProps wallProps;
        wallProps.Position = { 0.0f, 0.0f, 4.0f };
        wallProps.HalfExtent = { 2.0f, 2.0f, 0.5f };
        wallProps.IsDynamic = false;
        wallProps.LayerIndex = 1;
        const Kite::BodyID wallBody = ps->CreateBox(wallProps);
        ps->OptimizeBroadPhase();

        Kite::RayCastHit hit;
        // 1. Ray without ignoreBody hits self playerBox
        CHECK(ps->CastRay({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, 10.0f, hit), "Ray without ignore hits own body");
        CHECK(hit.HitBodyID == playerBody, "First hit is player body");

        // 2. Ray ignoring playerBody + ignoring triggers skips both player & trigger, hits Layer-1 wall
        CHECK(ps->CastRay({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, 10.0f, hit, 0xFFFFFFFFu, true, playerBody),
              "Ray hits wall when player and triggers are ignored");
        CHECK(hit.HitBodyID == wallBody && Near(hit.Distance, 3.5f, 0.05f), "Wall hit at expected distance 3.5");

        // 3. Layer mask restricting to Layer 0 misses Layer-1 wall when triggers are ignored
        CHECK(!ps->CastRay({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, 10.0f, hit, (1u << 0), true, playerBody),
              "Layer mask bit 0 skips Layer-1 wall");

        // 4. Including triggers hits trigger sensor at z=1.75
        CHECK(ps->CastRay({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, 10.0f, hit, (1u << 0), false, playerBody),
              "ignoreTriggers=false hits sensor trigger");
        CHECK(hit.HitBodyID == triggerBody && Near(hit.Distance, 1.75f, 0.05f), "Trigger hit at z=1.75");

        // 5. SphereCast radius 0.25 ignoring player + triggers hits wall around center z=3.25
        CHECK(ps->SphereCast({0.0f, 0.0f, 0.0f}, 0.25f, {0.0f, 0.0f, 1.0f}, 10.0f, hit, (1u << 1), true, playerBody),
              "SphereCast hits Layer-1 wall");
        CHECK(hit.HitBodyID == wallBody && Near(hit.Distance, 3.25f, 0.1f),
              "SphereCast stops 0.25m in front of wall face");
        CHECK(NearVec3(hit.Normal, {0.0f, 0.0f, -1.0f}, 0.15f), "SphereCast outward normal points back toward ray origin");

        ps.reset();
        return true;
    }

    bool TestSpringArmCollisionPullInLagAndPauseSafety() {
        Kite::PhysicsEngine::Init();
        auto ps = std::make_unique<Kite::PhysicsScene>();
        Kite::Scene scene;

        // Player root entity with PlayerController + RigidBody on Layer 0
        auto player = scene.CreateEntity("Player");
        player.GetComponent<Kite::TransformComponent>().Translation = { 0.0f, 0.0f, 0.0f };
        player.AddComponent<Kite::LayerComponent>().Layer = 0;
        auto& rb = player.AddComponent<Kite::RigidBody3D>();
        rb.MotionType = Kite::BodyMotionType::Kinematic;
        auto& cs = player.AddComponent<Kite::CollisionShape3D>();
        cs.ShapeType = Kite::CollisionShapeType::Box;
        cs.HalfExtent = { 0.4f, 0.9f, 0.4f };
        auto& pcc = player.AddComponent<Kite::PlayerControllerComponent>();
        pcc.ControlEulerDeg = { 0.0f, 0.0f, 0.0f };

        // Wall behind player along +Z on Layer 1
        auto wall = scene.CreateEntity("Wall");
        wall.GetComponent<Kite::TransformComponent>().Translation = { 0.0f, 0.0f, 3.0f };
        wall.AddComponent<Kite::LayerComponent>().Layer = 1;
        wall.AddComponent<Kite::RigidBody3D>().MotionType = Kite::BodyMotionType::Static;
        auto& wallShape = wall.AddComponent<Kite::CollisionShape3D>();
        wallShape.ShapeType = Kite::CollisionShapeType::Box;
        wallShape.HalfExtent = { 4.0f, 3.0f, 0.5f };

        // SpringArm child + Camera grandchild
        auto boom = scene.CreateEntity("CameraBoom");
        boom.SetParent(player, false);
        auto& arm = boom.AddComponent<Kite::SpringArmComponent>();
        arm.TargetLength = 6.0f;
        arm.MinLength = 0.5f;
        arm.ProbeRadius = 0.25f;
        arm.TargetOffset = { 0.0f, 0.0f, 0.0f };
        arm.PositionLagSpeed = 0.0f;
        arm.RotationLagSpeed = 0.0f;
        arm.ExtendRate = 2.0f;
        arm.CollisionLayerMask = (1u << 1);
        arm.DoCollisionTest = true;
        arm.UsePawnControlRotation = true;

        auto camEnt = scene.CreateEntity("FollowCam");
        camEnt.SetParent(boom, false);
        auto& cam = camEnt.AddComponent<Kite::CameraComponent>();
        cam.Primary = true;

        scene.OnRuntimeStart(ps.get());
        ps->OptimizeBroadPhase();

        // 1. Initial pull-in immediately clamps length in front of wall (front face at z=2.5, minus radius 0.25 -> ~2.25)
        scene.ExecuteLatePresentationPhase(1.0f / 60.0f, ps.get());
        CHECK(arm.EffectiveLength <= 2.35f && arm.EffectiveLength >= 2.0f,
              "SpringArm immediately pulls in to prevent wall clipping");
        const glm::vec3 camWorld = glm::vec3(scene.GetWorldTransform(camEnt)[3]);
        CHECK(camWorld.z <= 2.35f, "Child Camera world Z sits cleanly in front of wall");

        // 2. Remove wall obstacle and verify dt == 0 (Paused) causes zero NaN / zero extend
        scene.DestroyEntity(wall, ps.get());
        ps->OptimizeBroadPhase();
        const float pulledLength = arm.EffectiveLength;
        scene.ExecuteLatePresentationPhase(0.0f, ps.get());
        CHECK(std::isfinite(arm.EffectiveLength) && Near(arm.EffectiveLength, pulledLength, 1e-5f),
              "Paused dt == 0 preserves SpringArm state without NaN or premature release");

        // 3. Step 0.5s with dt > 0 -> gradually releases at ExtendRate = 2.0 m/s (+1.0m)
        scene.ExecuteLatePresentationPhase(0.5f, ps.get());
        CHECK(Near(arm.EffectiveLength, std::min(arm.TargetLength, pulledLength + 1.0f), 0.05f),
              "SpringArm releases smoothly at ExtendRate");

        scene.OnRuntimeStop(ps.get());
        ps.reset();
        return true;
    }

    bool TestCameraFollowDeadzoneShakeAndPersistence() {
        Kite::Scene scene;
        auto target = scene.CreateEntity("Hero");
        target.GetComponent<Kite::TransformComponent>().Translation = { 0.0f, 0.0f, 0.0f };

        auto follower = scene.CreateEntity("FollowCam");
        auto& follow = follower.AddComponent<Kite::CameraFollowComponent>();
        follow.FollowTarget = target.GetUUID();
        follow.LookAtTarget = target.GetUUID();
        follow.Offset = { 0.0f, 2.0f, 6.0f };
        follow.LookAtOffset = { 0.0f, 0.5f, 0.0f };
        follow.DeadzoneExtents = { 1.0f, 1.0f, 1.0f };
        follow.FollowDamping = 0.0f;
        follow.LookAtDamping = 0.0f;

        auto& cam = follower.AddComponent<Kite::CameraComponent>();
        cam.Primary = true;
        auto& shake = follower.AddComponent<Kite::CameraShakeComponent>();
        shake.DecayRate = 1.0f;
        shake.MaxTranslation = 0.25f;
        shake.MaxRotationDeg = 4.0f;

        auto& springTester = target.AddComponent<Kite::SpringArmComponent>();
        springTester.TargetLength = 4.2f;
        springTester.ProbeRadius = 0.18f;

        // Initial evaluation snaps focus to (0,0,0) and camera to (0,2,6)
        scene.OnRuntimeStart(nullptr);
        scene.ExecuteLatePresentationPhase(1.0f / 60.0f, nullptr);
        CHECK(NearVec3(follower.GetComponent<Kite::TransformComponent>().Translation, {0.0f, 2.0f, 6.0f}, 1e-2f),
              "CameraFollow places follower at initial target + offset");

        // Move target inside deadzone (0.5, 0, 0) -> focus & follower remain unchanged
        target.GetComponent<Kite::TransformComponent>().Translation = { 0.5f, 0.0f, 0.0f };
        scene.UpdateWorldTransforms();
        scene.ExecuteLatePresentationPhase(1.0f / 60.0f, nullptr);
        CHECK(NearVec3(follow.CurrentFocusPoint, {0.0f, 0.0f, 0.0f}, 1e-4f),
              "Deadzone holds focus stationary for small target motion");

        // Move target beyond deadzone (3.0, 0, 0) -> focus tracks edge (2.0, 0, 0)
        target.GetComponent<Kite::TransformComponent>().Translation = { 3.0f, 0.0f, 0.0f };
        scene.UpdateWorldTransforms();
        scene.ExecuteLatePresentationPhase(1.0f / 60.0f, nullptr);
        CHECK(NearVec3(follow.CurrentFocusPoint, {2.0f, 0.0f, 0.0f}, 1e-3f),
              "Focus advances outside deadzone boundary");
        CHECK(NearVec3(follower.GetComponent<Kite::TransformComponent>().Translation, {2.0f, 2.0f, 6.0f}, 1e-2f),
              "Follower translates smoothly to match deadzone edge");

        // Trauma shake modifies ActivePose without mutating TransformComponent or firing CameraCut
        scene.GetCameraDirector().ConsumeCameraCut(); // clear initial cut
        const glm::vec3 preShakeTrans = follower.GetComponent<Kite::TransformComponent>().Translation;
        shake.AddTrauma(1.0f);
        scene.ExecuteLatePresentationPhase(1.0f / 60.0f, nullptr);
        CHECK(NearVec3(follower.GetComponent<Kite::TransformComponent>().Translation, preShakeTrans, 1e-5f),
              "CameraShake does not mutate entity TransformComponent");
        CHECK(!scene.GetCameraDirector().PeekCameraCut(),
              "CameraShake does not trigger TAA CameraCut");
        CHECK(glm::length(shake.CurrentOffset) > 1e-4f || glm::length(shake.CurrentRotationDeg) > 1e-4f,
              "CameraShake produces non-zero procedural offset while Trauma > 0");
        CHECK(shake.Trauma < 1.0f, "CameraShake trauma decays over time");
        scene.OnRuntimeStop(nullptr);

        // Verify SceneSerializer + Scene::Copy + DuplicateEntity + PrefabSerializer UUID remap
        const auto scratchDir = std::filesystem::path(KITE_TEST_WORKSPACE_DIR) / "CameraDirectorPersistence";
        std::filesystem::create_directories(scratchDir);
        const auto sceneFile = scratchDir / "rig_roundtrip.kitescene";
        {
            Kite::SceneSerializer ser(&scene);
            CHECK(ser.Serialize(sceneFile), "Serialize scene with rig components");
        }
        Kite::Scene loadedScene;
        {
            Kite::SceneSerializer ser(&loadedScene);
            CHECK(ser.Deserialize(sceneFile), "Deserialize scene with rig components");
        }
        auto loadedTarget = loadedScene.GetEntityByUUID(target.GetUUID());
        auto loadedFollower = loadedScene.GetEntityByUUID(follower.GetUUID());
        CHECK(loadedTarget && loadedTarget.HasComponent<Kite::SpringArmComponent>(), "SpringArm persisted");
        CHECK(Near(loadedTarget.GetComponent<Kite::SpringArmComponent>().TargetLength, 4.2f), "SpringArm length matches");
        CHECK(loadedFollower && loadedFollower.HasComponent<Kite::CameraFollowComponent>(), "CameraFollow persisted");
        CHECK(loadedFollower.GetComponent<Kite::CameraFollowComponent>().FollowTarget == target.GetUUID(),
              "FollowTarget UUID persisted");
        CHECK(loadedFollower.HasComponent<Kite::CameraShakeComponent>(), "CameraShake persisted");

        // Subtree DuplicateEntity remaps FollowTarget & LookAtTarget inside duplicated group
        auto group = scene.CreateEntity("RigGroup");
        target.SetParent(group, false);
        follower.SetParent(group, false);
        auto clonedGroup = scene.DuplicateEntity(group);
        CHECK(clonedGroup, "DuplicateEntity clones rig subtree");
        Kite::Entity clonedHero, clonedCam;
        for (entt::entity child : clonedGroup.GetComponent<Kite::HierarchyComponent>().Children) {
            Kite::Entity ce{ child, &scene };
            if (ce.HasComponent<Kite::SpringArmComponent>()) clonedHero = ce;
            if (ce.HasComponent<Kite::CameraFollowComponent>()) clonedCam = ce;
        }
        CHECK(clonedHero && clonedCam, "Cloned rig contains Hero and FollowCam");
        CHECK(clonedHero.GetUUID() != target.GetUUID(), "Cloned hero gets fresh UUID");
        CHECK(clonedCam.GetComponent<Kite::CameraFollowComponent>().FollowTarget == clonedHero.GetUUID(),
              "DuplicateEntity remapped FollowTarget to cloned hero UUID");
        CHECK(clonedCam.GetComponent<Kite::CameraFollowComponent>().LookAtTarget == clonedHero.GetUUID(),
              "DuplicateEntity remapped LookAtTarget to cloned hero UUID");

        // PrefabSerializer save & instantiate remaps FollowTarget/LookAtTarget as well
        const auto asmFile = scratchDir / "rig.kiteasset";
        CHECK(Kite::PrefabSerializer::Serialize(asmFile, group), "Serialize rig prefab");
        Kite::Scene asmTargetScene;
        auto instGroup = Kite::PrefabSerializer::Deserialize(asmFile, &asmTargetScene);
        CHECK(instGroup, "Deserialize rig prefab");
        Kite::Entity instHero, instCam;
        for (entt::entity child : instGroup.GetComponent<Kite::HierarchyComponent>().Children) {
            Kite::Entity ce{ child, &asmTargetScene };
            if (ce.HasComponent<Kite::SpringArmComponent>()) instHero = ce;
            if (ce.HasComponent<Kite::CameraFollowComponent>()) instCam = ce;
        }
        CHECK(instHero && instCam, "Prefab contains hero and cam");
        CHECK(instCam.GetComponent<Kite::CameraFollowComponent>().FollowTarget == instHero.GetUUID(),
              "PrefabSerializer remapped FollowTarget to new hero UUID");

        std::error_code ec;
        std::filesystem::remove_all(scratchDir, ec);
        return true;
    }

    bool TestCameraDirectorBlendsAndAudioSync() {
        Kite::Scene scene;
        auto camAEnt = scene.CreateEntity("CamA");
        camAEnt.GetComponent<Kite::TransformComponent>().Translation = { 0.0f, 1.0f, 5.0f };
        auto& camA = camAEnt.AddComponent<Kite::CameraComponent>();
        camA.Projection = Kite::CameraProjectionType::Perspective;
        camA.FOV = 45.0f;
        camA.Primary = true;
        camA.Priority = 0;

        auto camBEnt = scene.CreateEntity("CamB");
        camBEnt.GetComponent<Kite::TransformComponent>().Translation = { 4.0f, 3.0f, -2.0f };
        camBEnt.GetComponent<Kite::TransformComponent>().Rotation =
            glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        auto& camB = camBEnt.AddComponent<Kite::CameraComponent>();
        camB.Projection = Kite::CameraProjectionType::Orthographic;
        camB.OrthoSize = 8.0f;
        camB.Priority = 10;
        camB.BlendTime = 1.0f;
        camB.BlendCurve = Kite::CameraBlendCurve::Linear;
        camBEnt.AddComponent<Kite::EntityStateComponent>().EnabledSelf = false;

        auto camCEnt = scene.CreateEntity("CamC");
        camCEnt.GetComponent<Kite::TransformComponent>().Translation = { -5.0f, 0.0f, 0.0f };
        auto& camC = camCEnt.AddComponent<Kite::CameraComponent>();
        camC.Priority = 20;
        camC.BlendTime = 0.0f; // instant cut
        camCEnt.AddComponent<Kite::EntityStateComponent>().EnabledSelf = false;

        scene.OnRuntimeStart(nullptr);
        scene.ExecuteLatePresentationPhase(1.0f / 60.0f, nullptr);

        auto& director = scene.GetCameraDirector();
        CHECK(director.HasActiveCamera() && director.GetActiveCameraUUID() == camAEnt.GetUUID(),
              "Initial frame selects CamA");
        CHECK(director.ConsumeCameraCut(), "Initial frame sets CameraCut=true");
        CHECK(!director.ConsumeCameraCut(), "ConsumeCameraCut clears pending flag");
        CHECK(NearVec3(Kite::AudioListener::GetPosition(), {0.0f, 1.0f, 5.0f}, 1e-2f),
              "SceneAudioBridge synced AudioListener to active CameraDirector pose");

        // Enable CamB (Priority 10 > 0, Ortho, BlendTime = 1.0s Linear)
        camBEnt.GetComponent<Kite::EntityStateComponent>().EnabledSelf = true;
        scene.PropagateEntityState();

        // Midpoint t = 0.5s: smooth blend without CameraCut, interpolated pose & Persp<->Ortho matrix
        scene.ExecuteLatePresentationPhase(0.5f, nullptr);
        CHECK(director.IsBlending(), "Director enters blend state toward CamB");
        CHECK(!director.PeekCameraCut(), "Smooth blend does NOT trigger CameraCut");
        CHECK(director.GetBlendedCamera().HasCustomProjection(),
              "Perspective <-> Orthographic transition installs interpolated custom projection matrix");
        const glm::vec3 midPos = director.GetActivePose().Position;
        CHECK(NearVec3(midPos, {2.0f, 2.0f, 1.5f}, 1e-2f), "Mid-blend position interpolates linearly at 50%");
        CHECK(NearVec3(Kite::AudioListener::GetPosition(), midPos, 1e-2f),
              "AudioListener tracks blended CameraDirector pose mid-transition");

        // Complete blend (additional 0.5s)
        scene.ExecuteLatePresentationPhase(0.5f, nullptr);
        CHECK(!director.IsBlending(), "Blend finishes at BlendElapsed >= BlendTime");
        CHECK(NearVec3(director.GetActivePose().Position, {4.0f, 3.0f, -2.0f}, 1e-2f),
              "Final blended pose reaches CamB");

        // Activate CamC (Priority 20, BlendTime = 0.0f -> hard CameraCut)
        camCEnt.GetComponent<Kite::EntityStateComponent>().EnabledSelf = true;
        scene.PropagateEntityState();
        scene.ExecuteLatePresentationPhase(1.0f / 60.0f, nullptr);
        CHECK(!director.IsBlending() && director.GetActiveCameraUUID() == camCEnt.GetUUID(),
              "Zero-blend switch snaps to CamC");
        CHECK(director.ConsumeCameraCut(), "Zero-blend switch raises CameraCut=true");
        scene.OnRuntimeStop(nullptr);
        return true;
    }

    bool TestGPUCameraDirectorSubmitViews(Kite::RHI::RHIType backend) {
        auto& device = Kite::RHI::RHIDevice::Get();
        Kite::RHI::RHIDeviceDesc init;
        init.PreferredBackend = backend;
        init.AllowFallback = false;
        init.Headless = true;
        init.EnableNRIValidation = true;
        init.EnableValidation = true;
        RENDER_CHECK(Kite::RHI::RHIDevice::IsGraphicsAPIValidationAvailable(backend),
                     "Validation must be available");
        RENDER_CHECK(device.Init(init) && device.GetBackend() == backend && !device.IsSoftwareAdapter(),
                     "Headless physical RHI device initialized");

        auto& renderService = Kite::RenderService::Get();
        RENDER_CHECK(renderService.Init(), "RenderService initialized");

        Kite::RHI::RHITextureDesc colorDesc = Kite::RHI::RHITextureDesc::RenderTarget2D(
            128, 64, Kite::RHI::RHITextureFormat::RGBA8_UNORM, "DirectorMainColor");
        colorDesc.Usage = Kite::RHI::RHITextureUsage::ShaderResource |
            Kite::RHI::RHITextureUsage::ColorAttachment |
            Kite::RHI::RHITextureUsage::CopySource |
            Kite::RHI::RHITextureUsage::CopyDest;
        auto colorTex = std::make_shared<Kite::RHI::RHITexture>();
        RENDER_CHECK(colorTex->Init(colorDesc), "Main color target created");

        auto depthTex = std::make_shared<Kite::RHI::RHITexture>();
        RENDER_CHECK(depthTex->Init(Kite::RHI::RHITextureDesc::DepthStencil2D(
            128, 64, Kite::RHI::RHITextureFormat::D32_FLOAT, "DirectorMainDepth")), "Main depth target created");

        Kite::Scene scene;
        // Security feed camera pointing at a cube -> TargetTextureId = "DirectorFeed"
        auto secCamEnt = scene.CreateEntity("SecurityCam");
        secCamEnt.GetComponent<Kite::TransformComponent>().Translation = { 0.0f, 0.0f, 3.0f };
        auto& secCam = secCamEnt.AddComponent<Kite::CameraComponent>();
        secCam.TargetTextureId = "DirectorFeed";
        secCam.TargetTextureWidth = 64;
        secCam.TargetTextureHeight = 64;

        // Monitor cube sampling rt://DirectorFeed viewed by Main camera
        auto monitor = scene.CreateEntity("Monitor");
        monitor.AddComponent<Kite::MeshInstance3D>().AssetPath = "builtin://cube";
        auto& monitorMat = monitor.AddComponent<Kite::MaterialComponent>();
        monitorMat.AlbedoPath = "rt://DirectorFeed";
        monitorMat.UseAlbedoMap = true;

        auto mainCamEnt = scene.CreateEntity("MainCam");
        mainCamEnt.GetComponent<Kite::TransformComponent>().Translation = { 0.0f, 0.0f, 4.0f };
        auto& mainCam = mainCamEnt.AddComponent<Kite::CameraComponent>();
        mainCam.Primary = true;
        mainCam.Priority = 0;

        // Top-right corner ViewportRect overlay camera
        auto overlayCamEnt = scene.CreateEntity("OverlayCam");
        overlayCamEnt.GetComponent<Kite::TransformComponent>().Translation = { 0.0f, 0.0f, 4.0f };
        auto& ovCam = overlayCamEnt.AddComponent<Kite::CameraComponent>();
        ovCam.Priority = 5;
        ovCam.ViewportRect = { 0.5f, 0.0f, 0.5f, 1.0f };
        ovCam.ClearMode = Kite::CameraClearMode::ClearColorAndDepth;
        ovCam.OverridePostProcess = true;
        ovCam.PostProcess.OverrideExposure = true;
        ovCam.PostProcess.Exposure = 1.5f;

        scene.OnRuntimeStart(nullptr);
        scene.GetCameraDirector().SetDefaultViewportAspect(2.0f);
        scene.ExecuteLatePresentationPhase(1.0f / 60.0f, nullptr);

        auto& director = scene.GetCameraDirector();
        RENDER_CHECK(director.GetTargetTextureViews().size() == 1, "1 TargetTexture view queued before Main");
        RENDER_CHECK(director.GetViewportOverlayViews().size() == 1, "1 ViewportRect overlay view queued after Main");

        Kite::ViewDispatchParams dispatch;
        dispatch.Width = 128;
        dispatch.Height = 64;
        dispatch.BaseSettings.EnableSkybox = false;
        dispatch.BaseSettings.EnableShadows = false;
        dispatch.BaseSettings.ClearColor = { 0.1f, 0.4f, 0.2f, 1.0f };
        dispatch.MainColorTarget = colorTex.get();
        dispatch.MainDepthTarget = depthTex.get();
        dispatch.IsGameplayView = true;
        dispatch.TransformsCurrent = true;
        dispatch.DeltaTime = 1.0f / 60.0f;

        const auto res = Kite::SceneViewDispatcher::SubmitViews(scene, dispatch);
        RENDER_CHECK(res.Success, "SceneViewDispatcher::SubmitViews renders TargetRT -> Main -> Overlay cleanly");
        auto rtColor = Kite::RuntimeRenderTargetRegistry::Get().FindNativeColor("DirectorFeed");
        RENDER_CHECK(rtColor && rtColor->IsValid(), "DirectorFeed texture allocated and rendered cleanly");

        const auto pixels = Kite::RenderTests::ReadTexture(*rtColor);
        RENDER_CHECK(pixels.size() == 64 * 64 * 4, "DirectorFeed readback dimensions match");

        scene.OnRuntimeStop(nullptr);
        Kite::RuntimeRenderTargetRegistry::Get().ReleaseAll();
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
        ok &= TestPhysicsLayerFilteredRayAndSphereCast();
        ok &= TestSpringArmCollisionPullInLagAndPauseSafety();
        ok &= TestCameraFollowDeadzoneShakeAndPersistence();
        ok &= TestCameraDirectorBlendsAndAudioSync();
    } else {
        const auto backend = (gpuBackend == "vulkan")
            ? Kite::RHI::RHIType::Vulkan
            : Kite::RHI::RHIType::Direct3D12;
        ok = TestGPUCameraDirectorSubmitViews(backend) && (Kite::RHI::GetRHIValidationErrorCount() == 0);
    }

    Kite::RuntimeRenderTargetRegistry::Get().ReleaseAll();
    Kite::JobSystem::Shutdown();
    std::cout << (ok ? "[PASS] CameraDirectorTests\n" : "[FAIL] CameraDirectorTests\n");
    return ok ? 0 : 1;
}
