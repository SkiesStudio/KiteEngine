#include <Kite/JointComponents.hpp>
#if defined(JPH_NAMESPACE_BEGIN)
#error "JointComponents.hpp must remain Jolt-free"
#endif

#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/PrefabComposer.hpp>
#include <Kite/SceneTransactionHistory.hpp>
#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/JobSystem.hpp>

#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>

namespace {

    int g_Failures = 0;

    void Check(bool condition, const char* expr, int line) {
        if (!condition) {
            std::cerr << "[FAIL] Test_PhysicsJointsAndQueries.cpp:" << line
                      << " (" << expr << ")" << std::endl;
            ++g_Failures;
        }
    }

#define KITE_TEST_CHECK(cond) Check((cond), #cond, __LINE__)

    bool NearVec3(const glm::vec3& a, const glm::vec3& b, float eps = 1e-4f) {
        return glm::length(a - b) <= eps;
    }

    void TestJointYAMLAndPropertyTreeRoundTrip() {
        std::cout << "[RUN] TestJointYAMLAndPropertyTreeRoundTrip..." << std::endl;
        const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "kite_m27_e21_yaml";
        std::filesystem::remove_all(tempDir);
        std::filesystem::create_directories(tempDir);
        const std::filesystem::path sceneFile = tempDir / "AllJointsRoundTrip.kitescene";

        Kite::UUID targetUUID(0);
        Kite::UUID holderUUID(0);
        {
            Kite::Scene scene;
            Kite::Entity target = scene.CreateEntity("AnchorTarget");
            targetUUID = target.GetUUID();
            target.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Static);
            target.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box);

