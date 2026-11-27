#include "TestWorkspace.hpp"
#include "DocumentGuard.hpp"
#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/AnimationClip.hpp>
#include <Axle/AnimationDefinition.hpp>
#include <Axle/AnimationEditorDocument.hpp>
#include <Axle/AnimationResources.hpp>
#include <Axle/AnimationSceneBinding.hpp>
#include <Axle/AnimationStateMachine.hpp>
#include <Axle/AnimationStudioPanel.hpp>
#include <Axle/Animator.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/CompiledControllerProgram.hpp>
#include <Axle/Components.hpp>
#include <Axle/AnimationComponents.hpp>
#include <Axle/CurveEditorWidget.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/Path.hpp>
#include <Axle/RHIMeshRegistry.hpp>
#include <Axle/RenderService.hpp>
#include <Axle/Scene.hpp>
#include <Axle/SkeletalMeshImporter.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIDiagnostics.hpp>
#include <Axle/RHI/RHIMaterial.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

#define B12_CHECK(expr) \
    do { \
        if (!(expr)) { \
            std::cerr << "[AnimStudioB12 FAIL " << __LINE__ << "] " #expr "\n"; \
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
                   ("axle_m19_b12_" + tag + "_" + std::to_string(tick));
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
        meshData.MaterialSlots.push_back({ "slot_trim", "TrimMat", "" });

        auto appendTriWeightedToBone = [&](int boneIdx, const glm::vec3& center) {
            const uint32_t baseV = static_cast<uint32_t>(meshData.Vertices.size());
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
                v.JointIndices = glm::uvec4(static_cast<uint32_t>(boneIdx), 0u, 0u, 0u);
                v.JointWeights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
                meshData.Vertices.push_back(v);
            }
            meshData.Indices.push_back(baseV + 0);
            meshData.Indices.push_back(baseV + 1);
            meshData.Indices.push_back(baseV + 2);
        };

        for (size_t i = 0; i < bones.size(); ++i) {
            appendTriWeightedToBone(static_cast<int>(i), glm::vec3(globals[i][3]));
        }
        const uint32_t halfIdx = static_cast<uint32_t>(meshData.Indices.size() / 2);
        meshData.Submeshes.push_back({ 0, halfIdx, 0 });
        meshData.Submeshes.push_back({ halfIdx, static_cast<uint32_t>(meshData.Indices.size()) - halfIdx, 1 });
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

    bool TestClipDopeSheetCurvesEventsAndSaveRoundTrip(ScratchAssetEnv& env) {
        std::filesystem::path skelPath, meshPath;
        SkeletonDefinition skelDef;
        std::vector<Bone> bones = {
            MakeBone(0, "Root", -1, glm::vec3(0.0f, 0.0f, 0.0f)),
            MakeBone(1, "Spine", 0, glm::vec3(0.0f, 1.0f, 0.0f)),
            MakeBone(2, "ZeroTip", 1, glm::vec3(0.0f, 0.0f, 0.0f)), // zero-length child
            MakeBone(3, "Arm", 1, glm::vec3(0.5f, 0.0f, 0.0f))
        };
        B12_CHECK(PublishTestRigAndMesh(env.Assets / "rigs" / "clip_author", "ClipRig", bones, skelPath, meshPath, skelDef));

        const std::filesystem::path clipPath = env.Assets / "rigs" / "clip_author" / "AuthoredClip.axleasset";
        AnimationClipDefinition initClip;
        initClip.SchemaVersion = 1;
        initClip.Id = GenerateAnimationId();
        initClip.Name = "AuthoredClip";
        B12_CHECK(FileSystem::MakeAssetReference(skelPath, initClip.SkeletonRef));
        initClip.CompatibilitySignature = skelDef.CompatibilitySignature;
        initClip.Duration = 2.0f;
        initClip.FrameRate = 20.0f; // 0.05s snap step
        std::string err;
        B12_CHECK(AnimationAssetCodec::SaveAnimationClip(PathToUtf8(clipPath), initClip, &err));

        ImGuiHeadlessContext ui;
        AnimationStudioPanel panel;
        panel.SetPreviewSize(640, 480);
        B12_CHECK(panel.OpenAsset(clipPath, &err));
        B12_CHECK(panel.GetMode() == AnimationStudioMode::Clip);

        // 1. Insert Position, Rotation, Scale keys + interpolation modes
        B12_CHECK(panel.InsertPositionKey("Spine", 0.0f, glm::vec3(0.0f, 1.0f, 0.0f), &err));
        B12_CHECK(panel.InsertPositionKey("Spine", 1.0f, glm::vec3(0.0f, 1.5f, 0.0f), &err));
        B12_CHECK(panel.InsertPositionKey("Spine", 2.0f, glm::vec3(0.0f, 1.0f, 0.0f), &err));
        B12_CHECK(panel.SetTrackInterpolation("Spine", ClipTrackKind::Position, AnimationInterpolation::StepNext, &err));

        const glm::quat q0 = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        const glm::quat qMid = glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 1, 0));
        B12_CHECK(panel.InsertRotationKey("Arm", 0.0f, q0, &err));
        B12_CHECK(panel.InsertRotationKey("Arm", 1.0f, qMid, &err));
        B12_CHECK(panel.InsertScaleKey("Arm", 0.0f, glm::vec3(1.0f), &err));
        B12_CHECK(panel.InsertScaleKey("Arm", 2.0f, glm::vec3(1.25f), &err));

        // 2. Reject invalid inputs: collision, NaN, out-of-range, zero quat
        B12_CHECK(!panel.InsertPositionKey("Spine", 1.0f, glm::vec3(1.0f), &err)); // time collision
        B12_CHECK(!panel.InsertPositionKey("Spine", 1.00005f, glm::vec3(1.0f), &err)); // within eps
        B12_CHECK(!panel.InsertPositionKey("Spine", 2.5f, glm::vec3(1.0f), &err)); // > Duration
        B12_CHECK(!panel.InsertPositionKey("Spine", -0.1f, glm::vec3(1.0f), &err)); // < 0
        B12_CHECK(!panel.InsertPositionKey("Spine", 0.5f, glm::vec3(std::numeric_limits<float>::quiet_NaN()), &err));
        B12_CHECK(!panel.InsertRotationKey("Arm", 0.5f, glm::quat(0, 0, 0, 0), &err)); // zero quat

        // 3. Author Custom FloatCurves, Events & SyncMarkers
        B12_CHECK(panel.AddFloatCurve("FootLockL", AnimationInterpolation::Linear, &err));
        B12_CHECK(panel.InsertFloatCurveKey("FootLockL", 0.0f, 0.0f, &err));
        B12_CHECK(panel.InsertFloatCurveKey("FootLockL", 1.0f, 1.0f, &err));
        B12_CHECK(!panel.InsertFloatCurveKey("FootLockL", 1.0f, 2.0f, &err)); // collision
        B12_CHECK(!panel.InsertFloatCurveKey("FootLockL", 0.4f, std::numeric_limits<float>::infinity(), &err)); // NaN/Inf
        B12_CHECK(panel.EditFloatCurveKey("FootLockL", 1, 1.0f, 0.85f, 0.0f, 0.0f, &err));

        AnimationEventDefinition ev;
        ev.Id = GenerateAnimationId();
        ev.Name = "FootstepL";
        ev.Time = 0.5f;
        ev.StringParam = "Dirt";
        ev.FloatParam = 0.9f;
        ev.IntParam = 2;
        ev.JointRef = "Arm";
        B12_CHECK(panel.InsertEvent(ev, &err));

        SyncMarkerDefinition mk0, mk1;
        mk0.Id = GenerateAnimationId();
        mk0.Name = "ContactL";
        mk0.Time = 0.25f;
        mk1.Id = GenerateAnimationId();
        mk1.Name = "ContactR";
        mk1.Time = 1.25f;
        B12_CHECK(panel.InsertSyncMarker(mk0, &err));
        B12_CHECK(panel.InsertSyncMarker(mk1, &err));

        // 4. Value edits & single/range/box selection
        panel.SelectKey({ ClipTrackKind::Position, "Spine", 1 }, false);
        B12_CHECK(panel.EditSelectedVec3Key(glm::vec3(0.0f, 1.75f, 0.0f), &err));
        panel.SelectKey({ ClipTrackKind::Scale, "Arm", 1 }, false);
        B12_CHECK(panel.EditSelectedVec3Key(glm::vec3(1.5f), &err));
        panel.SelectKey({ ClipTrackKind::FloatCurve, "FootLockL", 1 }, false);
        B12_CHECK(panel.EditSelectedFloatCurveKey(0.92f, 0.0f, 0.0f, &err));

        panel.SelectKeyRange(ClipTrackKind::Position, "Spine", 0.0f, 1.5f, false);
        B12_CHECK(panel.GetSelectedKeys().size() == 2);

        const int totalRows = panel.GetDopeSheetRowCount();
        B12_CHECK(totalRows == 2 + 1 + 2 * 3); // Events, SyncMarkers, FootLockL, (Spine P/R/S + Arm P/R/S)
        panel.SelectKeysInBox(0.2f, 1.3f, 0, 2, false); // Events(0.5), SyncMarkers(0.25,1.25), FootLockL(1.0)
        B12_CHECK(panel.GetSelectedKeys().size() == 4);

        // 5. Compatible Copy / Paste vs Incompatible Paste Rejection
        panel.SelectKey({ ClipTrackKind::Position, "Spine", 1 }, false); // t=1.0, val=(0,1.75,0)
        B12_CHECK(panel.CopySelectedKeys(&err));
        B12_CHECK(panel.GetClipboard().HasData());
        B12_CHECK(!panel.PasteKeys(ClipTrackKind::Rotation, "Arm", 0.5f, &err)); // incompatible target type
        B12_CHECK(!panel.PasteKeys(ClipTrackKind::FloatCurve, "FootLockL", 0.5f, &err)); // incompatible target type
        B12_CHECK(panel.PasteKeys(ClipTrackKind::Position, "Arm", 0.4f, &err)); // compatible copy Spine->Arm at t=0.4

        // Insert & delete temporary key (also test CubicSpline -> Linear downgrade on delete down to 1 key)
        B12_CHECK(panel.AddFloatCurve("CubicTemp", AnimationInterpolation::Linear, &err));
        B12_CHECK(panel.InsertFloatCurveKey("CubicTemp", 0.0f, 0.0f, &err));
        B12_CHECK(panel.InsertFloatCurveKey("CubicTemp", 1.0f, 1.0f, &err));
        B12_CHECK(panel.SetFloatCurveInterpolation("CubicTemp", AnimationInterpolation::CubicSpline, &err));
        panel.SelectKey({ ClipTrackKind::FloatCurve, "CubicTemp", 1 }, false);
        B12_CHECK(panel.DeleteSelectedKeys(&err)); // 1 key remains; automatically downgraded so validation stays valid
        B12_CHECK(panel.ClipDocument().GetDefinition().Curves[1].Interpolation == AnimationInterpolation::Linear);

        // 6. Save atomically and round-trip through CompiledPoseProgram & Animator
        B12_CHECK(panel.SaveClipDocument(&err));
        B12_CHECK(!panel.IsClipDirty());

        AnimationClipDefinition loadedDef;
        B12_CHECK(AnimationAssetCodec::LoadAnimationClip(PathToUtf8(clipPath), loadedDef, &err));
        B12_CHECK(loadedDef.Curves.size() == 2);
        B12_CHECK(loadedDef.Events.size() == 1 && loadedDef.Events[0].Name == "FootstepL");
        B12_CHECK(loadedDef.SyncMarkers.size() == 2);

        auto skel = BuildAnimationSkeleton(skelDef);
        B12_CHECK(skel != nullptr);
        auto runtimeClip = std::make_shared<AnimationClip>(loadedDef.Name, loadedDef.Duration, loadedDef.FrameRate);
        for (const auto& ch : loadedDef.Channels) runtimeClip->AddChannel(ch);
        runtimeClip->SetEvents(loadedDef.Events);
        runtimeClip->SetSyncMarkers(loadedDef.SyncMarkers);
        runtimeClip->SetCurves(loadedDef.Curves);
        B12_CHECK(runtimeClip->RebuildDerivedData(skel.get()));

        AnimatorControllerDefinition ctrlDef;
        ctrlDef.SchemaVersion = 1;
        ctrlDef.Id = "b12_verify_ctrl";
        ctrlDef.Name = "B12Verify";
        ctrlDef.SkeletonRef = loadedDef.SkeletonRef;
        ctrlDef.CompatibilitySignature = skelDef.CompatibilitySignature;
        StateDefinition st;
        st.Id = "s0";
        st.Name = "Play";
        st.NodeType = AnimationNodeType::Clip;
        st.MotionAssetRef = "clip0";
        st.Loop = false;
        ctrlDef.EntryStateId = st.Id;
        ctrlDef.States.push_back(st);

        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips;
        clips["clip0"] = runtimeClip;
        auto prog = CompiledControllerProgram::Compile(ctrlDef, skel, clips, &err);
        B12_CHECK(prog != nullptr);

        auto sm = std::make_shared<AnimationStateMachine>("VerifySM");
        sm->BindCompiledProgram(prog);
        auto anim = std::make_shared<Animator>(skel);
        anim->SetStateMachine(sm);
        anim->Reset();
        anim->Update(1.0f);
        const int spineIdx = skel->FindBoneIndex("Spine");
        B12_CHECK(spineIdx >= 0);
        B12_CHECK(std::abs(anim->GetCurrentPose().Transforms[spineIdx].Translation.y - 1.75f) < 1e-3f);
        B12_CHECK(std::abs(anim->GetCurveValue("FootLockL", -1.0f) - 0.92f) < 1e-3f);

        panel.Shutdown();
        return true;
    }

    bool TestSingleCommandDragUndoAndLifecycle(ScratchAssetEnv& env) {
        std::filesystem::path skelPath, meshPath;
        SkeletonDefinition skelDef;
        std::vector<Bone> bones = {
            MakeBone(0, "Root", -1, glm::vec3(0.0f, 0.0f, 0.0f)),
            MakeBone(1, "Arm", 0, glm::vec3(0.0f, 1.0f, 0.0f))
        };
        B12_CHECK(PublishTestRigAndMesh(env.Assets / "rigs" / "drag_undo", "DragRig", bones, skelPath, meshPath, skelDef));

        const std::filesystem::path clipPath = env.Assets / "rigs" / "drag_undo" / "DragClip.axleasset";
        AnimationClipDefinition initClip;
        initClip.SchemaVersion = 1;
        initClip.Id = GenerateAnimationId();
        initClip.Name = "DragClip";
        B12_CHECK(FileSystem::MakeAssetReference(skelPath, initClip.SkeletonRef));
        initClip.CompatibilitySignature = skelDef.CompatibilitySignature;
        initClip.Duration = 2.0f;
        initClip.FrameRate = 20.0f; // 0.05s snap increment

        AnimationChannel ch;
        ch.BoneName = "Arm";
        ch.Positions = {
            {0.0f, glm::vec3(0.0f, 1.0f, 0.0f)},
            {0.5f, glm::vec3(0.5f, 1.0f, 0.0f)},
            {1.5f, glm::vec3(1.5f, 1.0f, 0.0f)}
        };
        initClip.Channels.push_back(ch);

        AnimationFloatCurve fc;
        fc.Id = GenerateAnimationId();
        fc.Name = "BlendWeight";
        fc.Keys = { {0.0f, 0.0f}, {0.4f, 0.5f}, {1.6f, 1.0f} };
        initClip.Curves.push_back(fc);
        std::string err;
        B12_CHECK(AnimationAssetCodec::SaveAnimationClip(PathToUtf8(clipPath), initClip, &err));

        ImGuiHeadlessContext ui;
        AnimationStudioPanel panel;
        B12_CHECK(panel.OpenAsset(clipPath, &err));
        const UUID origUUID = AssetManager::GetOrCreateMetadata(clipPath).Handle;
        B12_CHECK(origUUID != 0);

        // 1. Snapped vs free drag on Dope Sheet key #1 (0.5s) -> single undo command + mid-drag live preview update
        panel.SetTimelineSnapEnabled(true);
        panel.SelectKey({ ClipTrackKind::Position, "Arm", 1 }, false);
        const size_t undoBefore = panel.ClipDocument().GetStats().UndoCount;

        B12_CHECK(panel.BeginKeyDrag(&err));
        B12_CHECK(panel.UpdateKeyDrag(0.08f, false, &err)); // snaps to ~0.60s
        B12_CHECK(panel.UpdateKeyDrag(0.16f, false, &err)); // 0.5 + 0.16 = 0.66 -> snaps to 0.65s
        B12_CHECK(panel.UpdateKeyDrag(0.24f, false, &err)); // 0.5 + 0.24 = 0.74 -> snaps to 0.75s
        // Verify preview updates live mid-drag before CommitTransaction!
        panel.SetPreviewTimeSeconds(0.5f);
        AnimationPose midDragPose;
        B12_CHECK(panel.GetPreviewPose(midDragPose));
        // At t=0.5s with key moved from 0.5->0.75, Arm.x interpolates 0.5 / 0.75 * 0.5 = 0.333 (not 0.5!)
        B12_CHECK(midDragPose.Transforms[1].Translation.x < 0.45f);
        B12_CHECK(panel.EndKeyDrag("Move Arm Key", &err));

        B12_CHECK(panel.ClipDocument().GetStats().UndoCount == undoBefore + 1); // Entire multi-step drag = 1 undo!
        B12_CHECK(std::abs(panel.ClipDocument().GetDefinition().Channels[0].Positions[1].TimeStamp - 0.75f) < 1e-4f);
        B12_CHECK(panel.IsClipDirty());

        // Single undo reverts all intermediate drag steps
        B12_CHECK(panel.ClipDocument().Undo());
        B12_CHECK(std::abs(panel.ClipDocument().GetDefinition().Channels[0].Positions[1].TimeStamp - 0.5f) < 1e-4f);
        B12_CHECK(!panel.IsClipDirty());

        // Free sub-frame move test
        panel.SelectKey({ ClipTrackKind::Position, "Arm", 1 }, false);
        B12_CHECK(panel.BeginKeyDrag(&err));
        B12_CHECK(panel.UpdateKeyDrag(0.037f, true, &err)); // unsnapped 0.537s
        B12_CHECK(panel.EndKeyDrag("Free Move Arm Key", &err));
        B12_CHECK(std::abs(panel.ClipDocument().GetDefinition().Channels[0].Positions[1].TimeStamp - 0.537f) < 1e-4f);
        B12_CHECK(panel.ClipDocument().Undo());
        B12_CHECK(!panel.IsClipDirty());

        // 2. No-op drag suppression (0 undo commands pushed)
        const size_t undoBeforeNoop = panel.ClipDocument().GetStats().UndoCount;
        B12_CHECK(panel.BeginKeyDrag(&err));
        B12_CHECK(panel.UpdateKeyDrag(0.0f, false, &err));
        B12_CHECK(panel.EndKeyDrag("NoOp Drag", &err));
        B12_CHECK(panel.ClipDocument().GetStats().UndoCount == undoBeforeNoop);
        B12_CHECK(!panel.IsClipDirty());

        // 3. Collision during drag cancels cleanly & leaves state intact
        B12_CHECK(panel.BeginKeyDrag(&err));
        B12_CHECK(!panel.UpdateKeyDrag(1.0f, true, &err)); // 0.5 + 1.0 = 1.5 collides with key #2!
        B12_CHECK(!panel.EndKeyDrag("Colliding Drag", &err));
        B12_CHECK(std::abs(panel.ClipDocument().GetDefinition().Channels[0].Positions[1].TimeStamp - 0.5f) < 1e-4f);
        B12_CHECK(!panel.IsClipDirty());

        // 4. Multi-step FloatCurve drag -> 1 undo command
        const size_t undoBeforeCurve = panel.ClipDocument().GetStats().UndoCount;
        B12_CHECK(panel.BeginCurveKeyDrag("BlendWeight", 1, &err));
        B12_CHECK(panel.UpdateCurveKeyDrag(0.61f, 0.72f, true, &err));
        B12_CHECK(panel.UpdateCurveKeyDrag(0.83f, 0.88f, true, &err));
        B12_CHECK(panel.EndCurveKeyDrag("Edit FloatCurve Key", &err));
        B12_CHECK(panel.ClipDocument().GetStats().UndoCount == undoBeforeCurve + 1);
        B12_CHECK(std::abs(panel.ClipDocument().GetDefinition().Curves[0].Keys[1].TimeStamp - 0.83f) < 1e-4f);
        B12_CHECK(std::abs(panel.ClipDocument().GetDefinition().Curves[0].Keys[1].Value - 0.88f) < 1e-4f);

        // 5. Undo / Redo branching after Save
        B12_CHECK(panel.SaveClipDocument(&err));
        B12_CHECK(!panel.IsClipDirty());
        B12_CHECK(panel.ClipDocument().Undo()); // Undo past saved revision makes doc dirty again!
        B12_CHECK(panel.IsClipDirty());
        B12_CHECK(panel.ClipDocument().CanRedo());
        B12_CHECK(panel.InsertPositionKey("Arm", 0.25f, glm::vec3(0.2f, 1.0f, 0.0f), &err));
        B12_CHECK(!panel.ClipDocument().CanRedo()); // Branching cleared redo stack

        // 6. Reload (refuses dirty without confirmation; succeeds with discard; preserves memory on load failure)
        B12_CHECK(!panel.ReloadClipDocument(false, &err));
        B12_CHECK(panel.IsClipDirty());
        B12_CHECK(panel.ReloadClipDocument(true, &err));
        B12_CHECK(!panel.IsClipDirty());
        B12_CHECK(std::abs(panel.ClipDocument().GetDefinition().Curves[0].Keys[1].Value - 0.88f) < 1e-4f);

        // Edit in memory, temporarily write corrupt text on disk, verify failed Reload keeps memory intact
        B12_CHECK(panel.InsertPositionKey("Arm", 0.99f, glm::vec3(0.9f, 1.0f, 0.0f), &err));
        const std::string savedBytes = FileSystem::ReadTextFile(clipPath);
        {
            std::ofstream corrupt(clipPath, std::ios::binary | std::ios::trunc);
            corrupt << "corrupted clip data";
        }
        B12_CHECK(!panel.ReloadClipDocument(true, &err));
        B12_CHECK(panel.IsClipDirty());
        B12_CHECK(panel.ClipDocument().GetDefinition().Channels[0].Positions.size() == 4); // retained in memory!
        FileSystem::WriteTextFileAtomically(clipPath, savedBytes);

        // 7. Failed save retention vs Save As minting a new AF-01 UUID
        B12_CHECK(!panel.SaveClipDocumentAs("pak://readonly/BadSave.axleasset", &err));
        B12_CHECK(panel.IsClipDirty());

        const std::filesystem::path saveAsPath = env.Assets / "rigs" / "drag_undo" / "DragClip_Copy.axleasset";
        B12_CHECK(panel.SaveClipDocumentAs(saveAsPath, &err));
        B12_CHECK(!panel.IsClipDirty());
        const UUID copyUUID = AssetManager::GetOrCreateMetadata(saveAsPath).Handle;
        B12_CHECK(copyUUID != 0 && copyUUID != origUUID);

        // 8. DocumentGuard prompt on dirty clip switch & tab close
        B12_CHECK(panel.InsertPositionKey("Arm", 1.25f, glm::vec3(1.1f, 1.0f, 0.0f), &err));
        DocumentGuard guard;
        guard.SetCollector([&]() {
            return std::vector<GuardedDocument>{
                {"animation-studio/1/clip", "Clip", PathFromUtf8(panel.ClipDocument().GetFilePath()),
                    [&] { return panel.IsClipDirty(); },
                    [&](std::string& e) { return panel.SaveClipDocument(&e); },
                    [&](std::string& e) { return panel.DiscardClipChanges(&e); }}
            };
        });
        int switched = 0;
        std::function<void()> doSwitch = [&]() {
            if (guard.Check("switch-clip", "Save clip changes?", doSwitch, "animation-studio/1/*")) ++switched;
        };
        doSwitch();
        B12_CHECK(guard.IsPending() && switched == 0);
        B12_CHECK(guard.Resolve(DocumentGuard::Choice::Save));
        B12_CHECK(switched == 1 && !panel.IsClipDirty());

        panel.Shutdown();
        return true;
    }

    bool TestRigModePickingSocketAnd256Joints(ScratchAssetEnv& env) {
        std::string diag;
        // 1. High-bone-count 256-joint (> 128, <= 1024) rig inspection
        {
            std::vector<Bone> chain256;
            chain256.reserve(256);
            for (int i = 0; i < 256; ++i) {
                chain256.push_back(MakeBone(i, "ChainBone_" + std::to_string(i), i - 1,
                    i == 0 ? glm::vec3(0.0f) : glm::vec3(0.0f, 0.02f, 0.0f)));
            }
            std::filesystem::path skel256Path, mesh256Path;
            SkeletonDefinition skel256Def;
            B12_CHECK(PublishTestRigAndMesh(env.Assets / "rigs" / "rig256", "Rig256", chain256, skel256Path, mesh256Path, skel256Def));

            ImGuiHeadlessContext ui;
            AnimationStudioPanel panel;
            B12_CHECK(panel.OpenAsset(mesh256Path, &diag));
            B12_CHECK(panel.GetMode() == AnimationStudioMode::Rig);
            B12_CHECK(panel.GetSkeleton() && panel.GetSkeleton()->GetBoneCount() == 256);
            B12_CHECK(!panel.GetRigSignature().empty());
            B12_CHECK(panel.GetPreviewMeshDefinition().MaterialSlots.size() == 2);

            // Headless ImGui frame of 256-joint Rig mode
            ImGui::NewFrame();
            panel.OnImGuiRender();
            ImGui::Render();
            panel.Shutdown();
        }

        // 2. Imported real FBX character inspection + influence AABBs + slots
        {
            const std::filesystem::path fixtures = AXLE_ANIMATION_FIXTURES_DIR;
            CharacterImportOptions opts;
            opts.BaseName = "RigInspectHero";
            opts.ImportClips = true;
            opts.CreateStarterController = false;
            CharacterImportResult charRes;
            B12_CHECK(SkeletalMeshImporter::ImportCharacterToAssets(fixtures / "HelperSkin.fbx", env.Assets / "characters" / "rig_hero", opts, charRes, &diag));

            ImGuiHeadlessContext ui;
            AnimationStudioPanel panel;
            B12_CHECK(panel.OpenAsset(charRes.MeshPath, &diag));
            B12_CHECK(panel.GetMode() == AnimationStudioMode::Rig);
            B12_CHECK(panel.GetPreviewScene() != nullptr);
            B12_CHECK(!panel.GetPreviewMeshDefinition().MaterialSlots.empty());
            panel.SetShowInfluenceAABBs(true);
            panel.Shutdown();
        }

        // 3. Moving posed bone wireframe picking, zero-length bone picking, socket tracking & resize accuracy
        {
            std::filesystem::path skelPath, meshPath;
            SkeletonDefinition skelDef;
            std::vector<Bone> bones = {
                MakeBone(0, "Root", -1, glm::vec3(0.0f, 0.0f, 0.0f)),
                MakeBone(1, "Shoulder", 0, glm::vec3(0.4f, 1.0f, 0.0f)),
                MakeBone(2, "ZeroOffsetJoint", 1, glm::vec3(0.0f, 0.0f, 0.0f)), // zero-length bone at Shoulder
                MakeBone(3, "ArmTip", 1, glm::vec3(0.8f, 0.0f, 0.0f))
            };
            B12_CHECK(PublishTestRigAndMesh(env.Assets / "rigs" / "pick_rig", "PickRig", bones, skelPath, meshPath, skelDef));

            const std::filesystem::path clipPath = env.Assets / "rigs" / "pick_rig" / "MoveArm.axleasset";
            AnimationClipDefinition clipDef;
            clipDef.SchemaVersion = 1;
            clipDef.Id = GenerateAnimationId();
            clipDef.Name = "MoveArm";
            B12_CHECK(FileSystem::MakeAssetReference(skelPath, clipDef.SkeletonRef));
            clipDef.CompatibilitySignature = skelDef.CompatibilitySignature;
            clipDef.Duration = 1.0f;
            clipDef.FrameRate = 30.0f;

            AnimationChannel chArm;
            chArm.BoneName = "ArmTip";
            chArm.Positions = {
                {0.0f, glm::vec3(0.8f, 0.0f, 0.0f)},
                {1.0f, glm::vec3(0.8f, 0.9f, 0.2f)}
            };
            clipDef.Channels.push_back(chArm);
            AnimationFloatCurve fc;
            fc.Id = GenerateAnimationId();
            fc.Name = "Grip";
            fc.Keys = { {0.0f, 0.2f}, {1.0f, 0.9f} };
            clipDef.Curves.push_back(fc);
            B12_CHECK(AnimationAssetCodec::SaveAnimationClip(PathToUtf8(clipPath), clipDef, &diag));

            ImGuiHeadlessContext ui;
            AnimationStudioPanel panel;
            panel.SetPreviewSize(800, 450);
            B12_CHECK(panel.OpenAsset(clipPath, &diag));
            panel.SetLooping(false);

            // Socket preview tracking between t=0 and t=1
            panel.SetPreviewSocketTest(true, "ArmTip", glm::vec3(0.0f, 0.1f, 0.0f));
            B12_CHECK(panel.IsPreviewSocketTestEnabled());
            panel.SetPreviewTimeSeconds(0.0f);
            glm::mat4 sockT0(1.0f), sockT1(1.0f);
            B12_CHECK(panel.GetPreviewSocketWorldTransform(sockT0));
            panel.SetPreviewTimeSeconds(1.0f);
            B12_CHECK(panel.GetPreviewSocketWorldTransform(sockT1));
            B12_CHECK(glm::length(glm::vec3(sockT1[3]) - glm::vec3(sockT0[3])) > 0.5f);

            // Pick posed ArmTip at t=1.0 (away from bind pose) -> reveals track in Clip mode!
            glm::vec2 normBind(0.0f), normPosed(0.0f);
            panel.SetPreviewTimeSeconds(0.0f);
            B12_CHECK(panel.ProjectBoneToNormalized("ArmTip", normBind));
            panel.SetPreviewTimeSeconds(1.0f);
            B12_CHECK(panel.ProjectBoneToNormalized("ArmTip", normPosed));
            B12_CHECK(glm::length(normPosed - normBind) > 0.03f);

            B12_CHECK(!panel.PickPreviewBoneAtNormalized(normBind.x, normBind.y).Hit ||
                      panel.PickPreviewBoneAtNormalized(normBind.x, normBind.y).BoneName != "ArmTip");
            B12_CHECK(panel.PickAndSelectPreviewBoneAtNormalized(normPosed.x, normPosed.y));
            B12_CHECK(panel.GetSelectedBoneName() == "ArmTip");
            B12_CHECK(panel.GetRevealedBoneTrack() == "ArmTip");
            B12_CHECK(panel.ClipDocument().GetSelection().BoneName == "ArmTip");

            // Zero-length bone project & pick does not NaN or fail
            glm::vec2 normZero(0.0f);
            B12_CHECK(panel.ProjectBoneToNormalized("ZeroOffsetJoint", normZero));
            const BonePickResult zeroPick = panel.PickPreviewBoneAtNormalized(normZero.x, normZero.y);
            B12_CHECK(zeroPick.Hit && std::isfinite(zeroPick.ScreenDistancePx));

            // Picking stays exact after viewport resize
            panel.SetPreviewSize(320, 600);
            glm::vec2 normResized(0.0f);
            B12_CHECK(panel.ProjectBoneToNormalized("ArmTip", normResized));
            panel.SetSelectedBoneName("");
            B12_CHECK(panel.PickAndSelectPreviewBoneAtNormalized(normResized.x, normResized.y));
            B12_CHECK(panel.GetSelectedBoneName() == "ArmTip");

            // Headless ImGui render across Rig & Clip modes (Split, Dope Sheet, Float Curves)
            panel.SetMode(AnimationStudioMode::Rig);
            ImGui::NewFrame();
            panel.OnImGuiRender();
            ImGui::Render();

            panel.SetMode(AnimationStudioMode::Clip);
            for (int frame = 0; frame < 3; ++frame) {
                ImGui::NewFrame();
                panel.OnImGuiRender();
                ImGui::Render();
            }

            panel.Shutdown();
        }
        return true;
    }

    bool RunCpuTests() {
        ScratchAssetEnv env("cpu");
        B12_CHECK(TestClipDopeSheetCurvesEventsAndSaveRoundTrip(env));
        B12_CHECK(TestSingleCommandDragUndoAndLifecycle(env));
        B12_CHECK(TestRigModePickingSocketAnd256Joints(env));
        std::cout << "[AnimationStudioB12] cpu PASS\n";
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
        B12_CHECK(RHIDevice::Get().Init(devDesc));
        B12_CHECK(RHIDevice::Get().IsNativeReady() && RHIDevice::Get().GetBackend() == backend);

        {
            std::string diag;
            const auto charDir = env.Assets / "characters" / "gpu_b12";
            CharacterImportOptions opts;
            opts.BaseName = "GpuB12Hero";
            opts.ImportClips = true;
            opts.CreateStarterController = false;
            CharacterImportResult charRes;
            B12_CHECK(SkeletalMeshImporter::ImportCharacterToAssets(fixtures / "HelperSkin.fbx", charDir, opts, charRes, &diag));
            B12_CHECK(!charRes.ClipPaths.empty());

            // Build >128 joint rig (256 joints) for native palette verification in Rig Mode
            std::vector<Bone> chain256;
            chain256.reserve(256);
            for (int i = 0; i < 256; ++i) {
                chain256.push_back(MakeBone(i, "G256_" + std::to_string(i), i - 1,
                    i == 0 ? glm::vec3(0.0f) : glm::vec3(0.0f, 0.015f, 0.0f)));
            }
            std::filesystem::path skel256Path, mesh256Path;
            SkeletonDefinition skel256Def;
            B12_CHECK(PublishTestRigAndMesh(env.Assets / "rigs" / "gpu256", "Gpu256", chain256, skel256Path, mesh256Path, skel256Def));

            ImGuiHeadlessContext ui;
            AnimationStudioPanel panel;
            panel.SetShowBones(true);
            panel.SetShowInfluenceAABBs(true);

            // Render 256-joint rig on native GPU
            panel.SetPreviewSize(480, 360);
            B12_CHECK(panel.OpenAsset(mesh256Path, &diag));
            B12_CHECK(panel.RenderPreviewToTarget());
            B12_CHECK(panel.GetLastPreviewRenderResult().Success);

            // Open character clip, add bone + curve + socket prop, render Rig & Clip modes across resize
            B12_CHECK(panel.OpenAsset(charRes.ClipPaths[0], &diag));
            panel.SetMode(AnimationStudioMode::Rig);
            const std::string sockBone = panel.GetSkeleton()->GetBones().front().Name;
            panel.SetPreviewSocketTest(true, sockBone, glm::vec3(0.0f, 0.1f, 0.0f));
            B12_CHECK(panel.RenderPreviewToTarget());
            B12_CHECK(panel.GetLastPreviewRenderResult().Success);

            panel.SetMode(AnimationStudioMode::Clip);
            B12_CHECK(panel.AddFloatCurve("Intensity", AnimationInterpolation::Linear, &diag));
            B12_CHECK(panel.InsertFloatCurveKey("Intensity", 0.0f, 0.0f, &diag));
            panel.SetPreviewTimeSeconds(std::max(0.05f, panel.ClipDocument().GetDefinition().Duration * 0.5f));
            B12_CHECK(panel.RenderPreviewToTarget());
            B12_CHECK(panel.GetLastPreviewRenderResult().Success);

            // Resize preview viewport cleanly on GPU
            panel.SetPreviewSize(640, 400);
            B12_CHECK(panel.RenderPreviewToTarget());
            B12_CHECK(panel.GetLastPreviewRenderResult().Success);
            B12_CHECK(panel.GetPreviewRenderCount() == 4);

            panel.Shutdown();
        }

        RenderService::Get().Shutdown();
        RHIMeshRegistry::Get().Shutdown();
        RHIPipelineCache::Get().Clear();
        RHIMaterial::ReleaseDefaultTextures();
        B12_CHECK(RHIDevice::Get().Shutdown());
        B12_CHECK(GetRHIValidationErrorCount() == valErrorsBefore);
        std::cout << "[AnimationStudioB12] " << label << " PASS\n";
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
            std::cerr << "Usage: AxleAnimationStudioB12Tests <cpu|dx12|vulkan>\n";
            JobSystem::Shutdown();
            return 2;
        }
    } catch (const std::exception& ex) {
        std::cerr << "[AnimationStudioB12 EXCEPTION] " << ex.what() << "\n";
        ok = false;
    }

    RHIShaderCompiler::Get().Shutdown();
    JobSystem::Shutdown();
    return ok ? 0 : 1;
}
