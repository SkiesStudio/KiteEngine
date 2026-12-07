#include "Test_MinimalRenderSettings.hpp"

#include <Kite/AnimationClip.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/AnimationStateMachine.hpp>
#include <Kite/Animator.hpp>
#include <Kite/CompiledControllerProgram.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/Components.hpp>
#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/LocomotionWarping.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/NavigationComponents.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMorphDeltaArena.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHISkinningPalettePool.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <Kite/RHIObjectPicker.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneAnimationSystem.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/SkeletalMeshLOD.hpp>
#include <Kite/Skeleton.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

    using namespace Kite;

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    struct ScopedSceneRenderer {
        RHI::RHIDevice* Dev = nullptr;
        RHISceneRenderer Ren;
        ~ScopedSceneRenderer() {
            if (Dev) (void)Dev->WaitIdle();
            Ren.Shutdown();
        }
    };

    RenderPackedBoneMatrix3x4 PackMat3x4(const glm::mat4& m) {
        RenderPackedBoneMatrix3x4 out{};
        out.Row0 = glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
        out.Row1 = glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
        out.Row2 = glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]);
        return out;
    }

    RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        using RHI::RHIResourceLayout;
        switch (layout) {
            case nri::Layout::COLOR_ATTACHMENT:         return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT: return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY:   return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE:          return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE:  return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE:              return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION:         return RHIResourceLayout::CopyDest;
            case nri::Layout::PRESENT:                  return RHIResourceLayout::Present;
            default:                                    return RHIResourceLayout::ColorAttachment;
        }
    }

    template<typename PixelT>
    bool ReadbackTexture(RHI::RHIDevice& device,
                         const RHI::RHITexture& tex,
                         RHI::RHIResourceLayout fallbackLayout,
                         std::vector<PixelT>& outPixels) {
        if (!tex.IsValid() || !device.WaitIdle()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint64_t rowPitch = static_cast<uint64_t>(w) * sizeof(PixelT);
        const uint64_t bytes = rowPitch * h;

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc bd{};
        bd.Size = bytes;
        bd.Usage = RHI::RHIBufferUsage::None;
        bd.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        bd.DebugName = "M38DQSTexReadback";
        if (!rb.Init(bd)) return false;

        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : fallbackLayout;

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        if (curLayout != RHI::RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), curLayout, RHI::RHIResourceLayout::CopySource);
        }
        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = static_cast<uint32_t>(rowPitch);
        dl.slicePitch = static_cast<uint32_t>(bytes);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
        if (curLayout != RHI::RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, curLayout);
        }
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        std::memcpy(outPixels.data(), mapped, static_cast<size_t>(bytes));
        rb.Unmap();
        return true;
    }

    Bone MakeBone(const std::string& name, int parentId, const glm::vec3& localPos,
                  const glm::quat& localRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f)) {
        Bone b;
        b.Name = name;
        b.ParentID = parentId;
        b.LocalTransform = glm::translate(glm::mat4(1.0f), localPos) * glm::mat4_cast(localRot);
        b.HasExplicitBindTRS = true;
        b.BindTranslation = localPos;
        b.BindRotation = localRot;
        b.BindScale = glm::vec3(1.0f);
        return b;
    }

    void FinalizeRig(Skeleton& rig) {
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

    void BuildPoseFromRig(const Skeleton& rig, AnimationPose& outPose, std::vector<size_t>& outEvalOrder) {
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

    std::shared_ptr<Skeleton> BuildHumanoidWalkRig() {
        auto rig = std::make_shared<Skeleton>("M38WalkRig");
        const int hips = rig->AddBone(MakeBone("Hips", -1, glm::vec3(0.0f, 0.90f, 0.0f)));
        rig->AddBone(MakeBone("Spine", hips, glm::vec3(0.0f, 0.35f, 0.0f)));

        // Left leg bent forward (+Z, planted ahead of COM), right leg trailing backward (-Z)
        const glm::quat legFwd = glm::angleAxis(-0.35f, glm::vec3(1.0f, 0.0f, 0.0f));
        const glm::quat legBack = glm::angleAxis(0.35f, glm::vec3(1.0f, 0.0f, 0.0f));
        const int lHip = rig->AddBone(MakeBone("LeftUpLeg", hips, glm::vec3(-0.12f, -0.05f, 0.0f), legFwd));
        const int lKnee = rig->AddBone(MakeBone("LeftLeg", lHip, glm::vec3(0.0f, -0.42f, 0.0f), glm::angleAxis(0.20f, glm::vec3(1, 0, 0))));
        rig->AddBone(MakeBone("LeftFoot", lKnee, glm::vec3(0.0f, -0.42f, 0.0f)));

        const int rHip = rig->AddBone(MakeBone("RightUpLeg", hips, glm::vec3(0.12f, -0.05f, 0.0f), legBack));
        const int rKnee = rig->AddBone(MakeBone("RightLeg", rHip, glm::vec3(0.0f, -0.42f, 0.0f), glm::angleAxis(0.15f, glm::vec3(1, 0, 0))));
        rig->AddBone(MakeBone("RightFoot", rKnee, glm::vec3(0.0f, -0.42f, 0.0f)));

        FinalizeRig(*rig);
        return rig;
    }

    std::shared_ptr<Animator> CreateCurveAnimator(const std::shared_ptr<Skeleton>& rig, float lockL) {
        auto clip = std::make_shared<AnimationClip>("WalkCycle", 1.0f, 30.0f);
        for (size_t i = 0; i < rig->GetBoneCount(); ++i) {
            const auto* b = rig->GetBone(static_cast<int>(i));
            AnimationChannel ch;
            ch.BoneName = b->Name;
            ch.PositionsInterpolation = AnimationInterpolation::Linear;
            ch.RotationsInterpolation = AnimationInterpolation::Linear;
            ch.ScalesInterpolation = AnimationInterpolation::Linear;
            ch.Positions = { { 0.0f, b->BindTranslation }, { 1.0f, b->BindTranslation } };
            ch.Rotations = { { 0.0f, b->BindRotation }, { 1.0f, b->BindRotation } };
            ch.Scales = { { 0.0f, b->BindScale }, { 1.0f, b->BindScale } };
            clip->AddChannel(ch);
        }
        AnimationFloatCurve lockCurve;
        lockCurve.Name = "FootLock_L";
        lockCurve.Keys = { { 0.0f, lockL }, { 1.0f, lockL } };
        clip->SetCurves({ lockCurve });

        AnimatorControllerDefinition def;
        def.Id = GenerateAnimationId();
        def.Name = "M38WalkCtrl";
        def.CompatibilitySignature = SkeletonDefinition::ComputeSignature(rig->GetBones());
        StateDefinition st;
        st.Id = GenerateAnimationId();
        st.Name = "Walk";
        st.NodeType = AnimationNodeType::Clip;
        st.MotionAssetRef = "clip://walk";
        st.Loop = true;
        def.EntryStateId = st.Id;
        def.States.push_back(st);

        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{ { "clip://walk", clip } };
        auto prog = CompiledControllerProgram::Compile(def, rig, clips);
        if (!prog) return nullptr;

        auto sm = std::make_shared<AnimationStateMachine>("M38WalkSM");
        sm->SetResourceRig(rig);
        sm->SetSourceDefinition(def);
        sm->BindCompiledProgram(prog);

        auto anim = std::make_shared<Animator>(rig);
        anim->SetStateMachine(sm);
        return anim;
    }

    bool TestDQSPalettePackingCPU() {
        std::cout << "[Test] M38-C1.1 DQS 48B palette packing, non-uniform scale & twist math...\n";
        bool ok = true;

        const glm::quat rot = glm::angleAxis(1.1f, glm::normalize(glm::vec3(0.3f, 0.8f, -0.5f)));
        const glm::vec3 tr(1.25f, -0.75f, 3.5f);
        const glm::vec3 sc(1.5f, 1.0f, 0.8f);
        const glm::mat4 m = glm::translate(glm::mat4(1.0f), tr) * glm::mat4_cast(rot) * glm::scale(glm::mat4(1.0f), sc);

        const RenderPackedBoneMatrix3x4 p = PackMat3x4(m);
        std::vector<glm::vec4> dqs;
        RHI::RHISkinningPalettePool::PackDualQuaternionPalette(
            std::span<const glm::vec4>(&p.Row0, 3u), 1u, 0.35f, dqs);
        ok &= Check(dqs.size() == 3u, "Single joint DQS occupies 3 float4s (48B)");

        const glm::quat qr(dqs[0].w, dqs[0].x, dqs[0].y, dqs[0].z);
        const glm::vec4 qd = dqs[1];
        const glm::vec3 qrV(dqs[0].x, dqs[0].y, dqs[0].z);
        const glm::vec3 qdV(qd.x, qd.y, qd.z);
        const glm::vec3 tRec = 2.0f * (-qd.w * qrV + qr.w * qdV + glm::cross(qrV, qdV));
        const glm::vec3 pt(0.2f, -0.4f, 0.6f);
        const glm::vec3 pDqs = (qr * (pt * glm::vec3(dqs[2]))) + tRec;
        const glm::vec3 pRef = glm::vec3(m * glm::vec4(pt, 1.0f));
        ok &= Check(glm::length(pDqs - pRef) < 1e-4f, "Single-bone DQS + non-uniform scale matches matrix transform");
        ok &= Check(std::abs(dqs[2].w - 0.35f) < 1e-5f, "Hybrid blend factor packed in Row2.w");

        // Verify AppendActorPalette flags & dedup
        RHI::RHISkinningPalettePool pool;
        pool.ResetStaging();
        const auto a1 = pool.AppendActorPalette(
            std::span<const glm::vec4>(&p.Row0, 3u), std::span<const glm::vec4>(&p.Row0, 3u),
            1u, true, nullptr, nullptr, RHI::RHISkinningMode::DualQuaternion, 1.0f);
        const auto a2 = pool.AppendActorPalette(
            std::span<const glm::vec4>(&p.Row0, 3u), std::span<const glm::vec4>(&p.Row0, 3u),
            1u, false, nullptr, nullptr, RHI::RHISkinningMode::HybridLBSDQS, 0.5f);
        ok &= Check(a1.Valid && (a1.Flags & RHI::RHISkinningPalettePool::kSkinFlagDualQuaternion) != 0u &&
                    a1.CurrJointOffset == a1.PrevJointOffset,
                    "DQS AppendActorPalette sets kSkinFlagDualQuaternion and deduplicates identical prev palette");
        ok &= Check(a2.Valid && (a2.Flags & RHI::RHISkinningPalettePool::kSkinFlagHybridLBSDQS) != 0u,
                    "Hybrid AppendActorPalette sets kSkinFlagHybridLBSDQS");

        return ok;
    }

    bool TestLocomotionWarpingCPUAndLWC() {
        std::cout << "[Test] M38-C1.2 Stride/Orientation Warping and LWC 100km Plantar Foot Locking...\n";
        bool ok = true;
        auto rig = BuildHumanoidWalkRig();
        const int hipsIdx = rig->FindBoneIndex("Hips");
        const int spineIdx = rig->FindBoneIndex("Spine");
        const int lFootIdx = rig->FindBoneIndex("LeftFoot");
        const int rFootIdx = rig->FindBoneIndex("RightFoot");

        LocomotionWarpingConfig cfg;
        cfg.PelvisBoneName = "Hips";
        cfg.SpineRootBoneName = "Spine";
        cfg.ReferenceClipSpeed = 2.0f;
        cfg.MinStrideScale = 0.25f;
        cfg.MaxStrideScale = 2.0f;
        cfg.SpeedSmoothRate = 0.0f;
        cfg.OrientationSmoothRate = 0.0f;
        cfg.MaxOrientationWarpRadians = 0.9f;
        cfg.SpineCounterRotationRatio = 0.8f;
        cfg.Feet = {
            { "Left", "LeftUpLeg", "LeftLeg", "LeftFoot", "FootLock_L" },
            { "Right", "RightUpLeg", "RightLeg", "RightFoot", "FootLock_R" }
        };

        auto measureFootSpread = [&](float speedZ) -> float {
            AnimationPose pose;
            std::vector<size_t> order;
            BuildPoseFromRig(*rig, pose, order);
            LocomotionWarpingInput in;
            in.GroundVelocityWorld = glm::vec3(0.0f, 0.0f, speedZ);
            in.IsGrounded = true;
            LocomotionWarpingRuntimeState st;
            ok &= Check(LocomotionWarpingSolver::Solve(pose, *rig, order, cfg, in, 1.0f / 60.0f, st),
                        "LocomotionWarpingSolver stride test failed");
            std::vector<glm::mat4> g;
            pose.ComputeGlobalMatricesWithOrder(*rig, order, g);
            return std::abs(g[static_cast<size_t>(lFootIdx)][3].z - g[static_cast<size_t>(rFootIdx)][3].z);
        };

        const float spreadRef = measureFootSpread(2.0f);
        const float spreadSlow = measureFootSpread(0.8f);
        const float spreadFast = measureFootSpread(3.6f);
        ok &= Check(spreadSlow < spreadRef - 0.10f, "Slow ground speed compresses foot stride length");
        ok &= Check(spreadFast > spreadRef + 0.10f, "Fast ground speed expands foot stride length");

        // Orientation warping: diagonal velocity rotates hips toward travel dir while spine counter-rotates
        {
            AnimationPose pose;
            std::vector<size_t> order;
            BuildPoseFromRig(*rig, pose, order);
            LocomotionWarpingInput in;
            in.GroundVelocityWorld = glm::vec3(2.0f, 0.0f, 2.0f); // +45 deg
            in.IsGrounded = true;
            LocomotionWarpingRuntimeState st;
            LocomotionWarpingSolver::Solve(pose, *rig, order, cfg, in, 1.0f / 60.0f, st);
            std::vector<glm::mat4> g;
            pose.ComputeGlobalMatricesWithOrder(*rig, order, g);
            const glm::vec3 hipsFwd = glm::normalize(glm::vec3(g[static_cast<size_t>(hipsIdx)][2]));
            const glm::vec3 spineFwd = glm::normalize(glm::vec3(g[static_cast<size_t>(spineIdx)][2]));
            ok &= Check(hipsFwd.x > 0.55f, "Orientation warping rotates hips toward diagonal travel direction");
            ok &= Check(spineFwd.z > hipsFwd.z + 0.15f, "Spine counter-rotation keeps upper torso facing forward");
        }

        // LWC 100km Plantar Foot Locking & curve release
        {
            auto runLockCheck = [&](const glm::dvec3& originD) -> bool {
                AnimationPose pose;
                std::vector<size_t> order;
                LocomotionWarpingRuntimeState st;
                float curveVal = 1.0f;
                glm::dvec3 anchorRefD(0.0);
                double maxWorldDrift = 0.0;

                for (int tick = 0; tick < 15; ++tick) {
                    BuildPoseFromRig(*rig, pose, order);
                    const glm::dvec3 actorPosD = originD + glm::dvec3(0.0, 0.0, static_cast<double>(tick) * 0.02);
                    LocomotionWarpingInput in;
                    in.ActorWorldPosD = actorPosD;
                    in.ActorWorldMatrix = glm::translate(glm::mat4(1.0f), glm::vec3(actorPosD));
                    in.GroundVelocityWorld = glm::vec3(0.0f, 0.0f, 1.2f);
                    in.SampleCurveFn = [&](const std::string& n) { return (n == "FootLock_L") ? curveVal : 0.0f; };

                    LocomotionWarpingSolver::Solve(pose, *rig, order, cfg, in, 1.0f / 60.0f, st);
                    std::vector<glm::mat4> g;
                    pose.ComputeGlobalMatricesWithOrder(*rig, order, g);
                    const glm::dvec3 ankleWorldD = actorPosD + glm::dvec3(glm::vec3(g[static_cast<size_t>(lFootIdx)][3]));
                    if (tick == 0) {
                        anchorRefD = ankleWorldD;
                    } else {
                        maxWorldDrift = std::max(maxWorldDrift, glm::length(ankleWorldD - anchorRefD));
                    }
                }
                bool subOk = Check(maxWorldDrift < 0.002, "Foot locking keeps world ankle pinned within 2mm over 0.28m slide");

                // Curve release drops LockWeight smoothly toward 0
                curveVal = 0.0f;
                for (int t = 0; t < 30; ++t) {
                    BuildPoseFromRig(*rig, pose, order);
                    const glm::dvec3 actorPosD = originD + glm::dvec3(0.0, 0.0, 0.30);
                    LocomotionWarpingInput in;
                    in.ActorWorldPosD = actorPosD;
                    in.ActorWorldMatrix = glm::translate(glm::mat4(1.0f), glm::vec3(actorPosD));
                    in.GroundVelocityWorld = glm::vec3(0.0f, 0.0f, 1.2f);
                    in.SampleCurveFn = [&](const std::string&) { return 0.0f; };
                    LocomotionWarpingSolver::Solve(pose, *rig, order, cfg, in, 1.0f / 60.0f, st);
                }
                subOk &= Check(!st.FootStates[0].Anchored && st.FootStates[0].LockWeight < 1e-3f,
                               "Foot lock releases cleanly when FootLock curve drops to 0");
                return subOk;
            };

            ok &= runLockCheck(glm::dvec3(0.0));
            ok &= runLockCheck(glm::dvec3(100000.0, 0.0, 100000.0));
        }

        // Scene NavAgent velocity ingestion, parallel determinism, & codecs
        {
            const bool initHere = !JobSystem::IsInitialized();
            if (initHere) JobSystem::Init();

            auto runCohort = [&](bool forceSerial) {
                SceneAnimationSystem::SetForceSerialFootIKForTests(forceSerial);
                Scene scene;
                std::vector<Entity> actors;
                for (int i = 0; i < 8; ++i) {
                    auto e = scene.CreateEntity("LocoActor_" + std::to_string(i));
                    e.AddComponent<TransformComponent>().SetTranslationD(glm::dvec3(i * 3.0, 0.0, 0.0));
                    auto& ac = e.AddComponent<AnimatorComponent>();
                    ac.AnimatorInstance = CreateCurveAnimator(rig, 1.0f);

                    auto& nav = e.AddComponent<NavAgentComponent>();
                    nav.LastState.Active = true;
                    nav.LastState.Velocity = glm::vec3(0.5f, 0.0f, 3.2f);

                    auto& lw = e.AddComponent<LocomotionWarpingComponent>();
                    lw.Config = cfg;
                    actors.push_back(e);
                }
                scene.OnRuntimeStart(nullptr);
                for (int t = 0; t < 4; ++t) {
                    scene.ExecuteAnimationVFXPhase(Timestep(1.0f / 60.0f), nullptr);
                }
                std::vector<std::vector<glm::mat4>> res(actors.size());
                for (size_t i = 0; i < actors.size(); ++i) {
                    res[i] = actors[i].GetComponent<AnimatorComponent>().AnimatorInstance->GetGlobalMatrices();
                }
                scene.OnRuntimeStop(nullptr);
                SceneAnimationSystem::SetForceSerialFootIKForTests(false);
                return res;
            };

            const auto sMats = runCohort(true);
            const auto pMats = runCohort(false);
            for (size_t i = 0; i < sMats.size(); ++i) {
                ok &= Check(sMats[i].size() == pMats[i].size() &&
                            std::memcmp(sMats[i].data(), pMats[i].data(), sMats[i].size() * sizeof(glm::mat4)) == 0,
                            "Serial vs Parallel Scene LocomotionWarping bit-for-bit identical");
            }

            // Codecs: SkeletalMeshComponent SkinningMode & LocomotionWarpingComponent round-trip
            const auto& codecs = ComponentCodecRegistry::Get();
            Scene srcScene, dstScene;
            auto srcEnt = srcScene.CreateEntity("CodecSrc");
            auto& smcSrc = srcEnt.AddComponent<SkeletalMeshComponent>();
            smcSrc.Skinning = SkinningMode::HybridLBSDQS;
            smcSrc.OverrideMeshSkinningMode = true;
            smcSrc.HybridDQSBlendFactor = 0.72f;
            auto& lwSrc = srcEnt.AddComponent<LocomotionWarpingComponent>();
            lwSrc.Config = cfg;
            lwSrc.UseExplicitVelocityOverride = true;
            lwSrc.ExplicitGroundVelocityWorld = glm::vec3(1.5f, 0.0f, 2.5f);

            auto dstEnt = dstScene.CreateEntity("CodecDst");
            for (const char* cname : { "SkeletalMeshComponent", "LocomotionWarpingComponent" }) {
                const auto reg = codecs.FindCodec(cname);
                ok &= Check(reg && reg->Codec, std::string("Codec registered for ") + cname);
                ComponentPropertyTree tree;
                ComponentWriteContext wctx{ srcScene.GetRegistry(), static_cast<entt::entity>(srcEnt), nullptr, false };
                ok &= Check(reg->Codec->WritePropertyTree(wctx, tree), cname);
                std::ostringstream oss;
                ok &= Check(reg->Codec->WriteYamlSection(wctx, tree, oss), cname);
                std::vector<std::string> lines;
                std::istringstream iss(oss.str());
                std::string ln;
                bool first = true;
                while (std::getline(iss, ln)) {
                    if (first && ln.find(':') != std::string::npos && ln.find("      ") != 0) { first = false; continue; }
                    first = false;
                    lines.push_back(ln);
                }
                ComponentPropertyTree parsed;
                ok &= Check(reg->Codec->ReadYamlLines(lines, parsed), cname);
                ComponentReadContext rctx{ dstScene.GetRegistry(), static_cast<entt::entity>(dstEnt), nullptr, false, nullptr };
                ok &= Check(reg->Codec->ReadPropertyTree(rctx, parsed), cname);
            }
            const auto& smcDst = dstEnt.GetComponent<SkeletalMeshComponent>();
            ok &= Check(smcDst.Skinning == SkinningMode::HybridLBSDQS &&
                        smcDst.OverrideMeshSkinningMode &&
                        std::abs(smcDst.HybridDQSBlendFactor - 0.72f) < 1e-4f,
                        "SkeletalMeshComponent SkinningMode + HybridDQSBlendFactor YAML round-trip");
            const auto& lwDst = dstEnt.GetComponent<LocomotionWarpingComponent>();
            ok &= Check(lwDst.UseExplicitVelocityOverride && lwDst.Config.Feet.size() == 2u &&
                        lwDst.Config.Feet[0].LockCurveName == "FootLock_L",
                        "LocomotionWarpingComponent YAML round-trip preserves Feet and curves");

            if (initHere) JobSystem::Shutdown();
        }

        return ok;
    }

    struct TwistCylinderBundle {
        SkeletalMeshData MeshData;
        std::shared_ptr<const SkeletalMesh> PublishedMesh;
        std::shared_ptr<RHI::RHISkinnedMesh> NativeMesh;
        std::shared_ptr<const RHI::RHISkinnedMeshView> NativeView;
        uint32_t MidRingStartVertex = 0u;
    };

    bool BuildTwistCylinderBundle(TwistCylinderBundle& out) {
        auto rig = std::make_shared<Skeleton>("TwistRig");
        const int b0 = rig->AddBone(MakeBone("Root", -1, glm::vec3(0.0f)));
        rig->AddBone(MakeBone("Top", b0, glm::vec3(0.0f, 0.8f, 0.0f)));
        FinalizeRig(*rig);

        SkeletalMeshData md;
        md.Name = "TwistCylinder";
        md.SkeletonRef = rig;

        constexpr int kSegs = 8;
        constexpr float kRadius = 0.25f;
        const float ys[3] = { 0.0f, 0.4f, 0.8f };
        const float w0s[3] = { 1.0f, 0.5f, 0.0f };
        out.MidRingStartVertex = static_cast<uint32_t>(kSegs);

        for (int ring = 0; ring < 3; ++ring) {
            for (int s = 0; s < kSegs; ++s) {
                const float ang = static_cast<float>(s) * (6.28318530718f / static_cast<float>(kSegs));
                const float cx = std::cos(ang);
                const float sz = std::sin(ang);
                SkeletalVertexUnpacked v{};
                v.Position = glm::vec3(cx * kRadius, ys[ring], sz * kRadius);
                v.Normal = glm::vec3(cx, 0.0f, sz);
                v.Tangent = glm::vec4(-sz, 0.0f, cx, 1.0f);
                v.TexCoord = glm::vec2(static_cast<float>(s) / kSegs, static_cast<float>(ring) * 0.5f);
                v.Color = glm::vec4(0.85f, 0.35f, 0.20f, 1.0f);
                v.JointIndices = glm::uvec4(0u, 1u, 0u, 0u);
                v.JointWeights = glm::vec4(w0s[ring], 1.0f - w0s[ring], 0.0f, 0.0f);
                md.Vertices.push_back(SkeletalVertex::FromUnpacked(v));
            }
        }
        for (int ring = 0; ring < 2; ++ring) {
            for (int s = 0; s < kSegs; ++s) {
                const uint32_t a = static_cast<uint32_t>(ring * kSegs + s);
                const uint32_t b = static_cast<uint32_t>(ring * kSegs + ((s + 1) % kSegs));
                const uint32_t c = static_cast<uint32_t>((ring + 1) * kSegs + s);
                const uint32_t d = static_cast<uint32_t>((ring + 1) * kSegs + ((s + 1) % kSegs));
                md.Indices.insert(md.Indices.end(), { a, b, d, a, d, c });
            }
        }
        md.Submeshes.push_back({ 0u, static_cast<uint32_t>(md.Indices.size()), 0u });
        md.MaterialSlots.push_back({ "Default", "Default", "" });
        glm::vec3 sc(0.0f); float sr = 0.0f;
        SkeletalMeshLODBuilder::ComputeBounds(md.Vertices, md.BoundsMin, md.BoundsMax, sc, sr);
        const auto cRes = SkeletalClusterBuilder::Build(md);
        if (!cRes.ErrorMessage.empty() || cRes.Data.Clusters.empty()) {
            return Check(false, "TwistCylinder SkeletalClusterBuilder failed: " + cRes.ErrorMessage);
        }
        md.ClusterData = std::make_shared<SkeletalClusterData>(cRes.Data);
        md.PreferredSkinningMode = SkinningMode::DualQuaternion;

        std::string diag;
        out.PublishedMesh = SkeletalMesh::Create(md, &diag);
        if (!out.PublishedMesh) return Check(false, "SkeletalMesh::Create failed: " + diag);
        out.MeshData = std::move(md);

        std::vector<RHI::RHISkinnedVertex3D> rhiVerts(out.MeshData.Vertices.size());
        std::memcpy(rhiVerts.data(), out.MeshData.Vertices.data(), out.MeshData.Vertices.size() * sizeof(RHI::RHISkinnedVertex3D));
        RHI::RHISkinnedSubmesh rSub{};
        rSub.IndexCount = static_cast<uint32_t>(out.MeshData.Indices.size());
        rSub.VertexCount = static_cast<uint32_t>(out.MeshData.Vertices.size());
        rSub.BoundingMin = out.MeshData.BoundsMin;
        rSub.BoundingMax = out.MeshData.BoundsMax;

        out.NativeMesh = std::make_shared<RHI::RHISkinnedMesh>();
        if (!out.NativeMesh->Init(rhiVerts, out.MeshData.Indices, { &rSub, 1u }, "M38TwistCyl")) return false;
        std::vector<uint8_t> scluBlob;
        if (!SkeletalClusterBuilder::PackGPUBlob(*out.MeshData.ClusterData, scluBlob) ||
            !out.NativeMesh->InitClusterMetadata(scluBlob, static_cast<uint32_t>(out.MeshData.ClusterData->Clusters.size()))) {
            return false;
        }
        out.NativeView = out.NativeMesh->CaptureView();
        return out.NativeView != nullptr;
    }

    bool TestDQSComputeAndForwardGPU(RHI::RHIDevice& device, const TwistCylinderBundle& cyl, const char* tag) {
        bool ok = true;

        // 180-degree Y-twist across midpoint vertices
        const glm::mat4 b0Mat(1.0f);
        const glm::mat4 b1Twist = glm::rotate(glm::mat4(1.0f), 3.14159265f, glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::mat4 b1NonUniScale = glm::scale(glm::mat4(1.0f), glm::vec3(1.5f, 1.0f, 0.8f));

        RHI::RHISkinningPalettePool palettePool;
        RHI::RHIMorphDeltaArena morphArena;
        ComputeSkinningArena computeArena;
        ok &= Check(palettePool.Init() && morphArena.Init(16u, "M38DQSDummyMorph") && computeArena.Init(device, 16u),
                    std::string(tag) + ": ComputeSkinningArena init failed");

        auto dispatchComputeTwist = [&](RHI::RHISkinningMode mode, float blend, const glm::mat4& secondBone, float& outMidRadius,
                                        glm::vec3& outTopVertPos, glm::vec3& outTopVertNormal, glm::vec3& outBoundSpan) {
            if (!palettePool.BeginFrame()) return false;
            const std::vector<RenderPackedBoneMatrix3x4> pal{ PackMat3x4(b0Mat), PackMat3x4(secondBone) };
            const auto palAlloc = palettePool.AppendActorPalette(
                std::span<const glm::vec4>(&pal[0].Row0, 6u),
                std::span<const glm::vec4>(&pal[0].Row0, 6u),
                2u, false, nullptr, nullptr, mode, blend);
            if (!palAlloc.Valid || !palettePool.FlushToGPU()) return false;

            RenderWorld w{};
            RenderSkinInstance sk{};
            sk.EntityID = 61u;
            sk.StableUUID = 0x38D01ull;
            sk.Visible = true;
            sk.EnableNaniteDeformation = true;
            sk.SkinningMode = static_cast<uint8_t>(mode);
            sk.HybridDQSBlendFactor = blend;
            sk.NativeMesh = cyl.NativeMesh;
            sk.NativeView = cyl.NativeView;
            sk.ActiveBoneCount = 2u;
            sk.BoneMatrices = { b0Mat, secondBone };
            sk.CurrPalette = pal;
            sk.PrevPalette = pal;
            w.Skins.push_back(sk);

            RHI::RHICommandBuffer cmd;
            ComputeSkinningFrameSlice slice{};
            std::vector<RHI::RHISkinPaletteAllocation> allocs{ palAlloc };
            if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
            if (!computeArena.PrepareFrame(w, allocs, palettePool.GetActivePaletteSRV(),
                                           palettePool.GetActiveDrawConstantsCBV(), 16u, slice,
                                           nullptr, {}, {}, nullptr, nullptr,
                                           morphArena.GetArenaSRV(), palettePool.GetActiveMorphWeightsSRV()) ||
                slice.ActiveSkinCount != 1u ||
                !computeArena.RecordComputeDispatches(cmd) || !cmd.End() || !cmd.Submit()) {
                return false;
            }
            const auto tok = device.GetLastSubmittedToken();
            palettePool.EndFrame(tok);
            computeArena.MarkSlotSubmitted(tok);
            if (!device.WaitIdle()) return false;

            const auto& sa = slice.SkinAllocations[0];
            outBoundSpan = sa.ConservativeLocalMax - sa.ConservativeLocalMin;
            std::vector<uint8_t> vbBytes;
            if (!computeArena.ReadbackDeformedSliceForTest(
                    sa.VertexByteOffset, static_cast<uint64_t>(sa.VertexCount) * sizeof(RHI::RHIVertex3D), vbBytes)) {
                return false;
            }
            const auto* verts = reinterpret_cast<const RHI::RHIVertex3D*>(vbBytes.data());
            const glm::vec3 mp = verts[cyl.MidRingStartVertex].Position;
            outMidRadius = std::hypot(mp.x, mp.z);
            outTopVertPos = verts[cyl.MidRingStartVertex + 8u].Position;
            outTopVertNormal = verts[cyl.MidRingStartVertex + 8u].Normal;
            return true;
        };

        float midR_LBS = 0.0f, midR_DQS = 0.0f, midR_Hyb = 0.0f, unusedR = 0.0f;
        glm::vec3 topPos, topNrm, spanLBS, spanDQS, spanHyb, spanScale;
        ok &= Check(dispatchComputeTwist(RHI::RHISkinningMode::LBS, 0.0f, b1Twist, midR_LBS, topPos, topNrm, spanLBS),
                    std::string(tag) + ": Compute LBS twist failed");
        ok &= Check(dispatchComputeTwist(RHI::RHISkinningMode::DualQuaternion, 1.0f, b1Twist, midR_DQS, topPos, topNrm, spanDQS),
                    std::string(tag) + ": Compute DQS twist failed");
        ok &= Check(dispatchComputeTwist(RHI::RHISkinningMode::HybridLBSDQS, 0.5f, b1Twist, midR_Hyb, topPos, topNrm, spanHyb),
                    std::string(tag) + ": Compute Hybrid twist failed");

        ok &= Check(midR_LBS < 0.02f && midR_DQS > 0.245f,
                    std::string(tag) + ": DQS must preserve 180-deg twist volume vs LBS collapse (LBS=" +
                    std::to_string(midR_LBS) + ", DQS=" + std::to_string(midR_DQS) + ")");
        ok &= Check(midR_Hyb > 0.10f && midR_Hyb < 0.15f,
                    std::string(tag) + ": Hybrid 0.5 blend yields intermediate twist radius (Hyb=" +
                    std::to_string(midR_Hyb) + ")");
        ok &= Check(glm::all(glm::greaterThan(spanDQS, spanLBS)),
                    std::string(tag) + ": Conservative DQS local bounds expand cleanly over LBS bounds");

        // Non-uniform scale check in Compute DQS
        ok &= Check(dispatchComputeTwist(RHI::RHISkinningMode::DualQuaternion, 1.0f, b1NonUniScale, unusedR, topPos, topNrm, spanScale),
                    std::string(tag) + ": Compute DQS non-uniform scale failed");
        ok &= Check(glm::length(topPos - glm::vec3(0.25f * 1.5f, 0.8f, 0.0f)) < 1e-3f &&
                    std::abs(glm::length(topNrm) - 1.0f) < 1e-3f,
                    std::string(tag) + ": Compute DQS non-uniform scale preserves exact position and unit normal");

        computeArena.Shutdown();
        morphArena.Shutdown();
        palettePool.Shutdown();

        // Forward+ (ForwardPBR + CascadedShadowDepth + Velocity) + ObjectPicker LBS vs DQS parity
        constexpr uint32_t kW = 128u, kH = 128u;
        ScopedSceneRenderer ssr{ &device, {} };
        RHIObjectPicker picker;
        ok &= Check(ssr.Ren.Init(device, false) && picker.Init(device), std::string(tag) + ": RHISceneRenderer/Picker init failed");
        if (!ok) return false;
        picker.Resize(kW, kH);

        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M38DQSCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        ok &= Check(col.Init(colDesc) && dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M38DQSDep")),
                    std::string(tag) + ": Forward RT init failed");
        auto vt = std::make_shared<RHI::RHIViewTargets>();
        RHI::RHIViewTargetDesc vtd{};
        vtd.Width = kW; vtd.Height = kH; vtd.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
        vtd.DepthFormat = RHI::RHITextureFormat::D32_FLOAT; vtd.HistoryCount = 2u; vtd.OwnPrimary = false;
        vtd.EnableVelocity = true;
        ok &= Check(vt->Configure(vtd, &col, &dep), std::string(tag) + ": ViewTargets configure failed");

        PerspectiveCamera cam;
        cam.SetPerspective(45.0f, 1.0f, 0.1f, 50.0f);
        cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 0.4f, 1.4f), glm::vec3(0.0f, 0.4f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 0.4f, 1.4f));

        SceneRenderSettings st = TestSupport::MakeMinimalRenderSettings();
        st.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        st.EnableShadows = true;
        st.EnableTAA = true;

        RenderMaterialData mat{};
        mat.AlbedoColor = { 0.85f, 0.35f, 0.2f, 1.0f };
        mat.Roughness = 0.55f;

        auto renderSkin = [&](uint8_t mode, float blend, std::vector<uint32_t>& outPx, uint32_t& outWaistPickID) {
            RenderWorld w{};
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.2f, 0.5f, 1.0f));
            sun.Intensity = 3.0f;
            sun.CastsShadows = true;
            w.DirectionalLight = sun;

            RenderSkinInstance sk{};
            sk.EntityID = 888u;
            sk.StableUUID = 0x38D08ull;
            sk.Visible = true;
            sk.CastsShadows = true;
            sk.EnableNaniteDeformation = false;
            sk.SkinningMode = mode;
            sk.HybridDQSBlendFactor = blend;
            sk.RoutePolicy = SkinningRoutePolicy::VertexShader;
            sk.NativeMesh = cyl.NativeMesh;
            sk.NativeView = cyl.NativeView;
            sk.ActiveBoneCount = 2u;
            sk.BoneMatrices = { b0Mat, b1Twist };
            sk.CurrPalette = { PackMat3x4(b0Mat), PackMat3x4(b1Twist) };
            sk.PrevPalette = sk.CurrPalette;
            sk.SubmeshMaterials = { mat };
            w.Skins.push_back(std::move(sk));

            ssr.Ren.RenderWorldView(w, cam, &col, &dep, st, nullptr, vt, true);
            if (!device.WaitIdle() || !ssr.Ren.WasLastRenderSuccessful()) return false;
            if (!ReadbackTexture(device, col, RHI::RHIResourceLayout::ShaderResource, outPx)) return false;

            picker.RenderPickingPass(w, cam, kW, kH);
            outWaistPickID = picker.ReadPixel(kW / 2u, kH / 2u);
            return true;
        };

        std::vector<uint32_t> pxLBS, pxDQS, pxHyb;
        uint32_t pickLBS = 0u, pickDQS = 0u, pickHyb = 0u;
        ok &= Check(renderSkin(0u, 0.0f, pxLBS, pickLBS), std::string(tag) + ": Forward+ LBS failed");
        ok &= Check(renderSkin(1u, 1.0f, pxDQS, pickDQS), std::string(tag) + ": Forward+ DQS failed");
        ok &= Check(renderSkin(2u, 0.5f, pxHyb, pickHyb), std::string(tag) + ": Forward+ Hybrid failed");

        uint64_t diffPixels = 0ull;
        for (size_t i = 0; i < pxLBS.size() && i < pxDQS.size(); ++i) {
            if (pxLBS[i] != pxDQS[i]) ++diffPixels;
        }
        ok &= Check(pickDQS == 888u, std::string(tag) + ": ObjectPicker must hit twisted DQS cylinder waist");
        ok &= Check(diffPixels > 100ull,
                    std::string(tag) + ": Forward+ rendered pixels differ visibly between LBS and DQS (diff=" +
                    std::to_string(diffPixels) + ")");

        std::cout << (ok ? "[PASS] " : "[FAIL] ") << tag << ": DQS + Hybrid Compute & Forward+ parity verified\n";
        return ok;
    }

    bool RunGPUBackend(RHI::RHIType backend) {
        const char* tag = (backend == RHI::RHIType::Direct3D12) ? "Direct3D12" : "Vulkan";
#if defined(KITE_SOURCE_DIR)
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
#else
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory("Engine/Resources/Shaders");
#endif
        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping GPU checks.\n";
            return true;
        }
        struct DevGuard {
            ~DevGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } devGuard;

        if (!RHI::RHIShaderCompiler::Get().IsInitialized() &&
            !Check(RHI::RHIShaderCompiler::Get().Init(), "RHIShaderCompiler::Init failed")) {
            return false;
        }

        const uint64_t valBefore = RHI::GetRHIValidationErrorCount();
        bool ok = true;
        TwistCylinderBundle cyl{};
        ok &= Check(BuildTwistCylinderBundle(cyl), std::string(tag) + ": BuildTwistCylinderBundle failed");
        if (ok) {
            ok &= TestDQSComputeAndForwardGPU(device, cyl, tag);
        }
        cyl = {};
        const uint64_t valAfter = RHI::GetRHIValidationErrorCount();
        ok &= Check(valAfter == valBefore,
                    std::string(tag) + ": RHI validation errors detected (" + std::to_string(valAfter - valBefore) + ")");
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    std::cout << std::unitbuf;
    bool runCPU = true;
    bool runGPU = true;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--cpu-only") {
            runCPU = true;
            runGPU = false;
        } else if (arg == "--gpu") {
            runCPU = false;
            runGPU = true;
        }
    }

    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string subErr;
    if (!subsystems.InitAll(&subErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << subErr << "\n";
        return 1;
    }

    struct LocalJobGuard {
        bool Active = false;
        ~LocalJobGuard() {
            if (Active && JobSystem::IsInitialized()) {
                JobSystem::Shutdown();
            }
        }
    } jobGuard;
    if (!JobSystem::IsInitialized()) {
        JobSystem::Init(8u);
        jobGuard.Active = true;
    }

    bool ok = true;
    if (runCPU) {
        ok &= TestDQSPalettePackingCPU();
        ok &= TestLocomotionWarpingCPUAndLWC();
    }
    if (ok && runGPU) {
        ok &= RunGPUBackend(RHI::RHIType::Direct3D12);
        ok &= RunGPUBackend(RHI::RHIType::Vulkan);
    }

    subsystems.ShutdownAll();
    MemoryTelemetryRegistry::Get().Shutdown();

    std::cout << (ok ? "=== KiteM38DQSAndLocomotionWarpingTests PASSED ===\n"
                     : "=== KiteM38DQSAndLocomotionWarpingTests FAILED ===\n");
    return ok ? 0 : 1;
}
