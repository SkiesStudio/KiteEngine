#include <Kite/JointComponents.hpp>
#if defined(JPH_NAMESPACE_BEGIN)
#error "JointComponents.hpp must remain Jolt-free"
#endif

#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Scene.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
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

    Kite::Entity CreatePhysicsBoxEntity(Kite::Scene& scene,
                                        const std::string& name,
                                        const glm::vec3& pos,
                                        const glm::vec3& halfExtents,
                                        Kite::BodyMotionType motionType,
                                        float mass = 1.0f) {
        auto ent = scene.CreateEntity(name);
        auto& tc = ent.GetComponent<Kite::TransformComponent>();
        tc.Translation = pos;
        auto& col = ent.AddComponent<Kite::CollisionShape3D>();
        col.ShapeType = Kite::CollisionShapeType::Box;
        col.HalfExtent = halfExtents;
        auto& rb = ent.AddComponent<Kite::RigidBody3D>();
        rb.MotionType = motionType;
        rb.IsDynamic = (motionType == Kite::BodyMotionType::Dynamic);
        rb.Mass = mass;
        rb.AutoMassFromDensity = false;
        rb.AllowSleeping = false;
        return ent;
    }

    void TestHingeDoorSliderPistonAndDistanceSpringRuntime() {
        auto scene = std::make_shared<Kite::Scene>();
        auto physSettings = Kite::PhysicsSettings{};
        physSettings.Gravity = glm::vec3(0.0f, -9.81f, 0.0f);
        Kite::PhysicsScene physicsScene(physSettings);

        // 1. Hinge door with limits [-45..90 deg] and Position motor to +60 deg.
        auto doorPost = CreatePhysicsBoxEntity(*scene, "DoorPost", glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(0.2f, 1.0f, 0.2f), Kite::BodyMotionType::Static);
        auto doorLeaf = CreatePhysicsBoxEntity(*scene, "DoorLeaf", glm::vec3(0.6f, 2.0f, 0.0f), glm::vec3(0.5f, 1.0f, 0.05f), Kite::BodyMotionType::Dynamic, 2.0f);
        doorLeaf.GetComponent<Kite::RigidBody3D>().GravityFactor = 0.0f;
        auto& hinge = doorLeaf.AddComponent<Kite::HingeJoint3D>();
        hinge.ConnectedEntityUUID = doorPost.GetUUID();
        hinge.AutoConfigureConnectedAnchor = true;
        hinge.LocalAnchorA = glm::vec3(-0.6f, 0.0f, 0.0f);
        hinge.LocalAxisA = glm::vec3(0.0f, 1.0f, 0.0f);
        hinge.LocalNormalA = glm::vec3(1.0f, 0.0f, 0.0f);
        hinge.UseLimits = true;
        hinge.LimitsMinDeg = -45.0f;
        hinge.LimitsMaxDeg = 90.0f;
        hinge.MotorMode = Kite::JointMotorMode::Position;
        hinge.TargetAngleDeg = 60.0f;
        hinge.SpringFrequency = 4.0f;
        hinge.SpringDamping = 1.0f;
        hinge.MaxMotorTorque = 200.0f;

        // 2. Slider piston with limits [-0.5..1.5 m] and Position motor to +1.0 m (anchor rail -> piston moves piston to +1.0 m).
        auto rail = CreatePhysicsBoxEntity(*scene, "SliderRail", glm::vec3(5.0f, 2.0f, 0.0f), glm::vec3(0.2f), Kite::BodyMotionType::Static);
        auto piston = CreatePhysicsBoxEntity(*scene, "SliderPiston", glm::vec3(5.0f, 2.0f, 0.0f), glm::vec3(0.25f), Kite::BodyMotionType::Dynamic, 1.5f);
        piston.GetComponent<Kite::RigidBody3D>().GravityFactor = 0.0f;
        auto& slider = rail.AddComponent<Kite::SliderJoint3D>();
        slider.ConnectedEntityUUID = piston.GetUUID();
        slider.AutoConfigureConnectedAnchor = true;
        slider.LocalAxisA = glm::vec3(1.0f, 0.0f, 0.0f);
        slider.LocalNormalA = glm::vec3(0.0f, 1.0f, 0.0f);
        slider.UseLimits = true;
        slider.LimitsMin = -0.5f;
        slider.LimitsMax = 1.5f;
        slider.MotorEnabled = true;
        slider.MotorPositionMode = true;
        slider.TargetPosition = 1.0f;
        slider.SpringFrequency = 5.0f;
        slider.SpringDamping = 1.0f;
        slider.MaxMotorForce = 500.0f;

        // 3. Distance spring stretched to 3.0 m pulling back toward rest length 1.5 m.
        auto springTop = CreatePhysicsBoxEntity(*scene, "SpringTop", glm::vec3(12.0f, 5.0f, 0.0f), glm::vec3(0.2f), Kite::BodyMotionType::Static);
        auto springWeight = CreatePhysicsBoxEntity(*scene, "SpringWeight", glm::vec3(12.0f, 2.0f, 0.0f), glm::vec3(0.2f), Kite::BodyMotionType::Dynamic, 1.0f);
        springWeight.GetComponent<Kite::RigidBody3D>().GravityFactor = 0.0f;
        auto& dist = springWeight.AddComponent<Kite::DistanceJoint3D>();
        dist.ConnectedEntityUUID = springTop.GetUUID();
        dist.AutoConfigureConnectedAnchor = false;
        dist.LocalAnchorA = glm::vec3(0.0f);
        dist.LocalAnchorB = glm::vec3(0.0f);
        dist.MinDistance = 1.5f;
        dist.MaxDistance = 1.5f;
        dist.SpringFrequency = 3.0f;
        dist.SpringDamping = 0.6f;

        // 4. ConeTwist & SixDOF connected to world / anchor verify stable simulation.
        auto coneBody = CreatePhysicsBoxEntity(*scene, "ConeBody", glm::vec3(-6.0f, 4.0f, 0.0f), glm::vec3(0.2f, 0.5f, 0.2f), Kite::BodyMotionType::Dynamic, 1.0f);
        auto& cone = coneBody.AddComponent<Kite::ConeTwistJoint3D>();
        cone.LocalAnchorA = glm::vec3(0.0f, 0.5f, 0.0f);
        cone.HalfConeAngleDeg = 35.0f;
        cone.PlaneHalfConeAngleDeg = 35.0f;
        cone.TwistMinDeg = -25.0f;
        cone.TwistMaxDeg = 25.0f;

        auto sixBody = CreatePhysicsBoxEntity(*scene, "SixDOFBody", glm::vec3(-10.0f, 4.0f, 0.0f), glm::vec3(0.2f), Kite::BodyMotionType::Dynamic, 1.0f);
        auto& sdof = sixBody.AddComponent<Kite::SixDOFJoint3D>();
        sdof.LocalAnchorA = glm::vec3(0.0f);
        sdof.LinearMotion = { Kite::SixDOFAxisMotion::Locked, Kite::SixDOFAxisMotion::Limited, Kite::SixDOFAxisMotion::Locked };
        sdof.AngularMotion = { Kite::SixDOFAxisMotion::Free, Kite::SixDOFAxisMotion::Locked, Kite::SixDOFAxisMotion::Locked };
        sdof.LinearLimitMin = glm::vec3(0.0f, -0.5f, 0.0f);
        sdof.LinearLimitMax = glm::vec3(0.0f, 0.1f, 0.0f);

        // Copy scene BEFORE OnRuntimeStart to also validate Scene::Copy preservation!
        auto copiedScene = Kite::Scene::Copy(scene);
        KITE_TEST_CHECK(copiedScene != nullptr);
        // Check copied Rail slider too below!
        Kite::Entity copiedRail = copiedScene->GetEntityByUUID(rail.GetUUID());

        scene->OnRuntimeStart(&physicsScene);
        KITE_TEST_CHECK(doorLeaf.GetComponent<Kite::HingeJoint3D>().RuntimeHandle.IsValid());
        KITE_TEST_CHECK(rail.GetComponent<Kite::SliderJoint3D>().RuntimeHandle.IsValid());
        KITE_TEST_CHECK(springWeight.GetComponent<Kite::DistanceJoint3D>().RuntimeHandle.IsValid());
        KITE_TEST_CHECK(coneBody.GetComponent<Kite::ConeTwistJoint3D>().RuntimeHandle.IsValid());
        KITE_TEST_CHECK(sixBody.GetComponent<Kite::SixDOFJoint3D>().RuntimeHandle.IsValid());

        for (int i = 0; i < 120; ++i) {
            scene->StepSimulation(Kite::Timestep(1.0f / 60.0f), &physicsScene);
        }

        // Check hinge rotated near 60 deg (dot around Y) and stayed near hinge pivot radius 0.6 m.
        const glm::vec3 doorPos = doorLeaf.GetComponent<Kite::TransformComponent>().Translation;
        const float doorDistFromPivot = glm::length(glm::vec2(doorPos.x, doorPos.z));
        KITE_TEST_CHECK(std::abs(doorDistFromPivot - 0.6f) < 0.08f);
        const glm::quat doorRot = doorLeaf.GetComponent<Kite::TransformComponent>().Rotation;
        const glm::vec3 doorFwd = doorRot * glm::vec3(1.0f, 0.0f, 0.0f);
        const float cosAngle = glm::clamp(glm::dot(glm::normalize(doorFwd), glm::vec3(1.0f, 0.0f, 0.0f)), -1.0f, 1.0f);
        const float doorAngleDeg = glm::degrees(std::acos(cosAngle));
        KITE_TEST_CHECK(std::abs(doorAngleDeg - 60.0f) < 6.0f);

        // Check slider piston reached target +1.0 m along X from rail at 5.0 m.
        const glm::vec3 pistonPos = piston.GetComponent<Kite::TransformComponent>().Translation;
        KITE_TEST_CHECK(std::abs((pistonPos.x - 5.0f) - 1.0f) < 0.06f);
        KITE_TEST_CHECK(std::abs(pistonPos.y - 2.0f) < 0.02f);

        // Check spring weight pulled closer than initial 3.0 m toward 1.5 m equilibrium.
        const float springSep = glm::length(springTop.GetComponent<Kite::TransformComponent>().Translation -
                                            springWeight.GetComponent<Kite::TransformComponent>().Translation);
        KITE_TEST_CHECK(springSep < 2.2f);

        // Check SixDOF limited Y falling stops at or above 4.0 - 0.5 = 3.5 m.
        KITE_TEST_CHECK(sixBody.GetComponent<Kite::TransformComponent>().Translation.y >= 3.4f);

        scene->OnRuntimeStop(&physicsScene);
        KITE_TEST_CHECK(!doorLeaf.GetComponent<Kite::HingeJoint3D>().RuntimeHandle.IsValid());

        // Validate Scene::Copy simulates independently in a fresh PhysicsScene!
        Kite::PhysicsScene copiedPhysics(physSettings);
        copiedScene->OnRuntimeStart(&copiedPhysics);
        Kite::Entity copiedPiston = copiedScene->GetEntityByUUID(piston.GetUUID());
        KITE_TEST_CHECK(copiedPiston && copiedRail && copiedRail.GetComponent<Kite::SliderJoint3D>().RuntimeHandle.IsValid());
        for (int i = 0; i < 90; ++i) {
            copiedScene->StepSimulation(Kite::Timestep(1.0f / 60.0f), &copiedPhysics);
        }
        KITE_TEST_CHECK(std::abs((copiedPiston.GetComponent<Kite::TransformComponent>().Translation.x - 5.0f) - 1.0f) < 0.12f);
        copiedScene->OnRuntimeStop(&copiedPhysics);

        std::cout << "[PASS] TestHingeDoorSliderPistonAndDistanceSpringRuntime" << std::endl;
    }

    void TestCollideConnectedFiltering() {
        auto runOverlapPair = [](bool collideConnected) -> float {
            Kite::Scene scene;
            Kite::PhysicsSettings settings;
            settings.Gravity = glm::vec3(0.0f);
            Kite::PhysicsScene physicsScene(settings);

            auto a = CreatePhysicsBoxEntity(scene, "OverlapA", glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(0.5f), Kite::BodyMotionType::Dynamic, 1.0f);
            auto b = CreatePhysicsBoxEntity(scene, "OverlapB", glm::vec3(0.3f, 5.0f, 0.0f), glm::vec3(0.5f), Kite::BodyMotionType::Dynamic, 1.0f);
            auto& d = a.AddComponent<Kite::DistanceJoint3D>();
            d.ConnectedEntityUUID = b.GetUUID();
            d.AutoConfigureConnectedAnchor = false;
            d.CollideConnected = collideConnected;
            d.MinDistance = 0.0f;
            d.MaxDistance = 5.0f;

            scene.OnRuntimeStart(&physicsScene);
            for (int i = 0; i < 20; ++i) {
                scene.StepSimulation(Kite::Timestep(1.0f / 60.0f), &physicsScene);
            }
            const float sep = glm::distance(
                a.GetComponent<Kite::TransformComponent>().Translation,
                b.GetComponent<Kite::TransformComponent>().Translation);
            scene.OnRuntimeStop(&physicsScene);
            return sep;
        };

        const float sepFiltered = runOverlapPair(false);
        const float sepColliding = runOverlapPair(true);
        KITE_TEST_CHECK(sepFiltered < 0.45f);
        KITE_TEST_CHECK(sepColliding > 0.85f);
        std::cout << "[PASS] TestCollideConnectedFiltering (filtered=" << sepFiltered << ", colliding=" << sepColliding << ")" << std::endl;
    }

    void TestJointBreakageAndEventBus() {
        Kite::Scene scene;
        Kite::PhysicsSettings settings;
        settings.Gravity = glm::vec3(0.0f, -9.81f, 0.0f);
        Kite::PhysicsScene physicsScene(settings);

        auto ceiling = CreatePhysicsBoxEntity(scene, "Ceiling", glm::vec3(0.0f, 10.0f, 0.0f), glm::vec3(1.0f, 0.2f, 1.0f), Kite::BodyMotionType::Static);
        auto block = CreatePhysicsBoxEntity(scene, "FragileBlock", glm::vec3(0.0f, 8.0f, 0.0f), glm::vec3(0.4f), Kite::BodyMotionType::Dynamic, 1.0f);
        auto& fj = block.AddComponent<Kite::FixedJoint3D>();
        fj.ConnectedEntityUUID = ceiling.GetUUID();
        fj.AutoConfigureConnectedAnchor = true;
        fj.BreakForce = 50.0f;
        fj.BreakTorque = 0.0f;

        int brokenCount = 0;
        Kite::UUID eventSender{ 0 };
        Kite::UUID eventTarget{ 0 };
        std::string eventType;
        const uint64_t subId = scene.GetEventBus().Subscribe("Physics.JointBroken", Kite::UUID(123), [&](const Kite::SceneEvent& ev) {
            ++brokenCount;
            eventSender = ev.SenderUUID;
            eventTarget = ev.TargetUUID;
            if (std::holds_alternative<std::string>(ev.Payload)) {
                eventType = std::get<std::string>(ev.Payload);
            }
        });

        scene.OnRuntimeStart(&physicsScene);
        const Kite::PhysicsConstraintHandle initialHandle = fj.RuntimeHandle;
        KITE_TEST_CHECK(initialHandle.IsValid());
        KITE_TEST_CHECK(physicsScene.IsConstraintValid(initialHandle));
        KITE_TEST_CHECK(physicsScene.GetSystem().GetConstraints().size() == 1);

        // Mild gravity load (~9.81 N < 50 N): joint stays intact.
        for (int i = 0; i < 10; ++i) {
            scene.StepSimulation(Kite::Timestep(1.0f / 60.0f), &physicsScene);
        }
        KITE_TEST_CHECK(!fj.Broken);
        KITE_TEST_CHECK(fj.RuntimeHandle.IsValid());
        KITE_TEST_CHECK(brokenCount == 0);

        // Apply strong downward impulse (40 N*s over 1/60s => ~2400 N constraint reaction >> 50 N).
        const auto blockBody = block.GetComponent<Kite::RigidBody3D>().RuntimeBodyID;
        physicsScene.AddLinearImpulse(blockBody, glm::vec3(0.0f, -40.0f, 0.0f));
        for (int i = 0; i < 30; ++i) {
            scene.StepSimulation(Kite::Timestep(1.0f / 60.0f), &physicsScene);
        }

        KITE_TEST_CHECK(fj.Broken);
        KITE_TEST_CHECK(!fj.RuntimeHandle.IsValid());
        KITE_TEST_CHECK(!physicsScene.IsConstraintValid(initialHandle));
        KITE_TEST_CHECK(brokenCount == 1);
        KITE_TEST_CHECK(eventSender == block.GetUUID());
        KITE_TEST_CHECK(eventTarget == ceiling.GetUUID());
        KITE_TEST_CHECK(eventType == "FixedJoint3D");
        KITE_TEST_CHECK(block.GetComponent<Kite::TransformComponent>().Translation.y < 7.5f);

        scene.GetEventBus().Unsubscribe(subId);
        scene.OnRuntimeStop(&physicsScene);
        std::cout << "[PASS] TestJointBreakageAndEventBus" << std::endl;
    }

    void TestSafeEndpointTeardownAndDormancy() {
        Kite::Scene scene;
        Kite::PhysicsSettings settings;
        Kite::PhysicsScene physicsScene(settings);

        auto entA = CreatePhysicsBoxEntity(scene, "OwnerA", glm::vec3(0.0f, 4.0f, 0.0f), glm::vec3(0.3f), Kite::BodyMotionType::Dynamic);
        auto entB = CreatePhysicsBoxEntity(scene, "TargetB", glm::vec3(1.0f, 4.0f, 0.0f), glm::vec3(0.3f), Kite::BodyMotionType::Dynamic);
        auto& hAB = entA.AddComponent<Kite::HingeJoint3D>();
        hAB.ConnectedEntityUUID = entB.GetUUID();
        hAB.AutoConfigureConnectedAnchor = true;

        auto entC = CreatePhysicsBoxEntity(scene, "OwnerC", glm::vec3(4.0f, 4.0f, 0.0f), glm::vec3(0.3f), Kite::BodyMotionType::Dynamic);
        auto entD = CreatePhysicsBoxEntity(scene, "TargetD", glm::vec3(5.0f, 4.0f, 0.0f), glm::vec3(0.3f), Kite::BodyMotionType::Dynamic);
        auto& fCD = entC.AddComponent<Kite::FixedJoint3D>();
        fCD.ConnectedEntityUUID = entD.GetUUID();
        fCD.AutoConfigureConnectedAnchor = true;

        scene.OnRuntimeStart(&physicsScene);
        KITE_TEST_CHECK(hAB.RuntimeHandle.IsValid());
        KITE_TEST_CHECK(fCD.RuntimeHandle.IsValid());

        scene.StepSimulation(Kite::Timestep(1.0f / 60.0f), &physicsScene);

        // 1. Destroy connected target endpoint entB mid-simulation: owner's joint handle must detach cleanly without crash!
        const Kite::PhysicsConstraintHandle handleAB = hAB.RuntimeHandle;
        scene.DestroyEntity(entB, &physicsScene);
        KITE_TEST_CHECK(!hAB.RuntimeHandle.IsValid());
        KITE_TEST_CHECK(!physicsScene.IsConstraintValid(handleAB));
        for (int i = 0; i < 5; ++i) {
            scene.StepSimulation(Kite::Timestep(1.0f / 60.0f), &physicsScene);
        }

        // 2. Disable and re-enable target endpoint entD: constraint detaches when disabled and re-attaches when enabled!
        const Kite::PhysicsConstraintHandle handleCD = fCD.RuntimeHandle;
        scene.SetEntityEnabled(entD, false);
        KITE_TEST_CHECK(!fCD.RuntimeHandle.IsValid());
        KITE_TEST_CHECK(!physicsScene.IsConstraintValid(handleCD));
        scene.StepSimulation(Kite::Timestep(1.0f / 60.0f), &physicsScene);

        scene.SetEntityEnabled(entD, true);
        KITE_TEST_CHECK(fCD.RuntimeHandle.IsValid());
        KITE_TEST_CHECK(physicsScene.IsConstraintValid(fCD.RuntimeHandle));

        // 3. Remove RigidBody3D from entD via Simulation / ScenePhysicsBridge::TeardownEntityPhysics -> cleans constraint safely.
        Kite::ScenePhysicsBridge::TeardownEntityPhysics(scene, static_cast<entt::entity>(entD), &physicsScene);
        KITE_TEST_CHECK(!fCD.RuntimeHandle.IsValid());

        scene.OnRuntimeStop(&physicsScene);
        std::cout << "[PASS] TestSafeEndpointTeardownAndDormancy" << std::endl;
    }

} // namespace

int main() {
    Kite::JobSystem::Init(2);
    Kite::PhysicsEngine::Init();

    TestJointYAMLAndPropertyTreeRoundTrip();
    TestJointDuplicatePrefabVariantAndUndo();
    TestHingeDoorSliderPistonAndDistanceSpringRuntime();
    TestCollideConnectedFiltering();
    TestJointBreakageAndEventBus();
    TestSafeEndpointTeardownAndDormancy();

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();

    if (g_Failures != 0) {
        std::cerr << "Test_PhysicsJointsAndQueries FAILED with " << g_Failures << " error(s)." << std::endl;
        return 1;
    }
    std::cout << "ALL PhysicsJointsAndQueriesTests PASSED." << std::endl;
    return 0;
}
