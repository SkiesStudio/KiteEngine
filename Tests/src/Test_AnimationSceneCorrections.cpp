#include "AnimationTestHarness.hpp"
#include <Axle/AnimationSceneBinding.hpp>
#include <Axle/AnimationResources.hpp>
#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/SceneSerializer.hpp>
#include <Axle/AssemblySerializer.hpp>
#include <Axle/FileSystem.hpp>
#include <chrono>
#include <Axle/AnimationComponents.hpp>

namespace {
struct Scratch {
    const std::filesystem::path Root = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path());
    const std::filesystem::path Path = Root /
        ("axle_animation_binding_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Scratch() { std::filesystem::create_directories(Path); }
    ~Scratch() {
        std::error_code error;
        const auto resolved = std::filesystem::weakly_canonical(Path,error);
        if (!error && resolved.parent_path() == Root && resolved.filename().string().starts_with("axle_animation_binding_"))
            std::filesystem::remove_all(resolved,error);
    }
};
}

bool RunAnimationSceneCorrectionTests() {
    using namespace Axle;
    Scratch scratch;
    AnimationResourceCache::Get().Clear();

    auto rig = std::make_shared<Skeleton>("CustomRig"); Bone bone; bone.Name = "Root"; rig->AddBone(bone);
    SkeletalMeshData data; data.Name = "Triangle"; data.SkeletonRef = rig; data.Vertices.resize(3);
    data.Vertices[1].Position.x = 1; data.Vertices[2].Position.y = 1; data.Indices = {0,1,2};
    for (auto& vertex : data.Vertices) { vertex.JointIndices[0] = 0u; vertex.JointWeights[0] = 1.0f; }
    data.MaterialSlots = { { "default", "Default", "" } };
    data.Submeshes = { { 0, 3, 0 } };
    data.ComputeJointInfluenceBounds();

    SkeletonDefinition skeleton; skeleton.Id = "rig"; skeleton.Name = rig->GetName(); skeleton.Bones = rig->GetBones();
    skeleton.CompatibilitySignature = SkeletonDefinition::ComputeSignature(skeleton.Bones);
    SkeletalMeshDefinition cooked; cooked.Id = "mesh"; cooked.Name = "Cooked"; cooked.SkeletonRef = "rig.axleasset";
    cooked.GeometryRef = "mesh.skelgeom"; cooked.MaterialSlots = data.MaterialSlots;

    AnimationClipDefinition idleDef; idleDef.Id = "idle-clip"; idleDef.Name = "Idle"; idleDef.Duration = 1.0f;
    idleDef.CompatibilitySignature = skeleton.CompatibilitySignature;
    AnimationChannel idleCh; idleCh.BoneName = "Root";
    idleCh.Positions = { {0.0f, glm::vec3(0,0,0)}, {1.0f, glm::vec3(2,0,0)} };
    idleDef.Channels = { idleCh };

    AnimationClipDefinition walkDef; walkDef.Id = "walk-clip"; walkDef.Name = "Walk"; walkDef.Duration = 1.0f;
    walkDef.CompatibilitySignature = skeleton.CompatibilitySignature;
    AnimationChannel walkCh; walkCh.BoneName = "Root";
    walkCh.Positions = { {0.0f, glm::vec3(4,0,0)}, {1.0f, glm::vec3(6,0,0)} };
    walkDef.Channels = { walkCh };

    AnimatorControllerDefinition ctrlDef;
    ctrlDef.Id = "keyed-ctrl"; ctrlDef.Name = "Keyed"; ctrlDef.SkeletonRef = "rig.axleasset";
    ctrlDef.CompatibilitySignature = skeleton.CompatibilitySignature; ctrlDef.EntryStateId = "s-idle";
    ctrlDef.Parameters = { { "speed-id", "Speed", AnimatorParameterType::Float, 0.0f } };
    ctrlDef.States = {
        { "s-idle", "Idle", AnimationNodeType::Clip, "idle.axleasset", 1.0f, true },
        { "s-walk", "Walk", AnimationNodeType::Clip, "walk.axleasset", 1.0f, true }
    };
    TransitionDefinition tr; tr.Id = "t-walk"; tr.FromState = "s-idle"; tr.ToState = "s-walk"; tr.CrossfadeSeconds = 0.1f;
    tr.AllConditions = { { "speed-id", ConditionOperator::Greater, 0.5f } };
    ctrlDef.Transitions = { tr };

    ANIMATION_CHECK(AnimationAssetCodec::SaveSkeleton((scratch.Path/"rig.axleasset").string(), skeleton) &&
        AnimationAssetCodec::BakeSkeletalMeshGeometry((scratch.Path/"mesh.skelgeom").string(), data, skeleton.CompatibilitySignature) &&
        AnimationAssetCodec::SaveSkeletalMesh((scratch.Path/"mesh.axleasset").string(), cooked) &&
        AnimationAssetCodec::SaveAnimationClip((scratch.Path/"idle.axleasset").string(), idleDef) &&
        AnimationAssetCodec::SaveAnimationClip((scratch.Path/"walk.axleasset").string(), walkDef) &&
        AnimationAssetCodec::SaveAnimatorController((scratch.Path/"controller.axleasset").string(), ctrlDef),
        "Save native .axleasset + .skelgeom v3 animation graph");

    auto scene = std::make_shared<Scene>(); auto entity = scene->CreateEntity("KeyedTriangle");
    auto& mesh = entity.AddComponent<SkeletalMeshComponent>();
    mesh.AssetPath = "mesh.axleasset";
    auto& component = entity.AddComponent<AnimatorComponent>();
    component.ControllerPath = "controller.axleasset";
    const auto path = scratch.Path / "scene.axlescene";
    ANIMATION_CHECK(ResolveAnimationBinding(&mesh, &component, path.string()), "Resolve native animation binding");
    ANIMATION_CHECK(mesh.Mesh && mesh.Mesh->GetJointBounds().size() == 1 && mesh.Mesh->GetJointBounds()[0].Valid, "Loaded mesh preserves per-joint influence bounds");

    component.FloatOverrides["speed-id"] = 0.25f;
    component.SetFloat("speed-id",0.3f);
    ANIMATION_CHECK(component.GetFloat("Speed") == 0.3f && component.Speed == 0.3f, "Component stable-ID writes update name reads and conventional cache");
    component.SetBool("speed-id",false);
    ANIMATION_CHECK(component.BoolOverrides.empty(), "Wrong-type component writes never enter serialized overrides");
    component.FloatOverrides["Speed"] = 0.75f;
    component.FloatOverrides["speed-id"] = 0.25f;
    component.Speed = 0;
    AnimatorComponent unbound; unbound.SetInt("Count",7);
    ANIMATION_CHECK(unbound.GetInt("Count") == 7, "Unbound authored typed overrides remain readable");

    SceneSerializer serializer(scene.get());
    ANIMATION_CHECK(serializer.Serialize(path), "Native skeletal scene saves without hex fallback blobs");
    const std::string savedSceneText = FileSystem::ReadTextFile(path);
    ANIMATION_CHECK(savedSceneText.find("RigFallbackData") == std::string::npos &&
                    savedSceneText.find("InlineFallbackData") == std::string::npos &&
                    savedSceneText.find("EmbedInlineFallback") == std::string::npos,
                    "Scene serializer emits zero inline hex fallback keys");

    Scene reopened; SceneSerializer reader(&reopened);
    ANIMATION_CHECK(reader.Deserialize(path), "Native scene reopens");
    auto view = reopened.GetRegistry().view<SkeletalMeshComponent, AnimatorComponent>();
    ANIMATION_CHECK(view.size_hint() == 1, "Exactly one keyed entity reopens");
    auto id = *view.begin(); auto& loadedMesh = view.get<SkeletalMeshComponent>(id); auto& loaded = view.get<AnimatorComponent>(id);
    ANIMATION_CHECK(loadedMesh.Mesh && loadedMesh.Mesh->GetData().Indices == data.Indices && loaded.AnimatorInstance, "Native mesh and animator both resolve");
    ANIMATION_CHECK(loadedMesh.Mesh.get() == mesh.Mesh.get() && loaded.AnimatorInstance->GetCompiledProgram().get() == component.AnimatorInstance->GetCompiledProgram().get(),
                    "Reopened actor shares cached SkeletalMesh & CompiledControllerProgram flyweights");
    ANIMATION_CHECK(AnimationTests::Near(loaded.AnimatorInstance->GetFloat("Speed"),0.25f), "Stable-ID override supersedes conventional Speed cache");
    component.AnimatorInstance->Update(0.25f); loaded.AnimatorInstance->Update(0.25f);
    ANIMATION_CHECK(AnimationTests::Near(component.AnimatorInstance->GetSkinningMatrices()[0], loaded.AnimatorInstance->GetSkinningMatrices()[0]), "Scene round trip preserves keyed skinning");
    loaded.AnimatorInstance->SetFloat("Speed", 1); loaded.AnimatorInstance->Update(0.2f);
    ANIMATION_CHECK(loaded.AnimatorInstance->GetCurrentStateName() == "Walk" && loaded.AnimatorInstance->GetCurrentPose().Transforms[0].Translation.x > 4, "Reopened typed transition evaluates actual target motion");

    const auto assembly = scratch.Path / "keyed.axle";
    ANIMATION_CHECK(AssemblySerializer::Serialize(assembly, entity), "Keyed assembly saves");
    auto document = AssemblySerializer::LoadAssemblyData(assembly);
    ANIMATION_CHECK(document.IsValid && AssemblySerializer::SaveAssemblyData(assembly, document), "Assembly editor document round-trips");
    Scene target; auto instance = AssemblySerializer::Deserialize(assembly, &target);
    ANIMATION_CHECK(instance && instance.GetComponent<SkeletalMeshComponent>().Mesh && instance.GetComponent<AnimatorComponent>().AnimatorInstance, "Assembly document round trip resolves native mesh/controller");
    auto other = AssemblySerializer::Deserialize(assembly, &target);
    auto firstAnimator = instance.GetComponent<AnimatorComponent>().AnimatorInstance;
    auto secondAnimator = other.GetComponent<AnimatorComponent>().AnimatorInstance;
    firstAnimator->Update(0.25f);
    ANIMATION_CHECK(AnimationTests::Near(firstAnimator->GetCurrentPose().Transforms[0].Translation.x,0.5f) && AnimationTests::Near(secondAnimator->GetCurrentPose().Transforms[0].Translation.x,0), "Assembly instances have independent clocks");

    // Missing/legacy external references fail explicitly without silent fallback
    SkeletalMeshComponent legacyMesh; legacyMesh.AssetPath = "procedural://biped";
    AnimatorComponent missingCtrl; missingCtrl.ControllerPath = "missing_controller.axleasset";
    ANIMATION_CHECK(!ResolveAnimationBinding(&legacyMesh, &missingCtrl, path.string()) &&
                    !legacyMesh.BindingDiagnostic.empty() && !missingCtrl.BindingDiagnostic.empty(),
                    "procedural://biped and missing controller fail explicitly with diagnostics");
    return true;
}
