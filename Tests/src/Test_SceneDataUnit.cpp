#include <Kite/SceneData.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/JobSystem.hpp>

#include <iostream>
#include <cassert>
#include <string>

#define TEST_ASSERT(cond, msg) \
    do { \
        if (!(cond)) { \
            std::cerr << "[FAIL] " << __FUNCTION__ << ":" << __LINE__ << " - " << msg << std::endl; \
            return false; \
        } \
    } while(0)

namespace {

    bool TestSceneDataLifecycle() {
        std::cout << "[RUN] TestSceneDataLifecycle..." << std::endl;

        Kite::SceneData scene;
        TEST_ASSERT(scene.GetSceneGeneration() == 1, "Initial generation should be 1");
        TEST_ASSERT(scene.GetTransformRevision() == 1, "Initial transform revision should be 1");

        Kite::Entity e1 = scene.CreateEntity("Entity1");
        TEST_ASSERT(e1, "Entity1 must be valid");
        TEST_ASSERT(e1.GetName() == "Entity1", "Entity1 tag mismatch");
        TEST_ASSERT(e1.HasComponent<Kite::IDComponent>(), "IDComponent missing");
        TEST_ASSERT(e1.HasComponent<Kite::TagComponent>(), "TagComponent missing");
        TEST_ASSERT(e1.HasComponent<Kite::TransformComponent>(), "TransformComponent missing");
        TEST_ASSERT(e1.HasComponent<Kite::HierarchyComponent>(), "HierarchyComponent missing");

        Kite::UUID uuid1 = e1.GetUUID();
        TEST_ASSERT((uint64_t)uuid1 != 0, "UUID must be non-zero");
        TEST_ASSERT(scene.GetEntityByUUID(uuid1) == e1, "GetEntityByUUID lookup must return e1");

        Kite::Entity e2 = scene.CreateEntityWithUUID(Kite::UUID(9999), "Entity2");
        TEST_ASSERT(e2.GetUUID() == Kite::UUID(9999), "UUID mismatch for e2");
        TEST_ASSERT(scene.GetEntityByUUID(Kite::UUID(9999)) == e2, "Lookup for 9999 must succeed");
        TEST_ASSERT(!scene.CreateEntityWithUUID(Kite::UUID(9999)), "Duplicate scene UUID must be rejected");

        uint32_t genBefore = scene.GetSceneGeneration();
        uint64_t revBefore = scene.GetTransformRevision();
        scene.DestroyEntity(e1);
        TEST_ASSERT(!e1, "e1 must be invalid after destruction");
        TEST_ASSERT(scene.GetSceneGeneration() > genBefore, "Scene generation must increase after destroy");
        TEST_ASSERT(scene.GetTransformRevision() > revBefore, "Transform revision must increase after destroy");

        scene.Clear();
        TEST_ASSERT(!scene.GetEntityByUUID(Kite::UUID(9999)), "All entities cleared");
        auto recreated = scene.CreateEntityWithUUID(Kite::UUID(9999));
        TEST_ASSERT(recreated && scene.GetEntityByUUID(Kite::UUID(9999)) == recreated,
            "A UUID is reusable after clearing the scene");

        std::cout << "[PASS] TestSceneDataLifecycle" << std::endl;
        return true;
    }

