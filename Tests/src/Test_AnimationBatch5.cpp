#include "AnimationTestHarness.hpp"

#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/AnimationDefinition.hpp>
#include <Axle/AnimationDocumentCommon.hpp>
#include <Axle/AnimationResources.hpp>
#include <Axle/AnimationRetargeter.hpp>
#include <Axle/ProjectCooker.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/AssetMetadataSerializer.hpp>
#include <Axle/AssetTypes.hpp>
#include <Axle/Components.hpp>
#include <Axle/AnimationComponents.hpp>
#include <Axle/Entity.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/Package.hpp>
#include <Axle/PhysicsScene.hpp>
#include <Axle/RetargetEditorDocument.hpp>
#include <Axle/Scene.hpp>
#include <Axle/SceneSerializer.hpp>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <variant>
#include <variant>
#include <vector>

namespace {

    struct Batch5Scratch {
        std::filesystem::path Root;
        std::filesystem::path Assets;
        std::filesystem::path OriginalAssetDir;
        bool Mounted = false;

        Batch5Scratch() {
            const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
            Root = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path()) /
                   ("axle_batch5_" + std::to_string(tick));
            Assets = Root / "assets";
            std::filesystem::create_directories(Assets);
            OriginalAssetDir = Axle::FileSystem::GetAssetDirectory();
        }

        ~Batch5Scratch() {
            if (Mounted) {
                Axle::FileSystem::UnmountPackage();
                Mounted = false;
            }
            Axle::AssetManager::Shutdown();
            if (!OriginalAssetDir.empty()) {
                Axle::FileSystem::SetAssetDirectory(OriginalAssetDir);
                Axle::AssetManager::Init(OriginalAssetDir);
            }
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    struct Batch5JobGuard {
        bool DidInit = false;
        Batch5JobGuard() {
            if (!Axle::JobSystem::IsInitialized()) {
                Axle::JobSystem::Init(2);
                DidInit = true;
            }
        }
        ~Batch5JobGuard() {
            if (DidInit) {
                Axle::JobSystem::Shutdown();
            }
        }
    };

    Axle::Bone MakeRigBone(int id, const char* name, int parent, const glm::vec3& pos, const glm::quat& rot) {
        Axle::Bone b;
        b.ID = id;
        b.Name = name;
        b.ParentID = parent;
        b.HasExplicitBindTRS = true;
        b.BindTranslation = pos;
        b.BindRotation = glm::normalize(rot);
        b.BindScale = glm::vec3(1.0f);
        b.LocalTransform = glm::translate(glm::mat4(1.0f), pos) * glm::mat4_cast(b.BindRotation);
        return b;
    }

    Axle::SkeletonDefinition BuildSourceRigDef() {
        Axle::SkeletonDefinition def;
        def.Id = "b5-skel-src";
        def.Name = "SourceMannequin";
        def.Bones = {
            MakeRigBone(0, "Root",    -1, glm::vec3(0.0f, 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)),
            MakeRigBone(1, "Pelvis",   0, glm::vec3(0.0f, 1.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)),
            MakeRigBone(2, "Spine",    1, glm::vec3(0.0f, 0.5f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)),
            MakeRigBone(3, "SrcArmL",  2, glm::vec3(-0.2f, 0.4f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f))
        };
        def.CompatibilitySignature = Axle::SkeletonDefinition::ComputeSignature(def.Bones);
        return def;
    }

    Axle::SkeletonDefinition BuildTargetRigDef() {
        Axle::SkeletonDefinition def;
        def.Id = "b5-skel-tgt";
        def.Name = "TargetGolem";
        def.Bones = {
            MakeRigBone(0, "TgtRoot",   -1, glm::vec3(0.0f, 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)),
            MakeRigBone(1, "TgtPelvis",  0, glm::vec3(0.0f, 1.5f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)),
            MakeRigBone(2, "TgtSpine",   1, glm::vec3(0.0f, 0.7f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)),
            MakeRigBone(3, "TgtArmL",    2, glm::vec3(-0.35f, 0.6f, 0.0f), glm::angleAxis(glm::radians(-25.0f), glm::vec3(0.0f, 0.0f, 1.0f))),
            MakeRigBone(4, "HandAttach", 3, glm::vec3(0.0f, -0.55f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f))
        };
        def.CompatibilitySignature = Axle::SkeletonDefinition::ComputeSignature(def.Bones);
        return def;
    }

    Axle::AnimationClipDefinition BuildSourceActionClip(const Axle::SkeletonDefinition& srcRig) {
        Axle::AnimationClipDefinition c;
        c.Id = "b5-clip-src";
        c.Name = "PowerStrike";
        c.SkeletonRef = "Source_Rig.axleasset";
        c.CompatibilitySignature = srcRig.CompatibilitySignature;
        c.Duration = 1.0f;
        c.FrameRate = 30.0f;
        c.SyncMarkers = { { "sm-strike", "Impact", 0.5f } };
        c.Events = { { "ev-strike", "StrikeHit", 0.5f, "heavy", 2.0f, 42, "SrcArmL" } };
        c.RootMotion.Mode = Axle::RootMotionMode::RootBone;
        c.RootMotion.ExtractTranslationZ = true;

        Axle::AnimationChannel rootCh;
        rootCh.BoneName = "Root";
        rootCh.Positions = { { 0.0f, glm::vec3(0.0f) }, { 1.0f, glm::vec3(0.0f, 0.0f, 1.0f) } };
        c.Channels.push_back(rootCh);

        Axle::AnimationChannel armCh;
        armCh.BoneName = "SrcArmL";
        armCh.Rotations = {
            { 0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) },
            { 1.0f, glm::angleAxis(glm::radians(60.0f), glm::vec3(0.0f, 0.0f, 1.0f)) }
        };
        c.Channels.push_back(armCh);
        return c;
    }

