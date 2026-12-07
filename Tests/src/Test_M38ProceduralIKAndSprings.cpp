#include <Kite/Scene.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/WindComponents.hpp>
#include <Kite/SceneAnimationSystem.hpp>
#include <Kite/Skeleton.hpp>
#include <Kite/AnimationClip.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/AnimationStateMachine.hpp>
#include <Kite/CompiledControllerProgram.hpp>
#include <Kite/Animator.hpp>
#include <Kite/AnimationIK.hpp>
#include <Kite/SpringBoneSolver.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <Kite/PropertyReflection.hpp>
#include <Kite/WindField.hpp>
#include <Kite/JobSystem.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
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

    Kite::Bone MakeBone(const std::string& name, int parentId, const glm::vec3& localPos) {
        Kite::Bone b;
        b.Name = name;
        b.ParentID = parentId;
        b.LocalTransform = glm::translate(glm::mat4(1.0f), localPos);
        b.HasExplicitBindTRS = true;
        b.BindTranslation = localPos;
        b.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        b.BindScale = glm::vec3(1.0f);
        return b;
    }

    void FinalizeRig(Kite::Skeleton& rig) {
        const size_t n = rig.GetBoneCount();
        std::vector<glm::mat4> globals(n, glm::mat4(1.0f));
        for (size_t i = 0; i < n; ++i) {
            const auto* b = rig.GetBone(static_cast<int>(i));
            globals[i] = (b->ParentID >= 0) ? (globals[static_cast<size_t>(b->ParentID)] * b->LocalTransform) : b->LocalTransform;
            if (auto* mut = rig.GetBone(static_cast<int>(i))) {
                mut->InverseBindMatrix = glm::inverse(globals[i]);
            }
        }
        rig.RebuildDerivedData();
    }

    void BuildNeutralPose(const Kite::Skeleton& rig, Kite::AnimationPose& outPose, std::vector<size_t>& outEvalOrder) {
        const size_t n = rig.GetBoneCount();
        outPose.BindSkeleton(rig);
        outPose.Transforms.resize(n);
        outEvalOrder.resize(n);
        for (size_t i = 0; i < n; ++i) {
            const auto* b = rig.GetBone(static_cast<int>(i));
            outPose.Transforms[i].Translation = b->BindTranslation;
            outPose.Transforms[i].Rotation = b->BindRotation;
            outPose.Transforms[i].Scale = b->BindScale;
            outEvalOrder[i] = i;
        }
    }

    std::shared_ptr<Kite::Skeleton> BuildProceduralTestRig() {
        auto rig = std::make_shared<Kite::Skeleton>("M38ProceduralRig");
        const int root = rig->AddBone(MakeBone("Root", -1, glm::vec3(0.0f, 0.0f, 0.0f)));
        const int spine = rig->AddBone(MakeBone("Spine", root, glm::vec3(0.0f, 0.8f, 0.0f)));
        const int neck = rig->AddBone(MakeBone("Neck", spine, glm::vec3(0.0f, 0.4f, 0.0f)));
        const int head = rig->AddBone(MakeBone("Head", neck, glm::vec3(0.0f, 0.25f, 0.0f)));

        const int upperArm = rig->AddBone(MakeBone("UpperArm_R", spine, glm::vec3(0.25f, 0.35f, 0.0f)));
        const int forearm = rig->AddBone(MakeBone("Forearm_R", upperArm, glm::vec3(0.0f, -0.30f, -0.02f)));
        rig->AddBone(MakeBone("Hand_R", forearm, glm::vec3(0.0f, -0.28f, 0.02f)));

        const int tail0 = rig->AddBone(MakeBone("Tail0", root, glm::vec3(0.0f, 0.7f, -0.2f)));
        const int tail1 = rig->AddBone(MakeBone("Tail1", tail0, glm::vec3(0.0f, 0.0f, -0.25f)));
        const int tail2 = rig->AddBone(MakeBone("Tail2", tail1, glm::vec3(0.0f, 0.0f, -0.25f)));
        const int tail3 = rig->AddBone(MakeBone("Tail3", tail2, glm::vec3(0.0f, 0.0f, -0.25f)));
        rig->AddBone(MakeBone("TailTip", tail3, glm::vec3(0.0f, 0.0f, -0.25f)));

        const int hair0 = rig->AddBone(MakeBone("Hair0", head, glm::vec3(0.0f, 0.1f, -0.1f)));
        const int hair1 = rig->AddBone(MakeBone("Hair1", hair0, glm::vec3(0.0f, -0.02f, -0.25f)));
        rig->AddBone(MakeBone("HairTip", hair1, glm::vec3(0.0f, -0.02f, -0.25f)));

        FinalizeRig(*rig);
        return rig;
    }

    std::shared_ptr<Kite::AnimationClip> BuildIdlePoseClip(const Kite::Skeleton& rig) {
        auto clip = std::make_shared<Kite::AnimationClip>("IdleNeutral", 1.0f, 30.0f);
        for (size_t i = 0; i < rig.GetBoneCount(); ++i) {
            const auto* b = rig.GetBone(static_cast<int>(i));
            Kite::AnimationChannel ch;
            ch.BoneName = b->Name;
            ch.PositionsInterpolation = Kite::AnimationInterpolation::Linear;
            ch.RotationsInterpolation = Kite::AnimationInterpolation::Linear;
            ch.ScalesInterpolation = Kite::AnimationInterpolation::Linear;
            ch.Positions = { { 0.0f, b->BindTranslation }, { 1.0f, b->BindTranslation } };
            ch.Rotations = { { 0.0f, b->BindRotation }, { 1.0f, b->BindRotation } };
            ch.Scales = { { 0.0f, b->BindScale }, { 1.0f, b->BindScale } };
            clip->AddChannel(ch);
        }
        return clip;
    }

    std::shared_ptr<Kite::Animator> CreateSingleStateAnimator(const std::shared_ptr<Kite::Skeleton>& rig,
                                                              const std::shared_ptr<Kite::AnimationClip>& clip) {
        Kite::AnimatorControllerDefinition def;
        def.Id = Kite::GenerateAnimationId();
        def.Name = "M38ProceduralCtrl";
        def.CompatibilitySignature = Kite::SkeletonDefinition::ComputeSignature(rig->GetBones());
        Kite::StateDefinition idle;
        idle.Id = Kite::GenerateAnimationId();
        idle.Name = "Idle";
        idle.NodeType = Kite::AnimationNodeType::Clip;
        idle.MotionAssetRef = "clip://idle";
        idle.Loop = true;
        def.EntryStateId = idle.Id;
        def.States.push_back(idle);

        std::unordered_map<std::string, std::shared_ptr<const Kite::AnimationClip>> clips;
        clips["clip://idle"] = clip;

        std::string diag;
        auto program = Kite::CompiledControllerProgram::Compile(def, rig, clips, &diag);
        if (!program) {
            std::cerr << "FAIL: CompiledControllerProgram failed: " << diag << "\n";
            return nullptr;
        }
        auto sm = std::make_shared<Kite::AnimationStateMachine>("M38SM");
        sm->SetResourceRig(rig);
        sm->SetSourceDefinition(def);
        sm->BindCompiledProgram(program);

        auto anim = std::make_shared<Kite::Animator>(rig);
        anim->SetStateMachine(sm);
        return anim;
    }

    bool TestLookAtIK() {
        std::cout << "[Test] Look-At IK convergence, clamp, zero-weight, and LWC 100km parity...\n";
        bool ok = true;
        auto rig = BuildProceduralTestRig();

        Kite::AnimationPose pose;
        std::vector<size_t> evalOrder;
        BuildNeutralPose(*rig, pose, evalOrder);

        Kite::LookAtIKConfig cfg;
        cfg.Enabled = true;
        cfg.LocalForwardAxis = glm::vec3(0.0f, 0.0f, 1.0f);
        cfg.LocalUpAxis = glm::vec3(0.0f, 1.0f, 0.0f);
        cfg.SmoothSpeed = 0.0f;
        cfg.MasterWeight = 1.0f;
        cfg.Bones = {
            { "Spine", 0.35f, 0.9f, 0.7f },
            { "Neck", 0.45f, 0.9f, 0.7f },
            { "Head", 1.0f, 0.9f, 0.7f }
        };

        const glm::vec3 targetLocal(2.0f, 2.1f, 3.0f);
        Kite::LookAtIKRuntimeState state;
        std::string diag;
        ok &= Check(Kite::AnimationIKSolver::SolveLookAtIK(pose, *rig, evalOrder, targetLocal, true, cfg, 1.0f / 60.0f, state, &diag),
                    "SolveLookAtIK converged");

        std::vector<glm::mat4> globals;
        pose.ComputeGlobalMatricesWithOrder(*rig, evalOrder, globals);
        const int headIdx = rig->FindBoneIndex("Head");
        const glm::vec3 headPos(globals[static_cast<size_t>(headIdx)][3]);
        const glm::vec3 headFwd = glm::normalize(glm::mat3(globals[static_cast<size_t>(headIdx)]) * cfg.LocalForwardAxis);
        const glm::vec3 wantDir = glm::normalize(targetLocal - headPos);
        ok &= Check(glm::dot(headFwd, wantDir) > 0.99f, "LookAt head forward aims closely at target");

        // Tight clamp verification when looking behind
        BuildNeutralPose(*rig, pose, evalOrder);
        Kite::LookAtIKConfig tightCfg = cfg;
        tightCfg.Bones = { { "Head", 1.0f, 0.35f, 0.25f } };
        Kite::LookAtIKRuntimeState tightState;
        Kite::AnimationIKSolver::SolveLookAtIK(pose, *rig, evalOrder, glm::vec3(0.0f, 1.45f, -4.0f), true, tightCfg, 1.0f / 60.0f, tightState, &diag);
        pose.ComputeGlobalMatricesWithOrder(*rig, evalOrder, globals);
        const glm::vec3 clampedFwd = glm::normalize(glm::mat3(globals[static_cast<size_t>(headIdx)]) * glm::vec3(0, 0, 1));
        const float fwdAngle = std::acos(std::clamp(clampedFwd.z, -1.0f, 1.0f));
        ok &= Check(std::abs(fwdAngle - 0.35f) < 0.02f, "LookAt yaw clamp strictly enforced");

        // MasterWeight = 0 no-op
        BuildNeutralPose(*rig, pose, evalOrder);
        Kite::LookAtIKConfig zeroCfg = cfg;
        zeroCfg.MasterWeight = 0.0f;
        Kite::AnimationPose neutralPose = pose;
        Kite::AnimationIKSolver::SolveLookAtIK(pose, *rig, evalOrder, targetLocal, true, zeroCfg, 1.0f / 60.0f, tightState, &diag);
        ok &= Check(std::memcmp(pose.Transforms.data(), neutralPose.Transforms.data(),
                                pose.Transforms.size() * sizeof(Kite::BoneTransform)) == 0,
                    "LookAt MasterWeight 0 preserves neutral pose");

        // LWC 100km Scene parity test
        auto clip = BuildIdlePoseClip(*rig);
        auto runSceneLookAt = [&](const glm::dvec3& originD) -> glm::quat {
            Kite::Scene scene;
            auto actor = scene.CreateEntity("LookActor");
            auto& tc = actor.AddComponent<Kite::TransformComponent>();
            tc.SetTranslationD(originD);
            auto& anim = actor.AddComponent<Kite::AnimatorComponent>();
            anim.AnimatorInstance = CreateSingleStateAnimator(rig, clip);
            auto& la = actor.AddComponent<Kite::LookAtIKComponent>();
            la.Config = cfg;
            la.TargetWorldPositionD = originD + glm::dvec3(targetLocal);
            la.TargetActive = true;
            scene.OnRuntimeStart(nullptr);
            scene.ExecuteAnimationVFXPhase(Kite::Timestep(1.0f / 60.0f), nullptr);
            const glm::quat q = anim.AnimatorInstance->GetCurrentPose().Transforms[static_cast<size_t>(headIdx)].Rotation;
            scene.OnRuntimeStop(nullptr);
            return q;
        };
        const glm::quat qOrigin = runSceneLookAt(glm::dvec3(0.0));
        const glm::quat qLwc = runSceneLookAt(glm::dvec3(100000.0, 250.0, 100000.0));
        const float lwcDiff = 2.0f * std::acos(std::clamp(std::abs(glm::dot(qOrigin, qLwc)), 0.0f, 1.0f));
        ok &= Check(lwcDiff < 1e-4f, "LookAt IK LWC 100km matches origin within 1e-4 rad");

        return ok;
    }

    bool TestHandIK() {
        std::cout << "[Test] Two-Bone Hand IK reach, pole vector, wrist orientation, unreachable clamp, and UUID tracking...\n";
        bool ok = true;
        auto rig = BuildProceduralTestRig();
        Kite::AnimationPose pose;
        std::vector<size_t> evalOrder;
        BuildNeutralPose(*rig, pose, evalOrder);

        Kite::HandIKChainConfig chain;
        chain.Label = "RightArm";
        chain.UpperArmBoneName = "UpperArm_R";
        chain.ForearmBoneName = "Forearm_R";
        chain.HandBoneName = "Hand_R";
        chain.PositionWeight = 1.0f;
        chain.RotationWeight = 1.0f;
        chain.SmoothSpeed = 0.0f;

        Kite::HandIKTargetInput target;
        target.Active = true;
        target.TargetActorLocalPos = glm::vec3(0.45f, 0.90f, 0.25f);
        target.TargetActorLocalRot = glm::normalize(glm::angleAxis(0.7f, glm::vec3(0.0f, 1.0f, 0.0f)));
        target.HasPoleTarget = true;
        target.PoleActorLocalPos = glm::vec3(0.35f, 0.85f, -0.60f);

        Kite::HandIKRuntimeState state;
        std::string diag;
        std::vector<Kite::HandIKChainConfig> chains{ chain };
        std::vector<Kite::HandIKTargetInput> targets{ target };
        ok &= Check(Kite::AnimationIKSolver::SolveHandIK(pose, *rig, evalOrder, chains, targets, 1.0f / 60.0f, state, &diag),
                    "SolveHandIK succeeded");

        std::vector<glm::mat4> globals;
        pose.ComputeGlobalMatricesWithOrder(*rig, evalOrder, globals);
        const int elbowIdx = rig->FindBoneIndex("Forearm_R");
        const int handIdx = rig->FindBoneIndex("Hand_R");
        const glm::vec3 handPos(globals[static_cast<size_t>(handIdx)][3]);
        const glm::vec3 elbowBackPos(globals[static_cast<size_t>(elbowIdx)][3]);
        ok &= Check(glm::length(handPos - target.TargetActorLocalPos) < 1e-3f, "HandIK reaches target within 1mm");

        // Wrist orientation match
        const glm::quat handGlobalRot = glm::normalize(glm::quat_cast(glm::mat3(globals[static_cast<size_t>(handIdx)])));
        const float rotErr = 2.0f * std::acos(std::clamp(std::abs(glm::dot(handGlobalRot, target.TargetActorLocalRot)), 0.0f, 1.0f));
        ok &= Check(rotErr < 1e-3f, "HandIK aligns wrist orientation within 1e-3 rad");

        // Opposite pole pushes elbow toward +Z
        BuildNeutralPose(*rig, pose, evalOrder);
        targets[0].PoleActorLocalPos = glm::vec3(0.35f, 0.85f, 0.80f);
        Kite::AnimationIKSolver::SolveHandIK(pose, *rig, evalOrder, chains, targets, 1.0f / 60.0f, state, &diag);
        pose.ComputeGlobalMatricesWithOrder(*rig, evalOrder, globals);
        const glm::vec3 elbowFrontPos(globals[static_cast<size_t>(elbowIdx)][3]);
        ok &= Check(elbowFrontPos.z > elbowBackPos.z + 0.05f, "HandIK pole vector shifts elbow orientation");

        // Unreachable target clamps cleanly without NaN
        BuildNeutralPose(*rig, pose, evalOrder);
        targets[0].TargetActorLocalPos = glm::vec3(5.0f, 3.0f, 2.0f);
        Kite::AnimationIKSolver::SolveHandIK(pose, *rig, evalOrder, chains, targets, 1.0f / 60.0f, state, &diag);
        pose.ComputeGlobalMatricesWithOrder(*rig, evalOrder, globals);
        const glm::vec3 clampedHand(globals[static_cast<size_t>(handIdx)][3]);
        ok &= Check(std::isfinite(clampedHand.x) && std::isfinite(clampedHand.y) && std::isfinite(clampedHand.z),
                    "HandIK unreachable target produces finite clamped hand position");

        // Scene LWC TargetEntityUUID tracking
        Kite::Scene scene;
        auto clip = BuildIdlePoseClip(*rig);
        auto targetEnt = scene.CreateEntity("PropTarget");
        auto& targetTc = targetEnt.AddComponent<Kite::TransformComponent>();
        const glm::dvec3 baseD(100000.0, 0.0, 100000.0);
        targetTc.SetTranslationD(baseD + glm::dvec3(0.42, 0.92, 0.22));

        auto actor = scene.CreateEntity("HandActor");
        actor.AddComponent<Kite::TransformComponent>().SetTranslationD(baseD);
        auto& anim = actor.AddComponent<Kite::AnimatorComponent>();
        anim.AnimatorInstance = CreateSingleStateAnimator(rig, clip);
        auto& hi = actor.AddComponent<Kite::HandIKComponent>();
        hi.Chains = chains;
        hi.TargetEntityUUIDs = { targetEnt.GetUUID() };
        hi.TargetWorldPositionsD = { glm::dvec3(0.0) };
        hi.TargetWorldRotations = { glm::quat(1, 0, 0, 0) };
        hi.TargetActives = { 1 };
        hi.HasPoleWorldPositions = { 1 };
        hi.PoleWorldPositionsD = { baseD + glm::dvec3(0.35, 0.85, -0.60) };

        scene.OnRuntimeStart(nullptr);
        scene.ExecuteAnimationVFXPhase(Kite::Timestep(1.0f / 60.0f), nullptr);
        const glm::vec3 trackedHand(anim.AnimatorInstance->GetGlobalMatrices()[static_cast<size_t>(handIdx)][3]);
        ok &= Check(glm::length(trackedHand - glm::vec3(0.42f, 0.92f, 0.22f)) < 2e-3f,
                    "HandIK Scene TargetEntityUUID tracks prop at LWC 100km");
        scene.OnRuntimeStop(nullptr);

        return ok;
    }

    bool TestChainIK() {
        std::cout << "[Test] Multi-Bone FABRIK and CCD Chain IK convergence, clamp, weight, and diagnostics...\n";
        bool ok = true;
        auto rig = BuildProceduralTestRig();
        const int tipIdx = rig->FindBoneIndex("TailTip");
        const int rootIdx = rig->FindBoneIndex("Tail0");

        auto testAlgo = [&](Kite::ChainIKAlgorithm algo, const char* label) -> bool {
            bool subOk = true;
            Kite::AnimationPose pose;
            std::vector<size_t> evalOrder;
            BuildNeutralPose(*rig, pose, evalOrder);

            Kite::ChainIKConfig cfg;
            cfg.Label = label;
            cfg.RootBoneName = "Tail0";
            cfg.TipBoneName = "TailTip";
            cfg.Algorithm = algo;
            cfg.MaxIterations = 24u;
            cfg.Tolerance = 1e-4f;
            cfg.Weight = 1.0f;
            cfg.SmoothSpeed = 0.0f;

            Kite::ChainIKTargetInput tgt;
            tgt.Active = true;
            tgt.TargetActorLocalPos = glm::vec3(0.35f, 1.15f, -0.55f);

            Kite::ChainIKRuntimeState state;
            std::string diag;
            subOk &= Check(Kite::AnimationIKSolver::SolveChainIK(
                pose, *rig, evalOrder, std::vector{ cfg }, std::vector{ tgt }, 1.0f / 60.0f, state, &diag),
                "SolveChainIK converged");

            std::vector<glm::mat4> globals;
            pose.ComputeGlobalMatricesWithOrder(*rig, evalOrder, globals);
            const glm::vec3 tipPos(globals[static_cast<size_t>(tipIdx)][3]);
            const float err = glm::length(tipPos - tgt.TargetActorLocalPos);
            subOk &= Check(err < 3e-3f, "ChainIK tip converges within 3mm of target");

            // Weight 0.5 produces intermediate tip
            BuildNeutralPose(*rig, pose, evalOrder);
            pose.ComputeGlobalMatricesWithOrder(*rig, evalOrder, globals);
            const glm::vec3 baseTip(globals[static_cast<size_t>(tipIdx)][3]);

            Kite::ChainIKConfig halfCfg = cfg;
            halfCfg.Weight = 0.5f;
            Kite::AnimationIKSolver::SolveChainIK(
                pose, *rig, evalOrder, std::vector{ halfCfg }, std::vector{ tgt }, 1.0f / 60.0f, state, &diag);
            pose.ComputeGlobalMatricesWithOrder(*rig, evalOrder, globals);
            const glm::vec3 halfTip(globals[static_cast<size_t>(tipIdx)][3]);
            const float distHalf = glm::length(halfTip - baseTip);
            const float distFull = glm::length(tipPos - baseTip);
            subOk &= Check(distHalf > 0.05f && distHalf < distFull - 0.05f, "ChainIK Weight=0.5 blends cleanly");

            // Unreachable target clamps cleanly along ray from Tail0
            BuildNeutralPose(*rig, pose, evalOrder);
            tgt.TargetActorLocalPos = glm::vec3(5.0f, 5.0f, -5.0f);
            Kite::AnimationIKSolver::SolveChainIK(
                pose, *rig, evalOrder, std::vector{ cfg }, std::vector{ tgt }, 1.0f / 60.0f, state, &diag);
            pose.ComputeGlobalMatricesWithOrder(*rig, evalOrder, globals);
            const glm::vec3 rootPos(globals[static_cast<size_t>(rootIdx)][3]);
            const glm::vec3 unclampedTip(globals[static_cast<size_t>(tipIdx)][3]);
            subOk &= Check(std::isfinite(unclampedTip.x) && glm::length(unclampedTip - rootPos) <= 1.01f,
                           "ChainIK unreachable target stays finite and clamped within chain length");
            return subOk;
        };

        ok &= testAlgo(Kite::ChainIKAlgorithm::FABRIK, "FABRIK_Tail");
        ok &= testAlgo(Kite::ChainIKAlgorithm::CCD, "CCD_Tail");

        // Invalid chain returns false + diagnostic
        Kite::AnimationPose pose;
        std::vector<size_t> evalOrder;
        BuildNeutralPose(*rig, pose, evalOrder);
        Kite::ChainIKConfig badCfg;
        badCfg.Label = "BadChain";
        badCfg.RootBoneName = "NoSuchBone";
        badCfg.TipBoneName = "TailTip";
        Kite::ChainIKTargetInput badTgt{ true, glm::vec3(0, 1, 0) };
        Kite::ChainIKRuntimeState state;
        std::string diag;
        const bool okBad = Kite::AnimationIKSolver::SolveChainIK(
            pose, *rig, evalOrder, std::vector{ badCfg }, std::vector{ badTgt }, 1.0f / 60.0f, state, &diag);
        ok &= Check(!okBad && !diag.empty(), "ChainIK invalid bone names reject cleanly with diagnostic");

        return ok;
    }

    bool TestSpringBonesAndWind() {
        std::cout << "[Test] Pure-CPU SpringBones: gravity sag, cone clamp, capsule collider, M32 wind, LWC, teleport reset...\n";
        bool ok = true;
        auto rig = BuildProceduralTestRig();
        const int hairTipIdx = rig->FindBoneIndex("HairTip");

        auto buildHairCfg = []() {
            Kite::SpringBoneConfig cfg;
            cfg.Gravity = glm::vec3(0.0f, -9.81f, 0.0f);
            cfg.TeleportResetDistance = 2.5f;
            cfg.Joints = {
                { "Hair0", "Hair1", glm::vec3(0, 0, -1), 0.25f, 18.0f, 7.0f, 1.0f, 1.2f, 1.3f, 0.02f, 1.0f },
                { "Hair1", "HairTip", glm::vec3(0, 0, -1), 0.25f, 18.0f, 7.0f, 1.0f, 1.2f, 1.3f, 0.02f, 1.0f }
            };
            return cfg;
        };

        // 1. Gravity sag + settling + LWC 100km parity
        auto runGravity = [&](const glm::dvec3& worldOriginD, glm::vec3& outLastVel) -> glm::vec3 {
            Kite::AnimationPose pose;
            std::vector<size_t> evalOrder;
            Kite::SpringBoneConfig cfg = buildHairCfg();
            Kite::SpringBoneRuntimeState st;
            const glm::mat4 worldMat = glm::translate(glm::mat4(1.0f), glm::vec3(worldOriginD));
            for (int tick = 0; tick < 90; ++tick) {
                BuildNeutralPose(*rig, pose, evalOrder);
                ok &= Check(Kite::SpringBoneSolver::Solve(
                    pose, *rig, evalOrder, worldOriginD, worldMat, cfg, 1.0f / 60.0f, nullptr, st),
                    "SpringBoneSolver::Solve succeeded");
            }
            outLastVel = st.JointStates.back().TipWorldVel;
            std::vector<glm::mat4> globals;
            pose.ComputeGlobalMatricesWithOrder(*rig, evalOrder, globals);
            return glm::vec3(globals[static_cast<size_t>(hairTipIdx)][3]);
        };

        Kite::AnimationPose neutralPose;
        std::vector<size_t> neutralOrder;
        BuildNeutralPose(*rig, neutralPose, neutralOrder);
        std::vector<glm::mat4> neutralGlobals;
        neutralPose.ComputeGlobalMatricesWithOrder(*rig, neutralOrder, neutralGlobals);
        const glm::vec3 neutralTip(neutralGlobals[static_cast<size_t>(hairTipIdx)][3]);

        glm::vec3 velOrigin(0.0f), velLwc(0.0f);
        const glm::vec3 tipOrigin = runGravity(glm::dvec3(0.0), velOrigin);
        const glm::vec3 tipLwc = runGravity(glm::dvec3(100000.0, 0.0, 100000.0), velLwc);
        ok &= Check(tipOrigin.y < neutralTip.y - 0.05f, "SpringBone sags downward under gravity");
        ok &= Check(glm::length(velOrigin) < 0.25f, "SpringBone velocity damps down over time");
        ok &= Check(glm::length(tipOrigin - tipLwc) < 1e-4f, "SpringBone LWC 100km matches origin within 1e-4m");

        // 2. Cone clamp
        {
            Kite::AnimationPose pose;
            std::vector<size_t> evalOrder;
            Kite::SpringBoneConfig cfg = buildHairCfg();
            cfg.Gravity = glm::vec3(0.0f, -40.0f, 0.0f);
            cfg.Joints[0].Stiffness = 2.0f;
            cfg.Joints[0].MaxConeAngleRadians = 0.25f;
            cfg.Joints[1].MaxConeAngleRadians = 0.25f;
            Kite::SpringBoneRuntimeState st;
            for (int tick = 0; tick < 30; ++tick) {
                BuildNeutralPose(*rig, pose, evalOrder);
                Kite::SpringBoneSolver::Solve(pose, *rig, evalOrder, glm::dvec3(0.0), glm::mat4(1.0f), cfg, 1.0f / 60.0f, nullptr, st);
            }
            const int hair0Idx = rig->FindBoneIndex("Hair0");
            const int hair1Idx = rig->FindBoneIndex("Hair1");
            std::vector<glm::mat4> g;
            pose.ComputeGlobalMatricesWithOrder(*rig, evalOrder, g);
            const glm::vec3 segDir = glm::normalize(glm::vec3(g[static_cast<size_t>(hair1Idx)][3]) - glm::vec3(g[static_cast<size_t>(hair0Idx)][3]));
            const glm::vec3 restDir = glm::normalize(glm::vec3(0.0f, -0.02f, -0.25f));
            const float coneAngle = std::acos(std::clamp(glm::dot(segDir, restDir), -1.0f, 1.0f));
            ok &= Check(coneAngle <= 0.26f, "SpringBone strictly respects MaxConeAngleRadians");
        }

        // 3. Capsule collider push-out
        {
            Kite::AnimationPose pose;
            std::vector<size_t> evalOrder;
            Kite::SpringBoneConfig cfg;
            cfg.Gravity = glm::vec3(20.0f, 0.0f, 0.0f);
            cfg.Joints = {
                { "Hair0", "Hair1", glm::vec3(0, 0, -1), 0.25f, 5.0f, 4.0f, 1.0f, 0.0f, 1.57f, 0.03f, 1.0f }
            };
            cfg.Colliders = {
                { "Head", glm::vec3(0.10f, -0.1f, -0.35f), glm::vec3(0.10f, 0.3f, -0.35f), 0.10f }
            };
            Kite::SpringBoneRuntimeState st;
            for (int tick = 0; tick < 30; ++tick) {
                BuildNeutralPose(*rig, pose, evalOrder);
                Kite::SpringBoneSolver::Solve(pose, *rig, evalOrder, glm::dvec3(0.0), glm::mat4(1.0f), cfg, 1.0f / 60.0f, nullptr, st);
            }
            // Distance from capsule axis in Head space to tip world pos
            const int headIdx = rig->FindBoneIndex("Head");
            std::vector<glm::mat4> g;
            pose.ComputeGlobalMatricesWithOrder(*rig, evalOrder, g);
            const glm::vec3 capA = glm::vec3(g[static_cast<size_t>(headIdx)] * glm::vec4(cfg.Colliders[0].OffsetA, 1.0f));
            const glm::vec3 capB = glm::vec3(g[static_cast<size_t>(headIdx)] * glm::vec4(cfg.Colliders[0].OffsetB, 1.0f));
            const glm::vec3 tipPos = glm::vec3(st.JointStates[0].TipWorldPosD);
            const glm::vec3 ab = capB - capA;
            const float t = std::clamp(glm::dot(tipPos - capA, ab) / glm::dot(ab, ab), 0.0f, 1.0f);
            const float distToAxis = glm::length(tipPos - (capA + ab * t));
            ok &= Check(distToAxis >= 0.13f - 2e-3f, "SpringBone capsule collider keeps tip pushed outside radius");
        }

        // 4. Teleport reset
        {
            Kite::AnimationPose pose;
            std::vector<size_t> evalOrder;
            Kite::SpringBoneConfig cfg = buildHairCfg();
            Kite::SpringBoneRuntimeState st;
            BuildNeutralPose(*rig, pose, evalOrder);
            Kite::SpringBoneSolver::Solve(pose, *rig, evalOrder, glm::dvec3(0.0), glm::mat4(1.0f), cfg, 1.0f / 60.0f, nullptr, st);
            // Warp actor 100m in 1 tick
            BuildNeutralPose(*rig, pose, evalOrder);
            const glm::dvec3 warpPos(100.0, 0.0, 0.0);
            Kite::SpringBoneSolver::Solve(pose, *rig, evalOrder, warpPos, glm::translate(glm::mat4(1.0f), glm::vec3(warpPos)), cfg, 1.0f / 60.0f, nullptr, st);
            const double tipDistFromActor = glm::length(st.JointStates.back().TipWorldPosD - warpPos);
            ok &= Check(tipDistFromActor < 3.0 && glm::length(st.JointStates.back().TipWorldVel) < 2.0f,
                        "SpringBone teleport reset snaps cleanly with no velocity spike");
        }

        // 5. M32 WindField Scene integration
        {
            auto clip = BuildIdlePoseClip(*rig);
            auto stepSceneWind = [&](float windSpeed) -> float {
                Kite::Scene scene;
                auto windEnt = scene.CreateEntity("GlobalWind");
                auto& gw = windEnt.AddComponent<Kite::GlobalWindComponent>();
                gw.Direction = glm::vec3(1.0f, 0.0f, 0.0f);
                gw.BaseSpeed = windSpeed;
                gw.GustStrength = 0.0f;
                gw.TurbulenceStrength = 0.0f;
                scene.GetWindField().SyncFromScene(scene);

                auto actor = scene.CreateEntity("WindHairActor");
                actor.AddComponent<Kite::TransformComponent>();
                auto& anim = actor.AddComponent<Kite::AnimatorComponent>();
                anim.AnimatorInstance = CreateSingleStateAnimator(rig, clip);
                auto& sb = actor.AddComponent<Kite::SpringBoneComponent>();
                sb.Config = buildHairCfg();
                sb.Config.Joints[0].WindDrag = 4.0f;
                sb.Config.Joints[1].WindDrag = 4.0f;

                scene.OnRuntimeStart(nullptr);
                for (int t = 0; t < 20; ++t) {
                    scene.ExecuteAnimationVFXPhase(Kite::Timestep(1.0f / 60.0f), nullptr);
                }
                const float tipX = anim.AnimatorInstance->GetGlobalMatrices()[static_cast<size_t>(hairTipIdx)][3].x;
                scene.OnRuntimeStop(nullptr);
                return tipX;
            };

            const float noWindX = stepSceneWind(0.0f);
            const float highWindX = stepSceneWind(16.0f);
            ok &= Check(highWindX > noWindX + 0.05f, "M32 WindField deflects SpringBone along +X wind direction");
        }

        return ok;
    }

    bool TestSceneDeterminismAndCodecs() {
        std::cout << "[Test] Wave 1 Scene parallel vs serial bit-exact determinism and component codecs...\n";
        bool ok = true;

        const bool initHere = !Kite::JobSystem::IsInitialized();
        if (initHere) {
            Kite::JobSystem::Init();
        }

        auto rig = BuildProceduralTestRig();
        auto clip = BuildIdlePoseClip(*rig);

        auto runCohort = [&](bool forceSerial) -> std::vector<std::vector<glm::mat4>> {
            Kite::SceneAnimationSystem::SetForceSerialFootIKForTests(forceSerial);
            Kite::Scene scene;
            std::vector<Kite::Entity> actors;
            for (int i = 0; i < 8; ++i) {
                auto e = scene.CreateEntity("DetActor_" + std::to_string(i));
                e.AddComponent<Kite::TransformComponent>().SetTranslationD(glm::dvec3(i * 3.0, 0.0, 0.0));
                auto& anim = e.AddComponent<Kite::AnimatorComponent>();
                anim.AnimatorInstance = CreateSingleStateAnimator(rig, clip);

                auto& la = e.AddComponent<Kite::LookAtIKComponent>();
                la.Config.SmoothSpeed = 12.0f;
                la.Config.Bones = { { "Spine", 0.3f, 0.8f, 0.5f }, { "Head", 0.9f, 0.8f, 0.5f } };
                la.TargetWorldPositionD = glm::dvec3(i * 3.0 + 1.5, 1.8, 3.0);
                la.TargetActive = true;

                auto& hi = e.AddComponent<Kite::HandIKComponent>();
                hi.Chains = { { "Arm", "UpperArm_R", "Forearm_R", "Hand_R", glm::vec3(0, 0, -1), 0.995f, 15.0f, 1.0f, 0.5f } };
                hi.TargetWorldPositionsD = { glm::dvec3(i * 3.0 + 0.4, 0.95, 0.25) };
                hi.TargetWorldRotations = { glm::quat(1, 0, 0, 0) };
                hi.TargetActives = { 1 };

                auto& ci = e.AddComponent<Kite::ChainIKComponent>();
                ci.Chains = { { "Tail", "Tail0", "TailTip", 4u, Kite::ChainIKAlgorithm::FABRIK, 10u, 1e-3f, 0.8f, 15.0f, 1.5f } };
                ci.TargetWorldPositionsD = { glm::dvec3(i * 3.0 + 0.25, 1.0, -0.75) };
                ci.TargetActives = { 1 };

                auto& sb = e.AddComponent<Kite::SpringBoneComponent>();
                sb.Config.Joints = { { "Hair0", "Hair1", glm::vec3(0, 1, 0), 0.25f, 20.0f, 6.0f, 1.0f, 1.0f, 1.2f, 0.02f, 1.0f } };

                actors.push_back(e);
            }

            scene.OnRuntimeStart(nullptr);
            for (int tick = 0; tick < 5; ++tick) {
                scene.ExecuteAnimationVFXPhase(Kite::Timestep(1.0f / 60.0f), nullptr);
            }
            std::vector<std::vector<glm::mat4>> out(actors.size());
            for (size_t i = 0; i < actors.size(); ++i) {
                out[i] = actors[i].GetComponent<Kite::AnimatorComponent>().AnimatorInstance->GetGlobalMatrices();
            }
            scene.OnRuntimeStop(nullptr);
            Kite::SceneAnimationSystem::SetForceSerialFootIKForTests(false);
            return out;
        };

        const auto serialMats = runCohort(true);
        const auto parallelMats = runCohort(false);
        ok &= Check(serialMats.size() == parallelMats.size(), "Cohort actor count matches");
        for (size_t i = 0; i < serialMats.size(); ++i) {
            ok &= Check(serialMats[i].size() == parallelMats[i].size() &&
                        std::memcmp(serialMats[i].data(), parallelMats[i].data(), serialMats[i].size() * sizeof(glm::mat4)) == 0,
                        "Parallel vs Serial Wave 1 procedural IK + SpringBones bit-for-bit identical");
        }

        // Codec YAML + LWC Double + EntityRef copy round-trip
        const auto& codecs = Kite::ComponentCodecRegistry::Get();
        Kite::Scene srcScene;
        Kite::Scene dstScene;
        auto targetSrc = srcScene.CreateEntity("CodecTarget");
        auto actorSrc = srcScene.CreateEntity("CodecActor");

        auto& laSrc = actorSrc.AddComponent<Kite::LookAtIKComponent>();
        laSrc.Config.MasterWeight = 0.85f;
        laSrc.Config.Bones = { { "Head", 0.9f, 0.75f, 0.45f } };
        laSrc.TargetWorldPositionD = glm::dvec3(100000.125, -42.5, 250000.875);
        laSrc.TargetEntityUUID = targetSrc.GetUUID();
        laSrc.TargetActive = true;

        auto& hiSrc = actorSrc.AddComponent<Kite::HandIKComponent>();
        hiSrc.Chains = { { "R", "UpperArm_R", "Forearm_R", "Hand_R" } };
        hiSrc.TargetWorldPositionsD = { glm::dvec3(100000.125, 1.25, -90000.375) };
        hiSrc.TargetEntityUUIDs = { targetSrc.GetUUID() };
        hiSrc.TargetActives = { 1 };

        auto& ciSrc = actorSrc.AddComponent<Kite::ChainIKComponent>();
        ciSrc.Chains = { { "Tail", "Tail0", "TailTip", 4u, Kite::ChainIKAlgorithm::CCD, 14u, 0.002f, 0.75f, 12.0f, 1.2f } };
        ciSrc.TargetWorldPositionsD = { glm::dvec3(-50000.625, 3.5, 120000.25) };
        ciSrc.TargetEntityUUIDs = { targetSrc.GetUUID() };
        ciSrc.TargetActives = { 1 };

        auto& sbSrc = actorSrc.AddComponent<Kite::SpringBoneComponent>();
        sbSrc.Config.Joints = { { "Hair0", "Hair1", glm::vec3(0, 1, 0), 0.3f, 25.0f, 5.0f, 0.8f, 1.5f, 0.9f, 0.04f, 0.95f } };
        sbSrc.Config.Colliders = { { "Head", glm::vec3(0, 0, 0), glm::vec3(0, 0.2f, 0), 0.12f } };

        auto yamlRoundTrip = [&](const char* name, auto entityDst) {
            const auto reg = codecs.FindCodec(name);
            ok &= Check(reg && reg->Codec, name);
            if (!reg || !reg->Codec) return;
            Kite::ComponentPropertyTree tree;
            Kite::ComponentWriteContext wctx{ srcScene.GetRegistry(), static_cast<entt::entity>(actorSrc), nullptr, false };
            ok &= Check(reg->Codec->WritePropertyTree(wctx, tree), name);
            std::ostringstream oss;
            ok &= Check(reg->Codec->WriteYamlSection(wctx, tree, oss), name);
            std::vector<std::string> lines;
            std::istringstream iss(oss.str());
            std::string line;
            bool first = true;
            while (std::getline(iss, line)) {
                if (first && line.find(':') != std::string::npos && line.find("      ") != 0) { first = false; continue; }
                first = false;
                lines.push_back(line);
            }
            Kite::ComponentPropertyTree parsed;
            ok &= Check(reg->Codec->ReadYamlLines(lines, parsed), name);
            Kite::ComponentReadContext rctx{ dstScene.GetRegistry(), static_cast<entt::entity>(entityDst), nullptr, false, nullptr };
            ok &= Check(reg->Codec->ReadPropertyTree(rctx, parsed), name);
        };

        auto actorDst = dstScene.CreateEntity("CodecDst");
        yamlRoundTrip("LookAtIKComponent", actorDst);
        yamlRoundTrip("HandIKComponent", actorDst);
        yamlRoundTrip("ChainIKComponent", actorDst);
        yamlRoundTrip("SpringBoneComponent", actorDst);

        ok &= Check(actorDst.HasComponent<Kite::LookAtIKComponent>(), "LookAtIKComponent present after round-trip");
        if (actorDst.HasComponent<Kite::LookAtIKComponent>()) {
            const auto& laDst = actorDst.GetComponent<Kite::LookAtIKComponent>();
            ok &= Check(std::abs(laDst.TargetWorldPositionD.x - 100000.125) < 1e-9 &&
                        laDst.Config.Bones.size() == 1 && laDst.Config.Bones[0].BoneName == "Head",
                        "LookAtIKComponent YAML + LWC double round-trip lossless");
        }
        ok &= Check(actorDst.HasComponent<Kite::HandIKComponent>(), "HandIKComponent present after round-trip");
        if (actorDst.HasComponent<Kite::HandIKComponent>()) {
            const auto& hiDst = actorDst.GetComponent<Kite::HandIKComponent>();
            ok &= Check(hiDst.Chains.size() == 1 && std::abs(hiDst.TargetWorldPositionsD[0].z - (-90000.375)) < 1e-9,
                        "HandIKComponent YAML + LWC double round-trip lossless");
        }
        ok &= Check(actorDst.HasComponent<Kite::ChainIKComponent>(), "ChainIKComponent present after round-trip");
        if (actorDst.HasComponent<Kite::ChainIKComponent>()) {
            const auto& ciDst = actorDst.GetComponent<Kite::ChainIKComponent>();
            ok &= Check(ciDst.Chains.size() == 1 && ciDst.Chains[0].Algorithm == Kite::ChainIKAlgorithm::CCD &&
                        std::abs(ciDst.TargetWorldPositionsD[0].x - (-50000.625)) < 1e-9,
                        "ChainIKComponent YAML + LWC double round-trip lossless");
        }
        ok &= Check(actorDst.HasComponent<Kite::SpringBoneComponent>(), "SpringBoneComponent present after round-trip");
        if (actorDst.HasComponent<Kite::SpringBoneComponent>()) {
            const auto& sbDst = actorDst.GetComponent<Kite::SpringBoneComponent>();
            ok &= Check(sbDst.Config.Joints.size() == 1 && sbDst.Config.Colliders.size() == 1 &&
                        sbDst.Config.Colliders[0].BoneName == "Head",
                        "SpringBoneComponent YAML round-trip preserves joints and colliders");
        }

        // Entity UUID remapping on CopyComponent
        auto targetCopy = dstScene.CreateEntity("TargetCopy");
        auto actorCopy = dstScene.CreateEntity("ActorCopy");
        std::unordered_map<Kite::UUID, entt::entity> uuidMap;
        uuidMap[targetSrc.GetUUID()] = static_cast<entt::entity>(targetCopy);
        Kite::ComponentCopyContext cctx{ dstScene.GetRegistry(), static_cast<entt::entity>(actorCopy),
                                         srcScene.GetRegistry(), static_cast<entt::entity>(actorSrc),
                                         uuidMap };
        if (const auto reg = codecs.FindCodec("LookAtIKComponent"); reg && reg->Codec) reg->Codec->CopyComponent(cctx);
        if (const auto reg = codecs.FindCodec("HandIKComponent"); reg && reg->Codec) reg->Codec->CopyComponent(cctx);
        if (const auto reg = codecs.FindCodec("ChainIKComponent"); reg && reg->Codec) reg->Codec->CopyComponent(cctx);
        ok &= Check(actorCopy.HasComponent<Kite::LookAtIKComponent>() &&
                    actorCopy.GetComponent<Kite::LookAtIKComponent>().TargetEntityUUID == targetCopy.GetUUID(),
                    "LookAtIKComponent CopyComponent remaps TargetEntityUUID");
        ok &= Check(actorCopy.HasComponent<Kite::HandIKComponent>() &&
                    actorCopy.GetComponent<Kite::HandIKComponent>().TargetEntityUUIDs[0] == targetCopy.GetUUID(),
                    "HandIKComponent CopyComponent remaps TargetEntityUUIDs");
        ok &= Check(actorCopy.HasComponent<Kite::ChainIKComponent>() &&
                    actorCopy.GetComponent<Kite::ChainIKComponent>().TargetEntityUUIDs[0] == targetCopy.GetUUID(),
                    "ChainIKComponent CopyComponent remaps TargetEntityUUIDs");

        if (initHere) {
            Kite::JobSystem::Shutdown();
        }
        return ok;
    }

} // namespace

int main() {
    std::cout << std::unitbuf;
    bool ok = true;
    ok &= TestLookAtIK();
    ok &= TestHandIK();
    ok &= TestChainIK();
    ok &= TestSpringBonesAndWind();
    ok &= TestSceneDeterminismAndCodecs();

    if (ok) {
        std::cout << "KiteM38ProceduralIKAndSpringsTests: ALL PASSED\n";
        return 0;
    }
    std::cerr << "KiteM38ProceduralIKAndSpringsTests: FAILED\n";
    return 1;
}