    bool TestSceneDataHierarchyAndCycleRejection() {
        std::cout << "[RUN] TestSceneDataHierarchyAndCycleRejection..." << std::endl;

        Kite::SceneData scene;
        Kite::Entity root = scene.CreateEntity("Root");
        Kite::Entity child = scene.CreateEntity("Child");
        Kite::Entity grandchild = scene.CreateEntity("Grandchild");

        child.SetParent(root, false);
        grandchild.SetParent(child, false);

        TEST_ASSERT(child.GetParent() == root, "Child parent must be Root");
        TEST_ASSERT(grandchild.GetParent() == child, "Grandchild parent must be Child");
        TEST_ASSERT(grandchild.IsChildOf(root), "Grandchild must be child of Root");
        TEST_ASSERT(child.IsChildOf(root), "Child must be child of Root");
        TEST_ASSERT(!root.IsChildOf(child), "Root must not be child of Child");

        // Attempt illegal cycle: reparenting root to grandchild
        root.SetParent(grandchild, false);
        TEST_ASSERT(root.GetParent() != grandchild, "Cycle parenting must be rejected");
        TEST_ASSERT(!root.GetParent(), "Root should still have no parent");

        // Attempt self-parenting
        root.SetParent(root, false);
        TEST_ASSERT(root.GetParent() != root, "Self-parenting must be rejected");

        // Unparenting
        child.Unparent(false);
        TEST_ASSERT(!child.GetParent(), "Child must be unparented");
        TEST_ASSERT(!grandchild.IsChildOf(root), "Grandchild is no longer child of Root");

        std::cout << "[PASS] TestSceneDataHierarchyAndCycleRejection" << std::endl;
        return true;
    }

    bool TestSceneDataTransformEvaluation() {
        std::cout << "[RUN] TestSceneDataTransformEvaluation..." << std::endl;

        Kite::SceneData scene;
        Kite::Entity parent = scene.CreateEntity("Parent");
        Kite::Entity child = scene.CreateEntity("Child");
        child.SetParent(parent, false);

        parent.GetComponent<Kite::TransformComponent>().Translation = glm::vec3(10.0f, 0.0f, 0.0f);
        child.GetComponent<Kite::TransformComponent>().Translation = glm::vec3(0.0f, 5.0f, 0.0f);

        uint64_t rev0 = scene.GetTransformRevision();
        scene.UpdateWorldTransforms();
        uint64_t rev1 = scene.GetTransformRevision();
        TEST_ASSERT(rev1 > rev0, "Transform revision must increment after UpdateWorldTransforms");

        glm::mat4 childWorld = child.GetWorldTransform();
        glm::vec3 worldPos = glm::vec3(childWorld[3]);
        TEST_ASSERT(std::abs(worldPos.x - 10.0f) < 1e-4f, "Child world X must be 10");
        TEST_ASSERT(std::abs(worldPos.y - 5.0f) < 1e-4f, "Child world Y must be 5");

        // Recompute world transform specifically
        parent.GetComponent<Kite::TransformComponent>().Translation = glm::vec3(20.0f, 0.0f, 0.0f);
        glm::mat4 recomputed = child.RecomputeWorldTransform();
        glm::vec3 recomputedPos = glm::vec3(recomputed[3]);
        TEST_ASSERT(std::abs(recomputedPos.x - 20.0f) < 1e-4f, "Child recomputed X must be 20");
        TEST_ASSERT(scene.GetTransformRevision() > rev1, "Transform revision must increment after RecomputeWorldTransform");

        std::cout << "[PASS] TestSceneDataTransformEvaluation" << std::endl;
        return true;
    }