    bool TestProfileCodecDiscoveryAndAssetManagerRefRelink() {
        using namespace Axle;
        Batch5Scratch scratch;
        FileSystem::SetAssetDirectory(scratch.Assets);
        AssetManager::Init(scratch.Assets);

        const SkeletonDefinition srcRig = BuildSourceRigDef();
        const SkeletonDefinition tgtRig = BuildTargetRigDef();
        const AnimationClipDefinition srcClip = BuildSourceActionClip(srcRig);

        const auto srcRigPath = scratch.Assets / "Source_Rig.axleasset";
        const auto tgtRigPath = scratch.Assets / "Target_Rig.axleasset";
        const auto srcClipPath = scratch.Assets / "PowerStrike.axleasset";
        const auto profilePath = scratch.Assets / "SrcToGolem.axleasset";
        const auto bakedPath = scratch.Assets / "GolemStrike.axleasset";

        ANIMATION_CHECK(AnimationAssetCodec::SaveSkeleton(srcRigPath.string(), srcRig) &&
                        AnimationAssetCodec::SaveSkeleton(tgtRigPath.string(), tgtRig) &&
                        AnimationAssetCodec::SaveAnimationClip(srcClipPath.string(), srcClip),
                        "Saved source/target skeletons and source clip");

        AnimationRetargetProfileDefinition prof;
        prof.Id = "b5-prof";
        prof.Name = "SrcToGolem";
        prof.SourceSkeletonRef = "Source_Rig.axleasset";
        prof.SourceRigSignature = srcRig.CompatibilitySignature;
        prof.TargetSkeletonRef = "Target_Rig.axleasset";
        prof.TargetRigSignature = tgtRig.CompatibilitySignature;
        prof.SourceRootBoneName = "Root";
        prof.TargetRootBoneName = "TgtRoot";
        prof.RootTranslationPolicy = RetargetRootTranslationPolicy::TransferProportional;
        prof.JointMappings = {
            { "m0", "Root",    "", "TgtRoot",   "", RetargetChainRole::Root,    true },
            { "m1", "Pelvis",  "", "TgtPelvis", "", RetargetChainRole::Spine,   true },
            { "m2", "Spine",   "", "TgtSpine",  "", RetargetChainRole::Spine,   true },
            { "m3", "SrcArmL", "", "TgtArmL",   "", RetargetChainRole::ArmLeft, true }
        };

        ANIMATION_CHECK(AnimationAssetCodec::SaveRetargetProfile(profilePath.string(), prof), "Save AnimationRetargetProfile .axleasset");
        ANIMATION_CHECK(GetAssetTypeFromPath(profilePath) == AssetType::AnimationRetargetProfile,
                        "GetAssetTypeFromPath classifies RetargetProfile by AssetKind");
        ANIMATION_CHECK(AssetMetadataSerializer::IsNativeAsset(profilePath) &&
                        !AssetMetadataSerializer::IsNativeAsset("foo.retargetprofile"),
                        "AssetMetadataSerializer accepts .axleasset and rejects removed legacy .retargetprofile");

        AnimationRetargetProfileDefinition reloadedProf;
        std::string err;
        ANIMATION_CHECK(AnimationAssetCodec::LoadRetargetProfile(profilePath.string(), reloadedProf, &err), "Reload RetargetProfile");
        ANIMATION_CHECK(reloadedProf == prof, "RetargetProfile lossless AssetDSL round-trip");

        // Publish initial baked target clip with provenance refs
        RetargetBakeOptions opts;
        opts.OutputClipName = "GolemStrike";
        opts.SourceClipRef = "PowerStrike.axleasset";
        opts.SourceSkeletonRef = "Source_Rig.axleasset";
        opts.TargetSkeletonRef = "Target_Rig.axleasset";
        opts.RetargetProfileRef = "SrcToGolem.axleasset";
        const auto publishRes = AnimationRetargeter::BakeAndPublishToFile(bakedPath.string(), srcClip, srcRig, tgtRig, prof, opts);
        ANIMATION_CHECK(publishRes.Success, "Baked and published initial GolemStrike clip");

        // AssetManager scan & RelocateAsset rewrites *Ref inside BOTH RetargetProfile and BakedClip provenance!
        AssetManager::Sync();
        const auto* profMeta = AssetManager::GetMetadata("SrcToGolem.axleasset");
        ANIMATION_CHECK(profMeta != nullptr && profMeta->Type == AssetType::AnimationRetargetProfile && profMeta->Handle != 0,
                        "AssetManager indexed RetargetProfile with AF-01 UUID");

        std::filesystem::create_directories(scratch.Assets / "Rigs");
        std::string relocErr;
        ANIMATION_CHECK(AssetManager::RelocateAsset("Source_Rig.axleasset", "Rigs/Source_Rig_Moved.axleasset", &relocErr),
                        "AssetManager relocated Source_Rig.axleasset");

        AnimationRetargetProfileDefinition profAfterMove;
        AnimationClipDefinition bakedAfterMove;
        ANIMATION_CHECK(AnimationAssetCodec::LoadRetargetProfile(profilePath.string(), profAfterMove) &&
                        AnimationAssetCodec::LoadAnimationClip(bakedPath.string(), bakedAfterMove),
                        "Reloaded profile & baked clip after rig move");
        ANIMATION_CHECK(profAfterMove.SourceSkeletonRef == "Rigs/Source_Rig_Moved.axleasset" &&
                        bakedAfterMove.RetargetProvenance.has_value() &&
                        bakedAfterMove.RetargetProvenance->SourceSkeletonRef == "Rigs/Source_Rig_Moved.axleasset",
                        "AssetManager MoveAsset rewrote sourceSkeletonRef in both RetargetProfile and baked clip RetargetProvenance");

        return true;
    }