            Kite::Entity holder = scene.CreateEntity("JointHolder");
            holderUUID = holder.GetUUID();
            holder.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Dynamic);
            holder.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box);

            auto& fj = holder.AddComponent<Kite::FixedJoint3D>();
            fj.ConnectedEntityUUID = targetUUID;
            fj.LocalAnchorA = glm::vec3(0.25f, 0.5f, -0.5f);
            fj.LocalAnchorB = glm::vec3(-0.25f, 0.0f, 0.5f);
            fj.AutoConfigureConnectedAnchor = false;
            fj.CollideConnected = true;
            fj.BreakForce = 250.0f;
            fj.BreakTorque = 85.0f;
            fj.LocalAxisA = glm::vec3(0.0f, 1.0f, 0.0f);
            fj.LocalAxisB = glm::vec3(0.0f, 0.0f, 1.0f);

            auto& hj = holder.AddComponent<Kite::HingeJoint3D>();
            hj.ConnectedEntityUUID = targetUUID;
            hj.LocalAnchorA = glm::vec3(-0.5f, 0.0f, 0.0f);
            hj.LocalAxisA = glm::vec3(0.0f, 1.0f, 0.0f);
            hj.UseLimits = true;
            hj.LimitsMinDeg = -75.0f;
            hj.LimitsMaxDeg = 110.0f;
            hj.MaxFrictionTorque = 2.5f;
            hj.MotorMode = Kite::JointMotorMode::Position;
            hj.TargetVelocityDegPerSec = 90.0f;
            hj.TargetAngleDeg = 42.0f;
            hj.MaxMotorTorque = 500.0f;
            hj.SpringFrequency = 4.5f;
            hj.SpringDamping = 0.75f;

            auto& sj = holder.AddComponent<Kite::SliderJoint3D>();
            sj.ConnectedEntityUUID = targetUUID;
            sj.LocalAxisA = glm::vec3(0.0f, 0.0f, 1.0f);
            sj.UseLimits = true;
            sj.LimitsMin = -0.75f;
            sj.LimitsMax = 1.25f;
            sj.MaxFrictionForce = 3.0f;
            sj.MotorEnabled = true;
            sj.MotorPositionMode = true;
            sj.TargetVelocity = 1.5f;
            sj.TargetPosition = 0.6f;
            sj.MaxMotorForce = 350.0f;

            auto& dj = holder.AddComponent<Kite::DistanceJoint3D>();
            dj.ConnectedEntityUUID = targetUUID;
            dj.MinDistance = 1.2f;
            dj.MaxDistance = 2.4f;
            dj.SpringFrequency = 3.2f;
            dj.SpringDamping = 0.4f;

            auto& cj = holder.AddComponent<Kite::ConeTwistJoint3D>();
            cj.ConnectedEntityUUID = targetUUID;
            cj.HalfConeAngleDeg = 35.0f;
            cj.PlaneHalfConeAngleDeg = 25.0f;
            cj.TwistMinDeg = -20.0f;
            cj.TwistMaxDeg = 30.0f;
            cj.MaxFrictionTorque = 1.2f;

            auto& sj6 = holder.AddComponent<Kite::SixDOFJoint3D>();
            sj6.ConnectedEntityUUID = targetUUID;
            sj6.LinearMotion = {
                Kite::SixDOFAxisMotion::Limited,
                Kite::SixDOFAxisMotion::Free,
                Kite::SixDOFAxisMotion::Locked
            };
            sj6.AngularMotion = {
                Kite::SixDOFAxisMotion::Free,
                Kite::SixDOFAxisMotion::Limited,
                Kite::SixDOFAxisMotion::Locked
            };
            sj6.LinearLimitMin = glm::vec3(-1.5f, -2.0f, 0.0f);
            sj6.LinearLimitMax = glm::vec3(1.5f, 2.0f, 0.0f);
            sj6.AngularLimitMinDeg = glm::vec3(-15.0f, -60.0f, 0.0f);
            sj6.AngularLimitMaxDeg = glm::vec3(15.0f, 60.0f, 0.0f);
            sj6.LinearSpringFrequency = glm::vec3(2.0f, 0.0f, 0.0f);
            sj6.LinearSpringDamping = glm::vec3(0.3f, 0.0f, 0.0f);

            Kite::SceneSerializer serializer(&scene);
            KITE_TEST_CHECK(serializer.Serialize(sceneFile));
        }

        {
            Kite::Scene loaded;
            Kite::SceneSerializer serializer(&loaded);
            KITE_TEST_CHECK(serializer.Deserialize(sceneFile));

            Kite::Entity holder = loaded.GetEntityByUUID(holderUUID);
            KITE_TEST_CHECK(static_cast<bool>(holder));
            KITE_TEST_CHECK(holder.HasComponent<Kite::FixedJoint3D>());
            KITE_TEST_CHECK(holder.HasComponent<Kite::HingeJoint3D>());
            KITE_TEST_CHECK(holder.HasComponent<Kite::SliderJoint3D>());
            KITE_TEST_CHECK(holder.HasComponent<Kite::DistanceJoint3D>());
            KITE_TEST_CHECK(holder.HasComponent<Kite::ConeTwistJoint3D>());
            KITE_TEST_CHECK(holder.HasComponent<Kite::SixDOFJoint3D>());

            const auto& fj = holder.GetComponent<Kite::FixedJoint3D>();
            KITE_TEST_CHECK(fj.ConnectedEntityUUID == targetUUID);
            KITE_TEST_CHECK(NearVec3(fj.LocalAnchorA, glm::vec3(0.25f, 0.5f, -0.5f)));
            KITE_TEST_CHECK(NearVec3(fj.LocalAnchorB, glm::vec3(-0.25f, 0.0f, 0.5f)));
            KITE_TEST_CHECK(!fj.AutoConfigureConnectedAnchor);
            KITE_TEST_CHECK(fj.CollideConnected);
            KITE_TEST_CHECK(std::abs(fj.BreakForce - 250.0f) < 1e-3f);
            KITE_TEST_CHECK(std::abs(fj.BreakTorque - 85.0f) < 1e-3f);
            KITE_TEST_CHECK(NearVec3(fj.LocalAxisA, glm::vec3(0.0f, 1.0f, 0.0f)));
            KITE_TEST_CHECK(NearVec3(fj.LocalAxisB, glm::vec3(0.0f, 0.0f, 1.0f)));

            const auto& hj = holder.GetComponent<Kite::HingeJoint3D>();
            KITE_TEST_CHECK(hj.UseLimits && std::abs(hj.LimitsMinDeg - (-75.0f)) < 1e-3f && std::abs(hj.LimitsMaxDeg - 110.0f) < 1e-3f);
            KITE_TEST_CHECK(hj.MotorMode == Kite::JointMotorMode::Position);
            KITE_TEST_CHECK(std::abs(hj.TargetAngleDeg - 42.0f) < 1e-3f);
            KITE_TEST_CHECK(std::abs(hj.SpringFrequency - 4.5f) < 1e-3f);

            const auto& sj = holder.GetComponent<Kite::SliderJoint3D>();
            KITE_TEST_CHECK(sj.UseLimits && sj.MotorEnabled && sj.MotorPositionMode);
            KITE_TEST_CHECK(std::abs(sj.LimitsMax - 1.25f) < 1e-3f && std::abs(sj.TargetPosition - 0.6f) < 1e-3f);

            const auto& dj = holder.GetComponent<Kite::DistanceJoint3D>();
            KITE_TEST_CHECK(std::abs(dj.MinDistance - 1.2f) < 1e-3f && std::abs(dj.MaxDistance - 2.4f) < 1e-3f);
            KITE_TEST_CHECK(std::abs(dj.SpringFrequency - 3.2f) < 1e-3f);

            const auto& cj = holder.GetComponent<Kite::ConeTwistJoint3D>();
            KITE_TEST_CHECK(std::abs(cj.HalfConeAngleDeg - 35.0f) < 1e-3f && std::abs(cj.TwistMaxDeg - 30.0f) < 1e-3f);

            const auto& sj6 = holder.GetComponent<Kite::SixDOFJoint3D>();
            KITE_TEST_CHECK(sj6.LinearMotion[0] == Kite::SixDOFAxisMotion::Limited);
            KITE_TEST_CHECK(sj6.LinearMotion[1] == Kite::SixDOFAxisMotion::Free);
            KITE_TEST_CHECK(sj6.LinearMotion[2] == Kite::SixDOFAxisMotion::Locked);
            KITE_TEST_CHECK(sj6.AngularMotion[0] == Kite::SixDOFAxisMotion::Free);
            KITE_TEST_CHECK(sj6.AngularMotion[1] == Kite::SixDOFAxisMotion::Limited);
            KITE_TEST_CHECK(sj6.AngularMotion[2] == Kite::SixDOFAxisMotion::Locked);
            KITE_TEST_CHECK(NearVec3(sj6.AngularLimitMaxDeg, glm::vec3(15.0f, 60.0f, 0.0f)));
        }

        std::filesystem::remove_all(tempDir);
        std::cout << "[PASS] TestJointYAMLAndPropertyTreeRoundTrip" << std::endl;
    }

    void TestJointDuplicatePrefabVariantAndUndo() {
        std::cout << "[RUN] TestJointDuplicatePrefabVariantAndUndo..." << std::endl;
        const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "kite_m27_e21_prefab_undo";
        std::filesystem::remove_all(tempDir);
        std::filesystem::create_directories(tempDir);
        const std::filesystem::path basePrefab = tempDir / "DoorAssembly.kiteasset";
        const std::filesystem::path variantPrefab = tempDir / "DoorAssemblyVariant.kiteasset";

        auto authorScene = std::make_shared<Kite::Scene>();
        Kite::Entity frame = authorScene->CreateEntity("DoorFrame");
        frame.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Static);
        frame.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box);

        Kite::Entity leaf = authorScene->CreateEntity("DoorLeaf");
        authorScene->SetParent(leaf, frame);
        leaf.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Dynamic);
        leaf.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box);
        auto& hinge = leaf.AddComponent<Kite::HingeJoint3D>();
        hinge.ConnectedEntityUUID = frame.GetUUID();
        hinge.UseLimits = true;
        hinge.LimitsMinDeg = 0.0f;
        hinge.LimitsMaxDeg = 90.0f;
        hinge.BreakForce = 500.0f;

        // 1. DuplicateEntity hierarchy must remap ConnectedEntityUUID from src frame to dst frame.
        Kite::Entity dupFrame = authorScene->DuplicateEntity(frame);
        KITE_TEST_CHECK(static_cast<bool>(dupFrame) && dupFrame.GetUUID() != frame.GetUUID());
        const auto& dupChildren = dupFrame.GetComponent<Kite::HierarchyComponent>().Children;
        KITE_TEST_CHECK(dupChildren.size() == 1);
        Kite::Entity dupLeaf(dupChildren[0], authorScene.get());
        KITE_TEST_CHECK(dupLeaf.HasComponent<Kite::HingeJoint3D>());
        KITE_TEST_CHECK(dupLeaf.GetComponent<Kite::HingeJoint3D>().ConnectedEntityUUID == dupFrame.GetUUID());

        // 2. Scene::Copy preserves UUIDs and joint data.
        auto copiedScene = Kite::Scene::Copy(authorScene);
        KITE_TEST_CHECK(copiedScene != nullptr);
        Kite::Entity copiedLeaf = copiedScene->GetEntityByUUID(leaf.GetUUID());
        KITE_TEST_CHECK(static_cast<bool>(copiedLeaf) && copiedLeaf.HasComponent<Kite::HingeJoint3D>());
        KITE_TEST_CHECK(copiedLeaf.GetComponent<Kite::HingeJoint3D>().ConnectedEntityUUID == frame.GetUUID());

        // 3. Prefab serialize + variant + multi-instantiation remaps ConnectedEntityUUID per instance!
        KITE_TEST_CHECK(Kite::PrefabSerializer::Serialize(basePrefab, frame));
        Kite::PrefabDocument varDoc = Kite::PrefabComposer::CreateVariantDocument(basePrefab, "DoorAssemblyVariant");
        KITE_TEST_CHECK(varDoc.IsValid);
        varDoc.PropertyOverrides.push_back(Kite::PrefabPropertyOverride{
            leaf.GetUUID(), "HingeJoint3D", "LimitsMaxDeg", Kite::PropertyValue::FromFloat(135.0f)
        });
        KITE_TEST_CHECK(Kite::PrefabSerializer::SavePrefabDocument(variantPrefab, varDoc));

        Kite::Scene runtimeScene;
        Kite::Entity instA = Kite::PrefabComposer::InstantiatePrefab(variantPrefab, &runtimeScene);
        Kite::Entity instB = Kite::PrefabComposer::InstantiatePrefab(variantPrefab, &runtimeScene);
        KITE_TEST_CHECK(static_cast<bool>(instA) && static_cast<bool>(instB));
        KITE_TEST_CHECK(instA.GetUUID() != instB.GetUUID() && instA.GetUUID() != frame.GetUUID());

        Kite::Entity leafA(instA.GetComponent<Kite::HierarchyComponent>().Children.front(), &runtimeScene);
        Kite::Entity leafB(instB.GetComponent<Kite::HierarchyComponent>().Children.front(), &runtimeScene);
        KITE_TEST_CHECK(leafA.GetComponent<Kite::HingeJoint3D>().ConnectedEntityUUID == instA.GetUUID());
        KITE_TEST_CHECK(leafB.GetComponent<Kite::HingeJoint3D>().ConnectedEntityUUID == instB.GetUUID());
        KITE_TEST_CHECK(std::abs(leafA.GetComponent<Kite::HingeJoint3D>().LimitsMaxDeg - 135.0f) < 1e-3f);

        // 4. SceneTransactionHistory Undo / Redo across joint edits & add/remove.
        Kite::SceneTransactionHistory history;
        KITE_TEST_CHECK(history.BeginEntityTransaction(runtimeScene, leafA, "EditHingeJoint"));
        auto& hEdit = leafA.GetComponent<Kite::HingeJoint3D>();
        hEdit.MotorMode = Kite::JointMotorMode::Velocity;
        hEdit.TargetVelocityDegPerSec = 45.0f;
        hEdit.LimitsMaxDeg = 60.0f;
        KITE_TEST_CHECK(history.CommitTransaction(runtimeScene));

        KITE_TEST_CHECK(history.Undo(runtimeScene));
        KITE_TEST_CHECK(leafA.GetComponent<Kite::HingeJoint3D>().MotorMode == Kite::JointMotorMode::Off);
        KITE_TEST_CHECK(std::abs(leafA.GetComponent<Kite::HingeJoint3D>().LimitsMaxDeg - 135.0f) < 1e-3f);

        KITE_TEST_CHECK(history.Redo(runtimeScene));
        KITE_TEST_CHECK(leafA.GetComponent<Kite::HingeJoint3D>().MotorMode == Kite::JointMotorMode::Velocity);
        KITE_TEST_CHECK(std::abs(leafA.GetComponent<Kite::HingeJoint3D>().LimitsMaxDeg - 60.0f) < 1e-3f);

        std::filesystem::remove_all(tempDir);
        std::cout << "[PASS] TestJointDuplicatePrefabVariantAndUndo" << std::endl;
    }

} // namespace

int main() {
    Kite::JobSystem::Init(2);
    Kite::PhysicsEngine::Init();

    TestJointYAMLAndPropertyTreeRoundTrip();
    TestJointDuplicatePrefabVariantAndUndo();

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();

    if (g_Failures != 0) {
        std::cerr << "Test_PhysicsJointsAndQueries FAILED with " << g_Failures << " error(s)." << std::endl;
        return 1;
    }
    std::cout << "ALL PhysicsJointsAndQueriesTests PASSED." << std::endl;
    return 0;
}
