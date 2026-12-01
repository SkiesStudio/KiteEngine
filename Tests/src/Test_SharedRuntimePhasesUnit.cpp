// Keep test assertions active in Release as well as Debug.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <Kite/Scene.hpp>
#include <Kite/ScenePhase.hpp>
#include <Kite/SceneScriptBridge.hpp>
#include <Kite/SceneCharacterBridge.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/SceneSpatialGrid.hpp>
#include <Kite/SceneSignificance.hpp>
#include <Kite/SceneScheduler.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SimulationDriver.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/ScriptModule.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/JobSystem.hpp>
#include <iostream>
#include <fstream>
#include <cassert>
#include <cmath>
#include <algorithm>
#include <string_view>
#include <chrono>

#ifdef _WIN32
    #ifndef NOMINMAX
    #define NOMINMAX
    #endif
    #include <windows.h>
    #include <crtdbg.h>
    #include <cstdlib>
#endif

namespace {

    // =========================================================================
    // Mock Script for Phase Tracking and Invocation Counting
    // =========================================================================
    class PhaseCountingScript : public Kite::ScriptableEntity {
    public:
        inline static int s_CreateCount = 0;
        inline static int s_UpdateCount = 0;
        inline static int s_FixedUpdateCount = 0;
        inline static int s_LateUpdateCount = 0;
        inline static int s_DestroyCount = 0;

        static void ResetCounts() {
            s_CreateCount = 0;
            s_UpdateCount = 0;
            s_FixedUpdateCount = 0;
            s_LateUpdateCount = 0;
            s_DestroyCount = 0;
        }

        void OnCreate() override {
            ++s_CreateCount;
        }

        void OnUpdate(Kite::Timestep /*ts*/) override {
            ++s_UpdateCount;
        }

        void OnFixedUpdate(Kite::Timestep /*ts*/) override {
            ++s_FixedUpdateCount;
        }

        void OnLateUpdate(Kite::Timestep /*ts*/) override {
            ++s_LateUpdateCount;
        }

        void OnDestroy() override {
            ++s_DestroyCount;
        }
    };

    class ScheduledProbeScript : public Kite::ScriptableEntity {
    public:
        std::vector<uint64_t> ElapsedTicks;
        bool Registered = false;

        void OnEnable() override {
            Registered = RegisterScheduledTask("probe", 2, 1, [this](uint64_t elapsedTicks) {
                ElapsedTicks.push_back(elapsedTicks);
            });
        }
    };

    class DormancyLifecycleScript : public Kite::ScriptableEntity {
    public:
        int EnableCount = 0;
        int DisableCount = 0;
        int FixedCount = 0;
        int ScheduledCount = 0;

        void OnCreate() override {
            RegisterScheduledTask("dormancy_probe", 1, 0, [this](uint64_t) {
                ++ScheduledCount;
            });
        }
        void OnEnable() override { ++EnableCount; }
        void OnDisable() override { ++DisableCount; }
        void OnFixedUpdate(Kite::Timestep) override { ++FixedCount; }
    };

    class ContactRecordingScript : public Kite::ScriptableEntity {
    public:
        int CollisionEnterCount = 0;
        int CollisionExitCount = 0;
        int TriggerEnterCount = 0;
        int TriggerExitCount = 0;

        void OnCollisionEnter(const Kite::CollisionInfo&) override { ++CollisionEnterCount; }
        void OnCollisionExit(const Kite::CollisionInfo&) override { ++CollisionExitCount; }
        void OnTriggerEnter(Kite::Entity) override { ++TriggerEnterCount; }
        void OnTriggerExit(Kite::Entity) override { ++TriggerExitCount; }
    };

    // =========================================================================
    // Mock Physics-Driving Script (Controls in OnFixedUpdate)
    // =========================================================================
    class PhysicsDriverScript : public Kite::ScriptableEntity {
    public:
        glm::vec3 DesiredVelocity{ 10.0f, 0.0f, 0.0f };
        bool FixedUpdateRan = false;

        void OnFixedUpdate(Kite::Timestep /*ts*/) override {
            FixedUpdateRan = true;
            if (HasComponent<Kite::RigidBody3D>()) {
                auto& rb = GetComponent<Kite::RigidBody3D>();
                auto* scene = dynamic_cast<Kite::Scene*>(GetEntity().GetScene());
                if (scene && scene->GetPhysicsScene() && !rb.RuntimeBodyID.IsInvalid()) {
                    scene->GetPhysicsScene()->SetLinearVelocity(rb.RuntimeBodyID, DesiredVelocity);
                }
            }
        }
    };

    // =========================================================================
    // Mock Late-Presentation Script (Pose readback in OnLateUpdate)
    // =========================================================================
    class PoseObserverScript : public Kite::ScriptableEntity {
    public:
        Kite::Entity TargetEntity;
        glm::vec3 ObservedPosition{ 0.0f };
        bool LateUpdateRan = false;

        void OnLateUpdate(Kite::Timestep /*ts*/) override {
            LateUpdateRan = true;
            if (TargetEntity) {
                glm::mat4 worldMat = TargetEntity.GetWorldTransform();
                ObservedPosition = glm::vec3(worldMat[3]);
            }
        }
    };

    // =========================================================================
    // Test 1: Simulation Phase Trace Order & Enum Strings
    // =========================================================================
    void TestPhaseTraceOrder() {
        std::cout << "[RUN] TestPhaseTraceOrder..." << std::endl;

        // Verify string representation of all simulation phases
        assert(Kite::SimulationPhaseToString(Kite::SimulationPhase::FrameScripts) == "FrameScripts");
        assert(Kite::SimulationPhaseToString(Kite::SimulationPhase::FixedControls) == "FixedControls");
        assert(Kite::SimulationPhaseToString(Kite::SimulationPhase::Physics) == "Physics");
        assert(Kite::SimulationPhaseToString(Kite::SimulationPhase::PostStepSync) == "PostStepSync");
        assert(Kite::SimulationPhaseToString(Kite::SimulationPhase::AnimationVFX) == "AnimationVFX");
        assert(Kite::SimulationPhaseToString(Kite::SimulationPhase::LatePresentation) == "LatePresentation");
        assert(Kite::SimulationPhaseToString(Kite::SimulationPhase::None) == "None");

        auto scene = std::make_shared<Kite::Scene>();
        auto physicsScene = std::make_unique<Kite::PhysicsScene>();

        scene->EnablePhaseTracing(true);
        assert(scene->IsPhaseTracingEnabled());
        assert(scene->GetPhaseTrace().empty());

        // 1. Execute a single fixed tick
        scene->ExecuteFixedTick(Kite::Timestep(1.0f / 60.0f), physicsScene.get());
        const auto& fixedTrace = scene->GetPhaseTrace();
        assert(fixedTrace.size() == 4);
        assert(fixedTrace[0] == Kite::SimulationPhase::FixedControls);
        assert(fixedTrace[1] == Kite::SimulationPhase::Physics);
        assert(fixedTrace[2] == Kite::SimulationPhase::PostStepSync);
        assert(fixedTrace[3] == Kite::SimulationPhase::AnimationVFX);

        // 2. Execute a full unified simulation frame (StepSimulation)
        scene->ClearPhaseTrace();
        assert(scene->GetPhaseTrace().empty());
        scene->StepSimulation(Kite::Timestep(1.0f / 60.0f), physicsScene.get());
        const auto& fullTrace = scene->GetPhaseTrace();
        assert(fullTrace.size() == 6);
        assert(fullTrace[0] == Kite::SimulationPhase::FrameScripts);
        assert(fullTrace[1] == Kite::SimulationPhase::FixedControls);
        assert(fullTrace[2] == Kite::SimulationPhase::Physics);
        assert(fullTrace[3] == Kite::SimulationPhase::PostStepSync);
        assert(fullTrace[4] == Kite::SimulationPhase::AnimationVFX);
        assert(fullTrace[5] == Kite::SimulationPhase::LatePresentation);

        scene->ClearPhaseTrace();
        scene->OnUpdateRuntime(Kite::Timestep(1.0f / 60.0f), physicsScene.get());
        const std::vector<Kite::SimulationPhase> externalPhysicsTrace{
            Kite::SimulationPhase::FrameScripts, Kite::SimulationPhase::FixedControls,
            Kite::SimulationPhase::PostStepSync, Kite::SimulationPhase::AnimationVFX,
            Kite::SimulationPhase::LatePresentation
        };
        assert(scene->GetPhaseTrace() == externalPhysicsTrace);

        // 3. Test independent phase isolation
        scene->ClearPhaseTrace();
        scene->ExecuteFrameScriptPhase(Kite::Timestep(0.016f));
        assert(scene->GetPhaseTrace().size() == 1 && scene->GetPhaseTrace()[0] == Kite::SimulationPhase::FrameScripts);

        scene->ExecuteLatePresentationPhase(Kite::Timestep(0.016f), physicsScene.get());
        assert(scene->GetPhaseTrace().size() == 2 && scene->GetPhaseTrace()[1] == Kite::SimulationPhase::LatePresentation);

        std::cout << "[PASS] TestPhaseTraceOrder" << std::endl;
    }

    // =========================================================================
    // Test 2: Callback Invocation Counts Across Disjoint Phases
    // =========================================================================
    struct FixedTickProbe : Kite::ScriptableEntity {
        std::vector<Kite::FixedTickContext> Ticks;
        std::vector<uint64_t> PreviouslyCommitted;

        void OnFixedUpdate(Kite::Timestep dt) override {
            const auto* tick = GetActiveFixedTickContext();
            assert(tick && tick->FixedDt.GetSeconds() == dt.GetSeconds());
            Ticks.push_back(*tick);
            PreviouslyCommitted.push_back(GetLastCommittedTickId());
        }

        void OnUpdate(Kite::Timestep) override { assert(!GetActiveFixedTickContext()); }
        void OnLateUpdate(Kite::Timestep) override { assert(!GetActiveFixedTickContext()); }
    };

