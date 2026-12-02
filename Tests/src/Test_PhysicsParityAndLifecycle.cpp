#include <Kite/PhysicsHandles.hpp>
#if defined(JPH_NAMESPACE_BEGIN) || defined(GLM_VERSION)
#error "PhysicsHandles.hpp must not transitively include Jolt or glm headers"
#endif
#include <Kite/PhysicsComponents.hpp>
#if defined(JPH_NAMESPACE_BEGIN)
#error "PhysicsComponents.hpp must not transitively include Jolt headers"
#endif
#ifdef KITE_PHYSICS_TEST_HAS_UI
#include <Kite/DebugPanel.hpp>
#if defined(JPH_NAMESPACE_BEGIN)
#error "DebugPanel.hpp must not transitively include Jolt headers"
#endif
#endif

#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/SimulationDriver.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/KiteJoltMaterial.hpp>
#include <Kite/PhysicsJoltInterop.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsLayers.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptModule.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Timestep.hpp>

#ifdef KITE_PHYSICS_TEST_HAS_UI
#include <Kite/SceneHierarchyPanel.hpp>
#endif

#ifdef KITE_PHYSICS_TEST_HAS_DEBUG
#include <Kite/RHIPhysicsDebugRenderer.hpp>
#endif

#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Core/StreamWrapper.h>

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace {

    int g_Failures = 0;

    void Check(bool cond, const char* expr, int line) {
        if (!cond) {
            std::cerr << "[FAIL] Line " << line << ": " << expr << std::endl;
            ++g_Failures;
        }
    }

#define PHYS_CHECK(cond) Check((cond), #cond, __LINE__)

    bool Near(float a, float b, float eps = 1e-4f) {
        return std::abs(a - b) <= eps;
    }

    bool NearVec3(const glm::vec3& a, const glm::vec3& b, float eps = 1e-4f) {
        return Near(a.x, b.x, eps) && Near(a.y, b.y, eps) && Near(a.z, b.z, eps);
    }

    bool NearQuat(const glm::quat& a, const glm::quat& b, float eps = 1e-4f) {
        const glm::quat na = glm::normalize(a);
        const glm::quat nb = glm::normalize(b);
        return std::abs(glm::dot(na, nb)) >= (1.0f - eps);
    }

    struct JoltBodySnapshot {
        bool Alive = false;
        bool InSimulation = false;
        uint64_t UserData = 0;
        JPH::EMotionType MotionType = JPH::EMotionType::Static;
        JPH::ObjectLayer ObjectLayer = 0;
        uint8_t GameLayer = 0;
        bool IsSensor = false;
        float GravityFactor = 1.0f;
        glm::vec3 Position{ 0.0f };
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
    };

    JoltBodySnapshot CaptureJoltSnapshot(const Kite::PhysicsScene& ps, Kite::PhysicsBodyHandle id) {
        JoltBodySnapshot out{};
        if (id.IsInvalid()) return out;
        out.InSimulation = ps.IsBodyInSimulation(id);
        JPH::BodyLockRead lock(ps.GetSystem().GetBodyLockInterface(), Kite::ToJoltBodyID(id));
        if (!lock.Succeeded()) return out;
        const JPH::Body& b = lock.GetBody();
        out.Alive = true;
        out.UserData = b.GetUserData();
        out.MotionType = b.GetMotionType();
        out.ObjectLayer = b.GetObjectLayer();
        out.GameLayer = Kite::Layers::GetGameLayer(out.ObjectLayer);
        out.IsSensor = b.IsSensor();
        out.GravityFactor = b.IsStatic() ? 1.0f : b.GetMotionProperties()->GetGravityFactor();
        out.Position = Kite::ToGlm(b.GetPosition());
        out.Rotation = Kite::ToGlm(b.GetRotation());
        return out;
    }

    std::string BuildParityFixtureYaml(Kite::UUID& outTriggerUUID,
                                       Kite::UUID& outLayer5UUID,
                                       Kite::UUID& outKinematicUUID,
                                       Kite::UUID& outLowGravUUID,
                                       Kite::UUID& outDisabledUUID,
                                       Kite::UUID& outEditorOnlyUUID,
                                       Kite::UUID& outChildUUID) {
        auto authoring = std::make_shared<Kite::Scene>();

        // 1. Trigger (Static sensor)
        auto trigger = authoring->CreateEntity("TriggerZone");
        outTriggerUUID = trigger.GetUUID();
        trigger.GetComponent<Kite::TransformComponent>().Translation = { -4.0f, 1.0f, 0.0f };
        auto& trigShape = trigger.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box, glm::vec3(1.0f, 1.0f, 1.0f));
        trigShape.IsTrigger = true;
        trigger.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Static);

        // 2. Layer 5 dynamic sphere
        auto layer5 = authoring->CreateEntity("Layer5Sphere");
        outLayer5UUID = layer5.GetUUID();
        layer5.GetComponent<Kite::TransformComponent>().Translation = { 0.0f, 8.0f, 0.0f };
        layer5.SetLayer(5);
        layer5.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Sphere, 0.75f);
        auto& l5rb = layer5.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Dynamic);
        l5rb.Mass = 3.5f;

        // 3. Kinematic platform
        auto kinematic = authoring->CreateEntity("KinematicPlatform");
        outKinematicUUID = kinematic.GetUUID();
        kinematic.GetComponent<Kite::TransformComponent>().Translation = { 4.0f, 2.0f, 0.0f };
        kinematic.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Cylinder, 0.5f, 0.8f);
        kinematic.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Kinematic);

        // 4. Non-unit GravityFactor dynamic box
        auto lowGrav = authoring->CreateEntity("LowGravBox");
        outLowGravUUID = lowGrav.GetUUID();
        lowGrav.GetComponent<Kite::TransformComponent>().Translation = { 8.0f, 10.0f, 0.0f };
        lowGrav.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box, glm::vec3(0.5f));
        auto& lgRb = lowGrav.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Dynamic);
        lgRb.GravityFactor = 0.25f;

        // 5. Disabled entity
        auto disabled = authoring->CreateEntity("DisabledBody");
        outDisabledUUID = disabled.GetUUID();
        disabled.GetComponent<Kite::TransformComponent>().Translation = { -8.0f, 3.0f, 0.0f };
        disabled.SetEnabled(false);
        disabled.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box, glm::vec3(0.5f));
        disabled.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Dynamic);

        // 6. EditorOnly entity
        auto editorOnly = authoring->CreateEntity("EditorOnlyBody");
        outEditorOnlyUUID = editorOnly.GetUUID();
        editorOnly.GetComponent<Kite::TransformComponent>().Translation = { -12.0f, 3.0f, 0.0f };
        editorOnly.SetEditorOnly(true);
        editorOnly.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box, glm::vec3(0.5f));
        editorOnly.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Dynamic);

        // 7. Nested Child RigidBody3D under rotated parent
        auto parent = authoring->CreateEntity("ParentRig");
        auto& pTc = parent.GetComponent<Kite::TransformComponent>();
        pTc.Translation = { 10.0f, 2.0f, -4.0f };
        pTc.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));

        auto child = authoring->CreateEntity("ChildBody");
        outChildUUID = child.GetUUID();
        child.SetParent(parent, false);
        auto& cTc = child.GetComponent<Kite::TransformComponent>();
        cTc.Translation = { 0.0f, 1.5f, 3.0f };
        cTc.Rotation = glm::angleAxis(glm::radians(45.0f), glm::vec3(1.0f, 0.0f, 0.0f));
        auto& cShape = child.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box, glm::vec3(0.4f));
        cShape.Offset = { 0.2f, 0.0f, 0.0f };
        child.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Dynamic);

        Kite::SceneSerializer serializer(authoring.get(), nullptr);
        return serializer.SerializeToString();
    }

    void TestEditorPlayVsStandaloneRuntimeParity() {
        std::cout << "[RUN] TestEditorPlayVsStandaloneRuntimeParity..." << std::endl;

        Kite::UUID trigID, l5ID, kinID, lowGravID, disabledID, edOnlyID, childID;
        const std::string yaml = BuildParityFixtureYaml(
            trigID, l5ID, kinID, lowGravID, disabledID, edOnlyID, childID);
        PHYS_CHECK(!yaml.empty());

        // Path A: Editor Load -> Scene::Copy -> OnRuntimeStart
        auto editorScene = std::make_shared<Kite::Scene>();
        auto editorPhysics = std::make_unique<Kite::PhysicsScene>();
        {
            Kite::SceneSerializer ser(editorScene.get(), editorPhysics.get());
            PHYS_CHECK(ser.DeserializeFromString(yaml));
        }
        PHYS_CHECK(editorPhysics->GetNumBodies() == 7u);

        auto playScene = Kite::Scene::Copy(editorScene);
        auto playPhysics = std::make_unique<Kite::PhysicsScene>();
        playScene->OnRuntimeStart(playPhysics.get());

        // Path B: Standalone Runtime Deserialize -> OnRuntimeStart
        auto rtScene = std::make_shared<Kite::Scene>();
        auto rtPhysics = std::make_unique<Kite::PhysicsScene>();
        {
            Kite::SceneSerializer ser(rtScene.get(), rtPhysics.get());
            PHYS_CHECK(ser.DeserializeFromString(yaml));
        }
        rtScene->OnRuntimeStart(rtPhysics.get());

        PHYS_CHECK(playPhysics->GetNumBodies() == 7u);
        PHYS_CHECK(rtPhysics->GetNumBodies() == 7u);

        const std::vector<Kite::UUID> allUUIDs = {
            trigID, l5ID, kinID, lowGravID, disabledID, edOnlyID, childID
        };

        for (const Kite::UUID id : allUUIDs) {
            auto playEnt = playScene->GetEntityByUUID(id);
            auto rtEnt = rtScene->GetEntityByUUID(id);
            PHYS_CHECK(static_cast<bool>(playEnt) && static_cast<bool>(rtEnt));
            const auto& playRb = playEnt.GetComponent<Kite::RigidBody3D>();
            const auto& rtRb = rtEnt.GetComponent<Kite::RigidBody3D>();

            const auto sPlay = CaptureJoltSnapshot(*playPhysics, playRb.RuntimeBodyID);
            const auto sRt = CaptureJoltSnapshot(*rtPhysics, rtRb.RuntimeBodyID);

            PHYS_CHECK(sPlay.Alive && sRt.Alive);
            PHYS_CHECK(sPlay.InSimulation == sRt.InSimulation);
            PHYS_CHECK(sPlay.UserData == static_cast<uint64_t>(id));
            PHYS_CHECK(sRt.UserData == static_cast<uint64_t>(id));
            PHYS_CHECK(sPlay.MotionType == sRt.MotionType);
            PHYS_CHECK(sPlay.ObjectLayer == sRt.ObjectLayer);
            PHYS_CHECK(sPlay.GameLayer == sRt.GameLayer);
            PHYS_CHECK(sPlay.IsSensor == sRt.IsSensor);
            PHYS_CHECK(Near(sPlay.GravityFactor, sRt.GravityFactor));
            PHYS_CHECK(NearVec3(sPlay.Position, sRt.Position));
            PHYS_CHECK(NearQuat(sPlay.Rotation, sRt.Rotation));

            PHYS_CHECK(playScene->FindEntityByBodyID(playRb.RuntimeBodyID) == playEnt);
            PHYS_CHECK(rtScene->FindEntityByBodyID(rtRb.RuntimeBodyID) == rtEnt);
        }

        // Verify exact semantic expectations for each special entity
        const auto sTrig = CaptureJoltSnapshot(*rtPhysics, rtScene->GetEntityByUUID(trigID).GetComponent<Kite::RigidBody3D>().RuntimeBodyID);
        PHYS_CHECK(sTrig.IsSensor && sTrig.MotionType == JPH::EMotionType::Static && sTrig.InSimulation);

        const auto sL5 = CaptureJoltSnapshot(*rtPhysics, rtScene->GetEntityByUUID(l5ID).GetComponent<Kite::RigidBody3D>().RuntimeBodyID);
        PHYS_CHECK(sL5.GameLayer == 5 && sL5.MotionType == JPH::EMotionType::Dynamic && sL5.InSimulation);

        const auto sKin = CaptureJoltSnapshot(*rtPhysics, rtScene->GetEntityByUUID(kinID).GetComponent<Kite::RigidBody3D>().RuntimeBodyID);
        PHYS_CHECK(sKin.MotionType == JPH::EMotionType::Kinematic && sKin.InSimulation);

        const auto sLowG = CaptureJoltSnapshot(*rtPhysics, rtScene->GetEntityByUUID(lowGravID).GetComponent<Kite::RigidBody3D>().RuntimeBodyID);
        PHYS_CHECK(Near(sLowG.GravityFactor, 0.25f));

        const auto sDis = CaptureJoltSnapshot(*rtPhysics, rtScene->GetEntityByUUID(disabledID).GetComponent<Kite::RigidBody3D>().RuntimeBodyID);
        PHYS_CHECK(!sDis.InSimulation);

        const auto sEd = CaptureJoltSnapshot(*rtPhysics, rtScene->GetEntityByUUID(edOnlyID).GetComponent<Kite::RigidBody3D>().RuntimeBodyID);
        PHYS_CHECK(!sEd.InSimulation);

        // With RotatedTranslatedShape (M27-B1.2), Jolt body origin equals entity world origin (13, 3.5, -4)
        // while the collider/center-of-mass is placed at entityOrigin + childWorldRot * offset(0.2, 0, 0).
        auto rtChild = rtScene->GetEntityByUUID(childID);
        const auto rtChildBodyID = rtChild.GetComponent<Kite::RigidBody3D>().RuntimeBodyID;
        const auto sChild = CaptureJoltSnapshot(*rtPhysics, rtChildBodyID);
        const glm::quat expectedChildRot = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f)) *
                                           glm::angleAxis(glm::radians(45.0f), glm::vec3(1.0f, 0.0f, 0.0f));
        const glm::vec3 expectedChildOrigin(13.0f, 3.5f, -4.0f);
        const glm::vec3 expectedChildCom = expectedChildOrigin + expectedChildRot * glm::vec3(0.2f, 0.0f, 0.0f);
        PHYS_CHECK(NearVec3(sChild.Position, expectedChildOrigin, 1e-3f));
        PHYS_CHECK(NearVec3(rtPhysics->GetCenterOfMassPosition(rtChildBodyID), expectedChildCom, 1e-3f));
        PHYS_CHECK(NearQuat(sChild.Rotation, expectedChildRot, 1e-3f));

        // Step 10 ticks on both Play and Standalone Runtime and verify identical trajectories
        for (int i = 0; i < 10; ++i) {
            playScene->ExecuteFixedTick(Kite::Timestep(1.0f / 60.0f), playPhysics.get());
            rtScene->ExecuteFixedTick(Kite::Timestep(1.0f / 60.0f), rtPhysics.get());
        }

        const auto pL5After = CaptureJoltSnapshot(*playPhysics, playScene->GetEntityByUUID(l5ID).GetComponent<Kite::RigidBody3D>().RuntimeBodyID);
        const auto rL5After = CaptureJoltSnapshot(*rtPhysics, rtScene->GetEntityByUUID(l5ID).GetComponent<Kite::RigidBody3D>().RuntimeBodyID);
        PHYS_CHECK(NearVec3(pL5After.Position, rL5After.Position, 1e-4f));

        const auto pLowAfter = CaptureJoltSnapshot(*playPhysics, playScene->GetEntityByUUID(lowGravID).GetComponent<Kite::RigidBody3D>().RuntimeBodyID);
        const auto rLowAfter = CaptureJoltSnapshot(*rtPhysics, rtScene->GetEntityByUUID(lowGravID).GetComponent<Kite::RigidBody3D>().RuntimeBodyID);
        PHYS_CHECK(NearVec3(pLowAfter.Position, rLowAfter.Position, 1e-4f));
        PHYS_CHECK(rLowAfter.Position.y > rL5After.Position.y); // GravityFactor=0.25 falls slower than GravityFactor=1.0

        playScene->OnRuntimeStop(playPhysics.get());
        rtScene->OnRuntimeStop(rtPhysics.get());
        editorScene->Clear();
        std::cout << "[PASS] TestEditorPlayVsStandaloneRuntimeParity" << std::endl;
    }

    void TestLegacyMissingShapeFallbackAndUISinglePath() {
        std::cout << "[RUN] TestLegacyMissingShapeFallbackAndUISinglePath..." << std::endl;

        // Legacy scene where RigidBody3D has no CollisionShape3D component section
        const std::string legacyYaml =
            "Scene: LegacyPhysics\n"
            "Entities:\n"
            "  - Entity: 777001\n"
            "    TagComponent:\n"
            "      Tag: LegacyBall\n"
            "    TransformComponent:\n"
            "      Translation: [ 1.0 , 4.0 , -2.0 ]\n"
            "      Rotation: [ 1.0 , 0.0 , 0.0 , 0.0 ]\n"
            "      Scale: [ 1.0 , 1.0 , 1.0 ]\n"
            "    MeshInstance3D:\n"
            "      AssetPath: builtin://sphere\n"
            "    RigidBody3D:\n"
            "      MotionType: Dynamic\n"
            "      Mass: 2.0\n";

        auto scene = std::make_shared<Kite::Scene>();
        auto physics = std::make_unique<Kite::PhysicsScene>();
        Kite::SceneSerializer ser(scene.get(), physics.get());
        PHYS_CHECK(ser.DeserializeFromString(legacyYaml));

        auto ent = scene->GetEntityByUUID(Kite::UUID(777001ull));
        PHYS_CHECK(static_cast<bool>(ent));
        PHYS_CHECK(ent.HasComponent<Kite::CollisionShape3D>());
        PHYS_CHECK(ent.GetComponent<Kite::CollisionShape3D>().ShapeType == Kite::CollisionShapeType::Sphere);
        const auto& rb = ent.GetComponent<Kite::RigidBody3D>();
        PHYS_CHECK(!rb.RuntimeBodyID.IsInvalid());
        const auto snap = CaptureJoltSnapshot(*physics, rb.RuntimeBodyID);
        PHYS_CHECK(snap.Alive && snap.UserData == 777001ull);
        PHYS_CHECK(scene->FindEntityByBodyID(rb.RuntimeBodyID) == ent);

#ifdef KITE_PHYSICS_TEST_HAS_UI
        Kite::SceneHierarchyPanel panel(scene.get(), physics.get());
        Kite::Entity dynBox = panel.CreatePrimitive(0, { 3.0f, 5.0f, 1.0f }, true);
        PHYS_CHECK(static_cast<bool>(dynBox));
        PHYS_CHECK(dynBox.HasComponent<Kite::RigidBody3D>() && dynBox.HasComponent<Kite::CollisionShape3D>());
        const auto& boxRb = dynBox.GetComponent<Kite::RigidBody3D>();
        PHYS_CHECK(!boxRb.RuntimeBodyID.IsInvalid());
        const auto boxSnap = CaptureJoltSnapshot(*physics, boxRb.RuntimeBodyID);
        PHYS_CHECK(boxSnap.Alive && boxSnap.UserData == static_cast<uint64_t>(dynBox.GetUUID()));
        PHYS_CHECK(scene->FindEntityByBodyID(boxRb.RuntimeBodyID) == dynBox);
#endif

        scene->Clear();
        std::cout << "[PASS] TestLegacyMissingShapeFallbackAndUISinglePath" << std::endl;
    }

    class TeleportTestScript final : public Kite::ScriptableEntity {
    public:
        void PerformLocalTeleport(const glm::vec3& pos, const glm::quat& rot, const glm::vec3& scale) {
            TeleportLocal(pos, rot, scale);
        }
    };

    void TestRuntimeStopRepeatedCyclesNoLeak() {
        using namespace Kite;
        std::cout << "[RUN] TestRuntimeStopRepeatedCyclesNoLeak..." << std::endl;

        PhysicsScene physics;
        auto scene = std::make_shared<Scene>();

        auto floor = scene->CreateEntity("Floor");
        scene->SetLocalTransform(floor, { 0.0f, -0.5f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        floor.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(10.0f, 0.5f, 10.0f));
        floor.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Static;

        auto trigger = scene->CreateEntity("TriggerZone");
        scene->SetLocalTransform(trigger, { 0.0f, 1.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        auto& trigShape = trigger.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(2.0f));
        trigShape.IsTrigger = true;
        trigger.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Static;

        auto box = scene->CreateEntity("FallingBox");
        scene->SetLocalTransform(box, { 0.0f, 1.5f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        box.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.5f));
        auto& boxRb = box.AddComponent<RigidBody3D>();
        boxRb.MotionType = BodyMotionType::Dynamic;
        boxRb.Mass = 2.0f;

        auto kin = scene->CreateEntity("KinematicMover");
        scene->SetLocalTransform(kin, { 4.0f, 1.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        kin.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.5f));
        kin.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Kinematic;

        auto hero = scene->CreateEntity("Hero");
        scene->SetLocalTransform(hero, { -3.0f, 1.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        auto& ccc = hero.AddComponent<CharacterControllerComponent>();

        for (int cycle = 0; cycle < 50; ++cycle) {
            scene->SetLocalTransform(box, { 0.0f, 1.5f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            scene->SetLocalTransform(hero, { -3.0f, 1.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            scene->OnRuntimeStart(&physics);
            PHYS_CHECK(physics.GetNumBodies() > 0);
            for (int tick = 0; tick < 3; ++tick) {
                scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
            }
            if (cycle % 2 == 0) {
                scene->OnRuntimeStop(&physics);
            } else {
                // Verify default nullptr argument resolves m_RuntimePhysicsScene cleanly.
                scene->OnRuntimeStop();
            }
            PHYS_CHECK(physics.GetNumBodies() == 0);
            PHYS_CHECK(boxRb.RuntimeBodyID.IsInvalid());
            PHYS_CHECK(floor.GetComponent<RigidBody3D>().RuntimeBodyID.IsInvalid());
            PHYS_CHECK(ccc.RuntimeController == nullptr);
        }

        scene->Clear();
        std::cout << "[PASS] TestRuntimeStopRepeatedCyclesNoLeak" << std::endl;
    }

    void TestRestoreBodiesWorldTransformChild() {
        using namespace Kite;
        std::cout << "[RUN] TestRestoreBodiesWorldTransformChild..." << std::endl;

        PhysicsScene physics;
        auto scene = std::make_shared<Scene>();

        auto parent = scene->CreateEntity("ParentRig");
        const glm::quat parentRot = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));
        scene->SetLocalTransform(parent, { 10.0f, 5.0f, -2.0f }, parentRot, glm::vec3(1.0f));

        auto child = scene->CreateEntity("ChildBody");
        scene->SetLocalTransform(child, { 3.0f, 0.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        auto& childShape = child.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.5f));
        childShape.Offset = glm::vec3(0.0f, 1.0f, 0.0f);
        auto& childRb = child.AddComponent<RigidBody3D>();
        childRb.MotionType = BodyMotionType::Dynamic;
        childRb.Mass = 2.0f;
        scene->SetParent(child, parent, false);
        scene->UpdateWorldTransforms();

        // parentRot (90deg around +Y) maps +X -> -Z, so local (3, 0, 0) -> world origin (10, 5, -5),
        // while offset (0, 1, 0) places COM at (10, 6, -5) inside RotatedTranslatedShape.
        const glm::vec3 expectedWorldOrigin{ 10.0f, 5.0f, -5.0f };
        const glm::vec3 expectedWorldCom{ 10.0f, 6.0f, -5.0f };

        scene->OnRuntimeStart(&physics);
        PHYS_CHECK(!childRb.RuntimeBodyID.IsInvalid());
        PHYS_CHECK(NearVec3(physics.GetBodyPosition(childRb.RuntimeBodyID), expectedWorldOrigin, 1e-3f));
        PHYS_CHECK(NearVec3(physics.GetCenterOfMassPosition(childRb.RuntimeBodyID), expectedWorldCom, 1e-3f));

        for (int i = 0; i < 15; ++i) {
            scene->StepSimulation(Timestep(1.0f / 60.0f), &physics);
        }
        PHYS_CHECK(physics.GetBodyPosition(childRb.RuntimeBodyID).y < 4.9f);

        // Reset authored child local transform back to initial and restore physics bodies via world transform.
        scene->SetLocalTransform(child, { 3.0f, 0.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        ScenePhysicsBridge::RestoreBodies(*scene, &physics);

        PHYS_CHECK(NearVec3(physics.GetBodyPosition(childRb.RuntimeBodyID), expectedWorldOrigin, 1e-3f));
        PHYS_CHECK(NearVec3(physics.GetCenterOfMassPosition(childRb.RuntimeBodyID), expectedWorldCom, 1e-3f));
        PHYS_CHECK(NearVec3(physics.GetLinearVelocity(childRb.RuntimeBodyID), glm::vec3(0.0f), 1e-5f));
        PHYS_CHECK(NearVec3(physics.GetAngularVelocity(childRb.RuntimeBodyID), glm::vec3(0.0f), 1e-5f));

        scene->OnRuntimeStop(&physics);
        scene->Clear();
        std::cout << "[PASS] TestRestoreBodiesWorldTransformChild" << std::endl;
    }

    void TestTeleportEntityParity() {
        using namespace Kite;
        std::cout << "[RUN] TestTeleportEntityParity..." << std::endl;

        PhysicsScene physics;
        auto scene = std::make_shared<Scene>();

        auto dyn = scene->CreateEntity("TeleportDynamic");
        scene->SetLocalTransform(dyn, { 0.0f, 10.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        auto& dynShape = dyn.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.5f));
        dynShape.Offset = glm::vec3(0.0f, 0.5f, 0.0f);
        auto& dynRb = dyn.AddComponent<RigidBody3D>();
        dynRb.MotionType = BodyMotionType::Dynamic;
        dynRb.Mass = 1.0f;

        auto parent = scene->CreateEntity("TeleportParent");
        scene->SetLocalTransform(parent, { 10.0f, 0.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));

        auto scriptedChild = scene->CreateEntity("TeleportScriptedChild");
        scene->SetLocalTransform(scriptedChild, { 1.0f, 2.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        scriptedChild.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.5f));
        auto& childRb = scriptedChild.AddComponent<RigidBody3D>();
        childRb.MotionType = BodyMotionType::Dynamic;
        childRb.GravityFactor = 0.0f;
        TeleportTestScript* teleportScript = nullptr;
        {
            auto& stack = scriptedChild.AddComponent<ScriptStackComponent>();
            auto& slot = stack.AddScript("TeleportTestScript");
            slot.InstantiateScript = []() -> ScriptableEntity* { return new TeleportTestScript(); };
            slot.DestroyScript = [](ScriptableEntity* ptr) { delete ptr; };
        }
        scene->SetParent(scriptedChild, parent, false);

        auto hero = scene->CreateEntity("TeleportHero");
        scene->SetLocalTransform(hero, { -5.0f, 10.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        auto& ccc = hero.AddComponent<CharacterControllerComponent>();

        scene->OnRuntimeStart(&physics);
        teleportScript = dynamic_cast<TeleportTestScript*>(
            scriptedChild.GetComponent<ScriptStackComponent>().Slots[0].GetInstance());
        PHYS_CHECK(teleportScript != nullptr);

        // Build significant falling velocity before teleporting
        for (int i = 0; i < 15; ++i) {
            scene->StepSimulation(Timestep(1.0f / 60.0f), &physics);
        }
        PHYS_CHECK(physics.GetLinearVelocity(dynRb.RuntimeBodyID).y < -1.0f);
        PHYS_CHECK(ccc.VerticalVelocity < -1.0f);

        // 1. World-space TeleportEntity on falling dynamic entity -> zero velocity & zero rubber-banding next tick
        const glm::vec3 targetDynOrigin{ 25.0f, 30.0f, -8.0f };
        const glm::quat yaw45 = glm::angleAxis(glm::quarter_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));
        PHYS_CHECK(ScenePhysicsBridge::TeleportEntity(*scene, static_cast<entt::entity>(dyn), &physics,
            targetDynOrigin, yaw45, true));
        PHYS_CHECK(NearVec3(dyn.GetComponent<TransformComponent>().Translation, targetDynOrigin, 1e-4f));
        PHYS_CHECK(NearVec3(physics.GetBodyPosition(dynRb.RuntimeBodyID), targetDynOrigin, 1e-3f));
        PHYS_CHECK(NearVec3(physics.GetCenterOfMassPosition(dynRb.RuntimeBodyID), targetDynOrigin + yaw45 * dynShape.Offset, 1e-3f));
        PHYS_CHECK(NearVec3(physics.GetLinearVelocity(dynRb.RuntimeBodyID), glm::vec3(0.0f), 1e-5f));

        // Presentation interpolation immediately after teleport must not blend across the jump.
        glm::mat4 sampledWorld(1.0f), prevWorld(1.0f);
        bool hasPair = true;
        if (scene->SamplePresentationWorldTransform(static_cast<entt::entity>(dyn), 0.5f, sampledWorld, &prevWorld, &hasPair)) {
            PHYS_CHECK(!hasPair || NearVec3(glm::vec3(sampledWorld[3]), targetDynOrigin, 1e-3f));
        }

        // Next fixed tick drops only by 1 tick of gravity (~0.003m), never old falling speed
        scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
        PHYS_CHECK(dyn.GetComponent<TransformComponent>().Translation.y > 29.95f);

        // 2. ScriptableEntity::TeleportLocal on parented dynamic entity preserves parent hierarchy & scale
        const glm::vec3 localTarget{ 5.0f, 4.0f, 2.0f };
        const glm::vec3 scaleTarget{ 1.5f, 1.5f, 1.5f };
        teleportScript->PerformLocalTeleport(localTarget, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), scaleTarget);
        const glm::vec3 expectedChildWorld{ 15.0f, 4.0f, 2.0f };
        PHYS_CHECK(NearVec3(scriptedChild.GetComponent<TransformComponent>().Scale, scaleTarget, 1e-4f));
        PHYS_CHECK(NearVec3(physics.GetBodyPosition(childRb.RuntimeBodyID), expectedChildWorld, 1e-3f));
        scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
        PHYS_CHECK(NearVec3(physics.GetBodyPosition(childRb.RuntimeBodyID), expectedChildWorld, 1e-3f));

        // 3. World-space TeleportEntity on falling CharacterControllerComponent resets vertical fall speed cleanly
        const glm::vec3 heroTarget{ 40.0f, 12.0f, 3.0f };
        PHYS_CHECK(ScenePhysicsBridge::TeleportEntity(*scene, static_cast<entt::entity>(hero), &physics,
            heroTarget, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), true));
        PHYS_CHECK(NearVec3(ccc.RuntimeController->GetPosition(), heroTarget, 1e-4f));
        PHYS_CHECK(Near(ccc.VerticalVelocity, 0.0f, 1e-5f));
        scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
        PHYS_CHECK(NearVec3(hero.GetComponent<TransformComponent>().Translation, heroTarget + glm::vec3(0.0f, hero.GetComponent<TransformComponent>().Translation.y - heroTarget.y, 0.0f), 1e-2f));
        PHYS_CHECK(hero.GetComponent<TransformComponent>().Translation.y > 11.9f);

        scene->OnRuntimeStop(&physics);
        scene->Clear();
        std::cout << "[PASS] TestTeleportEntityParity" << std::endl;
    }

    Kite::PhysicsSettings ConvertProjectPhysicsSettings(const Kite::ProjectPhysicsSettings& ps) {
        Kite::PhysicsSettings out;
        out.MaxBodies = ps.MaxBodies;
        out.MaxBodyPairs = ps.MaxBodyPairs;
        out.MaxContactConstraints = ps.MaxContactConstraints;
        out.TempAllocatorSizeMB = ps.TempAllocatorSizeMB;
        out.Gravity = ps.Gravity;
        out.DefaultCollisionSteps = ps.CollisionSteps;
        out.NumVelocitySteps = ps.NumVelocitySteps;
        out.NumPositionSteps = ps.NumPositionSteps;
        out.BounceVelocityThreshold = ps.BounceVelocityThreshold;
        out.PenetrationSlop = ps.PenetrationSlop;
        out.AllowSleepingByDefault = ps.AllowSleepingByDefault;
        out.DeterministicSimulation = ps.DeterministicSimulation;
        return out;
    }

    void TestProjectPhysicsSettingsRoundTripAnd120HzParity() {
        using namespace Kite;
        std::cout << "[RUN] TestProjectPhysicsSettingsRoundTripAnd120HzParity..." << std::endl;

        const auto tempRoot = std::filesystem::temp_directory_path() / "KiteEngine" / "M27_A1_1_Test";
        std::filesystem::remove_all(tempRoot);
        std::filesystem::create_directories(tempRoot / "assets");

        // 1. Out-of-range and non-finite PhysicsSettings values are clamped cleanly on round-trip
        {
            const auto dirtyProjPath = tempRoot / "Clamped.kiteproj";
            std::ofstream ofs(dirtyProjPath);
            ofs << "Project:\n"
                << "  SchemaVersion: 2\n"
                << "  Name: ClampTest\n"
                << "  AssetDirectory: assets\n"
                << "  PhysicsSettings:\n"
                << "    Gravity: 0 nan -9.81\n"
                << "    FixedTimestep: 0.0001\n"
                << "    MaxFixedSubsteps: 99\n"
                << "    CollisionSteps: 0\n"
                << "    NumVelocitySteps: 1\n"
                << "    NumPositionSteps: 0\n"
                << "    MaxBodies: 12\n"
                << "    MaxBodyPairs: 100\n"
                << "    MaxContactConstraints: 100\n"
                << "    TempAllocatorSizeMB: 1\n"
                << "    BounceVelocityThreshold: -5.0\n"
                << "    PenetrationSlop: 0.0\n";
            ofs.close();

            auto clampedProj = std::make_shared<Project>();
            PHYS_CHECK(ProjectSerializer(clampedProj).Deserialize(dirtyProjPath));
            const auto& ps = clampedProj->GetConfig().PhysicsSettings;
            PHYS_CHECK(NearVec3(ps.Gravity, glm::vec3(0.0f, -9.81f, 0.0f)));
            PHYS_CHECK(Near(ps.FixedTimestep, 1.0f / 240.0f, 1e-6f));
            PHYS_CHECK(ps.MaxFixedSubsteps == 16u);
            PHYS_CHECK(ps.CollisionSteps == 1);
            PHYS_CHECK(ps.NumVelocitySteps == 2u);
            PHYS_CHECK(ps.NumPositionSteps == 1u);
            PHYS_CHECK(ps.MaxBodies == 256u);
            PHYS_CHECK(ps.MaxBodyPairs == 512u);
            PHYS_CHECK(ps.MaxContactConstraints == 512u);
            PHYS_CHECK(ps.TempAllocatorSizeMB == 4u);
            PHYS_CHECK(Near(ps.BounceVelocityThreshold, 0.0f));
            PHYS_CHECK(Near(ps.PenetrationSlop, 1.0e-4f, 1e-6f));
        }

        // 2. Legacy v2 .kiteproj without PhysicsSettings defaults safely
        {
            const auto legacyV2Path = tempRoot / "LegacyV2.kiteproj";
            std::ofstream ofs(legacyV2Path);
            ofs << "Project:\n"
                << "  SchemaVersion: 2\n"
                << "  Name: LegacyV2\n"
                << "  AssetDirectory: assets\n";
            ofs.close();
            auto legacyProj = std::make_shared<Project>();
            PHYS_CHECK(ProjectSerializer(legacyProj).Deserialize(legacyV2Path));
            PHYS_CHECK(!legacyProj->GetConfig().HasAuthoredPhysicsSettings);
            PHYS_CHECK(NearVec3(legacyProj->GetConfig().PhysicsSettings.Gravity, glm::vec3(0.0f, -9.81f, 0.0f)));
            PHYS_CHECK(Near(legacyProj->GetConfig().PhysicsSettings.FixedTimestep, 1.0f / 60.0f, 1e-6f));
        }

        // 3. Author custom {0, -3.0f, 0} gravity + 120 Hz fixed timestep + 2 collision steps + verify Editor vs Runtime parity
        auto proj = Project::New(tempRoot);
        auto& cfg = proj->GetConfig();
        cfg.PhysicsSettings.Gravity = glm::vec3(0.0f, -3.0f, 0.0f);
        cfg.PhysicsSettings.FixedTimestep = 1.0f / 120.0f;
        cfg.PhysicsSettings.MaxFixedSubsteps = 8;
        cfg.PhysicsSettings.CollisionSteps = 2;
        cfg.PhysicsSettings.DeterministicSimulation = true;
        const auto customProjPath = tempRoot / "CustomPhysics.kiteproj";
        PHYS_CHECK(ProjectSerializer(proj).Serialize(customProjPath));

        auto loadedProj = std::make_shared<Project>();
        PHYS_CHECK(ProjectSerializer(loadedProj).Deserialize(customProjPath));
        const auto& lps = loadedProj->GetConfig().PhysicsSettings;
        PHYS_CHECK(NearVec3(lps.Gravity, glm::vec3(0.0f, -3.0f, 0.0f)));
        PHYS_CHECK(Near(lps.FixedTimestep, 1.0f / 120.0f, 1e-5f));

        // Build scene YAML with one falling dynamic sphere at y = 10.0
        std::string sceneYaml;
        {
            PhysicsScene authorPhysics(ConvertProjectPhysicsSettings(lps));
            auto authorScene = std::make_shared<Scene>();
            auto sphere = authorScene->CreateEntity("LowGravitySphere");
            authorScene->SetLocalTransform(sphere, { 0.0f, 10.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            sphere.AddComponent<CollisionShape3D>(CollisionShapeType::Sphere, 0.5f);
            auto& rb = sphere.AddComponent<RigidBody3D>();
            rb.MotionType = BodyMotionType::Dynamic;
            rb.Mass = 1.0f;
            rb.LinearDamping = 0.0f;
            SceneSerializer ser(authorScene.get(), &authorPhysics);
            sceneYaml = ser.SerializeToString();
            authorScene->Clear();
        }

        const auto physCfg = ConvertProjectPhysicsSettings(lps);

        // Editor Play path
        float editorFinalY = 0.0f;
        uint64_t editorTicks = 0;
        {
            PhysicsScene editPhysics(physCfg);
            auto editScene = std::make_shared<Scene>();
            SceneSerializer des(editScene.get(), &editPhysics);
            PHYS_CHECK(des.DeserializeFromString(sceneYaml));

            auto playPhysics = std::make_unique<PhysicsScene>(physCfg);
            PHYS_CHECK(NearVec3(playPhysics->GetGravity(), glm::vec3(0.0f, -3.0f, 0.0f)));
            PHYS_CHECK(playPhysics->GetSettings().DefaultCollisionSteps == 2);
            auto playScene = Scene::Copy(editScene);
            playScene->OnRuntimeStart(playPhysics.get());

            SimulationDriver driver;
            driver.GetClock().SetFixedTimestep(lps.FixedTimestep);
            driver.GetClock().SetMaxFixedSubsteps(lps.MaxFixedSubsteps);
            for (int f = 0; f < 30; ++f) {
                driver.AdvanceFrame(1.0f / 60.0f, *playScene, playPhysics.get());
            }
            editorTicks = driver.GetClock().GetDiagnostics().TotalTicksExecuted;
            for (auto e : playScene->GetRegistry().view<RigidBody3D, TransformComponent>()) {
                editorFinalY = playScene->GetRegistry().get<TransformComponent>(e).Translation.y;
            }
            playScene->OnRuntimeStop(playPhysics.get());
            playScene->Clear();
            editScene->Clear();
        }

        // Standalone Runtime path
        float runtimeFinalY = 0.0f;
        uint64_t runtimeTicks = 0;
        {
            auto runtimePhysics = std::make_unique<PhysicsScene>(physCfg);
            auto runtimeScene = std::make_shared<Scene>();
            SceneSerializer des(runtimeScene.get(), runtimePhysics.get());
            PHYS_CHECK(des.DeserializeFromString(sceneYaml));
            runtimeScene->OnRuntimeStart(runtimePhysics.get());

            SimulationDriver driver;
            driver.GetClock().SetFixedTimestep(lps.FixedTimestep);
            driver.GetClock().SetMaxFixedSubsteps(lps.MaxFixedSubsteps);
            for (int f = 0; f < 30; ++f) {
                driver.AdvanceFrame(1.0f / 60.0f, *runtimeScene, runtimePhysics.get());
            }
            runtimeTicks = driver.GetClock().GetDiagnostics().TotalTicksExecuted;
            for (auto e : runtimeScene->GetRegistry().view<RigidBody3D, TransformComponent>()) {
                runtimeFinalY = runtimeScene->GetRegistry().get<TransformComponent>(e).Translation.y;
            }
            runtimeScene->OnRuntimeStop(runtimePhysics.get());
            runtimeScene->Clear();
        }

        // 0.5s at 120 Hz = 60 fixed ticks; displacement at g=-3.0 is ~ -0.375m (y ~ 9.625, NOT ~8.77 at g=-9.81)
        PHYS_CHECK(editorTicks == 60u && runtimeTicks == 60u);
        PHYS_CHECK(Near(editorFinalY, runtimeFinalY, 1e-4f));
        PHYS_CHECK(editorFinalY > 9.5f && editorFinalY < 9.7f);

        std::filesystem::remove_all(tempRoot);
        std::cout << "[PASS] TestProjectPhysicsSettingsRoundTripAnd120HzParity" << std::endl;
    }

    void TestUndersizedPoolsAndTempAllocatorFallback() {
        using namespace Kite;
        std::cout << "[RUN] TestUndersizedPoolsAndTempAllocatorFallback..." << std::endl;

        // 1. Force undersized MaxBodyPairs = 4 and MaxContactConstraints = 8; must record LastUpdateErrorFlags without crashing.
        {
            PhysicsSettings smallPools;
            smallPools.MaxBodies = 64;
            smallPools.MaxBodyPairs = 4;
            smallPools.MaxContactConstraints = 8;
            smallPools.TempAllocatorSizeMB = 4;
            PhysicsScene physics(smallPools);

            BoxBodyProps floorProps;
            floorProps.Position = { 0.0f, -0.5f, 0.0f };
            floorProps.HalfExtent = { 10.0f, 0.5f, 10.0f };
            floorProps.IsDynamic = false;
            physics.CreateBox(floorProps);

            for (int i = 0; i < 16; ++i) {
                SphereBodyProps sp;
                sp.Position = { float(i % 4) * 0.4f, 0.25f + float(i / 4) * 0.4f, 0.0f };
                sp.Radius = 0.5f;
                sp.IsDynamic = true;
                sp.Mass = 1.0f;
                physics.CreateSphere(sp);
            }
            physics.OptimizeBroadPhase();

            u32 seenErrors = 0;
            for (int step = 0; step < 5; ++step) {
                physics.Step(1.0f / 60.0f);
                seenErrors |= physics.GetLastStepTelemetry().LastUpdateErrorFlags;
            }
            const auto& tel = physics.GetLastStepTelemetry();
            PHYS_CHECK(tel.TotalSteps == 5);
            PHYS_CHECK(seenErrors != PhysicsStepTelemetry::ErrorNone);
            PHYS_CHECK((seenErrors & (PhysicsStepTelemetry::ErrorBodyPairCacheFull |
                                      PhysicsStepTelemetry::ErrorContactConstraintsFull |
                                      PhysicsStepTelemetry::ErrorManifoldCacheFull)) != 0);
            PHYS_CHECK(tel.BodyPairCacheFullCount > 0 || tel.ContactConstraintsFullCount > 0 || tel.ManifoldCacheFullCount > 0);
        }

        // 2. Force TempAllocatorSizeMB = 0 (1 KB arena) with default MaxContactConstraints=10240 (~10 MB needed):
        // TempAllocatorImplWithMallocFallback must serve the step via malloc fallback without aborting.
        {
            PhysicsSettings tinyTemp;
            tinyTemp.TempAllocatorSizeMB = 0;
            tinyTemp.MaxBodyPairs = 1024;
            tinyTemp.MaxContactConstraints = 10240;
            PhysicsScene physics(tinyTemp);

            BoxBodyProps floorProps;
            floorProps.Position = { 0.0f, -0.5f, 0.0f };
            floorProps.HalfExtent = { 5.0f, 0.5f, 5.0f };
            floorProps.IsDynamic = false;
            physics.CreateBox(floorProps);

            SphereBodyProps sp;
            sp.Position = { 0.0f, 5.0f, 0.0f };
            sp.Radius = 0.5f;
            sp.IsDynamic = true;
            sp.Mass = 1.0f;
            const BodyID ball = physics.CreateSphere(sp);
            physics.OptimizeBroadPhase();

            for (int i = 0; i < 15; ++i) {
                physics.Step(1.0f / 60.0f);
            }
            const auto& tel = physics.GetLastStepTelemetry();
            PHYS_CHECK(tel.TotalSteps == 15);
            PHYS_CHECK(tel.LastUpdateErrorFlags == PhysicsStepTelemetry::ErrorNone);
            PHYS_CHECK(physics.GetBodyPosition(ball).y < 4.9f);
        }

        std::cout << "[PASS] TestUndersizedPoolsAndTempAllocatorFallback" << std::endl;
    }

    class KinematicElevatorScript final : public Kite::ScriptableEntity {
    public:
        int Phase = 0; // 0 = ascend, 1 = settle at top, 2 = translate +X, 3 = hold, 4 = snap teleport
        int Tick = 0;
        glm::vec3 LastScriptedPos{ 0.0f };

        void OnFixedUpdate(Kite::Timestep ts) override {
            const float dt = ts.GetSeconds();
            auto pos = GetEntity().GetComponent<Kite::TransformComponent>().Translation;
            if (Phase == 0) {
                pos.y += 1.5f * dt; // +1.5 m/s upward
                ++Tick;
                if (Tick >= 40) {
                    Phase = 1;
                    Tick = 0;
                }
            } else if (Phase == 1) {
                ++Tick;
                if (Tick >= 30) {
                    Phase = 2;
                    Tick = 0;
                }
            } else if (Phase == 2) {
                ++Tick;
                const float vx = std::min(2.0f, float(Tick) * 0.1f); // 6 m/s^2 ramp (< mu*g)
                pos.x += vx * dt;
                if (Tick >= 40) {
                    Phase = 3;
                    Tick = 0;
                }
            } else if (Phase == 4) {
                pos += glm::vec3(15.0f, 0.0f, 0.0f); // Past 5m snap threshold
                Phase = 3;
            }
            LastScriptedPos = pos;
            GetEntity().GetSceneData()->SetLocalTransform(
                static_cast<entt::entity>(GetEntity()), pos, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        }
    };

    void TestTwoWayKinematicSyncAndElevator() {
        using namespace Kite;
        std::cout << "[RUN] TestTwoWayKinematicSyncAndElevator..." << std::endl;

        PhysicsScene physics;
        auto scene = std::make_shared<Scene>();

        // Wide kinematic elevator platform (top at y = 0.25 initially)
        auto elevator = scene->CreateEntity("Elevator");
        scene->SetLocalTransform(elevator, { 0.0f, 0.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        auto& elevShape = elevator.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(4.0f, 0.25f, 4.0f));
        elevShape.Friction = 1.0f;
        elevator.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Kinematic;
        {
            auto& stack = elevator.AddComponent<ScriptStackComponent>();
            auto& slot = stack.AddScript("KinematicElevatorScript");
            slot.InstantiateScript = []() -> ScriptableEntity* { return new KinematicElevatorScript(); };
            slot.DestroyScript = [](ScriptableEntity* ptr) { delete ptr; };
        }

        // Dynamic crate resting on left side of platform (bottom at y=0.25 -> center y=0.75)
        auto crate = scene->CreateEntity("ElevatorCrate");
        scene->SetLocalTransform(crate, { -1.2f, 0.75f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        auto& crateShape = crate.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.5f));
        crateShape.Friction = 1.0f;
        auto& crateRb = crate.AddComponent<RigidBody3D>();
        crateRb.MotionType = BodyMotionType::Dynamic;
        crateRb.Mass = 2.0f;

        // CharacterController standing on right side of platform (center at y=1.15 for capsule bottom near y=0.25)
        auto hero = scene->CreateEntity("ElevatorHero");
        scene->SetLocalTransform(hero, { 1.2f, 0.35f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        auto& ccc = hero.AddComponent<CharacterControllerComponent>();

        scene->OnRuntimeStart(&physics);

        auto* elevScript = dynamic_cast<KinematicElevatorScript*>(
            elevator.GetComponent<ScriptStackComponent>().Slots[0].GetInstance());
        PHYS_CHECK(elevScript != nullptr);

        // Verify Jolt created the elevator natively as EMotionType::Kinematic
        const auto sElev = CaptureJoltSnapshot(physics, elevator.GetComponent<RigidBody3D>().RuntimeBodyID);
        PHYS_CHECK(sElev.Alive && sElev.MotionType == JPH::EMotionType::Kinematic && sElev.InSimulation);

        // Settle 5 stationary ticks while holding phase=3 temporarily, then ascend/settle/move
        elevScript->Phase = 3;
        for (int i = 0; i < 6; ++i) {
            scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
        }
        const float initialHeroY = hero.GetComponent<TransformComponent>().Translation.y;
        const float initialCrateY = crate.GetComponent<TransformComponent>().Translation.y;

        // Ascend 40 ticks (+1.0m) + 30 ticks settle + lateral +X 40 ticks (+1.017m) = 110 ticks
        elevScript->Phase = 0;
        for (int i = 0; i < 110; ++i) {
            scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
            // Transform must never be overwritten back to Jolt's pre-step pose
            PHYS_CHECK(NearVec3(elevator.GetComponent<TransformComponent>().Translation, elevScript->LastScriptedPos, 1e-4f));
        }
        PHYS_CHECK(elevScript->Phase == 3);

        const glm::vec3 elevEnd = elevator.GetComponent<TransformComponent>().Translation;
        const glm::vec3 crateEnd = crate.GetComponent<TransformComponent>().Translation;
        const glm::vec3 heroEnd = hero.GetComponent<TransformComponent>().Translation;
        PHYS_CHECK(Near(elevEnd.y, 1.0f, 0.05f) && elevEnd.x > 0.9f);
        // Crate carried up +1.0m and laterally without falling through or slipping off
        PHYS_CHECK(crateEnd.y >= initialCrateY + 0.98f && Near(crateEnd.x, -1.2f + elevEnd.x, 0.05f));
        // Character carried up +1.0m and laterally without sinking into the platform
        PHYS_CHECK(heroEnd.y >= initialHeroY + 0.98f && heroEnd.x > 1.2f + elevEnd.x - 0.15f);
        PHYS_CHECK(heroEnd.y >= elevEnd.y + 0.20f);

        // Hold stationary for 20 ticks -> residual velocity zeroed cleanly, zero overshoot
        for (int i = 0; i < 20; ++i) {
            scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
        }
        PHYS_CHECK(NearVec3(physics.GetBodyPosition(elevator.GetComponent<RigidBody3D>().RuntimeBodyID), elevEnd, 1e-3f));
        PHYS_CHECK(NearVec3(physics.GetLinearVelocity(elevator.GetComponent<RigidBody3D>().RuntimeBodyID), glm::vec3(0.0f), 1e-4f));

        // Large jump (> 5m threshold) snaps immediately with zero residual velocity
        elevScript->Phase = 4;
        scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
        const glm::vec3 snapped = elevator.GetComponent<TransformComponent>().Translation;
        PHYS_CHECK(NearVec3(physics.GetBodyPosition(elevator.GetComponent<RigidBody3D>().RuntimeBodyID), snapped, 1e-3f));
        PHYS_CHECK(NearVec3(physics.GetLinearVelocity(elevator.GetComponent<RigidBody3D>().RuntimeBodyID), glm::vec3(0.0f), 1e-4f));

        scene->OnRuntimeStop(&physics);
        scene->Clear();
        std::cout << "[PASS] TestTwoWayKinematicSyncAndElevator" << std::endl;
    }

    void TestAuthoringParityDampingScaleRotationAndLiveSync() {
        using namespace Kite;
        std::cout << "[RUN] TestAuthoringParityDampingScaleRotationAndLiveSync..." << std::endl;

        PhysicsScene physics;
        auto scene = std::make_shared<Scene>();

        // 1. Plane HalfExtent * max(sx, sz) world scale parity (ignores Scale=(1,1,1) trap!)
        auto floor = scene->CreateEntity("ScaledPlaneFloor");
        scene->SetLocalTransform(floor, { 0.0f, 0.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), { 3.0f, 1.0f, 2.0f });
        auto& floorShape = floor.AddComponent<CollisionShape3D>(CollisionShapeType::Plane);
        floorShape.HalfExtent = { 5.0f, 0.5f, 5.0f }; // Expected Jolt plane halfExtent = 5 * max(3,2) = 15m
        floor.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

        // 2. Switching a body Static -> Dynamic via SyncBodyProperties updates ObjectLayer & collides with floor
        auto switcher = scene->CreateEntity("StaticToDynamicBox");
        scene->SetLocalTransform(switcher, { 12.0f, 2.5f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        switcher.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.5f));
        auto& swRb = switcher.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);
        swRb.Mass = 4.0f;

        // 3. Offset + Rotated collider pivot via RotatedTranslatedShape (body origin == entity world origin)
        auto pivotRig = scene->CreateEntity("OffsetRotatedPivot");
        const glm::vec3 pivotOrigin{ -10.0f, 12.0f, 0.0f };
        scene->SetLocalTransform(pivotRig, pivotOrigin, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        auto& rigShape = pivotRig.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(1.5f, 0.25f, 0.5f));
        rigShape.Offset = { 2.0f, 0.0f, 0.0f };
        rigShape.Rotation = glm::normalize(glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f)));
        auto& rigRb = pivotRig.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Kinematic);

        // 4. World-scaled Sphere (uniform max scale 3 -> radius 0.5 * 3 = 1.5m)
        auto scaledSphere = scene->CreateEntity("ScaledSphere");
        scene->SetLocalTransform(scaledSphere, { -25.0f, 10.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), { 1.0f, 3.0f, 2.0f });
        scaledSphere.AddComponent<CollisionShape3D>(CollisionShapeType::Sphere, 0.5f);
        auto& spRb = scaledSphere.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

        // 5. LinearDamping & AngularDamping measurably slow moving Dynamic bodies
        auto makeLaunchedSphere = [&](const char* name, const glm::vec3& pos, float linDamp, float angDamp) {
            auto e = scene->CreateEntity(name);
            scene->SetLocalTransform(e, pos, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            e.AddComponent<CollisionShape3D>(CollisionShapeType::Sphere, 0.4f);
            auto& rb = e.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic);
            rb.Mass = 2.0f;
            rb.GravityFactor = 0.0f;
            rb.LinearDamping = linDamp;
            rb.AngularDamping = angDamp;
            return e;
        };
        auto lowDampEnt = makeLaunchedSphere("LowDamp", { 0.0f, 30.0f, -20.0f }, 0.0f, 0.0f);
        auto highDampEnt = makeLaunchedSphere("HighDamp", { 0.0f, 35.0f, -20.0f }, 4.0f, 4.0f);

        scene->OnRuntimeStart(&physics);

        // Verify Plane extends to 15m (x=12,z=3 hits clear of switcher at z=0; x=20 misses)
        RayCastHit hit;
        PHYS_CHECK(physics.CastRay({ 12.0f, 5.0f, 3.0f }, { 0.0f, -1.0f, 0.0f }, 10.0f, hit));
        PHYS_CHECK(Near(hit.Position.y, 0.0f, 0.02f));
        PHYS_CHECK(!physics.CastRay({ 20.0f, 5.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 10.0f, hit));

        // Verify ScaledSphere radius = 1.5m (raycast from y=14 downward hits at y=11.5m)
        PHYS_CHECK(physics.CastRay({ -25.0f, 14.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 5.0f, hit));
        PHYS_CHECK(Near(hit.Position.y, 11.5f, 0.05f));

        // Switch Static -> Dynamic live via SyncBodyProperties
        PHYS_CHECK(physics.GetBodyPosition(swRb.RuntimeBodyID).y == 2.5f);
        swRb.MotionType = BodyMotionType::Dynamic;
        ScenePhysicsBridge::SyncBodyProperties(*scene, static_cast<entt::entity>(switcher), &physics);
        PHYS_CHECK(CaptureJoltSnapshot(physics, swRb.RuntimeBodyID).MotionType == JPH::EMotionType::Dynamic);
        PHYS_CHECK(CaptureJoltSnapshot(physics, swRb.RuntimeBodyID).ObjectLayer == Layers::Make(true, 0));

        // Verify Offset + Rotated pivot body origin == entity world origin
        PHYS_CHECK(NearVec3(physics.GetBodyPosition(rigRb.RuntimeBodyID), pivotOrigin, 1e-4f));
        PHYS_CHECK(NearVec3(physics.GetCenterOfMassPosition(rigRb.RuntimeBodyID), pivotOrigin + rigShape.Offset, 1e-4f));
        // Raycast at outer corner of 45deg-rotated box (1.5m along +X tilted 45deg -> COM + (0.8, 0.8, 0)) hits
        PHYS_CHECK(physics.CastRay(pivotOrigin + glm::vec3(2.8f, 3.0f, 0.0f), { 0.0f, -1.0f, 0.0f }, 5.0f, hit));
        PHYS_CHECK(Near(hit.Position.y, 12.0f + 0.8f + 0.25f * std::sqrt(2.0f), 0.12f));

        // Rotate kinematic parent Transform by 90 deg around Y -> COM revolves to -Z while body origin remains fixed at pivotOrigin
        const glm::quat yaw90 = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));
        scene->SetLocalTransform(pivotRig, pivotOrigin, yaw90, glm::vec3(1.0f));

        // Launch damping test spheres identically
        const auto lowID = lowDampEnt.GetComponent<RigidBody3D>().RuntimeBodyID;
        const auto highID = highDampEnt.GetComponent<RigidBody3D>().RuntimeBodyID;
        physics.SetLinearVelocity(lowID, { 10.0f, 0.0f, 0.0f });
        physics.SetAngularVelocity(lowID, { 0.0f, 10.0f, 0.0f });
        physics.SetLinearVelocity(highID, { 10.0f, 0.0f, 0.0f });
        physics.SetAngularVelocity(highID, { 0.0f, 10.0f, 0.0f });

        // Step 90 ticks (1.5s)
        for (int i = 0; i < 90; ++i) {
            scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
        }

        // Static -> Dynamic box must have landed on the 15m scaled floor at y ~ 0.5 (never tunneling through!)
        const float swY = switcher.GetComponent<TransformComponent>().Translation.y;
        PHYS_CHECK(swY >= 0.45f && swY <= 0.65f);

        // Offset + rotated collider pivot stayed pinned at pivotOrigin with zero drift, COM revolved to (0, 0, -2)
        PHYS_CHECK(NearVec3(physics.GetBodyPosition(rigRb.RuntimeBodyID), pivotOrigin, 1e-4f));
        PHYS_CHECK(NearVec3(physics.GetCenterOfMassPosition(rigRb.RuntimeBodyID), pivotOrigin + glm::vec3(0.0f, 0.0f, -2.0f), 1e-3f));

        // Damping slowed high-damped sphere dramatically relative to zero-damping sphere
        const float lowSpeed = glm::length(physics.GetLinearVelocity(lowID));
        const float highSpeed = glm::length(physics.GetLinearVelocity(highID));
        const float lowAngSpeed = glm::length(physics.GetAngularVelocity(lowID));
        const float highAngSpeed = glm::length(physics.GetAngularVelocity(highID));
        PHYS_CHECK(lowSpeed > 9.9f && highSpeed < 0.25f);
        PHYS_CHECK(lowAngSpeed > 9.9f && highAngSpeed < 0.25f);

        // Live damping & rebuild test via SyncBodyProperties & RebuildBodyForEntity
        lowDampEnt.GetComponent<RigidBody3D>().LinearDamping = 6.0f;
        ScenePhysicsBridge::SyncBodyProperties(*scene, static_cast<entt::entity>(lowDampEnt), &physics);
        for (int i = 0; i < 30; ++i) {
            scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
        }
        PHYS_CHECK(glm::length(physics.GetLinearVelocity(lowID)) < 2.0f);

        // RebuildBodyForEntity after inspector-style scale + shape change reflects immediately in raycasts
        auto& spShape = scaledSphere.GetComponent<CollisionShape3D>();
        spShape.Radius = 1.0f; // with max scale 3.0 -> 3.0m radius
        ScenePhysicsBridge::RebuildBodyForEntity(*scene, static_cast<entt::entity>(scaledSphere), &physics);
        PHYS_CHECK(physics.CastRay({ -25.0f, 15.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 5.0f, hit));
        PHYS_CHECK(Near(hit.Position.y, 13.0f, 0.05f));
        (void)spRb;

        scene->OnRuntimeStop(&physics);
        scene->Clear();
        std::cout << "[PASS] TestAuthoringParityDampingScaleRotationAndLiveSync" << std::endl;
    }

    void TestCharacterControllerPhysicsAndMovement() {
        using namespace Kite;
        std::cout << "[RUN] TestCharacterControllerPhysicsAndMovement..." << std::endl;

        const float dt = 1.0f / 60.0f;

        // 1. Lateral wall / cylinder torso contact NEVER reports OnGround (mSupportingVolume = -Radius)
        {
            PhysicsScene physics;
            BoxBodyProps wall;
            wall.Position = { 2.0f, 5.0f, 0.0f };
            wall.HalfExtent = { 0.5f, 3.0f, 3.0f };
            wall.IsDynamic = false;
            physics.CreateBox(wall);
            physics.OptimizeBroadPhase();

            CharacterControllerSettings cs;
            cs.Radius = 0.35f;
            cs.HalfHeight = 0.65f;
            CharacterController ch(physics, { 1.15f, 5.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), cs);
            ch.SetTargetVelocity({ 2.0f, 0.0f, 0.0f }); // Press continuously against vertical wall torso height

            for (int i = 0; i < 20; ++i) {
                physics.Step(dt);
                ch.Update(dt);
                PHYS_CHECK(!ch.IsOnGround());
                PHYS_CHECK(ch.GetGroundState() != CharacterGroundState::OnGround);
            }
            PHYS_CHECK(ch.GetPosition().y < 4.5f);
            PHYS_CHECK(ch.GetPosition().x < 1.25f);
        }

        // 2. Mid-air jump gate (MaxAirJumps == 0), Coyote Time (0.10s), Jump Buffer (0.10s), MaxAirJumps == 1, AddImpulse
        {
            PhysicsScene physics;
            physics.CreatePlane(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), 100.0f, 0.6f, 0.0f);
            BoxBodyProps ledge;
            ledge.Position = { 0.0f, 1.0f, 0.0f };
            ledge.HalfExtent = { 2.0f, 1.0f, 2.0f }; // top at y = 2.0, X edge at x = +2.0
            ledge.IsDynamic = false;
            physics.CreateBox(ledge);
            physics.OptimizeBroadPhase();

            CharacterControllerSettings cs;
            cs.MaxAirJumps = 0;
            cs.CoyoteTimeSeconds = 0.10f;
            cs.JumpBufferSeconds = 0.10f;
            CharacterController ch(physics, { 0.0f, 6.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), cs);

            // Spawned mid-air -> Jump() must be blocked
            physics.Step(dt);
            ch.Update(dt);
            ch.Jump(8.0f);
            for (int i = 0; i < 10; ++i) {
                physics.Step(dt);
                ch.Update(dt);
            }
            PHYS_CHECK(ch.GetLinearVelocity().y < 0.0f);
            PHYS_CHECK(ch.GetPosition().y < 5.9f);

            // Wait to land on top of ledge at y = 2.0 (testing Jump Buffer slightly before touchdown too)
            while (ch.GetPosition().y > 2.35f) {
                physics.Step(dt);
                ch.Update(dt);
            }
            // Buffer a jump within ~0.05s of landing on y=2.0 -> should auto-jump shortly after touchdown
            ch.Jump(6.0f);
            bool bufferedJumpFired = false;
            float postTouchMinY = 10.0f;
            for (int i = 0; i < 20; ++i) {
                physics.Step(dt);
                ch.Update(dt);
                postTouchMinY = std::min(postTouchMinY, ch.GetPosition().y);
                if (ch.GetLinearVelocity().y > 2.0f) {
                    bufferedJumpFired = true;
                    break;
                }
            }
            PHYS_CHECK(postTouchMinY < 2.15f);
            PHYS_CHECK(bufferedJumpFired);

            // Immediately call Jump() mid-air right after ground jump (<0.10s!) -> must NOT coyote double-jump
            const float vyBeforeExtra = ch.GetLinearVelocity().y;
            ch.Jump(12.0f);
            physics.Step(dt);
            ch.Update(dt);
            PHYS_CHECK(ch.GetLinearVelocity().y < vyBeforeExtra);

            // Settle back onto ledge top at y = 2.0
            for (int i = 0; i < 60; ++i) {
                physics.Step(dt);
                ch.Update(dt);
            }
            PHYS_CHECK(ch.IsOnGround());

            // Walk off X=+2.0 ledge edge WITHOUT jumping, then jump within 0.10s -> Coyote Time works!
            ch.SetPosition({ 1.85f, 2.0f, 0.0f });
            ch.SetTargetVelocity({ 4.0f, 0.0f, 0.0f });
            while (ch.IsOnGround()) {
                physics.Step(dt);
                ch.Update(dt);
            }
            // One tick after walking off edge (dt ~ 0.017s <= 0.10s)
            ch.Jump(7.0f);
            physics.Step(dt);
            ch.Update(dt);
            PHYS_CHECK(ch.GetLinearVelocity().y > 5.0f);

            // Double jump test (MaxAirJumps = 1)
            cs.MaxAirJumps = 1;
            CharacterController doubleJumper(physics, { -5.0f, 0.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), cs);
            for (int i = 0; i < 5; ++i) {
                physics.Step(dt);
                doubleJumper.Update(dt);
            }
            PHYS_CHECK(doubleJumper.IsOnGround());
            doubleJumper.Jump(6.0f);
            for (int i = 0; i < 5; ++i) {
                physics.Step(dt);
                doubleJumper.Update(dt);
            }
            doubleJumper.Jump(6.0f); // Air jump #1 succeeds
            physics.Step(dt);
            doubleJumper.Update(dt);
            PHYS_CHECK(doubleJumper.GetLinearVelocity().y > 4.5f);
            doubleJumper.Jump(10.0f); // Air jump #2 must fail
            const float preBlockedVy = doubleJumper.GetLinearVelocity().y;
            physics.Step(dt);
            doubleJumper.Update(dt);
            PHYS_CHECK(doubleJumper.GetLinearVelocity().y < preBlockedVy);

            // AddImpulse launches grounded character
            for (int i = 0; i < 60; ++i) {
                physics.Step(dt);
                doubleJumper.Update(dt);
            }
            PHYS_CHECK(doubleJumper.IsOnGround());
            const glm::vec3 preImpPos = doubleJumper.GetPosition();
            doubleJumper.AddImpulse({ 0.0f, 7.0f, -5.0f });
            for (int i = 0; i < 8; ++i) {
                physics.Step(dt);
                doubleJumper.Update(dt);
            }
            PHYS_CHECK(doubleJumper.GetPosition().y > preImpPos.y + 0.35f);
            PHYS_CHECK(doubleJumper.GetPosition().z < preImpPos.z - 0.35f);
        }

        // 3. Stepping off a moving kinematic platform preserves platform + character horizontal inertia + AirControl
        {
            PhysicsScene physics;
            auto scene = std::make_shared<Scene>();

            auto platform = scene->CreateEntity("MovingPlatform");
            scene->SetLocalTransform(platform, { 0.0f, 5.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            platform.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(1.2f, 0.25f, 1.5f));
            auto& pRb = platform.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Kinematic);

            auto hero = scene->CreateEntity("PlatformWalker");
            scene->SetLocalTransform(hero, { 0.8f, 5.25f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            auto& ccc = hero.AddComponent<CharacterControllerComponent>();
            ccc.Settings.GroundAcceleration = 50.0f;
            ccc.Settings.AirDrag = 0.05f;
            ccc.WalkSpeed = 3.0f;
            ccc.Settings.StickToFloorStepDown = 0.1f;

            scene->OnRuntimeStart(&physics);

            // Settle onto platform for 10 ticks while moving platform at +3.0 m/s
            glm::vec3 platPos{ 0.0f, 5.0f, 0.0f };
            for (int i = 0; i < 15; ++i) {
                platPos.x += 3.0f * dt;
                scene->SetLocalTransform(platform, platPos, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
                scene->ExecuteFixedTick(Timestep(dt), &physics);
            }
            PHYS_CHECK(ccc.IsGrounded);

            // Walk off the front +X edge of the platform (+2.5 m/s relative) while platform continues at +3.0 m/s
            ccc.MoveDirection = { 1.0f, 0.0f, 0.0f };
            ccc.WalkSpeed = 2.5f;
            for (int i = 0; i < 40 && ccc.IsGrounded; ++i) {
                platPos.x += 3.0f * dt;
                scene->SetLocalTransform(platform, platPos, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
                scene->ExecuteFixedTick(Timestep(dt), &physics);
            }
            PHYS_CHECK(!ccc.IsGrounded); // Stepped past +1.2m edge

            // Release movement input mid-air: preserved horizontal inertia (platform 3.0 + walk 2.5 ~ 5.5 m/s) stays > 4.0 m/s!
            ccc.MoveDirection = { 0.0f, 0.0f, 0.0f };
            const float xAtStepOff = hero.GetComponent<TransformComponent>().Translation.x;
            for (int i = 0; i < 15; ++i) {
                platPos.x += 3.0f * dt;
                scene->SetLocalTransform(platform, platPos, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
                scene->ExecuteFixedTick(Timestep(dt), &physics);
            }
            const float xAfterAir = hero.GetComponent<TransformComponent>().Translation.x;
            PHYS_CHECK(ccc.RuntimeController->GetLinearVelocity().x > 4.0f);
            PHYS_CHECK((xAfterAir - xAtStepOff) > 1.0f);

            // AirControl test: input along +Z smoothly accelerates lateral Z velocity while airborne
            ccc.MoveDirection = { 0.0f, 0.0f, 1.0f };
            ccc.WalkSpeed = 4.0f;
            for (int i = 0; i < 15; ++i) {
                scene->ExecuteFixedTick(Timestep(dt), &physics);
            }
            const float vzMidAir = ccc.RuntimeController->GetLinearVelocity().z;
            PHYS_CHECK(vzMidAir > 1.0f && vzMidAir <= 4.05f);
            (void)pRb;

            scene->OnRuntimeStop(&physics);
            scene->Clear();
        }

        std::cout << "[PASS] TestCharacterControllerPhysicsAndMovement" << std::endl;
    }

    class ContactRecorderScript final : public Kite::ScriptableEntity {
    public:
        std::vector<uint64_t> CollisionEnters;
        std::vector<uint64_t> CollisionStays;
        std::vector<uint64_t> CollisionExits;
        std::vector<uint64_t> TriggerEnters;
        std::vector<uint64_t> TriggerStays;
        std::vector<uint64_t> TriggerExits;

        void ClearCounts() {
            CollisionEnters.clear();
            CollisionStays.clear();
            CollisionExits.clear();
            TriggerEnters.clear();
            TriggerStays.clear();
            TriggerExits.clear();
        }

        void OnCollisionEnter(const Kite::CollisionInfo& info) override {
            if (info.OtherEntity) CollisionEnters.push_back(static_cast<uint64_t>(info.OtherEntity.GetUUID()));
        }
        void OnCollisionStay(const Kite::CollisionInfo& info) override {
            if (info.OtherEntity) CollisionStays.push_back(static_cast<uint64_t>(info.OtherEntity.GetUUID()));
        }
        void OnCollisionExit(const Kite::CollisionInfo& info) override {
            if (info.OtherEntity) CollisionExits.push_back(static_cast<uint64_t>(info.OtherEntity.GetUUID()));
        }
        void OnTriggerEnter(Kite::Entity other) override {
            if (other) TriggerEnters.push_back(static_cast<uint64_t>(other.GetUUID()));
        }
        void OnTriggerStay(Kite::Entity other) override {
            if (other) TriggerStays.push_back(static_cast<uint64_t>(other.GetUUID()));
        }
        void OnTriggerExit(Kite::Entity other) override {
            TriggerExits.push_back(other ? static_cast<uint64_t>(other.GetUUID()) : 0ull);
        }
    };

    void TestCharacterResizeHeadroomAnd64BitAttribution() {
        using namespace Kite;
        std::cout << "[RUN] TestCharacterResizeHeadroomAnd64BitAttribution..." << std::endl;

        const float dt = 1.0f / 60.0f;

        // 1. Two characters with EnableInnerBody = false and colliding low-16-bit UUIDs
        //    must attribute Enter/Stay/Exit to their exact distinct Entities without collision.
        {
            PhysicsScene physics;
            auto scene = std::make_shared<Scene>();

            const UUID sharedPadID(0x9000000000000001ULL);
            const UUID charAId(0x0001000000001234ULL);
            const UUID charBId(0x0002000000001234ULL); // Same low 16 bits (0x1234)!

            auto pad = scene->CreateEntityWithUUID(sharedPadID, "SharedContactPad");
            scene->SetLocalTransform(pad, { 0.0f, -0.5f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            pad.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(10.0f, 0.5f, 10.0f));
            pad.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);
            {
                auto& stack = pad.AddComponent<ScriptStackComponent>();
                auto& slot = stack.AddScript("ContactRecorder");
                slot.InstantiateScript = []() -> ScriptableEntity* { return new ContactRecorderScript(); };
                slot.DestroyScript = [](ScriptableEntity* p) { delete p; };
            }

            auto makeNoInnerHero = [&](UUID id, const char* name, float xPos) {
                auto e = scene->CreateEntityWithUUID(id, name);
                scene->SetLocalTransform(e, { xPos, 0.05f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
                auto& ccc = e.AddComponent<CharacterControllerComponent>();
                ccc.Settings.EnableInnerBody = false;
                auto& stack = e.AddComponent<ScriptStackComponent>();
                auto& slot = stack.AddScript("ContactRecorder");
                slot.InstantiateScript = []() -> ScriptableEntity* { return new ContactRecorderScript(); };
                slot.DestroyScript = [](ScriptableEntity* p) { delete p; };
                return e;
            };

            auto charA = makeNoInnerHero(charAId, "HeroNoInnerA", -2.0f);
            auto charB = makeNoInnerHero(charBId, "HeroNoInnerB", +2.0f);

            scene->OnRuntimeStart(&physics);

            auto* padRec = dynamic_cast<ContactRecorderScript*>(pad.GetComponent<ScriptStackComponent>().Slots[0].GetInstance());
            auto* recA = dynamic_cast<ContactRecorderScript*>(charA.GetComponent<ScriptStackComponent>().Slots[0].GetInstance());
            auto* recB = dynamic_cast<ContactRecorderScript*>(charB.GetComponent<ScriptStackComponent>().Slots[0].GetInstance());
            PHYS_CHECK(padRec && recA && recB);
            PHYS_CHECK(charA.GetComponent<CharacterControllerComponent>().RuntimeController->GetInnerBodyID().IsInvalid());
            PHYS_CHECK(charB.GetComponent<CharacterControllerComponent>().RuntimeController->GetInnerBodyID().IsInvalid());

            for (int i = 0; i < 6; ++i) {
                scene->ExecuteFixedTick(Timestep(dt), &physics);
            }

            auto containsUUID = [](const std::vector<uint64_t>& list, UUID target) {
                return std::find(list.begin(), list.end(), static_cast<uint64_t>(target)) != list.end();
            };

            // Both distinct characters entered contact with the shared floor pad and received Stay events
            PHYS_CHECK(containsUUID(recA->CollisionEnters, sharedPadID) && !recA->CollisionStays.empty());
            PHYS_CHECK(containsUUID(recB->CollisionEnters, sharedPadID) && !recB->CollisionStays.empty());
            PHYS_CHECK(containsUUID(padRec->CollisionEnters, charAId));
            PHYS_CHECK(containsUUID(padRec->CollisionEnters, charBId));

            // Disable HeroA only -> HeroA receives Exit, HeroB remains in Stay with zero spurious Exit!
            recA->ClearCounts();
            recB->ClearCounts();
            padRec->ClearCounts();
            scene->SetEntityEnabled(charA, false);
            for (int i = 0; i < 3; ++i) {
                scene->ExecuteFixedTick(Timestep(dt), &physics);
            }
            PHYS_CHECK(containsUUID(padRec->CollisionExits, charAId));
            PHYS_CHECK(!containsUUID(padRec->CollisionExits, charBId));
            PHYS_CHECK(recB->CollisionExits.empty() && !recB->CollisionStays.empty());

            scene->OnRuntimeStop(&physics);
            scene->Clear();
        }

        // 2. Crouch & SetCapsuleDimensions headroom checks (blocked under solid ceiling, ignores trigger, resizes back in open)
        {
            PhysicsScene physics;
            physics.CreatePlane(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), 100.0f, 0.6f, 0.0f);

            // Solid low-ceiling tunnel at x in [3, 7], underside at y = 1.45m (< 2.0m standing height, > 1.2m crouched)
            BoxBodyProps ceiling;
            ceiling.Position = { 5.0f, 1.95f, 0.0f };
            ceiling.HalfExtent = { 2.0f, 0.50f, 2.0f };
            ceiling.IsDynamic = false;
            physics.CreateBox(ceiling);

            // Overhead non-solid Trigger in open area at x = 0, underside y = 1.45m (must NOT block CanStandUp)
            BoxBodyProps triggerOver;
            triggerOver.Position = { 0.0f, 1.95f, 0.0f };
            triggerOver.HalfExtent = { 1.0f, 0.50f, 1.0f };
            triggerOver.IsDynamic = false;
            triggerOver.IsSensor = true;
            physics.CreateBox(triggerOver);

            physics.OptimizeBroadPhase();

            CharacterControllerSettings cs;
            cs.HalfHeight = 0.65f;
            cs.Radius = 0.35f; // Total standing height = 2.0m
            CharacterController hero(physics, { 0.0f, 0.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), cs);

            for (int i = 0; i < 5; ++i) {
                physics.Step(dt);
                hero.Update(dt);
            }
            PHYS_CHECK(hero.IsOnGround());
            // Standing underneath triggerOver still allows CanStandUp (triggers ignored)
            PHYS_CHECK(hero.CanStandUp());

            // Crouch down to HalfHeight = 0.25f (total height = 1.2m)
            PHYS_CHECK(hero.SetCapsuleDimensions(0.25f, 0.35f, true));
            PHYS_CHECK(Near(hero.GetSettings().HalfHeight, 0.25f, 1e-4f));
            // Can stand up beneath trigger volume
            PHYS_CHECK(hero.CanStandUp());

            // Move beneath solid 1.45m ceiling at x = 5.0 -> CanStandUp & SetCapsuleDimensions(0.65, 0.35, true) must fail!
            hero.SetPosition({ 5.0f, 0.0f, 0.0f });
            for (int i = 0; i < 4; ++i) {
                physics.Step(dt);
                hero.Update(dt);
            }
            PHYS_CHECK(!hero.CanStandUp());
            PHYS_CHECK(!hero.SetCapsuleDimensions(0.65f, 0.35f, true));
            PHYS_CHECK(Near(hero.GetSettings().HalfHeight, 0.25f, 1e-4f));

            // Walk out into open sky x = -4.0 -> CanStandUp & resize back to standing 0.65m succeeds!
            hero.SetPosition({ -4.0f, 0.0f, 0.0f });
            for (int i = 0; i < 4; ++i) {
                physics.Step(dt);
                hero.Update(dt);
            }
            PHYS_CHECK(hero.CanStandUp());
            PHYS_CHECK(hero.SetCapsuleDimensions(0.65f, 0.35f, true));
            PHYS_CHECK(Near(hero.GetSettings().HalfHeight, 0.65f, 1e-4f));

            // Also test changing radius cleanly without error
            PHYS_CHECK(hero.SetCapsuleDimensions(0.55f, 0.45f, true));
            PHYS_CHECK(Near(hero.GetSettings().Radius, 0.45f, 1e-4f));
        }

        std::cout << "[PASS] TestCharacterResizeHeadroomAnd64BitAttribution" << std::endl;
    }

    void TestContactTelemetryAndSleepingTriggerStayExit() {
        using namespace Kite;
        std::cout << "[RUN] TestContactTelemetryAndSleepingTriggerStayExit..." << std::endl;

        const float dt = 1.0f / 60.0f;

        // 1. RelativeImpactSpeed (m/s) vs NormalImpulse (N*s via EstimateCollisionResponse)
        {
            PhysicsScene physics;
            physics.CreatePlane({ 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, 100.0f, 0.5f, 0.0f);

            BoxBodyProps lightProps;
            lightProps.Position = { -3.0f, 1.0f, 0.0f };
            lightProps.HalfExtent = glm::vec3(0.5f);
            lightProps.IsDynamic = true;
            lightProps.Mass = 2.0f;
            lightProps.Restitution = 0.0f;
            lightProps.UserData = 101;
            const BodyID lightID = physics.CreateBox(lightProps);

            BoxBodyProps heavyProps = lightProps;
            heavyProps.Position = { +3.0f, 1.0f, 0.0f };
            heavyProps.Mass = 20.0f;
            heavyProps.UserData = 202;
            const BodyID heavyID = physics.CreateBox(heavyProps);

            physics.OptimizeBroadPhase();
            physics.SetLinearVelocity(lightID, { 0.0f, -5.0f, 0.0f });
            physics.SetLinearVelocity(heavyID, { 0.0f, -5.0f, 0.0f });

            float lightRelSpeed = 0.0f, lightNormalImp = 0.0f;
            float heavyRelSpeed = 0.0f, heavyNormalImp = 0.0f;
            std::vector<PhysicsContactEvent> events;

            for (int i = 0; i < 30; ++i) {
                physics.Step(dt);
                physics.DrainContactEvents(events);
                for (const auto& ev : events) {
                    if (ev.Type == PhysicsContactEventType::Enter && !ev.IsTrigger) {
                        if (ev.UserDataA == 101 || ev.UserDataB == 101) {
                            lightRelSpeed = std::max(lightRelSpeed, ev.RelativeImpactSpeed);
                            lightNormalImp = std::max(lightNormalImp, ev.NormalImpulse);
                        }
                        if (ev.UserDataA == 202 || ev.UserDataB == 202) {
                            heavyRelSpeed = std::max(heavyRelSpeed, ev.RelativeImpactSpeed);
                            heavyNormalImp = std::max(heavyNormalImp, ev.NormalImpulse);
                        }
                    }
                }
            }

            PHYS_CHECK(Near(lightRelSpeed, heavyRelSpeed, 0.25f) && lightRelSpeed > 4.5f);
            PHYS_CHECK(lightNormalImp > 5.0f && heavyNormalImp > 5.0f * lightNormalImp);
        }

        // 2. Sleeping Dynamic Box inside Trigger stays firing OnTriggerStay every tick,
        //    then fires OnTriggerExit immediately when disabled or destroyed.
        {
            PhysicsScene physics;
            auto scene = std::make_shared<Scene>();

            auto floor = scene->CreateEntity("TriggerFloor");
            scene->SetLocalTransform(floor, { 0.0f, -0.5f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            floor.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(15.0f, 0.5f, 15.0f));
            floor.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

            auto triggerZone = scene->CreateEntity("TriggerZone");
            scene->SetLocalTransform(triggerZone, { 0.0f, 1.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            auto& tzShape = triggerZone.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(3.0f, 1.0f, 3.0f));
            tzShape.IsTrigger = true;
            triggerZone.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);
            {
                auto& stack = triggerZone.AddComponent<ScriptStackComponent>();
                auto& slot = stack.AddScript("ContactRecorder");
                slot.InstantiateScript = []() -> ScriptableEntity* { return new ContactRecorderScript(); };
                slot.DestroyScript = [](ScriptableEntity* p) { delete p; };
            }

            auto makeCrate = [&](const char* name, float xPos) {
                auto c = scene->CreateEntity(name);
                scene->SetLocalTransform(c, { xPos, 0.7f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
                c.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.4f));
                auto& rb = c.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic);
                rb.Mass = 1.0f;
                return c;
            };

            auto crateDisable = makeCrate("SleepCrateDisable", -1.2f);
            auto crateDestroy = makeCrate("SleepCrateDestroy", +1.2f);

            scene->OnRuntimeStart(&physics);

            auto* tzScript = dynamic_cast<ContactRecorderScript*>(
                triggerZone.GetComponent<ScriptStackComponent>().Slots[0].GetInstance());
            PHYS_CHECK(tzScript != nullptr);

            const PhysicsBodyHandle idDisable = crateDisable.GetComponent<RigidBody3D>().RuntimeBodyID;
            const PhysicsBodyHandle idDestroy = crateDestroy.GetComponent<RigidBody3D>().RuntimeBodyID;

            // Step until both dynamic crates rest on the floor inside TriggerZone and enter Jolt sleep
            for (int i = 0; i < 300; ++i) {
                scene->ExecuteFixedTick(Timestep(dt), &physics);
                if (i > 20 && !physics.IsActive(idDisable) && !physics.IsActive(idDestroy)) {
                    break;
                }
            }
            PHYS_CHECK(!physics.IsActive(idDisable) && !physics.IsActive(idDestroy));
            PHYS_CHECK(tzScript->TriggerEnters.size() == 2);
            PHYS_CHECK(tzScript->TriggerExits.empty());

            // Step 30 more ticks while BOTH crates are completely asleep -> must deliver Stay every tick (2 * 30 = 60)
            tzScript->ClearCounts();
            for (int i = 0; i < 30; ++i) {
                scene->ExecuteFixedTick(Timestep(dt), &physics);
                PHYS_CHECK(!physics.IsActive(idDisable) && !physics.IsActive(idDestroy));
            }
            PHYS_CHECK(tzScript->TriggerStays.size() == 60);
            PHYS_CHECK(tzScript->TriggerExits.empty());

            // Immediate Exit on disable
            const UUID disableUUID = crateDisable.GetUUID();
            const UUID destroyUUID = crateDestroy.GetUUID();
            tzScript->ClearCounts();
            scene->SetEntityEnabled(crateDisable, false);
            scene->ExecuteFixedTick(Timestep(dt), &physics);
            PHYS_CHECK(tzScript->TriggerExits.size() == 1 && tzScript->TriggerExits[0] == static_cast<uint64_t>(disableUUID));
            PHYS_CHECK(tzScript->TriggerStays.size() == 1 && tzScript->TriggerStays[0] == static_cast<uint64_t>(destroyUUID));

            // Immediate Exit on destroy (EnTT entity already removed -> safe null Entity delivered immediately once)
            tzScript->ClearCounts();
            scene->DestroyEntity(crateDestroy);
            scene->ExecuteFixedTick(Timestep(dt), &physics);
            PHYS_CHECK(tzScript->TriggerExits.size() == 1 && tzScript->TriggerExits[0] == 0ull);
            PHYS_CHECK(tzScript->TriggerStays.empty());

            scene->OnRuntimeStop(&physics);
            scene->Clear();
        }

        std::cout << "[PASS] TestContactTelemetryAndSleepingTriggerStayExit" << std::endl;
    }

    class DetailRecorderScript final : public Kite::ScriptableEntity {
    public:
        bool SawNonNullDetailOutsideCallback = false;
        bool SawNullDetailInEnter = false;
        bool SawTriggerDetail = false;
        uint32_t EnterCount = 0;
        uint32_t TriggerEnterCount = 0;
        float MaxEnterNormalImpulse = 0.0f;
        float MaxEnterRelSpeed = 0.0f;
        uint64_t LastEnterOtherUUID = 0;
        uint32_t LastEnterSubShape = 0;
        uint32_t LastSurfaceTagId = 0;
        uint32_t LastSelfSurfaceTagId = 0;
        uint32_t LastTriggerSurfaceTagId = 0;

        void CheckOutside() {
            if (GetActiveCollisionDetail() != nullptr) {
                SawNonNullDetailOutsideCallback = true;
            }
        }

        void OnFixedUpdate(Kite::Timestep) override { CheckOutside(); }
        void OnUpdate(Kite::Timestep) override { CheckOutside(); }

        void OnCollisionEnter(const Kite::CollisionInfo& info) override {
            ++EnterCount;
            if (info.OtherEntity) {
                LastEnterOtherUUID = static_cast<uint64_t>(info.OtherEntity.GetUUID());
            }
            const Kite::CollisionDetail* detail = GetActiveCollisionDetail();
            if (!detail) {
                SawNullDetailInEnter = true;
                return;
            }
            if (!detail->IsTrigger && detail->OtherEntity == info.OtherEntity) {
                MaxEnterNormalImpulse = std::max(MaxEnterNormalImpulse, detail->NormalImpulse);
                MaxEnterRelSpeed = std::max(MaxEnterRelSpeed, detail->RelativeImpactSpeed);
                LastEnterSubShape = detail->SubShapeIndex;
                LastSurfaceTagId = detail->SurfaceTagId;
                LastSelfSurfaceTagId = detail->SelfSurfaceTagId;
            }
        }

        void OnTriggerEnter(Kite::Entity other) override {
            ++TriggerEnterCount;
            const Kite::CollisionDetail* detail = GetActiveCollisionDetail();
            if (!detail) {
                SawNullDetailInEnter = true;
                return;
            }
            if (detail->IsTrigger && detail->OtherEntity == other) {
                SawTriggerDetail = true;
                LastTriggerSurfaceTagId = detail->SurfaceTagId;
            }
        }
    };

    void TestContactFilterOneWayDedupAndABIDetail() {
        using namespace Kite;
        std::cout << "[RUN] TestContactFilterOneWayDedupAndABIDetail..." << std::endl;

        // 1. Compile-time ABI v5, CollisionInfo size, and ScriptableEntity layout/vtable parity checks
        struct CollisionInfoExpectedLayout {
            Entity OtherEntity;
            glm::vec3 ContactPoint{ 0.0f };
            glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
            float Impulse = 0.0f;
        };
        struct ScriptableEntityExpectedLayout {
            virtual ~ScriptableEntityExpectedLayout() = default;
            Entity m_Entity;
            UUID m_SlotID{ 0 };
        };
        static_assert(KITE_SCRIPT_ABI_VERSION == 5,
            "M27-B3.2 must preserve KITE_SCRIPT_ABI_VERSION == 5");
        static_assert(sizeof(CollisionInfo) == sizeof(CollisionInfoExpectedLayout),
            "M27-B3.2 must keep sizeof(CollisionInfo) unchanged for ABI v5");
        static_assert(sizeof(ScriptableEntity) == sizeof(ScriptableEntityExpectedLayout),
            "M27-B3.2 must add zero fields/vptrs to ScriptableEntity for ABI v5");
        static_assert(!std::is_polymorphic_v<CollisionInfo>,
            "CollisionInfo must remain non-polymorphic for ABI v5");

        const float dt = 1.0f / 60.0f;

        // 2. One-way platform ContactValidateCallback: passes upward movers, blocks downward landing
        {
            PhysicsScene physics;
            auto scene = std::make_shared<Scene>();

            const UUID platformUUID(0x1111000000000001ULL);
            auto platform = scene->CreateEntityWithUUID(platformUUID, "OneWayPlatform");
            scene->SetLocalTransform(platform, { 0.0f, 2.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            platform.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(6.0f, 0.25f, 4.0f));
            platform.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

            auto attachRecorder = [&](Entity e) {
                auto& stack = e.AddComponent<ScriptStackComponent>();
                auto& slot = stack.AddScript("DetailRecorder");
                slot.InstantiateScript = []() -> ScriptableEntity* { return new DetailRecorderScript(); };
                slot.DestroyScript = [](ScriptableEntity* p) { delete p; };
            };

            auto upBall = scene->CreateEntity("UpwardBall");
            scene->SetLocalTransform(upBall, { -2.0f, 0.5f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            upBall.AddComponent<CollisionShape3D>(CollisionShapeType::Sphere, glm::vec3(0.4f));
            upBall.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic).Mass = 1.0f;
            attachRecorder(upBall);

            auto downBall = scene->CreateEntity("DownwardBall");
            scene->SetLocalTransform(downBall, { +2.0f, 3.6f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            downBall.AddComponent<CollisionShape3D>(CollisionShapeType::Sphere, glm::vec3(0.4f));
            downBall.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic).Mass = 1.0f;
            attachRecorder(downBall);

            auto sensorZone = scene->CreateEntity("DetailSensorZone");
            scene->SetLocalTransform(sensorZone, { +2.0f, 2.8f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            auto& tzShape = sensorZone.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(1.2f, 0.6f, 1.2f));
            tzShape.IsTrigger = true;
            sensorZone.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

            physics.SetContactValidateCallback([platformUUID](const PhysicsContactValidateQuery& q) -> JPH::ValidateResult {
                const bool aIsPlatform = (q.UserDataA == static_cast<uint64_t>(platformUUID));
                const bool bIsPlatform = (q.UserDataB == static_cast<uint64_t>(platformUUID));
                if (!aIsPlatform && !bIsPlatform) {
                    return JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
                }
                const glm::vec3 moverVel = aIsPlatform ? q.LinearVelocityB : q.LinearVelocityA;
                const glm::vec3 normalToMover = aIsPlatform ? -q.SeparationNormalForA : q.SeparationNormalForA;
                if (moverVel.y > 0.0f || normalToMover.y < 0.5f) {
                    return JPH::ValidateResult::RejectAllContactsForThisBodyPair;
                }
                return JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
            });

            // Direct ValidateContact helper sanity check
            PhysicsContactValidateQuery upProbe;
            upProbe.UserDataA = 42ull;
            upProbe.UserDataB = static_cast<uint64_t>(platformUUID);
            upProbe.LinearVelocityA = { 0.0f, 5.0f, 0.0f };
            upProbe.SeparationNormalForA = { 0.0f, -1.0f, 0.0f };
            PHYS_CHECK(physics.ValidateContact(upProbe) == JPH::ValidateResult::RejectAllContactsForThisBodyPair);

            PhysicsContactValidateQuery downProbe = upProbe;
            downProbe.LinearVelocityA = { 0.0f, -4.0f, 0.0f };
            downProbe.SeparationNormalForA = { 0.0f, +1.0f, 0.0f };
            PHYS_CHECK(physics.ValidateContact(downProbe) == JPH::ValidateResult::AcceptAllContactsForThisBodyPair);

            scene->OnRuntimeStart(&physics);

            auto* upScript = dynamic_cast<DetailRecorderScript*>(
                upBall.GetComponent<ScriptStackComponent>().Slots[0].GetInstance());
            auto* downScript = dynamic_cast<DetailRecorderScript*>(
                downBall.GetComponent<ScriptStackComponent>().Slots[0].GetInstance());
            PHYS_CHECK(upScript != nullptr && downScript != nullptr);
            PHYS_CHECK(upScript->GetActiveCollisionDetail() == nullptr);
            PHYS_CHECK(downScript->GetActiveCollisionDetail() == nullptr);

            const PhysicsBodyHandle upBodyID = upBall.GetComponent<RigidBody3D>().RuntimeBodyID;
            const PhysicsBodyHandle downBodyID = downBall.GetComponent<RigidBody3D>().RuntimeBodyID;
            physics.SetLinearVelocity(upBodyID, { 0.0f, 14.0f, 0.0f });
            physics.SetLinearVelocity(downBodyID, { 0.0f, -4.0f, 0.0f });

            // Step 24 ticks (~0.40s): upBall passes cleanly upward past y=3.0 without hitting platform,
            // while downBall enters DetailSensorZone and lands solidly on top of platform (~y=2.65).
            for (int i = 0; i < 36; ++i) {
                scene->ExecuteFixedTick(Timestep(dt), &physics);
                if (i == 22) {
                    const float upY = physics.GetBodyPosition(upBodyID).y;
                    PHYS_CHECK(upY > 3.1f);
                }
            }

            PHYS_CHECK(upScript->EnterCount == 0);
            const float downY = physics.GetBodyPosition(downBodyID).y;
            PHYS_CHECK(downY > 2.45f && downY < 2.85f);

            PHYS_CHECK(downScript->EnterCount >= 1);
            PHYS_CHECK(downScript->LastEnterOtherUUID == static_cast<uint64_t>(platformUUID));
            PHYS_CHECK(!downScript->SawNullDetailInEnter);
            PHYS_CHECK(!downScript->SawNonNullDetailOutsideCallback);
            PHYS_CHECK(downScript->MaxEnterNormalImpulse > 0.5f);
            PHYS_CHECK(downScript->MaxEnterRelSpeed > 1.0f);
            PHYS_CHECK(downScript->TriggerEnterCount >= 1);
            PHYS_CHECK(downScript->SawTriggerDetail);
            PHYS_CHECK(downScript->GetActiveCollisionDetail() == nullptr);
            PHYS_CHECK(scene->GetActiveCollisionDetail() == nullptr);

            physics.ClearContactValidateCallback();
            scene->OnRuntimeStop(&physics);
            scene->Clear();
        }

        // 3. Exact ContactDispatchKey deduplication: pairs colliding under legacy 64-bit XOR hash both dispatch
        {
            auto modInvOdd64 = [](uint64_t a) -> uint64_t {
                uint64_t x = a;
                for (int i = 0; i < 6; ++i) x *= 2ull - a * x;
                return x;
            };
            constexpr uint64_t C1 = 11400714819323198485ull;
            constexpr uint64_t C2 = 14029467366897019727ull;
            const uint64_t low1 = 101ull;
            const uint64_t high1 = 202ull;
            const uint64_t legacyHash = (low1 * C1) ^ (high1 * C2);
            const uint64_t low2 = 303ull;
            const uint64_t high2 = (legacyHash ^ (low2 * C1)) * modInvOdd64(C2);
            PHYS_CHECK(((low1 * C1) ^ (high1 * C2)) == ((low2 * C1) ^ (high2 * C2)));
            PHYS_CHECK(low1 < high1 && low2 < high2);
            PHYS_CHECK(high2 != low1 && high2 != high1 && high2 != low2);

            const ContactDispatchKey k1{ low1, high1, static_cast<u8>(PhysicsContactEventType::Enter), 0 };
            const ContactDispatchKey k2{ low2, high2, static_cast<u8>(PhysicsContactEventType::Enter), 0 };
            PHYS_CHECK(!(k1 == k2));

            PhysicsScene physics;
            auto scene = std::make_shared<Scene>();

            auto makeFloorAndDropper = [&](uint64_t floorId, uint64_t dropId, float xOffset) {
                auto floorEnt = scene->CreateEntityWithUUID(UUID(floorId), "DedupFloor");
                scene->SetLocalTransform(floorEnt, { xOffset, 0.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
                floorEnt.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(2.0f, 0.5f, 2.0f));
                floorEnt.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);
                auto& stack = floorEnt.AddComponent<ScriptStackComponent>();
                auto& slot = stack.AddScript("DetailRecorder");
                slot.InstantiateScript = []() -> ScriptableEntity* { return new DetailRecorderScript(); };
                slot.DestroyScript = [](ScriptableEntity* p) { delete p; };

                auto dropEnt = scene->CreateEntityWithUUID(UUID(dropId), "DedupDrop");
                scene->SetLocalTransform(dropEnt, { xOffset, 1.4f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
                dropEnt.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.4f));
                dropEnt.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic).Mass = 1.0f;
                return floorEnt;
            };

            auto floor1 = makeFloorAndDropper(low1, high1, -8.0f);
            auto floor2 = makeFloorAndDropper(low2, high2, +8.0f);

            scene->OnRuntimeStart(&physics);
            auto* f1Script = dynamic_cast<DetailRecorderScript*>(
                floor1.GetComponent<ScriptStackComponent>().Slots[0].GetInstance());
            auto* f2Script = dynamic_cast<DetailRecorderScript*>(
                floor2.GetComponent<ScriptStackComponent>().Slots[0].GetInstance());
            PHYS_CHECK(f1Script != nullptr && f2Script != nullptr);

            for (int i = 0; i < 45; ++i) {
                scene->ExecuteFixedTick(Timestep(dt), &physics);
                if (f1Script->EnterCount > 0 && f2Script->EnterCount > 0) break;
            }

            // Both pairs collide in the same tick; legacy XOR hash dropped one of them
            PHYS_CHECK(f1Script->EnterCount >= 1 && f1Script->LastEnterOtherUUID == high1);
            PHYS_CHECK(f2Script->EnterCount >= 1 && f2Script->LastEnterOtherUUID == high2);

            scene->OnRuntimeStop(&physics);
            scene->Clear();
        }

        std::cout << "[PASS] TestContactFilterOneWayDedupAndABIDetail" << std::endl;
    }

    void TestJoltFreeHandlesAndBoundary() {
        using namespace Kite;
        std::cout << "[RUN] TestJoltFreeHandlesAndBoundary..." << std::endl;

        // 1. Verify PhysicsBodyHandle/ShapeHandle/ConstraintHandle ABI & hash parity
        static_assert(sizeof(PhysicsBodyHandle) == sizeof(JPH::BodyID), "Handle size mismatch");
        PhysicsBodyHandle invalidHandle;
        PHYS_CHECK(!invalidHandle.IsValid() && invalidHandle.IsInvalid());
        PHYS_CHECK(invalidHandle.GetIndexAndSequenceNumber() == JPH::BodyID::cInvalidBodyID);

        const PhysicsShapeHandle sInvalid;
        const PhysicsShapeHandle sValid{ 3u, 7u };
        PHYS_CHECK(!sInvalid.IsValid() && sValid.IsValid() && sInvalid != sValid);

        const PhysicsConstraintHandle cInvalid;
        const PhysicsConstraintHandle cValid{ 1u, 2u };
        PHYS_CHECK(!cInvalid.IsValid() && cValid.IsValid() && cInvalid != cValid);

        PhysicsScene physics;
        const JPH::BodyID rawJolt = physics.CreateBox(glm::vec3(0.0f, 3.0f, 0.0f), glm::vec3(0.5f), true, 0.72f, 0.34f, 2.0f);
        const PhysicsBodyHandle h = FromJoltBodyID(rawJolt);
        PHYS_CHECK(h.IsValid() && !h.IsInvalid());
        PHYS_CHECK(ToJoltBodyID(h) == rawJolt);
        PHYS_CHECK(std::hash<PhysicsBodyHandle>{}(h) == std::hash<uint32_t>{}(h.Raw));

        // 2. Verify Jolt-free PhysicsScene property helpers + Scene::FindEntityByBodyID(PhysicsBodyHandle)
        PHYS_CHECK(physics.IsBodyDynamic(h));
        PHYS_CHECK(Near(physics.GetBodyFriction(h), 0.72f, 1e-4f));
        PHYS_CHECK(Near(physics.GetBodyRestitution(h), 0.34f, 1e-4f));
        PHYS_CHECK(physics.SetBodyMotionType(h, false, false, false));
        PHYS_CHECK(!physics.IsBodyDynamic(h));
        PHYS_CHECK(physics.SetBodyMotionType(h, true, false, true));
        PHYS_CHECK(physics.IsBodyDynamic(h));

        auto scene = std::make_shared<Scene>();
        auto ent = scene->CreateEntity("HandleRoundTrip");
        ent.AddComponent<RigidBody3D>(h, true);
        ScenePhysicsBridge::SetRuntimeBody(*scene, static_cast<entt::entity>(ent), h);
        PHYS_CHECK(scene->FindEntityByBodyID(h) == ent);
        PHYS_CHECK(scene->FindEntityByBodyID(rawJolt) == ent);
        scene->DestroyEntity(ent, &physics);
        PHYS_CHECK(!scene->FindEntityByBodyID(h));

        // 3. Verify JoltSystem & BodyInterface interop helpers
        PHYS_CHECK(&GetJoltSystem(physics) == &physics.GetSystem());
        PHYS_CHECK(&GetJoltBodyInterface(physics) == &physics.GetBodyInterface());

        std::cout << "[PASS] TestJoltFreeHandlesAndBoundary" << std::endl;
    }

    void TestUnifiedCreateBodyShapeCacheBatchPosesAndPool() {
        using namespace Kite;
        std::cout << "[RUN] TestUnifiedCreateBodyShapeCacheBatchPosesAndPool..." << std::endl;

        // 1. 1,000 identical boxes share 1 cached JPH::ShapeRefC (CacheHits == 999, CacheMisses == 1)
        {
            PhysicsScene physics;
            physics.GetShapeCache().ResetTelemetry();

            BodyDesc boxDesc;
            boxDesc.Shape.Kind = PhysicsShapeKind::Box;
            boxDesc.Shape.HalfExtent = { 0.5f, 0.5f, 0.5f };
            boxDesc.IsDynamic = true;
            boxDesc.Mass = 1.0f;
            boxDesc.StartInSimulation = false;

            std::vector<PhysicsBodyHandle> handles;
            handles.reserve(1000);
            for (int i = 0; i < 1000; ++i) {
                boxDesc.Position = { static_cast<float>(i % 50) * 2.0f, 5.0f + static_cast<float>(i / 50) * 2.0f, 0.0f };
                const PhysicsBodyHandle h = physics.CreateBody(boxDesc);
                PHYS_CHECK(h.IsValid());
                handles.push_back(h);
            }

            const PhysicsShapeCacheStats stats1000 = physics.GetShapeCacheStats();
            PHYS_CHECK(stats1000.CacheMisses == 1);
            PHYS_CHECK(stats1000.CacheHits == 999);
            PHYS_CHECK(stats1000.EntryCount == 1);

            const JPH::Shape* shape0 = nullptr;
            const JPH::Shape* shape999 = nullptr;
            {
                JPH::BodyLockRead l0(physics.GetSystem().GetBodyLockInterface(), ToJoltBodyID(handles.front()));
                PHYS_CHECK(l0.Succeeded());
                shape0 = l0.GetBody().GetShape();
            }
            {
                JPH::BodyLockRead l999(physics.GetSystem().GetBodyLockInterface(), ToJoltBodyID(handles.back()));
                PHYS_CHECK(l999.Succeeded());
                shape999 = l999.GetBody().GetShape();
            }
            PHYS_CHECK(shape0 != nullptr && shape0 == shape999);

            // Legacy CreateBox with identical half-extents must also hit the shared cache entry.
            const JPH::BodyID legacyBox = physics.CreateBox({ 0.0f, 30.0f, 0.0f }, { 0.5f, 0.5f, 0.5f }, false);
            PHYS_CHECK(!legacyBox.IsInvalid());
            PHYS_CHECK(physics.GetShapeCacheStats().CacheHits == 1000);
            PHYS_CHECK(physics.GetShapeCacheStats().CacheMisses == 1);

            // Quaternion double-cover (-q == +q) must share the same cached RotatedTranslatedShape.
            BodyDesc rotDesc = boxDesc;
            rotDesc.Shape.Offset = { 0.25f, 0.0f, 0.0f };
            rotDesc.Shape.Rotation = glm::angleAxis(glm::radians(35.0f), glm::normalize(glm::vec3(0.0f, 1.0f, 1.0f)));
            const PhysicsBodyHandle rPos = physics.CreateBody(rotDesc);
            rotDesc.Shape.Rotation = -rotDesc.Shape.Rotation;
            const PhysicsBodyHandle rNeg = physics.CreateBody(rotDesc);
            PHYS_CHECK(rPos.IsValid() && rNeg.IsValid());
            PHYS_CHECK(physics.GetShapeCacheStats().EntryCount == 2);
            PHYS_CHECK(physics.GetShapeCacheStats().CacheHits == 1001);
        }

        // 2. Eviction policy evicts unreferenced (RefCount == 1) cached shapes above MaxCachedShapes
        {
            PhysicsScene physics;
            physics.GetShapeCache().SetMaxCachedShapes(3);
            for (int i = 0; i < 6; ++i) {
                BodyDesc d;
                d.Shape.Kind = PhysicsShapeKind::Sphere;
                d.Shape.Radius = 0.5f + 0.2f * static_cast<float>(i);
                d.IsDynamic = false;
                const PhysicsBodyHandle h = physics.CreateBody(d);
                PHYS_CHECK(h.IsValid());
                // Destroy the first bodies so their shape RefCount drops to 1 and can be evicted cleanly
                if (i < 4) {
                    physics.DestroyBody(h);
                }
            }
            const auto st = physics.GetShapeCacheStats();
            PHYS_CHECK(st.Evictions >= 2);
            PHYS_CHECK(st.EntryCount <= 3);
        }

        // 3. BatchReadBodyPoses & SynchronizeTransforms parity (including NoLock owner-thread check & JobSystem pool)
        {
            PhysicsSettings pSettings;
            pSettings.MaxBodies = 2048;
            PhysicsScene physics(pSettings);
            auto scene = std::make_shared<Scene>();

            auto floor = scene->CreateEntity("BatchFloor");
            scene->SetLocalTransform(floor, { 0.0f, -0.5f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            floor.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(20.0f, 0.5f, 20.0f));
            floor.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

            std::vector<Entity> dynEntities;
            for (int i = 0; i < 16; ++i) {
                auto e = scene->CreateEntity("BatchBox_" + std::to_string(i));
                scene->SetLocalTransform(e, { static_cast<float>(i - 8) * 1.5f, 5.0f, 0.0f },
                    glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
                e.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.4f));
                e.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic).Mass = 1.0f;
                dynEntities.push_back(e);
            }

            scene->OnRuntimeStart(&physics);
            // All 16 identical boxes in the scene share one cached Box shape!
            PHYS_CHECK(physics.GetShapeCacheStats().EntryCount <= 2);
            PHYS_CHECK(physics.GetShapeCacheStats().CacheHits >= 15);

            for (int step = 0; step < 15; ++step) {
                scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
            }

            std::vector<PhysicsBodyHandle> handles;
            handles.reserve(dynEntities.size() + 1);
            for (const Entity& e : dynEntities) {
                handles.push_back(e.GetComponent<RigidBody3D>().RuntimeBodyID);
            }
            handles.push_back(PhysicsBodyHandle{}); // invalid sentinel

            std::vector<BodyPoseResult> batchPoses(handles.size());
            PHYS_CHECK(physics.BatchReadBodyPoses(handles, batchPoses));
            for (size_t i = 0; i < dynEntities.size(); ++i) {
                PHYS_CHECK(batchPoses[i].Valid);
                PHYS_CHECK(NearVec3(batchPoses[i].Position, dynEntities[i].GetComponent<TransformComponent>().Translation, 1e-4f));
                PHYS_CHECK(batchPoses[i].Position.y < 4.9f);
            }
            PHYS_CHECK(!batchPoses.back().Valid);

            // Verify JobSystemEnkiTS pool drained cleanly without leaking or excessive allocations
            PHYS_CHECK(physics.GetJobSystem()->WaitForLiveTasks(std::chrono::milliseconds(1000)));
            PHYS_CHECK(physics.GetJobSystem()->GetLiveTaskCount() == 0);
            PHYS_CHECK(physics.GetJobSystem()->GetAllocatedHighWaterMark() >= 1);

            scene->OnRuntimeStop(&physics);
            scene->Clear();
        }

        std::cout << "[PASS] TestUnifiedCreateBodyShapeCacheBatchPosesAndPool" << std::endl;
    }

    void TestPhysicsMaterialCombineModesAndSurfaceTags() {
        std::cout << "[RUN] TestPhysicsMaterialCombineModesAndSurfaceTags..." << std::endl;
        using namespace Kite;

        // 1. SurfaceTagRegistry canonical normalization & deterministic FNV-1a IDs
        auto& reg = SurfaceTagRegistry::Get();
        reg.Clear();
        PHYS_CHECK(reg.Register("") == 0u);
        PHYS_CHECK(reg.Register("Default") == 0u);
        PHYS_CHECK(reg.Register("  default  ") == 0u);
        PHYS_CHECK(reg.Resolve(0u) == "Default");

        const u32 iceId = reg.Register("Ice");
        const u32 iceLowerId = reg.Register("  ice  ");
        const u32 rubberId = reg.Register("BouncyRubber");
        const u32 asphaltId = reg.Register("Asphalt");
        PHYS_CHECK(iceId != 0u);
        PHYS_CHECK(iceId == iceLowerId);
        PHYS_CHECK(rubberId != 0u && rubberId != iceId);
        PHYS_CHECK(asphaltId != 0u && asphaltId != iceId && asphaltId != rubberId);
        PHYS_CHECK(reg.Resolve(iceId) == "Ice");
        PHYS_CHECK(reg.Resolve(rubberId) == "BouncyRubber");
        PHYS_CHECK(reg.Contains("Asphalt"));

        // 2. Combine mode precedence: Max > Multiply > Min > Average
        constexpr float a = 0.2f;
        constexpr float b = 0.8f;
        PHYS_CHECK(Near(PhysicsMaterial::CombineValues(a, b, PhysicsCombineMode::Average, PhysicsCombineMode::Average), 0.5f, 1e-5f));
        PHYS_CHECK(Near(PhysicsMaterial::CombineValues(a, b, PhysicsCombineMode::Min, PhysicsCombineMode::Average), 0.2f, 1e-5f));
        PHYS_CHECK(Near(PhysicsMaterial::CombineValues(a, b, PhysicsCombineMode::Multiply, PhysicsCombineMode::Min), 0.16f, 1e-5f));
        PHYS_CHECK(Near(PhysicsMaterial::CombineValues(a, b, PhysicsCombineMode::Max, PhysicsCombineMode::Multiply), 0.8f, 1e-5f));
        PHYS_CHECK(Near(PhysicsMaterial::CombineValues(a, b, PhysicsCombineMode::Min, PhysicsCombineMode::Max), 0.8f, 1e-5f));

        // 3. KiteJoltMaterial RTTI & binary stream serialization round-trip
        {
            PhysicsMaterial srcMat;
            srcMat.Name = "AlloyPlate";
            srcMat.Friction = 0.42f;
            srcMat.Restitution = 0.65f;
            srcMat.Density = 7800.0f;
            srcMat.SurfaceTag = "Alloy";
            srcMat.FrictionCombine = PhysicsCombineMode::Multiply;
            srcMat.RestitutionCombine = PhysicsCombineMode::Min;
            auto matRef = KiteJoltMaterial::CreateFrom(srcMat, 0xCAFEBABE1234ULL);
            PHYS_CHECK(matRef != nullptr);

            std::stringstream ss(std::ios::in | std::ios::out | std::ios::binary);
            {
                JPH::StreamOutWrapper outStream(ss);
                matRef->SaveBinaryState(outStream);
                PHYS_CHECK(!outStream.IsFailed());
            }
            ss.seekg(0);
            JPH::StreamInWrapper inStream(ss);
            auto restored = JPH::PhysicsMaterial::sRestoreFromBinaryState(inStream);
            PHYS_CHECK(!restored.HasError());
            const auto* kiteRestored = JPH::DynamicCast<KiteJoltMaterial>(restored.Get().GetPtr());
            PHYS_CHECK(kiteRestored != nullptr);
            if (kiteRestored) {
                PHYS_CHECK(kiteRestored->GetAssetID() == 0xCAFEBABE1234ULL);
                PHYS_CHECK(kiteRestored->GetSurfaceTag() == "Alloy");
                PHYS_CHECK(kiteRestored->GetSurfaceTagId() == reg.Find("Alloy"));
                PHYS_CHECK(Near(kiteRestored->GetFriction(), 0.42f, 1e-5f));
                PHYS_CHECK(Near(kiteRestored->GetRestitution(), 0.65f, 1e-5f));
                PHYS_CHECK(Near(kiteRestored->GetDensity(), 7800.0f, 1e-2f));
                PHYS_CHECK(kiteRestored->GetFrictionCombine() == PhysicsCombineMode::Multiply);
                PHYS_CHECK(kiteRestored->GetRestitutionCombine() == PhysicsCombineMode::Min);
            }
        }

        // 4. Solver verification: Min vs Max friction and restitution combine modes
        {
            PhysicsSettings settings;
            settings.Gravity = glm::vec3(0.0f, -9.81f, 0.0f);
            PhysicsScene physics(settings);

            std::vector<PhysicsContactEvent> observedContacts;
            std::vector<PhysicsContactEvent> stepEvents;

            // Floor A (FrictionCombine::Min: friction=0.05, RestitutionCombine::Average: restitution=0.0, tag="Ice")
            PhysicsMaterial iceFloorMat;
            iceFloorMat.Name = "IceFloor";
            iceFloorMat.Friction = 0.05f;
            iceFloorMat.Restitution = 0.0f;
            iceFloorMat.SurfaceTag = "Ice";
            iceFloorMat.FrictionCombine = PhysicsCombineMode::Min;
            iceFloorMat.RestitutionCombine = PhysicsCombineMode::Average;

            // Floor B (FrictionCombine::Max: friction=0.95, RestitutionCombine::Max: restitution=0.0, tag="Asphalt")
            PhysicsMaterial asphaltFloorMat;
            asphaltFloorMat.Name = "AsphaltFloor";
            asphaltFloorMat.Friction = 0.95f;
            asphaltFloorMat.Restitution = 0.0f;
            asphaltFloorMat.SurfaceTag = "Asphalt";
            asphaltFloorMat.FrictionCombine = PhysicsCombineMode::Max;
            asphaltFloorMat.RestitutionCombine = PhysicsCombineMode::Max;

            // Dynamic Slider A & B: identical slider material (friction=0.90, Average combine)
            PhysicsMaterial sliderMat;
            sliderMat.Name = "RubberSlider";
            sliderMat.Friction = 0.90f;
            sliderMat.Restitution = 0.85f;
            sliderMat.SurfaceTag = "BouncyRubber";
            sliderMat.FrictionCombine = PhysicsCombineMode::Average;
            sliderMat.RestitutionCombine = PhysicsCombineMode::Min;

            auto makeFloor = [&](const glm::vec3& pos, const PhysicsMaterial& mat) {
                BodyDesc bd;
                bd.Shape.Kind = PhysicsShapeKind::Box;
                bd.Shape.HalfExtent = glm::vec3(40.0f, 0.5f, 5.0f);
                bd.Position = pos;
                bd.IsDynamic = false;
                bd.ApplyMaterial(mat);
                return physics.CreateBody(bd);
            };
            makeFloor(glm::vec3(0.0f, -0.5f, 0.0f), iceFloorMat);
            makeFloor(glm::vec3(0.0f, -0.5f, 20.0f), asphaltFloorMat);

            auto makeSlider = [&](const glm::vec3& pos) {
                BodyDesc bd;
                bd.Shape.Kind = PhysicsShapeKind::Box;
                bd.Shape.HalfExtent = glm::vec3(0.5f, 0.5f, 0.5f);
                bd.Position = pos;
                bd.IsDynamic = true;
                bd.Mass = 5.0f;
                bd.AllowSleeping = false;
                bd.LinearDamping = 0.0f;
                bd.AngularDamping = 0.0f;
                bd.ApplyMaterial(sliderMat);
                PhysicsBodyHandle h = physics.CreateBody(bd);
                physics.SetLinearVelocity(h, glm::vec3(8.0f, -0.2f, 0.0f));
                return h;
            };
            const PhysicsBodyHandle minFrictionBox = makeSlider(glm::vec3(0.0f, 0.505f, 0.0f));
            const PhysicsBodyHandle maxFrictionBox = makeSlider(glm::vec3(0.0f, 0.505f, 20.0f));

            // Restitution test balls (Restitution=0.85, RestitutionCombine::Min) dropped from y=3.0:
            // Ball 1 onto Ice (RestitutionCombine::Average -> Min beats Average -> min(0.85, 0.0) = 0.0, no bounce)
            // Ball 2 onto Asphalt (RestitutionCombine::Max -> Max beats Min -> max(0.85, 0.0) = 0.85, high bounce)
            auto makeBouncer = [&](const glm::vec3& pos) {
                BodyDesc bd;
                bd.Shape.Kind = PhysicsShapeKind::Sphere;
                bd.Shape.Radius = 0.4f;
                bd.Position = pos;
                bd.IsDynamic = true;
                bd.Mass = 1.0f;
                bd.AllowSleeping = false;
                bd.LinearDamping = 0.0f;
                bd.ApplyMaterial(sliderMat);
                return physics.CreateBody(bd);
            };
            const PhysicsBodyHandle bounceMinBall = makeBouncer(glm::vec3(-10.0f, 3.0f, 0.0f));
            const PhysicsBodyHandle bounceMaxBall = makeBouncer(glm::vec3(-10.0f, 3.0f, 20.0f));

            // Verify ShapeCache kept separate entries for distinct materials & cached matching slider/bouncer shapes
            PHYS_CHECK(physics.GetShapeCacheStats().EntryCount == 4);

            float maxPeakAfterBounce = 0.0f;
            float minPeakAfterBounce = 0.0f;
            bool maxBouncedUp = false;
            bool minBouncedUp = false;
            for (int step = 0; step < 110; ++step) {
                physics.Step(Timestep(1.0f / 60.0f), 1);
                stepEvents.clear();
                physics.DrainContactEvents(stepEvents);
                observedContacts.insert(observedContacts.end(), stepEvents.begin(), stepEvents.end());
                if (step >= 35) {
                    const float yMax = physics.GetBodyPosition(bounceMaxBall).y;
                    const float yMin = physics.GetBodyPosition(bounceMinBall).y;
                    if (physics.GetLinearVelocity(bounceMaxBall).y > 0.5f) {
                        maxBouncedUp = true;
                        maxPeakAfterBounce = std::max(maxPeakAfterBounce, yMax);
                    }
                    if (physics.GetLinearVelocity(bounceMinBall).y > 0.5f) {
                        minBouncedUp = true;
                        minPeakAfterBounce = std::max(minPeakAfterBounce, yMin);
                    }
                }
            }

            const float minDist = physics.GetBodyPosition(minFrictionBox).x;
            const float maxDist = physics.GetBodyPosition(maxFrictionBox).x;
            PHYS_CHECK(minDist > maxDist + 2.5f);
            PHYS_CHECK(maxBouncedUp);
            PHYS_CHECK(!minBouncedUp || maxPeakAfterBounce > minPeakAfterBounce + 1.0f);

            bool sawIceTag = false;
            bool sawAsphaltTag = false;
            bool sawRubberTag = false;
            for (const auto& ev : observedContacts) {
                if (ev.SurfaceTagA == iceId || ev.SurfaceTagB == iceId) sawIceTag = true;
                if (ev.SurfaceTagA == asphaltId || ev.SurfaceTagB == asphaltId) sawAsphaltTag = true;
                if (ev.SurfaceTagA == rubberId || ev.SurfaceTagB == rubberId) sawRubberTag = true;
            }
            PHYS_CHECK(sawIceTag);
            PHYS_CHECK(sawAsphaltTag);
            PHYS_CHECK(sawRubberTag);
        }

        std::cout << "[PASS] TestPhysicsMaterialCombineModesAndSurfaceTags" << std::endl;
    }

    void TestMaterialAssetWiringAutoMassAndHitSurfaces() {
        std::cout << "[RUN] TestMaterialAssetWiringAutoMassAndHitSurfaces..." << std::endl;
        using namespace Kite;

        // Verify SceneHitResult and ShapeCastHit expose SurfaceTagId cleanly
        static_assert(std::is_same_v<ShapeCastHit, RayCastHit>);
        SceneHitResult sceneHitCheck{};
        sceneHitCheck.SurfaceTagId = 42u;
        PHYS_CHECK(sceneHitCheck.SurfaceTagId == 42u);

        const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "Kite_M27_C22_MatAssetTest";
        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
        std::filesystem::create_directories(tempDir, ec);

        const std::filesystem::path matPath = tempDir / "Titanium.kiteasset";
        PhysicsMaterial tiMat;
        tiMat.Name = "Titanium";
        tiMat.Friction = 0.25f;
        tiMat.Restitution = 0.77f;
        tiMat.Density = 2500.0f;
        tiMat.SurfaceTag = "Titanium";
        tiMat.FrictionCombine = PhysicsCombineMode::Min;
        tiMat.RestitutionCombine = PhysicsCombineMode::Max;
        PHYS_CHECK(PhysicsMaterial::Save(matPath, tiMat));

        const u32 titaniumId = SurfaceTagRegistry::Get().Register("Titanium");
        const u32 waterId = SurfaceTagRegistry::Get().Register("WaterZone");
        const u32 bumperId = SurfaceTagRegistry::Get().Register("Bumper");

        {
            PhysicsScene physics;
            auto scene = std::make_shared<Scene>();

            // 1. Dynamic box (HalfExtent {1.0, 0.5, 0.5} -> volume = 2.0 m^3) with PhysicsMaterialPath & AutoMassFromDensity
            Entity boxEntity = scene->CreateEntity("TitaniumBox");
            scene->SetLocalTransform(boxEntity, glm::vec3(0.0f, 2.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            auto& boxShape = boxEntity.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(1.0f, 0.5f, 0.5f));
            boxShape.PhysicsMaterialPath = matPath.string();
            auto& boxRb = boxEntity.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic);
            boxRb.Mass = 12.0f; // should be ignored while AutoMassFromDensity == true
            boxRb.AutoMassFromDensity = true;

            // 2. Trigger volume with WaterZone surface tag
            Entity triggerEntity = scene->CreateEntity("WaterTrigger");
            scene->SetLocalTransform(triggerEntity, glm::vec3(10.0f, 2.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            auto& trigShape = triggerEntity.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(1.0f));
            trigShape.IsTrigger = true;
            trigShape.SurfaceTag = "WaterZone";
            triggerEntity.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

            // 3. Static Bumper platform at y = -0.5 for collision detail callback
            Entity platEntity = scene->CreateEntity("BumperPlatform");
            scene->SetLocalTransform(platEntity, glm::vec3(0.0f, -0.5f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            auto& platShape = platEntity.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(5.0f, 0.5f, 5.0f));
            platShape.SurfaceTag = "Bumper";
            platEntity.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

            {
                auto& boxScripts = boxEntity.AddComponent<ScriptStackComponent>();
                auto& slot = boxScripts.AddScript("DetailRecorder");
                slot.InstantiateScript = []() -> ScriptableEntity* { return new DetailRecorderScript(); };
                slot.DestroyScript = [](ScriptableEntity* p) { delete p; };
            }

            scene->OnRuntimeStart(&physics);
            auto* scriptInstance = dynamic_cast<DetailRecorderScript*>(
                boxEntity.GetComponent<ScriptStackComponent>().PrimarySlot()->GetInstance());
            PHYS_CHECK(scriptInstance != nullptr);

            // AutoMassFromDensity: volume (2.0 m^3) * density (2500 kg/m^3) = 5000 kg
            const PhysicsBodyHandle boxBody = boxEntity.GetComponent<RigidBody3D>().RuntimeBodyID;
            PHYS_CHECK(!boxBody.IsInvalid());
            PHYS_CHECK(Near(physics.GetBodyMass(boxBody), 5000.0f, 1.0f));
            PHYS_CHECK(Near(boxEntity.GetComponent<RigidBody3D>().Mass, 5000.0f, 1.0f));
            PHYS_CHECK(Near(physics.GetBodyFriction(boxBody), 0.25f, 1e-4f));
            PHYS_CHECK(Near(physics.GetBodyRestitution(boxBody), 0.77f, 1e-4f));

            // RayCastHit & ShapeCastHit SurfaceTagId + IsTrigger propagation
            RayCastHit tiRay{};
            PHYS_CHECK(physics.CastRay(glm::vec3(0.0f, 6.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 20.0f, tiRay));
            PHYS_CHECK(tiRay.SurfaceTagId == titaniumId);
            PHYS_CHECK(!tiRay.IsTrigger);

            ShapeCastHit tiSphereCast{};
            PHYS_CHECK(physics.SphereCast(glm::vec3(0.0f, 6.0f, 0.0f), 0.25f, glm::vec3(0.0f, -1.0f, 0.0f), 20.0f, tiSphereCast));
            PHYS_CHECK(tiSphereCast.SurfaceTagId == titaniumId);
            PHYS_CHECK(!tiSphereCast.IsTrigger);

            RayCastHit triggerRay{};
            PHYS_CHECK(physics.CastRay(glm::vec3(10.0f, 6.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 20.0f, triggerRay, 0xFFFFFFFFu, false));
            PHYS_CHECK(triggerRay.SurfaceTagId == waterId);
            PHYS_CHECK(triggerRay.IsTrigger);

            // Toggle AutoMassFromDensity off -> explicit Mass takes effect
            boxEntity.GetComponent<RigidBody3D>().AutoMassFromDensity = false;
            boxEntity.GetComponent<RigidBody3D>().Mass = 42.0f;
            ScenePhysicsBridge::SyncBodyProperties(*scene, static_cast<entt::entity>(boxEntity), &physics);
            PHYS_CHECK(Near(physics.GetBodyMass(boxBody), 42.0f, 0.1f));

            // Clear asset path, keep Titanium tag + inline Density = 500 -> re-enable AutoMassFromDensity -> 2.0 * 500 = 1000 kg
            boxEntity.GetComponent<CollisionShape3D>().PhysicsMaterialPath.clear();
            boxEntity.GetComponent<CollisionShape3D>().SurfaceTag = "Titanium";
            boxEntity.GetComponent<CollisionShape3D>().Density = 500.0f;
            boxEntity.GetComponent<RigidBody3D>().AutoMassFromDensity = true;
            ScenePhysicsBridge::SyncBodyProperties(*scene, static_cast<entt::entity>(boxEntity), &physics);
            const PhysicsBodyHandle updatedBoxBody = boxEntity.GetComponent<RigidBody3D>().RuntimeBodyID;
            PHYS_CHECK(Near(physics.GetBodyMass(updatedBoxBody), 1000.0f, 1.0f));
            PHYS_CHECK(Near(boxEntity.GetComponent<RigidBody3D>().Mass, 1000.0f, 1.0f));

            // Step until box impacts platform and verify CollisionDetail surface tags via GetActiveCollisionDetail()
            physics.Step(Timestep(1.0f / 60.0f), 1);
            for (int step = 0; step < 90; ++step) {
                scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
            }
            PHYS_CHECK(scriptInstance->EnterCount > 0);
            PHYS_CHECK(!scriptInstance->SawNullDetailInEnter);
            PHYS_CHECK(scriptInstance->LastSurfaceTagId == bumperId);
            PHYS_CHECK(scriptInstance->LastSelfSurfaceTagId == titaniumId);

            scene->OnRuntimeStop(&physics);
            scene->Clear();
        }

        std::filesystem::remove_all(tempDir, ec);
        std::cout << "[PASS] TestMaterialAssetWiringAutoMassAndHitSurfaces" << std::endl;
    }

    void TestCapsuleConvexHullAndStaticMeshColliders() {
        std::cout << "[RUN] TestCapsuleConvexHullAndStaticMeshColliders..." << std::endl;
        using namespace Kite;

        const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "Kite_M27_D11_ShapeTest";
        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
        std::filesystem::create_directories(tempDir, ec);

        const std::filesystem::path kiteMeshPath = tempDir / "BowlFloor.kite";
        {
            const std::string kiteText =
                "Name: BowlFloor\n"
                "Bounds:\n"
                "  Size: [ 12.0, 2.0, 12.0 ]\n"
                "  HalfExtent: [ 6.0, 1.0, 6.0 ]\n"
                "Vertices:\n"
                "  - [ -6.0, 0.0, -6.0 ]\n"
                "  - [  6.0, 0.0, -6.0 ]\n"
                "  - [  6.0, 0.0,  6.0 ]\n"
                "  - [ -6.0, 0.0,  6.0 ]\n"
                "  - [ -6.0, 2.0, -6.0 ]\n"
                "  - [  6.0, 2.0, -6.0 ]\n"
                "Triangles:\n"
                "  - [ 0, 2, 1 ]\n"
                "  - [ 0, 3, 2 ]\n"
                "  - [ 0, 1, 5 ]\n"
                "  - [ 0, 5, 4 ]\n";
            PHYS_CHECK(FileSystem::WriteTextFile(kiteMeshPath, kiteText));
        }

        // 1. Capsule axis orientations (X=0, Y=1, Z=2)
        {
            PhysicsScene physics;
            auto scene = std::make_shared<Scene>();

            auto makeCapsule = [&](const char* name, u8 axis, const glm::vec3& pos) {
                Entity e = scene->CreateEntity(name);
                scene->SetLocalTransform(e, pos, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
                auto& cs = e.AddComponent<CollisionShape3D>(CollisionShapeType::Capsule);
                cs.HalfHeight = 1.2f;
                cs.Radius = 0.25f;
                cs.CapsuleAxis = axis;
                e.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);
                return e;
            };

            Entity capX = makeCapsule("CapX", 0, { 0.0f, 0.0f, 0.0f });
            Entity capY = makeCapsule("CapY", 1, { 10.0f, 0.0f, 0.0f });
            Entity capZ = makeCapsule("CapZ", 2, { 20.0f, 0.0f, 0.0f });

            scene->OnRuntimeStart(&physics);

            RayCastHit hit{};
            // X-oriented capsule should hit at x=+1.1 and miss at y=+0.8
            PHYS_CHECK(physics.CastRay({ 1.1f, 3.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 6.0f, hit));
            PHYS_CHECK(!physics.CastRay({ 0.0f, 3.0f, 0.8f }, { -1.0f, 0.0f, 0.0f }, 1.0f, hit));

            // Y-oriented capsule should hit at y=+1.1 from side along X and miss far X=+11.0
            PHYS_CHECK(physics.CastRay({ 12.0f, 1.1f, 0.0f }, { -1.0f, 0.0f, 0.0f }, 4.0f, hit));
            PHYS_CHECK(!physics.CastRay({ 11.0f, 3.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 6.0f, hit));

            // Z-oriented capsule should hit at z=+1.1
            PHYS_CHECK(physics.CastRay({ 20.0f, 3.0f, 1.1f }, { 0.0f, -1.0f, 0.0f }, 6.0f, hit));
            PHYS_CHECK(!physics.CastRay({ 21.0f, 3.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 6.0f, hit));

            scene->OnRuntimeStop(&physics);
            scene->Clear();
        }

        // 2. Static Mesh stops dynamic spheres accurately, Dynamic ConvexHull tumbles accurately,
        //    and Dynamic / Kinematic Mesh is cleanly rejected.
        {
            PhysicsScene physics;
            auto scene = std::make_shared<Scene>();

            // Static Mesh resolved from disk .kite file via MeshResourceResolver
            Entity staticMeshEnt = scene->CreateEntity("StaticMeshFloor");
            scene->SetLocalTransform(staticMeshEnt, { 0.0f, 0.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            auto& staticMeshComp = staticMeshEnt.AddComponent<MeshInstance3D>();
            staticMeshComp.AssetPath = kiteMeshPath.string();
            auto& staticMeshCol = staticMeshEnt.AddComponent<CollisionShape3D>(CollisionShapeType::Mesh);
            staticMeshCol.SurfaceTag = "StoneMesh";
            staticMeshEnt.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

            // Dynamic Sphere falling onto static mesh floor
            Entity ballEnt = scene->CreateEntity("DropBall");
            scene->SetLocalTransform(ballEnt, { 0.0f, 3.0f, 1.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            ballEnt.AddComponent<CollisionShape3D>(CollisionShapeType::Sphere, 0.4f);
            ballEnt.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic).Mass = 2.0f;

            // Dynamic ConvexHull wedge (asymmetric shape so landing tilts & tumbles rotation)
            auto wedgeSrc = std::make_shared<KiteMeshSource>();
            wedgeSrc->Name = "WedgeHull";
            wedgeSrc->Vertices = {
                { -0.6f, -0.4f, -0.4f },
                {  0.6f, -0.4f, -0.4f },
                {  0.6f, -0.4f,  0.4f },
                { -0.6f, -0.4f,  0.4f },
                { -0.6f,  0.8f, -0.2f },
                { -0.6f,  0.8f,  0.2f }
            };
            wedgeSrc->Indices = { 0, 1, 2, 0, 2, 3 };
            Entity hullEnt = scene->CreateEntity("TumblingHull");
            const glm::quat initialTilt = glm::angleAxis(glm::radians(25.0f), glm::vec3(0.0f, 0.0f, 1.0f));
            scene->SetLocalTransform(hullEnt, { 3.0f, 2.5f, 1.5f }, initialTilt, glm::vec3(1.0f));
            hullEnt.AddComponent<MeshInstance3D>().Source = wedgeSrc;
            auto& hullCol = hullEnt.AddComponent<CollisionShape3D>(CollisionShapeType::ConvexHull);
            hullCol.SurfaceTag = "TimberWedge";
            hullEnt.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic).Mass = 3.0f;

            // Dynamic & Kinematic Mesh colliders MUST fail safely with invalid RuntimeBodyID
            Entity invalidDynMesh = scene->CreateEntity("InvalidDynMesh");
            scene->SetLocalTransform(invalidDynMesh, { -4.0f, 2.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            invalidDynMesh.AddComponent<MeshInstance3D>().AssetPath = kiteMeshPath.string();
            invalidDynMesh.AddComponent<CollisionShape3D>(CollisionShapeType::Mesh);
            invalidDynMesh.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic);

            Entity invalidKinMesh = scene->CreateEntity("InvalidKinMesh");
            scene->SetLocalTransform(invalidKinMesh, { -5.0f, 2.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            invalidKinMesh.AddComponent<MeshInstance3D>().AssetPath = kiteMeshPath.string();
            invalidKinMesh.AddComponent<CollisionShape3D>(CollisionShapeType::Mesh);
            invalidKinMesh.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Kinematic);

            scene->OnRuntimeStart(&physics);

            PHYS_CHECK(!staticMeshEnt.GetComponent<RigidBody3D>().RuntimeBodyID.IsInvalid());
            PHYS_CHECK(!ballEnt.GetComponent<RigidBody3D>().RuntimeBodyID.IsInvalid());
            PHYS_CHECK(!hullEnt.GetComponent<RigidBody3D>().RuntimeBodyID.IsInvalid());
            PHYS_CHECK(invalidDynMesh.GetComponent<RigidBody3D>().RuntimeBodyID.IsInvalid());
            PHYS_CHECK(invalidKinMesh.GetComponent<RigidBody3D>().RuntimeBodyID.IsInvalid());

            // Verify raycast against static Mesh (offset away from DropBall) hits StoneMesh tag
            RayCastHit meshHit{};
            PHYS_CHECK(physics.CastRay({ -2.0f, 5.0f, 2.0f }, { 0.0f, -1.0f, 0.0f }, 10.0f, meshHit));
            PHYS_CHECK(meshHit.SurfaceTagId == SurfaceTagRegistry::Get().Find("StoneMesh"));

            for (int step = 0; step < 120; ++step) {
                scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
            }

            // Dynamic ball must have stopped on the static mesh floor around y ~ 0.4 (not fallen through!)
            const float ballY = ballEnt.GetComponent<TransformComponent>().Translation.y;
            PHYS_CHECK(ballY > 0.25f && ballY < 0.75f);

            // Dynamic wedge hull must rest on static mesh floor AND rotate due to asymmetric CoM/tilt
            const auto& hullTf = hullEnt.GetComponent<TransformComponent>();
            PHYS_CHECK(hullTf.Translation.y > 0.0f && hullTf.Translation.y < 1.5f);
            PHYS_CHECK(!NearQuat(hullTf.Rotation, initialTilt, 1e-3f));

            // Test SyncBodyProperties tearing down when toggling static Mesh -> Dynamic
            staticMeshEnt.GetComponent<RigidBody3D>().MotionType = BodyMotionType::Dynamic;
            ScenePhysicsBridge::SyncBodyProperties(*scene, static_cast<entt::entity>(staticMeshEnt), &physics);
            PHYS_CHECK(staticMeshEnt.GetComponent<RigidBody3D>().RuntimeBodyID.IsInvalid());

            scene->OnRuntimeStop(&physics);
            scene->Clear();
        }

        std::filesystem::remove_all(tempDir, ec);
        std::cout << "[PASS] TestCapsuleConvexHullAndStaticMeshColliders" << std::endl;
    }

    void TestCompoundCollidersAndHierarchyRebuild() {
        using namespace Kite;

        // 1. Implicit child colliders, nested RigidBody3D stop boundary, SetParent/RemoveComponent rebuilds
        {
            PhysicsScene physics;
            auto scene = std::make_shared<Scene>();

            Entity root = scene->CreateEntity("ImplicitCompoundRoot");
            root.AddComponent<TransformComponent>();
            root.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

            Entity childA = scene->CreateEntity("ChildArmA");
            childA.AddComponent<TransformComponent>().Translation = { 2.0f, 0.0f, 0.0f };
            auto& colA = childA.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.5f));
            colA.SurfaceTag = "Wood";
            childA.SetParent(root, false);

            // Nested RigidBody3D should own its own body and stop parent compound traversal
            Entity nestedRB = scene->CreateEntity("NestedRB");
            nestedRB.AddComponent<TransformComponent>().Translation = { 6.0f, 0.0f, 0.0f };
            nestedRB.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);
            auto& nestedCol = nestedRB.AddComponent<CollisionShape3D>(CollisionShapeType::Sphere, 0.5f);
            nestedCol.SurfaceTag = "Rubber";
            nestedRB.SetParent(root, false);

            Entity grandChild = scene->CreateEntity("GrandChild");
            grandChild.AddComponent<TransformComponent>().Translation = { 2.0f, 0.0f, 0.0f }; // world x = 8
            auto& grandCol = grandChild.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.5f));
            grandCol.SurfaceTag = "Ice";
            grandChild.SetParent(nestedRB, false);

            scene->OnRuntimeStart(&physics);

            const auto& rootRB = root.GetComponent<RigidBody3D>();
            const auto& subRB = nestedRB.GetComponent<RigidBody3D>();
            PHYS_CHECK(!rootRB.RuntimeBodyID.IsInvalid());
            PHYS_CHECK(!subRB.RuntimeBodyID.IsInvalid());
            // Single non-mutable child collider folds cleanly into a RotatedTranslatedShape per Jolt StaticCompound optimization
            PHYS_CHECK(!physics.IsCompoundBody(rootRB.RuntimeBodyID));
            PHYS_CHECK(physics.IsCompoundBody(subRB.RuntimeBodyID));
            PHYS_CHECK(physics.GetCompoundSubShapeCount(subRB.RuntimeBodyID) == 2u);

            RayCastHit hit{};
            PHYS_CHECK(physics.CastRay({ 2.0f, 3.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 6.0f, hit));
            PHYS_CHECK(FromJoltBodyID(hit.HitBodyID) == rootRB.RuntimeBodyID);
            PHYS_CHECK(hit.SurfaceTagId == SurfaceTagRegistry::Get().Find("Wood"));

            PHYS_CHECK(physics.CastRay({ 8.0f, 3.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 6.0f, hit));
            PHYS_CHECK(FromJoltBodyID(hit.HitBodyID) == subRB.RuntimeBodyID);
            PHYS_CHECK(hit.SurfaceTagId == SurfaceTagRegistry::Get().Find("Ice"));

            // Reparent a new child collider during active runtime -> auto rebuild root compound
            Entity childB = scene->CreateEntity("ChildArmB");
            childB.AddComponent<TransformComponent>().Translation = { -2.0f, 0.0f, 0.0f };
            auto& colB = childB.AddComponent<CollisionShape3D>(CollisionShapeType::Sphere, 0.6f);
            colB.SurfaceTag = "Steel";
            childB.SetParent(root, false);

            PHYS_CHECK(physics.IsCompoundBody(rootRB.RuntimeBodyID));
            PHYS_CHECK(physics.GetCompoundSubShapeCount(rootRB.RuntimeBodyID) == 2u);
            PHYS_CHECK(physics.CastRay({ -2.0f, 3.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 6.0f, hit));
            PHYS_CHECK(FromJoltBodyID(hit.HitBodyID) == rootRB.RuntimeBodyID);
            PHYS_CHECK(hit.SurfaceTagId == SurfaceTagRegistry::Get().Find("Steel"));

            // Unparent childA -> root rebuilds back to 1 subshape (still hits childB Steel); remove childB's shape + flush -> body tears down cleanly
            childA.SetParent(Entity{}, false);
            PHYS_CHECK(!rootRB.RuntimeBodyID.IsInvalid());
            PHYS_CHECK(!physics.CastRay({ 2.0f, 3.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 6.0f, hit));
            PHYS_CHECK(physics.CastRay({ -2.0f, 3.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 6.0f, hit));
            PHYS_CHECK(hit.SurfaceTagId == SurfaceTagRegistry::Get().Find("Steel"));

            childB.RemoveComponent<CollisionShape3D>();
            scene->OnCommandsApplied();
            PHYS_CHECK(root.GetComponent<RigidBody3D>().RuntimeBodyID.IsInvalid());

            scene->OnRuntimeStop(&physics);
            scene->Clear();
        }

        // 2. Asymmetric L-shaped Dynamic Compound tip-over + subshape SurfaceTagId raycasts
        {
            PhysicsScene physics;
            auto scene = std::make_shared<Scene>();

            Entity floor = scene->CreateEntity("Floor");
            floor.AddComponent<TransformComponent>();
            floor.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(20.0f, 0.5f, 20.0f)).Offset = { 0.0f, -0.5f, 0.0f };
            floor.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

            // Narrow pedestal top at y = 0.6
            Entity pedestal = scene->CreateEntity("Pedestal");
            pedestal.AddComponent<TransformComponent>().Translation = { 0.0f, 0.3f, 0.0f };
            pedestal.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.3f, 0.3f, 0.5f)).SurfaceTag = "Pedestal";
            pedestal.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

            // Asymmetric L-shape balanced slightly above pedestal with heavy extended +X arm
            Entity lEntity = scene->CreateEntity("LCompoundBody");
            lEntity.AddComponent<TransformComponent>().Translation = { 0.0f, 1.15f, 0.0f };
            auto& cc = lEntity.AddComponent<CompoundCollider3D>();
            {
                CompoundSubShapeEntry verticalArm;
                verticalArm.ShapeType = CollisionShapeType::Box;
                verticalArm.HalfExtent = { 0.25f, 0.5f, 0.25f };
                verticalArm.Offset = { 0.0f, 0.0f, 0.0f };
                verticalArm.Density = 600.0f;
                verticalArm.SurfaceTag = "LPillar";
                verticalArm.SubShapeTag = "Pillar";
                cc.SubShapes.push_back(verticalArm);

                CompoundSubShapeEntry heavyHorizArm;
                heavyHorizArm.ShapeType = CollisionShapeType::Box;
                heavyHorizArm.HalfExtent = { 1.0f, 0.2f, 0.25f };
                heavyHorizArm.Offset = { 1.25f, -0.2f, 0.0f };
                heavyHorizArm.Density = 4000.0f;
                heavyHorizArm.SurfaceTag = "HeavyArm";
                heavyHorizArm.SubShapeTag = "Overhang";
                cc.SubShapes.push_back(heavyHorizArm);
            }
            auto& lRB = lEntity.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic);
            lRB.AutoMassFromDensity = true;

            scene->OnRuntimeStart(&physics);
            PHYS_CHECK(!lRB.RuntimeBodyID.IsInvalid());
            PHYS_CHECK(physics.IsCompoundBody(lRB.RuntimeBodyID));
            PHYS_CHECK(physics.GetCompoundSubShapeCount(lRB.RuntimeBodyID) == 2u);
            PHYS_CHECK(physics.GetCompoundSubShapeUserData(lRB.RuntimeBodyID, 0u) == SurfaceTagRegistry::Get().Find("Pillar"));
            PHYS_CHECK(physics.GetCompoundSubShapeUserData(lRB.RuntimeBodyID, 1u) == SurfaceTagRegistry::Get().Find("Overhang"));

            // Subshape-accurate raycast on pillar vs overhang before tipping
            RayCastHit pillarHit{};
            PHYS_CHECK(physics.CastRay({ 0.0f, 4.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 6.0f, pillarHit));
            PHYS_CHECK(FromJoltBodyID(pillarHit.HitBodyID) == lRB.RuntimeBodyID);
            PHYS_CHECK(pillarHit.SurfaceTagId == SurfaceTagRegistry::Get().Find("LPillar"));

            RayCastHit armHit{};
            PHYS_CHECK(physics.CastRay({ 1.75f, 4.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 6.0f, armHit));
            PHYS_CHECK(FromJoltBodyID(armHit.HitBodyID) == lRB.RuntimeBodyID);
            PHYS_CHECK(armHit.SurfaceTagId == SurfaceTagRegistry::Get().Find("HeavyArm"));

            for (int step = 0; step < 90; ++step) {
                scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
            }

            const auto& finalTf = lEntity.GetComponent<TransformComponent>();
            // Must tip substantially toward the +X heavy arm (rotation angle >> 0 and X center moves +)
            const float rotAngle = 2.0f * std::acos(std::clamp(std::abs(finalTf.Rotation.w), 0.0f, 1.0f));
            PHYS_CHECK(rotAngle > 0.35f);
            PHYS_CHECK(finalTf.Translation.x > 0.1f);

            scene->OnRuntimeStop(&physics);
            scene->Clear();
        }

        // 3. Mixed solid + trigger subshapes AND MutableCompoundShape runtime mutation
        {
            PhysicsScene physics;
            auto scene = std::make_shared<Scene>();

            Entity compoundEnt = scene->CreateEntity("MixedMutableCompound");
            compoundEnt.AddComponent<TransformComponent>();
            auto& cc = compoundEnt.AddComponent<CompoundCollider3D>();
            cc.AllowRuntimeShapeMutation = true;
            {
                CompoundSubShapeEntry solidSub;
                solidSub.ShapeType = CollisionShapeType::Box;
                solidSub.HalfExtent = { 1.0f, 0.25f, 1.0f };
                solidSub.Offset = { -3.0f, 1.0f, 0.0f };
                solidSub.SurfaceTag = "SolidPad";
                solidSub.IsTrigger = false;
                cc.SubShapes.push_back(solidSub);

                CompoundSubShapeEntry trigSub;
                trigSub.ShapeType = CollisionShapeType::Box;
                trigSub.HalfExtent = { 1.0f, 0.25f, 1.0f };
                trigSub.Offset = { 3.0f, 1.0f, 0.0f };
                trigSub.SurfaceTag = "TriggerPad";
                trigSub.IsTrigger = true;
                cc.SubShapes.push_back(trigSub);
            }
            compoundEnt.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

            // Dynamic balls: one dropped above solid pad (-3), one dropped above trigger pad (+3)
            Entity ballSolid = scene->CreateEntity("BallOnSolid");
            ballSolid.AddComponent<TransformComponent>().Translation = { -3.0f, 2.5f, 0.0f };
            ballSolid.AddComponent<CollisionShape3D>(CollisionShapeType::Sphere, 0.35f);
            ballSolid.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic);
            {
                auto& stack = ballSolid.AddComponent<ScriptStackComponent>();
                auto& slot = stack.AddScript("SolidBallSpy");
                slot.InstantiateScript = []() -> ScriptableEntity* { return new DetailRecorderScript(); };
                slot.DestroyScript = [](ScriptableEntity* p) { delete p; };
            }

            Entity ballTrig = scene->CreateEntity("BallThroughTrigger");
            ballTrig.AddComponent<TransformComponent>().Translation = { 3.0f, 2.5f, 0.0f };
            ballTrig.AddComponent<CollisionShape3D>(CollisionShapeType::Sphere, 0.35f);
            ballTrig.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic);
            {
                auto& stack = ballTrig.AddComponent<ScriptStackComponent>();
                auto& slot = stack.AddScript("TrigBallSpy");
                slot.InstantiateScript = []() -> ScriptableEntity* { return new DetailRecorderScript(); };
                slot.DestroyScript = [](ScriptableEntity* p) { delete p; };
            }

            scene->OnRuntimeStart(&physics);
            const PhysicsBodyHandle compHandle = compoundEnt.GetComponent<RigidBody3D>().RuntimeBodyID;
            PHYS_CHECK(!compHandle.IsInvalid() && physics.IsCompoundBody(compHandle));
            PHYS_CHECK(physics.GetCompoundSubShapeCount(compHandle) == 2u);

            // Raycast below the dynamic balls (y = 1.8) against SolidPad vs TriggerPad
            RayCastHit rayHit{};
            PHYS_CHECK(!physics.CastRay({ 3.0f, 1.8f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 4.0f, rayHit, 0xFFFFFFFFu, true));
            PHYS_CHECK(physics.CastRay({ 3.0f, 1.8f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 4.0f, rayHit, 0xFFFFFFFFu, false));
            PHYS_CHECK(rayHit.IsTrigger && rayHit.SurfaceTagId == SurfaceTagRegistry::Get().Find("TriggerPad"));
            PHYS_CHECK(physics.CastRay({ -3.0f, 1.8f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 4.0f, rayHit, 0xFFFFFFFFu, true));
            PHYS_CHECK(!rayHit.IsTrigger && rayHit.SurfaceTagId == SurfaceTagRegistry::Get().Find("SolidPad"));

            for (int step = 0; step < 90; ++step) {
                scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
            }

            const auto* solidSpy = dynamic_cast<DetailRecorderScript*>(ballSolid.GetComponent<ScriptStackComponent>().PrimarySlot()->GetInstance());
            const auto* trigSpy = dynamic_cast<DetailRecorderScript*>(ballTrig.GetComponent<ScriptStackComponent>().PrimarySlot()->GetInstance());
            PHYS_CHECK(solidSpy && solidSpy->EnterCount > 0 && solidSpy->LastSurfaceTagId == SurfaceTagRegistry::Get().Find("SolidPad"));
            PHYS_CHECK(trigSpy && trigSpy->TriggerEnterCount > 0 && trigSpy->SawTriggerDetail &&
                       trigSpy->LastTriggerSurfaceTagId == SurfaceTagRegistry::Get().Find("TriggerPad"));
            PHYS_CHECK(ballSolid.GetComponent<TransformComponent>().Translation.y > 1.2f);
            PHYS_CHECK(ballTrig.GetComponent<TransformComponent>().Translation.y < 0.0f);

            // MutableCompound runtime shape mutation (add, relocate, remove)
            CompoundSubShapeDesc added;
            added.Shape.Kind = PhysicsShapeKind::Box;
            added.Shape.HalfExtent = { 0.5f, 0.5f, 0.5f };
            added.Shape.Offset = { 0.0f, 1.0f, 5.0f };
            added.SurfaceTag = "AddedArm";
            PHYS_CHECK(physics.AddCompoundSubShape(compHandle, added));
            PHYS_CHECK(physics.GetCompoundSubShapeCount(compHandle) == 3u);
            PHYS_CHECK(physics.CastRay({ 0.0f, 4.0f, 5.0f }, { 0.0f, -1.0f, 0.0f }, 6.0f, rayHit));
            PHYS_CHECK(rayHit.SurfaceTagId == SurfaceTagRegistry::Get().Find("AddedArm"));

            PHYS_CHECK(physics.UpdateCompoundSubShapeTransform(compHandle, 2u, { 0.0f, 1.0f, 8.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
            PHYS_CHECK(!physics.CastRay({ 0.0f, 4.0f, 5.0f }, { 0.0f, -1.0f, 0.0f }, 6.0f, rayHit));
            PHYS_CHECK(physics.CastRay({ 0.0f, 4.0f, 8.0f }, { 0.0f, -1.0f, 0.0f }, 6.0f, rayHit));
            PHYS_CHECK(physics.RemoveCompoundSubShape(compHandle, 2u));
            PHYS_CHECK(physics.GetCompoundSubShapeCount(compHandle) == 2u);

            scene->OnRuntimeStop(&physics);
            scene->Clear();
        }

        std::cout << "[PASS] TestCompoundCollidersAndHierarchyRebuild" << std::endl;
    }

    void TestDebugVisualizationTelemetryAndMeshFit() {
        using namespace Kite;

        // 1. Dynamic debug vertex capacity (>100k vertices) and multi-viewport sInstance safety
#ifdef KITE_PHYSICS_TEST_HAS_DEBUG
        {
            RHIPhysicsDebugRenderer vp1;
            for (u32 i = 0; i < 130000u; ++i) {
                vp1.DrawLineSegment(
                    glm::vec3(static_cast<f32>(i) * 0.001f, 0.0f, 0.0f),
                    glm::vec3(static_cast<f32>(i) * 0.001f, 1.0f, 0.0f),
                    glm::vec4(0.2f, 0.9f, 0.4f, 1.0f));
            }
            PHYS_CHECK(vp1.GetVertexCount() == 260000u);
            PHYS_CHECK(vp1.GetDroppedVertexCount() == 0u);
        }
#endif

        // 2. Timed debug draws, contacts visualization, telemetry, and multi-viewport DebugRenderer::sInstance restore
        {
            PhysicsSettings settings;
            PhysicsScene physics(settings);

            BodyDesc floorDesc{};
            floorDesc.Position = glm::vec3(0.0f, -0.5f, 0.0f);
            floorDesc.IsDynamic = false;
            floorDesc.Shape.Kind = PhysicsShapeKind::Box;
            floorDesc.Shape.HalfExtent = glm::vec3(10.0f, 0.5f, 10.0f);
            physics.CreateBody(floorDesc);

            BodyDesc ballDesc{};
            ballDesc.Position = glm::vec3(0.0f, 0.55f, 0.0f);
            ballDesc.IsDynamic = true;
            ballDesc.Mass = 2.0f;
            ballDesc.Shape.Kind = PhysicsShapeKind::Sphere;
            ballDesc.Shape.Radius = 0.5f;
            physics.CreateBody(ballDesc);

            for (int step = 0; step < 30; ++step) {
                physics.Step(Timestep(1.0f / 60.0f));
            }

            const PhysicsStepTelemetry telemetry = physics.GetLastStepTelemetry();
            PHYS_CHECK(telemetry.TotalSteps == 30u);
            PHYS_CHECK(telemetry.LastTotalBodies == 2u);
            PHYS_CHECK(telemetry.LastStepTimeMs >= 0.0f);
            PHYS_CHECK(physics.GetShapeCacheStats().EntryCount >= 2u);

            physics.DrawDebugLine(glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec4(1.0f), 0.0f);
            physics.DrawDebugRay(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 2.0f, glm::vec4(0.0f, 1.0f, 0.0f, 1.0f), 0.0f);
            physics.DrawDebugCapsule(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), 0.35f, glm::vec4(0.5f, 0.5f, 1.0f, 1.0f), 0.25f, 8);
            const u32 countAfterCapsule = physics.GetActiveDebugDrawCount();
            physics.DrawDebugBox(glm::vec3(0.0f), glm::vec3(0.5f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec4(1.0f, 0.8f, 0.2f, 1.0f), 0.5f);
            physics.DrawDebugSphere(glm::vec3(2.0f, 0.0f, 0.0f), 0.5f, glm::vec4(0.2f, 0.8f, 1.0f, 1.0f), 1.0f, 12);
            const u32 countAll = physics.GetActiveDebugDrawCount();
            PHYS_CHECK(countAll > countAfterCapsule);

#if defined(KITE_PHYSICS_TEST_HAS_DEBUG) && defined(JPH_DEBUG_RENDERER)
            PHYS_CHECK(PhysicsScene::IsDebugToolsEnabled());
            RHIPhysicsDebugRenderer vpMain;
            RHIPhysicsDebugRenderer vpPiP;
            auto* prevInstance = JPH::DebugRenderer::sInstance;
            PhysicsDrawSettings drawCfg{};
            drawCfg.DrawShapes = true;
            drawCfg.DrawWireframe = true;
            drawCfg.DrawSleepState = true;
            drawCfg.DrawContacts = true;
            drawCfg.DrawConstraints = true;
            drawCfg.DrawConstraintLimits = true;
            drawCfg.DrawQueryDebug = true;

            {
                RHIPhysicsDebugRenderer::ScopedJoltBridge bridgeMain(vpMain, glm::vec3(0.0f));
                physics.DrawDebug(bridgeMain, drawCfg);
            }
            PHYS_CHECK(JPH::DebugRenderer::sInstance == prevInstance);
            PHYS_CHECK(vpMain.GetVertexCount() > 0u);

            {
                RHIPhysicsDebugRenderer::ScopedJoltBridge bridgePiP(vpPiP, glm::vec3(0.0f));
                physics.DrawDebug(bridgePiP, drawCfg);
            }
            PHYS_CHECK(JPH::DebugRenderer::sInstance == prevInstance);
            PHYS_CHECK(vpPiP.GetVertexCount() > 0u);
            PHYS_CHECK(vpPiP.GetVertexCount() == vpMain.GetVertexCount());
#endif

            physics.TickDebugDraws(0.30f);
            const u32 countAfter030 = physics.GetActiveDebugDrawCount();
            PHYS_CHECK(countAfter030 > 0u && countAfter030 < countAll);
            PHYS_CHECK(countAfter030 == (countAll - countAfterCapsule));

            physics.TickDebugDraws(0.75f);
            PHYS_CHECK(physics.GetActiveDebugDrawCount() == 0u);
        }

        // 3. Hierarchy-aware FitColliderToEntityMeshBounds (child mesh bounds transformed into parent local space)
        {
            Scene scene;
            Entity parent = scene.CreateEntity("CompoundMeshRoot");
            parent.GetComponent<TransformComponent>().Translation = glm::vec3(10.0f, 0.0f, 0.0f);
            auto& cs = parent.AddComponent<CollisionShape3D>(CollisionShapeType::Box);

            Entity child = scene.CreateEntity("ChildMesh");
            scene.SetParent(child, parent, false);
            child.GetComponent<TransformComponent>().Translation = glm::vec3(2.0f, 1.5f, -1.0f);

            auto src = std::make_shared<KiteMeshSource>();
            src->Vertices = {
                glm::vec3(-1.0f, -0.5f, -0.5f),
                glm::vec3( 1.0f,  0.5f,  0.5f)
            };
            auto& childMesh = child.AddComponent<MeshInstance3D>();
            childMesh.Source = src;

            PHYS_CHECK(EntityHasMeshSourceInHierarchy(scene, static_cast<entt::entity>(parent)));
            PHYS_CHECK(FitColliderToEntityMeshBounds(scene, static_cast<entt::entity>(parent), cs));
            PHYS_CHECK(std::abs(cs.Offset.x - 2.0f) < 1e-4f);
            PHYS_CHECK(std::abs(cs.Offset.y - 1.5f) < 1e-4f);
            PHYS_CHECK(std::abs(cs.Offset.z - (-1.0f)) < 1e-4f);
            PHYS_CHECK(std::abs(cs.HalfExtent.x - 1.0f) < 1e-4f);
            PHYS_CHECK(std::abs(cs.HalfExtent.y - 0.5f) < 1e-4f);
            PHYS_CHECK(std::abs(cs.HalfExtent.z - 0.5f) < 1e-4f);
        }

#ifdef KITE_PHYSICS_TEST_HAS_UI
        {
            TelemetryData td{};
            td.PhysicsStepTimeMs = 1.25f;
            td.DrawContacts = true;
            td.DrawQueryDebug = true;
            PHYS_CHECK(std::abs(td.PhysicsStepTimeMs - 1.25f) < 1e-5f);
        }
#endif

        std::cout << "[PASS] TestDebugVisualizationTelemetryAndMeshFit" << std::endl;
    }

} // namespace

int main() {
    Kite::JobSystem::Init(2);
    Kite::PhysicsEngine::Init();

    TestEditorPlayVsStandaloneRuntimeParity();
    TestLegacyMissingShapeFallbackAndUISinglePath();
    TestRuntimeStopRepeatedCyclesNoLeak();
    TestRestoreBodiesWorldTransformChild();
    TestTeleportEntityParity();
    TestProjectPhysicsSettingsRoundTripAnd120HzParity();
    TestUndersizedPoolsAndTempAllocatorFallback();
    TestTwoWayKinematicSyncAndElevator();
    TestAuthoringParityDampingScaleRotationAndLiveSync();
    TestCharacterControllerPhysicsAndMovement();
    TestCharacterResizeHeadroomAnd64BitAttribution();
    TestContactTelemetryAndSleepingTriggerStayExit();
    TestContactFilterOneWayDedupAndABIDetail();
    TestJoltFreeHandlesAndBoundary();
    TestUnifiedCreateBodyShapeCacheBatchPosesAndPool();
    TestPhysicsMaterialCombineModesAndSurfaceTags();
    TestMaterialAssetWiringAutoMassAndHitSurfaces();
    TestCapsuleConvexHullAndStaticMeshColliders();
    TestCompoundCollidersAndHierarchyRebuild();
    TestDebugVisualizationTelemetryAndMeshFit();

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();

    if (g_Failures != 0) {
        std::cerr << "Test_PhysicsParityAndLifecycle FAILED with " << g_Failures << " error(s)." << std::endl;
        return 1;
    }
    std::cout << "ALL PhysicsParityAndLifecycleTests PASSED." << std::endl;
    return 0;
}
