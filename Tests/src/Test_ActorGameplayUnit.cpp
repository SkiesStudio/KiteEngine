#include <Axle/Log.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/PhysicsEngine.hpp>
#include <Axle/PhysicsScene.hpp>
#include <Axle/Project.hpp>
#include <Axle/ProjectSerializer.hpp>
#include <Axle/Scene.hpp>
#include <Axle/Entity.hpp>
#include <Axle/Components.hpp>
#include <Axle/PhysicsComponents.hpp>
#include <Axle/ScriptComponents.hpp>
#include <Axle/AnimationComponents.hpp>
#include <Axle/ScriptableEntity.hpp>
#include <Axle/ScriptRegistry.hpp>
#include <Axle/SceneExtraction.hpp>
#include <Axle/ScenePhysicsBridge.hpp>
#include <Axle/SceneSerializer.hpp>
#include <Axle/PrefabSerializer.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/SimulationDriver.hpp>
#include <Axle/Input.hpp>

#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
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

    class StateProbeScript final : public Axle::ScriptableEntity {
    public:
        inline static int EnableCount = 0;
        inline static int DisableCount = 0;
        inline static int UpdateCount = 0;
        inline static size_t LastTagMatchCount = 0;
        inline static size_t LastLayerMatchCount = 0;

        static void ResetCounters() {
            EnableCount = 0;
            DisableCount = 0;
            UpdateCount = 0;
            LastTagMatchCount = 0;
            LastLayerMatchCount = 0;
        }

        void OnEnable() override { ++EnableCount; }
        void OnDisable() override { ++DisableCount; }
        void OnUpdate(Axle::Timestep) override {
            ++UpdateCount;
            LastTagMatchCount = FindEntitiesByGameplayTag("Actor.Enemy", true).size();
            LastLayerMatchCount = FindEntitiesInLayer(GetLayer()).size();
        }
    };

    bool TestHierarchicalStateAndReparent() {
        auto scene = std::make_shared<Axle::Scene>();
        auto parent = scene->CreateEntity("Parent");
        auto child = scene->CreateEntity("Child");
        auto grandchild = scene->CreateEntity("Grandchild");

        CHECK(parent.IsEnabledSelf() && parent.IsEnabledInHierarchy(), "Default entity should be enabled");
        CHECK(parent.IsVisibleSelf() && parent.IsVisibleInHierarchy(), "Default entity should be visible");
        CHECK(parent.GetLayer() == 0, "Default layer should be 0");

        child.SetParent(parent);
        grandchild.SetParent(child);

        parent.SetEnabled(false);
        CHECK(!parent.IsEnabledInHierarchy(), "Parent should be disabled in hierarchy");
        CHECK(!child.IsEnabledInHierarchy() && child.IsEnabledSelf(), "Child inherits disabled state while preserving EnabledSelf");
        CHECK(!grandchild.IsEnabledInHierarchy() && grandchild.IsEnabledSelf(), "Grandchild inherits disabled state");

        parent.SetEnabled(true);
        CHECK(child.IsEnabledInHierarchy() && grandchild.IsEnabledInHierarchy(), "Subtree should re-enable with parent");

        parent.SetVisible(false);
        CHECK(!child.IsVisibleInHierarchy() && child.IsVisibleSelf(), "Visibility should propagate to children");
        parent.SetVisible(true);

        // Reparent active node under disabled parent and back
        auto orphan = scene->CreateEntity("Orphan");
        parent.SetEnabled(false);
        orphan.SetParent(parent);
        CHECK(!orphan.IsEnabledInHierarchy(), "Reparenting under disabled parent must disable child in hierarchy");
        orphan.Unparent();
        CHECK(orphan.IsEnabledInHierarchy(), "Unparenting from disabled parent must restore active state");

        // Duplicate inherits disabled parent state
        auto disabledChild = scene->CreateEntity("DisabledChild");
        disabledChild.SetLayer(7);
        disabledChild.AddGameplayTag("Faction.Red");
        disabledChild.SetParent(parent);
        auto cloned = scene->DuplicateEntity(disabledChild);
        CHECK(!cloned.IsEnabledInHierarchy(), "Duplicate under disabled parent should inherit hierarchy disabled state");
        CHECK(cloned.GetLayer() == 7, "Duplicate should preserve layer");
        CHECK(cloned.HasGameplayTag("Faction.Red"), "Duplicate should preserve gameplay tags");

        // Scene::Copy preserves state, layer, and tags
        parent.SetHiddenInGame(true);
        orphan.SetEditorOnly(true);
        auto copied = Axle::Scene::Copy(scene);
        CHECK(copied != nullptr, "Scene::Copy should succeed");
        auto copiedChild = copied->GetEntityByUUID(disabledChild.GetUUID());
        auto copiedOrphan = copied->GetEntityByUUID(orphan.GetUUID());
        CHECK(copiedChild && !copiedChild.IsEnabledInHierarchy() && copiedChild.GetLayer() == 7,
              "Scene::Copy should preserve hierarchical disabled state and layer");
        CHECK(copiedChild.HasGameplayTag("Faction.Red"), "Scene::Copy should preserve gameplay tags");
        CHECK(copiedOrphan && copiedOrphan.IsEditorOnly(), "Scene::Copy should preserve EditorOnly");

        return true;
    }

    bool TestGameplayTagsAndQueries() {
        auto scene = std::make_shared<Axle::Scene>();
        auto e1 = scene->CreateEntity("Boss");
        auto e2 = scene->CreateEntity("Grunt");
        auto e3 = scene->CreateEntity("Player");

        CHECK(e1.AddGameplayTag("Enemy.Boss"), "AddGameplayTag should succeed");
        CHECK(!e1.AddGameplayTag("Enemy.Boss"), "Duplicate gameplay tag must be rejected");
        CHECK(e2.AddGameplayTag("Enemy.Grunt"), "AddGameplayTag second entity should succeed");
        CHECK(e3.AddGameplayTag("Player.Hero"), "AddGameplayTag hero should succeed");

        CHECK(e1.HasGameplayTag("Enemy.Boss"), "Exact tag match must succeed");
        CHECK(!e1.HasGameplayTag("Enemy", false), "Exact match must not match prefix");
        CHECK(e1.HasGameplayTag("Enemy", true), "Prefix match must match hierarchical tag");
        CHECK(!e1.HasGameplayTag("Enem", true), "Prefix match must respect dot separator");

        CHECK(scene->FindEntitiesByGameplayTag("Enemy", true).size() == 2, "Subtag query should find 2 enemies");
        CHECK(scene->FindEntitiesByGameplayTag("Enemy", false).empty(), "Exact query for parent prefix must return 0");
        CHECK(scene->FindEntitiesByGameplayTag("Enemy.Boss", false).size() == 1, "Exact query should find boss");

        e1.SetLayer(5);
        e2.SetLayer(5);
        e3.SetLayer(99);
        CHECK(e3.GetLayer() == 31, "Layer index must clamp to 31");
        CHECK(scene->FindEntitiesInLayer(5).size() == 2, "FindEntitiesInLayer should return 2 entities in layer 5");
        CHECK(scene->FindEntitiesInLayer(31).size() == 1, "FindEntitiesInLayer should find clamped entity in layer 31");

        CHECK(e1.RemoveGameplayTag("Enemy.Boss"), "RemoveGameplayTag should remove existing tag");
        CHECK(!e1.HasGameplayTag("Enemy.Boss"), "Removed tag should no longer match");
        return true;
    }

    bool TestBridgeSyncPhysicsLayersAndExtraction() {
        using namespace Axle;

        auto scene = std::make_shared<Scene>();
        auto physics = std::make_unique<PhysicsScene>();

        // Layer 1 collides with Layer 2, but NOT with Layer 3
        LayerCollisionMatrix matrix;
        matrix.SetCanCollide(1, 3, false);
        CHECK(!matrix.GetCanCollide(1, 3) && !matrix.GetCanCollide(3, 1),
              "LayerCollisionMatrix mutation must be symmetric");
        CHECK(matrix.GetCanCollide(1, 2), "Default layer pair (1, 2) must collide");
        physics->SetLayerCollisionMatrix(matrix);

        auto floor = scene->CreateEntity("Floor");
        floor.SetLayer(3);
        floor.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 0.0f);
        auto& floorShape = floor.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(20.0f, 1.0f, 20.0f));
        (void)floorShape;
        floor.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Static;

        auto mover = scene->CreateEntity("Mover");
        mover.SetLayer(1);
        mover.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 2.0f, 0.0f);
        mover.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.5f));
        mover.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Dynamic;
        mover.AddGameplayTag("Actor.Enemy.Scout");

        auto& scriptStack = mover.AddComponent<ScriptStackComponent>();
        auto& slot = scriptStack.AddScript("StateProbeScript");
        slot.InstantiateScript = []() -> ScriptableEntity* { return new StateProbeScript(); };
        slot.DestroyScript = [](ScriptableEntity* ptr) { delete ptr; };
        StateProbeScript::ResetCounters();

        scene->OnRuntimeStart(physics.get());
        CHECK(StateProbeScript::EnableCount == 1, "Active script must trigger OnEnable on start");

        // Step physics: mover on layer 1 should fall through floor on layer 3!
        for (int i = 0; i < 40; ++i) {
            scene->StepSimulation(Timestep(1.0f / 60.0f), physics.get());
        }
        const float yAfterPassThrough = mover.GetComponent<TransformComponent>().Translation.y;
        CHECK(yAfterPassThrough < 0.0f, "Layer 1 body must fall through non-colliding Layer 3 floor");
        CHECK(StateProbeScript::UpdateCount == 40, "Active script must run every frame step");
        CHECK(StateProbeScript::LastTagMatchCount == 1 && StateProbeScript::LastLayerMatchCount == 1,
              "Script actor queries should return expected tag/layer counts");

        // Now move floor to Layer 2 (which collides with Layer 1) and reset mover above floor
        floor.SetLayer(2);
        const auto moverBody = mover.GetComponent<RigidBody3D>().RuntimeBodyID;
        physics->SetBodyPositionAndRotation(moverBody, glm::vec3(0.0f, 2.2f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), true);
        physics->SetLinearVelocity(moverBody, glm::vec3(0.0f));
        physics->OptimizeBroadPhase();

        for (int i = 0; i < 40; ++i) {
            scene->StepSimulation(Timestep(1.0f / 60.0f), physics.get());
        }
        const float yAfterCollide = mover.GetComponent<TransformComponent>().Translation.y;
        CHECK(yAfterCollide >= 0.8f, "Layer 1 body must rest on colliding Layer 2 floor");

        // Disable mover: body removed from Jolt simulation, OnDisable called, OnUpdate skipped
        const int updatesBeforeDisable = StateProbeScript::UpdateCount;
        mover.SetEnabled(false);
        CHECK(!physics->IsBodyInSimulation(moverBody), "Disabled entity body must be removed from Jolt simulation");
        CHECK(StateProbeScript::DisableCount == 1, "Disabling entity must fire script OnDisable");

        const float yLocked = mover.GetComponent<TransformComponent>().Translation.y;
        for (int i = 0; i < 10; ++i) {
            scene->StepSimulation(Timestep(1.0f / 60.0f), physics.get());
        }
        CHECK(StateProbeScript::UpdateCount == updatesBeforeDisable, "Disabled entity script must not receive OnUpdate");
        CHECK(std::abs(mover.GetComponent<TransformComponent>().Translation.y - yLocked) < 1e-4f,
              "Disabled entity body must remain frozen outside simulation");

        // Re-enable mover: body re-added cleanly and OnEnable + OnUpdate resume
        mover.SetEnabled(true);
        CHECK(physics->IsBodyInSimulation(moverBody), "Re-enabled entity body must be added back to simulation");
        CHECK(StateProbeScript::EnableCount == 2, "Re-enabling entity must fire script OnEnable");
        scene->StepSimulation(Timestep(1.0f / 60.0f), physics.get());
        CHECK(StateProbeScript::UpdateCount == updatesBeforeDisable + 1, "Re-enabled script must resume OnUpdate");

        // Visibility / HiddenInGame / EditorOnly extraction tests
        auto meshVis = scene->CreateEntity("MeshVis");
        meshVis.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
        auto meshHidden = scene->CreateEntity("MeshHiddenInGame");
        meshHidden.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
        meshHidden.SetHiddenInGame(true);
        auto meshEditorOnly = scene->CreateEntity("MeshEditorOnly");
        meshEditorOnly.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
        meshEditorOnly.SetEditorOnly(true);

        // Runtime mode is active right now: meshHidden & meshEditorOnly must NOT extract
        RenderWorld runtimeWorld = ExtractRenderWorld(*scene);
        CHECK(runtimeWorld.Meshes.size() == 1, "Runtime extraction should include only visible runtime meshes");

        meshVis.SetVisible(false);
        runtimeWorld = ExtractRenderWorld(*scene);
        CHECK(runtimeWorld.Meshes.empty(), "VisibleSelf=false must suppress mesh extraction");

        // Stop runtime (Editor view): meshHidden and meshEditorOnly SHOULD extract when visible
        scene->OnRuntimeStop(physics.get());
        meshVis.SetVisible(true);
        RenderWorld editWorld = ExtractRenderWorld(*scene);
        CHECK(editWorld.Meshes.size() == 3, "Edit extraction should include HiddenInGame and EditorOnly visible meshes");

        return true;
    }

    bool TestSerializationAndProjectLayers() {
        using namespace Axle;

        const auto tempDir = std::filesystem::temp_directory_path() / "AxleActorGameplayTests";
        std::filesystem::remove_all(tempDir);
        std::filesystem::create_directories(tempDir);

        // 1. ProjectConfig round-trip for LayerNames & LayerCollisionMatrix
        auto proj = Project::New(tempDir);
        proj->GetConfig().LayerNames[4] = "Player";
        proj->GetConfig().LayerNames[7] = "Projectile";
        LayerCollisionMatrix projMat;
        projMat.SetCanCollide(4, 7, false);
        proj->GetConfig().LayerCollisionMatrix = projMat.Rows;

        const auto projFile = tempDir / "Test.axleproj";
        ProjectSerializer projSer(proj);
        CHECK(projSer.Serialize(projFile), "Project serialize should succeed");

        auto loadedProj = Project::New(tempDir);
        ProjectSerializer projLoader(loadedProj);
        CHECK(projLoader.Deserialize(projFile), "Project deserialize should succeed");
        CHECK(loadedProj->GetConfig().LayerNames[4] == "Player" &&
              loadedProj->GetConfig().LayerNames[7] == "Projectile",
              "Project layer names must round-trip cleanly");
        LayerCollisionMatrix loadedMat;
        loadedMat.Rows = loadedProj->GetConfig().LayerCollisionMatrix;
        CHECK(!loadedMat.GetCanCollide(4, 7) && !loadedMat.GetCanCollide(7, 4),
              "Project collision matrix must round-trip cleanly");

        // 2. SceneSerializer round-trip for EntityStateComponent, LayerComponent, GameplayTagComponent
        auto scene = std::make_shared<Scene>();
        auto parent = scene->CreateEntity("Root");
        auto child = scene->CreateEntity("Child");
        child.SetParent(parent);
        parent.SetEnabled(false);
        child.SetVisible(false);
        child.SetHiddenInGame(true);
        child.SetEditorOnly(true);
        child.SetLayer(4);
        child.AddGameplayTag("Unit.Scout");
        child.AddGameplayTag("Team.Blue");

        const auto sceneFile = tempDir / "ActorState.axlescene";
        SceneSerializer sceneSer(scene.get(), nullptr);
        CHECK(sceneSer.Serialize(sceneFile), "Scene serialize should succeed");

        auto loadedScene = std::make_shared<Scene>();
        SceneSerializer sceneLoader(loadedScene.get(), nullptr);
        CHECK(sceneLoader.Deserialize(sceneFile), "Scene deserialize should succeed");

        Entity loadedChild = loadedScene->GetEntityByUUID(child.GetUUID());
        CHECK(loadedChild, "Loaded child must exist");
        CHECK(!loadedChild.IsEnabledInHierarchy() && loadedChild.IsEnabledSelf(),
              "Scene deserialize must re-propagate hierarchical EnabledInHierarchy");
        CHECK(!loadedChild.IsVisibleSelf() && !loadedChild.IsVisibleInHierarchy(),
              "Scene deserialize must restore VisibleSelf & VisibleInHierarchy");
        CHECK(loadedChild.IsHiddenInGame() && loadedChild.IsEditorOnly(),
              "Scene deserialize must restore HiddenInGame & EditorOnly");
        CHECK(loadedChild.GetLayer() == 4, "Scene deserialize must restore LayerComponent");
        CHECK(loadedChild.HasGameplayTag("Unit.Scout") && loadedChild.HasGameplayTag("Team.Blue"),
              "Scene deserialize must restore GameplayTagComponent");

        // 3. PrefabSerializer round-trip
        const auto asmFile = tempDir / "ActorState.axleasset";
        CHECK(PrefabSerializer::Serialize(asmFile, parent), "Prefab serialize should succeed");
        auto targetScene = std::make_shared<Scene>();
        Entity instRoot = PrefabSerializer::Deserialize(asmFile, targetScene.get(), nullptr, glm::vec3(0.0f));
        CHECK(instRoot, "Prefab instantiate should succeed");
        auto instChildren = instRoot.GetChildren();
        CHECK(instChildren.size() == 1, "Prefab should restore child hierarchy");
        Entity instChild = instChildren[0];
        CHECK(!instChild.IsEnabledInHierarchy() && !instChild.IsVisibleSelf() &&
              instChild.IsHiddenInGame() && instChild.IsEditorOnly(),
              "Prefab instantiate must restore and propagate EntityStateComponent");
        CHECK(instChild.GetLayer() == 4 && instChild.HasGameplayTag("Unit.Scout"),
              "Prefab instantiate must restore Layer and GameplayTags");

        std::filesystem::remove_all(tempDir);
        return true;
    }

    class ContactProbeScript final : public Axle::ScriptableEntity {
    public:
        int CollisionEnter = 0;
        int CollisionStay = 0;
        int CollisionExit = 0;
        int TriggerEnter = 0;
        int TriggerStay = 0;
        int TriggerExit = 0;
        Axle::UUID LastOtherUUID{ 0 };

        void OnCollisionEnter(const Axle::CollisionInfo& info) override {
            ++CollisionEnter;
            if (info.OtherEntity) LastOtherUUID = info.OtherEntity.GetUUID();
        }
        void OnCollisionStay(const Axle::CollisionInfo&) override { ++CollisionStay; }
        void OnCollisionExit(const Axle::CollisionInfo&) override { ++CollisionExit; }
        void OnTriggerEnter(Axle::Entity other) override {
            ++TriggerEnter;
            if (other) LastOtherUUID = other.GetUUID();
        }
        void OnTriggerStay(Axle::Entity) override { ++TriggerStay; }
        void OnTriggerExit(Axle::Entity) override { ++TriggerExit; }
    };

    class TickInputProbeScript final : public Axle::ScriptableEntity {
    public:
        std::vector<bool> JustPressedPerTick;
        std::vector<bool> PressedPerTick;
        std::vector<std::pair<float, float>> MouseDeltaPerTick;

        void OnFixedUpdate(Axle::Timestep) override {
            JustPressedPerTick.push_back(Axle::Input::IsActionJustPressed("Jump"));
            PressedPerTick.push_back(Axle::Input::IsActionPressed("Jump"));
            MouseDeltaPerTick.push_back(Axle::Input::GetMouseDelta());
        }
    };

    bool TestContactTriggerAndSyntheticExit() {
        using namespace Axle;

        auto scene = std::make_shared<Scene>();
        auto physics = std::make_unique<PhysicsScene>();

        auto floor = scene->CreateEntity("Floor");
        floor.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 0.0f);
        floor.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(10.0f, 0.5f, 10.0f));
        floor.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Static;

        auto ball = scene->CreateEntity("Ball");
        ball.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 1.05f, 0.0f);
        ball.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.5f));
        ball.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Dynamic;

        ContactProbeScript* probe = nullptr;
        {
            auto& stack = ball.AddComponent<ScriptStackComponent>();
            auto& slot = stack.AddScript("ContactProbeScript");
            slot.InstantiateScript = []() -> ScriptableEntity* { return new ContactProbeScript(); };
            slot.DestroyScript = [](ScriptableEntity* ptr) { delete ptr; };
        }

        scene->OnRuntimeStart(physics.get());
        struct StopGuard {
            Scene& S;
            PhysicsScene* P;
            ~StopGuard() { S.OnRuntimeStop(P); }
        } stopGuard{ *scene, physics.get() };

        probe = dynamic_cast<ContactProbeScript*>(ball.GetComponent<ScriptStackComponent>().Slots[0].GetInstance());
        CHECK(probe != nullptr, "ContactProbeScript should be instantiated");

        for (int i = 0; i < 12; ++i) {
            scene->StepSimulation(Timestep(1.0f / 60.0f), physics.get());
        }
        CHECK(probe->CollisionEnter >= 1, "Falling box onto static floor must trigger OnCollisionEnter");
        CHECK(probe->CollisionStay >= 1, "Resting box on static floor must trigger OnCollisionStay");
        CHECK(probe->CollisionExit == 0, "Contacting floor must not have exited while awake in contact");
        CHECK(probe->LastOtherUUID == floor.GetUUID(), "CollisionInfo.OtherEntity must identify Floor");

        // Disable floor mid-contact -> surviving body must deterministically receive synthetic OnCollisionExit!
        const int exitsBefore = probe->CollisionExit;
        floor.SetEnabled(false);
        scene->StepSimulation(Timestep(1.0f / 60.0f), physics.get());
        CHECK(probe->CollisionExit == exitsBefore + 1, "Disabling contacting floor must emit synthetic OnCollisionExit");

        // Sensor / Trigger test
        auto triggerZone = scene->CreateEntity("TriggerZone");
        triggerZone.GetComponent<TransformComponent>().Translation = ball.GetComponent<TransformComponent>().Translation;
        auto& trigShape = triggerZone.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(2.0f));
        trigShape.IsTrigger = true;
        triggerZone.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Static;
        ScenePhysicsBridge::CreateBodyForEntity(*scene, static_cast<entt::entity>(triggerZone), physics.get());

        for (int i = 0; i < 6; ++i) {
            scene->StepSimulation(Timestep(1.0f / 60.0f), physics.get());
        }
        CHECK(probe->TriggerEnter >= 1, "Sensor overlap must trigger OnTriggerEnter");
        CHECK(probe->TriggerStay >= 1, "Continued sensor overlap must trigger OnTriggerStay");

        const int trigExitsBefore = probe->TriggerExit;
        scene->DestroyEntity(triggerZone, physics.get());
        scene->StepSimulation(Timestep(1.0f / 60.0f), physics.get());
        CHECK(probe->TriggerExit == trigExitsBefore + 1, "Destroying trigger mid-overlap must emit synthetic OnTriggerExit");

        // CharacterController contact dispatch test
        auto hero = scene->CreateEntity("Hero");
        hero.GetComponent<TransformComponent>().Translation = glm::vec3(5.0f, 1.0f, 0.0f);
        auto& ccc = hero.AddComponent<CharacterControllerComponent>();
        ccc.Settings.Gravity = glm::vec3(0.0f, -19.62f, 0.0f);
        ContactProbeScript* charProbe = nullptr;
        {
            auto& stack = hero.AddComponent<ScriptStackComponent>();
            auto& slot = stack.AddScript("ContactProbeScript");
            slot.InstantiateScript = []() -> ScriptableEntity* { return new ContactProbeScript(); };
            slot.DestroyScript = [](ScriptableEntity* ptr) { delete ptr; };
        }
        auto charFloor = scene->CreateEntity("CharFloor");
        charFloor.GetComponent<TransformComponent>().Translation = glm::vec3(5.0f, 0.0f, 0.0f);
        charFloor.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(5.0f, 0.5f, 5.0f));
        charFloor.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Static;

        scene->OnRuntimeStop(physics.get());
        scene->OnRuntimeStart(physics.get());
        charProbe = dynamic_cast<ContactProbeScript*>(hero.GetComponent<ScriptStackComponent>().Slots[0].GetInstance());
        for (int i = 0; i < 20; ++i) {
            scene->StepSimulation(Timestep(1.0f / 60.0f), physics.get());
        }
        CHECK(charProbe && charProbe->CollisionEnter >= 1, "CharacterController must report collision contacts to scripts");

        scene->OnRuntimeStop(physics.get());
        return true;
    }

    bool TestSceneEventBus() {
        using namespace Axle;

        auto scene = std::make_shared<Scene>();
        auto& bus = scene->GetEventBus();

        int pingCount = 0;
        int pongCount = 0;
        u64 pingSub = 0;
        u64 unsubTarget = 0;
        int removedListenerHits = 0;

        pingSub = bus.Subscribe("Ping", UUID(101), [&](const SceneEvent& ev) {
            ++pingCount;
            if (unsubTarget != 0) {
                bus.Unsubscribe(unsubTarget); // Mid-dispatch unsubscribe safety
            }
            bus.Publish(SceneEvent{ "Pong", ev.SenderUUID, UUID(0), static_cast<i64>(pingCount) });
        });
        unsubTarget = bus.Subscribe("Ping", UUID(102), [&](const SceneEvent&) {
            ++removedListenerHits;
        });
        bus.Subscribe("Pong", UUID(101), [&](const SceneEvent& ev) {
            ++pongCount;
            // Recursive re-publish to verify maxDrainDepth=4 cap
            const i64 val = std::get<i64>(ev.Payload);
            bus.Publish(SceneEvent{ "Loop", UUID(0), UUID(0), val + 1 });
        });
        int loopHits = 0;
        bus.Subscribe("Loop", UUID(101), [&](const SceneEvent&) {
            ++loopHits;
            bus.Publish(SceneEvent{ "Loop" });
        });

        bus.Publish(SceneEvent{ "Ping", UUID(555) });
        bus.Drain(4);
        CHECK(pingCount == 1, "Ping should dispatch once");
        CHECK(removedListenerHits == 0, "Listener unsubscribed mid-dispatch must not fire");
        CHECK(pongCount == 1, "Re-entrant Pong published during Drain must dispatch within depth budget");
        CHECK(loopHits == 2, "Infinite loop events must stop deterministically at maxDrainDepth=4");
        bus.ClearPendingEvents();

        // Owner teardown removes owner subscriptions & Scene::Copy isolates EventBus
        auto copied = Scene::Copy(scene);
        CHECK(copied->GetEventBus().GetSubscriptionCount() == 0, "Scene::Copy must not copy live SceneEventBus subscriptions");
        bus.UnsubscribeByOwner(UUID(101));
        CHECK(bus.GetSubscriptionCount() == 0, "UnsubscribeByOwner must remove all remaining subscriptions for owner");
        (void)pingSub;
        return true;
    }

    bool TestTickLatchedInputActionMapAndCursorLockAntiSpike() {
        using namespace Axle;

        // Isolate InputContext so global state is restored after test
        struct InputRestore {
            const InputContext* Prev = Input::GetInputContext();
            ~InputRestore() {
                Input::SetGameplayInputBlocked(false);
                Input::GetActionMap().LoadDefaultBindings();
                Input::SetInputContext(Prev);
            }
        } restore;

        bool keyDownSpace = false;
        CursorMode mode = CursorMode::Normal;
        InputContext testCtx{};
        testCtx.IsKeyPressedFn = nullptr;
        static bool* sSpacePtr = nullptr;
        static CursorMode* sModePtr = nullptr;
        static std::pair<float, float> sCursorPos{ 100.0f, 100.0f };
        sSpacePtr = &keyDownSpace;
        sModePtr = &mode;
        testCtx.IsKeyPressedFn = [](KeyCode key) { return key == KeyCode::Space && *sSpacePtr; };
        testCtx.IsMouseButtonPressedFn = [](MouseCode) { return false; };
        testCtx.GetMousePositionFn = []() { return sCursorPos; };
        testCtx.GetCursorModeFn = []() { return *sModePtr; };
        testCtx.SetCursorModeFn = [](CursorMode m) { *sModePtr = m; };
        Input::SetInputContext(&testCtx);
        Input::SetGameplayInputBlocked(false);
        Input::GetActionMap().LoadDefaultBindings();

        auto scene = std::make_shared<Scene>();
        auto actor = scene->CreateEntity("InputProbe");
        auto& stack = actor.AddComponent<ScriptStackComponent>();
        auto& slot = stack.AddScript("TickInputProbeScript");
        slot.InstantiateScript = []() -> ScriptableEntity* { return new TickInputProbeScript(); };
        slot.DestroyScript = [](ScriptableEntity* ptr) { delete ptr; };
        scene->OnRuntimeStart(nullptr);
        auto* probe = dynamic_cast<TickInputProbeScript*>(slot.GetInstance());
        CHECK(probe != nullptr, "TickInputProbeScript should instantiate");

        SimulationDriver driver(1.0f / 60.0f);
        auto& adapter = driver.GetInputAdapter();

        // 1. Sub-tick frame (ticks == 0): Space pressed must remain latched until next real tick!
        keyDownSpace = true;
        driver.AdvanceFrame(0.004f, *scene, nullptr);
        CHECK(probe->JustPressedPerTick.empty(), "Zero fixed ticks should run when dt < fixedTimestep");

        // 2. Catch-up frame (ticks == 3, 0.052s): JustPressed fires ONLY on tick 0, Pressed on all 3 ticks
        driver.AdvanceFrame(0.052f, *scene, nullptr);
        CHECK(probe->JustPressedPerTick.size() == 3, "Three fixed ticks should run for ~0.056s accumulated time");
        CHECK(probe->JustPressedPerTick[0] && !probe->JustPressedPerTick[1] && !probe->JustPressedPerTick[2],
              "Action JustPressed must fire exclusively on tick 0 after sub-tick latching");
        CHECK(probe->PressedPerTick[0] && probe->PressedPerTick[1] && probe->PressedPerTick[2],
              "Action Pressed must remain held across all 3 ticks");

        // 3. CursorMode::Locked anti-spike: warp cursor to (640,360) upon lock transition -> delta must be (0,0)
        probe->MouseDeltaPerTick.clear();
        mode = CursorMode::Locked;
        sCursorPos = { 640.0f, 360.0f };
        driver.AdvanceFrame(1.0f / 60.0f, *scene, nullptr);
        CHECK(probe->MouseDeltaPerTick.size() == 1 &&
              std::abs(probe->MouseDeltaPerTick[0].first) < 1e-4f &&
              std::abs(probe->MouseDeltaPerTick[0].second) < 1e-4f,
              "CursorMode::Locked transition frame must suppress warp spike delta");

        // Next frame movement produces exact delta
        probe->MouseDeltaPerTick.clear();
        sCursorPos = { 655.0f, 352.0f };
        driver.AdvanceFrame(1.0f / 60.0f, *scene, nullptr);
        CHECK(probe->MouseDeltaPerTick.size() == 1 &&
              std::abs(probe->MouseDeltaPerTick[0].first - 15.0f) < 1e-3f &&
              std::abs(probe->MouseDeltaPerTick[0].second + 8.0f) < 1e-3f,
              "Post-lock mouse motion must report exact delta");

        // 4. Focus blocking & PlayerIndex seam
        Input::SetGameplayInputBlocked(true);
        CHECK(!Input::IsActionPressed("Jump"),
              "Blocked gameplay input must suppress IsActionPressed");
        Input::SetGameplayInputBlocked(false);
        CHECK(!Input::IsActionPressed("Jump", 1), "PlayerIndex != 0 must safely return false");

        // 5. ProjectSerializer InputBindings round-trip
        const auto tempDir = std::filesystem::temp_directory_path() / "AxleInputBindingsTest";
        std::filesystem::remove_all(tempDir);
        std::filesystem::create_directories(tempDir);
        auto proj = Project::New(tempDir);
        proj->GetConfig().InputActions.push_back({ "Dash", { { 0, static_cast<int>(KeyCode::Q) } } });
        proj->GetConfig().InputAxes.push_back({ "Strafe", 0.05f, { { 0, static_cast<int>(KeyCode::D), static_cast<int>(KeyCode::A), 1.0f, 0.0f, 1.0f } } });
        const auto projFile = tempDir / "InputTest.axleproj";
        ProjectSerializer pser(proj);
        CHECK(pser.Serialize(projFile), "Project serialize with InputBindings should succeed");
        auto loadedProj = Project::New(tempDir);
        ProjectSerializer pload(loadedProj);
        CHECK(pload.Deserialize(projFile), "Project deserialize with InputBindings should succeed");
        CHECK(loadedProj->GetConfig().InputActions.size() == 1 &&
              loadedProj->GetConfig().InputActions[0].Name == "Dash",
              "Project InputActions must round-trip cleanly");
        CHECK(loadedProj->GetConfig().InputAxes.size() == 1 &&
              loadedProj->GetConfig().InputAxes[0].Name == "Strafe",
              "Project InputAxes must round-trip cleanly");

        std::filesystem::remove_all(tempDir);
        scene->OnRuntimeStop(nullptr);
        return true;
    }

    bool TestPossessionAndPrefabInstanceIdentity() {
        using namespace Axle;

        struct InputRestore {
            const InputContext* Prev = Input::GetInputContext();
            ~InputRestore() {
                Input::SetGameplayInputBlocked(false);
                Input::SetInputContext(Prev);
            }
        } restore;

        static bool sKeyW = false;
        static bool sKeyShift = false;
        InputContext testCtx{};
        testCtx.IsKeyPressedFn = [](KeyCode key) {
            if (key == KeyCode::W) return sKeyW;
            if (key == KeyCode::LeftShift) return sKeyShift;
            return false;
        };
        testCtx.IsMouseButtonPressedFn = [](MouseCode) { return false; };
        testCtx.GetMousePositionFn = []() { return std::pair<f32, f32>{ 0.0f, 0.0f }; };
        testCtx.GetCursorModeFn = []() { return CursorMode::Normal; };
        Input::SetInputContext(&testCtx);
        Input::SetGameplayInputBlocked(false);
        Input::GetActionMap().LoadDefaultBindings();

        auto scene = std::make_shared<Scene>();
        auto physics = std::make_unique<PhysicsScene>();
        auto floor = scene->CreateEntity("Ground");
        floor.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, -0.5f, 0.0f);
        floor.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(20.0f, 0.5f, 20.0f));
        floor.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Static;

        auto pawn = scene->CreateEntity("HeroPawn");
        pawn.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.5f, 0.0f);
        pawn.AddComponent<CharacterControllerComponent>().Settings.Gravity = glm::vec3(0.0f, -19.62f, 0.0f);

        auto controller = scene->CreateEntity("PlayerController");
        auto& pcc = controller.AddComponent<PlayerControllerComponent>();
        pcc.PossessedPawnUUID = pawn.GetUUID();
        pcc.AutoPossessOnStart = true;

        scene->OnRuntimeStart(physics.get());
        CHECK(scene->GetPossessedPawn(controller) == pawn, "AutoPossessOnStart must bind possessed pawn");
        CHECK(pawn.HasComponent<PawnControlInputComponent>(), "Possession must ensure PawnControlInputComponent exists");

        sKeyW = true;
        sKeyShift = true;
        SimulationDriver driver(1.0f / 60.0f);
        const float startZ = pawn.GetComponent<TransformComponent>().Translation.z;
        for (int i = 0; i < 15; ++i) {
            driver.AdvanceFrame(1.0f / 60.0f, *scene, physics.get());
        }
        const float movedZ = pawn.GetComponent<TransformComponent>().Translation.z;
        CHECK(movedZ > startZ + 0.1f, "Possessed CharacterController must advance along W Move axis");
        CHECK(pawn.GetComponent<CharacterControllerComponent>().IsRunning, "Possessed pawn must receive Sprint state");

        // Scene::Copy remaps PossessedPawnUUID onto copied pawn UUID
        auto copied = Scene::Copy(scene);
        auto copiedCtrl = copied->GetEntityByUUID(controller.GetUUID());
        CHECK(copiedCtrl && copied->GetPossessedPawn(copiedCtrl) == copied->GetEntityByUUID(pawn.GetUUID()),
              "Scene::Copy must preserve PossessedPawnUUID mapping");

        // PrefabInstanceComponent serialization + PrefabSerializer Deserialize identity tracking
        const auto tempDir = std::filesystem::temp_directory_path() / "AxlePrefabIdentityTest";
        std::filesystem::remove_all(tempDir);
        std::filesystem::create_directories(tempDir);
        auto root = scene->CreateEntity("PrefabRoot");
        auto child = scene->CreateEntity("PrefabChild");
        child.SetParent(root);
        const auto prefabPath = tempDir / "UnitPrefab.axleasset";
        CHECK(PrefabSerializer::Serialize(prefabPath, root), "Prefab serialize should succeed");
        uint64_t expectedSourceUUID = 0;
        CHECK(FileSystem::ReadFileIdentity(prefabPath, expectedSourceUUID, nullptr) && expectedSourceUUID != 0,
              "UnitPrefab.axleasset must carry AF-01 file identity");

        auto targetScene = std::make_shared<Scene>();
        Entity instRoot = PrefabSerializer::Deserialize(prefabPath, targetScene.get(), nullptr, glm::vec3(1.0f, 0.0f, 0.0f));
        CHECK(instRoot && instRoot.HasComponent<PrefabInstanceComponent>(),
              "PrefabSerializer::Deserialize must attach PrefabInstanceComponent on root");
        const auto& rootPic = instRoot.GetComponent<PrefabInstanceComponent>();
        CHECK(rootPic.IsRoot && rootPic.SourceUUID == UUID(expectedSourceUUID) && rootPic.InstanceNodeUUID == root.GetUUID(),
              "Root PrefabInstanceComponent metadata must match source AF-01 UUID and root node UUID");
        auto instChildren = instRoot.GetChildren();
        CHECK(instChildren.size() == 1 && instChildren[0].HasComponent<PrefabInstanceComponent>(),
              "PrefabSerializer::Deserialize must attach PrefabInstanceComponent on child");
        const auto& childPic = instChildren[0].GetComponent<PrefabInstanceComponent>();
        CHECK(!childPic.IsRoot && childPic.SourceUUID == UUID(expectedSourceUUID) && childPic.InstanceNodeUUID == child.GetUUID(),
              "Child PrefabInstanceComponent must record root SourceUUID and child InstanceNodeUUID");

        // SceneSerializer round-trip of PrefabInstanceComponent & PlayerControllerComponent
        const auto sceneFile = tempDir / "PrefabScene.axlescene";
        SceneSerializer sser(targetScene.get(), nullptr);
        CHECK(sser.Serialize(sceneFile), "Scene serialize with PrefabInstanceComponent should succeed");
        auto reloaded = std::make_shared<Scene>();
        SceneSerializer sload(reloaded.get(), nullptr);
        CHECK(sload.Deserialize(sceneFile), "Scene deserialize with PrefabInstanceComponent should succeed");
        Entity relChild = reloaded->GetEntityByUUID(instChildren[0].GetUUID());
        CHECK(relChild && relChild.HasComponent<PrefabInstanceComponent>() &&
              relChild.GetComponent<PrefabInstanceComponent>().InstanceNodeUUID == child.GetUUID(),
              "SceneSerializer must preserve PrefabInstanceComponent");

        std::filesystem::remove_all(tempDir);
        scene->OnRuntimeStop(physics.get());
        return true;
    }

}

int main() {
    Axle::Log::Init();
    Axle::JobSystem::Init();
    Axle::PhysicsEngine::Init();

    bool ok = true;
    ok = ok && TestHierarchicalStateAndReparent();
    ok = ok && TestGameplayTagsAndQueries();
    ok = ok && TestBridgeSyncPhysicsLayersAndExtraction();
    ok = ok && TestSerializationAndProjectLayers();
    ok = ok && TestContactTriggerAndSyntheticExit();
    ok = ok && TestSceneEventBus();
    ok = ok && TestTickLatchedInputActionMapAndCursorLockAntiSpike();
    ok = ok && TestPossessionAndPrefabInstanceIdentity();

    Axle::PhysicsEngine::Shutdown();
    Axle::JobSystem::Shutdown();

    if (!ok) {
        std::cerr << "ActorGameplayUnitTests FAILED\n";
        return 1;
    }
    std::cout << "ActorGameplayUnitTests PASSED\n";
    return 0;
}
