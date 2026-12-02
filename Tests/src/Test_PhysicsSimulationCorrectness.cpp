#include <Kite/PhysicsHandles.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptModule.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Timestep.hpp>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace {

    int g_Failures = 0;

    void Check(bool condition, const char* expr, int line) {
        if (!condition) {
            std::cerr << "[FAIL] Test_PhysicsSimulationCorrectness.cpp:" << line
                      << " (" << expr << ")" << std::endl;
            ++g_Failures;
        }
    }

#define KITE_TEST_CHECK(cond) Check((cond), #cond, __LINE__)

    void TestCCDThinWallAntiTunneling() {
        std::cout << "[RUN] TestCCDThinWallAntiTunneling..." << std::endl;
        Kite::PhysicsSettings settings;
        settings.Gravity = glm::vec3(0.0f);
        settings.DefaultCollisionSteps = 1;
        Kite::PhysicsScene physics(settings);

        Kite::BodyDesc wall;
        wall.Position = glm::vec3(0.0f, 0.0f, 0.0f);
        wall.IsDynamic = false;
        wall.Shape.Kind = Kite::PhysicsShapeKind::Box;
        wall.Shape.HalfExtent = glm::vec3(20.0f, 20.0f, 0.025f); // 0.05 m thick wall
        const auto wallHandle = physics.CreateBody(wall);
        KITE_TEST_CHECK(!wallHandle.IsInvalid());

        Kite::BodyDesc discreteSphere;
        discreteSphere.Position = glm::vec3(-4.0f, 0.0f, 1.5f);
        discreteSphere.IsDynamic = true;
        discreteSphere.Mass = 1.0f;
        discreteSphere.LinearDamping = 0.0f;
        discreteSphere.CollisionDetection = Kite::CollisionDetectionMode::Discrete;
        discreteSphere.Shape.Kind = Kite::PhysicsShapeKind::Sphere;
        discreteSphere.Shape.Radius = 0.05f;
        const auto discreteHandle = physics.CreateBody(discreteSphere);
        KITE_TEST_CHECK(!discreteHandle.IsInvalid());
        physics.SetLinearVelocity(discreteHandle, glm::vec3(0.0f, 0.0f, -200.0f));

        Kite::BodyDesc ccdSphere = discreteSphere;
        ccdSphere.Position = glm::vec3(4.0f, 0.0f, 1.5f);
        ccdSphere.CollisionDetection = Kite::CollisionDetectionMode::LinearCast;
        const auto ccdHandle = physics.CreateBody(ccdSphere);
        KITE_TEST_CHECK(!ccdHandle.IsInvalid());
        physics.SetLinearVelocity(ccdHandle, glm::vec3(0.0f, 0.0f, -200.0f));

        for (int i = 0; i < 4; ++i) {
            physics.Step(Kite::Timestep(1.0f / 60.0f), 1);
        }

        const glm::vec3 discretePos = physics.GetBodyPosition(discreteHandle);
        const glm::vec3 ccdPos = physics.GetBodyPosition(ccdHandle);

        // Discrete sphere at 200 m/s steps ~3.33 m per frame and tunnels straight past z=0.
        KITE_TEST_CHECK(discretePos.z < -0.5f);
        // LinearCast sphere must stop on the positive Z side of the 0.05 m thin wall.
        KITE_TEST_CHECK(ccdPos.z > 0.0f);

        std::cout << "[PASS] TestCCDThinWallAntiTunneling" << std::endl;
    }

    void TestAllowedDOFsAxisLockingAndNoneSafety() {
        std::cout << "[RUN] TestAllowedDOFsAxisLockingAndNoneSafety..." << std::endl;
        Kite::PhysicsSettings settings;
        settings.Gravity = glm::vec3(0.0f, -9.81f, 0.0f);
        Kite::PhysicsScene physics(settings);

        Kite::BodyDesc box;
        box.Position = glm::vec3(0.0f, 5.0f, 0.0f);
        box.IsDynamic = true;
        box.Mass = 1.0f;
        box.LinearDamping = 0.0f;
        box.AngularDamping = 0.0f;
        box.AllowedDOFs = static_cast<Kite::u8>(
            Kite::DOF_TranslationX | Kite::DOF_TranslationZ | Kite::DOF_RotationX);
        box.Shape.Kind = Kite::PhysicsShapeKind::Box;
        box.Shape.HalfExtent = glm::vec3(0.5f);
        const auto bodyHandle = physics.CreateBody(box);
        KITE_TEST_CHECK(!bodyHandle.IsInvalid());

        physics.AddLinearImpulse(bodyHandle, glm::vec3(5.0f, 20.0f, 3.0f));
        physics.AddAngularImpulse(bodyHandle, glm::vec3(2.0f, 10.0f, 10.0f));

        for (int i = 0; i < 20; ++i) {
            physics.Step(Kite::Timestep(1.0f / 60.0f), 1);
        }

        const glm::vec3 pos = physics.GetBodyPosition(bodyHandle);
        const glm::vec3 angVel = physics.GetAngularVelocity(bodyHandle);
        KITE_TEST_CHECK(std::abs(pos.y - 5.0f) < 1e-4f);
        KITE_TEST_CHECK(pos.x > 0.5f);
        KITE_TEST_CHECK(pos.z > 0.2f);
        KITE_TEST_CHECK(std::abs(angVel.x) > 0.5f);
        KITE_TEST_CHECK(std::abs(angVel.y) < 1e-4f);
        KITE_TEST_CHECK(std::abs(angVel.z) < 1e-4f);

        // AllowedDOFs == DOF_None must safely coerce without asserting or crashing Jolt.
        Kite::BodyDesc lockedDesc;
        lockedDesc.Position = glm::vec3(3.0f, 5.0f, 0.0f);
        lockedDesc.IsDynamic = true;
        lockedDesc.Mass = 1.0f;
        lockedDesc.AllowedDOFs = Kite::DOF_None;
        lockedDesc.Shape.Kind = Kite::PhysicsShapeKind::Sphere;
        lockedDesc.Shape.Radius = 0.5f;
        const auto noneHandle = physics.CreateBody(lockedDesc);
        KITE_TEST_CHECK(!noneHandle.IsInvalid());
        physics.Step(Kite::Timestep(1.0f / 60.0f), 1);
        KITE_TEST_CHECK(glm::length(physics.GetBodyPosition(noneHandle) - glm::vec3(3.0f, 5.0f, 0.0f)) < 1e-4f);

        // Runtime UpdateBodyProperties transitioning from DOF_All -> DOF_None must also be safe.
        Kite::BodyPropertiesDesc upd;
        upd.IsDynamic = true;
        upd.Mass = 1.0f;
        upd.AllowedDOFs = Kite::DOF_None;
        KITE_TEST_CHECK(physics.UpdateBodyProperties(bodyHandle, upd));
        const glm::vec3 frozenPos = physics.GetBodyPosition(bodyHandle);
        physics.Step(Kite::Timestep(1.0f / 60.0f), 1);
        KITE_TEST_CHECK(glm::length(physics.GetBodyPosition(bodyHandle) - frozenPos) < 1e-4f);

        std::cout << "[PASS] TestAllowedDOFsAxisLockingAndNoneSafety" << std::endl;
    }

    void TestCenterOfMassOffsetAndRotation() {
        std::cout << "[RUN] TestCenterOfMassOffsetAndRotation..." << std::endl;
        Kite::PhysicsSettings settings;
        settings.Gravity = glm::vec3(0.0f);
        Kite::PhysicsScene physics(settings);

        Kite::BodyDesc desc;
        desc.Position = glm::vec3(0.0f, 0.0f, 0.0f);
        desc.IsDynamic = true;
        desc.Mass = 2.0f;
        desc.CenterOfMassOffset = glm::vec3(0.0f, -2.0f, 0.0f);
        desc.LinearDamping = 0.0f;
        desc.AngularDamping = 0.0f;
        desc.Shape.Kind = Kite::PhysicsShapeKind::Box;
        desc.Shape.HalfExtent = glm::vec3(0.5f);
        const auto handle = physics.CreateBody(desc);
        KITE_TEST_CHECK(!handle.IsInvalid());

        const glm::vec3 originPos = physics.GetBodyPosition(handle);
        const glm::vec3 comPos = physics.GetCenterOfMassPosition(handle);
        KITE_TEST_CHECK(glm::length(originPos - glm::vec3(0.0f)) < 1e-4f);
        KITE_TEST_CHECK(glm::length(comPos - glm::vec3(0.0f, -2.0f, 0.0f)) < 1e-4f);

        // Impulse at entity origin (0,0,0): lever arm from COM (0,-2,0) is (0,+2,0), r x F = (0,0,-Fx*2).
        physics.AddImpulseAtPosition(handle, glm::vec3(10.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 0.0f));
        physics.Step(Kite::Timestep(1.0f / 60.0f), 1);
        const glm::vec3 angVel = physics.GetAngularVelocity(handle);
        KITE_TEST_CHECK(angVel.z < -0.5f);

        // Update CenterOfMassOffset back to zero cleanly via UpdateBodyProperties.
        Kite::BodyPropertiesDesc resetDesc;
        resetDesc.IsDynamic = true;
        resetDesc.Mass = 2.0f;
        resetDesc.CenterOfMassOffset = glm::vec3(0.0f);
        KITE_TEST_CHECK(physics.UpdateBodyProperties(handle, resetDesc));
        KITE_TEST_CHECK(glm::length(physics.GetCenterOfMassPosition(handle) - physics.GetBodyPosition(handle)) < 1e-3f);

        std::cout << "[PASS] TestCenterOfMassOffsetAndRotation" << std::endl;
    }

    void TestVelocityClampsAllowSleepingAndSerialization() {
        std::cout << "[RUN] TestVelocityClampsAllowSleepingAndSerialization..." << std::endl;
        const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "kite_m27_e11_sim_correctness";
        std::filesystem::remove_all(tempDir);
        std::filesystem::create_directories(tempDir);
        const std::filesystem::path sceneFile = tempDir / "PhysicsControlsRoundTrip.kitescene";

        Kite::UUID awakeUUID(0);
        Kite::UUID sleepUUID(0);
        {
            Kite::Scene scene;
            Kite::Entity ground = scene.CreateEntity("Ground");
            ground.GetComponent<Kite::TransformComponent>().Translation = glm::vec3(0.0f, -1.0f, 0.0f);
            ground.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Static);
            auto& groundShape = ground.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box);
            groundShape.HalfExtent = glm::vec3(20.0f, 1.0f, 20.0f);

            Kite::Entity awakeBody = scene.CreateEntity("NoSleepOrb");
            awakeUUID = awakeBody.GetUUID();
            awakeBody.GetComponent<Kite::TransformComponent>().Translation = glm::vec3(-2.0f, 0.5f, 0.0f);
            auto& rbAwake = awakeBody.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Dynamic);
            rbAwake.CollisionDetection = Kite::CollisionDetectionMode::LinearCast;
            rbAwake.AllowedDOFs = static_cast<Kite::u8>(Kite::DOF_TranslationX | Kite::DOF_TranslationY | Kite::DOF_RotationZ);
            rbAwake.Mass = 3.5f;
            rbAwake.CenterOfMassOffset = glm::vec3(0.0f, -0.25f, 0.0f);
            rbAwake.MaxLinearVelocity = 12.0f;
            rbAwake.MaxAngularVelocity = 3.0f;
            rbAwake.AllowSleeping = false;
            awakeBody.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Sphere).Radius = 0.5f;

            Kite::Entity sleepBody = scene.CreateEntity("SleepOrb");
            sleepUUID = sleepBody.GetUUID();
            sleepBody.GetComponent<Kite::TransformComponent>().Translation = glm::vec3(2.0f, 0.5f, 0.0f);
            auto& rbSleep = sleepBody.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Dynamic);
            rbSleep.AllowSleeping = true;
            sleepBody.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Sphere).Radius = 0.5f;

            Kite::SceneSerializer serializer(&scene);
            KITE_TEST_CHECK(serializer.Serialize(sceneFile));
        }

        {
            Kite::Scene loaded;
            Kite::SceneSerializer serializer(&loaded);
            KITE_TEST_CHECK(serializer.Deserialize(sceneFile));

            Kite::Entity awakeLoaded = loaded.GetEntityByUUID(awakeUUID);
            Kite::Entity sleepLoaded = loaded.GetEntityByUUID(sleepUUID);
            KITE_TEST_CHECK(static_cast<bool>(awakeLoaded));
            KITE_TEST_CHECK(static_cast<bool>(sleepLoaded));

            const auto& rbLoaded = awakeLoaded.GetComponent<Kite::RigidBody3D>();
            KITE_TEST_CHECK(rbLoaded.CollisionDetection == Kite::CollisionDetectionMode::LinearCast);
            KITE_TEST_CHECK(rbLoaded.AllowedDOFs == static_cast<Kite::u8>(Kite::DOF_TranslationX | Kite::DOF_TranslationY | Kite::DOF_RotationZ));
            KITE_TEST_CHECK(std::abs(rbLoaded.Mass - 3.5f) < 1e-4f);
            KITE_TEST_CHECK(glm::length(rbLoaded.CenterOfMassOffset - glm::vec3(0.0f, -0.25f, 0.0f)) < 1e-4f);
            KITE_TEST_CHECK(std::abs(rbLoaded.MaxLinearVelocity - 12.0f) < 1e-4f);
            KITE_TEST_CHECK(std::abs(rbLoaded.MaxAngularVelocity - 3.0f) < 1e-4f);
            KITE_TEST_CHECK(!rbLoaded.AllowSleeping);

            Kite::PhysicsSettings settings;
            settings.Gravity = glm::vec3(0.0f, -9.81f, 0.0f);
            Kite::PhysicsScene physics(settings);
            loaded.OnRuntimeStart(&physics);

            const auto awakeHandle = awakeLoaded.GetComponent<Kite::RigidBody3D>().RuntimeBodyID;
            const auto sleepHandle = sleepLoaded.GetComponent<Kite::RigidBody3D>().RuntimeBodyID;
            KITE_TEST_CHECK(!physics.GetBodyAllowSleeping(awakeHandle));
            KITE_TEST_CHECK(physics.GetBodyAllowSleeping(sleepHandle));

            // Test velocity clamps via SetLinearVelocity / SetAngularVelocity and live SyncBodyProperties update.
            physics.SetLinearVelocity(awakeHandle, glm::vec3(100.0f, 0.0f, 0.0f));
            physics.SetAngularVelocity(awakeHandle, glm::vec3(0.0f, 0.0f, 50.0f));
            KITE_TEST_CHECK(glm::length(physics.GetLinearVelocity(awakeHandle)) <= 12.01f);
            KITE_TEST_CHECK(glm::length(physics.GetAngularVelocity(awakeHandle)) <= 3.01f);

            awakeLoaded.GetComponent<Kite::RigidBody3D>().MaxLinearVelocity = 4.0f;
            Kite::ScenePhysicsBridge::SyncBodyProperties(loaded, static_cast<entt::entity>(awakeLoaded), &physics);
            KITE_TEST_CHECK(glm::length(physics.GetLinearVelocity(awakeHandle)) <= 4.01f);

            // Reset velocities cleanly and let spheres settle on floor for > 2 seconds.
            physics.SetLinearVelocity(awakeHandle, glm::vec3(0.0f));
            physics.SetAngularVelocity(awakeHandle, glm::vec3(0.0f));
            for (int i = 0; i < 180; ++i) {
                physics.Step(Kite::Timestep(1.0f / 60.0f), 1);
            }
            KITE_TEST_CHECK(physics.IsActive(awakeHandle));
            KITE_TEST_CHECK(!physics.IsActive(sleepHandle));
            loaded.OnRuntimeStop();
        }

        std::filesystem::remove_all(tempDir);
        std::cout << "[PASS] TestVelocityClampsAllowSleepingAndSerialization" << std::endl;
    }

    void TestForceTorqueImpulseAndDormancySafeQueues() {
        std::cout << "[RUN] TestForceTorqueImpulseAndDormancySafeQueues..." << std::endl;
        Kite::PhysicsSettings settings;
        settings.Gravity = glm::vec3(0.0f);
        Kite::PhysicsScene physics(settings);

        Kite::BodyDesc desc;
        desc.Position = glm::vec3(0.0f, 0.0f, 0.0f);
        desc.IsDynamic = true;
        desc.Mass = 2.0f;
        desc.LinearDamping = 0.0f;
        desc.AngularDamping = 0.0f;
        desc.Shape.Kind = Kite::PhysicsShapeKind::Sphere;
        desc.Shape.Radius = 1.0f;
        const auto handle = physics.CreateBody(desc);
        KITE_TEST_CHECK(!handle.IsInvalid());

        // Immediate linear impulse: p = m*v -> v = (10/2, 0, 0) = (5, 0, 0).
        physics.AddLinearImpulse(handle, glm::vec3(10.0f, 0.0f, 0.0f));
        KITE_TEST_CHECK(std::abs(physics.GetLinearVelocity(handle).x - 5.0f) < 1e-4f);

        // Immediate angular impulse + GetPointVelocity check.
        physics.AddAngularImpulse(handle, glm::vec3(0.0f, 4.0f, 0.0f));
        const glm::vec3 lin = physics.GetLinearVelocity(handle);
        const glm::vec3 ang = physics.GetAngularVelocity(handle);
        KITE_TEST_CHECK(ang.y > 0.5f);
        const glm::vec3 probePoint = physics.GetBodyPosition(handle) + glm::vec3(0.0f, 0.0f, 1.0f);
        const glm::vec3 expectedPointVel = lin + glm::cross(ang, probePoint - physics.GetCenterOfMassPosition(handle));
        KITE_TEST_CHECK(glm::length(physics.GetPointVelocity(handle, probePoint) - expectedPointVel) < 1e-4f);

        // Immediate force + torque over a step.
        physics.SetLinearVelocity(handle, glm::vec3(0.0f));
        physics.SetAngularVelocity(handle, glm::vec3(0.0f));
        physics.AddForce(handle, glm::vec3(0.0f, 20.0f, 0.0f));
        physics.AddTorque(handle, glm::vec3(0.0f, 0.0f, 5.0f));
        physics.AddForceAtPosition(handle, glm::vec3(10.0f, 0.0f, 0.0f), physics.GetCenterOfMassPosition(handle) + glm::vec3(0.0f, 1.0f, 0.0f));
        physics.Step(Kite::Timestep(1.0f / 60.0f), 1);
        KITE_TEST_CHECK(physics.GetLinearVelocity(handle).y > 0.05f);
        KITE_TEST_CHECK(physics.GetLinearVelocity(handle).x > 0.02f);
        KITE_TEST_CHECK(physics.GetAngularVelocity(handle).z != 0.0f);

        // Dormancy-safe queued variants & non-finite guard.
        const float nanVal = std::numeric_limits<float>::quiet_NaN();
        physics.AddForce(handle, glm::vec3(nanVal, 0.0f, 0.0f));
        physics.QueueForce(handle, glm::vec3(nanVal, 0.0f, 0.0f));
        KITE_TEST_CHECK(physics.GetPendingImpulseCount() == 0);

        KITE_TEST_CHECK(physics.SetBodyInSimulation(handle, false));
        physics.SetLinearVelocity(handle, glm::vec3(0.0f));
        physics.SetAngularVelocity(handle, glm::vec3(0.0f));

        physics.QueueForce(handle, glm::vec3(0.0f, 10.0f, 0.0f));
        physics.QueueForceAtPosition(handle, glm::vec3(5.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        physics.QueueTorque(handle, glm::vec3(0.0f, 4.0f, 0.0f));
        physics.QueueLinearImpulse(handle, glm::vec3(4.0f, 0.0f, 0.0f));
        physics.QueueImpulseAtPosition(handle, glm::vec3(2.0f, 0.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f));
        physics.QueueAngularImpulse(handle, glm::vec3(1.0f, 0.0f, 0.0f));
        KITE_TEST_CHECK(physics.GetPendingImpulseCount() == 6);

        // Immediate calls while detached must defer safely without asserting.
        physics.AddForce(handle, glm::vec3(0.0f, 0.0f, 6.0f));
        KITE_TEST_CHECK(physics.GetPendingImpulseCount() == 7);

        physics.Step(Kite::Timestep(1.0f / 60.0f), 1);
        KITE_TEST_CHECK(physics.GetPendingImpulseCount() == 7);

        KITE_TEST_CHECK(physics.SetBodyInSimulation(handle, true));
        physics.Step(Kite::Timestep(1.0f / 60.0f), 1);
        KITE_TEST_CHECK(physics.GetPendingImpulseCount() == 0);
        KITE_TEST_CHECK(glm::length(physics.GetLinearVelocity(handle)) > 1.0f);
        KITE_TEST_CHECK(glm::length(physics.GetAngularVelocity(handle)) > 0.1f);

        std::cout << "[PASS] TestForceTorqueImpulseAndDormancySafeQueues" << std::endl;
    }

    class PhysicsApiProbeScript final : public Kite::ScriptableEntity {
    public:
        static_assert(Kite::KITE_SCRIPT_ABI_VERSION == 5, "M27 must preserve KITE_SCRIPT_ABI_VERSION == 5");
        bool Verified = false;

        void OnFixedUpdate(Kite::Timestep) override {
            SetLinearVelocity(glm::vec3(0.0f));
            SetAngularVelocity(glm::vec3(0.0f));
            AddImpulse(glm::vec3(8.0f, 0.0f, 0.0f));
            const glm::vec3 vAfterImp = GetLinearVelocity();
            AddAngularImpulse(glm::vec3(0.0f, 2.0f, 0.0f));
            const glm::vec3 wAfterImp = GetAngularVelocity();
            AddForce(glm::vec3(0.0f, 10.0f, 0.0f));
            AddTorque(glm::vec3(0.0f, 0.0f, 3.0f));
            AddForceAtPosition(glm::vec3(2.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            AddImpulseAtPosition(glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f));
            const glm::vec3 ptVel = GetPointVelocity(glm::vec3(0.0f, 0.0f, 1.0f));
            Verified = (vAfterImp.x > 3.5f) && (wAfterImp.y > 0.2f) && (glm::length(ptVel) > 3.5f);
        }
    };

    void TestScriptableEntityPhysicsHelpersAndABIv5() {
        std::cout << "[RUN] TestScriptableEntityPhysicsHelpersAndABIv5..." << std::endl;
        Kite::PhysicsSettings settings;
        settings.Gravity = glm::vec3(0.0f);
        Kite::PhysicsScene physics(settings);
        Kite::Scene scene;

        Kite::Entity actor = scene.CreateEntity("ScriptedMover");
        auto& rb = actor.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Dynamic);
        rb.Mass = 2.0f;
        rb.LinearDamping = 0.0f;
        rb.AngularDamping = 0.0f;
        actor.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Sphere).Radius = 1.0f;

        auto& scripts = actor.AddComponent<Kite::ScriptStackComponent>();
        scripts.AddScript<PhysicsApiProbeScript>("PhysicsApiProbeScript");

        scene.OnRuntimeStart(&physics);
        scene.ExecuteFixedControlsPhase(Kite::Timestep(1.0f / 60.0f), &physics);
        auto* probePtr = dynamic_cast<PhysicsApiProbeScript*>(
            actor.GetComponent<Kite::ScriptStackComponent>().Slots.front().GetInstance());
        KITE_TEST_CHECK(probePtr != nullptr && probePtr->Verified);

        probePtr->TeleportLocal(glm::vec3(10.0f, 5.0f, -3.0f));
        KITE_TEST_CHECK(glm::length(actor.GetComponent<Kite::TransformComponent>().Translation - glm::vec3(10.0f, 5.0f, -3.0f)) < 1e-4f);
        KITE_TEST_CHECK(glm::length(probePtr->GetLinearVelocity()) < 1e-4f);

        scene.OnRuntimeStop();
        std::cout << "[PASS] TestScriptableEntityPhysicsHelpersAndABIv5" << std::endl;
    }

    bool BitEqualVec3(const glm::vec3& a, const glm::vec3& b) {
        return std::memcmp(&a, &b, sizeof(glm::vec3)) == 0;
    }

    bool BitEqualQuat(const glm::quat& a, const glm::quat& b) {
        return std::memcmp(&a, &b, sizeof(glm::quat)) == 0;
    }

    struct BodySnapshot {
        glm::vec3 Pos{ 0.0f };
        glm::quat Rot{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec3 LinVel{ 0.0f };
        glm::vec3 AngVel{ 0.0f };
    };

    std::vector<Kite::PhysicsBodyHandle> BuildDeterministicSceneFixture(Kite::PhysicsScene& physics) {
        std::vector<Kite::PhysicsBodyHandle> dynamicHandles;

        Kite::BoxBodyProps floorProps;
        floorProps.Position = glm::vec3(0.0f, -0.5f, 0.0f);
        floorProps.HalfExtent = glm::vec3(30.0f, 0.5f, 30.0f);
        floorProps.IsDynamic = false;
        KITE_TEST_CHECK(!physics.CreateBox(floorProps).IsInvalid());

        Kite::BoxBodyProps rampProps;
        rampProps.Position = glm::vec3(0.0f, 1.5f, 0.0f);
        rampProps.HalfExtent = glm::vec3(4.0f, 0.25f, 3.0f);
        rampProps.Rotation = glm::angleAxis(glm::radians(14.0f), glm::vec3(0.0f, 0.0f, 1.0f));
        rampProps.IsDynamic = false;
        KITE_TEST_CHECK(!physics.CreateBox(rampProps).IsInvalid());

        for (int i = 0; i < 5; ++i) {
            Kite::BoxBodyProps box;
            box.Position = glm::vec3(-1.5f + 0.12f * static_cast<float>(i), 2.8f + 1.05f * static_cast<float>(i), 0.0f);
            box.HalfExtent = glm::vec3(0.45f, 0.45f, 0.45f);
            box.IsDynamic = true;
            box.Mass = 2.0f + 0.5f * static_cast<float>(i);
            box.Friction = 0.6f;
            box.Restitution = 0.1f;
            box.AllowSleeping = false;
            const auto h = physics.CreateBox(box);
            KITE_TEST_CHECK(!h.IsInvalid());
            dynamicHandles.emplace_back(h.GetIndexAndSequenceNumber());
        }

        Kite::SphereBodyProps sphere;
        sphere.Position = glm::vec3(-2.5f, 5.0f, 0.4f);
        sphere.Radius = 0.5f;
        sphere.IsDynamic = true;
        sphere.Mass = 3.0f;
        sphere.Restitution = 0.35f;
        sphere.AllowSleeping = false;
        const auto sphereHandle = physics.CreateSphere(sphere);
        KITE_TEST_CHECK(!sphereHandle.IsInvalid());
        dynamicHandles.emplace_back(sphereHandle.GetIndexAndSequenceNumber());

        Kite::BoxBodyProps anchor;
        anchor.Position = glm::vec3(3.0f, 5.0f, 0.0f);
        anchor.HalfExtent = glm::vec3(0.25f);
        anchor.IsDynamic = false;
        const auto anchorHandle = physics.CreateBox(anchor);
        KITE_TEST_CHECK(!anchorHandle.IsInvalid());

        Kite::BoxBodyProps pendulum;
        pendulum.Position = glm::vec3(4.2f, 5.0f, 0.0f);
        pendulum.HalfExtent = glm::vec3(0.8f, 0.2f, 0.2f);
        pendulum.IsDynamic = true;
        pendulum.Mass = 2.5f;
        pendulum.AllowSleeping = false;
        const auto pendulumHandle = physics.CreateBox(pendulum);
        KITE_TEST_CHECK(!pendulumHandle.IsInvalid());
        dynamicHandles.emplace_back(pendulumHandle.GetIndexAndSequenceNumber());

        Kite::HingeConstraintDesc hinge;
        hinge.BodyA = Kite::PhysicsBodyHandle{ anchorHandle.GetIndexAndSequenceNumber() };
        hinge.BodyB = Kite::PhysicsBodyHandle{ pendulumHandle.GetIndexAndSequenceNumber() };
        hinge.WorldAnchorA = glm::vec3(3.0f, 5.0f, 0.0f);
        hinge.WorldAnchorB = glm::vec3(3.0f, 5.0f, 0.0f);
        hinge.WorldHingeAxisA = glm::vec3(0.0f, 0.0f, 1.0f);
        hinge.WorldNormalAxisA = glm::vec3(1.0f, 0.0f, 0.0f);
        hinge.WorldHingeAxisB = glm::vec3(0.0f, 0.0f, 1.0f);
        hinge.WorldNormalAxisB = glm::vec3(1.0f, 0.0f, 0.0f);
        KITE_TEST_CHECK(physics.CreateHingeConstraint(hinge).IsValid());

        return dynamicHandles;
    }

    std::vector<BodySnapshot> CaptureBodySnapshots(const Kite::PhysicsScene& physics,
                                                   const std::vector<Kite::PhysicsBodyHandle>& handles) {
        std::vector<BodySnapshot> out;
        out.reserve(handles.size());
        for (const auto& h : handles) {
            BodySnapshot s;
            s.Pos = physics.GetBodyPosition(h);
            s.Rot = physics.GetBodyRotation(h);
            s.LinVel = physics.GetLinearVelocity(h);
            s.AngVel = physics.GetAngularVelocity(h);
            out.push_back(s);
        }
        return out;
    }

    void TestDeterministicReplayAndStateRecorder() {
        std::cout << "[RUN] TestDeterministicReplayAndStateRecorder..." << std::endl;
        Kite::PhysicsSettings settings;
        KITE_TEST_CHECK(settings.DeterministicSimulation);
        KITE_TEST_CHECK(Kite::PhysicsScene::IsDeterministicBuildEnabled());

        std::vector<Kite::u8> snapshotBytes;
        std::vector<BodySnapshot> run1Final;

        {
            Kite::PhysicsScene physicsA(settings);
            const auto handlesA = BuildDeterministicSceneFixture(physicsA);
            KITE_TEST_CHECK(!physicsA.RestoreState({}));

            for (int tick = 0; tick < 120; ++tick) {
                physicsA.Step(Kite::Timestep(1.0f / 60.0f), 1);
            }
            KITE_TEST_CHECK(physicsA.SaveState(snapshotBytes));
            KITE_TEST_CHECK(!snapshotBytes.empty());

            for (int tick = 120; tick < 240; ++tick) {
                physicsA.Step(Kite::Timestep(1.0f / 60.0f), 1);
            }
            run1Final = CaptureBodySnapshots(physicsA, handlesA);

            KITE_TEST_CHECK(physicsA.RestoreState(snapshotBytes));
            for (int tick = 120; tick < 240; ++tick) {
                physicsA.Step(Kite::Timestep(1.0f / 60.0f), 1);
            }
            const auto replayFinal = CaptureBodySnapshots(physicsA, handlesA);
            KITE_TEST_CHECK(replayFinal.size() == run1Final.size());
            for (size_t i = 0; i < run1Final.size(); ++i) {
                KITE_TEST_CHECK(BitEqualVec3(run1Final[i].Pos, replayFinal[i].Pos));
                KITE_TEST_CHECK(BitEqualQuat(run1Final[i].Rot, replayFinal[i].Rot));
                KITE_TEST_CHECK(BitEqualVec3(run1Final[i].LinVel, replayFinal[i].LinVel));
                KITE_TEST_CHECK(BitEqualVec3(run1Final[i].AngVel, replayFinal[i].AngVel));
            }
        }

        // Independent PhysicsScene instance must also match tick 240 bit-identically.
        {
            Kite::PhysicsScene physicsB(settings);
            const auto handlesB = BuildDeterministicSceneFixture(physicsB);
            for (int tick = 0; tick < 240; ++tick) {
                physicsB.Step(Kite::Timestep(1.0f / 60.0f), 1);
            }
            const auto runBFinal = CaptureBodySnapshots(physicsB, handlesB);
            KITE_TEST_CHECK(runBFinal.size() == run1Final.size());
            for (size_t i = 0; i < run1Final.size(); ++i) {
                KITE_TEST_CHECK(BitEqualVec3(run1Final[i].Pos, runBFinal[i].Pos));
                KITE_TEST_CHECK(BitEqualQuat(run1Final[i].Rot, runBFinal[i].Rot));
                KITE_TEST_CHECK(BitEqualVec3(run1Final[i].LinVel, runBFinal[i].LinVel));
                KITE_TEST_CHECK(BitEqualVec3(run1Final[i].AngVel, runBFinal[i].AngVel));
            }
        }

        // Cross-Scene reversed entity creation order must stay bit-identical when UUIDs match.
        {
            auto buildOrderSensitiveScene = [&](Kite::Scene& scene, bool reverseOrder) {
                struct Spec {
                    Kite::UUID Id;
                    std::string Name;
                    glm::vec3 Pos;
                    glm::vec3 HalfExtent;
                    Kite::BodyMotionType Motion;
                };
                std::vector<Spec> specs = {
                    { Kite::UUID(9001u), "Floor", glm::vec3(0.0f, -0.5f, 0.0f), glm::vec3(20.0f, 0.5f, 20.0f), Kite::BodyMotionType::Static },
                    { Kite::UUID(9002u), "Stack0", glm::vec3(0.0f, 1.5f, 0.0f), glm::vec3(0.5f), Kite::BodyMotionType::Dynamic },
                    { Kite::UUID(9003u), "Stack1", glm::vec3(0.15f, 2.7f, -0.05f), glm::vec3(0.5f), Kite::BodyMotionType::Dynamic },
                    { Kite::UUID(9004u), "Stack2", glm::vec3(-0.1f, 3.9f, 0.08f), glm::vec3(0.5f), Kite::BodyMotionType::Dynamic },
                };
                if (reverseOrder) {
                    std::reverse(specs.begin(), specs.end());
                }
                for (const auto& s : specs) {
                    Kite::Entity e = scene.CreateEntityWithUUID(s.Id, s.Name);
                    auto& tc = e.GetComponent<Kite::TransformComponent>();
                    tc.Translation = s.Pos;
                    auto& rb = e.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, s.Motion);
                    rb.Mass = 2.0f;
                    rb.AllowSleeping = false;
                    auto& cs = e.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box);
                    cs.Friction = 0.5f;
                    cs.HalfExtent = s.HalfExtent;
                }
            };

            Kite::Scene sceneFwd;
            Kite::Scene sceneRev;
            buildOrderSensitiveScene(sceneFwd, false);
            buildOrderSensitiveScene(sceneRev, true);

            Kite::PhysicsScene physFwd(settings);
            Kite::PhysicsScene physRev(settings);
            sceneFwd.OnRuntimeStart(&physFwd);
            sceneRev.OnRuntimeStart(&physRev);

            for (int tick = 0; tick < 120; ++tick) {
                sceneFwd.ExecuteFixedTick(Kite::Timestep(1.0f / 60.0f), &physFwd);
                sceneRev.ExecuteFixedTick(Kite::Timestep(1.0f / 60.0f), &physRev);
            }

            for (Kite::u64 uid = 9002u; uid <= 9004u; ++uid) {
                Kite::Entity ef = sceneFwd.GetEntityByUUID(Kite::UUID(uid));
                Kite::Entity er = sceneRev.GetEntityByUUID(Kite::UUID(uid));
                KITE_TEST_CHECK(ef && er);
                const auto& tf = ef.GetComponent<Kite::TransformComponent>();
                const auto& tr = er.GetComponent<Kite::TransformComponent>();
                KITE_TEST_CHECK(BitEqualVec3(tf.Translation, tr.Translation));
                KITE_TEST_CHECK(BitEqualQuat(tf.Rotation, tr.Rotation));
                const auto hf = ef.GetComponent<Kite::RigidBody3D>().RuntimeBodyID;
                const auto hr = er.GetComponent<Kite::RigidBody3D>().RuntimeBodyID;
                KITE_TEST_CHECK(BitEqualVec3(physFwd.GetLinearVelocity(hf), physRev.GetLinearVelocity(hr)));
                KITE_TEST_CHECK(BitEqualVec3(physFwd.GetAngularVelocity(hf), physRev.GetAngularVelocity(hr)));
            }

            sceneFwd.OnRuntimeStop();
            sceneRev.OnRuntimeStop();
        }

        std::cout << "[PASS] TestDeterministicReplayAndStateRecorder" << std::endl;
    }

    void TestLargeWorldCoordinatePrecision() {
        std::cout << "[RUN] TestLargeWorldCoordinatePrecision..." << std::endl;
        Kite::PhysicsSettings settings;
        Kite::PhysicsScene physics(settings);

        const glm::vec3 worldBase(2048.0f, 10.0f, -2048.0f);
        Kite::BoxBodyProps floorProps;
        floorProps.Position = worldBase;
        floorProps.HalfExtent = glm::vec3(15.0f, 0.5f, 15.0f);
        floorProps.IsDynamic = false;
        KITE_TEST_CHECK(!physics.CreateBox(floorProps).IsInvalid());

        Kite::SphereBodyProps ballProps;
        ballProps.Position = worldBase + glm::vec3(0.0f, 2.0f, 0.0f);
        ballProps.Radius = 0.5f;
        ballProps.IsDynamic = true;
        ballProps.Mass = 1.5f;
        const auto ball = physics.CreateSphere(ballProps);
        KITE_TEST_CHECK(!ball.IsInvalid());

        for (int tick = 0; tick < 90; ++tick) {
            physics.Step(Kite::Timestep(1.0f / 60.0f), 1);
        }

        const glm::vec3 settled = physics.GetBodyPosition(ball);
        KITE_TEST_CHECK(std::abs(settled.y - (worldBase.y + 1.0f)) < 0.05f);

        Kite::RayCastHit hit;
        const bool rayHit = physics.CastRay(
            worldBase + glm::vec3(0.0f, 5.0f, 0.0f),
            glm::vec3(0.0f, -1.0f, 0.0f),
            10.0f,
            hit);
        KITE_TEST_CHECK(rayHit);
        KITE_TEST_CHECK(hit.HitBodyID == ball);
        KITE_TEST_CHECK(glm::distance(hit.Position, settled + glm::vec3(0.0f, 0.5f, 0.0f)) < 0.05f);

        if (Kite::PhysicsScene::IsDoublePrecisionEnabled()) {
            const glm::vec3 farBase(100000.0f, 10.0f, -100000.0f);
            Kite::BoxBodyProps farFloor;
            farFloor.Position = farBase;
            farFloor.HalfExtent = glm::vec3(15.0f, 0.5f, 15.0f);
            farFloor.IsDynamic = false;
            KITE_TEST_CHECK(!physics.CreateBox(farFloor).IsInvalid());

            Kite::SphereBodyProps farBallProps;
            farBallProps.Position = farBase + glm::vec3(0.0f, 2.0f, 0.0f);
            farBallProps.Radius = 0.5f;
            farBallProps.IsDynamic = true;
            farBallProps.Mass = 1.5f;
            const auto farBall = physics.CreateSphere(farBallProps);
            KITE_TEST_CHECK(!farBall.IsInvalid());
            for (int tick = 0; tick < 90; ++tick) {
                physics.Step(Kite::Timestep(1.0f / 60.0f), 1);
            }
            const glm::vec3 farSettled = physics.GetBodyPosition(farBall);
            KITE_TEST_CHECK(std::abs(farSettled.y - (farBase.y + 1.0f)) < 0.03f);
            Kite::RayCastHit farHit;
            KITE_TEST_CHECK(physics.CastRay(
                farBase + glm::vec3(0.0f, 5.0f, 0.0f),
                glm::vec3(0.0f, -1.0f, 0.0f),
                10.0f,
                farHit));
            KITE_TEST_CHECK(farHit.HitBodyID == farBall);
        }

        std::cout << "[PASS] TestLargeWorldCoordinatePrecision (DoublePrecision="
                  << (Kite::PhysicsScene::IsDoublePrecisionEnabled() ? "ON" : "OFF") << ")" << std::endl;
    }

} // namespace

int main() {
    Kite::JobSystem::Init(2);
    Kite::PhysicsEngine::Init();

    TestCCDThinWallAntiTunneling();
    TestAllowedDOFsAxisLockingAndNoneSafety();
    TestCenterOfMassOffsetAndRotation();
    TestVelocityClampsAllowSleepingAndSerialization();
    TestForceTorqueImpulseAndDormancySafeQueues();
    TestScriptableEntityPhysicsHelpersAndABIv5();
    TestDeterministicReplayAndStateRecorder();
    TestLargeWorldCoordinatePrecision();

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();

    if (g_Failures != 0) {
        std::cerr << "Test_PhysicsSimulationCorrectness FAILED with " << g_Failures << " error(s)." << std::endl;
        return 1;
    }
    std::cout << "ALL PhysicsSimulationCorrectnessTests PASSED." << std::endl;
    return 0;
}