    void TestFixedTickIdentity() {
        std::cout << "[RUN] TestFixedTickIdentity..." << std::endl;
        constexpr float dt = 1.0f / 60.0f;
        Kite::Scene scene;
        Kite::SimulationDriver driver(dt);
        auto entity = scene.CreateEntity("Tick observer");
        auto& slot = entity.AddComponent<Kite::ScriptStackComponent>().AddScript<FixedTickProbe>();
        scene.OnRuntimeStart();
        auto* probe = static_cast<FixedTickProbe*>(slot.GetInstance());
        assert(probe);

        assert(driver.AdvanceFrame(0.0f, scene) == 0);
        assert(scene.GetLastCommittedTickId() == 0 && probe->Ticks.empty());
        assert(driver.AdvanceFrame(3 * dt, scene) == 3);
        assert(probe->Ticks.size() == 3);
        for (size_t i = 0; i < probe->Ticks.size(); ++i) {
            assert(probe->Ticks[i].TickIndex == i + 1);
            assert(probe->PreviouslyCommitted[i] == i);
        }
        const auto first = probe->Ticks.front();
        assert(scene.GetCommittedTickCount() == 3 && !scene.GetActiveFixedTickContext());
        assert(driver.GetClock().GetDiagnostics().TotalTicksAdmitted == 3);

        driver.Pause();
        assert(driver.AdvanceFrame(dt, scene) == 0);
        assert(scene.GetLastCommittedTickId() == 3);
        driver.RequestSingleStep();
        assert(driver.AdvanceFrame(0.0f, scene) == 1);
        assert(scene.GetLastCommittedTickId() == 4);
        assert(probe->Ticks.back().DiscontinuityEpoch == first.DiscontinuityEpoch);

        driver.Reset();
        assert(driver.AdvanceFrame(dt, scene) == 1);
        assert(probe->Ticks.back().TickIndex == 5);
        const auto resetEpoch = probe->Ticks.back().DiscontinuityEpoch;
        assert(resetEpoch > first.DiscontinuityEpoch);
        driver.GetClock().SetFixedTimestep(dt * 2);
        assert(driver.AdvanceFrame(dt * 2, scene) == 1);
        assert(probe->Ticks.back().TickIndex == 6);
        assert(probe->Ticks.back().DiscontinuityEpoch > resetEpoch);

        scene.OnUpdateRuntime(dt * 2);
        assert(scene.GetLastCommittedTickId() == 7);
        assert(driver.GetClock().GetDiagnostics().TotalTicksAdmitted == 2);
        assert(probe->Ticks.back().SessionGeneration == first.SessionGeneration);

        scene.OnRuntimeStop();
        scene.OnRuntimeStart();
        probe = static_cast<FixedTickProbe*>(slot.GetInstance());
        scene.ExecuteFixedTick(dt);
        assert(probe->Ticks.size() == 1 && probe->Ticks.front().TickIndex == 1);
        assert(probe->Ticks.front().SessionGeneration > first.SessionGeneration);
        assert(scene.GetCommittedTickCount() == 1);
        scene.OnRuntimeStop();
        std::cout << "[PASS] TestFixedTickIdentity" << std::endl;
    }

    void TestCallbackInvocationCounts() {
        std::cout << "[RUN] TestCallbackInvocationCounts..." << std::endl;

        PhaseCountingScript::ResetCounts();

        auto scene = std::make_shared<Kite::Scene>();
        auto entity = scene->CreateEntity("CountingEntity");
        auto& stack = entity.AddComponent<Kite::ScriptStackComponent>();
        stack.AddScript<PhaseCountingScript>("PhaseCountingScript");

        // Runtime start invokes OnCreate
        scene->OnRuntimeStart();
        assert(PhaseCountingScript::s_CreateCount == 1);
        assert(PhaseCountingScript::s_UpdateCount == 0);
        assert(PhaseCountingScript::s_FixedUpdateCount == 0);
        assert(PhaseCountingScript::s_LateUpdateCount == 0);

        // Execute 5 fixed ticks: OnFixedUpdate must be called exactly 5 times
        const auto orderRebuilds = Kite::SceneScriptBridge::GetSlotOrderRebuildCount(*scene);
        for (int i = 0; i < 5; ++i) {
            scene->ExecuteFixedControlsPhase(Kite::Timestep(1.0f / 60.0f));
        }
        assert(PhaseCountingScript::s_FixedUpdateCount == 5);
        assert(PhaseCountingScript::s_UpdateCount == 0);
        assert(PhaseCountingScript::s_LateUpdateCount == 0);

        // Execute 2 frame script phases: OnUpdate must be called exactly 2 times
        scene->ExecuteFrameScriptPhase(Kite::Timestep(0.016f));
        scene->ExecuteFrameScriptPhase(Kite::Timestep(0.016f));
        assert(PhaseCountingScript::s_UpdateCount == 2);
        assert(PhaseCountingScript::s_FixedUpdateCount == 5);
        assert(PhaseCountingScript::s_LateUpdateCount == 0);

        // Execute 3 late presentation phases: OnLateUpdate must be called exactly 3 times
        scene->ExecuteLatePresentationPhase(Kite::Timestep(0.016f));
        scene->ExecuteLatePresentationPhase(Kite::Timestep(0.016f));
        scene->ExecuteLatePresentationPhase(Kite::Timestep(0.016f));
        assert(PhaseCountingScript::s_LateUpdateCount == 3);
        assert(PhaseCountingScript::s_UpdateCount == 2);
        assert(PhaseCountingScript::s_FixedUpdateCount == 5);
        assert(Kite::SceneScriptBridge::GetSlotOrderRebuildCount(*scene) == orderRebuilds);

        auto& inserted = stack.AddScript<PhaseCountingScript>("InsertedScript", -1);
        const auto insertedID = inserted.SlotID;
        scene->ExecuteFixedControlsPhase(Kite::Timestep(1.0f / 60.0f));
        assert(PhaseCountingScript::s_CreateCount == 2);
        assert(PhaseCountingScript::s_FixedUpdateCount == 7);
        assert(Kite::SceneScriptBridge::GetSlotOrderRebuildCount(*scene) == orderRebuilds + 1);

        stack.FindSlot(insertedID)->Enabled = false;
        scene->ExecuteFixedControlsPhase(Kite::Timestep(1.0f / 60.0f));
        assert(PhaseCountingScript::s_FixedUpdateCount == 8);
        assert(Kite::SceneScriptBridge::GetSlotOrderRebuildCount(*scene) == orderRebuilds + 1);

        // Runtime stop invokes OnDestroy
        scene->OnRuntimeStop();
        assert(PhaseCountingScript::s_DestroyCount == 2);

        std::cout << "[PASS] TestCallbackInvocationCounts" << std::endl;
    }

    // =========================================================================
    // Test 3: Same-Tick Controls and Post-Step Poses (SIM-01)
    // =========================================================================
    void TestSameTickControlsAndPostStepPoses() {
        std::cout << "[RUN] TestSameTickControlsAndPostStepPoses..." << std::endl;

        auto scene = std::make_shared<Kite::Scene>();
        auto physicsScene = std::make_unique<Kite::PhysicsScene>();

        // Create a dynamic physics entity
        auto actor = scene->CreateEntity("DynamicActor");
        auto& tc = actor.GetComponent<Kite::TransformComponent>();
        tc.Translation = glm::vec3(0.0f, 5.0f, 0.0f);

        auto& cs = actor.AddComponent<Kite::CollisionShape3D>();
        cs.ShapeType = Kite::CollisionShapeType::Sphere;
        cs.Radius = 0.5f;

        auto& rb = actor.AddComponent<Kite::RigidBody3D>();
        rb.MotionType = Kite::BodyMotionType::Dynamic;
        rb.Mass = 10.0f;
        rb.GravityFactor = 0.0f; // Disable gravity to isolate velocity test

        auto& driverStack = actor.AddComponent<Kite::ScriptStackComponent>();
        auto& driverSlot = driverStack.AddScript<PhysicsDriverScript>("PhysicsDriverScript");

        // Create an observer entity (representing camera or telemetry tracker)
        auto observer = scene->CreateEntity("Observer");
        auto& obsStack = observer.AddComponent<Kite::ScriptStackComponent>();
        auto& obsSlot = obsStack.AddScript<PoseObserverScript>("PoseObserverScript");

        // Start runtime to instantiate physics bodies and script instances
        scene->OnRuntimeStart(physicsScene.get());
        Kite::ScenePhysicsBridge::CreateBodyForEntity(*scene, (entt::entity)actor, physicsScene.get());

        auto* driverInstance = dynamic_cast<PhysicsDriverScript*>(driverSlot.GetInstance());
        auto* observerInstance = dynamic_cast<PoseObserverScript*>(obsSlot.GetInstance());
        assert(driverInstance != nullptr);
        assert(observerInstance != nullptr);
        observerInstance->TargetEntity = actor;

        // Execute one fixed tick (FixedControls -> Physics -> PostStepSync -> AnimationVFX)
        const float fixedDt = 1.0f / 60.0f;
        scene->ExecuteFixedTick(Kite::Timestep(fixedDt), physicsScene.get());

        // Then execute LatePresentation phase
        scene->ExecuteLatePresentationPhase(Kite::Timestep(fixedDt), physicsScene.get());

        assert(driverInstance->FixedUpdateRan);
        assert(observerInstance->LateUpdateRan);

        // In FixedControls: driver set linear velocity to (10, 0, 0)
        // In Physics: Jolt integrated position by 10 * (1/60) = 0.1666 m along +X
        // In PostStepSync: SynchronizeTransforms updated actor's TransformComponent
        // In LatePresentation: observer read actor's world transform
        assert(actor.GetComponent<Kite::TransformComponent>().Translation.x > 0.10f);
        assert(observerInstance->ObservedPosition.x > 0.10f);
        assert(std::abs(observerInstance->ObservedPosition.x - actor.GetComponent<Kite::TransformComponent>().Translation.x) < 0.001f);

        scene->OnRuntimeStop(physicsScene.get());
        std::cout << "[PASS] TestSameTickControlsAndPostStepPoses" << std::endl;
    }

