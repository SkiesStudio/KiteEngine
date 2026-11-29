#include "TestWorkspace.hpp"

#include <Axle/AnimationComponents.hpp>
#include <Axle/AssetDSL.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/AssetMetadataSerializer.hpp>
#include <Axle/AssetTypes.hpp>
#include <Axle/AudioComponents.hpp>
#include <Axle/CameraComponents.hpp>
#include <Axle/Components.hpp>
#include <Axle/DataComponents.hpp>
#include <Axle/Entity.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/LightingComponents.hpp>
#include <Axle/Log.hpp>
#include <Axle/Material.hpp>
#include <Axle/Path.hpp>
#include <Axle/PhysicsComponents.hpp>
#include <Axle/PhysicsEngine.hpp>
#include <Axle/PhysicsScene.hpp>
#include <Axle/PrefabSerializer.hpp>
#include <Axle/Scene.hpp>
#include <Axle/SceneCommandBuffer.hpp>
#include <Axle/SceneComponentCodec.hpp>
#include <Axle/ScenePhysicsBridge.hpp>
#include <Axle/SceneSerializer.hpp>
#include <Axle/ScriptComponents.hpp>
#include <Axle/ScriptRegistry.hpp>
#include <Axle/ScriptableEntity.hpp>
#include <Axle/UIComponents.hpp>
#include <Axle/VFXComponents.hpp>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>

#define PREFAB_CHECK(cond, msg)                                                      \
    do {                                                                             \
        if (!(cond)) {                                                               \
            std::cerr << "[FAIL] " << (msg) << " (" << __FILE__ << ":" << __LINE__   \
                      << ")\n";                                                      \
            return false;                                                            \
        }                                                                            \
    } while (0)

namespace {

