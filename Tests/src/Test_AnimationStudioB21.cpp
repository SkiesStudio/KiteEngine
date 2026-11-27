#include "TestWorkspace.hpp"
#include "DocumentGuard.hpp"
#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/AnimationClip.hpp>
#include <Axle/AnimationDefinition.hpp>
#include <Axle/AnimationEditorDocument.hpp>
#include <Axle/AnimatorEditorDocument.hpp>
#include <Axle/AnimationResources.hpp>
#include <Axle/AnimationSceneBinding.hpp>
#include <Axle/AnimationStateMachine.hpp>
#include <Axle/AnimationStudioPanel.hpp>
#include <Axle/Animator.hpp>
#include <Axle/AssemblySerializer.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/CompiledControllerProgram.hpp>
#include <Axle/Components.hpp>
#include <Axle/AnimationComponents.hpp>
#include <Axle/DataComponents.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/NodeCanvasWidget.hpp>
#include <Axle/Path.hpp>
#include <Axle/RHIMeshRegistry.hpp>
#include <Axle/RenderService.hpp>
#include <Axle/Scene.hpp>
#include <Axle/SceneAnimationSystem.hpp>
#include <Axle/SceneEventBus.hpp>
#include <Axle/SceneSerializer.hpp>
#include <Axle/SkeletalMeshImporter.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIDiagnostics.hpp>
#include <Axle/RHI/RHIMaterial.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <imgui.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#define B21_CHECK(expr) \
    do { \
        if (!(expr)) { \
            std::cerr << "[AnimStudioB21 FAIL " << __LINE__ << "] " #expr "\n"; \
            return false; \
        } \
    } while (0)

namespace {

    using namespace Axle;
    using namespace Axle::RHI;

    struct ScratchAssetEnv {
        std::filesystem::path OldAssetRoot;
        std::filesystem::path Root;
        std::filesystem::path Assets;

        explicit ScratchAssetEnv(const std::string& tag) {
            OldAssetRoot = FileSystem::GetAssetDirectory();
            const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
            Root = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path()) /
                   ("axle_m19_b21_" + tag + "_" + std::to_string(tick));
            Assets = Root / "assets";
            std::filesystem::create_directories(Assets);
            FileSystem::SetAssetDirectory(Assets);
            AssetManager::Init(Assets);
        }