    bool TestSceneDataComponentCodecsAndCopy() {
        // Concrete component providers are explicitly installed by composition.
        Kite::RegisterRuntimeComponentCodecs();
        std::cout << "[RUN] TestSceneDataComponentCodecsAndCopy..." << std::endl;

        auto srcScene = std::make_shared<Kite::SceneData>();
        Kite::Entity e = srcScene->CreateEntity("CustomEntity");
        e.GetComponent<Kite::TransformComponent>().Translation = glm::vec3(1.0f, 2.0f, 3.0f);

        // Add DirectionalLightComponent
        auto& dlc = e.AddComponent<Kite::DirectionalLightComponent>();
        dlc.Color = glm::vec3(1.0f, 0.8f, 0.6f);
        dlc.Intensity = 5.0f;

        // Add RigidBody3D & CollisionShape3D
        auto& rb = e.AddComponent<Kite::RigidBody3D>();
        rb.Mass = 10.0f;
        rb.IsDynamic = true;

        auto& cs = e.AddComponent<Kite::CollisionShape3D>();
        cs.ShapeType = Kite::CollisionShapeType::Box;
        cs.HalfExtent = glm::vec3(0.5f);

        // Add ScriptStackComponent
        auto& stack = e.AddComponent<Kite::ScriptStackComponent>("TestScript");
        stack.PrimarySlot()->FloatFields["Speed"] = 12.5f;

        // Add VolumetricFogComponent
        auto& vfc = e.AddComponent<Kite::VolumetricFogComponent>();
        vfc.Enabled = true;
        vfc.Density = 0.065f;
        vfc.HeightFalloff = 0.18f;
        vfc.ScatteringAsymmetry = 0.62f;
        vfc.Color = glm::vec3(0.45f, 0.72f, 0.91f);
        vfc.MaxDistance = 140.0f;
        vfc.Intensity = 1.35f;

        // Perform Deep Copy via SceneData::Copy
        auto dstScene = Kite::SceneData::Copy(srcScene);
        TEST_ASSERT(dstScene != nullptr, "Copy must succeed");

        Kite::Entity copied = dstScene->GetEntityByUUID(e.GetUUID());
        TEST_ASSERT(copied, "Copied entity must exist with same UUID");
        TEST_ASSERT(copied.GetName() == "CustomEntity", "Tag must match");

        // Verify TransformComponent
        TEST_ASSERT(copied.HasComponent<Kite::TransformComponent>(), "Must have TransformComponent");
        glm::vec3 t = copied.GetComponent<Kite::TransformComponent>().Translation;
        TEST_ASSERT(std::abs(t.x - 1.0f) < 1e-4f && std::abs(t.y - 2.0f) < 1e-4f && std::abs(t.z - 3.0f) < 1e-4f, "Translation must match");

        // Verify DirectionalLightComponent
        TEST_ASSERT(copied.HasComponent<Kite::DirectionalLightComponent>(), "Must have DirectionalLightComponent");
        TEST_ASSERT(copied.GetComponent<Kite::DirectionalLightComponent>().Intensity == 5.0f, "Light intensity must match");

        // Verify RigidBody3D
        TEST_ASSERT(copied.HasComponent<Kite::RigidBody3D>(), "Must have RigidBody3D");
        TEST_ASSERT(copied.GetComponent<Kite::RigidBody3D>().Mass == 10.0f, "Mass must match");

        // Verify ScriptStackComponent
        TEST_ASSERT(copied.HasComponent<Kite::ScriptStackComponent>(), "Must have ScriptStackComponent");
        const auto& copiedStack = copied.GetComponent<Kite::ScriptStackComponent>();
        TEST_ASSERT(!copiedStack.Empty(), "ScriptStackComponent must have 1 slot");
        const auto* copiedSlot = copiedStack.PrimarySlot();
        TEST_ASSERT(copiedSlot->ScriptName == "TestScript", "Script name must match");
        TEST_ASSERT(copiedSlot->FloatFields.at("Speed") == 12.5f, "Script float field must match");
        TEST_ASSERT(copiedSlot->GetInstance() == nullptr, "Runtime instance must be null in copied scene");

        // Verify VolumetricFogComponent codec & serialization round trip
        TEST_ASSERT(copied.HasComponent<Kite::VolumetricFogComponent>(), "Must have VolumetricFogComponent");
        const auto& copiedFog = copied.GetComponent<Kite::VolumetricFogComponent>();
        TEST_ASSERT(copiedFog.Enabled &&
                    std::abs(copiedFog.Density - 0.065f) < 1e-5f &&
                    std::abs(copiedFog.HeightFalloff - 0.18f) < 1e-5f &&
                    std::abs(copiedFog.ScatteringAsymmetry - 0.62f) < 1e-5f &&
                    std::abs(copiedFog.Color.r - 0.45f) < 1e-5f &&
                    std::abs(copiedFog.Color.g - 0.72f) < 1e-5f &&
                    std::abs(copiedFog.Color.b - 0.91f) < 1e-5f &&
                    std::abs(copiedFog.MaxDistance - 140.0f) < 1e-4f &&
                    std::abs(copiedFog.Intensity - 1.35f) < 1e-5f,
            "VolumetricFogComponent fields must survive codec deep copy");

        Kite::SceneSerializer fogWriter(srcScene.get());
        const std::string fogYaml = fogWriter.SerializeToString();
        TEST_ASSERT(fogYaml.find("VolumetricFogComponent:") != std::string::npos,
            "SceneSerializer must serialize VolumetricFogComponent");
        auto restoredFogScene = std::make_shared<Kite::SceneData>();
        Kite::SceneSerializer fogReader(restoredFogScene.get());
        TEST_ASSERT(fogReader.DeserializeFromString(fogYaml),
            "SceneSerializer must deserialize VolumetricFogComponent");
        Kite::Entity restoredFogEntity = restoredFogScene->GetEntityByUUID(e.GetUUID());
        TEST_ASSERT(restoredFogEntity && restoredFogEntity.HasComponent<Kite::VolumetricFogComponent>(),
            "Restored entity must carry VolumetricFogComponent");
        const auto& rf = restoredFogEntity.GetComponent<Kite::VolumetricFogComponent>();
        TEST_ASSERT(rf.Enabled &&
                    std::abs(rf.Density - 0.065f) < 1e-5f &&
                    std::abs(rf.HeightFalloff - 0.18f) < 1e-5f &&
                    std::abs(rf.ScatteringAsymmetry - 0.62f) < 1e-5f &&
                    std::abs(rf.MaxDistance - 140.0f) < 1e-4f &&
                    std::abs(rf.Intensity - 1.35f) < 1e-5f,
            "VolumetricFogComponent YAML round trip must preserve all values");

        std::cout << "[PASS] TestSceneDataComponentCodecsAndCopy" << std::endl;
        return true;
    }

