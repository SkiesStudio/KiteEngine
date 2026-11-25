#include "AnimationTestHarness.hpp"

#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/AnimationDefinition.hpp>
#include <Axle/AnimationDocumentCommon.hpp>
#include <Axle/AnimationResources.hpp>
#include <Axle/AnimatorEditorDocument.hpp>
#include <Axle/AssetDSL.hpp>
#include <Axle/Components.hpp>
#include <Axle/CompiledControllerProgram.hpp>
#include <Axle/Entity.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Scene.hpp>
#include <algorithm>
#include <chrono>
#include <filesystem>

namespace {
    struct TempDir {
        std::filesystem::path Path;
        explicit TempDir(const char* prefix) {
            const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
            Path = std::filesystem::temp_directory_path() / (std::string(prefix) + "_" + std::to_string(tick));
            std::filesystem::create_directories(Path);
        }
        ~TempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Path, ec);
        }
    };
}

bool RunAnimationBatch3Tests() {
    using namespace Axle;

    TempDir tmp("axle_batch3");
    const std::string assetDir = (tmp.Path / "assets").generic_string();
    const std::string subAnimDir = (tmp.Path / "assets/anim").generic_string();
    std::filesystem::create_directories(subAnimDir);

    // 1. Write native Skeleton + Clips on disk via unified .axleasset format
    SkeletonDefinition skelDef;
    skelDef.Id = "skel-b3"; skelDef.Name = "B3Hero";
    {
        Bone root; root.ID = 0; root.Name = "Root"; root.ParentID = -1;
        root.HasExplicitBindTRS = true;
        root.LocalTransform = glm::mat4(1.0f);
        root.InverseBindMatrix = glm::mat4(1.0f);
        skelDef.Bones.push_back(root);

        Bone upper; upper.ID = 1; upper.Name = "Upper"; upper.ParentID = 0;
        upper.HasExplicitBindTRS = true;
        upper.BindTranslation = glm::vec3(0.0f, 1.0f, 0.0f);
        upper.LocalTransform = glm::translate(glm::mat4(1.0f), upper.BindTranslation);
        upper.InverseBindMatrix = glm::inverse(upper.LocalTransform);
        skelDef.Bones.push_back(upper);
    }
    skelDef.CompatibilitySignature = SkeletonDefinition::ComputeSignature(skelDef.Bones);
    const std::string skelPath = assetDir + "/Hero_Rig.axleasset";
    ANIMATION_CHECK(AnimationAssetCodec::SaveSkeleton(skelPath, skelDef), "Save .axleasset rig");

    auto saveClip = [&](const std::string& path, const std::string& id, const std::string& name, float zPos, float upperX) {
        AnimationClipDefinition c;
        c.Id = id; c.Name = name; c.Duration = 1.0f; c.FrameRate = 30.0f;
        c.SkeletonRef = "Hero_Rig.axleasset";
        c.CompatibilitySignature = skelDef.CompatibilitySignature;
        c.Events = { { id + "-ev", "Step", 0.5f } };
        c.SyncMarkers = { { id + "-sm", "FootPlant", 0.25f } };
        AnimationChannel rootCh; rootCh.BoneName = "Root";
        rootCh.Positions = { { 0.0f, glm::vec3(0, 0, zPos) }, { 1.0f, glm::vec3(0, 0, zPos) } };
        c.Channels.push_back(rootCh);
        AnimationChannel upperCh; upperCh.BoneName = "Upper";
        upperCh.Positions = { { 0.0f, glm::vec3(upperX, 1.0f, 0.0f) }, { 1.0f, glm::vec3(upperX, 1.0f, 0.0f) } };
        c.Channels.push_back(upperCh);
        return AnimationAssetCodec::SaveAnimationClip(path, c);
    };
    ANIMATION_CHECK(saveClip(subAnimDir + "/Idle.axleasset", "clip-idle", "Idle", 0.0f, 0.0f), "Save Idle clip");
    ANIMATION_CHECK(saveClip(subAnimDir + "/Walk.axleasset", "clip-walk", "Walk", 1.0f, 0.0f), "Save Walk clip");
    ANIMATION_CHECK(saveClip(subAnimDir + "/Strafe.axleasset", "clip-strafe", "Strafe", 2.0f, 0.0f), "Save Strafe clip");
    ANIMATION_CHECK(saveClip(subAnimDir + "/Action.axleasset", "clip-act", "Wave", 0.0f, 2.0f), "Save Action clip");
    ANIMATION_CHECK(saveClip(subAnimDir + "/AddRef.axleasset", "clip-ref", "AddRef", 0.0f, 0.0f), "Save AddRef clip");
    ANIMATION_CHECK(saveClip(subAnimDir + "/AddWave.axleasset", "clip-add", "AddWave", 0.0f, 1.0f), "Save AddWave clip");

    // 2. Build full controller DSL with BlendSpace2D, AnyState, ConditionGroups, Mask, Layer & Action
    AnimatorControllerDefinition ctrl;
    ctrl.Id = "ctrl-file-b3";
    ctrl.Name = "HeroLocomotion";
    ctrl.SkeletonRef = "Hero_Rig.axleasset";
    ctrl.CompatibilitySignature = skelDef.CompatibilitySignature;
    ctrl.EntryStateId = "s-move";
    ctrl.Parameters = {
        { "px", "MoveX", AnimatorParameterType::Float, 0.0f, 0.05f },
        { "py", "MoveY", AnimatorParameterType::Float, 0.0f, 0.0f },
        { "p-alert", "Alert", AnimatorParameterType::Bool, false, 0.0f }
    };
    StateDefinition sMove;
    sMove.Id = "s-move"; sMove.Name = "Move2D"; sMove.NodeType = AnimationNodeType::BlendSpace2D;
    sMove.BlendParameterX = "px"; sMove.BlendParameterY = "py";
    sMove.BlendPoints = {
        { 0.0f, "anim/Idle.axleasset", "bp0", glm::vec2(0.0f, 0.0f) },
        { 0.0f, "anim/Walk.axleasset", "bp1", glm::vec2(0.0f, 1.0f) },
        { 0.0f, "anim/Strafe.axleasset", "bp2", glm::vec2(1.0f, 0.0f) }
    };
    StateDefinition sIdle;
    sIdle.Id = "s-idle"; sIdle.Name = "AlertIdle"; sIdle.NodeType = AnimationNodeType::Clip;
    sIdle.MotionAssetRef = "anim/Idle.axleasset";
    ctrl.States = { sMove, sIdle };

    TransitionDefinition tAny;
    tAny.Id = "tr-alert"; tAny.ToState = "s-idle"; tAny.IsAnyState = true;
    tAny.CanTransitionToSelf = false; tAny.AllowInterruption = true;
    tAny.CrossfadeSeconds = 0.1f; tAny.Priority = 5;
    tAny.ConditionGroups = { { { { "p-alert", ConditionOperator::IsTrue, true } } } };
    ctrl.Transitions = { tAny };

    ctrl.Masks = { { "m-upper", "UpperMask", false, { { "Upper", 1.0f } } } };
    ctrl.Layers = {
        { "l-add", "AddLean", AnimationLayerMode::Additive, 1.0f, "", "m-upper",
          "anim/AddWave.axleasset", "anim/AddRef.axleasset", 1.0f, true, false }
    };
    ctrl.Actions = {
        { "a-wave", "Wave", "anim/Action.axleasset", "", "m-upper", 2, 0.0f, 0.05f, 1.0f, true }
    };

    const std::string ctrlPath = assetDir + "/HeroController.axleasset";
    ANIMATION_CHECK(AnimationAssetCodec::SaveAnimatorController(ctrlPath, ctrl), "Save extended controller .axleasset");

    AnimatorControllerDefinition loaded;
    std::string err;
    ANIMATION_CHECK(AnimationAssetCodec::LoadAnimatorController(ctrlPath, loaded, &err), "Reload extended controller .axleasset");
    ANIMATION_CHECK(loaded == ctrl, "Extended controller definition (2D points, AnyState, ConditionGroups, Mask, Layer, Action) round-trips losslessly");

    // 3. Dependency enumeration covers Layer & Action clip refs
    std::vector<AnimationDependencyEdge> edges;
    EnumerateAnimatorControllerDependencies(loaded, edges);
    auto hasEdgeTarget = [&](const std::string& ref) {
        return std::any_of(edges.begin(), edges.end(), [&](const AnimationDependencyEdge& e) {
            return e.TargetReference == ref && e.TargetKind == AnimationDependencyKind::AnimationClip && e.RequiredForRuntime;
        });
    };
    ANIMATION_CHECK(hasEdgeTarget("anim/Strafe.axleasset") && hasEdgeTarget("anim/AddWave.axleasset") &&
                    hasEdgeTarget("anim/AddRef.axleasset") && hasEdgeTarget("anim/Action.axleasset"),
                    "EnumerateAnimatorControllerDependencies includes 2D blend, layer, additive ref, and action clips");

    // 4. Flyweight sharing via AnimationProgramCache + Scene::DuplicateEntity
    AnimationProgramCache::Get().Clear();
    SkeletonDefinition loadedSkelDef;
    ANIMATION_CHECK(AnimationAssetCodec::LoadSkeleton(skelPath, loadedSkelDef, &err), "Load skeleton asset");
    auto sharedRig = BuildAnimationSkeleton(loadedSkelDef, &err);
    ANIMATION_CHECK(sharedRig != nullptr, "Build shared rig");

    auto scene = std::make_shared<Scene>();
    auto e1 = scene->CreateEntity("Actor1");
    auto e2 = scene->CreateEntity("Actor2");
    auto anim1 = LoadAnimationAnimator(ctrlPath, "", false, sharedRig, "", &err);
    auto anim2 = LoadAnimationAnimator(ctrlPath, "", false, sharedRig, "", &err);
    ANIMATION_CHECK(anim1 && anim2 && anim1->GetCompiledProgram() != nullptr &&
                    anim1->GetCompiledProgram().get() == anim2->GetCompiledProgram().get() &&
                    anim1->GetSkeleton().get() == anim2->GetSkeleton().get(),
                    "Two actors loading same controller asset share CompiledControllerProgram & Skeleton flyweights");
    ANIMATION_CHECK(AnimationProgramCache::Get().GetCachedCount() >= 1, "AnimationProgramCache retains active compiled program");

    e1.AddComponent<AnimatorComponent>(anim1);
    e2.AddComponent<AnimatorComponent>(anim2);
    auto e3 = scene->DuplicateEntity(e1);
    auto& ac3 = e3.GetComponent<AnimatorComponent>();
    ANIMATION_CHECK(ac3.AnimatorInstance && ac3.AnimatorInstance->GetCompiledProgram().get() == anim1->GetCompiledProgram().get(),
                    "DuplicateEntity shares immutable CompiledControllerProgram without deep cloning");

    // 5. AnimatorEditorDocument::SaveAs relocates Layer & Action ClipRefs cleanly
    AnimatorEditorDocument doc;
    ANIMATION_CHECK(doc.OpenController(ctrlPath, &err) == LifecycleResult::Executed, "Open controller in AnimatorEditorDocument");
    const std::string movedPath = assetDir + "/moved/HeroControllerMoved.axleasset";
    std::filesystem::create_directories(assetDir + "/moved");
    ANIMATION_CHECK(doc.SaveAs(movedPath, &err), "SaveAs controller to subfolder");
    ANIMATION_CHECK(doc.GetDefinition().Layers[0].ClipRef == "../anim/AddWave.axleasset" &&
                    doc.GetDefinition().Actions[0].ClipRef == "../anim/Action.axleasset",
                    "SaveAs relocates relative Layer and Action clip references");

    return true;
}