    bool TestRetargetDocumentLifecyclePreviewAndAtomicRebake() {
        using namespace Axle;
        Batch5Scratch scratch;
        FileSystem::SetAssetDirectory(scratch.Assets);

        const SkeletonDefinition srcRig = BuildSourceRigDef();
        const SkeletonDefinition tgtRig = BuildTargetRigDef();
        const AnimationClipDefinition srcClip = BuildSourceActionClip(srcRig);
        const auto profilePath = scratch.Assets / "Profile.axleasset";
        const auto bakedPath = scratch.Assets / "BakedAction.axleasset";

        RetargetEditorDocument doc;
        ANIMATION_CHECK(doc.Modify("ConfigureProfile", [&](AnimationRetargetProfileDefinition& d) {
            d.Name = "StudioProfile";
            d.SourceSkeletonRef = "Source_Rig.axleasset";
            d.SourceRigSignature = srcRig.CompatibilitySignature;
            d.TargetSkeletonRef = "Target_Rig.axleasset";
            d.TargetRigSignature = tgtRig.CompatibilitySignature;
            d.SourceRootBoneName = "Root";
            d.TargetRootBoneName = "TgtRoot";
            d.RootTranslationPolicy = RetargetRootTranslationPolicy::TransferScaled;
            d.RootTranslationScale = 1.0f;
            d.JointMappings = {
                { "m0", "Root",    "", "TgtRoot",   "", RetargetChainRole::Root,    true },
                { "m1", "Pelvis",  "", "TgtPelvis", "", RetargetChainRole::Spine,   true },
                { "m2", "Spine",   "", "TgtSpine",  "", RetargetChainRole::Spine,   true },
                { "m3", "SrcArmL", "", "TgtArmL",   "", RetargetChainRole::ArmLeft, true }
            };
            return true;
        }), "Configure RetargetEditorDocument profile via undoable transaction");

        ANIMATION_CHECK(doc.IsDirty(), "Document dirty after modification");
        ANIMATION_CHECK(doc.SaveAs(profilePath.string()), "SaveAs RetargetEditorDocument");
        ANIMATION_CHECK(!doc.IsDirty(), "Document clean after SaveAs");

        // Evaluate preview bake succeeds -> sets LastReadyBakedClip
        RetargetBakeOptions opts;
        opts.OutputClipName = "BakedAction";
        opts.SourceClipRef = "PowerStrike.axleasset";
        ANIMATION_CHECK(doc.EvaluatePreviewBake(srcClip, srcRig, tgtRig, opts) && doc.GetLastReadyBakedClip() != nullptr,
                        "Initial EvaluatePreviewBake commits LastReadyBakedClip");
        const AnimationClipDefinition firstReady = *doc.GetLastReadyBakedClip();
        ANIMATION_CHECK(!firstReady.Channels.empty(), "Initial preview bake populated baked channels");

        // Publish to disk -> capture AF-01 UUID and clip Id
        const RetargetBakeResult pub1 = doc.BakeAndPublish(bakedPath.string(), srcClip, srcRig, tgtRig, opts);
        ANIMATION_CHECK(pub1.Success && pub1.TargetClip.RetargetProvenance->Revision == 1,
                        "Initial BakeAndPublish writes Revision 1");
        uint64_t diskUUID1 = 0;
        ANIMATION_CHECK(FileSystem::ReadFileIdentity(bakedPath, diskUUID1) && diskUUID1 != 0,
                        "Published target clip has AF-01 embedded UUID");

        // Invalid candidate edit -> preview bake fails WITHOUT wiping LastReadyBakedClip
        ANIMATION_CHECK(doc.GetLastReadyBakedClip() != nullptr, "LastReadyBakedClip present after initial publish");
        const AnimationClipDefinition readyBeforeFail = *doc.GetLastReadyBakedClip();
        ANIMATION_CHECK(doc.Modify("BreakTargetJoint", [&](AnimationRetargetProfileDefinition& d) {
            d.JointMappings[3].TargetBoneName = "MissingBone";
            return true;
        }), "Modify mapping to invalid bone");
        ANIMATION_CHECK(!doc.EvaluatePreviewBake(srcClip, srcRig, tgtRig, opts) && !doc.GetLastBakeErrors().empty(),
                        "Invalid mapping causes EvaluatePreviewBake failure");
        ANIMATION_CHECK(doc.GetLastReadyBakedClip() != nullptr && *doc.GetLastReadyBakedClip() == readyBeforeFail,
                        "Failed candidate retains LastReadyBakedClip unchanged");

        // Undo restores valid mapping; change RootTranslationScale and rebake atomically
        ANIMATION_CHECK(doc.Undo(), "Undo invalid mapping edit");
        ANIMATION_CHECK(doc.Modify("ScaleRoot2x", [&](AnimationRetargetProfileDefinition& d) {
            d.RootTranslationScale = 2.0f;
            return true;
        }), "Scale root translation 2x");

        const RetargetBakeResult pub2 = doc.BakeAndPublish(bakedPath.string(), srcClip, srcRig, tgtRig, opts);
        ANIMATION_CHECK(pub2.Success, "Rebake succeeds");
        uint64_t diskUUID2 = 0;
        ANIMATION_CHECK(FileSystem::ReadFileIdentity(bakedPath, diskUUID2) && diskUUID2 == diskUUID1,
                        "Rebake preserves file AF-01 UUID");
        ANIMATION_CHECK(pub2.TargetClip.Id == pub1.TargetClip.Id &&
                        pub2.TargetClip.RetargetProvenance->Revision == 2,
                        "Rebake preserves output clip ID and increments provenance revision");

        // Failed publish onto disk preserves Revision 2 intact on disk
        auto badClip = srcClip;
        badClip.Events[0].JointRef = "UnmappedHand";
        const RetargetBakeResult failedPub = doc.BakeAndPublish(bakedPath.string(), badClip, srcRig, tgtRig, opts);
        ANIMATION_CHECK(!failedPub.Success, "Invalid rebake fails safely");
        AnimationClipDefinition stillOnDisk;
        ANIMATION_CHECK(AnimationAssetCodec::LoadAnimationClip(bakedPath.string(), stillOnDisk) &&
                        stillOnDisk.RetargetProvenance->Revision == 2 &&
                        stillOnDisk.Id == pub2.TargetClip.Id,
                        "Failed publish leaves prior ready Revision 2 clip on disk intact");

        return true;
    }

