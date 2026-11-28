#include "TestWorkspace.hpp"
#include "DocumentGuard.hpp"
#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/AnimationClip.hpp>
#include <Axle/AnimationDefinition.hpp>
#include <Axle/AnimationResources.hpp>
#include <Axle/AnimationRetargeter.hpp>
#include <Axle/AnimationSceneBinding.hpp>
#include <Axle/AnimationStudioPanel.hpp>
#include <Axle/Animator.hpp>
#include <Axle/PrefabSerializer.hpp>
#include <Axle/ProjectCooker.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/Components.hpp>
#include <Axle/AnimationComponents.hpp>
#include <Axle/DataComponents.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/Package.hpp>
#include <Axle/Path.hpp>
#include <Axle/Project.hpp>
#include <Axle/ProjectSerializer.hpp>
#include <Axle/RetargetEditorDocument.hpp>
#include <Axle/RHIMeshRegistry.hpp>
#include <Axle/RenderService.hpp>
#include <Axle/Scene.hpp>
#include <Axle/SceneSerializer.hpp>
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
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#define B22_CHECK(expr) \
    do { \
        if (!(expr)) { \
            std::cerr << "[AnimStudioB22 FAIL " << __LINE__ << "] " #expr "\n"; \
            return false; \
        } \
    } while (0)

namespace {

    using namespace Axle;
    using namespace Axle::RHI;

    struct ScratchProjectEnv {
        std::filesystem::path OldAssetRoot;
        std::filesystem::path Root;
        std::filesystem::path Assets;

        explicit ScratchProjectEnv(const std::string& tag) {
            OldAssetRoot = FileSystem::GetAssetDirectory();
            const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
            Root = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path()) /
                   ("axle_m19_b22_" + tag + "_" + std::to_string(tick));
            Assets = Root / "assets";
            std::filesystem::create_directories(Assets);
            FileSystem::UnmountPackage();
            FileSystem::SetAssetDirectory(Assets);
            AssetManager::Init(Assets);
        }