        ~ScratchAssetEnv() {
            AssetManager::Shutdown();
            if (!OldAssetRoot.empty()) {
                FileSystem::SetAssetDirectory(OldAssetRoot);
                AssetManager::Init(OldAssetRoot);
            }
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    struct ImGuiHeadlessContext {
        ImGuiContext* Previous = nullptr;
        ImGuiContext* Context = nullptr;
        ImGuiHeadlessContext() {
            Previous = ImGui::GetCurrentContext();
            Context = ImGui::CreateContext();
            auto& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.LogFilename = nullptr;
            io.DisplaySize = ImVec2(1440.0f, 900.0f);
            unsigned char* pixels = nullptr;
            int width = 0, height = 0;
            io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
            io.Fonts->SetTexID((ImTextureID)1);
        }
        ~ImGuiHeadlessContext() {
            ImGui::DestroyContext(Context);
            ImGui::SetCurrentContext(Previous);
        }
    };

    bool NearFloat(float a, float b, float eps = 1e-4f) {
        return std::abs(a - b) <= eps;
    }

    bool NearVec3(const glm::vec3& a, const glm::vec3& b, float eps = 1e-4f) {
        return NearFloat(a.x, b.x, eps) && NearFloat(a.y, b.y, eps) && NearFloat(a.z, b.z, eps);
    }

    bool NearQuat(const glm::quat& a, const glm::quat& b, float eps = 1e-4f) {
        const float d = std::abs(glm::dot(glm::normalize(a), glm::normalize(b)));
        return d >= 1.0f - eps;
    }

    Bone MakeBone(int id, const std::string& name, int parentId, const glm::vec3& localPos) {
        Bone b;
        b.ID = id;
        b.Name = name;
        b.ParentID = parentId;
        b.HasExplicitBindTRS = true;
        b.BindTranslation = localPos;
        b.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        b.BindScale = glm::vec3(1.0f);
        b.LocalTransform = glm::translate(glm::mat4(1.0f), localPos);
        return b;
    }

    bool PublishTestRigAndMesh(const std::filesystem::path& dir,
                               const std::string& baseName,
                               std::vector<Bone> bones,
                               std::filesystem::path& outSkelPath,
                               std::filesystem::path& outMeshPath,
                               SkeletonDefinition& outSkelDef) {
        std::filesystem::create_directories(dir);
        std::vector<glm::mat4> globals(bones.size(), glm::mat4(1.0f));
        for (size_t i = 0; i < bones.size(); ++i) {
            if (bones[i].ParentID >= 0 && bones[i].ParentID < static_cast<int>(i)) {
                bones[bones[i].ParentID].Children.push_back(static_cast<int>(i));
                globals[i] = globals[bones[i].ParentID] * bones[i].LocalTransform;
            } else {
                globals[i] = bones[i].LocalTransform;
            }
            bones[i].InverseBindMatrix = glm::inverse(globals[i]);
        }

        outSkelDef = {};
        outSkelDef.SchemaVersion = 1;
        outSkelDef.Id = GenerateAnimationId();
        outSkelDef.Name = baseName + "_Skel";
        outSkelDef.Bones = bones;
        outSkelDef.CompatibilitySignature = SkeletonDefinition::ComputeSignature(outSkelDef.Bones);
        outSkelPath = dir / (baseName + "_Skeleton.axleasset");
        if (!AnimationAssetCodec::SaveSkeleton(PathToUtf8(outSkelPath), outSkelDef)) return false;

        auto skel = BuildAnimationSkeleton(outSkelDef);
        if (!skel) return false;

        SkeletalMeshData meshData;
        meshData.Name = baseName + "_Mesh";
        meshData.SkeletonRef = skel;
        meshData.MaterialSlots.push_back({ "slot_body", "BodyMat", "" });

        for (size_t i = 0; i < bones.size(); ++i) {
            const uint32_t baseV = static_cast<uint32_t>(meshData.Vertices.size());
            const glm::vec3 center = glm::vec3(globals[i][3]);
            const glm::vec3 offsets[3] = {
                glm::vec3(-0.08f, -0.05f, 0.0f),
                glm::vec3( 0.08f, -0.05f, 0.0f),
                glm::vec3( 0.00f,  0.08f, 0.0f)
            };
            for (int k = 0; k < 3; ++k) {
                SkeletalVertex v;
                v.Position = center + offsets[k];
                v.Normal = glm::vec3(0.0f, 0.0f, 1.0f);
                v.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
                v.TexCoord = glm::vec2(k == 1 ? 1.0f : 0.0f, k == 2 ? 1.0f : 0.0f);
                v.JointIndices = glm::uvec4(static_cast<uint32_t>(i), 0u, 0u, 0u);
                v.JointWeights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
                meshData.Vertices.push_back(v);
            }
            meshData.Indices.push_back(baseV + 0);
            meshData.Indices.push_back(baseV + 1);
            meshData.Indices.push_back(baseV + 2);
        }
        meshData.Submeshes.push_back({ 0, static_cast<uint32_t>(meshData.Indices.size()), 0 });
        meshData.ComputeJointInfluenceBounds();

        const std::filesystem::path geomPath = dir / (baseName + ".skelgeom");
        if (!AnimationAssetCodec::BakeSkeletalMeshGeometry(PathToUtf8(geomPath), meshData, outSkelDef.CompatibilitySignature)) {
            return false;
        }

        SkeletalMeshDefinition meshDef;
        meshDef.SchemaVersion = 1;
        meshDef.Id = GenerateAnimationId();
        meshDef.Name = baseName + "_Mesh";
        if (!FileSystem::MakeAssetReference(outSkelPath, meshDef.SkeletonRef)) {
            meshDef.SkeletonRef = PathToUtf8(outSkelPath);
        }
        if (!FileSystem::MakeAssetReference(geomPath, meshDef.GeometryRef)) {
            meshDef.GeometryRef = PathToUtf8(geomPath);
        }
        meshDef.MaterialSlots = meshData.MaterialSlots;
        outMeshPath = dir / (baseName + "_Mesh.axleasset");
        return AnimationAssetCodec::SaveSkeletalMesh(PathToUtf8(outMeshPath), meshDef);
    }

    bool PublishSimpleClip(const std::filesystem::path& clipPath,
                           const std::string& name,
                           const std::filesystem::path& skelPath,
                           const SkeletonDefinition& skelDef,
                           float duration,
                           float spineY0,
                           float spineY1,
                           float armAngleDeg,
                           float curveEndValue,
                           bool addFootstepEvent,
                           std::string& outAssetRef) {
        AnimationClipDefinition clipDef;
        clipDef.SchemaVersion = 1;
        clipDef.Id = GenerateAnimationId();
        clipDef.Name = name;
        if (!FileSystem::MakeAssetReference(skelPath, clipDef.SkeletonRef)) {
            clipDef.SkeletonRef = PathToUtf8(skelPath);
        }
        clipDef.CompatibilitySignature = skelDef.CompatibilitySignature;
        clipDef.Duration = duration;
        clipDef.FrameRate = 30.0f;

        std::string err;
        if (!AnimationAssetCodec::SaveAnimationClip(PathToUtf8(clipPath), clipDef, &err)) {
            return false;
        }

        AnimationStudioPanel panel;
        if (!panel.OpenAsset(clipPath, &err)) return false;
        if (!panel.InsertPositionKey("Spine", 0.0f, glm::vec3(0.0f, spineY0, 0.0f), &err)) return false;
        if (!panel.InsertPositionKey("Spine", duration, glm::vec3(0.0f, spineY1, 0.0f), &err)) return false;
        const glm::quat q0(1.0f, 0.0f, 0.0f, 0.0f);
        const glm::quat q1 = glm::angleAxis(glm::radians(armAngleDeg), glm::vec3(0.0f, 0.0f, 1.0f));
        if (!panel.InsertRotationKey("Arm", 0.0f, q0, &err)) return false;
        if (!panel.InsertRotationKey("Arm", duration * 0.5f, q1, &err)) return false;
        if (!panel.InsertRotationKey("Arm", duration, q0, &err)) return false;
        if (!panel.AddFloatCurve("Intensity", AnimationInterpolation::Linear, &err)) return false;
        if (!panel.InsertFloatCurveKey("Intensity", 0.0f, 0.1f, &err)) return false;
        if (!panel.InsertFloatCurveKey("Intensity", duration, curveEndValue, &err)) return false;
        if (addFootstepEvent) {
            AnimationEventDefinition ev;
            ev.Id = GenerateAnimationId();
            ev.Name = "Footstep";
            ev.Time = std::min(0.25f, duration * 0.5f);
            ev.StringParam = "Dirt";
            ev.FloatParam = 1.0f;
            ev.IntParam = 1;
            ev.JointRef = "Root";
            if (!panel.InsertEvent(ev, &err)) return false;
        }
        if (!panel.SaveClipDocument(&err)) return false;
        panel.Shutdown();

        if (!FileSystem::MakeAssetReference(clipPath, outAssetRef)) {
            outAssetRef = PathToUtf8(clipPath);
        }
        return true;
    }

    struct RigAndControllerFixture {
        std::filesystem::path SkelPath;
        std::filesystem::path MeshPath;
        SkeletonDefinition SkelDef;
        std::string SkelRef;
        std::string MeshRef;
        std::string IdleRef;
        std::string RunRef;
        std::string WalkFwdRef;
        std::string WalkLeftRef;
        std::string ActionRef;
        std::filesystem::path ControllerPath;
        std::string ControllerRef;
        std::string SpeedParamId;
        std::string AimParamId;
        std::string IdleStateId;
    };

    bool BuildControllerFixture(const std::filesystem::path& dir, RigAndControllerFixture& out) {
        std::vector<Bone> bones = {
            MakeBone(0, "Root",  -1, glm::vec3(0.0f, 0.0f, 0.0f)),
            MakeBone(1, "Spine",  0, glm::vec3(0.0f, 1.0f, 0.0f)),
            MakeBone(2, "Arm",    1, glm::vec3(0.4f, 0.2f, 0.0f)),
            MakeBone(3, "Hand",   2, glm::vec3(0.35f, 0.0f, 0.0f)),
            MakeBone(4, "Leg",    0, glm::vec3(0.2f, 0.0f, 0.0f))
        };
        if (!PublishTestRigAndMesh(dir, "CtrlHero", bones, out.SkelPath, out.MeshPath, out.SkelDef)) return false;
        if (!FileSystem::MakeAssetReference(out.SkelPath, out.SkelRef)) out.SkelRef = PathToUtf8(out.SkelPath);
        if (!FileSystem::MakeAssetReference(out.MeshPath, out.MeshRef)) out.MeshRef = PathToUtf8(out.MeshPath);

        if (!PublishSimpleClip(dir / "Idle.axleasset", "Idle", out.SkelPath, out.SkelDef, 1.0f, 1.0f, 1.05f, 5.0f, 0.5f, true, out.IdleRef)) return false;
        if (!PublishSimpleClip(dir / "Run.axleasset", "Run", out.SkelPath, out.SkelDef, 0.8f, 1.0f, 1.45f, 65.0f, 1.5f, false, out.RunRef)) return false;
        if (!PublishSimpleClip(dir / "WalkFwd.axleasset", "WalkFwd", out.SkelPath, out.SkelDef, 1.0f, 1.0f, 1.25f, 35.0f, 1.0f, false, out.WalkFwdRef)) return false;
        if (!PublishSimpleClip(dir / "WalkLeft.axleasset", "WalkLeft", out.SkelPath, out.SkelDef, 1.0f, 1.0f, 1.20f, 45.0f, 0.9f, false, out.WalkLeftRef)) return false;
        if (!PublishSimpleClip(dir / "ActionStrike.axleasset", "ActionStrike", out.SkelPath, out.SkelDef, 0.6f, 1.0f, 1.1f, 110.0f, 2.5f, false, out.ActionRef)) return false;

        AnimatorControllerDefinition starter;
        starter.SchemaVersion = 1;
        starter.Id = GenerateAnimationId();
        starter.Name = "HeroController";
        starter.SkeletonRef = out.SkelRef;
        starter.CompatibilitySignature = out.SkelDef.CompatibilitySignature;

        StateDefinition idle;
        idle.Id = GenerateAnimationId();
        idle.Name = "Idle";
        idle.NodeType = AnimationNodeType::Clip;
        idle.MotionAssetRef = out.IdleRef;
        idle.GraphPosition = glm::vec2(80.0f, 120.0f);
        starter.States.push_back(idle);
        starter.EntryStateId = idle.Id;

        out.IdleStateId = idle.Id;
        out.ControllerPath = dir / "HeroController.axleasset";
        std::string err;
        if (!AnimationAssetCodec::SaveAnimatorController(PathToUtf8(out.ControllerPath), starter, &err)) return false;
        if (!FileSystem::MakeAssetReference(out.ControllerPath, out.ControllerRef)) {
            out.ControllerRef = PathToUtf8(out.ControllerPath);
        }
        return true;
    }

    bool TestControllerDirectedFSMAndTelemetry(ScratchAssetEnv& env) {
        RigAndControllerFixture fx;
        B21_CHECK(BuildControllerFixture(env.Assets / "characters" / "fsm", fx));

        ImGuiHeadlessContext ui;
        AnimationStudioPanel panel;
        panel.SetPreviewSize(480, 360);
        std::string err;
        B21_CHECK(panel.OpenAsset(fx.ControllerPath, &err));
        B21_CHECK(panel.GetMode() == AnimationStudioMode::Controller);

        // 1. Author Parameters
        ParameterDefinition pSpeed;
        pSpeed.Id = GenerateAnimationId();
        pSpeed.Name = "Speed";
        pSpeed.Type = AnimatorParameterType::Float;
        pSpeed.Default = 0.0f;
        fx.SpeedParamId = pSpeed.Id;
        B21_CHECK(panel.AddControllerParameter(pSpeed, &err));

        ParameterDefinition pMoveX;
        pMoveX.Id = GenerateAnimationId();
        pMoveX.Name = "MoveX";
        pMoveX.Type = AnimatorParameterType::Float;
        pMoveX.Default = 0.0f;
        B21_CHECK(panel.AddControllerParameter(pMoveX, &err));

        ParameterDefinition pMoveY;
        pMoveY.Id = GenerateAnimationId();
        pMoveY.Name = "MoveY";
        pMoveY.Type = AnimatorParameterType::Float;
        pMoveY.Default = 0.0f;
        B21_CHECK(panel.AddControllerParameter(pMoveY, &err));

        ParameterDefinition pAlert;
        pAlert.Id = GenerateAnimationId();
        pAlert.Name = "Alert";
        pAlert.Type = AnimatorParameterType::Bool;
        pAlert.Default = false;
        B21_CHECK(panel.AddControllerParameter(pAlert, &err));

        ParameterDefinition pJump;
        pJump.Id = GenerateAnimationId();
        pJump.Name = "Jump";
        pJump.Type = AnimatorParameterType::Trigger;
        pJump.Default = false;
        B21_CHECK(panel.AddControllerParameter(pJump, &err));

        ParameterDefinition pAimWeight;
        pAimWeight.Id = GenerateAnimationId();
        pAimWeight.Name = "AimWeight";
        pAimWeight.Type = AnimatorParameterType::Float;
        pAimWeight.Default = 0.0f;
        fx.AimParamId = pAimWeight.Id;
        B21_CHECK(panel.AddControllerParameter(pAimWeight, &err));

        // 2. Author Clip, BlendSpace1D, and BlendSpace2D states
        StateDefinition sRun;
        sRun.Id = GenerateAnimationId();
        sRun.Name = "Run";
        sRun.NodeType = AnimationNodeType::Clip;
        sRun.MotionAssetRef = fx.RunRef;
        sRun.GraphPosition = glm::vec2(440.0f, 120.0f);
        B21_CHECK(panel.AddControllerState(sRun, &err));

        StateDefinition sBs1;
        sBs1.Id = GenerateAnimationId();
        sBs1.Name = "Locomotion1D";
        sBs1.NodeType = AnimationNodeType::BlendSpace1D;
        sBs1.BlendParameterX = "Speed";
        sBs1.GraphPosition = glm::vec2(80.0f, 340.0f);
        sBs1.BlendPoints.push_back({ 0.0f, fx.IdleRef, GenerateAnimationId(), glm::vec2(0.0f) });
        sBs1.BlendPoints.push_back({ 1.0f, fx.RunRef, GenerateAnimationId(), glm::vec2(1.0f, 0.0f) });
        B21_CHECK(panel.AddControllerState(sBs1, &err));

        StateDefinition sBs2;
        sBs2.Id = GenerateAnimationId();
        sBs2.Name = "Locomotion2D";
        sBs2.NodeType = AnimationNodeType::BlendSpace2D;
        sBs2.BlendParameterX = "MoveX";
        sBs2.BlendParameterY = "MoveY";
        sBs2.GraphPosition = glm::vec2(440.0f, 340.0f);
        sBs2.BlendPoints.push_back({ 0.0f, fx.IdleRef, GenerateAnimationId(), glm::vec2(0.0f, 0.0f) });
        sBs2.BlendPoints.push_back({ 0.0f, fx.WalkFwdRef, GenerateAnimationId(), glm::vec2(1.0f, 0.0f) });
        sBs2.BlendPoints.push_back({ 0.0f, fx.WalkLeftRef, GenerateAnimationId(), glm::vec2(0.0f, 1.0f) });
        B21_CHECK(panel.AddControllerState(sBs2, &err));

        // 3. Author Transitions: bidirectional Idle <-> Run (Crossfade + OR-of-AND vs Inertialize), AnyState, and Self-loop
        TransitionDefinition tIdleToRun;
        tIdleToRun.Id = GenerateAnimationId();
        tIdleToRun.FromState = fx.IdleStateId;
        tIdleToRun.ToState = sRun.Id;
        tIdleToRun.BlendMode = TransitionBlendMode::Crossfade;
        tIdleToRun.CrossfadeSeconds = 0.30f;
        tIdleToRun.AllowInterruption = true;
        {
            ConditionGroupDefinition grp0;
            grp0.Conditions.push_back({ pSpeed.Id, ConditionOperator::Greater, 0.5f });
            grp0.Conditions.push_back({ pAlert.Id, ConditionOperator::IsTrue, false });
            ConditionGroupDefinition grp1;
            grp1.Conditions.push_back({ pSpeed.Id, ConditionOperator::Greater, 0.9f });
            tIdleToRun.ConditionGroups.push_back(grp0);
            tIdleToRun.ConditionGroups.push_back(grp1);
        }
        B21_CHECK(panel.AddControllerTransition(tIdleToRun, &err));

        TransitionDefinition tRunToIdle;
        tRunToIdle.Id = GenerateAnimationId();
        tRunToIdle.FromState = sRun.Id;
        tRunToIdle.ToState = fx.IdleStateId;
        tRunToIdle.BlendMode = TransitionBlendMode::Inertialize;
        tRunToIdle.CrossfadeSeconds = 0.25f;
        {
            ConditionGroupDefinition grp;
            grp.Conditions.push_back({ pSpeed.Id, ConditionOperator::Less, 0.2f });
            tRunToIdle.ConditionGroups.push_back(grp);
        }
        B21_CHECK(panel.AddControllerTransition(tRunToIdle, &err));

        TransitionDefinition tAnyJump;
        tAnyJump.Id = GenerateAnimationId();
        tAnyJump.IsAnyState = true;
        tAnyJump.ToState = fx.IdleStateId;
        tAnyJump.BlendMode = TransitionBlendMode::Crossfade;
        tAnyJump.CrossfadeSeconds = 0.15f;
        {
            ConditionGroupDefinition grp;
            grp.Conditions.push_back({ pJump.Id, ConditionOperator::Triggered, false });
            tAnyJump.ConditionGroups.push_back(grp);
        }
        B21_CHECK(panel.AddControllerTransition(tAnyJump, &err));

        TransitionDefinition tRunSelf;
        tRunSelf.Id = GenerateAnimationId();
        tRunSelf.FromState = sRun.Id;
        tRunSelf.ToState = sRun.Id;
        tRunSelf.CanTransitionToSelf = true;
        tRunSelf.BlendMode = TransitionBlendMode::Crossfade;
        tRunSelf.CrossfadeSeconds = 0.15f;
        {
            ConditionGroupDefinition grp;
            grp.Conditions.push_back({ pSpeed.Id, ConditionOperator::Greater, 0.8f });
            grp.Conditions.push_back({ pAlert.Id, ConditionOperator::IsFalse, false });
            tRunSelf.ConditionGroups.push_back(grp);
        }
        B21_CHECK(panel.AddControllerTransition(tRunSelf, &err));

        // 4. Author AvatarMask + Override Layer + Additive Layer + OneShotAction (with Undo/Redo reorder test)
        AvatarMaskDefinition upperMask;
        upperMask.Id = GenerateAnimationId();
        upperMask.Name = "UpperBodyMask";
        upperMask.DefaultIncluded = false;
        upperMask.BoneWeights.push_back({ "Arm", 1.0f });
        upperMask.BoneWeights.push_back({ "Hand", 1.0f });
        B21_CHECK(panel.AddControllerMask(upperMask, &err));

        AnimationLayerDefinition overrideLayer;
        overrideLayer.Id = GenerateAnimationId();
        overrideLayer.Name = "UpperAim";
        overrideLayer.Mode = AnimationLayerMode::Override;
        overrideLayer.DefaultWeight = 0.0f;
        overrideLayer.WeightParameter = "AimWeight";
        overrideLayer.MaskId = upperMask.Id;
        overrideLayer.ClipRef = fx.WalkFwdRef;
        B21_CHECK(panel.AddControllerLayer(overrideLayer, &err));

        AnimationLayerDefinition additiveLayer;
        additiveLayer.Id = GenerateAnimationId();
        additiveLayer.Name = "ArmAdditive";
        additiveLayer.Mode = AnimationLayerMode::Additive;
        additiveLayer.DefaultWeight = 0.25f;
        additiveLayer.MaskId = upperMask.Id;
        additiveLayer.ClipRef = fx.WalkLeftRef;
        additiveLayer.ReferencePoseClipRef = fx.IdleRef;
        B21_CHECK(panel.AddControllerLayer(additiveLayer, &err));

        B21_CHECK(panel.ReorderControllerLayers(0, 1, &err));
        B21_CHECK(panel.ControllerDocument().GetDefinition().Layers[0].Id == additiveLayer.Id);
        B21_CHECK(panel.ControllerDocument().Undo());
        B21_CHECK(panel.ControllerDocument().GetDefinition().Layers[0].Id == overrideLayer.Id);
        B21_CHECK(panel.ControllerDocument().Redo());
        B21_CHECK(panel.ControllerDocument().GetDefinition().Layers[0].Id == additiveLayer.Id);
        B21_CHECK(panel.ReorderControllerLayers(0, 1, &err)); // keep UpperAim at 0, ArmAdditive at 1

        OneShotActionDefinition slashAction;
        slashAction.Id = GenerateAnimationId();
        slashAction.Name = "Slash";
        slashAction.ClipRef = fx.ActionRef;
        slashAction.LayerId = overrideLayer.Id;
        slashAction.MaskId = upperMask.Id;
        slashAction.FadeInSeconds = 0.05f;
        slashAction.FadeOutSeconds = 0.10f;
        slashAction.FadeMode = TransitionBlendMode::Crossfade;
        B21_CHECK(panel.AddControllerAction(slashAction, &err));

        B21_CHECK(panel.GetControllerCompileErrors().empty());
        B21_CHECK(panel.GetLastValidControllerProgram() != nullptr);

        // 5. Render headless Controller UI frame so NodeCanvasWidget has screen layout
        panel.SetOpen(true);
        panel.SetMode(AnimationStudioMode::Controller);
        ImGui::NewFrame();
        panel.RenderWorkspaceView(ImVec2(0.0f, 0.0f), ImVec2(1440.0f, 900.0f), "B21CtrlCanvas");
        ImGui::Render();

        const NodeCanvasModel canvasModel = panel.BuildControllerCanvasModel();
        uint64_t idleNodeId = 0, runNodeId = 0;
        bool hasAnyStateNode = false;
        for (const auto& node : canvasModel.Nodes) {
            if (node.Title == "Any State") hasAnyStateNode = true;
            if (node.Title == "Idle" || node.Title == "Idle [Entry]") idleNodeId = node.ID;
            if (node.Title == "Run" || node.Title == "Run [Entry]") runNodeId = node.ID;
        }
        B21_CHECK(hasAnyStateNode && idleNodeId != 0 && runNodeId != 0);

        size_t wireFwd = SIZE_MAX, wireRev = SIZE_MAX, wireSelf = SIZE_MAX;
        for (size_t i = 0; i < canvasModel.Wires.size(); ++i) {
            const auto& w = canvasModel.Wires[i];
            B21_CHECK(w.Directed);
            if (w.FromNodeID == idleNodeId && w.ToNodeID == runNodeId) wireFwd = i;
            if (w.FromNodeID == runNodeId && w.ToNodeID == idleNodeId) wireRev = i;
            if (w.FromNodeID == runNodeId && w.ToNodeID == runNodeId) wireSelf = i;
        }
        B21_CHECK(wireFwd != SIZE_MAX && wireRev != SIZE_MAX && wireSelf != SIZE_MAX);

        const auto optMidFwd = panel.ControllerCanvas().GetWireMidpointScreenPos(wireFwd, canvasModel);
        const auto optMidRev = panel.ControllerCanvas().GetWireMidpointScreenPos(wireRev, canvasModel);
        B21_CHECK(optMidFwd.has_value() && optMidRev.has_value());
        const ImVec2 midFwd = *optMidFwd;
        const ImVec2 midRev = *optMidRev;
        const float midDist = std::hypot(midFwd.x - midRev.x, midFwd.y - midRev.y);
        B21_CHECK(midDist >= 20.0f);
        B21_CHECK(panel.ControllerCanvas().HitTestWire(midFwd, canvasModel, 14.0f) == static_cast<int>(wireFwd));
        B21_CHECK(panel.ControllerCanvas().HitTestWire(midRev, canvasModel, 14.0f) == static_cast<int>(wireRev));

        // 6. Live Pose VM telemetry, zero-weight pruning, and host SceneEventBus isolation
        auto hostScene = std::make_shared<Scene>();
        size_t hostEventCount = 0;
        hostScene->GetEventBus().Subscribe("Footstep", UUID(999), [&](const SceneEvent&) { ++hostEventCount; });
        panel.SetSceneContext(hostScene.get());

        ControllerLiveTelemetry tel0 = panel.GetControllerTelemetry();
        B21_CHECK(tel0.HasValidProgram);
        B21_CHECK(tel0.ActiveStateName == "Idle");
        B21_CHECK(tel0.TotalOps > 0 && tel0.ExecutedOps > 0);
        B21_CHECK(tel0.PrunedOps > 0); // AimWeight == 0.0f prunes UpperAim layer ops

        // Step Idle across Footstep event time (t = 0.25s)
        for (int s = 0; s < 20; ++s) {
            panel.StepControllerPreview(1.0f / 60.0f);
        }
        B21_CHECK(!panel.GetPreviewRecentEvents().empty());
        B21_CHECK(hostScene->GetEventBus().Drain() == 0);
        B21_CHECK(hostEventCount == 0);
        {
            ControllerLiveTelemetry telEv = panel.GetControllerTelemetry();
            B21_CHECK(!telEv.CurveValues.empty());
        }

        // Enabling AimWeight reduces PrunedOps
        panel.SetPreviewControllerParameterFloat("AimWeight", 1.0f);
        panel.StepControllerPreview(1.0f / 60.0f);
        ControllerLiveTelemetry telActiveLayer = panel.GetControllerTelemetry();
        B21_CHECK(telActiveLayer.PrunedOps < tel0.PrunedOps);
        panel.SetPreviewControllerParameterFloat("AimWeight", 0.0f);
        panel.StepControllerPreview(1.0f / 60.0f);
        panel.SetSceneContext(nullptr);

        // Drive Crossfade transition via OR-of-AND group (Speed=0.65 & Alert=true)
        panel.SetPreviewControllerParameterFloat("Speed", 0.65f);
        panel.SetPreviewControllerParameterBool("Alert", true);
        panel.StepControllerPreview(0.10f);
        ControllerLiveTelemetry telFade = panel.GetControllerTelemetry();
        B21_CHECK(telFade.IsTransitioning);
        B21_CHECK(telFade.TransitionProgress > 0.0f && telFade.TransitionProgress < 1.0f);
        {
            const NodeCanvasModel fadeModel = panel.BuildControllerCanvasModel();
            B21_CHECK(fadeModel.Wires[wireFwd].FadeHighlight > 0.0f);
        }
        panel.StepControllerPreview(0.30f);
        B21_CHECK(panel.GetControllerTelemetry().ActiveStateName == "Run");

        // Drive Inertialize transition back to Idle
        panel.SetPreviewControllerParameterFloat("Speed", 0.0f);
        panel.SetPreviewControllerParameterBool("Alert", false);
        panel.StepControllerPreview(0.05f);
        ControllerLiveTelemetry telInert = panel.GetControllerTelemetry();
        B21_CHECK(telInert.IsInertializing);
        B21_CHECK(telInert.InertializeProgress > 0.0f);
        panel.StepControllerPreview(0.30f);
        B21_CHECK(panel.GetControllerTelemetry().ActiveStateName == "Idle");

        // Trigger OneShotAction in preview
        ActionCommandResult actRes = panel.TriggerPreviewControllerAction("Slash");
        B21_CHECK(actRes.Status == ActionCommandStatus::Accepted);
        panel.StepControllerPreview(0.05f);

        // 7. Layout-only Move preserves SemanticRevision & supports single-command Undo
        const uint64_t semRevBeforeMove = panel.GetLastValidControllerProgram()->SemanticRevision;
        const glm::vec2 origPos = panel.ControllerDocument().GetDefinition().States[0].GraphPosition;
        B21_CHECK(panel.MoveControllerStateGraphPositions({ { fx.IdleStateId, glm::vec2(140.0f, 185.0f) } }, &err));
        B21_CHECK(panel.GetLastValidControllerProgram()->SemanticRevision == semRevBeforeMove);
        B21_CHECK(NearFloat(panel.ControllerDocument().GetDefinition().States[0].GraphPosition.x, 140.0f));
        B21_CHECK(panel.ControllerDocument().Undo());
        B21_CHECK(NearFloat(panel.ControllerDocument().GetDefinition().States[0].GraphPosition.x, origPos.x));

        // 8. Compile-failure retains last valid program and flags offending node
        const auto lastValidProg = panel.GetLastValidControllerProgram();
        StateDefinition brokenRun = sRun;
        brokenRun.MotionAssetRef = "missing/does_not_exist_clip.axleasset";
        B21_CHECK(panel.UpdateControllerState(brokenRun, &err));
        B21_CHECK(!panel.GetControllerCompileErrors().empty());
        B21_CHECK(!panel.GetControllerErrorNodeIds().empty());
        B21_CHECK(panel.GetLastValidControllerProgram() == lastValidProg);
        {
            const NodeCanvasModel errModel = panel.BuildControllerCanvasModel();
            bool foundErrNode = false;
            for (const auto& n : errModel.Nodes) {
                if (n.ID == runNodeId && n.HasError) foundErrNode = true;
            }
            B21_CHECK(foundErrNode);
        }
        B21_CHECK(panel.ControllerDocument().Undo());
        panel.StepControllerPreview(0.0f);
        B21_CHECK(panel.GetControllerCompileErrors().empty());

        // 9. Double-click State -> Clip Mode preserves camera & socket preview state
        panel.SetPreviewCameraOrbit(72.0f, -15.0f, 1.65f, glm::vec3(0.1f, 0.2f, 0.0f));
        panel.SetPreviewSocketTest(true, "Hand", glm::vec3(0.0f, 0.1f, 0.0f));
        B21_CHECK(panel.OpenStateClipInClipMode(fx.IdleStateId, &err));
        B21_CHECK(panel.GetMode() == AnimationStudioMode::Clip);
        B21_CHECK(NearFloat(panel.GetCameraYaw(), 72.0f));
        B21_CHECK(NearFloat(panel.GetCameraPitch(), -15.0f));
        B21_CHECK(NearFloat(panel.GetCameraZoom(), 1.65f));
        B21_CHECK(NearVec3(panel.GetCameraPanOffset(), glm::vec3(0.1f, 0.2f, 0.0f)));
        B21_CHECK(panel.IsPreviewSocketTestEnabled());

        // 10. Headless ImGui sweep across wide & compact layouts and all 5 Controller tabs + 1D/2D BlendSpace plots
        panel.SetMode(AnimationStudioMode::Controller);
        const std::pair<float, float> layouts[2] = { { 1440.0f, 900.0f }, { 960.0f, 620.0f } };
        const ControllerAuthoringTab tabs[5] = {
            ControllerAuthoringTab::Inspector,
            ControllerAuthoringTab::Parameters,
            ControllerAuthoringTab::Masks,
            ControllerAuthoringTab::Layers,
            ControllerAuthoringTab::Actions
        };
        const AnimationId plotSelectStates[2] = { sBs1.Id, sBs2.Id };
        for (int li = 0; li < 2; ++li) {
            ImGui::GetIO().DisplaySize = ImVec2(layouts[li].first, layouts[li].second);
            for (int ti = 0; ti < 5; ++ti) {
                panel.SetControllerTab(tabs[ti]);
                panel.ControllerDocument().SelectState(plotSelectStates[ti % 2]);
                ImGui::NewFrame();
                panel.RenderWorkspaceView(ImVec2(0.0f, 0.0f),
                                          ImVec2(layouts[li].first, layouts[li].second),
                                          "B21CtrlSweep");
                ImGui::Render();
            }
        }

        // 11. Save and reopen in a fresh AnimationStudioPanel
        B21_CHECK(panel.SaveControllerDocument(&err));
        panel.Shutdown();

        AnimationStudioPanel panel2;
        panel2.SetPreviewSize(480, 360);
        B21_CHECK(panel2.OpenAsset(fx.ControllerPath, &err));
        B21_CHECK(panel2.GetMode() == AnimationStudioMode::Controller);
        B21_CHECK(panel2.ControllerDocument().GetDefinition().Parameters.size() == 6);
        B21_CHECK(panel2.ControllerDocument().GetDefinition().States.size() == 4);
        B21_CHECK(panel2.ControllerDocument().GetDefinition().Transitions.size() == 4);
        B21_CHECK(panel2.ControllerDocument().GetDefinition().Masks.size() == 1);
        B21_CHECK(panel2.ControllerDocument().GetDefinition().Layers.size() == 2);
        B21_CHECK(panel2.ControllerDocument().GetDefinition().Actions.size() == 1);
        B21_CHECK(panel2.GetLastValidControllerProgram() != nullptr);
        panel2.Shutdown();

        std::cout << "[AnimationStudioB21] TestControllerDirectedFSMAndTelemetry PASS\n";
        return true;
    }

    bool TestScenePrefabDuplicationRenameUniqueDepsAndParity(ScratchAssetEnv& env) {
        RigAndControllerFixture fx;
        B21_CHECK(BuildControllerFixture(env.Assets / "characters" / "runtime", fx));

        // Build full multi-layer controller for runtime binding, duplication & parity tests
        std::string err;
        {
            ImGuiHeadlessContext ui;
            AnimationStudioPanel panel;
            B21_CHECK(panel.OpenAsset(fx.ControllerPath, &err));

            ParameterDefinition pSpeed{ GenerateAnimationId(), "Speed", AnimatorParameterType::Float, 0.0f, 0.0f };
            fx.SpeedParamId = pSpeed.Id;
            B21_CHECK(panel.AddControllerParameter(pSpeed, &err));

            ParameterDefinition pAim{ GenerateAnimationId(), "AimWeight", AnimatorParameterType::Float, 0.0f, 0.0f };
            fx.AimParamId = pAim.Id;
            B21_CHECK(panel.AddControllerParameter(pAim, &err));

            StateDefinition sRun;
            sRun.Id = GenerateAnimationId();
            sRun.Name = "Run";
            sRun.NodeType = AnimationNodeType::Clip;
            sRun.MotionAssetRef = fx.RunRef;
            sRun.GraphPosition = glm::vec2(400.0f, 120.0f);
            B21_CHECK(panel.AddControllerState(sRun, &err));

            TransitionDefinition tr;
            tr.Id = GenerateAnimationId();
            tr.FromState = fx.IdleStateId;
            tr.ToState = sRun.Id;
            tr.BlendMode = TransitionBlendMode::Crossfade;
            tr.CrossfadeSeconds = 0.25f;
            {
                ConditionGroupDefinition g;
                g.Conditions.push_back({ pSpeed.Id, ConditionOperator::Greater, 0.4f });
                tr.ConditionGroups.push_back(g);
            }
            B21_CHECK(panel.AddControllerTransition(tr, &err));

            AvatarMaskDefinition mask;
            mask.Id = GenerateAnimationId();
            mask.Name = "ArmMask";
            mask.DefaultIncluded = false;
            mask.BoneWeights.push_back({ "Arm", 1.0f });
            mask.BoneWeights.push_back({ "Hand", 1.0f });
            B21_CHECK(panel.AddControllerMask(mask, &err));

            AnimationLayerDefinition aimLayer;
            aimLayer.Id = GenerateAnimationId();
            aimLayer.Name = "AimOverride";
            aimLayer.Mode = AnimationLayerMode::Override;
            aimLayer.DefaultWeight = 0.0f;
            aimLayer.WeightParameter = "AimWeight";
            aimLayer.MaskId = mask.Id;
            aimLayer.ClipRef = fx.WalkFwdRef;
            B21_CHECK(panel.AddControllerLayer(aimLayer, &err));

            OneShotActionDefinition slash;
            slash.Id = GenerateAnimationId();
            slash.Name = "Slash";
            slash.ClipRef = fx.ActionRef;
            slash.LayerId = aimLayer.Id;
            slash.MaskId = mask.Id;
            slash.FadeInSeconds = 0.05f;
            slash.FadeOutSeconds = 0.1f;
            B21_CHECK(panel.AddControllerAction(slash, &err));

            B21_CHECK(panel.SaveControllerDocument(&err));
            panel.Shutdown();
        }

        // 1. Scene + Prefab/Assembly assignment + DuplicateEntity program sharing & independent instance state
        auto scene = std::make_shared<Scene>();
        Entity actorA = scene->CreateEntity("HeroA");
        auto& meshA = actorA.AddComponent<SkeletalMeshComponent>(nullptr, fx.MeshRef, fx.SkelRef);
        auto& animA = actorA.AddComponent<AnimatorComponent>();
        animA.ControllerPath = fx.ControllerRef;
        animA.FloatOverrides[fx.SpeedParamId] = 0.75f;
        B21_CHECK(ResolveAnimationBinding(&meshA, &animA));
        B21_CHECK(animA.AnimatorInstance != nullptr);
        B21_CHECK(NearFloat(animA.AnimatorInstance->GetFloat("Speed"), 0.75f));

        // Dependency enumeration
        std::vector<AnimationDependencyEdge> edges;
        EnumerateEntityAnimationDependencies(&meshA, &animA, edges);
        B21_CHECK(!edges.empty());
        {
            AnimatorControllerDefinition loadedCtrl;
            B21_CHECK(AnimationAssetCodec::LoadAnimatorController(PathToUtf8(fx.ControllerPath), loadedCtrl, &err));
            std::vector<AnimationDependencyEdge> ctrlEdges;
            EnumerateAnimatorControllerDependencies(loadedCtrl, ctrlEdges);
            B21_CHECK(ctrlEdges.size() >= 3);
        }

        // Assembly / PrefabInstanceComponent round-trip
        const std::filesystem::path asmPath = env.Assets / "prefabs" / "HeroActor.axle";
        std::filesystem::create_directories(asmPath.parent_path());
        B21_CHECK(AssemblySerializer::Serialize(asmPath, actorA));
        Entity prefabHero = AssemblySerializer::Deserialize(asmPath, scene.get(), nullptr, glm::vec3(2.0f, 0.0f, 0.0f));
        B21_CHECK((bool)prefabHero);
        B21_CHECK(prefabHero.HasComponent<PrefabInstanceComponent>());
        B21_CHECK(prefabHero.GetComponent<PrefabInstanceComponent>().IsRoot);
        B21_CHECK(prefabHero.HasComponent<AnimatorComponent>());
        B21_CHECK(prefabHero.GetComponent<AnimatorComponent>().AnimatorInstance != nullptr);
        B21_CHECK(NearFloat(prefabHero.GetComponent<AnimatorComponent>().AnimatorInstance->GetFloat("Speed"), 0.75f));

        // DuplicateEntity shares CompiledControllerProgram* while keeping runtime state independent
        Entity actorB = scene->DuplicateEntity(actorA);
        B21_CHECK((bool)actorB && actorB.HasComponent<AnimatorComponent>());
        auto& animB = actorB.GetComponent<AnimatorComponent>();
        B21_CHECK(animB.AnimatorInstance != nullptr);
        B21_CHECK(animA.AnimatorInstance->GetCompiledProgram().get() == animB.AnimatorInstance->GetCompiledProgram().get());

        // Mutate layer weight on A only -> A arm pose diverges from B
        animA.AnimatorInstance->SetFloat("AimWeight", 1.0f);
        animA.AnimatorInstance->Update(0.25f);
        animB.AnimatorInstance->SetFloat("AimWeight", 0.0f);
        animB.AnimatorInstance->Update(0.25f);
        const int armIdx = animA.AnimatorInstance->GetSkeleton()->FindBoneIndex("Arm");
        B21_CHECK(armIdx >= 0);
        const glm::quat armRotA = animA.AnimatorInstance->GetCurrentPose().Transforms[armIdx].Rotation;
        const glm::quat armRotB = animB.AnimatorInstance->GetCurrentPose().Transforms[armIdx].Rotation;
        B21_CHECK(!NearQuat(armRotA, armRotB, 1e-3f));

        // 2. Rename parameter preserves ID-keyed FloatOverrides
        {
            AnimatorControllerDefinition renamedDef;
            B21_CHECK(AnimationAssetCodec::LoadAnimatorController(PathToUtf8(fx.ControllerPath), renamedDef, &err));
            for (auto& p : renamedDef.Parameters) {
                if (p.Id == fx.SpeedParamId) {
                    p.Name = "MoveSpeed";
                }
            }
            B21_CHECK(AnimationAssetCodec::SaveAnimatorController(PathToUtf8(fx.ControllerPath), renamedDef, &err));

            Entity renameTest = scene->CreateEntity("RenameCheck");
            auto& rMesh = renameTest.AddComponent<SkeletalMeshComponent>(nullptr, fx.MeshRef, fx.SkelRef);
            auto& rAnim = renameTest.AddComponent<AnimatorComponent>();
            rAnim.ControllerPath = fx.ControllerRef;
            rAnim.FloatOverrides[fx.SpeedParamId] = 0.75f;
            B21_CHECK(ResolveAnimationBinding(&rMesh, &rAnim));
            B21_CHECK(rAnim.AnimatorInstance != nullptr);
            B21_CHECK(NearFloat(rAnim.AnimatorInstance->GetFloat("MoveSpeed"), 0.75f));
        }

        // 3. MakeUniqueAnimatorController produces distinct controller asset + UUID
        {
            AnimatorControllerDefinition origDef;
            B21_CHECK(AnimationAssetCodec::LoadAnimatorController(PathToUtf8(fx.ControllerPath), origDef, &err));

            std::string uniqueRef;
            B21_CHECK(MakeUniqueAnimatorController(&actorB.GetComponent<SkeletalMeshComponent>(),
                                                   animB, "", &uniqueRef, &err));
            B21_CHECK(animB.IsUnique);
            B21_CHECK(!uniqueRef.empty() && uniqueRef != fx.ControllerRef);

            const std::string resolvedUnique = PathToUtf8(FileSystem::ResolveAssetPath(uniqueRef));
            AnimatorControllerDefinition uniqueDef;
            B21_CHECK(AnimationAssetCodec::LoadAnimatorController(resolvedUnique, uniqueDef, &err));
            B21_CHECK(uniqueDef.Id != origDef.Id);
            B21_CHECK(animB.AnimatorInstance != nullptr);
        }

        // 4. Editor Play (Scene::Copy) vs Standalone Runtime (SceneSerializer) Parity
        auto paritySrc = std::make_shared<Scene>();
        Entity srcActor = paritySrc->CreateEntity("ParityHero");
        auto& pMesh = srcActor.AddComponent<SkeletalMeshComponent>(nullptr, fx.MeshRef, fx.SkelRef);
        auto& pAnim = srcActor.AddComponent<AnimatorComponent>();
        pAnim.ControllerPath = fx.ControllerRef;
        pAnim.FloatOverrides[fx.SpeedParamId] = 0.85f;
        pAnim.FloatOverrides[fx.AimParamId] = 0.60f;
        B21_CHECK(ResolveAnimationBinding(&pMesh, &pAnim));

        // Editor Play clone
        auto playScene = Scene::Copy(paritySrc);
        B21_CHECK(playScene != nullptr);
        Entity playActor = playScene->GetEntityByUUID(srcActor.GetUUID());
        B21_CHECK((bool)playActor && playActor.HasComponent<AnimatorComponent>());

        // Standalone Runtime deserialize
        SceneSerializer ser(paritySrc.get());
        const std::string sceneData = ser.SerializeToString();
        auto runtimeScene = std::make_shared<Scene>();
        SceneSerializer deser(runtimeScene.get());
        B21_CHECK(deser.DeserializeFromString(sceneData));
        Entity runtimeActor = runtimeScene->GetEntityByUUID(srcActor.GetUUID());
        B21_CHECK((bool)runtimeActor && runtimeActor.HasComponent<AnimatorComponent>());

        playScene->OnRuntimeStart(nullptr);
        runtimeScene->OnRuntimeStart(nullptr);
        B21_CHECK(playActor.GetComponent<AnimatorComponent>().AnimatorInstance != nullptr);
        B21_CHECK(runtimeActor.GetComponent<AnimatorComponent>().AnimatorInstance != nullptr);
        B21_CHECK(playActor.GetComponent<AnimatorComponent>().AnimatorInstance->TriggerAction("Slash").Status == ActionCommandStatus::Accepted);
        B21_CHECK(runtimeActor.GetComponent<AnimatorComponent>().AnimatorInstance->TriggerAction("Slash").Status == ActionCommandStatus::Accepted);

        const Timestep fixedDt(1.0f / 60.0f);
        for (int i = 0; i < 30; ++i) {
            playScene->ExecuteAnimationVFXPhase(fixedDt, nullptr);
            runtimeScene->ExecuteAnimationVFXPhase(fixedDt, nullptr);
        }

        const auto& playAnimInst = *playActor.GetComponent<AnimatorComponent>().AnimatorInstance;
        const auto& rtAnimInst = *runtimeActor.GetComponent<AnimatorComponent>().AnimatorInstance;
        B21_CHECK(playAnimInst.GetCurrentStateName() == rtAnimInst.GetCurrentStateName());

        const auto& playPose = playAnimInst.GetCurrentPose();
        const auto& rtPose = rtAnimInst.GetCurrentPose();
        B21_CHECK(playPose.Transforms.size() == rtPose.Transforms.size());
        for (size_t b = 0; b < playPose.Transforms.size(); ++b) {
            B21_CHECK(NearVec3(playPose.Transforms[b].Translation, rtPose.Transforms[b].Translation));
            B21_CHECK(NearQuat(playPose.Transforms[b].Rotation, rtPose.Transforms[b].Rotation));
            B21_CHECK(NearVec3(playPose.Transforms[b].Scale, rtPose.Transforms[b].Scale));
        }

        const auto& playCurves = playAnimInst.GetCurveValues();
        const auto& rtCurves = rtAnimInst.GetCurveValues();
        B21_CHECK(playCurves.size() == rtCurves.size() && !playCurves.empty());
        for (size_t c = 0; c < playCurves.size(); ++c) {
            B21_CHECK(NearFloat(playCurves[c], rtCurves[c]));
        }

        std::cout << "[AnimationStudioB21] TestScenePrefabDuplicationRenameUniqueDepsAndParity PASS\n";
        return true;
    }

    bool RunCpuTests() {
        ScratchAssetEnv env("cpu");
        B21_CHECK(TestControllerDirectedFSMAndTelemetry(env));
        B21_CHECK(TestScenePrefabDuplicationRenameUniqueDepsAndParity(env));
        std::cout << "[AnimationStudioB21] cpu PASS\n";
        return true;
    }

    bool RunGpuTests(RHIType backend, const std::string& label) {
        const std::filesystem::path fixtures = AXLE_ANIMATION_FIXTURES_DIR;
        ScratchAssetEnv env(label);

        RHIDeviceDesc devDesc;
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.EnableValidation = true;
        devDesc.EnableNRIValidation = true;
        devDesc.Headless = true;
        const uint64_t valErrorsBefore = GetRHIValidationErrorCount();
        B21_CHECK(RHIDevice::Get().Init(devDesc));
        B21_CHECK(RHIDevice::Get().IsNativeReady() && RHIDevice::Get().GetBackend() == backend);

        {
            std::string diag;
            const auto charDir = env.Assets / "characters" / "gpu_b21";
            CharacterImportOptions opts;
            opts.BaseName = "GpuB21Hero";
            opts.ImportClips = true;
            opts.CreateStarterController = false;
            CharacterImportResult charRes;
            B21_CHECK(SkeletalMeshImporter::ImportCharacterToAssets(fixtures / "HelperSkin.fbx", charDir, opts, charRes, &diag));
            B21_CHECK(!charRes.ClipPaths.empty());

            SkeletonDefinition skelDef;
            B21_CHECK(AnimationAssetCodec::LoadSkeleton(PathToUtf8(charRes.SkeletonPath), skelDef, &diag));
            B21_CHECK(!skelDef.Bones.empty());

            std::string skelRef, clip0Ref, clip1Ref;
            B21_CHECK(FileSystem::MakeAssetReference(charRes.SkeletonPath, skelRef));
            B21_CHECK(FileSystem::MakeAssetReference(charRes.ClipPaths[0], clip0Ref));
            clip1Ref = (charRes.ClipPaths.size() > 1 && FileSystem::MakeAssetReference(charRes.ClipPaths[1], clip1Ref))
                ? clip1Ref : clip0Ref;

            AnimatorControllerDefinition ctrlDef;
            ctrlDef.SchemaVersion = 1;
            ctrlDef.Id = GenerateAnimationId();
            ctrlDef.Name = "GpuB21Controller";
            ctrlDef.SkeletonRef = skelRef;
            ctrlDef.CompatibilitySignature = skelDef.CompatibilitySignature;

            ParameterDefinition speedParam{ GenerateAnimationId(), "Speed", AnimatorParameterType::Float, 0.0f, 0.0f };
            ctrlDef.Parameters.push_back(speedParam);

            StateDefinition sIdle;
            sIdle.Id = GenerateAnimationId();
            sIdle.Name = "Idle";
            sIdle.NodeType = AnimationNodeType::Clip;
            sIdle.MotionAssetRef = clip0Ref;
            sIdle.GraphPosition = glm::vec2(100.0f, 120.0f);

            StateDefinition sMove;
            sMove.Id = GenerateAnimationId();
            sMove.Name = "Move";
            sMove.NodeType = AnimationNodeType::Clip;
            sMove.MotionAssetRef = clip1Ref;
            sMove.GraphPosition = glm::vec2(420.0f, 120.0f);

            ctrlDef.States.push_back(sIdle);
            ctrlDef.States.push_back(sMove);
            ctrlDef.EntryStateId = sIdle.Id;

            TransitionDefinition tr;
            tr.Id = GenerateAnimationId();
            tr.FromState = sIdle.Id;
            tr.ToState = sMove.Id;
            tr.BlendMode = TransitionBlendMode::Crossfade;
            tr.CrossfadeSeconds = 0.25f;
            {
                ConditionGroupDefinition grp;
                grp.Conditions.push_back({ speedParam.Id, ConditionOperator::Greater, 0.5f });
                tr.ConditionGroups.push_back(grp);
            }
            ctrlDef.Transitions.push_back(tr);

            AvatarMaskDefinition mask;
            mask.Id = GenerateAnimationId();
            mask.Name = "UpperGpuMask";
            mask.DefaultIncluded = false;
            mask.BoneWeights.push_back({ skelDef.Bones.back().Name, 1.0f });
            ctrlDef.Masks.push_back(mask);

            AnimationLayerDefinition layer;
            layer.Id = GenerateAnimationId();
            layer.Name = "OverlayGpu";
            layer.Mode = AnimationLayerMode::Override;
            layer.DefaultWeight = 0.5f;
            layer.MaskId = mask.Id;
            layer.ClipRef = clip1Ref;
            ctrlDef.Layers.push_back(layer);

            const std::filesystem::path ctrlPath = charDir / "GpuB21Controller.axleasset";
            B21_CHECK(AnimationAssetCodec::SaveAnimatorController(PathToUtf8(ctrlPath), ctrlDef, &diag));

            ImGuiHeadlessContext ui;
            AnimationStudioPanel panel;
            panel.SetShowBones(true);
            panel.SetPreviewSize(480, 360);
            B21_CHECK(panel.OpenAsset(ctrlPath, &diag));
            B21_CHECK(panel.GetMode() == AnimationStudioMode::Controller);

            panel.SetPreviewControllerParameterFloat("Speed", 1.0f);
            panel.StepControllerPreview(0.10f);
            B21_CHECK(panel.GetControllerTelemetry().IsTransitioning);
            B21_CHECK(panel.RenderPreviewToTarget());
            B21_CHECK(panel.GetLastPreviewRenderResult().Success);

            panel.SetPreviewCameraOrbit(55.0f, 12.0f, 1.4f);
            B21_CHECK(panel.OpenStateClipInClipMode(sIdle.Id, &diag));
            B21_CHECK(panel.GetMode() == AnimationStudioMode::Clip);
            B21_CHECK(NearFloat(panel.GetCameraYaw(), 55.0f));
            panel.SetPreviewSize(640, 400);
            B21_CHECK(panel.RenderPreviewToTarget());
            B21_CHECK(panel.GetLastPreviewRenderResult().Success);
            B21_CHECK(panel.GetPreviewRenderCount() == 2);

            panel.Shutdown();
        }

        RenderService::Get().Shutdown();
        RHIMeshRegistry::Get().Shutdown();
        RHIPipelineCache::Get().Clear();
        RHIMaterial::ReleaseDefaultTextures();
        B21_CHECK(RHIDevice::Get().Shutdown());
        B21_CHECK(GetRHIValidationErrorCount() == valErrorsBefore);
        std::cout << "[AnimationStudioB21] " << label << " PASS\n";
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    Tests::InitializeWorkspace();
    JobSystem::Init(2);

    const std::string mode = (argc >= 2) ? argv[1] : "cpu";
    bool ok = false;
    try {
        if (mode == "cpu") {
            ok = RunCpuTests();
        } else if (mode == "dx12") {
            ok = RunGpuTests(RHIType::Direct3D12, "dx12");
        } else if (mode == "vulkan") {
            ok = RunGpuTests(RHIType::Vulkan, "vulkan");
        } else {
            std::cerr << "Usage: AxleAnimationStudioB21Tests <cpu|dx12|vulkan>\n";
            JobSystem::Shutdown();
            return 2;
        }
    } catch (const std::exception& ex) {
        std::cerr << "[AnimationStudioB21 EXCEPTION] " << ex.what() << "\n";
        ok = false;
    }

    RHIShaderCompiler::Get().Shutdown();
    JobSystem::Shutdown();
    return ok ? 0 : 1;
}
