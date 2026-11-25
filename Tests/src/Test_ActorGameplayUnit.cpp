#include <Axle/Log.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/PhysicsEngine.hpp>
#include <Axle/PhysicsScene.hpp>
#include <Axle/Project.hpp>
#include <Axle/ProjectSerializer.hpp>
#include <Axle/Scene.hpp>
#include <Axle/Entity.hpp>
#include <Axle/Components.hpp>
#include <Axle/ScriptableEntity.hpp>
#include <Axle/ScriptRegistry.hpp>
#include <Axle/SceneExtraction.hpp>
#include <Axle/SceneSerializer.hpp>
#include <Axle/AssemblySerializer.hpp>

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

        // 3. AssemblySerializer round-trip
        const auto asmFile = tempDir / "ActorState.axleasset";
        CHECK(AssemblySerializer::Serialize(asmFile, parent), "Assembly serialize should succeed");
        auto targetScene = std::make_shared<Scene>();
        Entity instRoot = AssemblySerializer::Deserialize(asmFile, targetScene.get(), nullptr, glm::vec3(0.0f));
        CHECK(instRoot, "Assembly instantiate should succeed");
        auto instChildren = instRoot.GetChildren();
        CHECK(instChildren.size() == 1, "Assembly should restore child hierarchy");
        Entity instChild = instChildren[0];
        CHECK(!instChild.IsEnabledInHierarchy() && !instChild.IsVisibleSelf() &&
              instChild.IsHiddenInGame() && instChild.IsEditorOnly(),
              "Assembly instantiate must restore and propagate EntityStateComponent");
        CHECK(instChild.GetLayer() == 4 && instChild.HasGameplayTag("Unit.Scout"),
              "Assembly instantiate must restore Layer and GameplayTags");

        std::filesystem::remove_all(tempDir);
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

    Axle::PhysicsEngine::Shutdown();
    Axle::JobSystem::Shutdown();

    if (!ok) {
        std::cerr << "ActorGameplayUnitTests FAILED\n";
        return 1;
    }
    std::cout << "ActorGameplayUnitTests PASSED\n";
    return 0;
}
