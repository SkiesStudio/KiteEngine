#include <Kite/AssetDSL.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/AssetMetadataSerializer.hpp>
#include <Kite/AssetTypes.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/Components.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialComponentCodec.hpp>
#include <Kite/Path.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PrefabComposer.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneCommandBuffer.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/ScriptableEntity.hpp>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>

#define PV_CHECK(cond, msg)                                                           \
    do {                                                                              \
        if (!(cond)) {                                                                \
            std::cerr << "[FAIL] " << (msg) << " (" << __FILE__ << ":" << __LINE__    \
                      << ")\n";                                                       \
            return false;                                                             \
        }                                                                             \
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
            Kite::AssetManager::Shutdown();
            Kite::FileSystem::SetAssetDirectory({});
            std::error_code ec;
            std::filesystem::remove_all(Path, ec);
        }
    };

    bool Near(float a, float b, float eps = 1e-4f) {
        return std::abs(a - b) <= eps;
    }

    Kite::Entity FindChildByTag(Kite::Entity parent, std::string_view tag) {
        for (const auto& ch : parent.GetChildren()) {
            if (ch.GetName() == tag) return ch;
        }
        return {};
    }

    // Helper: builds a reusable Turret.kiteasset with TurretRoot + Barrel (Barrel points to TurretRoot via EntityRef)
    struct TurretFixtureIDs {
        std::filesystem::path Path;
        Kite::UUID AssetUUID{ 0 };
        Kite::UUID RootNodeUUID{ 0 };
        Kite::UUID BarrelNodeUUID{ 0 };
    };

    bool CreateTurretFixture(const std::filesystem::path& filepath, TurretFixtureIDs& outIDs) {
        using namespace Kite;
        Scene src;
        Entity turretRoot = src.CreateEntity("TurretRoot");
        auto& policy = turretRoot.AddComponent<SimulationPolicyComponent>();
        policy.OptIn = true;
        policy.Priority = -7;
        turretRoot.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
        auto& pl = turretRoot.AddComponent<PointLightComponent>();
        pl.Color = glm::vec3(1.0f, 0.8f, 0.2f);
        pl.Intensity = 4.0f;

        Entity barrel = src.CreateEntity("Barrel");
        barrel.SetParent(turretRoot, false);
        barrel.GetComponent<TransformComponent>().Translation = { 0.0f, 0.5f, 1.5f };
        auto& follow = barrel.AddComponent<CameraFollowComponent>();
        follow.FollowTarget = turretRoot.GetUUID();
        auto& ctrl = barrel.AddComponent<PlayerControllerComponent>();
        ctrl.PossessedPawnUUID = turretRoot.GetUUID();

        if (!PrefabSerializer::Serialize(filepath, turretRoot)) return false;
        uint64_t fid = 0;
        FileSystem::ReadFileIdentity(filepath, fid, nullptr);
        outIDs.Path = filepath;
        outIDs.AssetUUID = UUID(fid);
        outIDs.RootNodeUUID = turretRoot.GetUUID();
        outIDs.BarrelNodeUUID = barrel.GetUUID();
        return fid != 0;
    }

    // 1. 3-ID Multi-Instance & Stable Scene UUIDs
    bool TestThreeIDMultiInstanceAndStableSceneUUIDs() {
        using namespace Kite;
        ScopedTempDir temp("kite_pv_3id");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "prefabs");
        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        TurretFixtureIDs turretIDs;
        PV_CHECK(CreateTurretFixture(assets / "prefabs" / "Turret.kiteasset", turretIDs), "Create Turret fixture");

        PrefabDocument variantDoc = PrefabComposer::CreateVariantDocument(turretIDs.Path, "FastTurret");
        variantDoc.PropertyOverrides.push_back({
            turretIDs.RootNodeUUID,
            "PointLightComponent",
            "Intensity",
            PropertyValue::FromFloat(9.5f),
            false
        });
        variantDoc.PropertyOverrides.push_back({
            turretIDs.RootNodeUUID, "SimulationPolicyComponent", "Priority",
            PropertyValue::FromInt(27), false
        });
        const auto variantPath = assets / "prefabs" / "FastTurret.kiteasset";
        PV_CHECK(PrefabSerializer::SavePrefabDocument(variantPath, variantDoc), "Save FastTurret variant");
        AssetManager::Sync();
        const UUID variantAssetUUID = AssetManager::GetAssetUUID(variantPath);
        PV_CHECK(static_cast<u64>(variantAssetUUID) != 0, "Variant has AF-01 UUID");

        auto scene = std::make_shared<Scene>();
        Entity inst1 = scene->InstantiatePrefab(variantPath, { -5.0f, 0.0f, 0.0f });
        Entity inst2 = scene->InstantiatePrefab(variantPath, { 5.0f, 0.0f, 0.0f });
        PV_CHECK(inst1 && inst2, "Both variant instances spawned");

        Entity barrel1 = FindChildByTag(inst1, "Barrel");
        Entity barrel2 = FindChildByTag(inst2, "Barrel");
        PV_CHECK(barrel1 && barrel2, "Both instances have Barrel children");

        // Distinct Scene Entity UUIDs across instances
        PV_CHECK(inst1.GetUUID() != inst2.GetUUID(), "Inst1 and Inst2 roots have distinct scene EntityUUIDs");
        PV_CHECK(barrel1.GetUUID() != barrel2.GetUUID(), "Inst1 and Inst2 barrels have distinct scene EntityUUIDs");

        // Same SourceUUID and InstanceNodeUUID
        const auto& pic1 = inst1.GetComponent<PrefabInstanceComponent>();
        const auto& pic2 = inst2.GetComponent<PrefabInstanceComponent>();
        const auto& bpic1 = barrel1.GetComponent<PrefabInstanceComponent>();
        const auto& bpic2 = barrel2.GetComponent<PrefabInstanceComponent>();
        PV_CHECK(pic1.IsRoot && pic2.IsRoot && pic1.SourceUUID == variantAssetUUID && pic2.SourceUUID == variantAssetUUID,
                 "Both roots carry variant SourceUUID");
        PV_CHECK(!bpic1.IsRoot && !bpic2.IsRoot && bpic1.InstanceNodeUUID == bpic2.InstanceNodeUUID &&
                 bpic1.InstanceNodeUUID == turretIDs.BarrelNodeUUID,
                 "Both barrels share InstanceNodeUUID");

        // Independent internal EntityRef remaps + variant override applied
        PV_CHECK(Near(inst1.GetComponent<PointLightComponent>().Intensity, 9.5f) &&
                 Near(inst2.GetComponent<PointLightComponent>().Intensity, 9.5f),
                 "Variant override Intensity = 9.5 applied to both instances");
        PV_CHECK(inst1.HasComponent<SimulationPolicyComponent>() &&
                 inst2.HasComponent<SimulationPolicyComponent>() &&
                 inst1.GetComponent<SimulationPolicyComponent>().Priority == 27 &&
                 inst2.GetComponent<SimulationPolicyComponent>().Priority == 27,
                 "Both variant instances apply the simulation policy override");
        PV_CHECK(barrel1.GetComponent<CameraFollowComponent>().FollowTarget == inst1.GetUUID() &&
                 barrel1.GetComponent<PlayerControllerComponent>().PossessedPawnUUID == inst1.GetUUID(),
                 "Inst1 Barrel internal EntityRefs point to Inst1 Root");
        PV_CHECK(barrel2.GetComponent<CameraFollowComponent>().FollowTarget == inst2.GetUUID() &&
                 barrel2.GetComponent<PlayerControllerComponent>().PossessedPawnUUID == inst2.GetUUID(),
                 "Inst2 Barrel internal EntityRefs point to Inst2 Root");

        // External scene entity referencing barrel1 survives SceneSerializer round-trip with exact UUID
        Entity watcher = scene->CreateEntity("ExternalWatcher");
        watcher.AddComponent<CameraFollowComponent>().FollowTarget = barrel1.GetUUID();

        const auto scenePath = assets / "MultiInst.kitescene";
        PV_CHECK(SceneSerializer(scene.get(), nullptr).Serialize(scenePath), "Serialize scene with two variant instances");

        auto reloaded = std::make_shared<Scene>();
        PV_CHECK(SceneSerializer(reloaded.get(), nullptr).Deserialize(scenePath), "Deserialize MultiInst.kitescene");

        Entity relInst1 = reloaded->GetEntityByUUID(inst1.GetUUID());
        Entity relBarrel1 = reloaded->GetEntityByUUID(barrel1.GetUUID());
        Entity relWatcher = reloaded->GetEntityByUUID(watcher.GetUUID());
        PV_CHECK(relInst1 && relBarrel1 && relWatcher, "All exact scene EntityUUIDs preserved on reload");
        PV_CHECK(relInst1.HasComponent<SimulationPolicyComponent>() &&
                 relInst1.GetComponent<SimulationPolicyComponent>().Priority == 27,
                 "Simulation policy variant override survives scene reload");
        PV_CHECK(relWatcher.GetComponent<CameraFollowComponent>().FollowTarget == relBarrel1.GetUUID(),
                 "External scene EntityRef to prefab child survives round-trip");
        PV_CHECK(relBarrel1.GetComponent<CameraFollowComponent>().FollowTarget == relInst1.GetUUID(),
                 "Reloaded internal EntityRef preserved cleanly");
        return true;
    }

    // 2. Multi-Level Variant Inheritance (Base -> VarA -> VarB) & Two Nested Prefab Mounts
    bool TestMultiLevelVariantsAndNestedMounts() {
        using namespace Kite;
        ScopedTempDir temp("kite_pv_multilevel");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "prefabs");
        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        TurretFixtureIDs turretIDs;
        PV_CHECK(CreateTurretFixture(assets / "prefabs" / "Turret.kiteasset", turretIDs), "Create Turret");

        // TankBase mounts TWO instances of Turret.kiteasset (LeftTurret & RightTurret)
        const UUID tankRootUUID(10001);
        const UUID leftMountUUID(10002);
        const UUID rightMountUUID(10003);

        PrefabDocument tankBase;
        tankBase.Name = "TankBase";
        tankBase.RootNode.NodeUUID = tankRootUUID;
        tankBase.RootNode.Tag = "TankRoot";
        {
            ComponentPropertyTree meshTree;
            meshTree.ComponentName = "MeshInstance3D";
            meshTree.Properties["AssetPath"] = PropertyValue::FromString("builtin://cube");
            tankBase.RootNode.SetComponentTree(meshTree);
        }

        PrefabNode leftMount;
        leftMount.NodeUUID = leftMountUUID;
        leftMount.ParentUUID = tankRootUUID;
        leftMount.Tag = "LeftTurret";
        leftMount.Transform.Translation = { -2.0f, 1.0f, 0.0f };
        leftMount.NestedPrefabUUID = turretIDs.AssetUUID;
        leftMount.NestedPrefabRef = "prefabs/Turret.kiteasset";

        PrefabNode rightMount;
        rightMount.NodeUUID = rightMountUUID;
        rightMount.ParentUUID = tankRootUUID;
        rightMount.Tag = "RightTurret";
        rightMount.Transform.Translation = { 2.0f, 1.0f, 0.0f };
        rightMount.NestedPrefabUUID = turretIDs.AssetUUID;
        rightMount.NestedPrefabRef = "prefabs/Turret.kiteasset";

        tankBase.RootNode.Children.push_back(leftMount);
        tankBase.RootNode.Children.push_back(rightMount);
        tankBase.IsValid = true;

        const auto tankBasePath = assets / "prefabs" / "TankBase.kiteasset";
        PV_CHECK(PrefabSerializer::SavePrefabDocument(tankBasePath, tankBase), "Save TankBase with 2 nested mounts");
        AssetManager::Sync();

        const UUID combinedLeftBarrel = CombinePrefabNodeUUID(leftMountUUID, turretIDs.BarrelNodeUUID);
        const UUID combinedRightBarrel = CombinePrefabNodeUUID(rightMountUUID, turretIDs.BarrelNodeUUID);
        PV_CHECK(combinedLeftBarrel != combinedRightBarrel && static_cast<u64>(combinedLeftBarrel) != 0,
                 "CombinePrefabNodeUUID produces distinct non-zero IDs per mount");

        // Variant A: inherits TankBase, overrides LeftTurret PointLight Intensity = 12, adds Antenna node
        PrefabDocument varA = PrefabComposer::CreateVariantDocument(tankBasePath, "TankHeavy");
        const UUID antennaNodeUUID(20001);
        PrefabNode antenna;
        antenna.NodeUUID = antennaNodeUUID;
        antenna.ParentUUID = tankRootUUID;
        antenna.Tag = "Antenna";
        antenna.Transform.Translation = { 0.0f, 3.0f, -1.0f };
        varA.AddedNodes.push_back(antenna);
        varA.PropertyOverrides.push_back({
            leftMountUUID,
            "PointLightComponent",
            "Intensity",
            PropertyValue::FromFloat(12.0f),
            false
        });
        const auto varAPath = assets / "prefabs" / "TankHeavy.kiteasset";
        PV_CHECK(PrefabSerializer::SavePrefabDocument(varAPath, varA), "Save TankHeavy variant A");
        AssetManager::Sync();

        // Variant B: inherits TankHeavy, adds SpotLightComponent on RightTurret and overrides combinedLeftBarrel FollowDamping
        PrefabDocument varB = PrefabComposer::CreateVariantDocument(varAPath, "TankElite");
        {
            PrefabComponentOverride co;
            co.TargetNodeUUID = rightMountUUID;
            co.ComponentName = "SpotLightComponent";
            co.Added = true;
            co.InitialValues.ComponentName = "SpotLightComponent";
            co.InitialValues.Properties["Intensity"] = PropertyValue::FromFloat(18.0f);
            varB.ComponentOverrides.push_back(std::move(co));
        }
        varB.PropertyOverrides.push_back({
            combinedLeftBarrel,
            "CameraFollowComponent",
            "FollowDamping",
            PropertyValue::FromFloat(7.5f),
            false
        });
        const auto varBPath = assets / "prefabs" / "TankElite.kiteasset";
        PV_CHECK(PrefabSerializer::SavePrefabDocument(varBPath, varB), "Save TankElite variant B");
        AssetManager::Sync();

        Scene scene;
        Entity tank = scene.InstantiatePrefab(varBPath, { 0.0f, 0.0f, 0.0f });
        PV_CHECK(tank && tank.GetChildCount() == 3, "TankElite spawned with LeftTurret, RightTurret, and Antenna");

        Entity leftT = FindChildByTag(tank, "LeftTurret");
        Entity rightT = FindChildByTag(tank, "RightTurret");
        Entity antennaEnt = FindChildByTag(tank, "Antenna");
        PV_CHECK(leftT && rightT && antennaEnt, "All expected TankElite children present");

        Entity leftBarrel = FindChildByTag(leftT, "Barrel");
        Entity rightBarrel = FindChildByTag(rightT, "Barrel");
        PV_CHECK(leftBarrel && rightBarrel, "Both nested Barrel entities spawned");

        PV_CHECK(leftBarrel.GetComponent<PrefabInstanceComponent>().InstanceNodeUUID == combinedLeftBarrel &&
                 rightBarrel.GetComponent<PrefabInstanceComponent>().InstanceNodeUUID == combinedRightBarrel,
                 "Mounted nested descendants carry CombinePrefabNodeUUID IDs");
        PV_CHECK(leftBarrel.GetComponent<CameraFollowComponent>().FollowTarget == leftT.GetUUID() &&
                 rightBarrel.GetComponent<CameraFollowComponent>().FollowTarget == rightT.GetUUID(),
                 "Nested EntityRefs isolated per mount");
        PV_CHECK(Near(leftT.GetComponent<PointLightComponent>().Intensity, 12.0f) &&
                 Near(rightT.GetComponent<PointLightComponent>().Intensity, 4.0f),
                 "Variant A override hits LeftTurret without touching RightTurret");
        PV_CHECK(rightT.HasComponent<SpotLightComponent>() &&
                 Near(rightT.GetComponent<SpotLightComponent>().Intensity, 18.0f),
                 "Variant B added SpotLightComponent on RightTurret");
        PV_CHECK(Near(leftBarrel.GetComponent<CameraFollowComponent>().FollowDamping, 7.5f),
                 "Variant B property override hits combined LeftTurret->Barrel node");
        return true;
    }

    // 3. Scene Delta Persistence & Base Prefab Edit Propagation
    bool TestSceneDeltaPersistenceAndBasePropagation() {
        using namespace Kite;
        ScopedTempDir temp("kite_pv_delta");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "prefabs");
        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        // Build Base Prefab with Root + ChildA (PointLight) + ChildB
        const UUID baseRootUUID(30001);
        const UUID childAUUID(30002);
        const UUID childBUUID(30003);
        const UUID addedBaseChildUUID(30004);
        const auto basePath = assets / "prefabs" / "RigBase.kiteasset";
        {
            Scene src;
            Entity root = src.CreateEntityWithUUID(baseRootUUID, "RigRoot");
            Entity chA = src.CreateEntityWithUUID(childAUUID, "ChildA");
            chA.SetParent(root, false);
            auto& plA = chA.AddComponent<PointLightComponent>();
            plA.Color = { 1.0f, 0.0f, 0.0f };
            plA.Intensity = 2.0f;
            Entity chB = src.CreateEntityWithUUID(childBUUID, "ChildB");
            chB.SetParent(root, false);
            PV_CHECK(PrefabSerializer::Serialize(basePath, root), "Serialize RigBase");
        }
        AssetManager::Sync();
        const std::string baseTextBefore = FileSystem::ReadTextFile(basePath);

        auto scene = std::make_shared<Scene>();
        Entity inst = scene->InstantiatePrefab(basePath, { 10.0f, 0.0f, 0.0f });
        PV_CHECK(inst && inst.GetChildCount() == 2, "Instantiate RigBase");

        Entity chAEnt = FindChildByTag(inst, "ChildA");
        Entity chBEnt = FindChildByTag(inst, "ChildB");
        PV_CHECK(chAEnt && chBEnt, "Found ChildA and ChildB");

        // Scene-level overrides: override ChildA Intensity (leaving Color base), delete ChildB, add scene entity under ChildA
        chAEnt.GetComponent<PointLightComponent>().Intensity = 42.0f;
        scene->DestroyEntity(chBEnt);
        Entity sceneAddon = scene->CreateEntity("SceneAddonChild");
        sceneAddon.SetParent(chAEnt, false);

        const auto scenePath = assets / "RigScene.kitescene";
        PV_CHECK(SceneSerializer(scene.get(), nullptr).Serialize(scenePath), "Save RigScene delta");

        // Base prefab must be completely untouched by scene save
        PV_CHECK(FileSystem::ReadTextFile(basePath) == baseTextBefore, "Scene serialize must NOT touch base prefab on disk");

        // Verify .kitescene stores delta and does NOT inline ChildA as its own entity entry
        const std::string sceneText = FileSystem::ReadTextFile(scenePath);
        PV_CHECK(sceneText.find("IsDeltaInstance: true") != std::string::npos &&
                 sceneText.find("NodeEntityUUIDMap:") != std::string::npos &&
                 sceneText.find("RemovedNodeUUIDs:") != std::string::npos &&
                 sceneText.find("PropertyOverrides:") != std::string::npos,
                 "Scene file serialized delta PrefabInstanceComponent metadata");
        PV_CHECK(sceneText.find("- Entity: " + std::to_string(static_cast<u64>(chAEnt.GetUUID()))) == std::string::npos,
                 "Scene file omits duplicating prefab-owned member entity inline");

        // Now edit RigBase.kiteasset on disk: change ChildA Color to blue AND add ChildC (without changing RigScene.kitescene)
        {
            PrefabDocument editedBase = PrefabSerializer::LoadPrefabDocument(basePath);
            PV_CHECK(editedBase.IsValid && editedBase.RootNode.Children.size() == 2, "Load RigBase for editing");
            for (auto& ch : editedBase.RootNode.Children) {
                if (ch.NodeUUID == childAUUID) {
                    if (auto* pl = ch.FindComponent("PointLightComponent")) {
                        pl->Properties["Color"] = PropertyValue::FromVec3({ 0.0f, 0.25f, 1.0f });
                        pl->Properties["Intensity"] = PropertyValue::FromFloat(5.0f);
                    }
                }
            }
            PrefabNode childC;
            childC.NodeUUID = addedBaseChildUUID;
            childC.ParentUUID = baseRootUUID;
            childC.Tag = "ChildC_AddedInBase";
            editedBase.RootNode.Children.push_back(std::move(childC));
            PV_CHECK(PrefabSerializer::SavePrefabDocument(basePath, editedBase), "Save updated RigBase");
        }
        AssetManager::Sync();

        // Reload RigScene.kitescene WITHOUT re-saving RigScene
        auto reopened = std::make_shared<Scene>();
        PV_CHECK(SceneSerializer(reopened.get(), nullptr).Deserialize(scenePath), "Reload RigScene after base edit");

        Entity relRoot = reopened->GetEntityByUUID(inst.GetUUID());
        Entity relChA = reopened->GetEntityByUUID(chAEnt.GetUUID());
        Entity relChB = reopened->GetEntityByUUID(chBEnt.GetUUID());
        Entity relAddon = reopened->GetEntityByUUID(sceneAddon.GetUUID());
        Entity relChC = FindChildByTag(relRoot, "ChildC_AddedInBase");

        PV_CHECK(relRoot && relChA && !relChB && relAddon && relChC,
                 "Reload preserved ChildA UUID, kept ChildB removed, kept SceneAddonChild, and spawned new ChildC");
        PV_CHECK(relAddon.GetParent() == relChA, "SceneAddonChild remained parented to ChildA");
        const auto& relLight = relChA.GetComponent<PointLightComponent>();
        PV_CHECK(Near(relLight.Color.z, 1.0f) && Near(relLight.Color.x, 0.0f),
                 "Un-overridden ChildA Color propagated from edited base prefab");
        PV_CHECK(Near(relLight.Intensity, 42.0f),
                 "Overridden ChildA Intensity (42.0) won over updated base Intensity (5.0)");
        return true;
    }

    // 4. Non-Destructive UnresolvedOverrides on Base Deletion / Component Removal
    bool TestUnresolvedOverridesNonDestructive() {
        using namespace Kite;
        ScopedTempDir temp("kite_pv_unresolved");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "prefabs");
        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        const UUID rootUUID(40001);
        const UUID removableChildUUID(40002);
        const auto basePath = assets / "prefabs" / "UnresBase.kiteasset";
        {
            Scene src;
            Entity r = src.CreateEntityWithUUID(rootUUID, "BaseRoot");
            r.AddComponent<PointLightComponent>().Intensity = 3.0f;
            Entity c = src.CreateEntityWithUUID(removableChildUUID, "DoomedChild");
            c.SetParent(r, false);
            c.AddComponent<PointLightComponent>().Intensity = 4.0f;
            PV_CHECK(PrefabSerializer::Serialize(basePath, r), "Serialize UnresBase");
        }
        AssetManager::Sync();

        // Save Variant overriding DoomedChild Intensity
        const auto varPath = assets / "prefabs" / "UnresVar.kiteasset";
        PrefabDocument varDoc = PrefabComposer::CreateVariantDocument(basePath, "UnresVar");
        varDoc.PropertyOverrides.push_back({
            removableChildUUID,
            "PointLightComponent",
            "Intensity",
            PropertyValue::FromFloat(77.0f),
            false
        });
        PV_CHECK(PrefabSerializer::SavePrefabDocument(varPath, varDoc), "Save UnresVar");
        AssetManager::Sync();

        // Save Scene instantiating UnresBase and overriding BOTH root PointLight and DoomedChild PointLight
        auto scene = std::make_shared<Scene>();
        Entity inst = scene->InstantiatePrefab(basePath);
        PV_CHECK(inst, "Instantiate UnresBase");
        Entity doomed = FindChildByTag(inst, "DoomedChild");
        PV_CHECK(doomed, "DoomedChild exists before base edit");
        inst.GetComponent<PointLightComponent>().Intensity = 15.0f;
        doomed.GetComponent<PointLightComponent>().Intensity = 99.0f;

        const auto scenePath = assets / "UnresScene.kitescene";
        PV_CHECK(SceneSerializer(scene.get(), nullptr).Serialize(scenePath), "Save UnresScene");

        // Now remove PointLightComponent from BaseRoot AND remove DoomedChild in UnresBase.kiteasset
        {
            PrefabDocument edited = PrefabSerializer::LoadPrefabDocument(basePath);
            edited.RootNode.RemoveComponent("PointLightComponent");
            edited.RootNode.Children.clear();
            PV_CHECK(PrefabSerializer::SavePrefabDocument(basePath, edited), "Save breaking base edit");
        }
        AssetManager::Sync();

        // Compose Variant -> succeeds non-destructively and surfaces UnresolvedOverrides
        ComposedPrefabResult varComp;
        PV_CHECK(PrefabComposer::ComposeFromFile(varPath, varComp) && varComp.IsOk(),
                 "Variant composition must succeed when base node is missing");
        PV_CHECK(varComp.UnresolvedOverrides.size() == 1 &&
                 varComp.UnresolvedOverrides[0].TargetNodeUUID == removableChildUUID &&
                 Near(varComp.UnresolvedOverrides[0].Value.AsFloat(), 77.0f),
                 "Variant preserves stale override in UnresolvedOverrides");

        // Reload Scene -> succeeds without crash, keeps unresolved overrides, and survives re-save
        auto reloaded = std::make_shared<Scene>();
        PV_CHECK(SceneSerializer(reloaded.get(), nullptr).Deserialize(scenePath),
                 "Scene reload succeeds non-destructively after breaking base edits");
        Entity relRoot = reloaded->GetEntityByUUID(inst.GetUUID());
        PV_CHECK(relRoot && relRoot.HasComponent<PrefabInstanceComponent>(), "Root present");
        const auto& uos = relRoot.GetComponent<PrefabInstanceComponent>().UnresolvedOverrides;
        PV_CHECK(uos.size() == 2, "Scene root captures both unresolved node & component overrides");

        // Re-save and re-reload: UnresolvedOverrides remain preserved until cleared
        const auto scenePath2 = assets / "UnresScene2.kitescene";
        PV_CHECK(SceneSerializer(reloaded.get(), nullptr).Serialize(scenePath2), "Re-save scene with UnresolvedOverrides");
        auto reloaded2 = std::make_shared<Scene>();
        PV_CHECK(SceneSerializer(reloaded2.get(), nullptr).Deserialize(scenePath2), "Reload scene with UnresolvedOverrides");
        Entity relRoot2 = reloaded2->GetEntityByUUID(inst.GetUUID());
        PV_CHECK(relRoot2 && relRoot2.GetComponent<PrefabInstanceComponent>().UnresolvedOverrides.size() == 2,
                 "UnresolvedOverrides survive save/reopen cycle");

        PV_CHECK(PrefabComposer::ClearUnresolvedOverride(relRoot2, 0) &&
                 relRoot2.GetComponent<PrefabInstanceComponent>().UnresolvedOverrides.size() == 1,
                 "ClearUnresolvedOverride removes single entry");
        PV_CHECK(PrefabComposer::ClearAllUnresolvedOverrides(relRoot2) &&
                 relRoot2.GetComponent<PrefabInstanceComponent>().UnresolvedOverrides.empty(),
                 "ClearAllUnresolvedOverrides clears remaining entries");
        return true;
    }

    // 5. Cycle Detection & Max Depth Guard (<= 16)
    bool TestCycleAndMaxDepthGuards() {
        using namespace Kite;
        ScopedTempDir temp("kite_pv_cycles");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "prefabs");
        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        // Self-cycle A -> A
        const auto selfPath = assets / "prefabs" / "SelfCycle.kiteasset";
        {
            PrefabDocument selfDoc;
            selfDoc.Name = "SelfCycle";
            selfDoc.BasePrefabRef = "prefabs/SelfCycle.kiteasset";
            selfDoc.IsValid = true;
            PV_CHECK(PrefabSerializer::SavePrefabDocument(selfPath, selfDoc), "Write SelfCycle");
        }
        AssetManager::Sync();
        ComposedPrefabResult res;
        PV_CHECK(!PrefabComposer::ComposeFromFile(selfPath, res) &&
                 res.Status == PrefabCompositionStatus::InheritanceCycle,
                 "Self-cycle detected as InheritanceCycle");

        // Mutual cycle A -> B -> A
        const auto cycleAPath = assets / "prefabs" / "CycleA.kiteasset";
        const auto cycleBPath = assets / "prefabs" / "CycleB.kiteasset";
        {
            PrefabDocument docA;
            docA.Name = "CycleA";
            docA.BasePrefabRef = "prefabs/CycleB.kiteasset";
            docA.IsValid = true;
            PrefabDocument docB;
            docB.Name = "CycleB";
            docB.BasePrefabRef = "prefabs/CycleA.kiteasset";
            docB.IsValid = true;
            PV_CHECK(PrefabSerializer::SavePrefabDocument(cycleAPath, docA) &&
                     PrefabSerializer::SavePrefabDocument(cycleBPath, docB),
                     "Write mutual cycle");
        }
        AssetManager::Sync();
        PV_CHECK(!PrefabComposer::ComposeFromFile(cycleAPath, res) &&
                 res.Status == PrefabCompositionStatus::InheritanceCycle,
                 "Mutual inheritance cycle detected as InheritanceCycle");

        Scene scene;
        auto physics = std::make_unique<PhysicsScene>();
        const size_t entitiesBefore = scene.GetRegistry().storage<IDComponent>().size();
        std::string err;
        Entity bad = PrefabSerializer::Deserialize(cycleAPath, &scene, physics.get(), { 0.0f, 0.0f, 0.0f }, nullptr, &err);
        PV_CHECK(!bad && scene.GetRegistry().storage<IDComponent>().size() == entitiesBefore && !err.empty(),
                 "Instantiating cyclic prefab fails cleanly with zero entity leak");

        // Depth 17 chain (> MaxPrefabInheritanceDepth = 16)
        const auto rootChainPath = assets / "prefabs" / "Chain0.kiteasset";
        {
            Scene src;
            Entity e = src.CreateEntity("ChainRoot");
            PV_CHECK(PrefabSerializer::Serialize(rootChainPath, e), "Write Chain0 base");
        }
        std::filesystem::path prevPath = rootChainPath;
        for (u32 d = 1; d <= MaxPrefabInheritanceDepth + 1; ++d) {
            const auto nextPath = assets / "prefabs" / ("Chain" + std::to_string(d) + ".kiteasset");
            PrefabDocument v;
            v.Name = "Chain" + std::to_string(d);
            v.BasePrefabRef = "prefabs/" + prevPath.filename().string();
            v.IsValid = true;
            PV_CHECK(PrefabSerializer::SavePrefabDocument(nextPath, v), "Save chain link");
            prevPath = nextPath;
        }
        AssetManager::Sync();
        PV_CHECK(PrefabComposer::ComposeFromFile(assets / "prefabs" / ("Chain" + std::to_string(MaxPrefabInheritanceDepth) + ".kiteasset"), res) &&
                 res.IsOk(),
                 "Chain of depth == MaxPrefabInheritanceDepth succeeds");
        PV_CHECK(!PrefabComposer::ComposeFromFile(prevPath, res) &&
                 res.Status == PrefabCompositionStatus::MaxDepthExceeded,
                 "Chain exceeding MaxPrefabInheritanceDepth fails with MaxDepthExceeded");
        return true;
    }

    // 6. Authoring Operations: RevertProperty, RevertComponent, RevertAllOverrides, ApplyOverridesToBase, UnpackPrefab
    bool TestAuthoringOperations() {
        using namespace Kite;
        ScopedTempDir temp("kite_pv_authoring");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "prefabs");
        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        const UUID rootUUID(50001);
        const UUID childUUID(50002);
        const auto basePath = assets / "prefabs" / "AuthorBase.kiteasset";
        {
            Scene src;
            Entity r = src.CreateEntityWithUUID(rootUUID, "BaseRoot");
            auto& plR = r.AddComponent<PointLightComponent>();
            plR.Intensity = 1.0f;
            plR.Color = { 1.0f, 1.0f, 1.0f };
            Entity c = src.CreateEntityWithUUID(childUUID, "Wing");
            c.SetParent(r, false);
            c.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
            auto& plC = c.AddComponent<PointLightComponent>();
            plC.Intensity = 3.0f;
            plC.Color = { 0.0f, 1.0f, 0.0f };
            PV_CHECK(PrefabSerializer::Serialize(basePath, r), "Save AuthorBase");
        }
        AssetManager::Sync();

        // Create VariantA with Intensity = 10 on Wing
        const auto varPath = assets / "prefabs" / "AuthorVariant.kiteasset";
        PrefabDocument varDoc = PrefabComposer::CreateVariantDocument(basePath, "AuthorVariant");
        varDoc.PropertyOverrides.push_back({ childUUID, "PointLightComponent", "Intensity", PropertyValue::FromFloat(10.0f), false });
        PV_CHECK(PrefabSerializer::SavePrefabDocument(varPath, varDoc), "Save AuthorVariant");
        AssetManager::Sync();

        Scene scene;
        auto physics = std::make_unique<PhysicsScene>();
        Entity inst = scene.InstantiatePrefab(varPath, physics.get(), { 4.0f, 0.0f, 0.0f });
        PV_CHECK(inst, "Instantiate AuthorVariant");
        Entity wing = FindChildByTag(inst, "Wing");
        PV_CHECK(wing, "Found Wing");

        // Override Wing Intensity + Color, add SpotLightComponent on Wing
        wing.GetComponent<PointLightComponent>().Intensity = 55.0f;
        wing.GetComponent<PointLightComponent>().Color = { 1.0f, 0.0f, 0.0f };
        wing.AddComponent<SpotLightComponent>().Intensity = 25.0f;

        // Revert single property Intensity -> back to 10.0 while Color stays red
        PV_CHECK(PrefabComposer::RevertProperty(wing, "PointLightComponent", "Intensity", physics.get()),
                 "RevertProperty Intensity succeeds");
        PV_CHECK(Near(wing.GetComponent<PointLightComponent>().Intensity, 10.0f) &&
                 Near(wing.GetComponent<PointLightComponent>().Color.x, 1.0f),
                 "RevertProperty reverts only Intensity, keeping sibling Color override");

        // RevertComponent SpotLightComponent (instance-added) -> removed
        PV_CHECK(PrefabComposer::RevertComponent(wing, "SpotLightComponent", physics.get()) &&
                 !wing.HasComponent<SpotLightComponent>(),
                 "RevertComponent removes instance-added component");

        // RevertAllOverrides (preserveRootTransform = true) after deleting Wing and modifying root light
        scene.DestroyEntity(wing, physics.get());
        inst.GetComponent<PointLightComponent>().Intensity = 99.0f;
        PV_CHECK(PrefabComposer::RevertAllOverrides(inst, physics.get(), nullptr, true),
                 "RevertAllOverrides succeeds");
        Entity restoredWing = FindChildByTag(inst, "Wing");
        PV_CHECK(restoredWing &&
                 Near(inst.GetComponent<PointLightComponent>().Intensity, 1.0f) &&
                 Near(restoredWing.GetComponent<PointLightComponent>().Intensity, 10.0f) &&
                 Near(restoredWing.GetComponent<PointLightComponent>().Color.y, 1.0f) &&
                 Near(inst.GetComponent<TransformComponent>().Translation.x, 4.0f),
                 "RevertAllOverrides recreated Wing, restored Variant values, and preserved root transform");

        // ApplyOverridesToBase on Variant instance -> updates AuthorVariant.kiteasset, NOT AuthorBase.kiteasset
        const std::string grandParentBefore = FileSystem::ReadTextFile(basePath);
        const UUID varUUIDBefore = AssetManager::GetAssetUUID(varPath);
        restoredWing.GetComponent<PointLightComponent>().Intensity = 33.0f;
        PV_CHECK(PrefabComposer::ApplyOverridesToBase(inst, physics.get()),
                 "ApplyOverridesToBase succeeds");
        PV_CHECK(FileSystem::ReadTextFile(basePath) == grandParentBefore,
                 "ApplyOverridesToBase does NOT mutate grandparent base prefab");
        PV_CHECK(AssetManager::GetAssetUUID(varPath) == varUUIDBefore,
                 "ApplyOverridesToBase preserves immediate variant AF-01 UUID");
        PrefabDocument reloadedVar = PrefabSerializer::LoadPrefabDocument(varPath);
        bool foundUpdated = false;
        for (const auto& po : reloadedVar.PropertyOverrides) {
            if (po.TargetNodeUUID == childUUID && po.ComponentName == "PointLightComponent" &&
                po.PropertyPath == "Intensity" && Near(po.Value.AsFloat(), 33.0f)) {
                foundUpdated = true;
            }
        }
        PV_CHECK(foundUpdated, "Immediate Variant asset received applied override");

        // UnpackPrefab & Scene::DuplicateEntity
        Entity dup = scene.DuplicateEntity(inst, physics.get());
        PV_CHECK(dup && dup.HasComponent<PrefabInstanceComponent>() && dup != inst, "DuplicateEntity creates second instance");
        PV_CHECK(dup.GetComponent<PrefabInstanceComponent>().NodeEntityUUIDMap.size() == 2 &&
                 dup.GetComponent<PrefabInstanceComponent>().NodeEntityUUIDMap.at(rootUUID) == dup.GetUUID(),
                 "Duplicated instance has remapped NodeEntityUUIDMap");

        PV_CHECK(PrefabComposer::UnpackPrefab(inst, true) &&
                 !inst.HasComponent<PrefabInstanceComponent>() &&
                 !restoredWing.HasComponent<PrefabInstanceComponent>(),
                 "UnpackPrefab strips PrefabInstanceComponent across hierarchy");
        PV_CHECK(dup.HasComponent<PrefabInstanceComponent>(), "Unpacking inst leaves duplicated instance intact");
        return true;
    }

    // 7. Script Spawning + AssetManager::RelocateAsset relinking basePrefabRef & nestedPrefabRef & .kitescene SourceAssetPath
    bool TestRelocateAndScriptVariantSpawning() {
        using namespace Kite;
        ScopedTempDir temp("kite_pv_relocate");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "prefabs");
        std::filesystem::create_directories(assets / "prefabs_moved");
        std::filesystem::create_directories(assets / "materials");
        std::filesystem::create_directories(assets / "materials_moved");
        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        // Material asset for overridden path test
        const auto matOld = assets / "materials" / "Paint.kiteasset";
        const auto matNew = assets / "materials_moved" / "Paint2.kiteasset";
        PV_CHECK(FileSystem::WriteIdentifiedTextFile(matOld, "KiteAsset\nschemaVersion: 1\nassetType: Material\n"), "Write mat");

        TurretFixtureIDs turretIDs;
        const auto turretOld = assets / "prefabs" / "Turret.kiteasset";
        const auto turretNew = assets / "prefabs_moved" / "TurretMoved.kiteasset";
        PV_CHECK(CreateTurretFixture(turretOld, turretIDs), "Write Turret");

        // Base mounts Turret, Variant inherits Base
        const UUID baseRootUUID(60001);
        const UUID mountUUID(60002);
        PrefabDocument baseDoc;
        baseDoc.Name = "BaseWithMount";
        baseDoc.RootNode.NodeUUID = baseRootUUID;
        baseDoc.RootNode.Tag = "BaseRoot";
        PrefabNode mount;
        mount.NodeUUID = mountUUID;
        mount.ParentUUID = baseRootUUID;
        mount.Tag = "TurretMount";
        mount.NestedPrefabUUID = turretIDs.AssetUUID;
        mount.NestedPrefabRef = "prefabs/Turret.kiteasset";
        baseDoc.RootNode.Children.push_back(mount);
        baseDoc.IsValid = true;
        const auto baseOld = assets / "prefabs" / "BaseWithMount.kiteasset";
        const auto baseNew = assets / "prefabs_moved" / "BaseRenamed.kiteasset";
        PV_CHECK(PrefabSerializer::SavePrefabDocument(baseOld, baseDoc), "Save BaseWithMount");
        AssetManager::Sync();

        PrefabDocument varDoc = PrefabComposer::CreateVariantDocument(baseOld, "MovedVar");
        {
            PrefabComponentOverride co;
            co.TargetNodeUUID = mountUUID;
            co.ComponentName = "MaterialComponent";
            co.Added = true;
            co.InitialValues.ComponentName = "MaterialComponent";
            co.InitialValues.Properties["AssetPath"] = PropertyValue::FromString("materials/Paint.kiteasset");
            varDoc.ComponentOverrides.push_back(std::move(co));
        }
        const auto varPath = assets / "prefabs" / "MovedVar.kiteasset";
        const auto varNewPath = assets / "prefabs_moved" / "MovedVarRenamed.kiteasset";
        PV_CHECK(PrefabSerializer::SavePrefabDocument(varPath, varDoc), "Save MovedVar");
        AssetManager::Sync();

        const auto scenePath = assets / "RelocScene.kitescene";
        {
            Scene src;
            Entity spawned = src.InstantiatePrefab(varPath);
            PV_CHECK(spawned, "Spawn MovedVar");
            PV_CHECK(SceneSerializer(&src, nullptr).Serialize(scenePath), "Save RelocScene");
        }

        // Relocate Turret, BaseWithMount, MovedVar, and Material
        std::string err;
        PV_CHECK(AssetManager::RelocateAsset(turretOld, turretNew, &err), ("Relocate turret failed: " + err).c_str());
        PV_CHECK(AssetManager::RelocateAsset(baseOld, baseNew, &err), ("Relocate base failed: " + err).c_str());
        PV_CHECK(AssetManager::RelocateAsset(varPath, varNewPath, &err), ("Relocate variant failed: " + err).c_str());
        PV_CHECK(AssetManager::RelocateAsset(matOld, matNew, &err), ("Relocate mat failed: " + err).c_str());

        const PrefabDocument relBase = PrefabSerializer::LoadPrefabDocument(baseNew);
        const PrefabDocument relVar = PrefabSerializer::LoadPrefabDocument(varNewPath);
        PV_CHECK(relBase.IsValid && !relBase.RootNode.Children.empty() &&
                 relBase.RootNode.Children[0].NestedPrefabRef == "prefabs_moved/TurretMoved.kiteasset",
                 "RelocateAsset rewrote nestedPrefabRef inside BaseWithMount");
        PV_CHECK(relVar.IsValid && relVar.BasePrefabRef == "prefabs_moved/BaseRenamed.kiteasset",
                 "RelocateAsset rewrote basePrefabRef inside MovedVar");
        PV_CHECK(!relVar.ComponentOverrides.empty() &&
                 relVar.ComponentOverrides[0].InitialValues.Properties.at("AssetPath").AsString() == "materials_moved/Paint2.kiteasset",
                 "RelocateAsset rewrote Property AssetPath inside Variant ComponentOverride");

        Scene reopened;
        PV_CHECK(SceneSerializer(&reopened, nullptr).Deserialize(scenePath), "Reload RelocScene after relocations");
        auto picView = reopened.GetRegistry().view<PrefabInstanceComponent>();
        bool sawUpdatedSceneSourceRef = false;
        for (auto e : picView) {
            if (picView.get<PrefabInstanceComponent>(e).IsRoot &&
                picView.get<PrefabInstanceComponent>(e).SourceAssetPath == "prefabs_moved/MovedVarRenamed.kiteasset") {
                sawUpdatedSceneSourceRef = true;
            }
        }
        PV_CHECK(sawUpdatedSceneSourceRef, "RelocateAsset rewrote SourceAssetPath inside RelocScene.kitescene");

        // ScriptableEntity::InstantiatePrefab spawning a Prefab Variant
        struct VariantScriptSpawner final : public ScriptableEntity {
            std::filesystem::path Target;
            Entity Deferred{};
            bool Done = false;
            Entity SpawnNow() { return InstantiatePrefab(Target, { 1.0f, 2.0f, 3.0f }); }
            void OnUpdate(Timestep) override {
                if (Done) return;
                Done = true;
                GetCommandBuffer().InstantiatePrefab(Target, { -1.0f, 0.0f, 0.0f },
                    [this](Entity e) { Deferred = e; });
            }
        };
        ScriptRegistry::Register<VariantScriptSpawner>("TestVariantScriptSpawner");

        Scene runScene;
        Entity host = runScene.CreateEntity("Host");
        host.AddComponent<ScriptStackComponent>("TestVariantScriptSpawner");
        runScene.OnRuntimeStart();
        auto* script = dynamic_cast<VariantScriptSpawner*>(host.GetComponent<ScriptStackComponent>().Slots[0].GetInstance());
        PV_CHECK(script != nullptr, "Bound variant script spawner");
        script->Target = varNewPath;
        Entity direct = script->SpawnNow();
        PV_CHECK(direct && FindChildByTag(direct, "TurretMount"), "ScriptableEntity::InstantiatePrefab spawned composed variant");
        runScene.OnUpdateRuntime(Timestep(1.0f / 60.0f));
        Entity deferred = script->Deferred;
        PV_CHECK(deferred && FindChildByTag(deferred, "TurretMount"), "CommandBuffer spawned composed variant");
        runScene.OnRuntimeStop();
        return true;
    }

    bool TestM24DecalAndProbeVariantOverrides() {
        using namespace Kite;
        ScopedTempDir temp("kite_pv_m24");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "prefabs");
        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        // Nested child decal/probe prefab
        const auto innerPath = assets / "prefabs" / "M24Inner.kiteasset";
        UUID innerDecalNodeUUID{ 0 };
        UUID innerSkelNodeUUID{ 0 };
        {
            Scene src;
            Entity root = src.CreateEntity("InnerRoot");
            auto& rpc = root.AddComponent<ReflectionProbeComponent>();
            rpc.StorageMode = ReflectionProbeStorageMode::Cubemap;
            rpc.BoxExtents = { 8.0f, 4.0f, 8.0f };

            Entity decalEnt = src.CreateEntity("ScorchDecal");
            decalEnt.SetParent(root, false);
            auto& dvc = decalEnt.AddComponent<DecalVolumeComponent>();
            dvc.MaterialPath = "materials/scorch_base.kiteasset";
            dvc.Priority = 1;
            dvc.LayerMask = 0x0Fu;
            dvc.ChannelMask = DecalChannelMask::All;
            dvc.Opacity = 0.8f;

            Entity skelEnt = src.CreateEntity("GuardSkel");
            skelEnt.SetParent(root, false);
            auto& smc = skelEnt.AddComponent<SkeletalMeshComponent>();
            smc.AssetPath = "chars/guard.kiteasset";
            smc.ReceiveDecals = true;
            smc.DecalReceiverMask = 0xFFu;

            PV_CHECK(PrefabSerializer::Serialize(innerPath, root), "Save M24Inner prefab");
            const PrefabDocument loaded = PrefabSerializer::LoadPrefabDocument(innerPath);
            PV_CHECK(loaded.IsValid && loaded.RootNode.Children.size() == 2, "Loaded M24Inner structure");
            for (const auto& ch : loaded.RootNode.Children) {
                if (ch.Tag == "ScorchDecal") innerDecalNodeUUID = ch.NodeUUID;
                if (ch.Tag == "GuardSkel") innerSkelNodeUUID = ch.NodeUUID;
            }
        }
        AssetManager::Sync();

        // Outer base prefab with MeshInstance3D + nested M24Inner
        const auto outerPath = assets / "prefabs" / "M24Outer.kiteasset";
        const UUID outerRootID(910001);
        const UUID nestedMountID(910002);
        {
            PrefabDocument outer;
            outer.Name = "M24Outer";
            outer.RootNode.NodeUUID = outerRootID;
            outer.RootNode.Tag = "OuterRoot";
            {
                ComponentPropertyTree meshTree;
                meshTree.ComponentName = "MeshInstance3D";
                meshTree.Properties["AssetPath"] = PropertyValue::FromString("builtin://cube");
                meshTree.Properties["ReceiveDecals"] = PropertyValue::FromBool(true);
                meshTree.Properties["DecalReceiverMask"] = PropertyValue::FromUInt64(0xFFFFFFFFull);
                outer.RootNode.Components["MeshInstance3D"] = std::move(meshTree);
            }
            PrefabNode mount;
            mount.NodeUUID = nestedMountID;
            mount.ParentUUID = outerRootID;
            mount.Tag = "MountInner";
            mount.NestedPrefabUUID = PrefabSerializer::LoadPrefabDocument(innerPath).AssetUUID;
            mount.NestedPrefabRef = "prefabs/M24Inner.kiteasset";
            outer.RootNode.Children.push_back(std::move(mount));
            outer.IsValid = true;
            PV_CHECK(PrefabSerializer::SavePrefabDocument(outerPath, outer), "Save M24Outer");
        }
        AssetManager::Sync();

        // Variant overrides StorageMode, DecalVolumeComponent fields, and receiver masks
        PrefabDocument varDoc = PrefabComposer::CreateVariantDocument(outerPath, "M24OuterVariant");
        const UUID mountedDecalID = CombinePrefabNodeUUID(nestedMountID, innerDecalNodeUUID);
        const UUID mountedSkelID = CombinePrefabNodeUUID(nestedMountID, innerSkelNodeUUID);
        varDoc.PropertyOverrides.push_back({ outerRootID, "MeshInstance3D", "ReceiveDecals", PropertyValue::FromBool(false), false });
        varDoc.PropertyOverrides.push_back({ outerRootID, "MeshInstance3D", "DecalReceiverMask", PropertyValue::FromUInt64(0x03ull), false });
        varDoc.PropertyOverrides.push_back({ nestedMountID, "ReflectionProbeComponent", "StorageMode", PropertyValue::FromString("Octahedral"), false });
        varDoc.PropertyOverrides.push_back({ mountedDecalID, "DecalVolumeComponent", "MaterialPath", PropertyValue::FromString("materials/scorch_var.kiteasset"), false });
        varDoc.PropertyOverrides.push_back({ mountedDecalID, "DecalVolumeComponent", "Priority", PropertyValue::FromInt(9), false });
        varDoc.PropertyOverrides.push_back({ mountedDecalID, "DecalVolumeComponent", "ChannelMask", PropertyValue::FromString("BaseColor|Roughness"), false });
        varDoc.PropertyOverrides.push_back({ mountedDecalID, "DecalVolumeComponent", "LayerMask", PropertyValue::FromUInt64(0x05ull), false });
        varDoc.PropertyOverrides.push_back({ mountedSkelID, "SkeletalMeshComponent", "ReceiveDecals", PropertyValue::FromBool(false), false });
        varDoc.PropertyOverrides.push_back({ mountedSkelID, "SkeletalMeshComponent", "DecalReceiverMask", PropertyValue::FromUInt64(0x0Cull), false });

        const auto varPath = assets / "prefabs" / "M24OuterVariant.kiteasset";
        PV_CHECK(PrefabSerializer::SavePrefabDocument(varPath, varDoc), "Save M24OuterVariant");
        AssetManager::Sync();

        UUID instUUID{ 0 };
        const auto scenePath = assets / "M24VariantScene.kitescene";
        {
            Scene scene;
            Entity inst = scene.InstantiatePrefab(varPath);
            PV_CHECK(inst, "Instantiate M24OuterVariant");
            instUUID = inst.GetUUID();
            PV_CHECK(!inst.GetComponent<MeshInstance3D>().ReceiveDecals &&
                     inst.GetComponent<MeshInstance3D>().DecalReceiverMask == 0x03u,
                     "Composed variant MeshInstance3D decal receiver override");

            Entity mountEnt = FindChildByTag(inst, "MountInner");
            PV_CHECK(mountEnt && mountEnt.HasComponent<ReflectionProbeComponent>() &&
                     mountEnt.GetComponent<ReflectionProbeComponent>().StorageMode == ReflectionProbeStorageMode::Octahedral,
                     "Composed variant ReflectionProbeComponent StorageMode override");

            Entity decalEnt = FindChildByTag(mountEnt, "ScorchDecal");
            PV_CHECK(decalEnt && decalEnt.HasComponent<DecalVolumeComponent>(), "Composed nested DecalVolumeComponent missing");
            const auto& dvc = decalEnt.GetComponent<DecalVolumeComponent>();
            PV_CHECK(dvc.MaterialPath == "materials/scorch_var.kiteasset" &&
                     dvc.Priority == 9 &&
                     dvc.ChannelMask == (DecalChannelMask::BaseColor | DecalChannelMask::Roughness) &&
                     dvc.LayerMask == 0x05u,
                     "Composed nested DecalVolumeComponent overrides mismatch");

            Entity skelEnt = FindChildByTag(mountEnt, "GuardSkel");
            PV_CHECK(skelEnt && skelEnt.HasComponent<SkeletalMeshComponent>() &&
                     !skelEnt.GetComponent<SkeletalMeshComponent>().ReceiveDecals &&
                     skelEnt.GetComponent<SkeletalMeshComponent>().DecalReceiverMask == 0x0Cu,
                     "Composed nested SkeletalMeshComponent decal receiver overrides mismatch");

            // Scene-level delta override on nested decal opacity + save/reload + revert
            decalEnt.GetComponent<DecalVolumeComponent>().Opacity = 0.35f;
            PV_CHECK(SceneSerializer(&scene, nullptr).Serialize(scenePath), "Save M24VariantScene");
        }
        {
            Scene reloaded;
            PV_CHECK(SceneSerializer(&reloaded, nullptr).Deserialize(scenePath), "Deserialize M24VariantScene");
            Entity inst = reloaded.GetEntityByUUID(instUUID);
            PV_CHECK(inst && inst.HasComponent<MeshInstance3D>() &&
                     !inst.GetComponent<MeshInstance3D>().ReceiveDecals &&
                     inst.GetComponent<MeshInstance3D>().DecalReceiverMask == 0x03u,
                     "Reloaded variant root MeshInstance3D decal receiver mismatch");
            Entity mountEnt = FindChildByTag(inst, "MountInner");
            PV_CHECK(mountEnt && mountEnt.HasComponent<ReflectionProbeComponent>() &&
                     mountEnt.GetComponent<ReflectionProbeComponent>().StorageMode == ReflectionProbeStorageMode::Octahedral,
                     "Reloaded variant StorageMode mismatch");
            Entity decalEnt = FindChildByTag(mountEnt, "ScorchDecal");
            PV_CHECK(decalEnt && decalEnt.HasComponent<DecalVolumeComponent>() &&
                     Near(decalEnt.GetComponent<DecalVolumeComponent>().Opacity, 0.35f) &&
                     decalEnt.GetComponent<DecalVolumeComponent>().MaterialPath == "materials/scorch_var.kiteasset",
                     "Reloaded variant nested DecalVolumeComponent delta mismatch");
            PV_CHECK(PrefabComposer::RevertProperty(decalEnt, "DecalVolumeComponent", "Opacity"),
                     "RevertProperty on DecalVolumeComponent Opacity");
            PV_CHECK(Near(decalEnt.GetComponent<DecalVolumeComponent>().Opacity, 0.8f),
                     "RevertProperty restored nested decal base opacity");
        }
        return true;
    }

} // namespace

int main() {
    Kite::Log::Init();
    Kite::JobSystem::Init();
    Kite::PhysicsEngine::Init();

    bool ok = true;
    ok &= TestThreeIDMultiInstanceAndStableSceneUUIDs();
    ok &= TestMultiLevelVariantsAndNestedMounts();
    ok &= TestSceneDeltaPersistenceAndBasePropagation();
    ok &= TestUnresolvedOverridesNonDestructive();
    ok &= TestCycleAndMaxDepthGuards();
    ok &= TestAuthoringOperations();
    ok &= TestRelocateAndScriptVariantSpawning();
    ok &= TestM24DecalAndProbeVariantOverrides();

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();

    if (!ok) {
        std::cerr << "PrefabVariantUnitTests FAILED\n";
        return 1;
    }
    std::cout << "PrefabVariantUnitTests PASSED\n";
    return 0;
}