    bool TestSceneDataPassiveExtensionPreservation() {
        std::cout << "[RUN] TestSceneDataPassiveExtensionPreservation..." << std::endl;

        auto srcScene = std::make_shared<Kite::SceneData>();
        Kite::Entity entity = srcScene->CreateEntity("VehicleCarrier");

        // Store arbitrary passive extension sections (e.g. unknown plugin or VehicleComponent)
        std::vector<std::string> lines = {
            "      Mass: 1500.0",
            "      MaxEngineTorque: 500.0",
            "      WheelCount: 4"
        };
        srcScene->StorePassiveSection(entity, "VehicleComponent", lines);
        TEST_ASSERT(srcScene->HasPassiveSections(entity), "Entity must report passive sections");

        const auto* sections = srcScene->GetPassiveSections(entity);
        TEST_ASSERT(sections != nullptr && sections->size() == 1, "Sections count must be 1");
        TEST_ASSERT(sections->at(0).SectionName == "VehicleComponent", "Section name mismatch");

        // 1. Serialize to string
        Kite::SceneSerializer serializer(srcScene.get());
        std::string serialized = serializer.SerializeToString();
        TEST_ASSERT(!serialized.empty(), "Serialized string must not be empty");
        TEST_ASSERT(serialized.find("VehicleComponent:") != std::string::npos, "Serialized output must contain VehicleComponent");
        TEST_ASSERT(serialized.find("Mass: 1500.0") != std::string::npos, "Serialized output must contain Vehicle lines");

        // 2. Deserialize into a clean new SceneData
        auto restoredScene = std::make_shared<Kite::SceneData>();
        Kite::SceneSerializer deserializer(restoredScene.get());
        bool deserialized = deserializer.DeserializeFromString(serialized);
        TEST_ASSERT(deserialized, "Deserialization must succeed");

        Kite::Entity restoredEntity = restoredScene->GetEntityByUUID(entity.GetUUID());
        TEST_ASSERT(restoredEntity, "Restored entity must be valid");
        TEST_ASSERT(restoredScene->HasPassiveSections(restoredEntity), "Restored entity must preserve passive section");

        const auto* restoredSections = restoredScene->GetPassiveSections(restoredEntity);
        TEST_ASSERT(restoredSections != nullptr && restoredSections->size() == 1, "Restored sections count must be 1");
        TEST_ASSERT(restoredSections->at(0).SectionName == "VehicleComponent", "Restored section name must match");
        TEST_ASSERT(restoredSections->at(0).Lines.size() == 3, "Restored lines count must be 3");

        // 3. Deep copy must also preserve passive sections
        auto copiedScene = Kite::SceneData::Copy(restoredScene);
        Kite::Entity copiedEntity = copiedScene->GetEntityByUUID(entity.GetUUID());
        TEST_ASSERT(copiedEntity, "Copied entity must be valid");
        TEST_ASSERT(copiedScene->HasPassiveSections(copiedEntity), "Copied entity must preserve passive section");

        std::cout << "[PASS] TestSceneDataPassiveExtensionPreservation" << std::endl;
        return true;
    }