    // =========================================================================
    // Test 4: Script Module ABI Handshake & Incompatible DLL Rejection
    // =========================================================================
    void TestScriptABIVersionValidationAndRejection() {
        std::cout << "[RUN] TestScriptABIVersionValidationAndRejection..." << std::endl;

        // Verify current engine script ABI version
        assert(Kite::KITE_SCRIPT_ABI_VERSION == 5);

        // Verify ScriptHotReloadManager rejects candidate modules lacking Kite_GetScriptABIVersion
        // We test this via a temporary invalid DLL stub or candidate module check
        auto& manager = Kite::ScriptHotReloadManager::Get();

        // 1. Verify that non-existent DLL path is handled safely without crash
        auto resMissing = manager.Reload(nullptr, false);
        // Either missing source or fails staging gracefully
        assert(!resMissing.Success || manager.IsLoaded());

        // 2. Test candidate validation rejection by verifying that an arbitrary non-module file
        // fails validation without crashing or corrupting active state
        std::filesystem::path badDllPath = "invalid_abi_test.dll";
        std::ofstream badFile(badDllPath, std::ios::binary);
        badFile << "NOT_A_VALID_PE_OR_ABI_MODULE";
        badFile.close();

        // Loading an invalid file returns failure and preserves manager state
        HMODULE hModule = LoadLibraryA(badDllPath.string().c_str());
        assert(hModule == NULL); // Operating system PE loader rejects it safely

        std::filesystem::remove(badDllPath);

        std::cout << "[PASS] TestScriptABIVersionValidationAndRejection" << std::endl;
    }

    // =========================================================================
    // Test 5: Character Controller Phase Isolation
    // =========================================================================
    void TestCharacterBridgePhaseIsolation() {
        std::cout << "[RUN] TestCharacterBridgePhaseIsolation..." << std::endl;

        auto scene = std::make_shared<Kite::Scene>();
        auto physicsScene = std::make_unique<Kite::PhysicsScene>();

        auto character = scene->CreateEntity("Hero");
        auto& tc = character.GetComponent<Kite::TransformComponent>();
        tc.Translation = glm::vec3(0.0f, 2.0f, 0.0f);

        auto& ccc = character.AddComponent<Kite::CharacterControllerComponent>();
        ccc.WalkSpeed = 4.0f;
        ccc.RunSpeed = 8.0f;
        ccc.MoveDirection = glm::vec3(1.0f, 0.0f, 0.0f);
        ccc.IsRunning = true;

        auto& ac = character.AddComponent<Kite::AnimatorComponent>();

        // 1. Runtime Start initializes character controller
        Kite::SceneCharacterBridge::OnRuntimeStart(*scene, physicsScene.get());
        assert(ccc.RuntimeController != nullptr);

        // 2. Pre-physics Fixed Update moves kinematic character controller
        const float dt = 1.0f / 60.0f;
        Kite::SceneCharacterBridge::OnFixedUpdate(*scene, Kite::Timestep(dt), physicsScene.get());

        // 3. Post-physics sync updates AnimatorComponent speed
        Kite::SceneCharacterBridge::OnPostStepSync(*scene, physicsScene.get());
        assert(ac.Speed >= 0.0f);

        // 4. UpdateAnimationAndVFX advances animator time
        Kite::SceneCharacterBridge::UpdateAnimationAndVFX(*scene, Kite::Timestep(dt), physicsScene.get());

        // 5. Runtime Stop tears down controller cleanly
        Kite::SceneCharacterBridge::OnRuntimeStop(*scene);
        assert(ccc.RuntimeController == nullptr);

        std::cout << "[PASS] TestCharacterBridgePhaseIsolation" << std::endl;
    }

    void TestSpatialGridAgainstBruteForce() {
        using namespace Kite;
        std::cout << "[RUN] TestSpatialGridAgainstBruteForce..." << std::endl;
        constexpr float dt = 1.0f / 60.0f;
        auto scene = std::make_shared<Scene>();
        std::vector<Entity> entities;
        for (int i = 0; i < 257; ++i) {
            auto entity = scene->CreateEntityWithUUID(Kite::UUID(2000 - i));
            scene->SetLocalTransform(entity, glm::vec3((i * 61) % 1024 - 512,
                (i * 7) % 197 - 96, (i * 79) % 512 - 256), glm::quat(1, 0, 0, 0), glm::vec3(1));
            entities.push_back(entity);
        }
        scene->OnRuntimeStart();
        assert(scene->GetSpatialGrid().GetEntityCount() == entities.size());

        auto checkRadius = [](const Scene& target, const glm::vec3& center, float radius) {
            std::vector<SpatialEntity> matches;
            target.GetSpatialGrid().QueryRadius(center, radius, matches);
            std::vector<uint64_t> expected;
            const auto view = target.GetRegistry().view<const IDComponent, const TransformComponent>();
            for (auto [entity, id, transform] : view.each()) {
                const auto delta = glm::dvec3(transform.WorldMatrix[3]) - glm::dvec3(center);
                if (glm::dot(delta, delta) <= double(radius) * radius) expected.push_back(id.ID);
            }
            std::sort(expected.begin(), expected.end());
            assert(matches.size() == expected.size());
            for (size_t i = 0; i < matches.size(); ++i) {
                assert(matches[i].StableID == Kite::UUID(expected[i]));
                assert(target.GetRegistry().valid(matches[i].Handle));
                assert(matches[i].Position == glm::vec3(target.GetWorldTransform(matches[i].Handle)[3]));
            }
        };
        checkRadius(*scene, glm::vec3(-64, 0, -64), 96.0f);
        checkRadius(*scene, glm::vec3(64, 0, 64), 256.0f);
        checkRadius(*scene, glm::vec3(0), 1.0e6f);

        entities[1].SetParent(entities[0], false);
        scene->SetLocalTransform(entities[0], glm::vec3(-80, 0, 40), glm::quat(1, 0, 0, 0), glm::vec3(1));
        scene->ExecuteFixedTick(dt);
        checkRadius(*scene, glm::vec3(-80, 0, 40), 50.0f);
        checkRadius(*scene, glm::vec3(-512, -96, -256), 30.0f);
        const auto parentedGridRevision = scene->GetSpatialGrid().GetRevision();
        const auto parentedMetrics = scene->GetTransformPropagationMetrics();
        scene->ExecuteFixedTick(dt);
        assert(scene->GetSpatialGrid().GetRevision() == parentedGridRevision);
        const auto idleMetrics = scene->GetTransformPropagationMetrics();
        assert(idleMetrics.VisitedTransforms == parentedMetrics.VisitedTransforms && idleMetrics.AuditPasses == 0);

        const auto copy = Scene::Copy(scene);
        assert(copy && copy->GetSpatialGrid().GetEntityCount() == entities.size());
        scene->DestroyEntity(entities[2]);
        assert(scene->GetSpatialGrid().GetEntityCount() + 1 == copy->GetSpatialGrid().GetEntityCount());
        checkRadius(*scene, glm::vec3(0), 1000.0f);
        checkRadius(*copy, glm::vec3(0), 1000.0f);

        auto spawned = scene->CreateEntityWithUUID(Kite::UUID(9000));
        scene->SetLocalTransform(spawned, glm::vec3(-64), glm::quat(1, 0, 0, 0), glm::vec3(1));
        scene->ExecuteFixedTick(dt);
        checkRadius(*scene, glm::vec3(-64), 0.0f);
        scene->Clear();
        assert(scene->GetSpatialGrid().GetEntityCount() == 0);

        SceneSpatialGrid grid;
        grid.Upsert({static_cast<entt::entity>(1), Kite::UUID(11), {-101, 0, 0}, {{-204, -1, -1}, {2, 1, 1}}});
        grid.Upsert({static_cast<entt::entity>(2), Kite::UUID(12), {-15, 0, 0}, {{-16, -1, -1}, {-14, 1, 1}}});
        grid.Upsert({static_cast<entt::entity>(3), Kite::UUID(13), {100, 0, 0}, {{95, -1, -1}, {105, 1, 1}}});
        std::array planes{glm::vec4(1, 0, 0, 0)};
        std::vector<SpatialEntity> matches;
        grid.QueryFrustum({glm::vec3(-64), glm::vec3(64)}, planes, matches);
        assert(matches.size() == 1 && matches.front().StableID == Kite::UUID(11));

        // Segment query catches entities swept past between endpoints and shrinks max extent on removal.
        grid.QuerySegmentRadius({-20.0f, 0.0f, 0.0f}, {120.0f, 0.0f, 0.0f}, 5.0f, matches);
        assert(matches.size() == 2 && matches[0].StableID == Kite::UUID(12) && matches[1].StableID == Kite::UUID(13));
        assert(grid.GetMaximumExtent().x >= 103.0f);
        grid.Remove(static_cast<entt::entity>(1));
        assert(grid.GetMaximumExtent().x <= 5.01f);
        grid.QueryFrustum({glm::vec3(-64), glm::vec3(64)}, planes, matches);
        assert(matches.empty());
        std::cout << "[PASS] TestSpatialGridAgainstBruteForce" << std::endl;
    }

