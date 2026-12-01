#include "AnimationTestHarness.hpp"
#include <Kite/AnimationResources.hpp>
#include <Kite/AnimationAssetCodec.hpp>
#include <chrono>
#include <filesystem>
#include <Kite/AnimationComponents.hpp>

namespace {
struct CtrlScratchDir {
    const std::filesystem::path Root = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path());
    const std::filesystem::path Path = Root /
        ("kite_anim_ctrl_corr_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    CtrlScratchDir() { std::filesystem::create_directories(Path); }
    ~CtrlScratchDir() {
        std::error_code ec;
        std::filesystem::remove_all(Path, ec);
    }
};
}

bool RunAnimationControllerCorrectionTests() {
    using namespace Kite;
    CtrlScratchDir scratch;
    auto rig = std::make_shared<Skeleton>("Rig"); Bone bone; bone.Name = "Root"; rig->AddBone(bone);
    auto machine = std::make_shared<AnimationStateMachine>("Controller");
    std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> inMemoryClips;
    SkeletonDefinition skelDef; skelDef.Id = "rig-id"; skelDef.Name = "Rig"; skelDef.Bones = rig->GetBones();
    skelDef.CompatibilitySignature = SkeletonDefinition::ComputeSignature(skelDef.Bones);
    ANIMATION_CHECK(AnimationAssetCodec::SaveSkeleton((scratch.Path / "rig.kiteasset").string(), skelDef), "Save native rig");

    for (int i = 0; i < 2; ++i) {
        AnimationState state; state.Id = i ? "walk-id" : "idle-id"; state.Name = i ? "Walk" : "Idle";
        state.GraphPosition = glm::vec2(i*30, 15);
        state.MotionAssetRef = i ? "walk.kiteasset" : "idle.kiteasset";
        state.Clip = std::make_shared<AnimationClip>(state.Name, 1);
        AnimationChannel channel; channel.BoneName = "Root";
        channel.Positions = {{0, glm::vec3(i*5,0,0)}, {1, glm::vec3(i*5+2,0,0)}};
        state.Clip->AddChannel(channel);
        inMemoryClips[state.MotionAssetRef] = state.Clip;
        AnimationClipDefinition clipDef; clipDef.Id = state.Id + "-clip"; clipDef.Name = state.Name; clipDef.Duration = 1.0f;
        clipDef.CompatibilitySignature = skelDef.CompatibilitySignature;
        clipDef.Channels = { channel };
        ANIMATION_CHECK(AnimationAssetCodec::SaveAnimationClip((scratch.Path / state.MotionAssetRef).string(), clipDef), "Save native clip");
        machine->AddState(state);
    }
    machine->DeclareParameter({"speed", "Speed", AnimatorParameterType::Float, 0.0f});
    AnimationTransition transition; transition.Id = "go"; transition.FromState = "Idle"; transition.ToState = "Walk";
    transition.Duration = 0.1f; transition.Rules.push_back({"Speed", ConditionOperator::Greater, 0.0f}); machine->AddTransition(transition);
    machine->SetEntryState("Idle");
    Animator original(rig); original.SetStateMachine(machine);
    auto definition = AnimationAssetCodec::ExtractDefinitionFromStateMachine(*machine, rig.get());
    definition.SkeletonRef = "rig.kiteasset";
    ANIMATION_CHECK(definition.Validate() && definition.States.size() == 2 && definition.Transitions[0].AllConditions.size() == 1, "Extraction retains clip refs and typed rules");
    ANIMATION_CHECK(AnimationAssetCodec::ExtractDefinitionFromStateMachine(*machine, rig.get()).Id == definition.Id, "Repeated extraction keeps controller identity");
    const std::string ctrlPath = (scratch.Path / "controller.kiteasset").string();
    ANIMATION_CHECK(AnimationAssetCodec::SaveAnimatorController(ctrlPath, definition), "Native controller saves cleanly");
    std::string diagnostic;
    auto loaded = LoadAnimationAnimator(ctrlPath, nullptr, "", &diagnostic);
    ANIMATION_CHECK(loaded && loaded->GetSkeleton(), "Native .kiteasset controller resolves rig and keyed clips");
    original.Update(0.25f); loaded->Update(0.25f);
    ANIMATION_CHECK(AnimationTests::Near(original.GetCurrentPose().Transforms[0].Translation.x, loaded->GetCurrentPose().Transforms[0].Translation.x), "Reopened keyed pose matches before save");
    ANIMATION_CHECK(loaded->GetCurrentStateName() == "Idle", "Reopened rules do not become unconditional");
    loaded->SetFloat("Speed", 1); loaded->Update(0.2f);
    ANIMATION_CHECK(loaded->GetCurrentStateName() == "Walk" && loaded->GetCurrentPose().Transforms[0].Translation.x > 5, "Reopened transition executes the actual target clip");
    const auto again = AnimationAssetCodec::ExtractDefinitionFromStateMachine(*loaded->GetStateMachine(), loaded->GetSkeleton().get());
    ANIMATION_CHECK(again.Id == definition.Id && again.FindState("idle-id") && again.Transitions[0].Id == "go", "Controller/state/transition identity survives compilation");
    ANIMATION_CHECK(again.FindState("idle-id")->GraphPosition == glm::vec2(0,15), "Graph metadata survives compilation");
    auto changed = definition; changed.EntryStateId = "walk-id";
    auto entry = AnimationAssetCodec::CompileStateMachineFromDefinition(changed, rig, "", &diagnostic, &inMemoryClips);
    ANIMATION_CHECK(entry && entry->GetCurrentStateName() == "Walk", "Compiler honors non-first authored entry");
    entry->SetCurrentState("Idle"); entry->Reset();
    ANIMATION_CHECK(entry->GetCurrentStateName() == "Walk", "Compiled Reset honors non-first entry");
    changed.States[0].MotionAssetRef = "missing/no-fallback.kiteasset";
    ANIMATION_CHECK(!AnimationAssetCodec::CompileStateMachineFromDefinition(changed, rig, "", &diagnostic) && !diagnostic.empty(), "Missing motion fails with diagnostics rather than bind-pose success");
    changed = definition; changed.CompatibilitySignature = "wrong-rig";
    ANIMATION_CHECK(!AnimationAssetCodec::CompileStateMachineFromDefinition(changed, rig, "", &diagnostic, &inMemoryClips), "Incompatible controller rig rejected");
    auto collision = definition;
    collision.Parameters.push_back({"other-id","speed",AnimatorParameterType::Float,0.0f});
    ANIMATION_CHECK(!collision.Validate() && !AnimationAssetCodec::CompileStateMachineFromDefinition(collision, rig, "", nullptr, &inMemoryClips), "Controller publication rejects name/ID alias collisions");
    auto invalidExit = definition; invalidExit.Transitions[0].HasExitTime = true; invalidExit.Transitions[0].ExitPhase = 2;
    ANIMATION_CHECK(!invalidExit.Validate(), "Unreachable loop exit phases reject before compilation");
    auto invalidNode = definition; invalidNode.States[0].NodeType = static_cast<AnimationNodeType>(99);
    ANIMATION_CHECK(!invalidNode.Validate(), "Unknown motion node rejects before publication");
    return true;
}