    bool TestDependenciesAndDetachedSourceFreePackagedPlayback() {
        using namespace Axle;
        Batch5Scratch scratch;
        Batch5JobGuard jobs;
        FileSystem::SetAssetDirectory(scratch.Assets);
        AssetManager::Init(scratch.Assets);

        const SkeletonDefinition srcRig = BuildSourceRigDef();
        const SkeletonDefinition tgtRig = BuildTargetRigDef();
        const AnimationClipDefinition srcClip = BuildSourceActionClip(srcRig);

        const auto srcRigPath = scratch.Assets / "Source_Rig.axleasset";
        const auto tgtRigPath = scratch.Assets / "Target_Rig.axleasset";
        const auto tgtMeshPath = scratch.Assets / "Target_Mesh.axleasset";
        const auto tgtBinPath = scratch.Assets / "Target_Mesh.axlebin";
        const auto srcClipPath = scratch.Assets / "Source_Action.axleasset";
        const auto profPath = scratch.Assets / "HeroToGolem.axleasset";
        const auto bakedClipPath = scratch.Assets / "Target_Action.axleasset";
        const auto ctrlPath = scratch.Assets / "GolemController.axleasset";
        const auto scenePath = scratch.Assets / "RetargetShowcase.axlescene";
        const auto rawFbxStub = scratch.Assets / "mocap_source.fbx";

        AnimationRetargetProfileDefinition prof;
        prof.Id = "b5-det-prof";
        prof.Name = "DetachedProf";
        prof.SourceSkeletonRef = "Source_Rig.axleasset";
        prof.SourceRigSignature = srcRig.CompatibilitySignature;
        prof.TargetSkeletonRef = "Target_Rig.axleasset";
        prof.TargetRigSignature = tgtRig.CompatibilitySignature;
        prof.SourceRootBoneName = "Root";
        prof.TargetRootBoneName = "TgtRoot";
        prof.RootTranslationPolicy = RetargetRootTranslationPolicy::TransferProportional;
        prof.JointMappings = {
            { "m0", "Root",    "", "TgtRoot",   "", RetargetChainRole::Root,    true },
            { "m1", "Pelvis",  "", "TgtPelvis", "", RetargetChainRole::Spine,   true },
            { "m2", "Spine",   "", "TgtSpine",  "", RetargetChainRole::Spine,   true },
            { "m3", "SrcArmL", "", "TgtArmL",   "", RetargetChainRole::ArmLeft, true }
        };

        ANIMATION_CHECK(AnimationAssetCodec::SaveSkeleton(srcRigPath.string(), srcRig) &&
                        AnimationAssetCodec::SaveSkeleton(tgtRigPath.string(), tgtRig) &&
                        AnimationAssetCodec::SaveAnimationClip(srcClipPath.string(), srcClip) &&
                        AnimationAssetCodec::SaveRetargetProfile(profPath.string(), prof),
                        "Saved authoring rigs, clip, and retarget profile");

        // Dummy raw FBX input (must be stripped by AssetCooker)
        {
            std::ofstream rawOut(rawFbxStub);
            rawOut << "; Kaydara FBX stub\n";
        }

        RetargetBakeOptions opts;
        opts.OutputClipName = "TargetAction";
        opts.SourceClipRef = "Source_Action.axleasset";
        opts.SourceSkeletonRef = "Source_Rig.axleasset";
        opts.TargetSkeletonRef = "Target_Rig.axleasset";
        opts.RetargetProfileRef = "HeroToGolem.axleasset";
        const RetargetBakeResult bakedRes = AnimationRetargeter::BakeAndPublishToFile(bakedClipPath.string(), srcClip, srcRig, tgtRig, prof, opts);
        ANIMATION_CHECK(bakedRes.Success, "Baked target clip cleanly");

        // 1. Verify Runtime vs Authoring dependency classification
        std::vector<AnimationDependencyEdge> clipEdges;
        EnumerateAnimationClipDependencies(bakedRes.TargetClip, clipEdges);
        auto findEdge = [&](const std::string& field) -> const AnimationDependencyEdge* {
            for (const auto& e : clipEdges) if (e.OwnerField == field) return &e;
            return nullptr;
        };
        const auto* eTgtRig = findEdge("skeletonRef");
        const auto* eProf = findEdge("retargetProvenance.retargetProfileRef");
        const auto* eSrcClip = findEdge("retargetProvenance.sourceClipRef");
        const auto* eSrcRig = findEdge("retargetProvenance.sourceSkeletonRef");
        ANIMATION_CHECK(eTgtRig && eTgtRig->RequiredForRuntime && eTgtRig->TargetKind == AnimationDependencyKind::Skeleton,
                        "Target skeleton edge is RequiredForRuntime = true");
        ANIMATION_CHECK(eProf && !eProf->RequiredForRuntime && eProf->TargetKind == AnimationDependencyKind::RetargetProfile &&
                        eSrcClip && !eSrcClip->RequiredForRuntime &&
                        eSrcRig && !eSrcRig->RequiredForRuntime,
                        "Retarget profile, source clip, and source rig provenance edges are RequiredForRuntime = false");

        // 2. Bind baked clip into Target Controller + Target Scene Actor
        AnimatorControllerDefinition ctrl;
        ctrl.Id = "b5-tgt-ctrl";
        ctrl.Name = "GolemCtrl";
        ctrl.SkeletonRef = "Target_Rig.axleasset";
        ctrl.CompatibilitySignature = tgtRig.CompatibilitySignature;
        ctrl.EntryStateId = "s-strike";
        ctrl.States = {
            { "s-strike", "Strike", AnimationNodeType::Clip, "Target_Action.axleasset", 1.0f, false }
        };
        ANIMATION_CHECK(AnimationAssetCodec::SaveAnimatorController(ctrlPath.string(), ctrl), "Save Target Controller");

        SkeletalMeshData tgtGeo;
        tgtGeo.Name = "GolemMesh";
        tgtGeo.Vertices.resize(3);
        tgtGeo.Vertices[1].Position.x = 1.0f;
        tgtGeo.Vertices[2].Position.y = 1.0f;
        for (auto& v : tgtGeo.Vertices) { v.JointIndices[0] = 3u; v.JointWeights[0] = 1.0f; }
        tgtGeo.Indices = { 0u, 1u, 2u };
        tgtGeo.MaterialSlots = { { "slot_0", "Body", "" } };
        tgtGeo.Submeshes = { { 0u, 3u, 0u } };
        ANIMATION_CHECK(AnimationAssetCodec::BakeSkeletalMeshGeometry(tgtBinPath.string(), tgtGeo, tgtRig.CompatibilitySignature),
                        "Bake target v3 binary geometry");

        SkeletalMeshDefinition tgtMeshDef;
        tgtMeshDef.Id = "b5-tgt-mesh";
        tgtMeshDef.Name = "TargetMesh";
        tgtMeshDef.SkeletonRef = "Target_Rig.axleasset";
        tgtMeshDef.GeometryRef = "Target_Mesh.axlebin";
        tgtMeshDef.MaterialSlots = tgtGeo.MaterialSlots;
        ANIMATION_CHECK(AnimationAssetCodec::SaveSkeletalMesh(tgtMeshPath.string(), tgtMeshDef), "Save Target Mesh");

        {
            Scene authoringScene;
            Entity golem = authoringScene.CreateEntity("GolemHero");
            auto& smc = golem.AddComponent<SkeletalMeshComponent>();
            smc.AssetPath = "Target_Mesh.axleasset";
            auto& ac = golem.AddComponent<AnimatorComponent>();
            ac.ControllerPath = "GolemController.axleasset";
            ac.ApplyRootMotion = true;
            auto& ccc = golem.AddComponent<CharacterControllerComponent>();
            ccc.ConsumeRootMotion = true;
            SceneSerializer ser(&authoringScene);
            ANIMATION_CHECK(ser.Serialize(scenePath), "Save RetargetShowcase.axlescene");
        }

        // Remove source-only authoring files BEFORE cooking runtime package to verify strict source-free closure
        // AND keep HeroToGolem.axleasset + mocap_source.fbx in Assets to verify AssetCooker excludes them automatically!
        std::filesystem::remove(srcRigPath);
        std::filesystem::remove(srcClipPath);
        AssetManager::Sync();

        CookSettings cookSettings;
        cookSettings.AssetDirectory = scratch.Assets;
        cookSettings.OutputDirectory = scratch.Root / "Export";
        cookSettings.BakeMeshesToBinary = false;
        cookSettings.IncludeShaders = false;
        cookSettings.CopyExecutables = false;
        const CookResult cookRes = ProjectCooker::CookProject(cookSettings);
        ANIMATION_CHECK(cookRes.Success, "AssetCooker cooked target package");

        Package pkg;
        ANIMATION_CHECK(pkg.Open(cookRes.PackagePath), "Open cooked .axlepak");
        ANIMATION_CHECK(!pkg.HasEntry("mocap_source.fbx") &&
                        !pkg.HasEntry("HeroToGolem.axleasset") &&
                        !pkg.HasEntry("Source_Rig.axleasset") &&
                        !pkg.HasEntry("Source_Action.axleasset"),
                        "Detached package omits raw FBX, RetargetProfile, SourceRig, and SourceClip");
        ANIMATION_CHECK(pkg.HasEntry("Target_Rig.axleasset") &&
                        pkg.HasEntry("Target_Mesh.axleasset") &&
                        pkg.HasEntry("Target_Mesh.axlebin") &&
                        pkg.HasEntry("Target_Action.axleasset") &&
                        pkg.HasEntry("GolemController.axleasset") &&
                        pkg.HasEntry("RetargetShowcase.axlescene"),
                        "Detached package contains only target runtime animation assets");
        pkg.Close();

        // 3. Mount ONLY .axlepak against completely empty disk directory -> instantiate & run full fixed ticks!
        AssetManager::Shutdown();
        std::filesystem::remove_all(scratch.Assets);
        const auto emptyRuntimeRoot = scratch.Root / "detached_runtime";
        std::filesystem::create_directories(emptyRuntimeRoot);
        FileSystem::SetAssetDirectory(emptyRuntimeRoot);
        ANIMATION_CHECK(FileSystem::MountPackage(cookRes.PackagePath), "Mount detached .axlepak with zero loose assets");
        scratch.Mounted = true;

        {
            auto ps = std::make_unique<PhysicsScene>();
            BoxBodyProps floorProps;
            floorProps.Position = glm::vec3(0.0f, -1.0f, 0.0f);
            floorProps.HalfExtent = glm::vec3(20.0f, 1.0f, 20.0f);
            floorProps.IsDynamic = false;
            ps->CreateBox(floorProps);

            auto rtScene = std::make_shared<Scene>();
            SceneSerializer rtSer(rtScene.get());
            ANIMATION_CHECK(rtSer.Deserialize(FileSystem::ResolveAssetPath("RetargetShowcase.axlescene")),
                            "Deserialized RetargetShowcase scene strictly from mounted VFS");

            auto animView = rtScene->GetRegistry().view<SkeletalMeshComponent, AnimatorComponent>();
            ANIMATION_CHECK(animView.begin() != animView.end(), "Golem entity resolved from package");
            Entity golem{ *animView.begin(), rtScene.get() };

            auto& smc = golem.GetComponent<SkeletalMeshComponent>();
            auto& ac = golem.GetComponent<AnimatorComponent>();
            ANIMATION_CHECK(smc.Mesh != nullptr && smc.Mesh->GetSkeleton() != nullptr &&
                            ac.AnimatorInstance != nullptr && ac.AnimatorInstance->GetSkeleton() != nullptr,
                            "SceneSerializer bound Target Mesh, Skeleton, Controller, and Retargeted Clip strictly from VFS");

            std::vector<SceneEvent> busEvents;
            std::vector<AnimationEventOccurrence> capturedEvents;
            const uint64_t busId = rtScene->GetEventBus().Subscribe("StrikeHit", UUID{ 0 }, [&](const SceneEvent& ev) {
                busEvents.push_back(ev);
            });

            rtScene->OnRuntimeStart(ps.get());
            // Step across t = 0.0 -> 1.0 + consume tick N+1 root motion cleanly
            for (int tick = 0; tick < 11; ++tick) {
                rtScene->ExecuteFixedTick(Timestep(0.1f), ps.get());
                if (golem.HasComponent<AnimationEventBufferComponent>()) {
                    const auto& tickEvents = golem.GetComponent<AnimationEventBufferComponent>().Events;
                    capturedEvents.insert(capturedEvents.end(), tickEvents.begin(), tickEvents.end());
                }
            }

            // Remapped StrikeHit event (JointRef = TgtArmL) fired once across traversal
            ANIMATION_CHECK(busEvents.size() == 1 &&
                            busEvents[0].Name == "StrikeHit" &&
                            busEvents[0].SenderUUID == golem.GetUUID() &&
                            std::holds_alternative<std::string>(busEvents[0].Payload) &&
                            std::get<std::string>(busEvents[0].Payload) == "heavy",
                            "Packaged retargeted clip dispatched preserved gameplay event to SceneEventBus");
            ANIMATION_CHECK(capturedEvents.size() == 1 &&
                            capturedEvents[0].EventName == "StrikeHit" &&
                            capturedEvents[0].StringParam == "heavy" &&
                            AnimationTests::Near(capturedEvents[0].FloatParam, 2.0f) &&
                            capturedEvents[0].IntParam == 42,
                            "Packaged retargeted clip captured preserved gameplay event with exact payload");

            // Target ArmL rotated +60 deg from its -25 deg A-pose rest (= +35 deg global Z!)
            const auto& builtTgtRig = ac.AnimatorInstance->GetSkeleton();
            const int tgtArmIdx = builtTgtRig->FindBoneIndex("TgtArmL");
            ANIMATION_CHECK(tgtArmIdx >= 0, "Found TgtArmL bone index");
            const glm::quat actualArmRot = glm::normalize(glm::quat_cast(glm::mat3(ac.AnimatorInstance->GetGlobalMatrices()[static_cast<size_t>(tgtArmIdx)])));
            const glm::quat expectedArmRot = glm::angleAxis(glm::radians(35.0f), glm::vec3(0.0f, 0.0f, 1.0f));
            ANIMATION_CHECK(std::abs(glm::dot(actualArmRot, expectedArmRot)) > 0.999f,
                            "Packaged target actor achieves exact retargeted pose (+35 deg global) without source files");

            // Root motion from proportionally scaled baked clip (1.0m * 1.5x = 1.5m over 1.0s) moved actor along +Z
            const float traveledZ = golem.GetComponent<TransformComponent>().Translation.z;
            ANIMATION_CHECK(traveledZ > 1.1f,
                            "Packaged target actor executed proportional retargeted Root Motion inside Physics scene");

            rtScene->GetEventBus().Unsubscribe(busId);
            rtScene->OnRuntimeStop(ps.get());
        }

        FileSystem::UnmountPackage();
        scratch.Mounted = false;
        return true;
    }

} // namespace

bool RunAnimationBatch5Tests() {
    if (!TestProfileCodecDiscoveryAndAssetManagerRefRelink()) return false;
    if (!TestRetargetDocumentLifecyclePreviewAndAtomicRebake()) return false;
    if (!TestDependenciesAndDetachedSourceFreePackagedPlayback()) return false;
    return true;
}