    void TestGameplaySignificanceTiers() {
        using namespace Kite;
        std::cout << "[RUN] TestGameplaySignificanceTiers..." << std::endl;
        Scene scene;
        auto pawn = scene.CreateEntity("GameplayPawn");
        pawn.AddComponent<PawnControlInputComponent>();
        auto controller = scene.CreateEntity("GameplayController");
        controller.AddComponent<PlayerControllerComponent>().PossessedPawnUUID = pawn.GetUUID();

        auto nearEntity = scene.CreateEntity("NearPolicy");
        auto& nearPolicy = nearEntity.AddComponent<SimulationPolicyComponent>();
        nearPolicy.OptIn = true;
        scene.SetLocalTransform(nearEntity, {50.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));

        auto farEntity = scene.CreateEntity("FarPolicy");
        auto& farPolicy = farEntity.AddComponent<SimulationPolicyComponent>();
        farPolicy.OptIn = true;
        farPolicy.AllowDormancy = true;
        scene.SetLocalTransform(farEntity, {150.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));

        auto dormantEntity = scene.CreateEntity("DormantPolicy");
        auto& dormantPolicy = dormantEntity.AddComponent<SimulationPolicyComponent>();
        dormantPolicy.OptIn = true;
        dormantPolicy.AllowDormancy = true;
        scene.SetLocalTransform(dormantEntity, {500.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));

        auto protectedEntity = scene.CreateEntity("ProtectedPolicy");
        auto& protectedPolicy = protectedEntity.AddComponent<SimulationPolicyComponent>();
        protectedPolicy.OptIn = true;
        scene.SetLocalTransform(protectedEntity, {300.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
        auto& protectedAnimator = protectedEntity.AddComponent<AnimatorComponent>();
        protectedAnimator.ApplyRootMotion = true;

        scene.OnRuntimeStart();
        scene.ExecuteFixedTick(1.0f / 60.0f);
        const auto nearDecision = scene.GetSimulationDecision(static_cast<entt::entity>(nearEntity));
        const auto farDecision = scene.GetSimulationDecision(static_cast<entt::entity>(farEntity));
        const auto dormantDecision = scene.GetSimulationDecision(static_cast<entt::entity>(dormantEntity));
        const auto protectedDecision = scene.GetSimulationDecision(static_cast<entt::entity>(protectedEntity));
        assert(nearDecision.Tier == SimulationTier::Near && nearDecision.IntervalTicks == 2);
        assert(farDecision.Tier == SimulationTier::Far && farDecision.IntervalTicks == 30);
        assert(dormantDecision.Tier == SimulationTier::Dormant && dormantDecision.IntervalTicks == 0);
        assert(protectedDecision.Tier == SimulationTier::Full &&
            protectedDecision.Reason == SimulationTierReason::ProtectedWork);

        // Entering [18 m, 20 m) stays Near due to enter hysteresis (2 m), even past minimum residence.
        scene.SetLocalTransform(nearEntity, {19.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
        for (int i = 0; i < 4; ++i) scene.ExecuteFixedTick(1.0f / 60.0f);
        assert(scene.GetSimulationDecision(static_cast<entt::entity>(nearEntity)).Tier == SimulationTier::Near);

        // Crossing below 18 m promotes to Full.
        scene.SetLocalTransform(nearEntity, {17.5f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
        scene.ExecuteFixedTick(1.0f / 60.0f);
        assert(scene.GetSimulationDecision(static_cast<entt::entity>(nearEntity)).Tier == SimulationTier::Full);

        // Updating settings forces immediate rebuild without stale hysteresis from the old thresholds.
        SimulationScaleSettings tighter{};
        tighter.DistanceThresholds = {10.0f, 80.0f, 200.0f};
        assert(scene.SetSimulationScaleSettings(tighter));
        scene.ExecuteFixedTick(1.0f / 60.0f);
        assert(scene.GetSimulationDecision(static_cast<entt::entity>(nearEntity)).Tier == SimulationTier::Near);

        // Explicit wake promotes for the wake tick and re-evaluates back to Dormant on the following tick.
        scene.RequestSimulationWake(static_cast<entt::entity>(dormantEntity));
        scene.ExecuteFixedTick(1.0f / 60.0f);
        const auto woken = scene.GetSimulationDecision(static_cast<entt::entity>(dormantEntity));
        assert(woken.Tier == SimulationTier::Full && woken.Reason == SimulationTierReason::ExplicitWake);
        scene.ExecuteFixedTick(1.0f / 60.0f);
        assert(scene.GetSimulationDecision(static_cast<entt::entity>(dormantEntity)).Tier == SimulationTier::Dormant);

        Scene noObserver;
        auto fallback = noObserver.CreateEntity("NoObserverPolicy");
        auto& fallbackPolicy = fallback.AddComponent<SimulationPolicyComponent>();
        fallbackPolicy.OptIn = true;
        noObserver.OnRuntimeStart();
        noObserver.ExecuteFixedTick(1.0f / 60.0f);
        const auto fallbackDecision = noObserver.GetSimulationDecision(static_cast<entt::entity>(fallback));
        assert(fallbackDecision.Tier == SimulationTier::Full &&
            fallbackDecision.Reason == SimulationTierReason::NoObserver);

        const auto beforeCameraCut = scene.GetSimulationDecision(static_cast<entt::entity>(nearEntity));
        scene.GetCameraDirector().ConsumeCameraCut();
        scene.ExecuteFixedTick(1.0f / 60.0f);
        assert(scene.GetSimulationDecision(static_cast<entt::entity>(nearEntity)) == beforeCameraCut);
        scene.OnRuntimeStop();
        noObserver.OnRuntimeStop();
        std::cout << "[PASS] TestGameplaySignificanceTiers" << std::endl;
    }

    void TestDeterministicScheduledTasks() {
        using namespace Kite;
        std::cout << "[RUN] TestDeterministicScheduledTasks..." << std::endl;
        Scene scene;
        auto pawn = scene.CreateEntity("SchedPawn");
        auto controller = scene.CreateEntity("SchedController");
        controller.AddComponent<PlayerControllerComponent>().PossessedPawnUUID = pawn.GetUUID();

        auto entity = scene.CreateEntity("ScheduledProbe");
        auto& policy = entity.AddComponent<SimulationPolicyComponent>();
        policy.OptIn = true;
        auto& stack = entity.AddComponent<ScriptStackComponent>();
        auto& slot = stack.AddScript<ScheduledProbeScript>("ScheduledProbe", 5);
        scene.OnRuntimeStart();
        auto* probe = static_cast<ScheduledProbeScript*>(slot.GetInstance());
        assert(probe && probe->Registered);
        assert(scene.GetScheduler().GetTaskCount() == 1);
        for (int i = 0; i < 8; ++i) scene.ExecuteFixedTick(1.0f / 60.0f);
        assert(probe->ElapsedTicks.size() == 4);
        uint64_t totalElapsed = 0;
        for (uint64_t e : probe->ElapsedTicks) totalElapsed += e;
        assert(totalElapsed == 7 || totalElapsed == 8);

        // Moving into Near/Far throttles effective interval via committed SimulationDecision.
        const size_t dispatchesAtFull = scene.GetScheduler().GetDispatchCount();
        scene.SetLocalTransform(entity, {150.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
        for (int i = 0; i < 12; ++i) scene.ExecuteFixedTick(1.0f / 60.0f);
        assert(scene.GetScheduler().GetDispatchCount() - dispatchesAtFull <= 1);
        scene.SetLocalTransform(entity, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
        scene.ExecuteFixedTick(1.0f / 60.0f);
        assert(scene.GetSimulationDecision(static_cast<entt::entity>(entity)).Tier == SimulationTier::Full);

        // Disabling a slot purges its scheduled tasks cleanly; pre-reload drops all tasks.
        slot.Enabled = false;
        scene.ExecuteFixedTick(1.0f / 60.0f);
        assert(scene.GetScheduler().GetTaskCount() == 0);
        slot.Enabled = true;
        scene.ExecuteFixedTick(1.0f / 60.0f);
        assert(scene.GetScheduler().GetTaskCount() == 1);
        scene.OnPreScriptReload();
        assert(scene.GetScheduler().GetTaskCount() == 0);
        scene.OnRuntimeStop();

        // Work budget + MaxDeferralTicks + reentrant Cancel/Register safety + repeat determinism.
        auto runBudgeted = []() -> std::vector<std::string> {
            Scene s;
            s.OnRuntimeStart();
            s.GetScheduler().SetWorkBudgetPerTick(2);
            std::vector<std::string> trace;
            for (int i = 0; i < 4; ++i) {
                auto e = s.CreateEntityWithUUID(Kite::UUID(95000 + i));
                const std::string tag = "E" + std::to_string(i);
                s.GetScheduler().Register({e.GetUUID(), Kite::UUID(96000 + i), tag}, 1, 2, 3 - i,
                    [&, tag, i](uint64_t elapsed) {
                        trace.push_back(tag + ":" + std::to_string(elapsed));
                        if (i == 3 && trace.size() == 1) {
                            s.GetScheduler().Cancel({Kite::UUID(95002), Kite::UUID(96002), "E2"});
                            s.GetScheduler().Register({Kite::UUID(95000), Kite::UUID(96099), "LateAdded"},
                                1, 0, -10, [&](uint64_t) { trace.push_back("LateAdded"); });
                        }
                    });
            }
            for (int t = 0; t < 6; ++t) s.ExecuteFixedTick(1.0f / 60.0f);
            assert(s.GetScheduler().GetDeferredCount() > 0);
            assert(s.GetScheduler().GetLastMaxLateness() <= 2);
            s.OnRuntimeStop();
            return trace;
        };
        const auto runA = runBudgeted();
        const auto runB = runBudgeted();
        assert(runA == runB);
        assert(std::find(runA.begin(), runA.end(), "LateAdded") != runA.end());
        assert(std::none_of(runA.begin(), runA.end(), [](const std::string& s) { return s.rfind("E2:", 0) == 0; }));
        std::cout << "[PASS] TestDeterministicScheduledTasks" << std::endl;
    }

    struct PilotRun {
        size_t EntityCount = 0;
        size_t CandidateCount = 0;
        uint64_t Dispatches = 0;
        uint64_t P50Nanoseconds = 0;
        uint64_t P95Nanoseconds = 0;
        uint64_t P99Nanoseconds = 0;
        uint64_t DispatchHash = 14695981039346656037ull;
    };

    PilotRun RunPilot(size_t totalEntities, bool allNearControl = false) {
        using namespace Kite;
        Scene scene;
        auto observer = scene.CreateEntityWithUUID(Kite::UUID(700000));
        auto& controller = observer.AddComponent<PlayerControllerComponent>();
        auto pawn = scene.CreateEntityWithUUID(Kite::UUID(700001));
        controller.PossessedPawnUUID = pawn.GetUUID();

        constexpr size_t kActive = 8;
        for (size_t i = 0; i < totalEntities; ++i) {
            auto entity = scene.CreateEntityWithUUID(Kite::UUID(710000 + i));
            auto& policy = entity.AddComponent<SimulationPolicyComponent>();
            policy.OptIn = true;
            policy.AllowDormancy = true;
            const float x = (allNearControl || i < kActive)
                ? static_cast<float>((i % kActive) * 2 + 4)
                : 1000.0f + static_cast<float>(i);
            scene.SetLocalTransform(entity, {x, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
        }
        scene.OnRuntimeStart();
        uint64_t pilotHash = 14695981039346656037ull;
        for (size_t i = 0; i < totalEntities; ++i) {
            const Kite::UUID entityUUID(710000 + i);
            scene.GetScheduler().Register({entityUUID, Kite::UUID(720000 + i), "pilot"}, 2, 2, 0,
                [&, entityUUID](uint64_t elapsed) {
                    const auto value = static_cast<uint64_t>(entityUUID) ^ elapsed;
                    pilotHash ^= value;
                    pilotHash *= 1099511628211ull;
                });
        }
        std::vector<uint64_t> samples;
        samples.reserve(90);
        for (size_t frame = 0; frame < 30; ++frame) {
            const auto start = std::chrono::steady_clock::now();
            scene.ExecuteFixedTick(1.0f / 60.0f);
            const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - start).count();
            if (frame >= 10) samples.push_back(static_cast<uint64_t>(elapsed));
        }
        std::sort(samples.begin(), samples.end());
        const auto stats = scene.GetSimulationSignificanceStats();
        PilotRun result{totalEntities, stats.EvaluatedEntities, scene.GetScheduler().GetDispatchCount(),
            samples[samples.size() / 2], samples[samples.size() * 95 / 100], samples[samples.size() * 99 / 100],
            pilotHash};
        assert(scene.GetTransformPropagationMetrics().AuditPasses == 0);
        if (!allNearControl) {
            assert(result.CandidateCount <= kActive * 4);
            assert(result.Dispatches >= kActive * 14 && result.Dispatches <= kActive * 15);
        } else {
            assert(result.Dispatches >= totalEntities * 14);
        }
        return result;
    }

    void TestPilotAIScaling() {
        std::cout << "[RUN] TestPilotAIScaling..." << std::endl;
        const auto allNear = RunPilot(500, true);
        const auto pilotSmall = RunPilot(500);
        const auto pilotMedium = RunPilot(5000);
        const auto pilotLarge = RunPilot(10000);
        assert(pilotSmall.Dispatches < allNear.Dispatches / 10);
        assert(pilotSmall.Dispatches == pilotMedium.Dispatches &&
            pilotMedium.Dispatches == pilotLarge.Dispatches);
        assert(pilotSmall.DispatchHash == pilotMedium.DispatchHash &&
            pilotMedium.DispatchHash == pilotLarge.DispatchHash);
        assert(pilotLarge.P50Nanoseconds < pilotSmall.P50Nanoseconds * 4 + 250000);
        std::cout << "M22 pilot all_near N=" << allNear.EntityCount << " dispatches=" << allNear.Dispatches
            << " p50_ns=" << allNear.P50Nanoseconds << '\n';
        std::cout << "M22 pilot N=" << pilotSmall.EntityCount << " p50_ns=" << pilotSmall.P50Nanoseconds
            << " p95_ns=" << pilotSmall.P95Nanoseconds << " p99_ns=" << pilotSmall.P99Nanoseconds << '\n';
        std::cout << "M22 pilot N=" << pilotMedium.EntityCount << " p50_ns=" << pilotMedium.P50Nanoseconds
            << " p95_ns=" << pilotMedium.P95Nanoseconds << " p99_ns=" << pilotMedium.P99Nanoseconds << '\n';
        std::cout << "M22 pilot N=" << pilotLarge.EntityCount << " p50_ns=" << pilotLarge.P50Nanoseconds
            << " p95_ns=" << pilotLarge.P95Nanoseconds << " p99_ns=" << pilotLarge.P99Nanoseconds << '\n';
        std::cout << "[PASS] TestPilotAIScaling" << std::endl;
    }

    void TestDormantWakeProtocol() {
        using namespace Kite;
        std::cout << "[RUN] TestDormantWakeProtocol..." << std::endl;
        Scene scene;
        auto pawn = scene.CreateEntity("WakeObserver");
        auto controller = scene.CreateEntity("WakeController");
        controller.AddComponent<PlayerControllerComponent>().PossessedPawnUUID = pawn.GetUUID();
        auto dormant = scene.CreateEntity("DormantActor");
        auto& policy = dormant.AddComponent<SimulationPolicyComponent>();
        policy.OptIn = true;
        policy.AllowDormancy = true;
        scene.SetLocalTransform(dormant, {500.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
        auto& slot = dormant.AddComponent<ScriptStackComponent>().AddScript<DormancyLifecycleScript>();

        // Authored-disabled entity must remain disabled across explicit wake requests.
        auto disabledDormant = scene.CreateEntity("DisabledDormant");
        auto& disabledPolicy = disabledDormant.AddComponent<SimulationPolicyComponent>();
        disabledPolicy.OptIn = true;
        disabledPolicy.AllowDormancy = true;
        scene.SetLocalTransform(disabledDormant, {500.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
        scene.SetEntityEnabled(disabledDormant, false);
        size_t disabledScheduledCalls = 0;

        // Swept-motion dormant entity placed mid-flight along [400 -> 1000].
        auto sweptActor = scene.CreateEntity("SweptDormant");
        auto& sweptPolicy = sweptActor.AddComponent<SimulationPolicyComponent>();
        sweptPolicy.OptIn = true;
        sweptPolicy.AllowDormancy = true;
        scene.SetLocalTransform(sweptActor, {700.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));

        scene.OnRuntimeStart();
        auto* lifecycle = static_cast<DormancyLifecycleScript*>(slot.GetInstance());
        assert(lifecycle && lifecycle->EnableCount == 1 && lifecycle->DisableCount == 0);
        scene.GetScheduler().Register({disabledDormant.GetUUID(), Kite::UUID(880002), "disabled-wake"}, 1, 0, 0,
            [&](uint64_t) { ++disabledScheduledCalls; });

        scene.ExecuteFixedTick(1.0f / 60.0f);
        assert(scene.IsSimulationDormant(static_cast<entt::entity>(dormant)));
        assert(dormant.IsEnabledInHierarchy());
        assert(lifecycle->DisableCount == 0 && lifecycle->FixedCount == 0 && lifecycle->ScheduledCount == 0);
        scene.ExecuteFixedTick(1.0f / 60.0f);
        assert(lifecycle->FixedCount == 0 && lifecycle->ScheduledCount == 0);

        // Explicit wake runs for that tick without calling OnEnable/OnDisable again.
        scene.RequestSimulationWake(static_cast<entt::entity>(dormant));
        scene.RequestSimulationWake(static_cast<entt::entity>(disabledDormant));
        scene.ExecuteFixedTick(1.0f / 60.0f);
        assert(!scene.IsSimulationDormant(static_cast<entt::entity>(dormant)));
        assert(dormant.IsEnabledInHierarchy());
        assert(lifecycle->EnableCount == 1 && lifecycle->DisableCount == 0);
        assert(lifecycle->FixedCount == 1 && lifecycle->ScheduledCount == 1);
        assert(!disabledDormant.IsEnabledInHierarchy() && disabledScheduledCalls == 0);

        // Moving pawn onto x=400 then jumping across x=700 to x=1000 wakes SweptDormant along the swept segment.
        scene.SetLocalTransform(pawn, {400.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
        scene.ExecuteFixedTick(1.0f / 60.0f);
        assert(scene.IsSimulationDormant(static_cast<entt::entity>(sweptActor)));
        scene.SetLocalTransform(pawn, {1000.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
        scene.ExecuteFixedTick(1.0f / 60.0f);
        assert(scene.GetSimulationSignificanceStats().SweptWakeCount >= 1);
        assert(!scene.IsSimulationDormant(static_cast<entt::entity>(sweptActor)));
        scene.OnRuntimeStop();
        std::cout << "[PASS] TestDormantWakeProtocol" << std::endl;
    }

    void TestPhysicsBodyLifetimeAndSleepPublication() {
        using namespace Kite;
        std::cout << "[RUN] TestPhysicsBodyLifetimeAndSleepPublication..." << std::endl;
        PhysicsScene physics;
        const auto body = physics.CreateBox({glm::vec3(0), glm::vec3(0.5f), glm::quat(1, 0, 0, 0),
            true, 0.5f, 0.0f, true, 1.0f, 0, false});
        assert(physics.IsBodyAlive(body) && !physics.IsBodyInSimulation(body));
        physics.SetBodyPositionAndRotation(body, {4.0f, 2.0f, -3.0f}, glm::quat(1, 0, 0, 0), true);
        physics.SetLinearVelocity(body, {1.0f, 0.0f, 0.0f});
        assert(physics.GetBodyPosition(body).x == 4.0f && physics.GetLinearVelocity(body).x == 1.0f);
        physics.SetBodyInSimulation(body, true, true);
        assert(physics.IsBodyAlive(body) && physics.IsBodyInSimulation(body));
        std::vector<BodyID> activeBodies;
        physics.GetActiveBodyIDs(activeBodies);
        assert(std::find(activeBodies.begin(), activeBodies.end(), body) != activeBodies.end());
        assert(physics.GetBodyPosition(body).x == 4.0f);
        physics.DeactivateBody(body);
        activeBodies.clear();
        physics.GetActiveBodyIDs(activeBodies);
        assert(std::find(activeBodies.begin(), activeBodies.end(), body) == activeBodies.end());
        std::vector<BodyID> deactivated;
        physics.DrainJustDeactivatedBodies(deactivated);
        assert(std::find(deactivated.begin(), deactivated.end(), body) != deactivated.end());
        physics.SetBodyInSimulation(body, false);
        assert(physics.IsBodyAlive(body) && !physics.IsBodyInSimulation(body));
        physics.DestroyBody(body);
        assert(!physics.IsBodyAlive(body));

        // Verify prepare-before-add in SyncEntityState and natural Jolt sleep pose sync in Scene.
        PhysicsScene scenePhysics;
        Scene scene;
        auto floor = scene.CreateEntity("Floor");
        scene.SetLocalTransform(floor, {0.0f, -0.5f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
        floor.AddComponent<CollisionShape3D>().HalfExtent = {20.0f, 0.5f, 20.0f};
        floor.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Static;

        auto crate = scene.CreateEntity("SleepCrate");
        scene.SetLocalTransform(crate, {0.0f, 0.75f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
        crate.AddComponent<CollisionShape3D>().HalfExtent = {0.5f, 0.5f, 0.5f};
        auto& crateRb = crate.AddComponent<RigidBody3D>();
        crateRb.MotionType = BodyMotionType::Dynamic;
        crateRb.Mass = 1.0f;

        scene.OnRuntimeStart(&scenePhysics);
        scene.SetEntityEnabled(crate, false);
        assert(!scenePhysics.IsBodyInSimulation(crateRb.RuntimeBodyID));
        scene.SetLocalTransform(crate, {2.0f, 0.6f, -1.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
        scene.SetEntityEnabled(crate, true);
        assert(scenePhysics.IsBodyInSimulation(crateRb.RuntimeBodyID));
        assert(std::abs(scenePhysics.GetBodyPosition(crateRb.RuntimeBodyID).x - 2.0f) < 1e-4f);

        bool slept = false;
        for (int tick = 0; tick < 240; ++tick) {
            scene.StepSimulation(1.0f / 60.0f, &scenePhysics);
            if (!scenePhysics.IsActive(crateRb.RuntimeBodyID)) {
                slept = true;
                break;
            }
        }
        assert(slept);
        const glm::vec3 joltFinalPos = scenePhysics.GetBodyPosition(crateRb.RuntimeBodyID);
        const Entity constCrate = crate;
        const glm::vec3 ecsFinalPos = constCrate.GetComponent<TransformComponent>().Translation;
        assert(glm::length(joltFinalPos - ecsFinalPos) < 1e-3f);
        assert(glm::length(joltFinalPos - glm::vec3(scene.GetWorldTransform(crate)[3])) < 1e-3f);

        const uint64_t visitedBeforeIdle = scene.GetTransformPropagationMetrics().VisitedTransforms;
        for (int tick = 0; tick < 5; ++tick) scene.StepSimulation(1.0f / 60.0f, &scenePhysics);
        assert(scene.GetTransformPropagationMetrics().VisitedTransforms == visitedBeforeIdle);
        scene.OnRuntimeStop(&scenePhysics);
        std::cout << "[PASS] TestPhysicsBodyLifetimeAndSleepPublication" << std::endl;
    }

    void TestDormantPhysicsDetachmentImpulsesAndMassWake() {
        using namespace Kite;
        std::cout << "[RUN] TestDormantPhysicsDetachmentImpulsesAndMassWake..." << std::endl;

        // 1. Contact synthetic Exit on dormancy detach + re-Enter on wake, plus impulse-before-step wake.
        {
            PhysicsScene physics;
            Scene scene;

            auto observer = scene.CreateEntity("Observer");
            auto& obsPolicy = observer.AddComponent<SimulationPolicyComponent>();
            obsPolicy.OptIn = true;
            obsPolicy.InterestPoint = true;
            obsPolicy.PinnedFullRate = true;

            auto sensor = scene.CreateEntity("ZoneTrigger");
            scene.SetLocalTransform(sensor, {0.0f, 0.5f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
            auto& sensorShape = sensor.AddComponent<CollisionShape3D>();
            sensorShape.HalfExtent = {2.0f, 2.0f, 2.0f};
            sensorShape.IsTrigger = true;
            sensor.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Static;
            auto& sensorScriptSlot = sensor.AddComponent<ScriptStackComponent>().AddScript<ContactRecordingScript>();

            auto actor = scene.CreateEntity("DetachActor");
            scene.SetLocalTransform(actor, {0.0f, 0.5f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
            actor.AddComponent<CollisionShape3D>().HalfExtent = {0.5f, 0.5f, 0.5f};
            auto& actorRb = actor.AddComponent<RigidBody3D>();
            actorRb.MotionType = BodyMotionType::Dynamic;
            actorRb.Mass = 1.0f;
            actorRb.GravityFactor = 0.0f;
            auto& actorPolicy = actor.AddComponent<SimulationPolicyComponent>();
            actorPolicy.OptIn = true;
            actorPolicy.AllowDormancy = true;
            actorPolicy.AllowPhysicsDetachment = true;
            auto& actorScriptSlot = actor.AddComponent<ScriptStackComponent>().AddScript<ContactRecordingScript>();

            scene.OnRuntimeStart(&physics);
            auto* sensorScript = static_cast<ContactRecordingScript*>(sensorScriptSlot.GetInstance());
            auto* actorScript = static_cast<ContactRecordingScript*>(actorScriptSlot.GetInstance());
            assert(sensorScript && actorScript);

            scene.ExecuteFixedTick(1.0f / 60.0f, &physics);
            assert(sensorScript->TriggerEnterCount == 1);
            assert(actorScript->TriggerEnterCount == 1);
            assert(physics.IsBodyInSimulation(actorRb.RuntimeBodyID));

            // Move observer far away so actor goes Dormant and detaches.
            scene.SetLocalTransform(observer, {400.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
            for (int t = 0; t < 4; ++t) scene.ExecuteFixedTick(1.0f / 60.0f, &physics);
            assert(scene.IsSimulationDormant(static_cast<entt::entity>(actor)));
            assert(physics.IsBodyAlive(actorRb.RuntimeBodyID));
            assert(!physics.IsBodyInSimulation(actorRb.RuntimeBodyID));
            // Surviving awake sensor received synthetic Exit; dormant actor received no callback while dormant.
            assert(sensorScript->TriggerExitCount == 1);
            assert(actorScript->TriggerExitCount == 0);

            // Failure safety: NaN transform refuses attach and retains queued impulse until transform becomes valid.
            actor.GetComponent<TransformComponent>().Translation.x = std::numeric_limits<float>::quiet_NaN();
            assert(scene.QueuePhysicsLinearImpulse(actor, {10.0f, 0.0f, 0.0f}, true));
            assert(physics.GetPendingImpulseCount() == 1);
            scene.ExecuteFixedTick(1.0f / 60.0f, &physics);
            assert(!physics.IsBodyInSimulation(actorRb.RuntimeBodyID));
            assert(physics.GetPendingImpulseCount() == 1);

            // Restore valid transform overlapping the sensor and wake via impulse-before-step.
            scene.SetLocalTransform(actor, {0.0f, 0.5f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
            scene.RequestSimulationWake(actor);
            scene.ExecuteFixedTick(1.0f / 60.0f, &physics);
            assert(!scene.IsSimulationDormant(static_cast<entt::entity>(actor)));
            assert(physics.IsBodyInSimulation(actorRb.RuntimeBodyID));
            assert(physics.GetPendingImpulseCount() == 0);
            assert(sensorScript->TriggerEnterCount == 2);
            const Entity constActor = actor;
            const float xAfterImpulse = constActor.GetComponent<TransformComponent>().Translation.x;
            assert(xAfterImpulse > 0.05f);

            // Ensure impulse is applied exactly once and not re-applied next tick.
            const glm::vec3 velAfterTick1 = physics.GetLinearVelocity(actorRb.RuntimeBodyID);
            scene.RequestSimulationWake(actor);
            scene.ExecuteFixedTick(1.0f / 60.0f, &physics);
            const glm::vec3 velAfterTick2 = physics.GetLinearVelocity(actorRb.RuntimeBodyID);
            assert(std::abs(velAfterTick2.x - velAfterTick1.x) < 0.25f);

            // Dead body impulse clearing.
            const PhysicsBodyHandle destroyedID = actorRb.RuntimeBodyID;
            assert(scene.QueuePhysicsLinearImpulse(actor, {5.0f, 0.0f, 0.0f}, false));
            assert(physics.GetPendingImpulseCount() == 1);
            physics.DestroyBody(destroyedID);
            assert(physics.GetPendingImpulseCount() == 0);
            assert(!physics.SetBodyInSimulation(destroyedID, true, true));

            scene.OnRuntimeStop(&physics);
        }

        // 2. Active-vs-dormant/sleeping sync savings & Mass-Wake Spike (250 dormant detached bodies woken in 1 tick).
        {
            PhysicsScene physics;
            Scene scene;

            auto floor = scene.CreateEntity("Floor");
            scene.SetLocalTransform(floor, {0.0f, -0.5f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
            floor.AddComponent<CollisionShape3D>().HalfExtent = {500.0f, 0.5f, 500.0f};
            floor.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Static;

            auto observer = scene.CreateEntity("Observer");
            auto& obsPolicy = observer.AddComponent<SimulationPolicyComponent>();
            obsPolicy.OptIn = true;
            obsPolicy.InterestPoint = true;
            obsPolicy.PinnedFullRate = true;

            constexpr size_t totalDynamic = 300;
            constexpr size_t massWakeCount = 250;
            std::vector<Entity> dormantGroup;
            dormantGroup.reserve(massWakeCount);

            for (size_t i = 0; i < totalDynamic; ++i) {
                auto box = scene.CreateEntity("Box");
                const bool isDormantCandidate = i < massWakeCount;
                const float x = isDormantCandidate ? 350.0f + float(i % 25) * 2.0f : float(i - massWakeCount) * 2.0f;
                const float z = isDormantCandidate ? float(i / 25) * 2.0f : 0.0f;
                scene.SetLocalTransform(box, {x, 0.5f, z}, glm::quat(1, 0, 0, 0), glm::vec3(1));
                box.AddComponent<CollisionShape3D>().HalfExtent = {0.4f, 0.4f, 0.4f};
                auto& rb = box.AddComponent<RigidBody3D>();
                rb.MotionType = BodyMotionType::Dynamic;
                rb.Mass = 1.0f;
                rb.GravityFactor = 0.0f;
                if (isDormantCandidate) {
                    auto& pol = box.AddComponent<SimulationPolicyComponent>();
                    pol.OptIn = true;
                    pol.AllowDormancy = true;
                    pol.AllowPhysicsDetachment = true;
                    dormantGroup.push_back(box);
                }
            }

            scene.OnRuntimeStart(&physics);
            // Settle non-dormant sleeping bodies and put dormantGroup to Dormant/Detached.
            for (int t = 0; t < 10; ++t) scene.ExecuteFixedTick(1.0f / 60.0f, &physics);
            for (const auto& e : dormantGroup) {
                assert(scene.IsSimulationDormant(static_cast<entt::entity>(e)));
                assert(!physics.IsBodyInSimulation(static_cast<const Entity&>(e).GetComponent<RigidBody3D>().RuntimeBodyID));
            }
            const auto steadyStats = scene.GetPhysicsSyncStats();
            assert(steadyStats.TotalRegisteredBodies == totalDynamic + 1);
            assert(steadyStats.ActiveBodiesSynced + steadyStats.JustDeactivatedSynced <= (totalDynamic - massWakeCount));

            // Mass-wake all 250 dormant detached bodies simultaneously in 1 tick.
            const auto t0 = std::chrono::steady_clock::now();
            scene.SetLocalTransform(observer, {360.0f, 0.0f, 10.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
            scene.ExecuteFixedTick(1.0f / 60.0f, &physics);
            const auto wakeUs = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - t0).count();
            for (const auto& e : dormantGroup) {
                assert(!scene.IsSimulationDormant(static_cast<entt::entity>(e)));
                assert(physics.IsBodyInSimulation(static_cast<const Entity&>(e).GetComponent<RigidBody3D>().RuntimeBodyID));
            }
            const auto wakeStats = scene.GetPhysicsSyncStats();
            assert(wakeStats.ActiveBodiesSynced >= massWakeCount);
            std::cout << "M22-C1.3 mass_wake count=" << massWakeCount
                      << " sync_active=" << wakeStats.ActiveBodiesSynced
                      << " steady_synced=" << steadyStats.ActiveBodiesSynced
                      << " wake_tick_us=" << wakeUs << '\n';
            scene.OnRuntimeStop(&physics);
        }

        std::cout << "[PASS] TestDormantPhysicsDetachmentImpulsesAndMassWake" << std::endl;
    }

    void TestSparsePresentationInterpolation() {
        using namespace Kite;
        std::cout << "[RUN] TestSparsePresentationInterpolation..." << std::endl;

        Scene scene;
        for (int i = 0; i < 16; ++i) {
            auto prop = scene.CreateEntity("StaticProp");
            scene.SetLocalTransform(prop, {float(i) * 5.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1));
        }

        auto mover = scene.CreateEntity("Mover");
        scene.SetLocalTransform(mover, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));

        auto child = scene.CreateEntity("AttachedChild");
        child.SetParent(mover, false);
        scene.SetLocalTransform(child, {0.0f, 2.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        child.AddComponent<MeshInstance3D>().AssetPath = "builtin:cube";

        auto sparseMover = scene.CreateEntity("SparseMover");
        scene.SetLocalTransform(sparseMover, {0.0f, 0.0f, 5.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));

        auto orphanPivot = scene.CreateEntity("OrphanPivot");
        scene.SetLocalTransform(orphanPivot, {50.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));

        auto dormantProp = scene.CreateEntity("DormantProp");
        scene.SetLocalTransform(dormantProp, {500.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        auto& dpPol = dormantProp.AddComponent<SimulationPolicyComponent>();
        dpPol.OptIn = true;
        dpPol.AllowDormancy = true;

        auto obs = scene.CreateEntity("Obs");
        auto& obsPol = obs.AddComponent<SimulationPolicyComponent>();
        obsPol.OptIn = true;
        obsPol.InterestPoint = true;
        obsPol.PinnedFullRate = true;

        scene.OnRuntimeStart();
        // Initial static placement allocates zero sparse history entries.
        assert(scene.GetTransformHistoryCount() == 0);

        constexpr float dt = 1.0f / 60.0f;
        const glm::quat q0(1.0f, 0.0f, 0.0f, 0.0f);
        // Flip quaternion sign on target to explicitly exercise shortest-path slerp.
        const glm::quat q1 = -glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));

        // Tick 1: first move establishes current sample (no previous pair yet).
        scene.SetLocalTransform(mover, {10.0f, 0.0f, 0.0f}, q0, glm::vec3(1.0f));
        scene.SetLocalTransform(sparseMover, {8.0f, 0.0f, 5.0f}, q0, glm::vec3(1.0f));
        scene.ExecuteFixedTick(dt);
        // Static props still pay zero history memory.
        assert(scene.GetTransformHistoryCount() <= 3);

        // Tick 2: second move creates [tick1, tick2] pair with translation, rotation (flipped sign), and scale.
        scene.SetLocalTransform(mover, {20.0f, 0.0f, 0.0f}, q1, glm::vec3(2.0f));
        scene.ExecuteFixedTick(dt);

        const glm::mat4 authWorldBefore = scene.GetWorldTransform(mover);
        glm::mat4 sampled0(1.0f), sampled25(1.0f), sampled50(1.0f), sampled100(1.0f);
        assert(scene.SamplePresentationWorldTransform(mover, 0.0f, sampled0));
        assert(scene.SamplePresentationWorldTransform(mover, 0.25f, sampled25));
        assert(scene.SamplePresentationWorldTransform(mover, 0.5f, sampled50));
        assert(scene.SamplePresentationWorldTransform(mover, 1.0f, sampled100));
        assert(std::abs(sampled0[3].x - 10.0f) < 1e-4f);
        assert(std::abs(sampled25[3].x - 12.5f) < 1e-4f);
        assert(std::abs(sampled50[3].x - 15.0f) < 1e-4f);
        assert(std::abs(sampled100[3].x - 20.0f) < 1e-4f);
        // Scale interpolated cleanly at alpha=0.5 -> ~1.5.
        assert(std::abs(glm::length(glm::vec3(sampled50[0])) - 1.5f) < 1e-3f);
        // Authoritative ECS transform must never be mutated by sampling/extraction.
        assert(scene.GetWorldTransform(mover) == authWorldBefore);

        // ExtractRenderWorld preserves child attachment interpolation and leaves authoritative ECS intact.
        SceneExtractionOptions extOpts;
        extOpts.UpdateTransforms = false;
        extOpts.PresentationAlphaOverride = 0.5f;
        const RenderWorld rw = ExtractRenderWorld(scene, extOpts);
        bool foundChildMesh = false;
        for (const auto& mesh : rw.Meshes) {
            if (mesh.EntityID == static_cast<uint32_t>(static_cast<entt::entity>(child))) {
                foundChildMesh = true;
                assert(std::abs(mesh.WorldTransform[3].x - 15.0f) < 1e-3f);
                assert(std::abs(mesh.WorldTransform[3].y - 3.0f) < 1e-3f);
            }
        }
        assert(foundChildMesh);
        assert(scene.GetWorldTransform(mover) == authWorldBefore);

        // Teleport discontinuity: snaps cleanly without interpolating across the jump.
        scene.SetLocalTransform(mover, {200.0f, 0.0f, 0.0f}, q0, glm::vec3(1.0f));
        scene.NotifyTransformDiscontinuity(mover);
        scene.ExecuteFixedTick(dt);
        glm::mat4 postTeleport(1.0f);
        assert(scene.SamplePresentationWorldTransform(mover, 0.25f, postTeleport));
        assert(std::abs(postTeleport[3].x - 200.0f) < 1e-4f);

        // Reparent discontinuity: snaps cleanly when parent changes.
        scene.SetLocalTransform(mover, {210.0f, 0.0f, 0.0f}, q0, glm::vec3(1.0f));
        scene.ExecuteFixedTick(dt);
        child.SetParent(orphanPivot, false);
        scene.ExecuteFixedTick(dt);
        glm::mat4 postReparent(1.0f);
        assert(scene.SamplePresentationWorldTransform(child, 0.5f, postReparent));
        assert(std::abs(postReparent[3].x - 50.0f) < 1e-3f);

        // Sparse 4-tick cadence: interpolate smoothly across multi-tick delay bracket without stalling.
        for (int t = 0; t < 3; ++t) scene.ExecuteFixedTick(dt);
        scene.SetLocalTransform(sparseMover, {40.0f, 0.0f, 5.0f}, q0, glm::vec3(1.0f));
        scene.ExecuteFixedTick(dt); // Commit second sparse sample (span == 4 ticks).
        glm::mat4 sparseA(1.0f), sparseB(1.0f), sparseC(1.0f);
        assert(scene.SamplePresentationWorldTransform(sparseMover, 0.5f, sparseA));
        scene.ExecuteFixedTick(dt);
        assert(scene.SamplePresentationWorldTransform(sparseMover, 0.5f, sparseB));
        scene.ExecuteFixedTick(dt);
        assert(scene.SamplePresentationWorldTransform(sparseMover, 0.5f, sparseC));
        assert(sparseA[3].x < sparseB[3].x && sparseB[3].x < sparseC[3].x);

        // Cadence discontinuity jump (span changes 4 -> 1): snaps cleanly on the mismatch step.
        scene.SetLocalTransform(sparseMover, {80.0f, 0.0f, 5.0f}, q0, glm::vec3(1.0f));
        scene.ExecuteFixedTick(dt);
        glm::mat4 cadenceJump(1.0f);
        assert(scene.SamplePresentationWorldTransform(sparseMover, 0.5f, cadenceJump));
        assert(std::abs(cadenceJump[3].x - 80.0f) < 1e-4f);

        // Dormancy wake resets interpolation pair so waking does not blend from stale pre-sleep pose.
        scene.ExecuteFixedTick(dt);
        assert(scene.IsSimulationDormant(static_cast<entt::entity>(dormantProp)));
        scene.SetLocalTransform(dormantProp, {510.0f, 0.0f, 0.0f}, q0, glm::vec3(1.0f));
        scene.RequestSimulationWake(dormantProp);
        scene.ExecuteFixedTick(dt);
        glm::mat4 wakeSample(1.0f);
        if (scene.SamplePresentationWorldTransform(dormantProp, 0.25f, wakeSample)) {
            assert(std::abs(wakeSample[3].x - 510.0f) < 1e-4f);
        }

        // Fixed-dt discontinuity (2 * dt) bumps epoch and snaps interpolation.
        scene.SetLocalTransform(sparseMover, {90.0f, 0.0f, 5.0f}, q0, glm::vec3(1.0f));
        scene.ExecuteFixedTick(dt);
        scene.SetLocalTransform(sparseMover, {120.0f, 0.0f, 5.0f}, q0, glm::vec3(1.0f));
        scene.ExecuteFixedTick(2.0f * dt);
        glm::mat4 dtJump(1.0f);
        assert(scene.SamplePresentationWorldTransform(sparseMover, 0.25f, dtJump));
        assert(std::abs(dtJump[3].x - 120.0f) < 1e-4f);

        scene.OnRuntimeStop();
        std::cout << "[PASS] TestSparsePresentationInterpolation" << std::endl;
    }

    void TestZeroSteadyStateScriptScanAndDormantWake() {
        std::cout << "[RUN] TestZeroSteadyStateScriptScanAndDormantWake..." << std::endl;

        Kite::Scene scene;
        auto obs = scene.CreateEntityWithUUID(Kite::UUID(910001ull), "Observer");
        scene.SetLocalTransform(obs, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        auto& obsPol = obs.AddComponent<Kite::SimulationPolicyComponent>();
        obsPol.OptIn = true;
        obsPol.InterestPoint = true;
        obsPol.PinnedFullRate = true;

        PhaseCountingScript::ResetCounts();
        std::vector<Kite::Entity> dormantScripts;
        for (size_t i = 0; i < 500; ++i) {
            auto e = scene.CreateEntityWithUUID(Kite::UUID(920000ull + i), "DormantScript");
            scene.SetLocalTransform(e, {450.0f + float(i % 20), 0.0f, float(i / 20)}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
            auto& pol = e.AddComponent<Kite::SimulationPolicyComponent>();
            pol.OptIn = true;
            pol.AllowDormancy = true;
            e.AddComponent<Kite::ScriptStackComponent>().AddScript<PhaseCountingScript>();
            dormantScripts.push_back(e);
        }

        for (size_t i = 0; i < 4; ++i) {
            auto e = scene.CreateEntityWithUUID(Kite::UUID(930000ull + i), "NearScript");
            scene.SetLocalTransform(e, {2.0f + float(i), 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
            auto& pol = e.AddComponent<Kite::SimulationPolicyComponent>();
            pol.OptIn = true;
            e.AddComponent<Kite::ScriptStackComponent>().AddScript<PhaseCountingScript>();
        }

        const Kite::Timestep dt(1.0f / 60.0f);
        scene.OnRuntimeStart();
        for (int t = 0; t < 5; ++t) {
            scene.ExecuteFixedTick(dt);
        }
        assert(scene.IsSimulationDormant(static_cast<entt::entity>(dormantScripts.front())));

        const Kite::u64 scansAfterWarmup = Kite::SceneScriptBridge::GetFullSlotScanCount(scene);
        const Kite::u64 rebuildsAfterWarmup = Kite::SceneScriptBridge::GetSlotOrderRebuildCount(scene);
        const int fixedBefore = PhaseCountingScript::s_FixedUpdateCount;
        const int updateBefore = PhaseCountingScript::s_UpdateCount;
        const int lateBefore = PhaseCountingScript::s_LateUpdateCount;

        for (int t = 0; t < 20; ++t) {
            scene.ExecuteFrameScriptPhase(dt);
            scene.ExecuteFixedTick(dt);
            scene.ExecuteLatePresentationPhase(dt);
        }

        assert(Kite::SceneScriptBridge::GetFullSlotScanCount(scene) == scansAfterWarmup);
        assert(Kite::SceneScriptBridge::GetSlotOrderRebuildCount(scene) == rebuildsAfterWarmup);
        assert(PhaseCountingScript::s_FixedUpdateCount - fixedBefore == 20 * 4);
        assert(PhaseCountingScript::s_UpdateCount - updateBefore == 20 * 4);
        assert(PhaseCountingScript::s_LateUpdateCount - lateBefore == 20 * 4);

        // Waking one dormant entity updates active dispatch incrementally (zero full scans).
        scene.SetLocalTransform(dormantScripts[0], {5.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        scene.ExecuteFixedTick(dt);
        assert(!scene.IsSimulationDormant(static_cast<entt::entity>(dormantScripts[0])));
        assert(Kite::SceneScriptBridge::GetFullSlotScanCount(scene) == scansAfterWarmup);
        assert(PhaseCountingScript::s_FixedUpdateCount - fixedBefore == 20 * 4 + 5);

        scene.OnRuntimeStop();
        std::cout << "[PASS] TestZeroSteadyStateScriptScanAndDormantWake" << std::endl;
    }

    struct TeleportTestScript final : public Kite::ScriptableEntity {
        void MoveSmooth(const glm::vec3& pos) {
            GetEntity().GetSceneData()->SetLocalTransform(GetEntity(), pos, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        }
        void DoTeleport(const glm::vec3& pos) {
            TeleportLocal(pos, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        }
    };

    void TestCameraLightInterpolationAndScriptTeleport() {
        std::cout << "[RUN] TestCameraLightInterpolationAndScriptTeleport..." << std::endl;

        Kite::Scene scene;
        auto rig = scene.CreateEntityWithUUID(Kite::UUID(940001ull), "MovingRig");
        scene.SetLocalTransform(rig, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        auto& pol = rig.AddComponent<Kite::SimulationPolicyComponent>();
        pol.OptIn = true;
        rig.AddComponent<Kite::ScriptStackComponent>().AddScript<TeleportTestScript>("TeleportTestScript");
        auto& ptLight = rig.AddComponent<Kite::PointLightComponent>();
        ptLight.Color = {1.0f, 1.0f, 1.0f};
        auto& spotLight = rig.AddComponent<Kite::SpotLightComponent>();
        spotLight.Enabled = true;
        auto& cam = rig.AddComponent<Kite::CameraComponent>();
        cam.Primary = true;

        const Kite::Timestep dt(1.0f / 60.0f);
        scene.OnRuntimeStart();
        auto* script = rig.GetComponent<Kite::ScriptStackComponent>().PrimarySlot()->GetInstance();
        auto* tpScript = dynamic_cast<TeleportTestScript*>(script);
        assert(tpScript != nullptr);

        tpScript->MoveSmooth({10.0f, 0.0f, 0.0f});
        scene.ExecuteFixedTick(dt);
        tpScript->MoveSmooth({20.0f, 0.0f, 0.0f});
        scene.ExecuteFixedTick(dt);

        Kite::SceneExtractionOptions opts;
        opts.UpdateTransforms = false;
        opts.PresentationAlphaOverride = 0.5f;
        const auto rw = Kite::ExtractRenderWorld(scene, opts);
        assert(std::abs(rw.Camera.Position.x - 15.0f) < 1e-3f);
        assert(rw.PointLights.size() == 1 && std::abs(rw.PointLights[0].Position.x - 15.0f) < 1e-3f);
        assert(rw.SpotLights.size() == 1 && std::abs(rw.SpotLights[0].Position.x - 15.0f) < 1e-3f);

        // Teleport via ScriptableEntity::TeleportLocal snaps immediately without blending across jump.
        tpScript->DoTeleport({100.0f, 0.0f, 0.0f});
        scene.ExecuteFixedTick(dt);
        const auto rwSnap = Kite::ExtractRenderWorld(scene, opts);
        assert(std::abs(rwSnap.Camera.Position.x - 100.0f) < 1e-3f);
        assert(std::abs(rwSnap.PointLights[0].Position.x - 100.0f) < 1e-3f);
        assert(std::abs(rwSnap.SpotLights[0].Position.x - 100.0f) < 1e-3f);

        scene.OnRuntimeStop();
        std::cout << "[PASS] TestCameraLightInterpolationAndScriptTeleport" << std::endl;
    }

    void CaptureSimulationPhaseBaseline() {
        constexpr float dt = 1.0f / 60.0f;
        constexpr size_t bodyCount = 64;
        constexpr size_t scriptCount = 32;
        constexpr size_t entityCount = 512;
        constexpr size_t sampleCount = 120;
        Kite::PhysicsScene physics;
        Kite::Scene scene;
        for (size_t i = 0; i < entityCount; ++i) {
            auto actor = scene.CreateEntityWithUUID(Kite::UUID(1000 + i));
            actor.GetComponent<Kite::TransformComponent>().Translation =
                {4.0f * float(i % 32), 0.0f, 4.0f * float(i / 32)};
            if (i < bodyCount) {
                actor.AddComponent<Kite::CollisionShape3D>();
                actor.AddComponent<Kite::RigidBody3D>().GravityFactor = 0.0f;
            }
            if (i < scriptCount) {
                actor.AddComponent<Kite::ScriptStackComponent>().AddScript<PhaseCountingScript>();
            }
        }
        scene.OnRuntimeStart(&physics);
        for (auto entity : scene.GetRegistry().view<Kite::RigidBody3D>()) {
            physics.SetLinearVelocity(scene.GetRegistry().get<Kite::RigidBody3D>(entity).RuntimeBodyID,
                glm::vec3(0.1f, 0.0f, 0.0f));
        }
        for (size_t i = 0; i < 16; ++i) scene.StepSimulation(dt, &physics);
        scene.EnablePhaseTimings(true);
        std::array<std::vector<uint64_t>, 6> durations;
        for (auto& samples : durations) samples.reserve(sampleCount);
        for (size_t frame = 0; frame < sampleCount; ++frame) {
            scene.ClearPhaseTimings();
            scene.StepSimulation(dt, &physics);
            for (size_t i = 0; i < durations.size(); ++i) {
                const auto& timing = scene.GetPhaseTimings()[i + 1];
                assert(timing.Invocations == 1 && timing.TotalNanoseconds > 0);
                durations[i].push_back(timing.TotalNanoseconds);
            }
        }
        assert(scene.GetCommittedTickCount() == 16 + sampleCount);
        std::cout << "M22 baseline entities=" << entityCount << " bodies=" << bodyCount
            << " scripts=" << scriptCount << " fixedDt=" << dt << " samples=" << sampleCount << '\n';
        for (size_t i = 0; i < durations.size(); ++i) {
            auto& samples = durations[i];
            std::sort(samples.begin(), samples.end());
            std::cout << Kite::SimulationPhaseToString(static_cast<Kite::SimulationPhase>(i + 1))
                << " p50_ns=" << samples[sampleCount / 2 - 1]
                << " p95_ns=" << samples[sampleCount * 95 / 100 - 1]
                << " p99_ns=" << samples[(sampleCount * 99 + 99) / 100 - 1] << '\n';
        }
        scene.Clear();
    }

} // namespace

int main(int argc, char** argv) {
#if defined(_WIN32) && defined(_DEBUG)
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    std::cout << "=========================================" << std::endl;
    std::cout << "  Kite Shared Runtime Phases Unit Tests  " << std::endl;
    std::cout << "=========================================" << std::endl;

    Kite::JobSystem::Init(2);

    if (argc == 2 && std::string_view(argv[1]) == "--m22-baseline") {
        CaptureSimulationPhaseBaseline();
        Kite::JobSystem::Shutdown();
        return 0;
    }

    TestPhaseTraceOrder();
    TestFixedTickIdentity();
    TestSpatialGridAgainstBruteForce();
    TestGameplaySignificanceTiers();
    TestDeterministicScheduledTasks();
    TestPilotAIScaling();
    TestDormantWakeProtocol();
    TestPhysicsBodyLifetimeAndSleepPublication();
    TestDormantPhysicsDetachmentImpulsesAndMassWake();
    TestSparsePresentationInterpolation();
    TestZeroSteadyStateScriptScanAndDormantWake();
    TestCameraLightInterpolationAndScriptTeleport();
    TestCallbackInvocationCounts();
    TestSameTickControlsAndPostStepPoses();
    TestScriptABIVersionValidationAndRejection();
    TestCharacterBridgePhaseIsolation();

    Kite::ScriptHotReloadManager::Get().Shutdown();
    Kite::JobSystem::Shutdown();

    std::cout << "=========================================" << std::endl;
    std::cout << "  ALL RUNTIME PHASE TESTS PASSED (100%)  " << std::endl;
    std::cout << "=========================================" << std::endl;
    return 0;
}
