#include "AnimationTestHarness.hpp"
#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/AnimationResources.hpp>
#include <Axle/AnimationSceneBinding.hpp>
#include <Axle/PrefabSerializer.hpp>
#include <Axle/ProjectCooker.hpp>
#include <Axle/AssetDSL.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/AssetMetadataSerializer.hpp>
#include <Axle/AssetTypes.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Package.hpp>
#include <Axle/Scene.hpp>
#include <Axle/SceneSerializer.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <Axle/AnimationComponents.hpp>

namespace {

    struct Batch2Scratch {
        std::filesystem::path OldAssetRoot;
        std::filesystem::path Root;
        std::filesystem::path Assets;
        bool Mounted = false;

        Batch2Scratch() {
            OldAssetRoot = Axle::FileSystem::GetAssetDirectory();
            const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
            Root = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path()) /
                   ("axle_batch2_test_" + std::to_string(tick));
            Assets = Root / "assets";
            std::filesystem::create_directories(Assets);
            Axle::FileSystem::SetAssetDirectory(Assets);
            Axle::AssetManager::Init(Assets);
        }

        ~Batch2Scratch() {
            if (Mounted) Axle::FileSystem::UnmountPackage();
            Axle::AssetManager::Shutdown();
            if (!OldAssetRoot.empty()) {
                Axle::FileSystem::SetAssetDirectory(OldAssetRoot);
                Axle::AssetManager::Init(OldAssetRoot);
            }
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    bool TestRetargetProfileTypeAndRefRewriting() {
        using namespace Axle;
        Batch2Scratch scratch;

        const auto rigPath = scratch.Assets / "characters" / "hero_rig.axleasset";
        const auto meshPath = scratch.Assets / "characters" / "hero_mesh.axleasset";
        const auto binPath = scratch.Assets / "characters" / "hero_mesh.axlebin";
        const auto matPath = scratch.Assets / "materials" / "armor.axleasset";
        const auto clipPath = scratch.Assets / "clips" / "walk.axleasset";
        const auto ctrlPath = scratch.Assets / "controllers" / "hero_ctrl.axleasset";
        const auto retargetPath = scratch.Assets / "retarget" / "mixamo_to_hero.axleasset";
        const auto scenePath = scratch.Assets / "scenes" / "level.axlescene";

        std::filesystem::create_directories(matPath.parent_path());
        std::filesystem::create_directories(retargetPath.parent_path());
        std::filesystem::create_directories(scenePath.parent_path());

        ANIMATION_CHECK(FileSystem::WriteTextFileAtomically(
            matPath, "Material {\n    name: \"Armor\"\n    roughness: 0.4\n}\n"), "Write default material asset");
        ANIMATION_CHECK(AssetManager::GetOrCreateMetadata(matPath).Handle != 0, "Identify material asset");

        ANIMATION_CHECK(FileSystem::WriteTextFileAtomically(
            retargetPath,
            "AnimationRetargetProfile {\n    name: \"MixamoToHero\"\n    sourceRigRef: \"characters/src.axleasset\"\n    targetRigRef: \"characters/hero_rig.axleasset\"\n}\n"),
            "Write AnimationRetargetProfile asset");
        ANIMATION_CHECK(GetAssetTypeFromPath(retargetPath) == AssetType::AnimationRetargetProfile,
                        "PeekAssetKind identifies AnimationRetargetProfile inside .axleasset");
        const auto retargetMeta = AssetManager::GetOrCreateMetadata(retargetPath);
        ANIMATION_CHECK(retargetMeta.Handle != 0 && AssetManager::GetAssetType(retargetMeta.Handle) == AssetType::AnimationRetargetProfile,
                        "AssetManager registers AnimationRetargetProfile with embedded AF-01 identity");

        SkeletonDefinition skelDef;
        skelDef.Id = "skel-hero"; skelDef.Name = "HeroRig";
        Bone root; root.Name = "Root"; root.ParentID = -1;
        skelDef.Bones = { root };
        skelDef.CompatibilitySignature = SkeletonDefinition::ComputeSignature(skelDef.Bones);
        ANIMATION_CHECK(AnimationAssetCodec::SaveSkeleton(rigPath.string(), skelDef), "Save hero rig");
        const auto rigUUID = AssetManager::GetOrCreateMetadata(rigPath).Handle;
        ANIMATION_CHECK(rigUUID != 0, "Hero rig UUID assigned");

        SkeletalMeshData geoData;
        geoData.Name = "HeroGeo";
        geoData.Vertices.resize(3);
        geoData.Vertices[1].Position.x = 1.0f;
        geoData.Vertices[2].Position.y = 1.0f;
        for (auto& v : geoData.Vertices) { v.JointIndices[0] = 0u; v.JointWeights[0] = 1.0f; }
        geoData.Indices = { 0u, 1u, 2u };
        geoData.MaterialSlots = { { "slot_armor", "Armor", "materials/armor.axleasset" } };
        geoData.Submeshes = { { 0u, 3u, 0u } };
        ANIMATION_CHECK(AnimationAssetCodec::BakeSkeletalMeshGeometry(binPath.string(), geoData, skelDef.CompatibilitySignature),
                        "Bake v3 binary geometry");

        SkeletalMeshDefinition meshDef;
        meshDef.Id = "mesh-hero"; meshDef.Name = "HeroMesh";
        meshDef.SkeletonRef = "hero_rig.axleasset"; // owner-relative!
        meshDef.GeometryRef = "hero_mesh.axlebin"; // owner-relative!
        meshDef.SourceImportPath = "raw/hero.fbx";
        meshDef.MaterialSlots = geoData.MaterialSlots;
        ANIMATION_CHECK(AnimationAssetCodec::SaveSkeletalMesh(meshPath.string(), meshDef), "Save hero mesh");

        AnimationClipDefinition clipDef;
        clipDef.Id = "clip-walk"; clipDef.Name = "Walk";
        clipDef.SkeletonRef = "characters/hero_rig.axleasset"; // root-relative!
        clipDef.CompatibilitySignature = skelDef.CompatibilitySignature;
        clipDef.Duration = 1.0f;
        AnimationChannel ch; ch.BoneName = "Root";
        ch.Positions = { { 0.0f, glm::vec3(0.0f) }, { 1.0f, glm::vec3(1.0f, 0.0f, 0.0f) } };
        clipDef.Channels = { ch };
        ANIMATION_CHECK(AnimationAssetCodec::SaveAnimationClip(clipPath.string(), clipDef), "Save clip");

        AnimatorControllerDefinition ctrlDef;
        ctrlDef.Id = "ctrl-hero"; ctrlDef.Name = "HeroCtrl";
        ctrlDef.SkeletonRef = "characters/hero_rig.axleasset";
        ctrlDef.CompatibilitySignature = skelDef.CompatibilitySignature;
        ctrlDef.EntryStateId = "state-walk";
        StateDefinition st; st.Id = "state-walk"; st.Name = "Walk";
        st.NodeType = AnimationNodeType::Clip; st.MotionAssetRef = "clips/walk.axleasset";
        ctrlDef.States = { st };
        ANIMATION_CHECK(AnimationAssetCodec::SaveAnimatorController(ctrlPath.string(), ctrlDef), "Save controller");

        {
            Scene scene;
            auto ent = scene.CreateEntity("Hero");
            auto& smc = ent.AddComponent<SkeletalMeshComponent>();
            smc.AssetPath = "characters/hero_mesh.axleasset";
            smc.SkeletonPath = "characters/hero_rig.axleasset";
            smc.MaterialOverrides["slot_armor"] = "materials/armor.axleasset";
            auto& ac = ent.AddComponent<AnimatorComponent>();
            ac.ControllerPath = "controllers/hero_ctrl.axleasset";
            SceneSerializer ser(&scene);
            ANIMATION_CHECK(ser.Serialize(scenePath), "Serialize scene without inline fallback");
        }

        // 1) Relocate rig across folders and confirm owner-relative and root-relative *Refs rewrite accurately.
        std::string err;
        ANIMATION_CHECK(AssetManager::RelocateAsset("characters/hero_rig.axleasset", "rigs/master_rig.axleasset", &err),
                        "Relocate native skeleton across folders");
        ANIMATION_CHECK(AssetManager::GetAssetUUID("rigs/master_rig.axleasset") == rigUUID, "Relocation preserves skeleton AF-01 UUID");

        SkeletalMeshDefinition reloadedMesh;
        ANIMATION_CHECK(AnimationAssetCodec::LoadSkeletalMesh(meshPath.string(), reloadedMesh, &err), "Load relocated-ref mesh");
        ANIMATION_CHECK(reloadedMesh.SkeletonRef == "../rigs/master_rig.axleasset",
                        "Owner-relative skeletonRef updated across directories");

        AnimationClipDefinition reloadedClip;
        ANIMATION_CHECK(AnimationAssetCodec::LoadAnimationClip(clipPath.string(), reloadedClip, &err), "Load clip after rig move");
        ANIMATION_CHECK(reloadedClip.SkeletonRef == "rigs/master_rig.axleasset", "Root-relative skeletonRef updated");

        // 2) Relocate clip & material and confirm controller motionAssetRef, slot defaultMaterialRef, and scene MaterialOverride rewrite.
        ANIMATION_CHECK(AssetManager::RelocateAsset("clips/walk.axleasset", "clips/locomotion/walk_cycle.axleasset", &err),
                        "Relocate clip into subfolder");
        ANIMATION_CHECK(AssetManager::RelocateAsset("materials/armor.axleasset", "materials/plate_armor.axleasset", &err),
                        "Relocate material");

        AnimatorControllerDefinition reloadedCtrl;
        ANIMATION_CHECK(AnimationAssetCodec::LoadAnimatorController(ctrlPath.string(), reloadedCtrl, &err), "Load controller");
        ANIMATION_CHECK(reloadedCtrl.States[0].MotionAssetRef == "clips/locomotion/walk_cycle.axleasset",
                        "Controller motionAssetRef updated on clip move");
        ANIMATION_CHECK(AnimationAssetCodec::LoadSkeletalMesh(meshPath.string(), reloadedMesh, &err) &&
                        reloadedMesh.MaterialSlots[0].DefaultMaterialRef == "materials/plate_armor.axleasset",
                        "SkeletalMesh defaultMaterialRef updated on material move");

        {
            Scene reopened;
            SceneSerializer deser(&reopened);
            ANIMATION_CHECK(deser.Deserialize(scenePath), "Reopen scene after relocations");
            auto view = reopened.GetRegistry().view<SkeletalMeshComponent, AnimatorComponent>();
            ANIMATION_CHECK(view.size_hint() == 1, "Hero entity reopened");
            const auto id = *view.begin();
            const auto& smc = view.get<SkeletalMeshComponent>(id);
            const auto& ac = view.get<AnimatorComponent>(id);
            ANIMATION_CHECK(smc.Mesh != nullptr && ac.AnimatorInstance != nullptr, "Relocated runtime graph resolves completely");
            ANIMATION_CHECK(smc.SkeletonPath == "rigs/master_rig.axleasset", "Scene SkeletonPath relinked");
            ANIMATION_CHECK(smc.MaterialOverrides.at("slot_armor") == "materials/plate_armor.axleasset",
                            "Scene MaterialOverride relinked");
        }

        // 3) Relocate owning mesh across folders and verify owner-relative geometryRef & skeletonRef rebase cleanly.
        ANIMATION_CHECK(AssetManager::RelocateAsset("characters/hero_mesh.axleasset", "actors/hero_mesh.axleasset", &err),
                        "Move mesh into another folder");
        const auto movedMeshPath = scratch.Assets / "actors" / "hero_mesh.axleasset";
        ANIMATION_CHECK(AnimationAssetCodec::LoadSkeletalMesh(movedMeshPath.string(), reloadedMesh, &err), "Load moved mesh");
        ANIMATION_CHECK(reloadedMesh.GeometryRef == "../characters/hero_mesh.axlebin",
                        "Owner-relative geometryRef rebased when owner asset moved folder");
        return true;
    }

    bool TestCookerExclusionsAndOptInFallbacksAndSharing() {
        using namespace Axle;
        Batch2Scratch scratch;

        const auto rigPath = scratch.Assets / "rig.axleasset";
        const auto meshPath = scratch.Assets / "mesh.axleasset";
        const auto binPath = scratch.Assets / "mesh.axlebin";
        const auto clipPath = scratch.Assets / "clip.axleasset";
        const auto ctrlPath = scratch.Assets / "ctrl.axleasset";
        const auto retargetPath = scratch.Assets / "authoring.axleasset";
        const auto matPath = scratch.Assets / "armor.axleasset";

        ANIMATION_CHECK(FileSystem::WriteTextFileAtomically(matPath, "Material {\n    name: \"Armor\"\n    roughness: 0.5\n}\n"),
                        "Write material");
        ANIMATION_CHECK(FileSystem::WriteTextFileAtomically(
            retargetPath, "AnimationRetargetProfile {\n    name: \"EditorOnlyProfile\"\n}\n"),
            "Write authoring retarget profile");

        // Place raw source files that must NEVER enter a shipping .axlepak.
        for (const char* rawName : { "source.fbx", "character.gltf", "binary.glb", "prop.obj", "wip.blend" }) {
            ANIMATION_CHECK(FileSystem::WriteTextFileAtomically(scratch.Assets / rawName, "raw authoring content"),
                            "Write raw source file");
        }

        SkeletonDefinition skel;
        skel.Id = "r1"; skel.Name = "Rig";
        Bone b; b.Name = "Root"; b.ParentID = -1;
        skel.Bones = { b };
        skel.CompatibilitySignature = SkeletonDefinition::ComputeSignature(skel.Bones);
        ANIMATION_CHECK(AnimationAssetCodec::SaveSkeleton(rigPath.string(), skel), "Save rig");

        SkeletalMeshData geo;
        geo.Name = "Geo"; geo.Vertices.resize(3);
        geo.Vertices[1].Position.x = 1.0f; geo.Vertices[2].Position.y = 1.0f;
        for (auto& v : geo.Vertices) { v.JointIndices[0] = 0u; v.JointWeights[0] = 1.0f; }
        geo.Indices = { 0u, 1u, 2u };
        geo.MaterialSlots = { { "slot_body", "Body", "armor.axleasset" } };
        geo.Submeshes = { { 0u, 3u, 0u } };
        ANIMATION_CHECK(AnimationAssetCodec::BakeSkeletalMeshGeometry(binPath.string(), geo, skel.CompatibilitySignature),
                        "Bake v3 geometry");

        SkeletalMeshDefinition meshDef;
        meshDef.Id = "m1"; meshDef.Name = "Mesh";
        meshDef.SkeletonRef = "rig.axleasset";
        meshDef.GeometryRef = "mesh.axlebin";
        meshDef.MaterialSlots = geo.MaterialSlots;
        ANIMATION_CHECK(AnimationAssetCodec::SaveSkeletalMesh(meshPath.string(), meshDef), "Save mesh");

        AnimationClipDefinition clipDef;
        clipDef.Id = "cl1"; clipDef.Name = "Walk";
        clipDef.SkeletonRef = "rig.axleasset";
        clipDef.CompatibilitySignature = skel.CompatibilitySignature;
        clipDef.Duration = 1.0f;
        AnimationChannel ch; ch.BoneName = "Root";
        ch.Positions = { { 0.0f, glm::vec3(0.0f) }, { 1.0f, glm::vec3(2.0f, 0.0f, 0.0f) } };
        clipDef.Channels = { ch };
        ANIMATION_CHECK(AnimationAssetCodec::SaveAnimationClip(clipPath.string(), clipDef), "Save clip");

        AnimatorControllerDefinition ctrlDef;
        ctrlDef.Id = "ct1"; ctrlDef.Name = "Ctrl";
        ctrlDef.SkeletonRef = "rig.axleasset";
        ctrlDef.CompatibilitySignature = skel.CompatibilitySignature;
        ctrlDef.EntryStateId = "st1";
        ctrlDef.States = { { "st1", "Walk", AnimationNodeType::Clip, "clip.axleasset" } };
        ANIMATION_CHECK(AnimationAssetCodec::SaveAnimatorController(ctrlPath.string(), ctrlDef), "Save controller");

        // 1) Opt-in inline fallback test: default save must NOT emit hex fallback blobs!
        const auto scenePath = scratch.Assets / "DefaultNoFallback.axlescene";
        const auto asmPath = scratch.Assets / "Hero.axleasset";
        {
            Scene scene;
            auto ent = scene.CreateEntity("ActorA");
            auto& smc = ent.AddComponent<SkeletalMeshComponent>();
            smc.AssetPath = "mesh.axleasset";
            smc.MaterialOverrides["slot_body"] = "armor.axleasset";
            auto& ac = ent.AddComponent<AnimatorComponent>();
            ac.ControllerPath = "ctrl.axleasset";
            ANIMATION_CHECK(ResolveAnimationBinding(&smc, &ac, scenePath.string()), "Bind external assets cleanly");

            std::vector<AnimationDependencyEdge> deps;
            EnumerateEntityAnimationDependencies(&smc, &ac, deps);
            ANIMATION_CHECK(deps.size() == 3 && deps[0].RequiredForRuntime && deps[1].RequiredForRuntime && deps[2].RequiredForRuntime,
                            "Entity dependency enumeration marks mesh, slot override and controller runtime-required when not inline-opted-in");

            SceneSerializer ser(&scene);
            ANIMATION_CHECK(ser.Serialize(scenePath), "Save scene with EmbedInlineFallback=false");
            const std::string sceneText = FileSystem::ReadTextFile(scenePath);
            ANIMATION_CHECK(sceneText.find("RigFallbackData:") == std::string::npos &&
                            sceneText.find("InlineFallbackData:") == std::string::npos,
                            "Default save omits RigFallbackData and InlineFallbackData hex blobs");
            ANIMATION_CHECK(sceneText.find("MaterialOverride: slot_body armor.axleasset") != std::string::npos,
                            "Default save persists MaterialOverrides");

            ANIMATION_CHECK(PrefabSerializer::Serialize(asmPath, ent), "Save prefab with EmbedInlineFallback=false");
            const std::string asmText = FileSystem::ReadTextFile(asmPath);
            ANIMATION_CHECK(asmText.find("RigFallbackData:") == std::string::npos &&
                            asmText.find("InlineFallbackData:") == std::string::npos,
                            "Assembly save omits inline fallback blobs unless opted in");

            // Shared immutable resources + independent actor clocks across duplicated entities
            auto entB = scene.DuplicateEntity(ent);
            ANIMATION_CHECK(bool(entB), "Duplicate animated actor");
            const auto& smcB = entB.GetComponent<SkeletalMeshComponent>();
            auto& acB = entB.GetComponent<AnimatorComponent>();
            ANIMATION_CHECK(smc.Mesh.get() == smcB.Mesh.get() &&
                            smc.Mesh->GetSkeleton().get() == smcB.Mesh->GetSkeleton().get(),
                            "Duplicated actor shares immutable SkeletalMesh and Skeleton");
            ac.AnimatorInstance->Update(0.5f);
            ANIMATION_CHECK(AnimationTests::Near(ac.AnimatorInstance->GetCurrentPose().Transforms[0].Translation.x, 1.0f) &&
                            AnimationTests::Near(acB.AnimatorInstance->GetCurrentPose().Transforms[0].Translation.x, 0.0f),
                            "Shared/duplicated actors maintain isolated animator clocks");

            // Negative slot override validation
            SkeletalMeshComponent badOverride = smc;
            badOverride.MaterialOverrides["nonexistent_slot"] = "armor.axleasset";
            ANIMATION_CHECK(!ResolveAnimationBinding(&badOverride, nullptr, scenePath.string()) &&
                            !badOverride.BindingDiagnostic.empty(),
                            "Unknown MaterialSlot override fails with diagnostic");
        }

        // 2) AssetCooker exclusions (raw sources & retarget profile excluded, runtime closure works from .axlepak)
        CookSettings cookSettings;
        cookSettings.AssetDirectory = scratch.Assets;
        cookSettings.OutputDirectory = scratch.Root / "Export";
        cookSettings.BakeMeshesToBinary = false;
        cookSettings.IncludeShaders = false;
        cookSettings.CopyExecutables = false;
        const auto cookResult = ProjectCooker::CookProject(cookSettings);
        ANIMATION_CHECK(cookResult.Success, "AssetCooker packages project");

        Package pkg;
        ANIMATION_CHECK(pkg.Open(cookResult.PackagePath), "Open cooked .axlepak");
        for (const char* excluded : { "source.fbx", "character.gltf", "binary.glb", "prop.obj", "wip.blend", "authoring.axleasset" }) {
            ANIMATION_CHECK(!pkg.HasEntry(excluded), "Raw authoring source / retarget profile excluded from runtime package");
        }
        for (const char* included : { "rig.axleasset", "mesh.axleasset", "mesh.axlebin", "clip.axleasset", "ctrl.axleasset", "DefaultNoFallback.axlescene" }) {
            ANIMATION_CHECK(pkg.HasEntry(included), "Required runtime animation artifact present in package");
        }
        pkg.Close();

        // Mount package on empty filesystem root and resolve Scene + Assembly cleanly without loose files
        AssetManager::Shutdown();
        const auto emptyRoot = scratch.Root / "empty_disk";
        std::filesystem::create_directories(emptyRoot);
        FileSystem::SetAssetDirectory(emptyRoot);
        ANIMATION_CHECK(FileSystem::MountPackage(cookResult.PackagePath), "Mount cooked .axlepak");
        scratch.Mounted = true;
        {
            Scene pkgScene;
            SceneSerializer pkgSer(&pkgScene);
            ANIMATION_CHECK(pkgSer.Deserialize(FileSystem::ResolveAssetPath("DefaultNoFallback.axlescene")),
                            "Deserialize packaged scene without loose assets");
            auto view = pkgScene.GetRegistry().view<SkeletalMeshComponent, AnimatorComponent>();
            ANIMATION_CHECK(view.size_hint() == 1, "Packaged entity spawns");
            const auto id = *view.begin();
            ANIMATION_CHECK(view.get<SkeletalMeshComponent>(id).Mesh != nullptr &&
                            view.get<SkeletalMeshComponent>(id).MaterialOverrides.at("slot_body") == "armor.axleasset" &&
                            view.get<AnimatorComponent>(id).AnimatorInstance != nullptr,
                            "Packaged actor resolves mesh, slot override, and animator solely from VFS");
        }
        FileSystem::UnmountPackage();
        scratch.Mounted = false;

        // 3) Negative failure paths without silent hex recovery
        FileSystem::SetAssetDirectory(scratch.Assets);
        AssetManager::Init(scratch.Assets);
        std::filesystem::remove(ctrlPath);
        {
            SkeletalMeshComponent smcMissingCtrl; smcMissingCtrl.AssetPath = "mesh.axleasset";
            AnimatorComponent acMissingCtrl; acMissingCtrl.ControllerPath = "ctrl.axleasset";
            ANIMATION_CHECK(!ResolveAnimationBinding(&smcMissingCtrl, &acMissingCtrl, scenePath.string()),
                            "Missing controller without inline fallback reports failure");
            ANIMATION_CHECK(smcMissingCtrl.Mesh != nullptr && acMissingCtrl.AnimatorInstance == nullptr &&
                            acMissingCtrl.BindingDiagnostic.find("ctrl.axleasset") != std::string::npos,
                            "Valid mesh stays available in bind pose while controller diagnostic names missing reference");
        }

        std::filesystem::remove(meshPath);
        {
            SkeletalMeshComponent smcMissingMesh; smcMissingMesh.AssetPath = "mesh.axleasset";
            ANIMATION_CHECK(!ResolveAnimationBinding(&smcMissingMesh, nullptr, scenePath.string()),
                            "Missing required mesh without inline fallback fails explicitly");
            ANIMATION_CHECK(smcMissingMesh.Mesh == nullptr &&
                            smcMissingMesh.BindingDiagnostic.find("mesh.axleasset") != std::string::npos,
                            "Missing mesh preserves AssetPath and reports diagnostic");
        }
        return true;
    }

}

bool RunAnimationBatch2Tests() {
    if (!TestRetargetProfileTypeAndRefRewriting()) return false;
    if (!TestCookerExclusionsAndOptInFallbacksAndSharing()) return false;
    return true;
}
