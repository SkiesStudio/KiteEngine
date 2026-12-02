#include <Kite/AssetManager.hpp>
#include <Kite/Components.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PrefabComposer.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/SceneTransactionHistory.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/UI/UIDocument.hpp>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>

#define SU_CHECK(cond, msg)                                                           \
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

    // 1. Zero-Disk-I/O capture/undo/redo with unsaved dirty UICanvasComponent
    bool TestZeroDiskIOOnCanvasCaptureAndUndo() {
        using namespace Kite;
        ScopedTempDir temp("kite_su_zerodisk");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "ui");
        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        const auto mustNotWritePath = assets / "ui" / "MustNotWrite.kiteasset";

        Scene scene;
        SceneTransactionHistory history;

        Entity canvasEnt = scene.CreateEntity("HUDCanvas");
        auto& uic = canvasEnt.AddComponent<UICanvasComponent>();
        uic.AssetPath = "ui/MustNotWrite.kiteasset";
        uic.Document = std::make_shared<UIDocument>();
        uic.Document->SetFilePath(mustNotWritePath.string());
        auto* root = uic.Document->CreateNode<UICanvasNode>(nullptr);
        root->ID = "DirtyUnsavedRoot";
        uic.Document->SetDirty(true);

        SU_CHECK(history.BeginTransaction(scene, "Delete Canvas"), "BeginTransaction");
        const UUID canvasID = canvasEnt.GetUUID();
        scene.DestroyEntity(canvasEnt);
        SU_CHECK(history.CommitTransaction(scene), "CommitTransaction delete canvas");
        SU_CHECK(!std::filesystem::exists(mustNotWritePath), "CommitTransaction must NOT write Canvas file to disk");
        SU_CHECK(!scene.GetEntityByUUID(canvasID), "Canvas deleted");

        SU_CHECK(history.Undo(scene), "Undo delete canvas");
        SU_CHECK(!std::filesystem::exists(mustNotWritePath), "Undo must NOT write Canvas file to disk");
        Entity restored = scene.GetEntityByUUID(canvasID);
        SU_CHECK(restored && restored.HasComponent<UICanvasComponent>() &&
                 restored.GetComponent<UICanvasComponent>().Document &&
                 restored.GetComponent<UICanvasComponent>().Document->GetRootNode()->ID == "DirtyUnsavedRoot",
                 "In-memory dirty UIDocument preserved without disk I/O");

        SU_CHECK(history.Redo(scene), "Redo delete canvas");
        SU_CHECK(!std::filesystem::exists(mustNotWritePath) && !scene.GetEntityByUUID(canvasID),
                 "Redo cleanly deletes without touching disk");
        return true;
    }

    // 2. Create, Delete, Reparent preserving exact EntityUUIDs and SiblingIndex order
    bool TestHierarchySiblingOrderAndExactUUIDs() {
        using namespace Kite;
        Scene scene;
        SceneTransactionHistory history;

        Entity parent = scene.CreateEntity("Parent");
        Entity a = scene.CreateEntity("A");
        Entity b = scene.CreateEntity("B");
        Entity c = scene.CreateEntity("C");
        a.SetParent(parent, false);
        b.SetParent(parent, false);
        c.SetParent(parent, false);
        const UUID bUUID = b.GetUUID();
        const UUID cUUID = c.GetUUID();

        // Tx1: Delete middle child B
        SU_CHECK(history.BeginTransaction(scene, "Delete Middle Child"), "BeginTx delete B");
        scene.DestroyEntity(b);
        SU_CHECK(history.CommitTransaction(scene), "CommitTx delete B");
        SU_CHECK(parent.GetChildren().size() == 2, "2 children after deleting B");

        // Tx2: Reparent C to root
        SU_CHECK(history.BeginTransaction(scene, "Unparent C"), "BeginTx unparent C");
        c.Unparent(false);
        SU_CHECK(history.CommitTransaction(scene), "CommitTx unparent C");
        SU_CHECK(parent.GetChildren().size() == 1, "1 child after unparenting C");

        // Undo Tx2 & Tx1 -> exact [A, B, C] order and exact B UUID restored
        SU_CHECK(history.Undo(scene), "Undo unparent C");
        SU_CHECK(parent.GetChildren().size() == 2 && parent.GetChildren()[1].GetUUID() == cUUID, "Restored [A, C]");
        SU_CHECK(history.Undo(scene), "Undo delete B");

        const auto children = parent.GetChildren();
        SU_CHECK(children.size() == 3 &&
                 children[0] == a &&
                 children[1].GetUUID() == bUUID &&
                 children[2].GetUUID() == cUUID,
                 "Exact sibling order [A, B, C] and exact B UUID restored after UpdateWorldTransforms");

        // Redo Tx1 & Tx2
        SU_CHECK(history.Redo(scene) && parent.GetChildren().size() == 2, "Redo delete B");
        SU_CHECK(history.Redo(scene) && parent.GetChildren().size() == 1, "Redo unparent C");
        return true;
    }

    // 3. Jolt EditorPhysics synchronization on Transform Undo/Redo & RigidBody removal/restore
    bool TestJoltEditorPhysicsSync() {
        using namespace Kite;
        Scene scene;
        auto physics = std::make_unique<PhysicsScene>();
        SceneTransactionHistory history;

        Entity box = scene.CreateEntity("PhysBox");
        box.AddComponent<SimulationPolicyComponent>().Priority = -2;
        box.GetComponent<TransformComponent>().Translation = { 1.0f, 2.0f, 3.0f };
        box.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.5f));
        box.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Dynamic;
        ScenePhysicsBridge::CreateBodyForEntity(scene, static_cast<entt::entity>(box), physics.get());
        const PhysicsBodyHandle initialBody = box.GetComponent<RigidBody3D>().RuntimeBodyID;
        SU_CHECK(!initialBody.IsInvalid() && physics->IsBodyValid(initialBody), "Initial Jolt body created");

        // Move entity & sync body
        SU_CHECK(history.BeginEntityTransaction(scene, box, "Move Box", "", physics.get()), "Begin move box");
        box.GetComponent<SimulationPolicyComponent>().Priority = 11;
        box.GetComponent<TransformComponent>().Translation = { 10.0f, 5.0f, -4.0f };
        box.RecomputeWorldTransform();
        SU_CHECK(history.CommitTransaction(scene, physics.get()), "Commit move box");

        // Remove RigidBody3D cleanly
        SU_CHECK(history.BeginEntityTransaction(scene, box, "Remove RB", "", physics.get()), "Begin remove RB");
        ScenePhysicsBridge::TeardownEntityPhysics(scene, static_cast<entt::entity>(box), physics.get());
        box.RemoveComponent<RigidBody3D>();
        SU_CHECK(history.CommitTransaction(scene, physics.get()), "Commit remove RB");
        SU_CHECK(!box.HasComponent<RigidBody3D>(), "RB removed");

        // Undo Remove RB -> body recreated at (10, 5, -4)
        SU_CHECK(history.Undo(scene, physics.get()), "Undo remove RB");
        SU_CHECK(box.HasComponent<RigidBody3D>() &&
                 physics->IsBodyValid(box.GetComponent<RigidBody3D>().RuntimeBodyID),
                 "Undo remove RB recreated Jolt body");
        const glm::vec3 posAfterRestore = physics->GetBodyPosition(box.GetComponent<RigidBody3D>().RuntimeBodyID);
        SU_CHECK(Near(posAfterRestore.x, 10.0f) && Near(posAfterRestore.y, 5.0f), "Restored Jolt body at (10,5,-4)");

        // Undo Move Box -> Jolt body moved back to (1, 2, 3)
        SU_CHECK(history.Undo(scene, physics.get()), "Undo move box");
        SU_CHECK(box.GetComponent<SimulationPolicyComponent>().Priority == -2, "Undo restores authored simulation policy");
        const glm::vec3 posAfterMoveUndo = physics->GetBodyPosition(box.GetComponent<RigidBody3D>().RuntimeBodyID);
        SU_CHECK(Near(box.GetComponent<TransformComponent>().Translation.x, 1.0f) &&
                 Near(posAfterMoveUndo.x, 1.0f) && Near(posAfterMoveUndo.y, 2.0f) && Near(posAfterMoveUndo.z, 3.0f),
                 "Jolt body synchronized back to (1, 2, 3) on Transform Undo");

        // Redo Move Box -> (10, 5, -4)
        SU_CHECK(history.Redo(scene, physics.get()), "Redo move box");
        SU_CHECK(box.GetComponent<SimulationPolicyComponent>().Priority == 11, "Redo restores the edited simulation policy");
        const glm::vec3 posAfterMoveRedo = physics->GetBodyPosition(box.GetComponent<RigidBody3D>().RuntimeBodyID);
        SU_CHECK(Near(posAfterMoveRedo.x, 10.0f) && Near(posAfterMoveRedo.z, -4.0f),
                 "Jolt body synchronized to (10, 5, -4) on Transform Redo");
        return true;
    }

    // 4. Coalescing, WorkingRevision vs SavedRevision dirty tracking, Prefab Override/Revert/Unpack Undo
    bool TestCoalescingDirtyRevisionAndPrefabOpsUndo() {
        using namespace Kite;
        ScopedTempDir temp("kite_su_prefab");
        const auto assets = temp.Path / "assets";
        std::filesystem::create_directories(assets / "prefabs");
        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        const auto prefabPath = assets / "prefabs" / "LightProp.kiteasset";
        {
            Scene src;
            Entity r = src.CreateEntity("PropRoot");
            r.AddComponent<PointLightComponent>().Intensity = 4.0f;
            SU_CHECK(PrefabSerializer::Serialize(prefabPath, r), "Serialize LightProp");
        }
        AssetManager::Sync();

        Scene scene;
        Entity inst = scene.InstantiatePrefab(prefabPath, { 0.0f, 0.0f, 0.0f });
        SU_CHECK(inst && inst.HasComponent<PrefabInstanceComponent>(), "Spawned LightProp");

        SceneTransactionHistory history;
        history.MarkSaved();
        SU_CHECK(!history.IsDirty(), "Initially clean");

        // Simulate 15 coalesced slider scrubs -> must collapse into 1 undo step
        const std::string key = std::to_string(static_cast<u64>(inst.GetUUID())) + "|PointLightComponent|Intensity";
        for (int i = 1; i <= 15; ++i) {
            SU_CHECK(history.BeginEntityTransaction(scene, inst, "Scrub Intensity", key), "Begin scrub step");
            inst.GetComponent<PointLightComponent>().Intensity = 4.0f + static_cast<float>(i);
            SU_CHECK(history.CommitTransaction(scene, nullptr, nullptr, /*allowCoalesce=*/true), "Commit coalesced");
        }
        SU_CHECK(history.GetUndoCount() == 1 && history.IsDirty() &&
                 Near(inst.GetComponent<PointLightComponent>().Intensity, 19.0f),
                 "15 scrubs coalesced into 1 undo step");

        // Prefab Revert & Unpack wrapped as undoable transactions
        SU_CHECK(history.BeginTransaction(scene, "Revert Light"), "Begin revert");
        SU_CHECK(PrefabComposer::RevertProperty(inst, "PointLightComponent", "Intensity"), "RevertProperty");
        SU_CHECK(history.CommitTransaction(scene), "Commit revert");

        SU_CHECK(history.BeginTransaction(scene, "Unpack"), "Begin unpack");
        SU_CHECK(PrefabComposer::UnpackPrefab(inst, true), "Unpack");
        SU_CHECK(history.CommitTransaction(scene), "Commit unpack");
        SU_CHECK(!inst.HasComponent<PrefabInstanceComponent>(), "Unpacked");

        // Undo Unpack -> Undo Revert -> Undo Scrub (clean again!)
        SU_CHECK(history.Undo(scene) && inst.HasComponent<PrefabInstanceComponent>() &&
                 inst.GetComponent<PrefabInstanceComponent>().IsDeltaInstance,
                 "Undo Unpack restores PrefabInstanceComponent and delta tracking");
        SU_CHECK(history.Undo(scene) && Near(inst.GetComponent<PointLightComponent>().Intensity, 19.0f),
                 "Undo Revert restores overridden Intensity = 19.0");
        SU_CHECK(history.Undo(scene) && Near(inst.GetComponent<PointLightComponent>().Intensity, 4.0f) &&
                 !history.IsDirty(),
                 "Undo coalesced scrub restores 4.0 and clears IsDirty matching SavedRevision");

        SU_CHECK(history.Redo(scene) && history.IsDirty(), "Redo restores dirty state");
        return true;
    }

    // 5. Play/Stop Suspension & 128-tx / 64-MiB Budget Eviction
    bool TestSuspensionAndBudgetCaps() {
        using namespace Kite;
        Scene scene;
        Entity e = scene.CreateEntity("Actor");

        SceneTransactionHistory history;
        history.SetLimits(4, 1024 * 1024);

        for (int i = 1; i <= 6; ++i) {
            SU_CHECK(history.BeginEntityTransaction(scene, e, "Move " + std::to_string(i)), "Begin");
            e.GetComponent<TransformComponent>().Translation.x = static_cast<float>(i);
            SU_CHECK(history.CommitTransaction(scene), "Commit");
        }
        SU_CHECK(history.GetUndoCount() == 4, "MaxTransactions = 4 evicted 2 oldest entries");

        // Recording suspended during Play freezes edits and undo/redo
        history.SetRecordingSuspended(true);
        SU_CHECK(!history.BeginEntityTransaction(scene, e, "RuntimeEdit"), "Blocked while suspended");
        SU_CHECK(!history.Undo(scene), "Undo blocked while suspended");
        history.SetRecordingSuspended(false);
        SU_CHECK(history.GetUndoCount() == 4 && history.Undo(scene) &&
                 Near(e.GetComponent<TransformComponent>().Translation.x, 5.0f),
                 "Edit history resumes cleanly after Play/Stop");

        // Tight byte budget evicts down to 1 retained entry
        history.Clear();
        history.SetLimits(128, 32);
        for (int i = 1; i <= 5; ++i) {
            SU_CHECK(history.BeginEntityTransaction(scene, e, "Step " + std::to_string(i)), "Begin byte test");
            e.GetComponent<TransformComponent>().Translation.y = static_cast<float>(i);
            SU_CHECK(history.CommitTransaction(scene), "Commit byte test");
        }
        SU_CHECK(history.GetUndoCount() == 1, "Byte cap evicted older entries down to 1");
        return true;
    }

    // 6. DecalVolumeComponent, ReflectionProbeComponent::StorageMode & Receiver Mask Undo/Redo
    bool TestM24DecalAndProbeUndoRedo() {
        using namespace Kite;
        Scene scene;
        SceneTransactionHistory history;

        Entity actor = scene.CreateEntity("DecalAndProbeHost");
        auto& mesh = actor.AddComponent<MeshInstance3D>();
        mesh.AssetPath = "builtin://cube";
        auto& skel = actor.AddComponent<SkeletalMeshComponent>();
        skel.AssetPath = "chars/actor.kiteasset";
        auto& probe = actor.AddComponent<ReflectionProbeComponent>();
        probe.StorageMode = ReflectionProbeStorageMode::Auto;
        history.MarkSaved();

        // 1. Add DecalVolumeComponent
        SU_CHECK(history.BeginEntityTransaction(scene, actor, "Add DecalVolume"), "Begin add decal");
        auto& dvc = actor.AddComponent<DecalVolumeComponent>();
        dvc.MaterialPath = "assets/materials/blood.kiteasset";
        dvc.Priority = 4;
        dvc.ChannelMask = DecalChannelMask::BaseColor | DecalChannelMask::Normal;
        dvc.Opacity = 0.9f;
        SU_CHECK(history.CommitTransaction(scene), "Commit add decal");
        SU_CHECK(history.IsDirty(), "Dirty after adding decal");

        // 2. Coalesced edit of StorageMode, DecalOpacity, ReceiveDecals & DecalReceiverMask
        SU_CHECK(history.BeginEntityTransaction(scene, actor, "Tweak M24 Fields", "m24_tweak"), "Begin tweak 1");
        actor.GetComponent<ReflectionProbeComponent>().StorageMode = ReflectionProbeStorageMode::Octahedral;
        actor.GetComponent<DecalVolumeComponent>().Opacity = 0.6f;
        actor.GetComponent<MeshInstance3D>().ReceiveDecals = false;
        actor.GetComponent<MeshInstance3D>().DecalReceiverMask = 0x05u;
        actor.GetComponent<SkeletalMeshComponent>().ReceiveDecals = false;
        actor.GetComponent<SkeletalMeshComponent>().DecalReceiverMask = 0x0Au;
        SU_CHECK(history.CommitTransaction(scene, nullptr, nullptr, true), "Commit tweak 1");

        SU_CHECK(history.BeginEntityTransaction(scene, actor, "Tweak M24 Fields", "m24_tweak"), "Begin tweak 2");
        actor.GetComponent<DecalVolumeComponent>().Opacity = 0.25f;
        SU_CHECK(history.CommitTransaction(scene, nullptr, nullptr, true), "Commit tweak 2 coalesced");
        SU_CHECK(history.GetUndoCount() == 2, "Coalesced M24 tweaks must occupy 1 undo step");

        // Undo coalesced tweak
        SU_CHECK(history.Undo(scene), "Undo tweak");
        SU_CHECK(actor.GetComponent<ReflectionProbeComponent>().StorageMode == ReflectionProbeStorageMode::Auto,
                 "Undo restored StorageMode=Auto");
        SU_CHECK(Near(actor.GetComponent<DecalVolumeComponent>().Opacity, 0.9f),
                 "Undo restored DecalVolumeComponent Opacity=0.9");
        SU_CHECK(actor.GetComponent<MeshInstance3D>().ReceiveDecals &&
                 actor.GetComponent<MeshInstance3D>().DecalReceiverMask == 0xFFFFFFFFu,
                 "Undo restored MeshInstance3D decal receiver fields");
        SU_CHECK(actor.GetComponent<SkeletalMeshComponent>().ReceiveDecals &&
                 actor.GetComponent<SkeletalMeshComponent>().DecalReceiverMask == 0xFFFFFFFFu,
                 "Undo restored SkeletalMeshComponent decal receiver fields");

        // Undo Add DecalVolume -> back to SavedRevision (clean!)
        SU_CHECK(history.Undo(scene) && !actor.HasComponent<DecalVolumeComponent>() && !history.IsDirty(),
                 "Undo Add DecalVolume removed component and cleared IsDirty");

        // Redo both steps cleanly
        SU_CHECK(history.Redo(scene) && actor.HasComponent<DecalVolumeComponent>() &&
                 actor.GetComponent<DecalVolumeComponent>().MaterialPath == "assets/materials/blood.kiteasset",
                 "Redo Add DecalVolume restored component");
        SU_CHECK(history.Redo(scene) &&
                 actor.GetComponent<ReflectionProbeComponent>().StorageMode == ReflectionProbeStorageMode::Octahedral &&
                 Near(actor.GetComponent<DecalVolumeComponent>().Opacity, 0.25f) &&
                 !actor.GetComponent<MeshInstance3D>().ReceiveDecals &&
                 actor.GetComponent<MeshInstance3D>().DecalReceiverMask == 0x05u &&
                 !actor.GetComponent<SkeletalMeshComponent>().ReceiveDecals &&
                 actor.GetComponent<SkeletalMeshComponent>().DecalReceiverMask == 0x0Au,
                 "Redo restored coalesced M24 state");
        return true;
    }

} // namespace

int main() {
    Kite::Log::Init();
    Kite::JobSystem::Init();
    Kite::PhysicsEngine::Init();

    bool ok = true;
    ok &= TestZeroDiskIOOnCanvasCaptureAndUndo();
    ok &= TestHierarchySiblingOrderAndExactUUIDs();
    ok &= TestJoltEditorPhysicsSync();
    ok &= TestCoalescingDirtyRevisionAndPrefabOpsUndo();
    ok &= TestSuspensionAndBudgetCaps();
    ok &= TestM24DecalAndProbeUndoRedo();

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();

    if (!ok) {
        std::cerr << "SceneUndoUnitTests FAILED\n";
        return 1;
    }
    std::cout << "SceneUndoUnitTests PASSED\n";
    return 0;
}