    bool TestSceneFacadeParity() {
        std::cout << "[RUN] TestSceneFacadeParity..." << std::endl;

        // Verify that Scene correctly inherits SceneData and works interchangeably
        auto scene = std::make_shared<Kite::Scene>();
        Kite::SceneData* sceneData = scene.get();

        Kite::Entity e = sceneData->CreateEntity("FacadeEntity");
        TEST_ASSERT(e.GetScene() == scene.get(), "Entity GetScene must return Scene*");
        TEST_ASSERT(e.GetSceneData() == sceneData, "Entity GetSceneData must return SceneData*");

        e.GetComponent<Kite::TransformComponent>().Translation = glm::vec3(5.0f, 10.0f, 15.0f);
        scene->UpdateWorldTransforms();

        glm::mat4 world = sceneData->GetWorldTransform((entt::entity)e);
        glm::vec3 pos = glm::vec3(world[3]);
        TEST_ASSERT(std::abs(pos.x - 5.0f) < 1e-4f && std::abs(pos.y - 10.0f) < 1e-4f && std::abs(pos.z - 15.0f) < 1e-4f, "Transform must match through SceneData");

        // Scene deep copy
        auto sceneCopy = Kite::Scene::Copy(scene);
        TEST_ASSERT(sceneCopy != nullptr, "Scene::Copy must succeed");
        Kite::Entity copiedEntity = sceneCopy->GetEntityByUUID(e.GetUUID());
        TEST_ASSERT(copiedEntity, "Entity must exist in SceneCopy");
        TEST_ASSERT(copiedEntity.GetName() == "FacadeEntity", "Name must match");

        std::cout << "[PASS] TestSceneFacadeParity" << std::endl;
        return true;
    }

