#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsLayers.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Timestep.hpp>

#ifdef KITE_PHYSICS_TEST_HAS_UI
#include <Kite/SceneHierarchyPanel.hpp>
#endif

#include <Jolt/Physics/Body/BodyLock.h>

#include <cmath>
#include <iostream>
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

    JoltBodySnapshot CaptureJoltSnapshot(const Kite::PhysicsScene& ps, Kite::BodyID id) {
        JoltBodySnapshot out{};
        if (id.IsInvalid()) return out;
        out.InSimulation = ps.IsBodyInSimulation(id);
        JPH::BodyLockRead lock(ps.GetSystem().GetBodyLockInterface(), id);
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
        trigger.AddComponent<Kite::RigidBody3D>(Kite::BodyID{}, Kite::BodyMotionType::Static);

        // 2. Layer 5 dynamic sphere
        auto layer5 = authoring->CreateEntity("Layer5Sphere");
        outLayer5UUID = layer5.GetUUID();
        layer5.GetComponent<Kite::TransformComponent>().Translation = { 0.0f, 8.0f, 0.0f };
        layer5.SetLayer(5);
        layer5.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Sphere, 0.75f);
        auto& l5rb = layer5.AddComponent<Kite::RigidBody3D>(Kite::BodyID{}, Kite::BodyMotionType::Dynamic);
        l5rb.Mass = 3.5f;

        // 3. Kinematic platform
        auto kinematic = authoring->CreateEntity("KinematicPlatform");
        outKinematicUUID = kinematic.GetUUID();
        kinematic.GetComponent<Kite::TransformComponent>().Translation = { 4.0f, 2.0f, 0.0f };
        kinematic.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Cylinder, 0.5f, 0.8f);
        kinematic.AddComponent<Kite::RigidBody3D>(Kite::BodyID{}, Kite::BodyMotionType::Kinematic);

        // 4. Non-unit GravityFactor dynamic box
        auto lowGrav = authoring->CreateEntity("LowGravBox");
        outLowGravUUID = lowGrav.GetUUID();
        lowGrav.GetComponent<Kite::TransformComponent>().Translation = { 8.0f, 10.0f, 0.0f };
        lowGrav.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box, glm::vec3(0.5f));
        auto& lgRb = lowGrav.AddComponent<Kite::RigidBody3D>(Kite::BodyID{}, Kite::BodyMotionType::Dynamic);
        lgRb.GravityFactor = 0.25f;

        // 5. Disabled entity
        auto disabled = authoring->CreateEntity("DisabledBody");
        outDisabledUUID = disabled.GetUUID();
        disabled.GetComponent<Kite::TransformComponent>().Translation = { -8.0f, 3.0f, 0.0f };
        disabled.SetEnabled(false);
        disabled.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box, glm::vec3(0.5f));
        disabled.AddComponent<Kite::RigidBody3D>(Kite::BodyID{}, Kite::BodyMotionType::Dynamic);

        // 6. EditorOnly entity
        auto editorOnly = authoring->CreateEntity("EditorOnlyBody");
        outEditorOnlyUUID = editorOnly.GetUUID();
        editorOnly.GetComponent<Kite::TransformComponent>().Translation = { -12.0f, 3.0f, 0.0f };
        editorOnly.SetEditorOnly(true);
        editorOnly.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box, glm::vec3(0.5f));
        editorOnly.AddComponent<Kite::RigidBody3D>(Kite::BodyID{}, Kite::BodyMotionType::Dynamic);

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
        child.AddComponent<Kite::RigidBody3D>(Kite::BodyID{}, Kite::BodyMotionType::Dynamic);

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

        // Child RigidBody3D must be at ParentRig(10,2,-4)*RotY(90) * ChildLocal(0,1.5,3) = (13, 3.5, -4) + childWorldRot * offset(0.2, 0, 0)
        auto rtChild = rtScene->GetEntityByUUID(childID);
        const auto sChild = CaptureJoltSnapshot(*rtPhysics, rtChild.GetComponent<Kite::RigidBody3D>().RuntimeBodyID);
        const glm::quat expectedChildRot = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f)) *
                                           glm::angleAxis(glm::radians(45.0f), glm::vec3(1.0f, 0.0f, 0.0f));
        const glm::vec3 expectedChildPos = glm::vec3(13.0f, 3.5f, -4.0f) + expectedChildRot * glm::vec3(0.2f, 0.0f, 0.0f);
        PHYS_CHECK(NearVec3(sChild.Position, expectedChildPos, 1e-3f));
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

} // namespace

int main() {
    Kite::JobSystem::Init(2);
    Kite::PhysicsEngine::Init();

    TestEditorPlayVsStandaloneRuntimeParity();
    TestLegacyMissingShapeFallbackAndUISinglePath();

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();

    if (g_Failures != 0) {
        std::cerr << "Test_PhysicsParityAndLifecycle FAILED with " << g_Failures << " error(s)." << std::endl;
        return 1;
    }
    std::cout << "ALL PhysicsParityAndLifecycleTests PASSED." << std::endl;
    return 0;
}