    struct ScopedTempDir {
        std::filesystem::path Path;
        explicit ScopedTempDir(const std::string& tag) {
            const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
            Path = std::filesystem::temp_directory_path() / (tag + "_" + std::to_string(tick));
            std::filesystem::create_directories(Path);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Path, ec);
        }
    };

    bool Near(float a, float b, float eps = 1e-4f) {
        return std::abs(a - b) <= eps;
    }

    bool TestAssetClassificationAndAxleRouting() {
        using namespace Axle;
        ScopedTempDir temp("axle_prefab_classify");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "prefabs");
        std::filesystem::create_directories(assets / "models");

        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        Scene src;
        Entity e = src.CreateEntity("ClassifyRoot");
        e.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";

        const auto prefabPath = assets / "prefabs" / "Crate.axleasset";
        PREFAB_CHECK(PrefabSerializer::Serialize(prefabPath, e), "Serialize Crate.axleasset");
        PREFAB_CHECK(PrefabSerializer::IsPrefabFile(prefabPath), "IsPrefabFile detects Prefab .axleasset");
        PREFAB_CHECK(AssetDSL::PeekAssetKindFromFile(PathToUtf8(prefabPath)) == AssetKind::Prefab,
                     "PeekAssetKindFromFile returns AssetKind::Prefab");

        const auto prefabMeta = AssetManager::GetOrCreateMetadata(prefabPath);
        PREFAB_CHECK(prefabMeta.Type == AssetType::Prefab, "AssetManager resolves AssetType::Prefab");

        const auto meshPath = assets / "models" / "Cube.axle";
        PREFAB_CHECK(FileSystem::WriteTextFileAtomically(meshPath, "Mesh {\n  name: \"Cube\"\n}\n"),
                     "Write .axle mesh stub");
        const auto meshMeta = AssetManager::GetOrCreateMetadata(meshPath);
        PREFAB_CHECK(meshMeta.Type == AssetType::Mesh, ".axle resolves to AssetType::Mesh");
        PREFAB_CHECK(!PrefabSerializer::IsPrefabFile(meshPath), ".axle mesh is not treated as Prefab");

        AssetManager::Shutdown();
        return true;
    }

    bool TestFullComponentHierarchyAndPassiveRoundTrip() {
        using namespace Axle;
        ScopedTempDir temp("axle_prefab_roundtrip");

        auto src = std::make_shared<Scene>();
        Entity root = src->CreateEntity("MegaRoot");
        auto& policy = root.AddComponent<SimulationPolicyComponent>();
        policy.OptIn = true;
        policy.MaxDeferralTicks = 5;
        policy.TierOverride = SimulationTierOverride::Near;
        auto& rootTf = root.GetComponent<TransformComponent>();
        rootTf.Translation = { 2.0f, 3.0f, -1.0f };
        rootTf.Scale = { 1.5f, 1.5f, 1.5f };

        root.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
        auto& mat = root.AddComponent<MaterialComponent>();
        mat.AssetPath = "materials/TestMat.axleasset";
        mat.AlbedoColor = { 0.25f, 0.5f, 0.75f, 1.0f };
        mat.Roughness = 0.35f;

        auto& pl = root.AddComponent<PointLightComponent>();
        pl.Color = { 1.0f, 0.4f, 0.2f };
        pl.Intensity = 4.5f;
        pl.Shadows.CastShadows = true;
        pl.Shadows.Bias = 0.015f;

        auto& sl = root.AddComponent<SpotLightComponent>();
        sl.Color = { 0.9f, 0.95f, 1.0f };
        sl.Intensity = 12.0f;

        auto& rl = root.AddComponent<RectLightComponent>();
        rl.Shape = AreaLightShape::Disk;
        rl.Width = 2.25f;
        rl.Height = 1.25f;

        auto& pr = root.AddComponent<PlanarReflectionComponent>();
        pr.HalfExtents = { 4.5f, 3.0f };
        pr.ResolutionScale = 0.75f;

        auto& cam = root.AddComponent<CameraComponent>();
        cam.Primary = true;
        cam.FOV = 65.0f;

        auto& rb = root.AddComponent<RigidBody3D>();
        rb.MotionType = BodyMotionType::Dynamic;
        rb.IsDynamic = true;
        rb.Mass = 42.0f;

        auto& cs = root.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.5f, 1.0f, 0.5f));
        cs.Friction = 0.6f;

        auto& asc = root.AddComponent<AudioSourceComponent>("audio/engine.wav", false, true, 0.8f);
        asc.Spatialized = true;

        auto& vfx = root.AddComponent<VFXComponent>();
        vfx.BindingMode = VFXBindingMode::Reference;
        vfx.AssetPath = "vfx/torch.axleasset";
        vfx.EffectAsset = UUID(555ull);
        vfx.AutoPlay = false;

        auto& uic = root.AddComponent<UICanvasComponent>();
        uic.AssetPath = "ui/HUD.axleui";
        uic.Visible = true;
        uic.SortOrder = 3;

        root.SetLayer(5);
        root.AddGameplayTag("Actor.Hero");

        Entity child = src->CreateEntity("MegaChild");
        child.SetParent(root, false);
        child.GetComponent<TransformComponent>().Translation = { 0.0f, 1.25f, 0.0f };
        child.SetHiddenInGame(true);
        child.SetEditorOnly(false);

        auto& cvfx = child.AddComponent<CharacterVFXComponent>();
        cvfx.Config.FootstepEffectPath = "vfx/step.axleasset";
        cvfx.Config.FootstepEffectAsset = UUID(777ull);

        auto& bs = child.AddComponent<BoneSocketComponent>();
        bs.Enabled = true;
        bs.TargetEntityUUID = root.GetUUID();
        bs.BoneName = "HandR";

        auto& scripts = root.AddComponent<ScriptStackComponent>("HeroScript");
        scripts.Slots[0].EntityFields["Companion"] = child.GetUUID();
        scripts.Slots[0].StringFields["Banner"] = "Ready \"One\"";

        src->StorePassiveSection(root, "CustomPluginComponent", { "      Power: 9001", "      Label: \"alpha\"" });

        const auto prefabPath = temp.Path / "MegaPrefab.axleasset";
        const auto resavedPath = temp.Path / "MegaPrefabResaved.axleasset";
        PREFAB_CHECK(PrefabSerializer::Serialize(prefabPath, root), "Serialize MegaPrefab");

        uint64_t af01UUID = 0;
        PREFAB_CHECK(FileSystem::ReadFileIdentity(prefabPath, af01UUID, nullptr) && af01UUID != 0,
                     "Serialized prefab carries AF-01 identity");

        const PrefabDocument doc = PrefabSerializer::LoadPrefabDocument(prefabPath);
        PREFAB_CHECK(doc.IsValid && doc.AssetUUID == UUID(af01UUID), "LoadPrefabDocument reads AssetUUID & validity");
        PREFAB_CHECK(doc.RootNode.HasComponent("MeshInstance3D") &&
                     doc.RootNode.HasComponent("MaterialComponent") &&
                     doc.RootNode.HasComponent("PointLightComponent") &&
                     doc.RootNode.HasComponent("SpotLightComponent") &&
                     doc.RootNode.HasComponent("RectLightComponent") &&
                     doc.RootNode.HasComponent("PlanarReflectionComponent") &&
                     doc.RootNode.HasComponent("CameraComponent") &&
                     doc.RootNode.HasComponent("RigidBody3D") &&
                     doc.RootNode.HasComponent("CollisionShape3D") &&
                     doc.RootNode.HasComponent("AudioSourceComponent") &&
                     doc.RootNode.HasComponent("VFXComponent") &&
                     doc.RootNode.HasComponent("UICanvasComponent") &&
                     doc.RootNode.HasComponent("ScriptStackComponent"),
                     "PrefabDocument carries all M14-M20 root components");
        PREFAB_CHECK(doc.RootNode.PassiveSections.size() == 1 &&
                     doc.RootNode.PassiveSections[0].SectionName == "CustomPluginComponent",
                     "PrefabDocument retains passive plugin section");
        PREFAB_CHECK(doc.RootNode.Children.size() == 1 &&
                     doc.RootNode.Children[0].HasComponent("CharacterVFXComponent") &&
                     doc.RootNode.Children[0].HasComponent("BoneSocketComponent"),
                     "PrefabDocument preserves child components");

        PREFAB_CHECK(PrefabSerializer::SavePrefabDocument(resavedPath, doc), "SavePrefabDocument succeeds");
        uint64_t resavedAF01UUID = 0;
        PREFAB_CHECK(FileSystem::ReadFileIdentity(resavedPath, resavedAF01UUID, nullptr) && resavedAF01UUID != 0,
                     "Resaved prefab carries AF-01 identity");

        Scene dst;
        PhysicsScene physics;
        Entity spawned = PrefabSerializer::Deserialize(resavedPath, &dst, &physics, { 10.0f, 0.0f, -5.0f });
        PREFAB_CHECK(spawned && spawned.GetUUID() != root.GetUUID(), "Instantiate spawns fresh root UUID");
        PREFAB_CHECK(spawned.HasComponent<SimulationPolicyComponent>() &&
                     spawned.GetComponent<SimulationPolicyComponent>() == policy,
                     "Instantiate preserves authored simulation policy");
        PREFAB_CHECK(physics.GetNumBodies() == 1, "Instantiate creates physics body when PhysicsScene supplied");
        PREFAB_CHECK(Near(spawned.GetComponent<TransformComponent>().Translation.x, 12.0f),
                     "Instantiate adds spawn offset");
        PREFAB_CHECK(spawned.GetLayer() == 5 && spawned.HasGameplayTag("Actor.Hero"),
                     "Instantiate preserves Layer & GameplayTag");
        PREFAB_CHECK(spawned.HasComponent<PrefabInstanceComponent>() &&
                     spawned.GetComponent<PrefabInstanceComponent>().IsRoot &&
                     spawned.GetComponent<PrefabInstanceComponent>().SourceUUID == UUID(resavedAF01UUID),
                     "Instantiate stamps PrefabInstanceComponent with AF-01 SourceUUID");

        const auto children = spawned.GetChildren();
        PREFAB_CHECK(children.size() == 1, "Instantiate restores 1 child");
        Entity spawnedChild = children[0];
        PREFAB_CHECK(spawnedChild.GetUUID() != child.GetUUID(), "Child gets fresh UUID");
        PREFAB_CHECK(spawnedChild.IsHiddenInGame() && spawnedChild.HasComponent<CharacterVFXComponent>(),
                     "Child state and CharacterVFX restored");
        PREFAB_CHECK(spawnedChild.GetComponent<BoneSocketComponent>().TargetEntityUUID == spawned.GetUUID(),
                     "BoneSocketComponent remapped TargetEntityUUID to spawned root");
        PREFAB_CHECK(spawned.GetComponent<ScriptStackComponent>().Slots[0].EntityFields.at("Companion") == spawnedChild.GetUUID(),
                     "ScriptStackComponent EntityFields remapped to spawned child");
        PREFAB_CHECK(spawned.GetComponent<ScriptStackComponent>().Slots[0].StringFields.at("Banner") == "Ready \"One\"",
                     "ScriptStackComponent string escaped cleanly");
        PREFAB_CHECK(dst.HasPassiveSections(spawned) &&
                     dst.GetPassiveSections(spawned)->front().SectionName == "CustomPluginComponent",
                     "PassiveExtensionComponent restored on instantiated entity");
        return true;
    }

    bool TestAF01RelocatePathRelinking() {
        using namespace Axle;
        ScopedTempDir temp("axle_prefab_relink");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "materials");
        std::filesystem::create_directories(assets / "materials_moved");
        std::filesystem::create_directories(assets / "prefabs");

        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        const auto matOld = assets / "materials" / "Paint.axleasset";
        const auto matNew = assets / "materials_moved" / "PaintRenamed.axleasset";
        Material mat("Paint");
        mat.SetAlbedoColor({ 0.8f, 0.2f, 0.1f, 1.0f });
        PREFAB_CHECK(mat.Save(matOld), "Save Paint.axleasset");
        const UUID matUUID = AssetManager::GetOrCreateMetadata(matOld).Handle;

        Scene src;
        Entity e = src.CreateEntity("PaintedProp");
        e.AddComponent<MaterialComponent>().AssetPath = "materials/Paint.axleasset";
        const auto prefabPath = assets / "prefabs" / "PaintedProp.axleasset";
        PREFAB_CHECK(PrefabSerializer::Serialize(prefabPath, e), "Serialize PaintedProp.axleasset");

        uint64_t prefabBeforeUUID = 0;
        PREFAB_CHECK(FileSystem::ReadFileIdentity(prefabPath, prefabBeforeUUID, nullptr) && prefabBeforeUUID != 0,
                     "Prefab AF-01 identity recorded");

        AssetManager::Sync();
        std::string err;
        PREFAB_CHECK(AssetManager::RelocateAsset(matOld, matNew, &err),
                     ("RelocateAsset failed: " + err).c_str());
        PREFAB_CHECK(AssetManager::GetAssetUUID(matNew) == matUUID, "RelocateAsset preserved material UUID");

        uint64_t prefabAfterUUID = 0;
        PREFAB_CHECK(FileSystem::ReadFileIdentity(prefabPath, prefabAfterUUID, nullptr) &&
                     prefabAfterUUID == prefabBeforeUUID,
                     "RelocateAsset preserved referencing prefab AF-01 UUID");

        const PrefabDocument reloaded = PrefabSerializer::LoadPrefabDocument(prefabPath);
        const auto* matAssetPath = reloaded.RootNode.FindProperty("MaterialComponent", "AssetPath");
        PREFAB_CHECK(reloaded.IsValid && matAssetPath &&
                     matAssetPath->AsString() == "materials_moved/PaintRenamed.axleasset",
                     "RelocateAsset rewrote Property AssetPath inside Prefab .axleasset");

        AssetManager::Shutdown();
        return true;
    }

    bool TestScriptableEntityAndCommandBufferInstantiatePrefab() {
        using namespace Axle;
        ScopedTempDir temp("axle_prefab_script_spawn");

        const auto templatePath = temp.Path / "Bullet.axleasset";
        {
            Scene author;
            Entity b = author.CreateEntity("Bullet");
            b.AddComponent<MeshInstance3D>().AssetPath = "builtin://sphere";
            Entity trail = author.CreateEntity("BulletTrail");
            trail.SetParent(b, false);
            PREFAB_CHECK(PrefabSerializer::Serialize(templatePath, b), "Serialize Bullet.axleasset");
        }

        struct PrefabSpawnerScript final : public ScriptableEntity {
            std::filesystem::path TargetPrefab;
            Entity DeferredSpawn{};
            bool Executed = false;

            Entity SpawnDirect(const glm::vec3& pos) {
                return InstantiatePrefab(TargetPrefab, pos);
            }

            void OnUpdate(Timestep) override {
                if (Executed) return;
                Executed = true;
                GetCommandBuffer().InstantiatePrefab(TargetPrefab, { -3.0f, 1.0f, 0.0f },
                    [this](Entity spawned) { DeferredSpawn = spawned; });
            }
        };

        ScriptRegistry::Register<PrefabSpawnerScript>("TestPrefabSpawnerScript");

        Scene runtimeScene;
        Entity spawner = runtimeScene.CreateEntity("Spawner");
        spawner.AddComponent<ScriptStackComponent>("TestPrefabSpawnerScript");

        runtimeScene.OnRuntimeStart();
        auto* scriptPtr = dynamic_cast<PrefabSpawnerScript*>(
            spawner.GetComponent<ScriptStackComponent>().Slots[0].GetInstance());
        PREFAB_CHECK(scriptPtr != nullptr, "Script instance bound on runtime start");
        scriptPtr->TargetPrefab = templatePath;

        const Entity directSpawn = scriptPtr->SpawnDirect({ 2.0f, 0.0f, 0.0f });
        PREFAB_CHECK(directSpawn && directSpawn.HasComponent<PrefabInstanceComponent>(),
                     "ScriptableEntity::InstantiatePrefab spawned prefab hierarchy");
        PREFAB_CHECK(Near(directSpawn.GetComponent<TransformComponent>().Translation.x, 2.0f) &&
                     directSpawn.GetChildCount() == 1,
                     "Direct spawned prefab keeps transform & children");

        runtimeScene.OnUpdateRuntime(Timestep(1.0f / 60.0f));
        const Entity deferredSpawn = scriptPtr->DeferredSpawn;
        PREFAB_CHECK(deferredSpawn && deferredSpawn.HasComponent<PrefabInstanceComponent>(),
                     "SceneCommandBuffer::InstantiatePrefab spawned deferred prefab");
        PREFAB_CHECK(Near(deferredSpawn.GetComponent<TransformComponent>().Translation.x, -3.0f) &&
                     deferredSpawn.GetChildCount() == 1,
                     "Deferred spawned prefab keeps transform & children");

        runtimeScene.OnRuntimeStop();
        ScriptRegistry::UnregisterMetadata("TestPrefabSpawnerScript");
        return true;
    }

    bool TestInvalidPrefabsAndRollbackGuards() {
        using namespace Axle;
        ScopedTempDir temp("axle_prefab_guards");

        Scene scene;
        PhysicsScene physics;
        Entity baseline = scene.CreateEntity("Baseline");
        baseline.AddComponent<RigidBody3D>();
        baseline.AddComponent<CollisionShape3D>();
        ScenePhysicsBridge::CreateBodyForEntity(scene, static_cast<entt::entity>(baseline), &physics);
        const size_t baselineEntities = scene.GetRegistry().view<IDComponent>().size();
        const uint32_t baselineBodies = physics.GetNumBodies();

        const std::vector<std::string> badInputs = {
            "not a prefab",
            "Material {\n  name: \"WrongKind\"\n}\n",
            "Prefab {\n  schemaVersion: 99\n  rootNodeUUID: 1\n  Node {\n    nodeUUID: 1\n    parentUUID: 0\n  }\n}\n",
            "Prefab {\n  schemaVersion: 1\n  rootNodeUUID: 0\n  Node {\n    nodeUUID: 0\n    parentUUID: 0\n  }\n}\n",
            "Prefab {\n  schemaVersion: 1\n  rootNodeUUID: 1\n  Node {\n    nodeUUID: 1\n    parentUUID: 0\n  }\n  Node {\n    nodeUUID: 1\n    parentUUID: 0\n  }\n}\n",
            "Prefab {\n  schemaVersion: 1\n  rootNodeUUID: 999\n  Node {\n    nodeUUID: 1\n    parentUUID: 0\n  }\n}\n",
            "Prefab {\n  schemaVersion: 1\n  rootNodeUUID: 1\n  Node {\n    nodeUUID: 1\n    parentUUID: 0\n  }\n  Node {\n    nodeUUID: 2\n    parentUUID: 3\n  }\n  Node {\n    nodeUUID: 3\n    parentUUID: 2\n  }\n}\n",
        };

        for (size_t i = 0; i < badInputs.size(); ++i) {
            const auto badPath = temp.Path / ("bad_" + std::to_string(i) + ".axleasset");
            PREFAB_CHECK(FileSystem::WriteTextFileAtomically(badPath, badInputs[i]), "Write negative prefab case");
            std::string err;
            const auto doc = PrefabSerializer::LoadPrefabDocument(badPath, &err);
            PREFAB_CHECK(!doc.IsValid, "Invalid prefab rejected by LoadPrefabDocument");
            Entity spawned = PrefabSerializer::Deserialize(badPath, &scene, &physics, {}, nullptr, &err);
            PREFAB_CHECK(!spawned, "Invalid prefab rejected by Deserialize");
            PREFAB_CHECK(scene.GetRegistry().view<IDComponent>().size() == baselineEntities &&
                         physics.GetNumBodies() == baselineBodies,
                         "Rejected prefab leaves Scene and PhysicsScene untouched");
        }
        return true;
    }

    bool TestSportsCarFixtureRoundTrip() {
        using namespace Axle;
        ScopedTempDir temp("axle_prefab_sportscar");
        const std::filesystem::path fixturePath =
            std::filesystem::path(AXLE_TEST_SOURCE_DIR) / "Tests/Fixtures/Assets/prefabs/SportsCar_Prefab.axleasset";
        PREFAB_CHECK(std::filesystem::is_regular_file(fixturePath), "SportsCar_Prefab.axleasset exists");
        PREFAB_CHECK(PrefabSerializer::IsPrefabFile(fixturePath), "SportsCar_Prefab.axleasset recognized as Prefab");

        const PrefabDocument carDoc = PrefabSerializer::LoadPrefabDocument(fixturePath);
        PREFAB_CHECK(carDoc.IsValid && carDoc.RootNode.Tag == "SportsCar", "SportsCar fixture loads cleanly");
        PREFAB_CHECK(carDoc.RootNode.Children.size() == 9, "SportsCar fixture has 9 children (10 total entities)");
        PREFAB_CHECK(carDoc.RootNode.PassiveSections.size() == 2 &&
                     carDoc.RootNode.HasComponent("ScriptStackComponent"),
                     "SportsCar root retains VehicleComponent, VehicleAudioComponent, and ScriptStackComponent");

        const auto savedCopy = temp.Path / "SportsCar_Copy.axleasset";
        PREFAB_CHECK(PrefabSerializer::SavePrefabDocument(savedCopy, carDoc), "Save SportsCar copy");

        Scene scene;
        Entity spawnedCar = PrefabSerializer::Deserialize(savedCopy, &scene);
        PREFAB_CHECK(spawnedCar && spawnedCar.GetChildCount() == 9, "Instantiated SportsCar has 9 children");
        PREFAB_CHECK(spawnedCar.GetComponent<ScriptStackComponent>().Slots.size() == 1 &&
                     spawnedCar.GetComponent<ScriptStackComponent>().Slots[0].ScriptName == "CarController",
                     "Instantiated SportsCar preserves CarController script slot");
        PREFAB_CHECK(scene.HasPassiveSections(spawnedCar) &&
                     scene.GetPassiveSections(spawnedCar)->size() == 2,
                     "Instantiated SportsCar preserves passive vehicle sections");
        return true;
    }

} // namespace

int main() {
    Axle::Log::Init();
    Axle::JobSystem::Init();
    Axle::PhysicsEngine::Init();

    bool ok = true;
    ok = ok && TestAssetClassificationAndAxleRouting();
    ok = ok && TestFullComponentHierarchyAndPassiveRoundTrip();
    ok = ok && TestAF01RelocatePathRelinking();
    ok = ok && TestScriptableEntityAndCommandBufferInstantiatePrefab();
    ok = ok && TestInvalidPrefabsAndRollbackGuards();
    ok = ok && TestSportsCarFixtureRoundTrip();

    Axle::PhysicsEngine::Shutdown();
    Axle::JobSystem::Shutdown();

    if (!ok) {
        std::cerr << "PrefabUnitTests FAILED\n";
        return 1;
    }
    std::cout << "PrefabUnitTests PASSED\n";
    return 0;
}
