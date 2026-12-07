#include <Kite/Scene.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/SceneAnimationSystem.hpp>
#include <Kite/Skeleton.hpp>
#include <Kite/AnimationClip.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationResources.hpp>
#include <Kite/AnimationRetargeter.hpp>
#include <Kite/AnimationStateMachine.hpp>
#include <Kite/CompiledControllerProgram.hpp>
#include <Kite/Animator.hpp>
#include <Kite/RuntimeRetargetTable.hpp>
#include <Kite/PoseSearchDatabase.hpp>
#include <Kite/SkeletalMorphTargets.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/AssetLinter.hpp>
#include <Kite/PoseSearchCooker.hpp>
#include <Kite/ProjectCooker.hpp>

#ifdef KITE_TEST_HAS_EDITOR_UI
#include <Kite/AnimationStudioPanel.hpp>
#endif

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

    bool Check(bool condition, const char* message) {
        if (!condition) {
            std::cerr << "FAIL: " << message << "\n";
            return false;
        }
        return true;
    }

    bool WriteProjectYamlFile(const std::filesystem::path& projPath,
                              const std::string& name,
                              const std::string& startScene,
                              const std::string& assetDirectory,
                              const std::vector<std::string>& dynamicRoots = {}) {
        std::ofstream out(projPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            return false;
        }
        out << "Project:\n"
            << "  SchemaVersion: 2\n"
            << "  Name: " << name << "\n"
            << "  StartScene: " << startScene << "\n"
            << "  AssetDirectory: " << assetDirectory << "\n";
        if (!dynamicRoots.empty()) {
            out << "  DynamicAssetRoots:\n";
            for (const auto& root : dynamicRoots) {
                out << "    - " << root << "\n";
            }
        }
        out.flush();
        return out.good();
    }

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const char* prefix) {
            const auto base = std::filesystem::temp_directory_path() / "KiteEngineM38Tests";
            std::error_code ec;
            std::filesystem::create_directories(base, ec);
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            Root = base / (std::string(prefix) + "_" + std::to_string(stamp));
            std::filesystem::create_directories(Root, ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    Kite::Bone MakeBone(const std::string& name, int parentId, const glm::vec3& localPos,
                        const glm::quat& localRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                        const glm::vec3& localScale = glm::vec3(1.0f)) {
        Kite::Bone b;
        b.Name = name;
        b.ParentID = parentId;
        glm::mat4 T = glm::translate(glm::mat4(1.0f), localPos);
        glm::mat4 R = glm::mat4_cast(glm::normalize(localRot));
        glm::mat4 S = glm::scale(glm::mat4(1.0f), localScale);
        b.LocalTransform = T * R * S;
        b.HasExplicitBindTRS = true;
        b.BindTranslation = localPos;
        b.BindRotation = glm::normalize(localRot);
        b.BindScale = localScale;
        return b;
    }

    Kite::SkeletonDefinition MakeSkeletonDef(const std::string& name, std::vector<Kite::Bone> bones) {
        const size_t n = bones.size();
        std::vector<glm::mat4> globals(n, glm::mat4(1.0f));
        for (size_t i = 0; i < n; ++i) {
            const int p = bones[i].ParentID;
            globals[i] = (p >= 0) ? (globals[static_cast<size_t>(p)] * bones[i].LocalTransform) : bones[i].LocalTransform;
            bones[i].InverseBindMatrix = glm::inverse(globals[i]);
        }
        Kite::SkeletonDefinition def;
        def.SchemaVersion = 1u;
        def.Id = Kite::GenerateAnimationId();
        def.Name = name;
        def.Bones = std::move(bones);
        def.CompatibilitySignature = Kite::SkeletonDefinition::ComputeSignature(def.Bones);
        return def;
    }

    Kite::AnimationClipDefinition MakeLocomotionClipDef(const std::string& name,
                                                        const Kite::SkeletonDefinition& rigDef,
                                                        const glm::vec3& velXZ,
                                                        float yawRateRad,
                                                        float footFreqHz,
                                                        float duration = 1.0f,
                                                        float fps = 30.0f) {
        Kite::AnimationClipDefinition def;
        def.SchemaVersion = 1u;
        def.Id = Kite::GenerateAnimationId();
        def.Name = name;
        def.CompatibilitySignature = rigDef.CompatibilitySignature;
        def.Duration = duration;
        def.FrameRate = fps;
        def.RootMotion.Mode = Kite::RootMotionMode::RootBone;
        def.RootMotion.ExtractTranslationX = true;
        def.RootMotion.ExtractTranslationZ = true;
        def.RootMotion.ExtractYaw = true;

        const uint32_t frameCount = static_cast<uint32_t>(std::round(duration * fps)) + 1u;
        auto makeChannel = [&](const std::string& boneName) {
            Kite::AnimationChannel ch;
            ch.BoneName = boneName;
            for (size_t b = 0; b < rigDef.Bones.size(); ++b) {
                if (rigDef.Bones[b].Name == boneName) {
                    ch.BoneIndex = static_cast<int>(b);
                    break;
                }
            }
            return ch;
        };

        Kite::AnimationChannel rootCh = makeChannel(rigDef.Bones[0].Name);
        Kite::AnimationChannel hipsCh = (rigDef.Bones[0].Name != "Hips") ? makeChannel("Hips") : Kite::AnimationChannel{};
        Kite::AnimationChannel spineCh = makeChannel("Spine");
        Kite::AnimationChannel lfCh = makeChannel("LeftFoot");
        Kite::AnimationChannel rfCh = makeChannel("RightFoot");

        for (uint32_t i = 0; i < frameCount; ++i) {
            const float t = std::min(duration, static_cast<float>(i) / fps);
            const float phase = t * 2.0f * 3.14159265f * footFreqHz;
            if (rootCh.BoneIndex >= 0) {
                const glm::vec3 pos = rigDef.Bones[static_cast<size_t>(rootCh.BoneIndex)].BindTranslation + velXZ * t;
                const glm::quat rot = glm::angleAxis(yawRateRad * t, glm::vec3(0.0f, 1.0f, 0.0f));
                rootCh.Positions.push_back({ t, pos });
                rootCh.Rotations.push_back({ t, rot });
            }
            if (hipsCh.BoneIndex >= 0) {
                const glm::vec3 bindT = rigDef.Bones[static_cast<size_t>(hipsCh.BoneIndex)].BindTranslation;
                hipsCh.Positions.push_back({ t, bindT + glm::vec3(0.0f, 0.03f * std::sin(phase), 0.0f) });
                hipsCh.Rotations.push_back({ t, glm::angleAxis(0.15f * std::sin(phase), glm::vec3(0.0f, 1.0f, 0.0f)) });
            }
            if (spineCh.BoneIndex >= 0) {
                spineCh.Rotations.push_back({ t, glm::angleAxis(0.25f * std::cos(phase), glm::vec3(1.0f, 0.0f, 0.0f)) });
            }
            if (lfCh.BoneIndex >= 0) {
                const glm::vec3 bindT = rigDef.Bones[static_cast<size_t>(lfCh.BoneIndex)].BindTranslation;
                lfCh.Positions.push_back({ t, bindT + glm::vec3(0.0f, 0.08f * std::max(0.0f, std::sin(phase)), 0.25f * std::cos(phase)) });
            }
            if (rfCh.BoneIndex >= 0) {
                const glm::vec3 bindT = rigDef.Bones[static_cast<size_t>(rfCh.BoneIndex)].BindTranslation;
                rfCh.Positions.push_back({ t, bindT + glm::vec3(0.0f, 0.08f * std::max(0.0f, -std::sin(phase)), -0.25f * std::cos(phase)) });
            }
        }

        if (rootCh.BoneIndex >= 0) def.Channels.push_back(std::move(rootCh));
        if (hipsCh.BoneIndex >= 0) def.Channels.push_back(std::move(hipsCh));
        if (spineCh.BoneIndex >= 0) def.Channels.push_back(std::move(spineCh));
        if (lfCh.BoneIndex >= 0) def.Channels.push_back(std::move(lfCh));
        if (rfCh.BoneIndex >= 0) def.Channels.push_back(std::move(rfCh));
        return def;
    }

    std::shared_ptr<Kite::AnimationClip> BuildRuntimeClip(const Kite::AnimationClipDefinition& def,
                                                          const Kite::Skeleton& rig) {
        auto clip = std::make_shared<Kite::AnimationClip>(def.Name, def.Duration, def.FrameRate);
        clip->SetRootMotion(def.RootMotion);
        clip->SetCurves(def.Curves);
        std::vector<std::string> errs;
        clip->ReplaceChannels(def.Channels, &rig, &errs);
        return clip;
    }

    bool TestRuntimeRetargetHeterogeneous() {
        std::cout << "[M38-D2.2] Running TestRuntimeRetargetHeterogeneous...\n";
        bool ok = true;

        const auto srcDef = MakeSkeletonDef("Src10Rig", {
            MakeBone("SrcRoot", -1, glm::vec3(0.0f, 0.0f, 0.0f)),
            MakeBone("Hips", 0, glm::vec3(0.0f, 0.9f, 0.0f)),
            MakeBone("Spine", 1, glm::vec3(0.0f, 0.2f, 0.0f)),
            MakeBone("Chest", 2, glm::vec3(0.0f, 0.2f, 0.0f)),
            MakeBone("Neck", 3, glm::vec3(0.0f, 0.15f, 0.0f)),
            MakeBone("Head", 4, glm::vec3(0.0f, 0.15f, 0.0f)),
            MakeBone("UpperArm_R", 3, glm::vec3(0.2f, 0.1f, 0.0f)),
            MakeBone("Forearm_R", 6, glm::vec3(0.25f, 0.0f, 0.0f)),
            MakeBone("UpperLeg_L", 1, glm::vec3(-0.1f, -0.05f, 0.0f)),
            MakeBone("LowerLeg_L", 8, glm::vec3(0.0f, -0.42f, 0.0f))
        });

        const glm::quat auxBindRotWing = glm::normalize(glm::angleAxis(0.45f, glm::vec3(0.0f, 0.0f, 1.0f)));
        const glm::quat auxBindRotFinger = glm::normalize(glm::angleAxis(-0.32f, glm::vec3(1.0f, 0.0f, 0.0f)));
        const auto tgtDef = MakeSkeletonDef("Tgt14TallRig", {
            MakeBone("TgtRoot", -1, glm::vec3(0.0f, 0.0f, 0.0f)),
            MakeBone("Pelvis", 0, glm::vec3(0.0f, 1.26f, 0.0f)),
            MakeBone("Torso", 1, glm::vec3(0.0f, 0.28f, 0.0f)),
            MakeBone("Ribs", 2, glm::vec3(0.0f, 0.28f, 0.0f)),
            MakeBone("Cervical", 3, glm::vec3(0.0f, 0.21f, 0.0f)),
            MakeBone("Skull", 4, glm::vec3(0.0f, 0.21f, 0.0f)),
            MakeBone("ArmR", 3, glm::vec3(0.28f, 0.14f, 0.0f)),
            MakeBone("ElbowR", 6, glm::vec3(0.35f, 0.0f, 0.0f)),
            MakeBone("ThighL", 1, glm::vec3(-0.14f, -0.07f, 0.0f)),
            MakeBone("ShinL", 8, glm::vec3(0.0f, -0.58f, 0.0f)),
            MakeBone("WingL", 3, glm::vec3(-0.22f, 0.05f, -0.1f), auxBindRotWing),
            MakeBone("WingR", 3, glm::vec3(0.22f, 0.05f, -0.1f), auxBindRotWing),
            MakeBone("Finger1_R", 7, glm::vec3(0.12f, 0.0f, 0.0f), auxBindRotFinger),
            MakeBone("Finger2_R", 12, glm::vec3(0.08f, 0.0f, 0.0f), auxBindRotFinger)
        });

        auto srcRig = Kite::BuildAnimationSkeleton(srcDef);
        auto tgtRig = Kite::BuildAnimationSkeleton(tgtDef);
        ok &= Check(srcRig != nullptr && tgtRig != nullptr, "Build heterogeneous source & target rigs");
        if (!ok) return false;

        Kite::AnimationRetargetProfileDefinition prof;
        prof.Id = Kite::GenerateAnimationId();
        prof.Name = "HeroToGiantRuntimeRetarget";
        prof.SourceSkeletonRef = "Src10Rig.kiteasset";
        prof.TargetSkeletonRef = "Tgt14TallRig.kiteasset";
        prof.SourceRootBoneName = "Hips";
        prof.TargetRootBoneName = "Pelvis";
        prof.RootTranslationPolicy = Kite::RetargetRootTranslationPolicy::TransferProportional;
        prof.AllowRuntimeRetarget = true;
        auto mapPair = [&](const char* s, const char* t, Kite::RetargetChainRole role) {
            Kite::RetargetJointMapping m;
            m.MappingId = Kite::GenerateAnimationId();
            m.SourceBoneName = s;
            m.TargetBoneName = t;
            m.ChainRole = role;
            m.Required = (role == Kite::RetargetChainRole::Root || role == Kite::RetargetChainRole::Spine);
            prof.JointMappings.push_back(m);
        };
        mapPair("Hips", "Pelvis", Kite::RetargetChainRole::Root);
        mapPair("Spine", "Torso", Kite::RetargetChainRole::Spine);
        mapPair("Chest", "Ribs", Kite::RetargetChainRole::Spine);
        mapPair("Neck", "Cervical", Kite::RetargetChainRole::Head);
        mapPair("Head", "Skull", Kite::RetargetChainRole::Head);
        mapPair("UpperArm_R", "ArmR", Kite::RetargetChainRole::ArmRight);
        mapPair("Forearm_R", "ElbowR", Kite::RetargetChainRole::ArmRight);
        mapPair("UpperLeg_L", "ThighL", Kite::RetargetChainRole::LegLeft);
        mapPair("LowerLeg_L", "ShinL", Kite::RetargetChainRole::LegLeft);
        // Optional missing source bone should warn/skip cleanly rather than fail compilation.
        Kite::RetargetJointMapping optMissing;
        optMissing.MappingId = Kite::GenerateAnimationId();
        optMissing.SourceBoneName = "MissingTail";
        optMissing.TargetBoneName = "WingL";
        optMissing.ChainRole = Kite::RetargetChainRole::Auxiliary;
        optMissing.Required = false;
        prof.JointMappings.push_back(optMissing);

        Kite::AnimationClipDefinition srcClipDef;
        srcClipDef.SchemaVersion = 1u;
        srcClipDef.Id = Kite::GenerateAnimationId();
        srcClipDef.Name = "SrcWalk";
        srcClipDef.CompatibilitySignature = srcDef.CompatibilitySignature;
        srcClipDef.Duration = 1.0f;
        srcClipDef.FrameRate = 30.0f;
        for (int bIdx : { 1, 2, 6, 7 }) {
            Kite::AnimationChannel ch;
            ch.BoneName = srcDef.Bones[static_cast<size_t>(bIdx)].Name;
            ch.BoneIndex = bIdx;
            for (int f = 0; f <= 30; ++f) {
                const float t = static_cast<float>(f) / 30.0f;
                if (bIdx == 1) {
                    ch.Positions.push_back({ t, glm::vec3(0.0f, 0.9f, 0.5f * t) });
                }
                const float ang = 0.5f * std::sin(t * 3.14159f) + 0.1f * static_cast<float>(bIdx);
                ch.Rotations.push_back({ t, glm::normalize(glm::angleAxis(ang, glm::vec3(1.0f, 0.2f, 0.0f))) });
            }
            srcClipDef.Channels.push_back(std::move(ch));
        }

        const auto bakeRes = Kite::AnimationRetargeter::BakeClip(srcClipDef, srcDef, tgtDef, prof);
        ok &= Check(bakeRes.Success, "Offline BakeClip reference succeeds on heterogeneous rig");

        std::string rtDiag;
        std::vector<std::string> rtWarns;
        const auto rtTable = Kite::RuntimeRetargetTable::Compile(prof, srcRig, tgtRig, &rtDiag, &rtWarns);
        ok &= Check(rtTable != nullptr && !rtTable->HasMissingCoreChainWarning(),
                    ("RuntimeRetargetTable::Compile succeeds cleanly: " + rtDiag).c_str());
        if (!rtTable) return false;
        ok &= Check(std::abs(rtTable->GetEffectiveRootTranslationScale() - 1.4f) < 0.02f,
                    "Proportional root translation scale computes ~1.4x ratio");

        const auto srcClip = BuildRuntimeClip(srcClipDef, *srcRig);
        Kite::AnimatorControllerDefinition ctrlDef;
        ctrlDef.SchemaVersion = 1u;
        ctrlDef.Id = Kite::GenerateAnimationId();
        ctrlDef.Name = "RuntimeRetargetCtrl";
        ctrlDef.CompatibilitySignature = tgtDef.CompatibilitySignature;
        Kite::PoseGraphNodeDefinition pgNode;
        pgNode.Id = Kite::GenerateAnimationId();
        pgNode.Name = "HeroRetarget";
        pgNode.NodeType = "RuntimeRetarget";
        pgNode.TargetRef = "retarget://hero_to_giant";
        ctrlDef.PoseGraphNodes.push_back(pgNode);

        Kite::ControllerCompileExtras extras;
        extras.RuntimeRetargetTables[pgNode.TargetRef] = rtTable;
        extras.RetargetSourceClips[pgNode.TargetRef] = srcClip;

        std::unordered_map<std::string, std::shared_ptr<const Kite::AnimationClip>> emptyClips;
        auto prog = Kite::CompiledControllerProgram::Compile(ctrlDef, tgtRig, emptyClips, &rtDiag, &extras);
        ok &= Check(prog != nullptr, ("Compile RuntimeRetarget controller succeeds: " + rtDiag).c_str());
        if (!prog) return false;

        Kite::AnimatorInstanceState inst;
        inst.Initialize(prog);
        inst.StepFixed(0.5f);

        const auto bakedRt = BuildRuntimeClip(bakeRes.TargetClip, *tgtRig);
        Kite::AnimationPose refPose(tgtRig->GetBoneCount());
        bakedRt->SamplePose(0.5f, *tgtRig, refPose, true);

        const auto& outPose = inst.GetCurrentPose();
        ok &= Check(outPose.GetBoneCount() == 14u, "Target pose preserves all 14 bones");
        float maxRotErr = 0.0f;
        for (size_t b = 1; b <= 9; ++b) {
            const float dotQ = std::abs(glm::dot(glm::normalize(outPose.Transforms[b].Rotation),
                                                 glm::normalize(refPose.Transforms[b].Rotation)));
            const float err = 1.0f - std::min(1.0f, dotQ);
            maxRotErr = std::max(maxRotErr, err);
        }
        ok &= Check(maxRotErr < 1e-3f, "RuntimeRetarget mapped rotations match baked retarget reference");

        const float rootZDelta = outPose.Transforms[1].Translation.z - 1.26f * 0.0f;
        const float bakedZ = refPose.Transforms[1].Translation.z;
        ok &= Check(std::abs(rootZDelta - bakedZ) < 1e-3f && bakedZ > 0.30f,
                    "Proportional root translation matches baked height-scaled Z displacement");

        for (size_t aux = 10; aux <= 13; ++aux) {
            const auto& xf = outPose.Transforms[aux];
            const float posErr = glm::length(xf.Translation - tgtDef.Bones[aux].BindTranslation);
            const float rotDot = std::abs(glm::dot(glm::normalize(xf.Rotation), tgtDef.Bones[aux].BindRotation));
            ok &= Check(posErr < 1e-6f && (1.0f - rotDot) < 1e-6f,
                        "Unmapped auxiliary wing/finger bones retain exact target bind TRS");
        }

        // Verify steady-state scratch evaluation performs zero capacity growth over 100 steps.
        Kite::PoseEvalScratch scratch;
        inst.UpdateAndPrune(1.0f / 60.0f, scratch, 0);
        inst.ExecuteActiveOps(scratch, 0);
        const size_t capSrcGlob = scratch.RetargetScratch.SrcGlobalRot.capacity();
        const size_t capTgtGlob = scratch.RetargetScratch.TgtGlobalRot.capacity();
        for (int i = 0; i < 100; ++i) {
            inst.UpdateAndPrune(1.0f / 60.0f, scratch, 0);
            inst.ExecuteActiveOps(scratch, 0);
        }
        ok &= Check(scratch.RetargetScratch.SrcGlobalRot.capacity() == capSrcGlob &&
                    scratch.RetargetScratch.TgtGlobalRot.capacity() == capTgtGlob,
                    "Steady-state RuntimeRetarget evaluation performs zero scratch reallocations");

        // Verify InPlace strips horizontal XZ translation delta.
        prof.RootTranslationPolicy = Kite::RetargetRootTranslationPolicy::InPlace;
        const auto inPlaceTable = Kite::RuntimeRetargetTable::Compile(prof, srcRig, tgtRig);
        Kite::AnimationPose inPlacePose(tgtRig->GetBoneCount());
        Kite::RuntimeRetargetScratch rtScratch;
        ok &= Check(inPlaceTable && inPlaceTable->EvaluateFromClip(*srcClip, 0.5f, true, inPlacePose, rtScratch),
                    "InPlace RuntimeRetarget evaluates cleanly");
        ok &= Check(std::abs(inPlacePose.Transforms[1].Translation.z) < 1e-5f,
                    "InPlace RuntimeRetarget zeroes horizontal Z root displacement");

        return ok;
    }

    bool TestPoseSearchAndMotionMatch() {
        std::cout << "[M38-D2.2] Running TestPoseSearchAndMotionMatch...\n";
        bool ok = true;
        ScopedTempDir tmp("PoseSearch");
        const auto assetsDir = tmp.Root / "assets";
        std::filesystem::create_directories(assetsDir);

        const auto rigDef = MakeSkeletonDef("MMHumanoid", {
            MakeBone("Root", -1, glm::vec3(0.0f, 0.0f, 0.0f)),
            MakeBone("Hips", 0, glm::vec3(0.0f, 0.95f, 0.0f)),
            MakeBone("Spine", 1, glm::vec3(0.0f, 0.3f, 0.0f)),
            MakeBone("LeftFoot", 1, glm::vec3(-0.12f, -0.90f, 0.0f)),
            MakeBone("RightFoot", 1, glm::vec3(0.12f, -0.90f, 0.0f))
        });
        auto rig = Kite::BuildAnimationSkeleton(rigDef);
        ok &= Check(rig != nullptr, "Build Motion Matching test skeleton");

        const auto clipIdleDef = MakeLocomotionClipDef("Idle", rigDef, glm::vec3(0.0f), 0.0f, 0.5f, 2.0f, 30.0f);
        const auto clipWalkDef = MakeLocomotionClipDef("WalkFwd", rigDef, glm::vec3(0.0f, 0.0f, 2.5f), 0.0f, 1.5f, 3.0f, 30.0f);
        const auto clipStrafeDef = MakeLocomotionClipDef("StrafeLeft", rigDef, glm::vec3(-2.5f, 0.0f, 0.0f), 0.0f, 1.5f, 3.0f, 30.0f);
        const auto clipTurnDef = MakeLocomotionClipDef("TurnRight", rigDef, glm::vec3(0.6f, 0.0f, 1.2f), 1.4f, 1.2f, 3.0f, 30.0f);

        ok &= Check(Kite::AnimationAssetCodec::SaveSkeleton((assetsDir / "Rig.kiteasset").string(), rigDef), "Save Rig.kiteasset");
        ok &= Check(Kite::AnimationAssetCodec::SaveAnimationClip((assetsDir / "Idle.kiteasset").string(), clipIdleDef), "Save Idle.kiteasset");
        ok &= Check(Kite::AnimationAssetCodec::SaveAnimationClip((assetsDir / "WalkFwd.kiteasset").string(), clipWalkDef), "Save WalkFwd.kiteasset");
        ok &= Check(Kite::AnimationAssetCodec::SaveAnimationClip((assetsDir / "StrafeLeft.kiteasset").string(), clipStrafeDef), "Save StrafeLeft.kiteasset");
        ok &= Check(Kite::AnimationAssetCodec::SaveAnimationClip((assetsDir / "TurnRight.kiteasset").string(), clipTurnDef), "Save TurnRight.kiteasset");

        Kite::PoseSearchDatabaseDefinition dbDef;
        dbDef.Id = Kite::GenerateAnimationId();
        dbDef.Name = "LocomotionDB";
        dbDef.SkeletonRef = "Rig.kiteasset";
        dbDef.CompatibilitySignature = rigDef.CompatibilitySignature;
        dbDef.SampleRate = 30.0f;
        dbDef.ClipRefs = { "Idle.kiteasset", "WalkFwd.kiteasset", "StrafeLeft.kiteasset", "TurnRight.kiteasset" };
        dbDef.ContinuingPoseBias = -0.10f;
        dbDef.InertializeDuration = 0.25f;
        ok &= Check(Kite::AnimationAssetCodec::SavePoseSearchDatabase((assetsDir / "LocoDB.kiteasset").string(), dbDef),
                    "Save LocoDB.kiteasset");

        Kite::AnimatorControllerDefinition ctrlDef;
        ctrlDef.SchemaVersion = 1u;
        ctrlDef.Id = Kite::GenerateAnimationId();
        ctrlDef.Name = "MMController";
        ctrlDef.SkeletonRef = "Rig.kiteasset";
        ctrlDef.CompatibilitySignature = rigDef.CompatibilitySignature;
        Kite::StateDefinition mmState;
        mmState.Id = Kite::GenerateAnimationId();
        mmState.Name = "LocomotionMM";
        mmState.NodeType = Kite::AnimationNodeType::MotionMatching;
        mmState.MotionAssetRef = "LocoDB.kiteasset";
        Kite::BlendClipDefinition fbPt;
        fbPt.Value = 0.0f;
        fbPt.ClipRef = "Idle.kiteasset";
        mmState.BlendPoints.push_back(fbPt);
        ctrlDef.States.push_back(mmState);
        ctrlDef.EntryStateId = mmState.Id;
        ok &= Check(Kite::AnimationAssetCodec::SaveAnimatorController((assetsDir / "MMCtrl.kiteasset").string(), ctrlDef),
                    "Save MMCtrl.kiteasset");

        const std::string sceneText =
            "Scene: MMScene\n"
            "Entities:\n"
            "  - Entity: 100\n"
            "    TagComponent:\n"
            "      Tag: Runner\n"
            "    TransformComponent:\n"
            "      Translation: [0, 0, 0]\n"
            "      Rotation: [1, 0, 0, 0]\n"
            "      Scale: [1, 1, 1]\n"
            "    AnimatorComponent:\n"
            "      ControllerPath: MMCtrl.kiteasset\n";
        {
            std::ofstream ofs(assetsDir / "Start.kitescene");
            ofs << sceneText;
        }
        const auto projPath = tmp.Root / "Project.kiteproj";
        ok &= Check(WriteProjectYamlFile(projPath, "MMTest", "Start.kitescene", "assets"),
                    "Serialize MMTest Project.kiteproj");

        // Verify PoseSearchCooker KTDC POSE directly + RAII telemetry symmetry.
        Kite::MemoryTelemetryRegistry::Get().ResetForTests();
        {
            std::vector<uint8_t> ktdcBytes;
            std::string cookErr;
            const auto pk = Kite::PoseSearchCooker::ComputePoseSearchProductKey(1u, "locodb.kiteasset", {}, {});
            ok &= Check(Kite::PoseSearchCooker::CookPoseSearchDatabaseBinary(assetsDir / "LocoDB.kiteasset", pk, ktdcBytes, cookErr),
                        ("PoseSearchCooker::CookPoseSearchDatabaseBinary succeeds: " + cookErr).c_str());

            std::shared_ptr<Kite::PoseSearchDatabase> loadedDb;
            ok &= Check(Kite::PoseSearchDatabase::DeserializeFromKTDC(ktdcBytes, loadedDb, &cookErr) && loadedDb != nullptr,
                        ("PoseSearchDatabase::DeserializeFromKTDC succeeds: " + cookErr).c_str());
            ok &= Check(loadedDb && loadedDb->GetEntryCount() >= 300u,
                        "Cooked KTDC POSE DB preserves >= 300 indexed poses");
            const auto statsAlive = Kite::MemoryTelemetryRegistry::Get().GetDomainStats(Kite::MemoryDomain::PoseSearchDatabase);
            ok &= Check(statsAlive.CurrentBytes > 0, "MemoryDomain::PoseSearchDatabase tracks active bytes while alive");
        }
        const auto statsFreed = Kite::MemoryTelemetryRegistry::Get().GetDomainStats(Kite::MemoryDomain::PoseSearchDatabase);
        ok &= Check(statsFreed.CurrentBytes == 0, "MemoryDomain::PoseSearchDatabase RAII frees all tracked bytes on destroy");

        // Package via ProjectCooker and verify Strict VFS loading.
        Kite::CookSettings cs{};
        cs.ProjectPath = projPath;
        cs.AssetDirectory = assetsDir;
        cs.OutputDirectory = tmp.Root / "export";
        cs.CopyExecutables = false;
        cs.IncludeShaders = false;
        cs.PrewarmShaders = false;
        cs.CookPhysicsShapes = false;
        cs.CookNavMeshes = false;
        cs.CookTextures = false;
        cs.RunAssetLintPreflight = true;
        cs.VerifyStagedPackageIntegrity = true;
        cs.VerifyStagedRuntimeContent = false;
        cs.ValidatePluginDocument = [](const std::filesystem::path&, std::string&) { return true; };
        const Kite::CookResult cookRes = Kite::ProjectCooker::CookProject(cs);
        ok &= Check(cookRes.Success, ("ProjectCooker cooks PoseSearchDatabase scene: " + cookRes.ErrorMessage).c_str());

        if (cookRes.Success) {
            Kite::AnimationResourceCache::Get().Clear();
            const bool mounted = Kite::FileSystem::MountPackage(cookRes.PackagePath);
            ok &= Check(mounted, "Mount cooked KTPK package for Strict VFS test");
            if (mounted) {
                Kite::FileSystem::SetStrictPackageMode(true);
                std::string loadDiag;
                const auto vfsDb = Kite::LoadPoseSearchDatabaseResource("LocoDB.kiteasset", rig, {}, &loadDiag);
                ok &= Check(vfsDb != nullptr && !vfsDb->IsEmpty(),
                            ("Strict VFS loads cooked KTDC POSE database: " + loadDiag).c_str());
                if (vfsDb) {
                    // Verify KD-tree matches QueryLinear on 20 diverse queries.
                    bool exactParity = true;
                    for (int qIdx = 0; qIdx < 20; ++qIdx) {
                        const float ang = static_cast<float>(qIdx) * 0.31f;
                        const float spd = 0.5f + 0.15f * static_cast<float>(qIdx % 5);
                        const glm::vec2 dir(std::sin(ang), std::cos(ang));
                        Kite::PoseSearchQuery q{};
                        for (size_t h = 0; h < 3; ++h) {
                            q.TrajectoryPosXZ[h] = dir * (spd * Kite::kPoseTrajectoryHorizons[h]);
                            q.TrajectoryFacingXZ[h] = dir;
                        }
                        q.PelvisVel = glm::vec3(dir.x, 0.0f, dir.y) * spd;
                        q.UsePoseFeatures = (qIdx % 2 == 0);
                        const auto kdRes = vfsDb->Query(q, 1u, 0.4f);
                        const auto linRes = vfsDb->QueryLinear(q, 1u, 0.4f);
                        if (!kdRes.Valid || !linRes.Valid || std::abs(kdRes.Cost - linRes.Cost) > 1e-4f) {
                            exactParity = false;
                            break;
                        }
                    }
                    ok &= Check(exactParity, "KD-tree Query() matches brute-force QueryLinear() exactly across 20 queries");
                }
                Kite::FileSystem::SetStrictPackageMode(false);
                Kite::FileSystem::UnmountPackage();
            }
        }

        // Drive MotionMatch PoseVM opcode & verify Inertialization blend on sudden direction reversal.
        const auto cIdle = BuildRuntimeClip(clipIdleDef, *rig);
        const auto cWalk = BuildRuntimeClip(clipWalkDef, *rig);
        const auto cStrafe = BuildRuntimeClip(clipStrafeDef, *rig);
        const auto cTurn = BuildRuntimeClip(clipTurnDef, *rig);
        std::shared_ptr<Kite::PoseSearchDatabase> directDb;
        std::string buildErr;
        ok &= Check(Kite::PoseSearchDatabase::BuildFromClips(dbDef, *rig, { cIdle, cWalk, cStrafe, cTurn }, directDb, &buildErr),
                    ("Build in-memory PoseSearchDatabase succeeds: " + buildErr).c_str());

        std::unordered_map<std::string, std::shared_ptr<const Kite::AnimationClip>> clipMap{
            { "Idle.kiteasset", cIdle },
            { "WalkFwd.kiteasset", cWalk },
            { "StrafeLeft.kiteasset", cStrafe },
            { "TurnRight.kiteasset", cTurn }
        };
        Kite::ControllerCompileExtras mmExtras;
        mmExtras.PoseSearchDatabases["LocoDB.kiteasset"] = directDb;
        auto mmProg = Kite::CompiledControllerProgram::Compile(ctrlDef, rig, clipMap, &buildErr, &mmExtras);
        ok &= Check(mmProg != nullptr, ("Compile MotionMatch Controller program: " + buildErr).c_str());
        if (mmProg) {
            Kite::AnimatorInstanceState inst;
            inst.Initialize(mmProg);

            Kite::PoseSearchQuery qFwd{};
            for (size_t h = 0; h < 3; ++h) {
                qFwd.TrajectoryPosXZ[h] = glm::vec2(0.0f, 2.5f * Kite::kPoseTrajectoryHorizons[h]);
                qFwd.TrajectoryFacingXZ[h] = glm::vec2(0.0f, 1.0f);
            }
            qFwd.PelvisVel = glm::vec3(0.0f, 0.0f, 2.5f);
            qFwd.UsePoseFeatures = false;
            inst.SetMotionMatchQuery(qFwd);
            inst.StepFixed(0.06f);
            ok &= Check(inst.GetMotionMatchActiveClipIndex() == 1, "Forward trajectory query selects WalkFwd (clip index 1)");

            inst.StepFixed(0.06f);
            Kite::PoseSearchQuery qLeft{};
            for (size_t h = 0; h < 3; ++h) {
                qLeft.TrajectoryPosXZ[h] = glm::vec2(-2.5f * Kite::kPoseTrajectoryHorizons[h], 0.0f);
                qLeft.TrajectoryFacingXZ[h] = glm::vec2(-1.0f, 0.0f);
            }
            qLeft.PelvisVel = glm::vec3(-2.5f, 0.0f, 0.0f);
            qLeft.UsePoseFeatures = false;
            inst.SetMotionMatchQuery(qLeft);
            inst.StepFixed(0.06f);
            ok &= Check(inst.GetMotionMatchActiveClipIndex() == 2, "StrafeLeft trajectory query switches to StrafeLeft (clip index 2)");
            ok &= Check(inst.GetMotionMatchJumpCount() >= 1 && inst.IsInertializing(),
                        "MotionMatch clip jump activates PoseInertializer automatically");

            // Empty database & NaN query fallback safety check.
            Kite::AnimatorControllerDefinition emptyCtrl = ctrlDef;
            emptyCtrl.States[0].MotionAssetRef = "EmptyOrMissingDB.kiteasset";
            Kite::ControllerCompileExtras emptyExtras;
            auto fbProg = Kite::CompiledControllerProgram::Compile(emptyCtrl, rig, clipMap, &buildErr, &emptyExtras);
            ok &= Check(fbProg != nullptr, "MotionMatching controller compiles cleanly with missing DB when fallback clip present");
            if (fbProg) {
                Kite::AnimatorInstanceState fbInst;
                fbInst.Initialize(fbProg);
                Kite::PoseSearchQuery nanQ{};
                nanQ.PelvisVel.x = std::numeric_limits<float>::quiet_NaN();
                fbInst.SetMotionMatchQuery(nanQ);
                fbInst.StepFixed(1.0f / 60.0f);
                const auto& xf0 = fbInst.GetCurrentPose().Transforms[1];
                ok &= Check(std::isfinite(xf0.Translation.x) && std::isfinite(xf0.Rotation.w),
                            "Empty DB and NaN query fall back cleanly without NaNs");
            }
        }

        // Benchmark KD-tree query speed on a 4,500-pose database (< 0.1 ms / actor).
        Kite::PoseSearchDatabaseDefinition bigDef = dbDef;
        bigDef.SampleRate = 120.0f; // 4 clips * (2+3+3+3=11s) * 120Hz = 1,320 -> make duration 10s * 4 * 120 = 4,800 poses!
        const auto cBig0 = BuildRuntimeClip(MakeLocomotionClipDef("Big0", rigDef, glm::vec3(0.0f), 0.0f, 0.5f, 10.0f, 120.0f), *rig);
        const auto cBig1 = BuildRuntimeClip(MakeLocomotionClipDef("Big1", rigDef, glm::vec3(0.0f, 0.0f, 2.5f), 0.0f, 1.5f, 10.0f, 120.0f), *rig);
        const auto cBig2 = BuildRuntimeClip(MakeLocomotionClipDef("Big2", rigDef, glm::vec3(-2.5f, 0.0f, 0.0f), 0.0f, 1.5f, 10.0f, 120.0f), *rig);
        const auto cBig3 = BuildRuntimeClip(MakeLocomotionClipDef("Big3", rigDef, glm::vec3(2.5f, 0.0f, 0.0f), 1.0f, 1.5f, 10.0f, 120.0f), *rig);
        std::shared_ptr<Kite::PoseSearchDatabase> bigDb;
        ok &= Check(Kite::PoseSearchDatabase::BuildFromClips(bigDef, *rig, { cBig0, cBig1, cBig2, cBig3 }, bigDb) &&
                    bigDb->GetEntryCount() >= 4000u,
                    "Build 4,800-pose stress PoseSearchDatabase");
        if (bigDb) {
            Kite::PoseSearchQuery qBench{};
            qBench.TrajectoryPosXZ[0] = { 0.0f, 0.75f };
            qBench.TrajectoryPosXZ[1] = { 0.0f, 1.50f };
            qBench.TrajectoryPosXZ[2] = { 0.0f, 2.50f };
            qBench.PelvisVel = { 0.0f, 0.0f, 2.5f };

            constexpr int kQueryIters = 1000;
            uint32_t sink = 0;
            const auto t0 = std::chrono::high_resolution_clock::now();
            for (int i = 0; i < kQueryIters; ++i) {
                qBench.TrajectoryPosXZ[2].x = 0.001f * static_cast<float>(i % 50);
                const auto r = bigDb->Query(qBench, 1u, 0.25f);
                sink += r.ClipIndex;
            }
            const auto t1 = std::chrono::high_resolution_clock::now();
            (void)sink;
            const double usPerQuery = std::chrono::duration<double, std::micro>(t1 - t0).count() / static_cast<double>(kQueryIters);
            std::cout << "[M38 Benchmark] 4,800-pose KD-tree avg query latency = " << usPerQuery << " us (< 100 us budget)\n";
#ifdef NDEBUG
            ok &= Check(usPerQuery < 100.0, "Release KD-tree query time is < 0.1 ms per actor");
#else
            ok &= Check(usPerQuery < 1000.0, "Debug KD-tree query time completes within bounded Debug threshold");
#endif
        }

        return ok;
    }

    bool TestAssetLinterA001ToA004() {
        std::cout << "[M38-D2.2] Running TestAssetLinterA001ToA004...\n";
        bool ok = true;
        ScopedTempDir tmp("LintA001_A004");
        const auto assetsDir = tmp.Root / "assets";
        std::filesystem::create_directories(assetsDir);

        const auto rigDef = MakeSkeletonDef("LintRig", {
            MakeBone("Hips", -1, glm::vec3(0.0f, 1.0f, 0.0f)),
            MakeBone("Spine", 0, glm::vec3(0.0f, 0.3f, 0.0f)),
            MakeBone("Head", 1, glm::vec3(0.0f, 0.3f, 0.0f)),
            MakeBone("LeftFoot", 0, glm::vec3(-0.12f, -0.9f, 0.0f)),
            MakeBone("RightFoot", 0, glm::vec3(0.12f, -0.9f, 0.0f))
        });
        const auto rig = Kite::BuildAnimationSkeleton(rigDef);
        ok &= Check(Kite::AnimationAssetCodec::SaveSkeleton((assetsDir / "Rig.kiteasset").string(), rigDef), "Save LintRig");

        // Valid .skelgeom with valid MRPH
        Kite::SkeletalMeshData geomData;
        geomData.Vertices.resize(3);
        geomData.Vertices[0].Position = { 0, 0, 0 };
        geomData.Vertices[1].Position = { 1, 0, 0 };
        geomData.Vertices[2].Position = { 0, 1, 0 };
        for (auto& v : geomData.Vertices) {
            v.JointIndices[0] = 0u;
            v.JointWeights[0] = 255u;
        }
        geomData.Indices = { 0u, 1u, 2u };
        geomData.SkeletonRef = std::const_pointer_cast<Kite::Skeleton>(rig);
        Kite::SkeletalMorphTargetInput morphIn;
        morphIn.Name = "Smile";
        morphIn.Deltas.push_back({ 0u, glm::vec3(0.0f, 0.05f, 0.0f) });
        Kite::SkeletalMorphTargetData morphData;
        Kite::SkeletalMorphTargetData::BuildFromSparseInput(3u, std::span<const Kite::SkeletalMorphTargetInput>(&morphIn, 1), geomData.Vertices, morphData);
        geomData.MorphData = std::make_shared<Kite::SkeletalMorphTargetData>(morphData);

        std::vector<uint8_t> geomBytes;
        ok &= Check(Kite::AnimationAssetCodec::EncodeGeometryWithLODs(
                        geomData, rigDef.CompatibilitySignature, {}, Kite::SkeletalMeshLODProfile{}, false,
                        geomBytes, nullptr, nullptr, false, nullptr),
                    "Encode valid .skelgeom+MRPH");
        {
            std::ofstream ofs(assetsDir / "Hero.skelgeom", std::ios::binary);
            ofs.write(reinterpret_cast<const char*>(geomBytes.data()), static_cast<std::streamsize>(geomBytes.size()));
        }

        Kite::SkeletalMeshDefinition skmDef;
        skmDef.SchemaVersion = 1u;
        skmDef.Id = Kite::GenerateAnimationId();
        skmDef.Name = "HeroMesh";
        skmDef.SkeletonRef = "Rig.kiteasset";
        skmDef.GeometryRef = "Hero.skelgeom";
        ok &= Check(Kite::AnimationAssetCodec::SaveSkeletalMesh((assetsDir / "Hero.kiteasset").string(), skmDef), "Save Hero.kiteasset");

        const auto idleDef = MakeLocomotionClipDef("Idle", rigDef, glm::vec3(0.0f), 0.0f, 0.5f, 1.0f, 30.0f);
        ok &= Check(Kite::AnimationAssetCodec::SaveAnimationClip((assetsDir / "Idle.kiteasset").string(), idleDef), "Save Idle clip");

        Kite::PoseSearchDatabaseDefinition psDef;
        psDef.Id = Kite::GenerateAnimationId();
        psDef.Name = "ValidPSDB";
        psDef.SkeletonRef = "Rig.kiteasset";
        psDef.CompatibilitySignature = rigDef.CompatibilitySignature;
        psDef.PelvisBoneName = "Hips";
        psDef.LeftFootBoneName = "";
        psDef.RightFootBoneName = "";
        psDef.ClipRefs = { "Idle.kiteasset" };
        ok &= Check(Kite::AnimationAssetCodec::SavePoseSearchDatabase((assetsDir / "ValidDB.kiteasset").string(), psDef), "Save ValidDB");

        Kite::AnimationRetargetProfileDefinition rtProf;
        rtProf.Id = Kite::GenerateAnimationId();
        rtProf.Name = "ValidRT";
        rtProf.SourceSkeletonRef = "Rig.kiteasset";
        rtProf.TargetSkeletonRef = "Rig.kiteasset";
        rtProf.AllowRuntimeRetarget = true;
        rtProf.JointMappings.push_back({ Kite::GenerateAnimationId(), "Hips", {}, "Hips", {}, Kite::RetargetChainRole::Root, true });
        rtProf.JointMappings.push_back({ Kite::GenerateAnimationId(), "Spine", {}, "Spine", {}, Kite::RetargetChainRole::Spine, true });
        ok &= Check(Kite::AnimationAssetCodec::SaveRetargetProfile((assetsDir / "ValidRT.kiteasset").string(), rtProf), "Save ValidRT");

        const auto writeScene = [&](const std::string& extraSections) {
            std::ofstream ofs(assetsDir / "Start.kitescene");
            ofs << "Scene: LintScene\nEntities:\n"
                << "  - Entity: 10\n"
                << "    TagComponent:\n      Tag: Hero\n"
                << "    TransformComponent:\n      Translation: [0, 0, 0]\n      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
                << "    SkeletalMeshComponent:\n      AssetPath: Hero.kiteasset\n"
                << extraSections;
        };

        const auto projPath = tmp.Root / "Project.kiteproj";
        ok &= Check(WriteProjectYamlFile(projPath, "LintProj", "Start.kitescene", "assets",
                                         { "ValidDB.kiteasset", "ValidRT.kiteasset" }),
                    "Serialize LintProj Project.kiteproj");

        auto hasDiag = [](const Kite::AssetLintReport& r, Kite::CookGraphDiagnosticSeverity sev, const char* code) {
            for (const auto& d : r.Diagnostics) {
                if (d.Severity == sev && d.Code == code) return true;
            }
            return false;
        };

        // Clean baseline
        writeScene("    LookAtIKComponent:\n      Enabled: true\n      BoneCount: 1\n      Bones[0].BoneName: Head\n");
        {
            const auto cleanRep = Kite::AssetLinter::LintProject(projPath);
            if (!cleanRep.Passed()) {
                for (const auto& d : cleanRep.Diagnostics) {
                    std::cerr << "  [cleanRep diag] sev=" << static_cast<int>(d.Severity)
                              << " code=" << d.Code << " file=" << d.SourcePath
                              << " node=" << d.FieldOrNode << " msg=" << d.Message << "\n";
                }
            }
            ok &= Check(cleanRep.Passed(), "Clean M38 project passes AssetLinter");
            ok &= Check(!hasDiag(cleanRep, Kite::CookGraphDiagnosticSeverity::Error, "A001") &&
                        !hasDiag(cleanRep, Kite::CookGraphDiagnosticSeverity::Error, "A002") &&
                        !hasDiag(cleanRep, Kite::CookGraphDiagnosticSeverity::Error, "A003") &&
                        !hasDiag(cleanRep, Kite::CookGraphDiagnosticSeverity::Warning, "A004"),
                        "Clean M38 project emits 0 A001-A004 diagnostics");
        }

        // A002 Error (unknown LookAt bone + duplicate Spring joint) + A004 Warning (>32 active morphs + DQS non-uniform)
        std::ostringstream morphExtra;
        morphExtra << "      SkinningMode: DualQuaternion\n";
        for (int i = 0; i < 36; ++i) {
            morphExtra << "      MorphWeightOverride: Target_" << i << " 0.5\n";
        }
        morphExtra << "    LookAtIKComponent:\n      Enabled: true\n      BoneCount: 1\n      Bones[0].BoneName: MissingHead\n"
                   << "    SpringBoneComponent:\n      Enabled: true\n      JointCount: 2\n"
                   << "      Joints[0].BoneName: Spine\n      Joints[1].BoneName: Spine\n";
        writeScene(morphExtra.str());

        // Non-uniform bind scale triggers DQS warning too.
        auto nuRigDef = MakeSkeletonDef("NURig", {
            MakeBone("Hips", -1, glm::vec3(0, 1, 0), glm::quat(1, 0, 0, 0), glm::vec3(1.0f, 1.5f, 1.0f)),
            MakeBone("Spine", 0, glm::vec3(0, 0.3f, 0)),
            MakeBone("Head", 1, glm::vec3(0, 0.3f, 0)),
            MakeBone("LeftFoot", 0, glm::vec3(-0.12f, -0.9f, 0.0f)),
            MakeBone("RightFoot", 0, glm::vec3(0.12f, -0.9f, 0.0f))
        });
        Kite::AnimationAssetCodec::SaveSkeleton((assetsDir / "Rig.kiteasset").string(), nuRigDef);
        {
            const auto rep2 = Kite::AssetLinter::LintProject(projPath);
            ok &= Check(hasDiag(rep2, Kite::CookGraphDiagnosticSeverity::Error, "A002"), "Invalid LookAt / cyclic Spring emits Error A002");
            ok &= Check(hasDiag(rep2, Kite::CookGraphDiagnosticSeverity::Warning, "A004"), ">32 morph overrides + DQS non-uniform emits Warning A004");
        }

        // A003 Error: PoseSearchDatabase referencing missing clip + bad signature
        Kite::AnimationAssetCodec::SaveSkeleton((assetsDir / "Rig.kiteasset").string(), rigDef);
        psDef.ClipRefs = { "MissingClip.kiteasset" };
        Kite::AnimationAssetCodec::SavePoseSearchDatabase((assetsDir / "ValidDB.kiteasset").string(), psDef);
        writeScene("");
        {
            const auto rep3 = Kite::AssetLinter::LintProject(projPath);
            ok &= Check(hasDiag(rep3, Kite::CookGraphDiagnosticSeverity::Error, "A003"), "PoseSearchDatabase missing clip emits Error A003");
        }

        // A001 Error: Corrupt MRPH payload in Hero.skelgeom
        psDef.ClipRefs = { "Idle.kiteasset" };
        Kite::AnimationAssetCodec::SavePoseSearchDatabase((assetsDir / "ValidDB.kiteasset").string(), psDef);
        {
            Kite::SectionedBinaryReader reader;
            reader.Parse(geomBytes, "SKLG");
            std::vector<Kite::SectionedBinaryWriter::SectionInput> badSecs;
            for (const auto& s : reader.Sections()) {
                std::span<const uint8_t> sp;
                reader.ReadSection(s.SectionFourCC, s.SectionSchemaVersion, sp);
                Kite::SectionedBinaryWriter::SectionInput si;
                std::memcpy(si.FourCC, s.SectionFourCC, 4u);
                si.SchemaVersion = s.SectionSchemaVersion;
                si.Flags = s.SectionFlags;
                si.Data.assign(sp.begin(), sp.end());
                if (std::memcmp(si.FourCC, "MRPH", 4u) == 0 && !si.Data.empty()) {
                    si.Data.resize(4u); // Truncate MRPH payload to force decode failure -> A001!
                }
                badSecs.push_back(std::move(si));
            }
            std::vector<uint8_t> corruptGeom;
            Kite::SectionedBinaryWriter::Serialize("SKLG", {}, badSecs, corruptGeom);
            std::ofstream ofs(assetsDir / "Hero.skelgeom", std::ios::binary | std::ios::trunc);
            ofs.write(reinterpret_cast<const char*>(corruptGeom.data()), static_cast<std::streamsize>(corruptGeom.size()));
        }
        {
            const auto rep1 = Kite::AssetLinter::LintProject(projPath);
            ok &= Check(hasDiag(rep1, Kite::CookGraphDiagnosticSeverity::Error, "A001"), "Corrupt MRPH section emits Error A001");
        }

        return ok;
    }

    bool TestAnimationStudioM38Tools() {
        std::cout << "[M38-D2.2] Running TestAnimationStudioM38Tools...\n";
        bool ok = true;
#ifdef KITE_TEST_HAS_EDITOR_UI
        ScopedTempDir tmp("StudioM38");
        const auto assetsDir = tmp.Root / "assets";
        std::filesystem::create_directories(assetsDir);

        const auto srcDef = MakeSkeletonDef("SrcStudioRig", {
            MakeBone("Hips", -1, glm::vec3(0, 1.0f, 0)),
            MakeBone("Spine", 0, glm::vec3(0, 0.3f, 0))
        });
        const auto tgtDef = MakeSkeletonDef("TgtStudioRig", {
            MakeBone("Hips", -1, glm::vec3(0, 1.2f, 0)),
            MakeBone("Spine", 0, glm::vec3(0, 0.35f, 0))
        });
        const auto clipDef = MakeLocomotionClipDef("ClipA", srcDef, glm::vec3(0, 0, 1.0f), 0.0f, 1.0f, 1.0f, 30.0f);
        ok &= Check(Kite::AnimationAssetCodec::SaveSkeleton((assetsDir / "SrcRig.kiteasset").string(), srcDef), "Save studio SrcRig");
        ok &= Check(Kite::AnimationAssetCodec::SaveSkeleton((assetsDir / "TgtRig.kiteasset").string(), tgtDef), "Save studio TgtRig");
        ok &= Check(Kite::AnimationAssetCodec::SaveAnimationClip((assetsDir / "ClipA.kiteasset").string(), clipDef), "Save studio ClipA");

        Kite::AnimationStudioPanel panel;
        panel.NewRetargetDocument("LivePreviewProf");
        ok &= Check(panel.SetRetargetSourceSkeleton(assetsDir / "SrcRig.kiteasset"), "Studio SetRetargetSourceSkeleton");
        ok &= Check(panel.SetRetargetTargetSkeleton(assetsDir / "TgtRig.kiteasset"), "Studio SetRetargetTargetSkeleton");
        ok &= Check(panel.SetRetargetSourceClip(assetsDir / "ClipA.kiteasset"), "Studio SetRetargetSourceClip");
        ok &= Check(panel.AutoMapRetargetBones() >= 2u, "Studio AutoMapRetargetBones maps >= 2 core joints");

        panel.SetRetargetLiveRuntimePreview(true);
        std::string evalErr;
        ok &= Check(panel.EvaluateLiveRuntimeRetargetPreview(&evalErr) && panel.GetLastRuntimeRetargetTable() != nullptr,
                    ("Studio EvaluateLiveRuntimeRetargetPreview compiles live table: " + evalErr).c_str());

        panel.SetPreviewMorphWeight("Smile", 0.75f);
        ok &= Check(panel.GetPreviewMorphWeights().contains("Smile") &&
                    std::abs(panel.GetPreviewMorphWeights().at("Smile") - 0.75f) < 1e-4f,
                    "Studio SetPreviewMorphWeight stores override");
        panel.ClearPreviewMorphWeights();
        ok &= Check(panel.GetPreviewMorphWeights().empty(), "Studio ClearPreviewMorphWeights clears overrides");
#endif
        return ok;
    }

    bool TestCrowd500ActorsSanity(int actorCount, int frameCount) {
        std::cout << "[M38-D2.2] Running TestCrowdActorsSanity (" << actorCount << " actors x " << frameCount << " frames)...\n";
        bool ok = true;

        const auto rigDef = MakeSkeletonDef("CrowdRig", {
            MakeBone("Root", -1, glm::vec3(0, 0, 0)),
            MakeBone("Hips", 0, glm::vec3(0, 0.95f, 0)),
            MakeBone("Spine", 1, glm::vec3(0, 0.3f, 0)),
            MakeBone("Head", 2, glm::vec3(0, 0.28f, 0)),
            MakeBone("LeftFoot", 1, glm::vec3(-0.12f, -0.90f, 0)),
            MakeBone("RightFoot", 1, glm::vec3(0.12f, -0.90f, 0)),
            MakeBone("Hair0", 3, glm::vec3(0, 0.1f, -0.1f)),
            MakeBone("Hair1", 6, glm::vec3(0, 0.0f, -0.2f))
        });
        const auto rig = Kite::BuildAnimationSkeleton(rigDef);
        const auto walkClip = BuildRuntimeClip(MakeLocomotionClipDef("Walk", rigDef, glm::vec3(0, 0, 1.5f), 0.0f, 1.5f, 1.0f, 30.0f), *rig);

        Kite::AnimatorControllerDefinition ctrlDef;
        ctrlDef.SchemaVersion = 1u;
        ctrlDef.Id = Kite::GenerateAnimationId();
        ctrlDef.Name = "CrowdCtrl";
        ctrlDef.CompatibilitySignature = rigDef.CompatibilitySignature;
        Kite::StateDefinition st;
        st.Id = Kite::GenerateAnimationId();
        st.Name = "Walk";
        st.NodeType = Kite::AnimationNodeType::Clip;
        st.MotionAssetRef = "walk";
        ctrlDef.States.push_back(st);
        ctrlDef.EntryStateId = st.Id;

        std::unordered_map<std::string, std::shared_ptr<const Kite::AnimationClip>> clips{ { "walk", walkClip } };
        auto prog = Kite::CompiledControllerProgram::Compile(ctrlDef, rig, clips);
        ok &= Check(prog != nullptr, "Compile shared CrowdCtrl CompiledControllerProgram");

        auto baseSm = std::make_shared<Kite::AnimationStateMachine>("CrowdSM");
        baseSm->SetResourceRig(rig);
        baseSm->BindCompiledProgram(prog);

        Kite::Scene scene;
        std::vector<Kite::Entity> entities;
        entities.reserve(static_cast<size_t>(actorCount));

        for (int i = 0; i < actorCount; ++i) {
            auto e = scene.CreateEntity("Actor_" + std::to_string(i));
            auto& tc = e.GetComponent<Kite::TransformComponent>();
            tc.SetTranslationD(glm::dvec3(static_cast<double>(i % 25) * 2.0, 0.0, static_cast<double>(i / 25) * 2.0));

            auto& ac = e.AddComponent<Kite::AnimatorComponent>();
            ac.AnimatorInstance = std::make_shared<Kite::Animator>(rig);
            ac.AnimatorInstance->SetStateMachine(baseSm->Clone());
            ac.Playing = true;

            auto& skm = e.AddComponent<Kite::SkeletalMeshComponent>();
            skm.OverrideMeshSkinningMode = true;
            skm.Skinning = static_cast<Kite::SkinningMode>(i % 3);
            skm.HybridDQSBlendFactor = 0.5f;
            skm.SetMorphWeight("Smile", 0.4f);

            auto& lw = e.AddComponent<Kite::LocomotionWarpingComponent>();
            lw.Enabled = true;
            lw.Config.Enabled = true;
            lw.Config.PelvisBoneName = "Hips";
            lw.Config.SpineRootBoneName = "Spine";
            lw.UseExplicitVelocityOverride = true;
            lw.ExplicitGroundVelocityWorld = glm::vec3(0.0f, 0.0f, 2.0f);

            auto& look = e.AddComponent<Kite::LookAtIKComponent>();
            look.Enabled = true;
            look.Config.Enabled = true;
            look.Config.Bones.push_back({ "Head", 1.0f, 1.0f, 0.6f });
            look.TargetActive = true;
            look.TargetWorldPositionD = glm::dvec3(0.0, 1.6, 5.0);

            auto& spr = e.AddComponent<Kite::SpringBoneComponent>();
            spr.Enabled = true;
            spr.Config.Enabled = true;
            Kite::SpringBoneJointConfig sj;
            sj.BoneName = "Hair0";
            sj.ChildTipBoneName = "Hair1";
            spr.Config.Joints.push_back(sj);

            entities.push_back(e);
        }

        const auto tStart = std::chrono::high_resolution_clock::now();
        for (int f = 0; f < frameCount; ++f) {
            scene.ExecuteAnimationVFXPhase(Kite::Timestep(1.0f / 60.0f), nullptr);
        }
        const auto tEnd = std::chrono::high_resolution_clock::now();
        const double msPerFrame = std::chrono::duration<double, std::milli>(tEnd - tStart).count() /
                                  static_cast<double>(std::max(1, frameCount));
        std::cout << "[M38 Crowd Benchmark] " << actorCount << " actors avg update = " << msPerFrame << " ms/frame\n";

        for (int i = 0; i < actorCount; ++i) {
            const auto& ac = entities[static_cast<size_t>(i)].GetComponent<Kite::AnimatorComponent>();
            const auto& mats = ac.AnimatorInstance->GetSkinningMatrices();
            if (mats.size() != 8u || !std::isfinite(mats[0][3].x) || !std::isfinite(mats[3][3].y)) {
                ok = false;
                break;
            }
        }
        ok &= Check(ok, "All crowd actors produce finite 8-bone skinning palettes");
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    int frames = 30;
    int actors = 500;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            frames = std::max(1, std::atoi(argv[++i]));
        } else if (std::strcmp(argv[i], "--actors") == 0 && i + 1 < argc) {
            actors = std::max(1, std::atoi(argv[++i]));
        }
    }

    const bool initHere = !Kite::JobSystem::IsInitialized();
    if (initHere) Kite::JobSystem::Init();

    bool allPass = true;
    allPass &= TestRuntimeRetargetHeterogeneous();
    allPass &= TestPoseSearchAndMotionMatch();
    allPass &= TestAssetLinterA001ToA004();
    allPass &= TestAnimationStudioM38Tools();
    allPass &= TestCrowd500ActorsSanity(actors, frames);

    if (initHere) Kite::JobSystem::Shutdown();
    if (!allPass) {
        std::cerr << "KiteM38RuntimeRetargetAndMotionMatchTests: FAILED\n";
        return 1;
    }
    std::cout << "KiteM38RuntimeRetargetAndMotionMatchTests: ALL PASS\n";
    return 0;
}