    bool TestDirtyOnlyEffectiveTransformRevision() {
        std::cout << "[RUN] TestDirtyOnlyEffectiveTransformRevision..." << std::endl;

        Kite::Scene scene;
        Kite::Entity flat = scene.CreateEntity("Flat");
        for (int i = 0; i < 128; ++i) scene.CreateEntity("Static prop");
        flat.GetComponent<Kite::TransformComponent>().Translation = {1.0f, 2.0f, 3.0f};
        scene.UpdateWorldTransforms();

        const uint64_t eff0 = scene.GetEffectiveTransformRevision();
        const uint64_t rev0 = scene.GetTransformRevision();
        const auto initialMetrics = scene.GetTransformPropagationMetrics();
        for (int i = 0; i < 10; ++i) {
            scene.UpdateWorldTransforms();
        }
        TEST_ASSERT(scene.GetTransformRevision() > rev0, "Legacy transform revision preserves call progression");
        TEST_ASSERT(scene.GetEffectiveTransformRevision() == eff0,
            "U11-A4: idle static flat scene keeps EffectiveTransformRevision unchanged across repeated updates");
        TEST_ASSERT(scene.GetTransformPropagationMetrics().VisitedTransforms == initialMetrics.VisitedTransforms,
            "Idle transform propagation visits zero transforms");

        flat.GetComponent<Kite::TransformComponent>().Translation.x = 4.0f;
        scene.UpdateWorldTransforms();
        const uint64_t eff1 = scene.GetEffectiveTransformRevision();
        TEST_ASSERT(eff1 > eff0, "U11-A4: moving flat entity increments EffectiveTransformRevision");

        Kite::Entity child = scene.CreateEntity("Child");
        child.SetParent(flat, false);
        scene.UpdateWorldTransforms();
        const uint64_t eff2 = scene.GetEffectiveTransformRevision();
        TEST_ASSERT(eff2 > eff1, "U11-A4: structural parenting increments EffectiveTransformRevision");
        const auto parented = scene.GetTransformPropagationMetrics();

        for (int i = 0; i < 10; ++i) {
            scene.UpdateWorldTransforms();
        }
        TEST_ASSERT(scene.GetEffectiveTransformRevision() == eff2,
            "U11-A4: idle hierarchical scene keeps EffectiveTransformRevision unchanged");

        flat.GetComponent<Kite::TransformComponent>().Translation.y = 9.0f;
        scene.UpdateWorldTransforms();
        TEST_ASSERT(scene.GetEffectiveTransformRevision() > eff2,
            "U11-A4: moving parent increments EffectiveTransformRevision on hierarchical scene");
        const auto moved = scene.GetTransformPropagationMetrics();
        TEST_ASSERT(moved.VisitedTransforms == parented.VisitedTransforms + 2,
            "A tracked parent edit visits only the parent and its child");
        TEST_ASSERT(moved.HierarchyRebuilds == parented.HierarchyRebuilds && moved.AuditPasses == 0,
            "Tracked transform edits skip hierarchy rebuild and reconciliation");
        TEST_ASSERT(child.GetWorldTransform()[3].y == 9.0f, "The tracked child inherits the new world position");

        child.GetComponent<Kite::HierarchyComponent>().InheritTransform = false;
        scene.UpdateWorldTransforms();
        TEST_ASSERT(child.GetWorldTransform()[3].y == 0.0f, "An inheritance edit is reflected at the next boundary");

        auto& untracked = scene.GetRegistry().get<Kite::TransformComponent>(flat);
        untracked.Translation.x = 12.0f;
        scene.UpdateWorldTransforms();
        TEST_ASSERT(flat.GetWorldTransform()[3].x == 4.0f, "Default propagation uses tracked writes");
        scene.SetTransformReconciliationEnabled(true);
        scene.UpdateWorldTransforms();
        TEST_ASSERT(flat.GetWorldTransform()[3].x == 12.0f &&
            scene.GetTransformPropagationMetrics().AuditPasses == 1, "Opt-in audit reconciles a raw registry write");
        scene.SetTransformReconciliationEnabled(false);

        std::cout << "[PASS] TestDirtyOnlyEffectiveTransformRevision" << std::endl;
        return true;
    }

}

int main() {
    std::cout << "=================================================" << std::endl;
    std::cout << "  Kite SceneData & Bridge Boundaries Unit Tests  " << std::endl;
    std::cout << "=================================================" << std::endl;

    Kite::JobSystem::Init(4);

    bool allPassed = true;
    allPassed &= TestSceneDataLifecycle();
    allPassed &= TestSceneDataHierarchyAndCycleRejection();
    allPassed &= TestSceneDataTransformEvaluation();
    allPassed &= TestSceneDataComponentCodecsAndCopy();
    allPassed &= TestSceneDataPassiveExtensionPreservation();
    allPassed &= TestSceneFacadeParity();
    allPassed &= TestDirtyOnlyEffectiveTransformRevision();

    Kite::JobSystem::Shutdown();

    if (allPassed) {
        std::cout << "=================================================" << std::endl;
        std::cout << "  ALL SCENE DATA UNIT TESTS PASSED (100%)       " << std::endl;
        std::cout << "=================================================" << std::endl;
        return 0;
    } else {
        std::cerr << "SOME TESTS FAILED!" << std::endl;
        return 1;
    }
}