        ~ScratchProjectEnv() {
            FileSystem::UnmountPackage();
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

    std::string ReadWholeFile(const std::filesystem::path& p) {
        std::ifstream in(p, std::ios::binary);
        if (!in) return {};
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    std::string ReadIdentityLine(const std::filesystem::path& p) {
        std::ifstream in(p, std::ios::binary);
        std::string line;
        if (in && std::getline(in, line)) {
            return line;
        }
        return {};
    }

    Bone MakeBone(int id, const std::string& name, int parentId, const glm::vec3& pos, const glm::quat& rot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f)) {
        Bone b;
        b.ID = id;
        b.Name = name;
        b.ParentID = parentId;
        b.HasExplicitBindTRS = true;
        b.BindTranslation = pos;
        b.BindRotation = glm::normalize(rot);
        b.BindScale = glm::vec3(1.0f);
        b.LocalTransform = glm::translate(glm::mat4(1.0f), pos) * glm::mat4_cast(b.BindRotation);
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

    struct DissimilarRigPairFixture {
        std::filesystem::path SrcSkelPath;
        std::filesystem::path SrcMeshPath;
        std::filesystem::path SrcClipPath;
        SkeletonDefinition SrcSkelDef;
        AnimationClipDefinition SrcClipDef;
        std::string SrcSkelRef;
        std::string SrcClipRef;

        std::filesystem::path TgtSkelPath;
        std::filesystem::path TgtMeshPath;
        SkeletonDefinition TgtSkelDef;
        std::string TgtSkelRef;
    };

    bool BuildDissimilarPairFixture(const std::filesystem::path& baseDir, DissimilarRigPairFixture& out) {
        std::vector<Bone> srcBones = {
            MakeBone(0, "Src_Root",  -1, glm::vec3(0.0f, 0.0f, 0.0f)),
            MakeBone(1, "Src_Spine",  0, glm::vec3(0.0f, 1.0f, 0.0f)),
            MakeBone(2, "Src_Arm_L",  1, glm::vec3(-0.30f, 0.40f, 0.0f)),
            MakeBone(3, "Src_Hand_L", 2, glm::vec3(-0.35f, 0.0f, 0.0f))
        };
        if (!PublishTestRigAndMesh(baseDir / "source", "SourceBot", srcBones, out.SrcSkelPath, out.SrcMeshPath, out.SrcSkelDef)) {
            return false;
        }

        // Target rig: 1.5x height (1.5m), rotated spine bind rest pose (+30 deg Z), extra unmapped Tgt_Cape bone
        const glm::quat tgtSpineBindRot = glm::angleAxis(glm::radians(30.0f), glm::vec3(0.0f, 0.0f, 1.0f));
        std::vector<Bone> tgtBones = {
            MakeBone(0, "Tgt_Root",   -1, glm::vec3(0.0f, 0.0f, 0.0f)),
            MakeBone(1, "Tgt_Spine",   0, glm::vec3(0.0f, 1.5f, 0.0f), tgtSpineBindRot),
            MakeBone(2, "Tgt_Arm_L",   1, glm::vec3(-0.45f, 0.60f, 0.0f)),
            MakeBone(3, "Tgt_Hand_L",  2, glm::vec3(-0.50f, 0.0f, 0.0f)),
            MakeBone(4, "Tgt_Cape",    1, glm::vec3(0.0f, 0.30f, -0.25f))
        };
        if (!PublishTestRigAndMesh(baseDir / "target", "TargetPaladin", tgtBones, out.TgtSkelPath, out.TgtMeshPath, out.TgtSkelDef)) {
            return false;
        }

        if (!FileSystem::MakeAssetReference(out.SrcSkelPath, out.SrcSkelRef)) out.SrcSkelRef = PathToUtf8(out.SrcSkelPath);
        if (!FileSystem::MakeAssetReference(out.TgtSkelPath, out.TgtSkelRef)) out.TgtSkelRef = PathToUtf8(out.TgtSkelPath);

        // Build source AnimationClipDefinition with root motion, StepNext, FloatCurve, Event & SyncMarker
        out.SrcClipDef = {};
        out.SrcClipDef.SchemaVersion = 1;
        out.SrcClipDef.Id = GenerateAnimationId();
        out.SrcClipDef.Name = "SrcHeroWalk";
        out.SrcClipDef.SkeletonRef = out.SrcSkelRef;
        out.SrcClipDef.CompatibilitySignature = out.SrcSkelDef.CompatibilitySignature;
        out.SrcClipDef.Duration = 1.0f;
        out.SrcClipDef.FrameRate = 30.0f;

        {
            AnimationChannel chRoot;
            chRoot.BoneName = "Src_Root";
            chRoot.BoneIndex = 0;
            chRoot.Positions = {
                { 0.0f, glm::vec3(0.0f, 0.0f, 0.0f) },
                { 1.0f, glm::vec3(1.0f, 0.2f, 0.0f) }
            };
            chRoot.Rotations = {
                { 0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) },
                { 1.0f, glm::angleAxis(glm::radians(25.0f), glm::vec3(0.0f, 1.0f, 0.0f)) }
            };
            out.SrcClipDef.Channels.push_back(chRoot);

            AnimationChannel chSpine;
            chSpine.BoneName = "Src_Spine";
            chSpine.BoneIndex = 1;
            chSpine.RotationsInterpolation = AnimationInterpolation::StepNext;
            chSpine.Rotations = {
                { 0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) },
                { 0.5f, glm::angleAxis(glm::radians(40.0f), glm::vec3(1.0f, 0.0f, 0.0f)) },
                { 1.0f, glm::angleAxis(glm::radians(10.0f), glm::vec3(1.0f, 0.0f, 0.0f)) }
            };
            out.SrcClipDef.Channels.push_back(chSpine);

            AnimationChannel chArm;
            chArm.BoneName = "Src_Arm_L";
            chArm.BoneIndex = 2;
            chArm.Rotations = {
                { 0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) },
                { 0.5f, glm::angleAxis(glm::radians(60.0f), glm::vec3(0.0f, 0.0f, 1.0f)) },
                { 1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) }
            };
            out.SrcClipDef.Channels.push_back(chArm);
        }

        {
            AnimationFloatCurve curve;
            curve.Id = GenerateAnimationId();
            curve.Name = "WeightL";
            curve.Interpolation = AnimationInterpolation::Linear;
            curve.Keys = {
                { 0.0f, 0.0f },
                { 0.5f, 0.85f },
                { 1.0f, 0.25f }
            };
            out.SrcClipDef.Curves.push_back(curve);
        }

        out.SrcClipDef.SyncMarkers.push_back({ GenerateAnimationId(), "Apex", 0.5f });
        {
            AnimationEventDefinition ev;
            ev.Id = GenerateAnimationId();
            ev.Name = "Strike";
            ev.Time = 0.5f;
            ev.StringParam = "bone:Src_Hand_L";
            ev.FloatParam = 1.0f;
            ev.IntParam = 3;
            ev.JointRef = "Src_Hand_L";
            out.SrcClipDef.Events.push_back(ev);
        }
        out.SrcClipDef.RootMotion.Mode = RootMotionMode::RootBone;
        out.SrcClipDef.RootMotion.ExtractTranslationX = true;
        out.SrcClipDef.RootMotion.ExtractTranslationZ = true;
        out.SrcClipDef.RootMotion.ExtractYaw = true;

        out.SrcClipPath = baseDir / "source" / "SrcHeroWalk.axleasset";
        std::string err;
        if (!AnimationAssetCodec::SaveAnimationClip(PathToUtf8(out.SrcClipPath), out.SrcClipDef, &err)) return false;
        if (!FileSystem::MakeAssetReference(out.SrcClipPath, out.SrcClipRef)) out.SrcClipRef = PathToUtf8(out.SrcClipPath);
        return true;
    }

    AnimationRetargetProfileDefinition BuildValidPairProfile(const DissimilarRigPairFixture& fx) {
        AnimationRetargetProfileDefinition prof;
        prof.SchemaVersion = 1;
        prof.Id = GenerateAnimationId();
        prof.Name = "BotToPaladin";
        prof.SourceSkeletonRef = fx.SrcSkelRef;
        prof.SourceRigSignature = fx.SrcSkelDef.CompatibilitySignature;
        prof.TargetSkeletonRef = fx.TgtSkelRef;
        prof.TargetRigSignature = fx.TgtSkelDef.CompatibilitySignature;
        prof.SourceRootBoneName = "Src_Root";
        prof.TargetRootBoneName = "Tgt_Root";
        prof.SourceToTargetBasisRotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        prof.TransformStrictness = RetargetTransformStrictness::PreserveTargetOffsets;
        prof.RootTranslationPolicy = RetargetRootTranslationPolicy::TransferProportional;
        prof.RootTranslationScale = 1.0f;
        prof.SampleRate = 30;
        prof.JointMappings = {
            { GenerateAnimationId(), "Src_Root",   "", "Tgt_Root",   "", RetargetChainRole::Root, true },
            { GenerateAnimationId(), "Src_Spine",  "", "Tgt_Spine",  "", RetargetChainRole::Spine, true },
            { GenerateAnimationId(), "Src_Arm_L",  "", "Tgt_Arm_L",  "", RetargetChainRole::ArmLeft, true },
            { GenerateAnimationId(), "Src_Hand_L", "", "Tgt_Hand_L", "", RetargetChainRole::ArmLeft, true }
        };
        return prof;
    }

    bool TestRetargetValidationBasisAndCookerExclusion(ScratchProjectEnv& env) {
        DissimilarRigPairFixture fx;
        B22_CHECK(BuildDissimilarPairFixture(env.Assets, fx));

        AnimationRetargetProfileDefinition prof = BuildValidPairProfile(fx);
        {
            const auto res = AnimationRetargeter::ValidateProfileForRigs(prof, fx.SrcSkelDef, fx.TgtSkelDef);
            B22_CHECK(res.Valid && res.Errors.empty());
        }

        // 1. Validation rejections: signature mismatch, missing bone, duplicate target, inverted topology
        {
            auto badSig = prof;
            badSig.SourceRigSignature = "wrong-sig";
            B22_CHECK(!AnimationRetargeter::ValidateProfileForRigs(badSig, fx.SrcSkelDef, fx.TgtSkelDef).Valid);

            auto badMissing = prof;
            badMissing.JointMappings.push_back({ GenerateAnimationId(), "NoSuchSrc", "", "Tgt_Cape", "", RetargetChainRole::None, true });
            B22_CHECK(!AnimationRetargeter::ValidateProfileForRigs(badMissing, fx.SrcSkelDef, fx.TgtSkelDef).Valid);

            auto badDup = prof;
            badDup.JointMappings.push_back({ GenerateAnimationId(), "Src_Hand_L", "", "Tgt_Spine", "", RetargetChainRole::None, true });
            B22_CHECK(!AnimationRetargeter::ValidateProfileForRigs(badDup, fx.SrcSkelDef, fx.TgtSkelDef).Valid);

            auto badInvert = prof;
            badInvert.JointMappings = {
                { GenerateAnimationId(), "Src_Root",  "", "Tgt_Arm_L", "", RetargetChainRole::Root, true },
                { GenerateAnimationId(), "Src_Arm_L", "", "Tgt_Root",  "", RetargetChainRole::ArmLeft, true }
            };
            B22_CHECK(!AnimationRetargeter::ValidateProfileForRigs(badInvert, fx.SrcSkelDef, fx.TgtSkelDef).Valid);
        }

        // 2. Analytic basis-transfer math, StepNext/terminal, proportional root, InPlace, unmapped joint, curves/events/markers
        {
            RetargetBakeOptions opts;
            opts.OutputClipName = "PaladinWalkBaked";
            opts.SourceClipRef = fx.SrcClipRef;
            opts.SourceSkeletonRef = fx.SrcSkelRef;
            opts.TargetSkeletonRef = fx.TgtSkelRef;
            opts.RetargetProfileRef = "retarget/BotToPaladin.axleasset";
            const auto bake = AnimationRetargeter::BakeClip(fx.SrcClipDef, fx.SrcSkelDef, fx.TgtSkelDef, prof, opts);
            B22_CHECK(bake.Success && bake.Errors.empty());
            const auto& outClip = bake.TargetClip;
            B22_CHECK(outClip.CompatibilitySignature == fx.TgtSkelDef.CompatibilitySignature);
            B22_CHECK(NearFloat(outClip.Duration, 1.0f));
            B22_CHECK(outClip.Curves.size() == 1 && outClip.Curves[0].Name == "WeightL" && outClip.Curves[0].Keys.size() == 3);
            B22_CHECK(outClip.SyncMarkers.size() == 1 && outClip.SyncMarkers[0].Name == "Apex");
            B22_CHECK(outClip.Events.size() == 1 &&
                      outClip.Events[0].JointRef == "Tgt_Hand_L" &&
                      outClip.Events[0].StringParam == "bone:Tgt_Hand_L");
            B22_CHECK(outClip.RetargetProvenance.has_value());
            B22_CHECK(outClip.RootMotion.Mode == RootMotionMode::RootBone);

            // Tgt_Cape is unmapped -> no channel generated in baked clip (preserves target bind rest pose)
            bool hasCape = false, hasSpine = false, hasRoot = false;
            const AnimationChannel* spineCh = nullptr;
            const AnimationChannel* rootCh = nullptr;
            for (const auto& ch : outClip.Channels) {
                if (ch.BoneName == "Tgt_Cape") hasCape = true;
                if (ch.BoneName == "Tgt_Spine") { hasSpine = true; spineCh = &ch; }
                if (ch.BoneName == "Tgt_Root") { hasRoot = true; rootCh = &ch; }
            }
            B22_CHECK(!hasCape && hasSpine && hasRoot);
            B22_CHECK(spineCh->RotationsInterpolation == AnimationInterpolation::StepNext);
            B22_CHECK(NearFloat(spineCh->Rotations.back().TimeStamp, 1.0f));

            // Check proportional root translation at t=1.0:
            // Src_Root moved (+1.0, +0.2, 0.0); rotated +90deg around Y => (0.0, +0.2, -1.0); scaled by height ratio (1.5 / 1.0 = 1.5) => (0, 0.3, -1.5)
            const glm::vec3 endRootPos = rootCh->InterpolatePosition(1.0f);
            B22_CHECK(NearVec3(endRootPos, glm::vec3(0.0f, 0.3f, -1.5f), 1e-3f));

            // Check analytic basis-transfer at t = 0.5 on Tgt_Spine global rotation:
            // At t=0.5, Src_Root rot = slerp(I, Y+25, 0.5) = Y+12.5deg; Src_Spine local = X+40deg
            // D = (Y+12.5 * X+40) * I; B = Y+90deg => Rt(t) = B * D * inv(B) * tgtSpineBindRot
            const glm::quat qRoot05 = rootCh->InterpolateRotation(0.5f);
            const glm::quat qSpineLocal05 = spineCh->InterpolateRotation(0.5f);
            const glm::quat qTgtGlobal05 = glm::normalize(qRoot05 * qSpineLocal05);

            const glm::quat qSrcRoot05 = glm::angleAxis(glm::radians(12.5f), glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::quat qSrcGlobal05 = glm::normalize(qSrcRoot05 * glm::angleAxis(glm::radians(40.0f), glm::vec3(1.0f, 0.0f, 0.0f)));
            const glm::quat qB = glm::normalize(prof.SourceToTargetBasisRotation);
            const glm::quat expectedTgtGlobal = glm::normalize(qB * qSrcGlobal05 * glm::inverse(qB) * fx.TgtSkelDef.Bones[1].BindRotation);
            B22_CHECK(NearQuat(qTgtGlobal05, expectedTgtGlobal, 1e-3f));

            // Check InPlace policy strips horizontal translation & yaw while preserving Root Y height * scale
            auto inPlaceProf = prof;
            inPlaceProf.RootTranslationPolicy = RetargetRootTranslationPolicy::InPlace;
            const auto inPlaceBake = AnimationRetargeter::BakeClip(fx.SrcClipDef, fx.SrcSkelDef, fx.TgtSkelDef, inPlaceProf, opts);
            B22_CHECK(inPlaceBake.Success);
            const AnimationChannel* ipRootCh = nullptr;
            for (const auto& ch : inPlaceBake.TargetClip.Channels) {
                if (ch.BoneName == "Tgt_Root") ipRootCh = &ch;
            }
            B22_CHECK(ipRootCh != nullptr);
            B22_CHECK(NearVec3(ipRootCh->InterpolatePosition(1.0f), glm::vec3(0.0f, 0.3f, 0.0f), 1e-3f));
            B22_CHECK(inPlaceBake.TargetClip.RootMotion.Mode == RootMotionMode::None);
        }

        // 3. Reject StrictRotationOnly non-root translation and non-uniform/zero scale
        {
            auto clipWithTrans = fx.SrcClipDef;
            clipWithTrans.Channels[2].Positions = {
                { 0.0f, glm::vec3(-0.30f, 0.40f, 0.0f) },
                { 0.5f, glm::vec3(-0.30f, 0.65f, 0.0f) }
            };
            auto strictProf = prof;
            strictProf.TransformStrictness = RetargetTransformStrictness::StrictRotationOnly;
            B22_CHECK(!AnimationRetargeter::BakeClip(clipWithTrans, fx.SrcSkelDef, fx.TgtSkelDef, strictProf).Success);

            auto clipNonUniformScale = fx.SrcClipDef;
            clipNonUniformScale.Channels[2].Scales = {
                { 0.0f, glm::vec3(1.0f) },
                { 0.5f, glm::vec3(2.0f, 1.0f, 1.0f) }
            };
            B22_CHECK(!AnimationRetargeter::BakeClip(clipNonUniformScale, fx.SrcSkelDef, fx.TgtSkelDef, prof).Success);

            auto clipZeroScale = fx.SrcClipDef;
            clipZeroScale.Channels[2].Scales = {
                { 0.0f, glm::vec3(1.0f) },
                { 0.5f, glm::vec3(0.0f, 1.0f, 1.0f) }
            };
            B22_CHECK(!AnimationRetargeter::BakeClip(clipZeroScale, fx.SrcSkelDef, fx.TgtSkelDef, prof).Success);
        }

        // 4. Verify AssetCooker excludes AnimationRetargetProfile while keeping baked target AnimationClip
        {
            std::filesystem::create_directories(env.Assets / "retarget");
            std::filesystem::create_directories(env.Assets / "anim");
            std::filesystem::create_directories(env.Assets / "scenes");

            const std::filesystem::path profPath = env.Assets / "retarget" / "BotToPaladin.axleasset";
            B22_CHECK(AnimationAssetCodec::SaveRetargetProfile(PathToUtf8(profPath), prof));

            const std::filesystem::path bakedPath = env.Assets / "anim" / "TgtPaladinWalk.axleasset";
            RetargetBakeOptions cookOpts;
            cookOpts.OutputClipName = "TgtPaladinWalk";
            cookOpts.SourceClipRef = fx.SrcClipRef;
            cookOpts.SourceSkeletonRef = fx.SrcSkelRef;
            cookOpts.TargetSkeletonRef = fx.TgtSkelRef;
            cookOpts.RetargetProfileRef = "retarget/BotToPaladin.axleasset";
            B22_CHECK(AnimationRetargeter::BakeAndPublishToFile(PathToUtf8(bakedPath), fx.SrcClipDef, fx.SrcSkelDef, fx.TgtSkelDef, prof, cookOpts).Success);

            auto scene = std::make_shared<Scene>();
            Entity e = scene->CreateEntity("TargetActor");
            auto& skm = e.AddComponent<SkeletalMeshComponent>();
            B22_CHECK(FileSystem::MakeAssetReference(fx.TgtMeshPath, skm.AssetPath));
            skm.SkeletonPath = fx.TgtSkelRef;
            SceneSerializer ser(scene.get());
            B22_CHECK(ser.Serialize(env.Assets / "scenes" / "CookCheck.axlescene"));

            auto proj = Project::New(env.Root);
            B22_CHECK(bool(proj));
            proj->GetConfig().Name = "B22CookCheck";
            proj->GetConfig().AssetDirectory = "assets";
            proj->GetConfig().StartScene = "scenes/CookCheck.axlescene";
            ProjectSerializer pser(proj);
            const std::filesystem::path projPath = env.Root / "Project.axleproj";
            B22_CHECK(pser.Serialize(projPath));

            CookSettings cookSettings;
            cookSettings.ProjectPath = projPath;
            cookSettings.AssetDirectory = env.Assets;
            cookSettings.OutputDirectory = env.Root / "export";
            cookSettings.PackageName = "Data.axlepak";
            cookSettings.BakeMeshesToBinary = false;
            cookSettings.IncludeShaders = false;
            cookSettings.CopyExecutables = false;
            const CookResult cookRes = ProjectCooker::CookProject(cookSettings);
            B22_CHECK(cookRes.Success);

            Package pkg;
            B22_CHECK(pkg.Open(cookRes.PackagePath));
            B22_CHECK(pkg.HasEntry("anim/TgtPaladinWalk.axleasset"));
            B22_CHECK(!pkg.HasEntry("retarget/BotToPaladin.axleasset"));
        }

        std::cout << "[AnimationStudioB22] TestRetargetValidationBasisAndCookerExclusion PASS\n";
        return true;
    }

    bool TestRetargetStudioDualPreviewRebakeAndUndo(ScratchProjectEnv& env) {
        DissimilarRigPairFixture fx;
        B22_CHECK(BuildDissimilarPairFixture(env.Assets, fx));

        const std::string origSrcSkelBytes = ReadWholeFile(fx.SrcSkelPath);
        const std::string origSrcClipBytes = ReadWholeFile(fx.SrcClipPath);
        B22_CHECK(!origSrcSkelBytes.empty() && !origSrcClipBytes.empty());

        ImGuiHeadlessContext ui;
        std::string err;
        const std::filesystem::path profilePath = env.Assets / "retarget" / "StudioProfile.axleasset";
        const std::filesystem::path bakedPath = env.Assets / "target" / "BakedPaladinWalk.axleasset";
        std::filesystem::create_directories(profilePath.parent_path());

        {
            AnimationStudioPanel panel;
            panel.SetPreviewSize(480, 360);
            panel.SetSourcePreviewSize(320, 280);
            panel.NewRetargetDocument("StudioProfile");
            B22_CHECK(panel.GetMode() == AnimationStudioMode::Retarget);

            B22_CHECK(panel.SetRetargetSourceSkeleton(fx.SrcSkelPath, &err));
            B22_CHECK(panel.SetRetargetTargetSkeleton(fx.TgtSkelPath, &err));
            B22_CHECK(panel.SetRetargetSourceClip(fx.SrcClipPath, &err));

            const size_t autoCount = panel.AutoMapRetargetBones(&err);
            B22_CHECK(autoCount == 4);
            B22_CHECK(panel.GetRetargetBakeErrors().empty());
            B22_CHECK(panel.GetLastReadyBakedRetargetClip() != nullptr);

            const glm::quat basisY90 = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            B22_CHECK(panel.UpdateRetargetSettings(
                "Src_Root", "Tgt_Root", basisY90,
                RetargetTransformStrictness::PreserveTargetOffsets,
                RetargetRootTranslationPolicy::TransferProportional,
                1.0f, 30, false, &err));

            // Undo & Redo alignment change
            B22_CHECK(panel.RetargetDocument().Undo());
            panel.EvaluateRetargetPreview();
            B22_CHECK(NearQuat(panel.RetargetDocument().GetDefinition().SourceToTargetBasisRotation, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
            B22_CHECK(panel.RetargetDocument().Redo());
            panel.EvaluateRetargetPreview();
            B22_CHECK(NearQuat(panel.RetargetDocument().GetDefinition().SourceToTargetBasisRotation, basisY90));

            // Dual Preview synchronized vs independent playback & camera
            panel.SetRetargetSyncPlayback(true);
            panel.SetPreviewTimeSeconds(0.55f);
            B22_CHECK(NearFloat(panel.GetPreviewTimeSeconds(), 0.55f));
            B22_CHECK(NearFloat(panel.GetSourcePreviewTimeSeconds(), 0.55f));
            AnimationPose srcPose05, tgtPose05;
            B22_CHECK(panel.GetSourcePreviewPose(srcPose05) && panel.GetPreviewPose(tgtPose05));
            B22_CHECK(!NearQuat(srcPose05.Transforms[2].Rotation, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), 1e-3f));
            B22_CHECK(!NearQuat(tgtPose05.Transforms[2].Rotation, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), 1e-3f));

            panel.SetRetargetSyncPlayback(false);
            panel.SetSourcePreviewTimeSeconds(0.10f);
            B22_CHECK(NearFloat(panel.GetSourcePreviewTimeSeconds(), 0.10f));
            B22_CHECK(NearFloat(panel.GetPreviewTimeSeconds(), 0.55f));

            panel.SetRetargetSyncCamera(false);
            panel.SetPreviewCameraOrbit(80.0f, 10.0f, 1.5f);
            panel.SetSourcePreviewCameraOrbit(-40.0f, 25.0f, 1.1f);
            B22_CHECK(NearFloat(panel.GetCameraYaw(), 80.0f) && NearFloat(panel.GetSourceCameraYaw(), -40.0f));

            // Invalid mapping retains last-ready baked clip cleanly
            const std::string prevReadyId = panel.GetLastReadyBakedRetargetClip()->Id;
            RetargetJointMapping badMap;
            badMap.MappingId = GenerateAnimationId();
            badMap.SourceBoneName = "NonExistentSrcBone";
            badMap.TargetBoneName = "Tgt_Cape";
            badMap.Required = true;
            B22_CHECK(panel.AddRetargetMapping(badMap, &err));
            B22_CHECK(!panel.GetRetargetBakeErrors().empty());
            B22_CHECK(panel.GetLastReadyBakedRetargetClip() != nullptr &&
                      panel.GetLastReadyBakedRetargetClip()->Id == prevReadyId);
            B22_CHECK(panel.RetargetDocument().Undo());
            panel.EvaluateRetargetPreview();
            B22_CHECK(panel.GetRetargetBakeErrors().empty());

            // Save & reopen profile cleanly
            B22_CHECK(panel.SaveRetargetDocumentAs(profilePath, &err));
            panel.Shutdown();
        }

        // Reopen in fresh panel, Bake & Atomic Rebake preserving AF-01 UUID + ClipId + Open in Clip Mode
        AnimationStudioPanel panel2;
        panel2.SetPreviewSize(480, 360);
        B22_CHECK(panel2.OpenAsset(profilePath, &err));
        B22_CHECK(panel2.GetMode() == AnimationStudioMode::Retarget);
        B22_CHECK(panel2.SetRetargetSourceClip(fx.SrcClipPath, &err));

        // Render all 4 RetargetAuthoringTabs across wide & compact layouts headless
        const std::pair<float, float> layouts[2] = { { 1440.0f, 900.0f }, { 960.0f, 620.0f } };
        const RetargetAuthoringTab tabs[4] = {
            RetargetAuthoringTab::Setup,
            RetargetAuthoringTab::Mappings,
            RetargetAuthoringTab::Alignment,
            RetargetAuthoringTab::Diagnostics
        };
        for (int li = 0; li < 2; ++li) {
            ImGui::GetIO().DisplaySize = ImVec2(layouts[li].first, layouts[li].second);
            for (int ti = 0; ti < 4; ++ti) {
                panel2.SetRetargetTab(tabs[ti]);
                ImGui::NewFrame();
                panel2.RenderWorkspaceView(ImVec2(0.0f, 0.0f),
                                           ImVec2(layouts[li].first, layouts[li].second),
                                           "B22RetargetUI");
                ImGui::Render();
            }
        }

        // First Bake
        const RetargetBakeResult bake1 = panel2.BakeRetargetTargetClip(bakedPath, "PaladinWalk", &err);
        B22_CHECK(bake1.Success);
        const std::string ident1 = ReadIdentityLine(bakedPath);
        B22_CHECK(ident1.rfind("# AxleFileIdentity:", 0) == 0);
        const std::string clipId1 = bake1.TargetClip.Id;
        B22_CHECK(bake1.TargetClip.RetargetProvenance.has_value() && bake1.TargetClip.RetargetProvenance->Revision == 1);

        // Second Rebake (changed SampleRate = 45): preserves AF-01 UUID & clip Id, increments Revision to 2
        const auto& profDef = panel2.RetargetDocument().GetDefinition();
        B22_CHECK(panel2.UpdateRetargetSettings(
            profDef.SourceRootBoneName, profDef.TargetRootBoneName, profDef.SourceToTargetBasisRotation,
            profDef.TransformStrictness, profDef.RootTranslationPolicy,
            profDef.RootTranslationScale, 45, profDef.UseExplicitReferencePoses, &err));
        const RetargetBakeResult bake2 = panel2.BakeRetargetTargetClip(bakedPath, "PaladinWalk", &err);
        B22_CHECK(bake2.Success);
        B22_CHECK(ReadIdentityLine(bakedPath) == ident1);
        B22_CHECK(bake2.TargetClip.Id == clipId1);
        B22_CHECK(NearFloat(bake2.TargetClip.FrameRate, 45.0f));
        B22_CHECK(bake2.TargetClip.RetargetProvenance.has_value() && bake2.TargetClip.RetargetProvenance->Revision == 2);

        // Failed rebake leaves existing baked target file byte-for-byte untouched
        const std::string bytesBeforeFail = ReadWholeFile(bakedPath);
        {
            RetargetJointMapping broken;
            broken.MappingId = GenerateAnimationId();
            broken.SourceBoneName = "InvalidMissingBone";
            broken.TargetBoneName = "Tgt_Cape";
            broken.Required = true;
            B22_CHECK(panel2.AddRetargetMapping(broken, &err));
            const RetargetBakeResult failBake = panel2.BakeRetargetTargetClip(bakedPath, "PaladinWalk", &err);
            B22_CHECK(!failBake.Success);
            B22_CHECK(ReadWholeFile(bakedPath) == bytesBeforeFail);
            B22_CHECK(panel2.RetargetDocument().Undo());
            panel2.EvaluateRetargetPreview();
        }

        // Source skeleton & source clip files remained completely untouched on disk
        B22_CHECK(ReadWholeFile(fx.SrcSkelPath) == origSrcSkelBytes);
        B22_CHECK(ReadWholeFile(fx.SrcClipPath) == origSrcClipBytes);

        // Open baked clip in Clip Mode -> releases secondary Source preview resources & exposes curves/events/markers
        B22_CHECK(panel2.OpenBakedRetargetClipInClipMode(&err));
        B22_CHECK(panel2.GetMode() == AnimationStudioMode::Clip);
        B22_CHECK(!panel2.IsSourcePreviewAllocated());
        const auto& clipDef = panel2.ClipDocument().GetDefinition();
        B22_CHECK(clipDef.Id == clipId1);
        B22_CHECK(clipDef.Curves.size() == 1 && clipDef.Curves[0].Name == "WeightL");
        B22_CHECK(clipDef.Events.size() == 1 && clipDef.Events[0].Name == "Strike");
        B22_CHECK(clipDef.SyncMarkers.size() == 1 && clipDef.SyncMarkers[0].Name == "Apex");

        panel2.Shutdown();
        std::cout << "[AnimationStudioB22] TestRetargetStudioDualPreviewRebakeAndUndo PASS\n";
        return true;
    }

    bool TestBakedTargetClipRuntimeAndEditorOnlyProvenance(ScratchProjectEnv& env) {
        DissimilarRigPairFixture fx;
        B22_CHECK(BuildDissimilarPairFixture(env.Assets, fx));

        const std::filesystem::path profPath = env.Assets / "retarget" / "ProdRetarget.axleasset";
        const std::filesystem::path bakedPath = env.Assets / "target" / "PaladinBaked.axleasset";
        std::filesystem::create_directories(profPath.parent_path());

        std::string err;
        {
            ImGuiHeadlessContext ui;
            AnimationStudioPanel panel;
            panel.NewRetargetDocument("ProdRetarget");
            B22_CHECK(panel.SetRetargetSourceSkeleton(fx.SrcSkelPath, &err));
            B22_CHECK(panel.SetRetargetTargetSkeleton(fx.TgtSkelPath, &err));
            B22_CHECK(panel.SetRetargetSourceClip(fx.SrcClipPath, &err));
            B22_CHECK(panel.AutoMapRetargetBones(&err) == 4);
            B22_CHECK(panel.SaveRetargetDocumentAs(profPath, &err));
            const auto res = panel.BakeRetargetTargetClip(bakedPath, "PaladinBaked", &err);
            B22_CHECK(res.Success);
            panel.Shutdown();
        }

        std::string bakedRef;
        if (!FileSystem::MakeAssetReference(bakedPath, bakedRef)) bakedRef = PathToUtf8(bakedPath);

        // 1. Verify EditorOnly provenance tags on baked clip dependency edges
        {
            AnimationClipDefinition loadedBaked;
            B22_CHECK(AnimationAssetCodec::LoadAnimationClip(PathToUtf8(bakedPath), loadedBaked, &err));
            std::vector<AnimationDependencyEdge> edges;
            EnumerateAnimationClipDependencies(loadedBaked, edges);
            bool sawRuntimeSkel = false, sawEditorProf = false, sawEditorSrcClip = false, sawEditorSrcSkel = false;
            for (const auto& edge : edges) {
                if (edge.OwnerField == "skeletonRef" && edge.RequiredForRuntime) sawRuntimeSkel = true;
                if (edge.OwnerField == "retargetProvenance.retargetProfileRef" && !edge.RequiredForRuntime) sawEditorProf = true;
                if (edge.OwnerField == "retargetProvenance.sourceClipRef" && !edge.RequiredForRuntime) sawEditorSrcClip = true;
                if (edge.OwnerField == "retargetProvenance.sourceSkeletonRef" && !edge.RequiredForRuntime) sawEditorSrcSkel = true;
            }
            B22_CHECK(sawRuntimeSkel && sawEditorProf && sawEditorSrcClip && sawEditorSrcSkel);
        }

        // 2. Bind baked clip in target character AnimatorController + Scene + PrefabInstanceComponent
        AnimatorControllerDefinition ctrl;
        ctrl.SchemaVersion = 1;
        ctrl.Id = GenerateAnimationId();
        ctrl.Name = "PaladinCtrl";
        ctrl.SkeletonRef = fx.TgtSkelRef;
        ctrl.CompatibilitySignature = fx.TgtSkelDef.CompatibilitySignature;
        StateDefinition st;
        st.Id = GenerateAnimationId();
        st.Name = "Walk";
        st.NodeType = AnimationNodeType::Clip;
        st.MotionAssetRef = bakedRef;
        ctrl.States.push_back(st);
        ctrl.EntryStateId = st.Id;
        const std::filesystem::path ctrlPath = env.Assets / "target" / "PaladinCtrl.axleasset";
        B22_CHECK(AnimationAssetCodec::SaveAnimatorController(PathToUtf8(ctrlPath), ctrl, &err));
        std::string ctrlRef, meshRef;
        if (!FileSystem::MakeAssetReference(ctrlPath, ctrlRef)) ctrlRef = PathToUtf8(ctrlPath);
        if (!FileSystem::MakeAssetReference(fx.TgtMeshPath, meshRef)) meshRef = PathToUtf8(fx.TgtMeshPath);

        auto scene = std::make_shared<Scene>();
        Entity paladin = scene->CreateEntity("Paladin");
        auto& skm = paladin.AddComponent<SkeletalMeshComponent>(nullptr, meshRef, fx.TgtSkelRef);
        auto& ac = paladin.AddComponent<AnimatorComponent>();
        ac.ControllerPath = ctrlRef;
        B22_CHECK(ResolveAnimationBinding(&skm, &ac));
        B22_CHECK(ac.AnimatorInstance != nullptr);

        const std::filesystem::path asmPath = env.Assets / "target" / "PaladinPrefab.axleasset";
        B22_CHECK(PrefabSerializer::Serialize(asmPath, paladin));

        SceneSerializer ser(scene.get());
        const std::string sceneData = ser.SerializeToString();

        // Capture reference runtime state while source files exist
        scene->OnRuntimeStart(nullptr);
        for (int i = 0; i < 30; ++i) {
            scene->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);
        }
        const AnimationPose expectedPose = ac.AnimatorInstance->GetCurrentPose();
        const std::vector<float> expectedCurves = ac.AnimatorInstance->GetCurveValues();
        B22_CHECK(!expectedCurves.empty());

        // 3. Delete ALL retarget inputs from disk (source skeleton, source mesh, source clip, retarget profile)
        std::error_code ec;
        std::filesystem::remove_all(env.Assets / "source", ec);
        std::filesystem::remove_all(env.Assets / "retarget", ec);
        B22_CHECK(!std::filesystem::exists(fx.SrcSkelPath) &&
                  !std::filesystem::exists(fx.SrcClipPath) &&
                  !std::filesystem::exists(profPath));

        // Load scene and Prefab/Assembly in a fresh Scene after deletion -> zero errors, exact parity
        auto cleanScene = std::make_shared<Scene>();
        SceneSerializer deser(cleanScene.get());
        B22_CHECK(deser.DeserializeFromString(sceneData));
        Entity loadedPaladin = cleanScene->GetEntityByUUID(paladin.GetUUID());
        B22_CHECK((bool)loadedPaladin && loadedPaladin.HasComponent<AnimatorComponent>());
        B22_CHECK(loadedPaladin.GetComponent<AnimatorComponent>().AnimatorInstance != nullptr);

        Entity prefabPaladin = PrefabSerializer::Deserialize(asmPath, cleanScene.get(), nullptr, glm::vec3(3.0f, 0.0f, 0.0f));
        B22_CHECK((bool)prefabPaladin && prefabPaladin.HasComponent<PrefabInstanceComponent>());
        B22_CHECK(prefabPaladin.GetComponent<AnimatorComponent>().AnimatorInstance != nullptr);

        cleanScene->OnRuntimeStart(nullptr);
        for (int i = 0; i < 30; ++i) {
            cleanScene->ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);
        }
        const auto& cleanPose = loadedPaladin.GetComponent<AnimatorComponent>().AnimatorInstance->GetCurrentPose();
        const auto& cleanCurves = loadedPaladin.GetComponent<AnimatorComponent>().AnimatorInstance->GetCurveValues();
        B22_CHECK(cleanPose.Transforms.size() == expectedPose.Transforms.size());
        for (size_t b = 0; b < cleanPose.Transforms.size(); ++b) {
            B22_CHECK(NearVec3(cleanPose.Transforms[b].Translation, expectedPose.Transforms[b].Translation));
            B22_CHECK(NearQuat(cleanPose.Transforms[b].Rotation, expectedPose.Transforms[b].Rotation));
        }
        B22_CHECK(cleanCurves.size() == expectedCurves.size());
        for (size_t c = 0; c < cleanCurves.size(); ++c) {
            B22_CHECK(NearFloat(cleanCurves[c], expectedCurves[c]));
        }

        std::cout << "[AnimationStudioB22] TestBakedTargetClipRuntimeAndEditorOnlyProvenance PASS\n";
        return true;
    }

    bool RunCpuTests() {
        ScratchProjectEnv env("cpu");
        B22_CHECK(TestRetargetValidationBasisAndCookerExclusion(env));
        B22_CHECK(TestRetargetStudioDualPreviewRebakeAndUndo(env));
        B22_CHECK(TestBakedTargetClipRuntimeAndEditorOnlyProvenance(env));
        std::cout << "[AnimationStudioB22] cpu PASS\n";
        return true;
    }

    bool RunGpuTests(RHIType backend, const std::string& label) {
        ScratchProjectEnv env(label);

        RHIDeviceDesc devDesc;
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.EnableValidation = true;
        devDesc.EnableNRIValidation = true;
        devDesc.Headless = true;
        const uint64_t valErrorsBefore = GetRHIValidationErrorCount();
        B22_CHECK(RHIDevice::Get().Init(devDesc));
        B22_CHECK(RHIDevice::Get().IsNativeReady() && RHIDevice::Get().GetBackend() == backend);

        {
            DissimilarRigPairFixture fx;
            B22_CHECK(BuildDissimilarPairFixture(env.Assets, fx));
            const std::filesystem::path bakedPath = env.Assets / "target" / "GpuRetargetClip.axleasset";
            std::string err;

            ImGuiHeadlessContext ui;
            AnimationStudioPanel panel;
            panel.SetShowBones(true);
            panel.SetPreviewSize(480, 360);
            panel.SetSourcePreviewSize(320, 280);
            panel.NewRetargetDocument("GpuRetarget");

            B22_CHECK(panel.SetRetargetSourceSkeleton(fx.SrcSkelPath, &err));
            B22_CHECK(panel.SetRetargetTargetSkeleton(fx.TgtSkelPath, &err));
            B22_CHECK(panel.SetRetargetSourceClip(fx.SrcClipPath, &err));
            B22_CHECK(panel.AutoMapRetargetBones(&err) == 4);

            panel.SetRetargetSyncPlayback(true);
            panel.SetPreviewTimeSeconds(0.5f);

            // Render BOTH Source and Target 3D Previews in Retarget Mode
            B22_CHECK(panel.RenderSourcePreviewToTarget());
            B22_CHECK(panel.RenderPreviewToTarget());
            B22_CHECK(panel.GetLastSourcePreviewRenderResult().Success);
            B22_CHECK(panel.GetLastPreviewRenderResult().Success);
            B22_CHECK(panel.IsSourcePreviewAllocated());
            B22_CHECK(panel.GetSourcePreviewRenderCount() == 1);
            B22_CHECK(panel.GetPreviewRenderCount() == 1);

            // Resize both viewports cleanly on GPU
            panel.SetSourcePreviewSize(384, 320);
            panel.SetPreviewSize(512, 384);
            B22_CHECK(panel.RenderSourcePreviewToTarget());
            B22_CHECK(panel.RenderPreviewToTarget());
            B22_CHECK(panel.GetSourcePreviewRenderCount() == 2);
            B22_CHECK(panel.GetPreviewRenderCount() == 2);

            // Bake and transition to Clip Mode -> releases secondary source preview
            const auto bakeRes = panel.BakeRetargetTargetClip(bakedPath, "GpuBakedClip", &err);
            B22_CHECK(bakeRes.Success);
            B22_CHECK(panel.OpenBakedRetargetClipInClipMode(&err));
            B22_CHECK(panel.GetMode() == AnimationStudioMode::Clip);
            B22_CHECK(!panel.IsSourcePreviewAllocated());
            B22_CHECK(panel.RenderPreviewToTarget());
            B22_CHECK(panel.GetPreviewRenderCount() == 3);

            panel.Shutdown();
        }

        RenderService::Get().Shutdown();
        RHIMeshRegistry::Get().Shutdown();
        RHIPipelineCache::Get().Clear();
        RHIMaterial::ReleaseDefaultTextures();
        B22_CHECK(RHIDevice::Get().Shutdown());
        B22_CHECK(GetRHIValidationErrorCount() == valErrorsBefore);
        std::cout << "[AnimationStudioB22] " << label << " PASS\n";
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
            std::cerr << "Usage: AxleAnimationStudioB22Tests <cpu|dx12|vulkan>\n";
            JobSystem::Shutdown();
            return 2;
        }
    } catch (const std::exception& ex) {
        std::cerr << "[AnimationStudioB22 EXCEPTION] " << ex.what() << "\n";
        ok = false;
    }

    RHIShaderCompiler::Get().Shutdown();
    JobSystem::Shutdown();
    return ok ? 0 : 1;
}
