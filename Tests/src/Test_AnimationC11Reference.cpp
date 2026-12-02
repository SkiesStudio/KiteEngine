#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/AnimationIK.hpp>
#include <Kite/AnimationResources.hpp>
#include <Kite/AnimationRetargeter.hpp>
#include <Kite/AnimationSceneBinding.hpp>
#include <Kite/Animator.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/CompiledControllerProgram.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Material.hpp>
#include <Kite/Package.hpp>
#include <Kite/Path.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneAnimationSystem.hpp>
#include <Kite/SceneCharacterBridge.hpp>
#include <Kite/SceneEventBus.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/Skeleton.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

using namespace Kite;

namespace {

#define C11_CHECK(cond, msg)                                                                                          \
    do {                                                                                                              \
        if (!(cond)) {                                                                                                \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";                           \
            return false;                                                                                             \
        }                                                                                                             \
    } while (0)

    struct TempDirCleanup {
        std::filesystem::path Path;
        bool KeepOnExit = true;
        ~TempDirCleanup() {
            if (!KeepOnExit && !Path.empty()) {
                std::error_code ec;
                std::filesystem::remove_all(Path, ec);
            }
        }
    };

    struct AssetStateGuard {
        std::filesystem::path PrevAssetDir = FileSystem::GetAssetDirectory();
        ~AssetStateGuard() {
            FileSystem::UnmountPackage();
            AssetManager::Shutdown();
            if (!PrevAssetDir.empty()) {
                FileSystem::SetAssetDirectory(PrevAssetDir);
            }
        }
    };

    struct JobGuard {
        explicit JobGuard(uint32_t threads = 2u) { JobSystem::Init(threads); }
        ~JobGuard() { JobSystem::Shutdown(); }
    };

    bool Near(float a, float b, float eps = 1e-3f) {
        return std::abs(a - b) <= eps;
    }

    bool Near(const glm::vec3& a, const glm::vec3& b, float eps = 1e-3f) {
        return glm::length(a - b) <= eps;
    }

    std::string ToLowerCopy(std::string s) {
        for (char& c : s) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return s;
    }

    std::string ReadWholeText(const std::filesystem::path& p) {
        std::ifstream in(p, std::ios::binary);
        if (!in) return {};
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    bool WriteStubFile(const std::filesystem::path& p, const std::string& content) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        return out.good();
    }

    bool SaveSolidEmissiveMaterial(const std::filesystem::path& path, const std::string& name, const glm::vec3& rgb) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        Material mat(name);
        mat.SetSurfaceType(SurfaceType::Opaque);
        mat.SetCullMode(CullMode::None);
        mat.SetAlbedoColor(glm::vec4(rgb, 1.0f));
        mat.SetEmissionColor(rgb);
        mat.SetEmissionIntensity(1.0f);
        mat.SetRoughness(0.95f);
        mat.SetMetallic(0.0f);
        return mat.Save(path);
    }

    void AppendXYQuad(SkeletalMeshData& geo,
                      float minX, float maxX,
                      float minY, float maxY,
                      uint32_t jointIdx,
                      uint32_t slotIdx) {
        const uint32_t baseVert = static_cast<uint32_t>(geo.Vertices.size());
        const uint32_t firstIdx = static_cast<uint32_t>(geo.Indices.size());
        const glm::vec3 corners[4] = {
            { minX, minY, 0.0f },
            { maxX, minY, 0.0f },
            { maxX, maxY, 0.0f },
            { minX, maxY, 0.0f }
        };
        const glm::vec2 uvs[4] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
        for (int c = 0; c < 4; ++c) {
            SkeletalVertex v;
            v.Position = corners[c];
            v.Normal = glm::vec3(0.0f, 0.0f, 1.0f);
            v.TexCoord = uvs[c];
            v.Color = glm::vec4(1.0f);
            v.AddBoneData(jointIdx, 1.0f);
            v.NormalizeWeights(0);
            geo.Vertices.push_back(v);
        }
        geo.Indices.insert(geo.Indices.end(), {
            baseVert + 0u, baseVert + 1u, baseVert + 2u,
            baseVert + 0u, baseVert + 2u, baseVert + 3u
        });
        geo.Submeshes.push_back({ firstIdx, 6u, slotIdx });
    }

    Bone MakeBindBone(int id, const char* name, int parentId, const glm::vec3& pos,
                      const glm::quat& rot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f)) {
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

    struct C11FixtureInfo {
        std::filesystem::path AuthoringRoot;
        std::filesystem::path SourceRetargetDir;
        std::filesystem::path ProjectPath;
        std::filesystem::path AssetsDir;
        std::filesystem::path ScenePath;
        std::filesystem::path HeroAssemblyPath;

        SkeletonDefinition HeroRigDef;
        SkeletalMeshDefinition HeroMeshDef;
        AnimatorControllerDefinition HeroCtrlDef;
        SkeletonDefinition SrcBotRigDef;
        AnimationClipDefinition SrcBotClipDef;
        SkeletonDefinition CompanionRigDef;
        SkeletalMeshDefinition CompanionMeshDef;
        AnimationRetargetProfileDefinition RetargetProfileDef;
        AnimationClipDefinition CompanionBakedClipDef;
        AnimatorControllerDefinition CompanionCtrlDef;
    };

    bool AuthorHeroAssets(const std::filesystem::path& assets, C11FixtureInfo& out) {
        // 12-bone humanoid rig: FootL / FootR soles sit at bind Y = 0.10 - 0.10 = 0.00 (flush on CharacterController base).
        auto& rig = out.HeroRigDef;
        rig.Id = "rig-c11-hero";
        rig.Name = "RefHeroSkeleton";
        rig.Bones = {
            MakeBindBone(0,  "Root",   -1, {  0.00f,  0.00f, 0.0f }),
            MakeBindBone(1,  "Pelvis",  0, {  0.00f,  1.00f, 0.0f }),
            MakeBindBone(2,  "Spine",   1, {  0.00f,  0.20f, 0.0f }), // bind (0, 1.20, 0)
            MakeBindBone(3,  "Chest",   2, {  0.00f,  0.25f, 0.0f }), // bind (0, 1.45, 0)
            MakeBindBone(4,  "Head",    3, {  0.00f,  0.25f, 0.0f }), // bind (0, 1.70, 0)
            MakeBindBone(5,  "HandR",   3, {  0.65f, -0.05f, 0.0f }), // bind (0.65, 1.40, 0)
            MakeBindBone(6,  "ThighL",  1, { -0.20f,  0.00f, 0.0f }),
            MakeBindBone(7,  "ShinL",   6, {  0.00f, -0.45f, 0.0f }),
            MakeBindBone(8,  "FootL",   7, {  0.00f, -0.45f, 0.0f }),
            MakeBindBone(9,  "ThighR",  1, { +0.20f,  0.00f, 0.0f }),
            MakeBindBone(10, "ShinR",   9, {  0.00f, -0.45f, 0.0f }),
            MakeBindBone(11, "FootR",  10, {  0.00f, -0.45f, 0.0f })
        };
        Skeleton skel(rig.Name);
        for (const auto& b : rig.Bones) skel.AddBone(b);
        C11_CHECK(skel.ComputeInverseBindMatrices(), "Computed RefHero inverse bind matrices");
        rig.Bones = skel.GetBones();
        rig.CompatibilitySignature = SkeletonDefinition::ComputeSignature(rig.Bones);

        std::string err;
        C11_CHECK(AnimationAssetCodec::SaveSkeleton((assets / "anim/RefHero_Skeleton.kiteasset").generic_string(), rig, &err),
                  ("Saved RefHero_Skeleton.kiteasset: " + err).c_str());

        // 2-slot 96B .skelgeom v3: slot_body (Red on Spine #2) + slot_gear (Green on HandR #5)
        SkeletalMeshData geo;
        geo.Name = "RefHeroGeo";
        geo.MaterialSlots = {
            { "slot_body", "Body", "materials/M_RefRed.kiteasset" },
            { "slot_gear", "Gear", "materials/M_RefGreen.kiteasset" }
        };
        AppendXYQuad(geo, -0.50f, +0.20f, +0.95f, +1.45f, 2u, 0u); // Spine quad: center local (-0.15, 1.20)
        AppendXYQuad(geo, +0.35f, +0.95f, +1.15f, +1.65f, 5u, 1u); // HandR quad: center local (+0.65, 1.40)
        geo.ComputeTangents();
        geo.ComputeJointInfluenceBounds();
        C11_CHECK(AnimationAssetCodec::BakeSkeletalMeshGeometry(
                      (assets / "anim/RefHero_Geo.skelgeom").generic_string(),
                      geo, rig.CompatibilitySignature, &err),
                  ("Baked RefHero_Geo.skelgeom: " + err).c_str());

        out.HeroMeshDef.Id = "mesh-c11-hero";
        out.HeroMeshDef.Name = "RefHeroMesh";
        out.HeroMeshDef.SkeletonRef = "anim/RefHero_Skeleton.kiteasset";
        out.HeroMeshDef.GeometryRef = "anim/RefHero_Geo.skelgeom";
        out.HeroMeshDef.SourceImportPath = "raw/hero.fbx"; // EditorOnly provenance
        out.HeroMeshDef.MaterialSlots = geo.MaterialSlots;
        C11_CHECK(AnimationAssetCodec::SaveSkeletalMesh(
                      (assets / "anim/RefHero_Mesh.kiteasset").generic_string(),
                      out.HeroMeshDef, &err),
                  ("Saved RefHero_Mesh.kiteasset: " + err).c_str());

        auto saveClip = [&](const AnimationClipDefinition& def, const std::string& relPath) -> bool {
            std::string cErr;
            C11_CHECK(AnimationAssetCodec::SaveAnimationClip((assets / relPath).generic_string(), def, &cErr),
                      ("Saved " + relPath + ": " + cErr).c_str());
            return true;
        };

        // Idle clip: holds Spine Y at -1.00 (deltaY=-1.20) through t=0.26s, transitions by t=0.33s to +0.60 (deltaY=+0.40).
        {
            AnimationClipDefinition idle;
            idle.Id = "clip-hero-idle";
            idle.Name = "RefHero_Idle";
            idle.SkeletonRef = "anim/RefHero_Skeleton.kiteasset";
            idle.CompatibilitySignature = rig.CompatibilitySignature;
            idle.Duration = 1.60f;
            idle.FrameRate = 30.0f;
            AnimationChannel spineCh;
            spineCh.BoneName = "Spine";
            spineCh.Positions = {
                { 0.00f, { 0.0f, -1.00f, 0.0f } },
                { 0.26f, { 0.0f, -1.00f, 0.0f } },
                { 0.33f, { 0.0f, +0.60f, 0.0f } },
                { 1.60f, { 0.0f, +0.60f, 0.0f } }
            };
            idle.Channels.push_back(std::move(spineCh));
            idle.Curves.push_back({ "c-glow", "WeaponGlow", AnimationInterpolation::Linear,
                                    { { 0.0f, 0.2f }, { 1.60f, 1.0f } } });
            C11_CHECK(saveClip(idle, "anim/RefHero_Idle.kiteasset"), "Saved Idle clip");
        }

        // Walk clip with RootMotion + SyncMarker + FloatCurve
        {
            AnimationClipDefinition walk;
            walk.Id = "clip-hero-walk";
            walk.Name = "RefHero_Walk";
            walk.SkeletonRef = "anim/RefHero_Skeleton.kiteasset";
            walk.CompatibilitySignature = rig.CompatibilitySignature;
            walk.Duration = 1.00f;
            walk.FrameRate = 30.0f;
            walk.RootMotion.Mode = RootMotionMode::RootBone;
            walk.RootMotion.ExtractTranslationX = true;
            walk.RootMotion.ExtractTranslationZ = true;
            AnimationChannel rootCh;
            rootCh.BoneName = "Root";
            rootCh.Positions = { { 0.0f, { 0.0f, 0.0f, 0.0f } }, { 1.0f, { 0.0f, 0.0f, 1.5f } } };
            walk.Channels.push_back(std::move(rootCh));
            walk.SyncMarkers = { { "sm-step-l", "LeftPlant", 0.25f }, { "sm-step-r", "RightPlant", 0.75f } };
            walk.Curves.push_back({ "c-walk-glow", "WeaponGlow", AnimationInterpolation::Linear,
                                    { { 0.0f, 0.5f }, { 1.0f, 1.5f } } });
            C11_CHECK(saveClip(walk, "anim/RefHero_Walk.kiteasset"), "Saved Walk clip");
        }

        // Run clip with RootMotion + SyncMarker
        {
            AnimationClipDefinition run;
            run.Id = "clip-hero-run";
            run.Name = "RefHero_Run";
            run.SkeletonRef = "anim/RefHero_Skeleton.kiteasset";
            run.CompatibilitySignature = rig.CompatibilitySignature;
            run.Duration = 1.00f;
            run.FrameRate = 30.0f;
            run.RootMotion.Mode = RootMotionMode::RootBone;
            run.RootMotion.ExtractTranslationX = true;
            run.RootMotion.ExtractTranslationZ = true;
            AnimationChannel rootCh;
            rootCh.BoneName = "Root";
            rootCh.Positions = { { 0.0f, { 0.0f, 0.0f, 0.0f } }, { 1.0f, { 0.0f, 0.0f, 3.0f } } };
            run.Channels.push_back(std::move(rootCh));
            run.SyncMarkers = { { "sm-run-l", "LeftPlant", 0.20f }, { "sm-run-r", "RightPlant", 0.70f } };
            C11_CHECK(saveClip(run, "anim/RefHero_Run.kiteasset"), "Saved Run clip");
        }

        // StrafeRight clip for 2D BlendSpace
        {
            AnimationClipDefinition strafe;
            strafe.Id = "clip-hero-strafe";
            strafe.Name = "RefHero_Strafe";
            strafe.SkeletonRef = "anim/RefHero_Skeleton.kiteasset";
            strafe.CompatibilitySignature = rig.CompatibilitySignature;
            strafe.Duration = 1.00f;
            strafe.FrameRate = 30.0f;
            strafe.RootMotion.Mode = RootMotionMode::RootBone;
            strafe.RootMotion.ExtractTranslationX = true;
            strafe.RootMotion.ExtractTranslationZ = true;
            AnimationChannel rootCh;
            rootCh.BoneName = "Root";
            rootCh.Positions = { { 0.0f, { 0.0f, 0.0f, 0.0f } }, { 1.0f, { 1.2f, 0.0f, 0.0f } } };
            strafe.Channels.push_back(std::move(rootCh));
            C11_CHECK(saveClip(strafe, "anim/RefHero_Strafe.kiteasset"), "Saved Strafe clip");
        }

        // UpperAim layer clip: targets Head only so lower-body Spine & FootIK remain undisturbed.
        {
            AnimationClipDefinition aim;
            aim.Id = "clip-hero-aim";
            aim.Name = "RefHero_UpperAim";
            aim.SkeletonRef = "anim/RefHero_Skeleton.kiteasset";
            aim.CompatibilitySignature = rig.CompatibilitySignature;
            aim.Duration = 1.00f;
            aim.FrameRate = 30.0f;
            AnimationChannel headCh;
            headCh.BoneName = "Head";
            const glm::quat rotHead = glm::angleAxis(glm::radians(30.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            headCh.Rotations = { { 0.0f, rotHead }, { 1.0f, rotHead } };
            aim.Channels.push_back(std::move(headCh));
            C11_CHECK(saveClip(aim, "anim/RefHero_UpperAim.kiteasset"), "Saved UpperAim clip");
        }

        // Reload one-shot action clip emitting gameplay event "MagInserted" at t=0.10s
        {
            AnimationClipDefinition reload;
            reload.Id = "clip-hero-reload";
            reload.Name = "RefHero_Reload";
            reload.SkeletonRef = "anim/RefHero_Skeleton.kiteasset";
            reload.CompatibilitySignature = rig.CompatibilitySignature;
            reload.Duration = 0.60f;
            reload.FrameRate = 30.0f;
            AnimationChannel headCh;
            headCh.BoneName = "Head";
            const glm::quat tilt = glm::angleAxis(glm::radians(-20.0f), glm::vec3(1.0f, 0.0f, 0.0f));
            headCh.Rotations = { { 0.0f, tilt }, { 0.60f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) } };
            reload.Channels.push_back(std::move(headCh));
            reload.Events = { { "ev-mag", "MagInserted", 0.10f, "rifle_mag", 1.0f, 7, "HandR" } };
            C11_CHECK(saveClip(reload, "anim/RefHero_Reload.kiteasset"), "Saved Reload clip");
        }

        // Integrated AnimatorController: Idle + Locomotion1D + Strafe2D + Inertialize + UpperAimLayer + Reload action
        {
            auto& ctrl = out.HeroCtrlDef;
            ctrl.Id = "ctrl-c11-hero";
            ctrl.Name = "RefHeroController";
            ctrl.SkeletonRef = "anim/RefHero_Skeleton.kiteasset";
            ctrl.CompatibilitySignature = rig.CompatibilitySignature;
            ctrl.EntryStateId = "s-idle";

            ctrl.Parameters = {
                { "p-speed",   "MoveSpeed",      AnimatorParameterType::Float, 0.0f, 0.0f },
                { "p-strafex", "StrafeX",        AnimatorParameterType::Float, 0.0f, 0.0f },
                { "p-strafey", "StrafeY",        AnimatorParameterType::Float, 0.0f, 0.0f },
                { "p-strafe",  "StrafeMode",     AnimatorParameterType::Bool,  false, 0.0f },
                { "p-aimw",    "UpperAimWeight", AnimatorParameterType::Float, 1.0f, 0.0f }
            };

            StateDefinition sIdle;
            sIdle.Id = "s-idle";
            sIdle.Name = "Idle";
            sIdle.NodeType = AnimationNodeType::Clip;
            sIdle.MotionAssetRef = "anim/RefHero_Idle.kiteasset";
            sIdle.Loop = false;

            StateDefinition sLoco;
            sLoco.Id = "s-loco";
            sLoco.Name = "Locomotion1D";
            sLoco.NodeType = AnimationNodeType::BlendSpace1D;
            sLoco.BlendParameterX = "MoveSpeed";
            sLoco.Loop = true;
            sLoco.BlendPoints = {
                { 0.0f, "anim/RefHero_Walk.kiteasset", "bp-walk", { 0.0f, 0.0f } },
                { 1.0f, "anim/RefHero_Run.kiteasset",  "bp-run",  { 1.0f, 0.0f } }
            };

            StateDefinition sStrafe;
            sStrafe.Id = "s-strafe";
            sStrafe.Name = "Strafe2D";
            sStrafe.NodeType = AnimationNodeType::BlendSpace2D;
            sStrafe.BlendParameterX = "StrafeX";
            sStrafe.BlendParameterY = "StrafeY";
            sStrafe.Loop = true;
            sStrafe.BlendPoints = {
                { 0.0f, "anim/RefHero_Walk.kiteasset",   "bp2-fwd",   { 0.0f, 1.0f } },
                { 0.0f, "anim/RefHero_Strafe.kiteasset", "bp2-right", { 1.0f, 0.0f } },
                { 0.0f, "anim/RefHero_Run.kiteasset",    "bp2-run",   { 0.0f, 2.0f } }
            };

            ctrl.States = { sIdle, sLoco, sStrafe };

            TransitionDefinition trIdleLoco;
            trIdleLoco.Id = "tr-idle-loco";
            trIdleLoco.FromState = "s-idle";
            trIdleLoco.ToState = "s-loco";
            trIdleLoco.CrossfadeSeconds = 0.08f;
            trIdleLoco.BlendMode = TransitionBlendMode::Inertialize;
            trIdleLoco.ConditionGroups = { { { { "p-speed", ConditionOperator::Greater, 0.1f } } } };

            TransitionDefinition trLocoStrafe;
            trLocoStrafe.Id = "tr-loco-strafe";
            trLocoStrafe.FromState = "s-loco";
            trLocoStrafe.ToState = "s-strafe";
            trLocoStrafe.CrossfadeSeconds = 0.08f;
            trLocoStrafe.BlendMode = TransitionBlendMode::Inertialize;
            trLocoStrafe.ConditionGroups = { { { { "p-strafe", ConditionOperator::IsTrue, true } } } };

            ctrl.Transitions = { trIdleLoco, trLocoStrafe };

            AvatarMaskDefinition headMask;
            headMask.Id = "mask-head";
            headMask.Name = "UpperHeadMask";
            headMask.DefaultIncluded = false;
            headMask.BoneWeights = { { "Head", 1.0f } };
            ctrl.Masks = { headMask };

            AnimationLayerDefinition aimLayer;
            aimLayer.Id = "layer-aim";
            aimLayer.Name = "UpperAimLayer";
            aimLayer.Mode = AnimationLayerMode::Override;
            aimLayer.DefaultWeight = 1.0f;
            aimLayer.WeightParameter = "UpperAimWeight";
            aimLayer.MaskId = "mask-head";
            aimLayer.ClipRef = "anim/RefHero_UpperAim.kiteasset";
            aimLayer.Loop = true;
            aimLayer.EmitGameplayEvents = false;
            ctrl.Layers = { aimLayer };

            OneShotActionDefinition reloadAction;
            reloadAction.Id = "act-reload";
            reloadAction.Name = "Reload";
            reloadAction.ClipRef = "anim/RefHero_Reload.kiteasset";
            reloadAction.MaskId = "mask-head";
            reloadAction.Priority = 10;
            reloadAction.FadeInSeconds = 0.04f;
            reloadAction.FadeOutSeconds = 0.05f;
            reloadAction.EmitGameplayEvents = true;
            reloadAction.FadeMode = TransitionBlendMode::Inertialize;
            ctrl.Actions = { reloadAction };

            C11_CHECK(AnimationAssetCodec::SaveAnimatorController(
                          (assets / "anim/RefHero_Controller.kiteasset").generic_string(),
                          ctrl, &err),
                      ("Saved RefHero_Controller.kiteasset: " + err).c_str());
        }
        return true;
    }

    bool AuthorCompanionRetargetAssets(const std::filesystem::path& sourceDir,
                                       const std::filesystem::path& assets,
                                       C11FixtureInfo& out) {
        std::error_code ec;
        std::filesystem::create_directories(sourceDir, ec);
        std::string err;

        // Dissimilar authoring source rig & clip strictly OUTSIDE assets/ (never packaged!)
        auto& srcRig = out.SrcBotRigDef;
        srcRig.Id = "rig-c11-srcbot";
        srcRig.Name = "SrcBot";
        srcRig.Bones = {
            MakeBindBone(0, "Hips",  -1, { 0.0f, 0.0f, 0.0f }),
            MakeBindBone(1, "Chest",  0, { 0.0f, 1.0f, 0.0f })
        };
        Skeleton srcSkel(srcRig.Name);
        for (const auto& b : srcRig.Bones) srcSkel.AddBone(b);
        C11_CHECK(srcSkel.ComputeInverseBindMatrices(), "Computed SrcBot inverse bind matrices");
        srcRig.Bones = srcSkel.GetBones();
        srcRig.CompatibilitySignature = SkeletonDefinition::ComputeSignature(srcRig.Bones);
        C11_CHECK(AnimationAssetCodec::SaveSkeleton((sourceDir / "SrcBot_Skeleton.kiteasset").generic_string(), srcRig, &err),
                  ("Saved SrcBot_Skeleton.kiteasset: " + err).c_str());

        auto& srcClip = out.SrcBotClipDef;
        srcClip.Id = "clip-c11-srcbot";
        srcClip.Name = "SrcBot_StrideDown";
        srcClip.SkeletonRef = (sourceDir / "SrcBot_Skeleton.kiteasset").generic_string();
        srcClip.CompatibilitySignature = srcRig.CompatibilitySignature;
        srcClip.Duration = 0.80f;
        srcClip.FrameRate = 30.0f;
        {
            AnimationChannel hipsCh;
            hipsCh.BoneName = "Hips";
            hipsCh.Positions = {
                { 0.00f, { 0.0f,  0.00f, 0.0f } },
                { 0.26f, { 0.0f,  0.00f, 0.0f } },
                { 0.33f, { 0.0f, -1.40f, 0.0f } },
                { 0.80f, { 0.0f, -1.40f, 0.0f } }
            };
            AnimationChannel chestCh;
            chestCh.BoneName = "Chest";
            const glm::quat tilt = glm::angleAxis(glm::radians(20.0f), glm::vec3(0.0f, 0.0f, 1.0f));
            chestCh.Rotations = {
                { 0.00f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) },
                { 0.26f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) },
                { 0.33f, tilt },
                { 0.80f, tilt }
            };
            srcClip.Channels = { std::move(hipsCh), std::move(chestCh) };
            srcClip.Curves = { { "c-ret-pulse", "RetargetPulse", AnimationInterpolation::Linear,
                                 { { 0.0f, 0.0f }, { 0.80f, 1.0f } } } };
        }
        C11_CHECK(AnimationAssetCodec::SaveAnimationClip((sourceDir / "SrcBot_Motion.kiteasset").generic_string(), srcClip, &err),
                  ("Saved SrcBot_Motion.kiteasset: " + err).c_str());

        // Companion dissimilar target rig in assets/anim/: 4 bones, 1.4x bone length + rotated rest pose + unmapped CompCape!
        auto& compRig = out.CompanionRigDef;
        compRig.Id = "rig-c11-companion";
        compRig.Name = "CompanionRig";
        const glm::quat spineRestRot = glm::angleAxis(glm::radians(25.0f), glm::vec3(0.0f, 0.0f, 1.0f));
        compRig.Bones = {
            MakeBindBone(0, "CompRoot",  -1, { 0.0f,  0.00f,  0.0f }),
            MakeBindBone(1, "CompSpine",  0, { 0.0f,  1.40f,  0.0f }, spineRestRot),
            MakeBindBone(2, "CompArm",    1, { 0.65f, 0.00f,  0.0f }),
            MakeBindBone(3, "CompCape",   1, { 0.0f,  0.30f, -0.30f })
        };
        Skeleton compSkel(compRig.Name);
        for (const auto& b : compRig.Bones) compSkel.AddBone(b);
        C11_CHECK(compSkel.ComputeInverseBindMatrices(), "Computed CompanionRig inverse bind matrices");
        compRig.Bones = compSkel.GetBones();
        compRig.CompatibilitySignature = SkeletonDefinition::ComputeSignature(compRig.Bones);
        C11_CHECK(AnimationAssetCodec::SaveSkeleton((assets / "anim/Companion_Skeleton.kiteasset").generic_string(), compRig, &err),
                  ("Saved Companion_Skeleton.kiteasset: " + err).c_str());

        // Companion 2-slot 96B .skelgeom v3: slot_core (Blue) + slot_fin (Yellow) weighted on CompRoot
        SkeletalMeshData geo;
        geo.Name = "CompanionGeo";
        geo.MaterialSlots = {
            { "slot_core", "Core", "materials/M_CompBlue.kiteasset" },
            { "slot_fin",  "Fin",  "materials/M_CompYellow.kiteasset" }
        };
        AppendXYQuad(geo, -0.55f, -0.05f, -0.45f, +0.45f, 0u, 0u); // Blue left quad
        AppendXYQuad(geo, +0.05f, +0.55f, -0.45f, +0.45f, 0u, 1u); // Yellow right quad
        geo.ComputeTangents();
        geo.ComputeJointInfluenceBounds();
        C11_CHECK(AnimationAssetCodec::BakeSkeletalMeshGeometry(
                      (assets / "anim/Companion_Geo.skelgeom").generic_string(),
                      geo, compRig.CompatibilitySignature, &err),
                  ("Baked Companion_Geo.skelgeom: " + err).c_str());

        out.CompanionMeshDef.Id = "mesh-c11-companion";
        out.CompanionMeshDef.Name = "CompanionMesh";
        out.CompanionMeshDef.SkeletonRef = "anim/Companion_Skeleton.kiteasset";
        out.CompanionMeshDef.GeometryRef = "anim/Companion_Geo.skelgeom";
        out.CompanionMeshDef.SourceImportPath = "raw/companion.gltf"; // EditorOnly
        out.CompanionMeshDef.MaterialSlots = geo.MaterialSlots;
        C11_CHECK(AnimationAssetCodec::SaveSkeletalMesh(
                      (assets / "anim/Companion_Mesh.kiteasset").generic_string(),
                      out.CompanionMeshDef, &err),
                  ("Saved Companion_Mesh.kiteasset: " + err).c_str());

        // EditorOnly RetargetProfile mapping dissimilar names & scaling root motion by 1.4x (TransferProportional)
        auto& prof = out.RetargetProfileDef;
        prof.Id = "prof-bot-to-companion";
        prof.Name = "BotToCompanion";
        prof.SourceSkeletonRef = "source_retarget/SrcBot_Skeleton.kiteasset";
        prof.SourceRigSignature = srcRig.CompatibilitySignature;
        prof.TargetSkeletonRef = "anim/Companion_Skeleton.kiteasset";
        prof.TargetRigSignature = compRig.CompatibilitySignature;
        prof.SourceRootBoneName = "Hips";
        prof.TargetRootBoneName = "CompRoot";
        prof.TransformStrictness = RetargetTransformStrictness::PreserveTargetOffsets;
        prof.RootTranslationPolicy = RetargetRootTranslationPolicy::TransferProportional;
        prof.JointMappings = {
            { "jm-root",  "Hips",  "jb-hips",  "CompRoot",  "jc-root",  RetargetChainRole::Root,  true },
            { "jm-spine", "Chest", "jb-chest", "CompSpine", "jc-spine", RetargetChainRole::Spine, true }
        };
        C11_CHECK(AnimationAssetCodec::SaveRetargetProfile(
                      (assets / "retarget/BotToCompanion.kiteasset").generic_string(),
                      prof, &err),
                  ("Saved BotToCompanion.kiteasset: " + err).c_str());

        // Bake retargeted runtime AnimationClip directly into assets/anim/Companion_Retargeted.kiteasset
        RetargetBakeOptions bakeOpts;
        bakeOpts.OutputClipName = "Companion_Retargeted";
        bakeOpts.SourceClipRef = "source_retarget/SrcBot_Motion.kiteasset";
        bakeOpts.SourceSkeletonRef = "source_retarget/SrcBot_Skeleton.kiteasset";
        bakeOpts.TargetSkeletonRef = "anim/Companion_Skeleton.kiteasset";
        bakeOpts.RetargetProfileRef = "retarget/BotToCompanion.kiteasset";

        const RetargetBakeResult bakeRes = AnimationRetargeter::BakeAndPublishToFile(
            (assets / "anim/Companion_Retargeted.kiteasset").generic_string(),
            srcClip, srcRig, compRig, prof, bakeOpts);
        C11_CHECK(bakeRes.Success && bakeRes.TargetClip.RetargetProvenance.has_value(),
                  "Baked dissimilar Companion_Retargeted.kiteasset with provenance");
        out.CompanionBakedClipDef = bakeRes.TargetClip;

        // Runtime controller pointing strictly at baked runtime clip (zero runtime link to SrcBot or RetargetProfile!)
        auto& cCtrl = out.CompanionCtrlDef;
        cCtrl.Id = "ctrl-c11-companion";
        cCtrl.Name = "CompanionController";
        cCtrl.SkeletonRef = "anim/Companion_Skeleton.kiteasset";
        cCtrl.CompatibilitySignature = compRig.CompatibilitySignature;
        cCtrl.EntryStateId = "s-retarget";
        StateDefinition sRet;
        sRet.Id = "s-retarget";
        sRet.Name = "RetargetMotion";
        sRet.NodeType = AnimationNodeType::Clip;
        sRet.MotionAssetRef = "anim/Companion_Retargeted.kiteasset";
        sRet.Loop = false;
        cCtrl.States = { sRet };
        C11_CHECK(AnimationAssetCodec::SaveAnimatorController(
                      (assets / "anim/Companion_Controller.kiteasset").generic_string(),
                      cCtrl, &err),
                  ("Saved Companion_Controller.kiteasset: " + err).c_str());

        return true;
    }

    bool AuthorIntegratedReferenceProject(const std::filesystem::path& authoringRoot,
                                          const std::filesystem::path& sourceRetargetDir,
                                          C11FixtureInfo& out) {
        const auto assets = authoringRoot / "assets";
        out.AuthoringRoot = authoringRoot;
        out.SourceRetargetDir = sourceRetargetDir;
        out.AssetsDir = assets;
        out.ProjectPath = authoringRoot / "Project.kiteproj";
        out.ScenePath = assets / "scenes/M19Reference.kitescene";
        out.HeroAssemblyPath = assets / "assemblies/RefHero.kiteasset";

        std::error_code ec;
        std::filesystem::create_directories(assets / "anim", ec);
        std::filesystem::create_directories(assets / "assemblies", ec);
        std::filesystem::create_directories(assets / "materials", ec);
        std::filesystem::create_directories(assets / "scenes", ec);
        std::filesystem::create_directories(assets / "raw", ec);
        std::filesystem::create_directories(assets / "retarget", ec);

        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        // Project settings (unlit emissive capture clarity, zero shadows/AA/postfx)
        {
            auto proj = Project::New(authoringRoot);
            C11_CHECK(bool(proj), "Created C11 reference Project instance");
            auto& cfg = proj->GetConfig();
            cfg.Name = "M19C11ReferenceProject";
            cfg.AssetDirectory = "assets";
            cfg.StartScene = "scenes/M19Reference.kitescene";
            cfg.RHIBackend = "Direct3D12";
            cfg.HasAuthoredRenderSettings = true;
            cfg.RenderSettings.EnableShadows = false;
            cfg.RenderSettings.EnableSkybox = false;
            cfg.RenderSettings.EnableToneMapping = false;
            cfg.RenderSettings.EnableFXAA = false;
            cfg.RenderSettings.EnableTAA = false;
            cfg.RenderSettings.EnableGTAO = false;
            cfg.RenderSettings.EnableSSR = false;
            cfg.RenderSettings.EnableBloom = false;
            cfg.RenderSettings.EnableVolumetricFog = false;
            cfg.RenderSettings.EnableDDGI = false;
            cfg.RenderSettings.MSAASamples = 1;
            C11_CHECK(ProjectSerializer(proj).Serialize(out.ProjectPath), "Serialized Project.kiteproj");
        }

        // Solid emissive materials
        C11_CHECK(SaveSolidEmissiveMaterial(assets / "materials/M_RefRed.kiteasset",    "M_RefRed",    { 1.0f, 0.0f, 0.0f }) &&
                  SaveSolidEmissiveMaterial(assets / "materials/M_RefGreen.kiteasset",  "M_RefGreen",  { 0.0f, 1.0f, 0.0f }) &&
                  SaveSolidEmissiveMaterial(assets / "materials/M_RefCyan.kiteasset",   "M_RefCyan",   { 0.0f, 1.0f, 1.0f }) &&
                  SaveSolidEmissiveMaterial(assets / "materials/M_CompBlue.kiteasset",  "M_CompBlue",  { 0.0f, 0.0f, 1.0f }) &&
                  SaveSolidEmissiveMaterial(assets / "materials/M_CompYellow.kiteasset","M_CompYellow",{ 1.0f, 1.0f, 0.0f }),
                  "Saved all 5 C11 PBR materials");

        C11_CHECK(AuthorHeroAssets(assets, out), "Authored RefHero skeleton, mesh, clips, controller");
        C11_CHECK(AuthorCompanionRetargetAssets(sourceRetargetDir, assets, out),
                  "Authored dissimilar source rig/clip, retarget profile, and baked companion assets");

        // Forbidden raw DCC files in authoring assets/
        C11_CHECK(WriteStubFile(assets / "raw/hero.fbx", "; Kaydara FBX stub\n") &&
                  WriteStubFile(assets / "raw/companion.gltf", "{\"asset\":{\"version\":\"2.0\"}}\n") &&
                  WriteStubFile(assets / "raw/companion.glb", "glTFstub") &&
                  WriteStubFile(assets / "raw/companion.bin", "BINstub"),
                  "Wrote forbidden raw DCC stubs in assets/raw/");

        AssetManager::Sync();

        // Build M19Reference.kitescene
        {
            Scene scene;
            scene.CreateEntity("DisabledSky").AddComponent<SkyboxComponent>().Enabled = false;

            Entity cam = scene.CreateEntity("MainCamera");
            cam.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.60f, 8.5f);
            auto& cc = cam.AddComponent<CameraComponent>();
            cc.Primary = true;
            cc.FOV = 55.0f;
            cc.NearClip = 0.1f;
            cc.FarClip = 100.0f;

            // Invisible static floor top at Y = 0.00 (RefHero CharacterController feet rest at Translation.y = 0.00)
            Entity ground = scene.CreateEntity("Ground");
            ground.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, -1.00f, 0.0f);
            ground.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(30.0f, 1.0f, 30.0f));
            ground.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

            // RefHero actor at (-2.20, 0, 0)
            Entity hero = scene.CreateEntity("RefHero");
            hero.GetComponent<TransformComponent>().Translation = glm::vec3(-2.20f, 0.0f, 0.0f);
            auto& heroSmc = hero.AddComponent<SkeletalMeshComponent>();
            heroSmc.AssetPath = "anim/RefHero_Mesh.kiteasset";
            heroSmc.CastShadows = false;
            heroSmc.Visible = true;
            auto& heroAc = hero.AddComponent<AnimatorComponent>();
            heroAc.ControllerPath = "anim/RefHero_Controller.kiteasset";
            heroAc.Playing = true;
            heroAc.ApplyRootMotion = true;
            heroAc.AllowSceneEventDispatch = true;
            auto& heroCcc = hero.AddComponent<CharacterControllerComponent>();
            heroCcc.Settings.HalfHeight = 0.50f;
            heroCcc.Settings.Radius = 0.30f;
            heroCcc.ConsumeRootMotion = true;
            auto& heroIk = hero.AddComponent<FootIKComponent>();
            heroIk.Enabled = true;
            heroIk.Config.PelvisBoneName = "Pelvis";
            heroIk.Config.MaxPelvisStepDown = 0.40f;
            heroIk.Config.MaxPelvisStepUp = 0.20f;
            heroIk.Config.PelvisSmoothSpeed = 300.0f;
            heroIk.Config.FootSmoothSpeed = 300.0f;
            heroIk.Config.Feet = {
                { "foot_l", "Left",  "ThighL", "ShinL", "FootL", { 0.0f, 0.0f, 1.0f }, 0.10f, 0.50f, 1.20f, 0.04f, glm::radians(50.0f), 1.0f },
                { "foot_r", "Right", "ThighR", "ShinR", "FootR", { 0.0f, 0.0f, 1.0f }, 0.10f, 0.50f, 1.20f, 0.04f, glm::radians(50.0f), 1.0f }
            };

            // Attached cyan HandWeapon cube via BoneSocketComponent on HandR (+0.55 X so world X = -1.00)
            Entity weapon = scene.CreateEntity("HandWeapon");
            weapon.SetParent(hero, false);
            weapon.GetComponent<TransformComponent>().Scale = glm::vec3(0.45f, 0.45f, 0.45f);
            auto& sock = weapon.AddComponent<BoneSocketComponent>();
            sock.Enabled = true;
            sock.SocketId = "sock-hand-r";
            sock.SocketName = "RightHandSocket";
            sock.TargetEntityUUID = hero.GetUUID();
            sock.BoneName = "HandR";
            sock.LocalPosition = glm::vec3(0.55f, 0.0f, 0.0f);
            sock.AttachmentOffsetScale = glm::vec3(0.45f, 0.45f, 0.45f);
            MeshInstance3D wMesh;
            wMesh.AssetPath = "builtin://cube";
            wMesh.PatternMode = 3;
            wMesh.Color1 = glm::vec4(0.0f, 1.0f, 1.0f, 1.0f);
            weapon.AddComponent<MeshInstance3D>(wMesh);
            auto& wMat = weapon.AddComponent<MaterialComponent>();
            wMat.AssetPath = "materials/M_RefCyan.kiteasset";
            wMat.AlbedoColor = glm::vec4(0.0f, 1.0f, 1.0f, 1.0f);
            wMat.EmissionColor = glm::vec3(0.0f, 1.0f, 1.0f);
            wMat.EmissionIntensity = 1.0f;

            // RetargetCompanion actor at (+2.20, +1.10, 0.0): TransferProportional (1.4x) shifts -1.96m down!
            Entity comp = scene.CreateEntity("RetargetCompanion");
            comp.GetComponent<TransformComponent>().Translation = glm::vec3(+2.20f, +1.10f, 0.0f);
            auto& compSmc = comp.AddComponent<SkeletalMeshComponent>();
            compSmc.AssetPath = "anim/Companion_Mesh.kiteasset";
            compSmc.CastShadows = false;
            compSmc.Visible = true;
            auto& compAc = comp.AddComponent<AnimatorComponent>();
            compAc.ControllerPath = "anim/Companion_Controller.kiteasset";
            compAc.Playing = true;

            C11_CHECK(PrefabSerializer::Serialize(out.HeroAssemblyPath, hero),
                      "Serialized RefHero hierarchy to RefHero.kiteasset Prefab");
            C11_CHECK(SceneSerializer(&scene).Serialize(out.ScenePath),
                      "Serialized M19Reference.kitescene");
        }
        return true;
    }

    Entity FindEntityByTag(Scene& scene, const std::string& tag) {
        auto view = scene.GetRegistry().view<TagComponent>();
        for (auto e : view) {
            if (view.get<TagComponent>(e).Tag == tag) {
                return Entity(e, &scene);
            }
        }
        return {};
    }

    bool VerifyAssemblyAndPrefabRoundTrip(const C11FixtureInfo& info) {
        Scene tempScene;
        Entity prefabHero = tempScene.InstantiatePrefab(info.HeroAssemblyPath, nullptr, { 3.0f, 0.0f, 0.0f });
        C11_CHECK((bool)prefabHero && prefabHero.HasComponent<PrefabInstanceComponent>(),
                  "Instantiated RefHero prefab with PrefabInstanceComponent");
        const auto& pic = prefabHero.GetComponent<PrefabInstanceComponent>();
        C11_CHECK(pic.IsRoot && pic.SourceAssetPath.find("RefHero") != std::string::npos,
                  "PrefabInstanceComponent records SourceAssetPath and IsRoot");
        C11_CHECK(prefabHero.GetChildCount() == 1, "Instantiated hero prefab includes HandWeapon child");
        Entity prefabWeapon = prefabHero.GetChildren()[0];
        C11_CHECK(prefabWeapon.HasComponent<BoneSocketComponent>() &&
                  prefabWeapon.GetComponent<BoneSocketComponent>().TargetEntityUUID == prefabHero.GetUUID(),
                  "Assembly instantiation remapped BoneSocket TargetEntityUUID to spawned hero UUID");
        return true;
    }

    bool VerifyTypedM21Dependencies(const C11FixtureInfo& info) {
        Scene scene;
        C11_CHECK(SceneSerializer(&scene).Deserialize(info.ScenePath), "Deserialized scene for M21 dependency check");
        Entity hero = FindEntityByTag(scene, "RefHero");
        Entity comp = FindEntityByTag(scene, "RetargetCompanion");
        C11_CHECK((bool)hero && (bool)comp, "Found RefHero and RetargetCompanion in scene");

        std::vector<AnimationDependencyEdge> heroEdges;
        EnumerateEntityAnimationDependencies(&hero.GetComponent<SkeletalMeshComponent>(),
                                             &hero.GetComponent<AnimatorComponent>(), heroEdges);
        auto hasEdge = [](const std::vector<AnimationDependencyEdge>& edges, AnimationDependencyKind kind,
                          const std::string& refSubstr, bool requiredFlag) {
            for (const auto& e : edges) {
                if (e.TargetKind == kind && e.RequiredForRuntime == requiredFlag &&
                    e.TargetReference.find(refSubstr) != std::string::npos) {
                    return true;
                }
            }
            return false;
        };
        C11_CHECK(hasEdge(heroEdges, AnimationDependencyKind::SkeletalMesh, "RefHero_Mesh.kiteasset", true) &&
                  hasEdge(heroEdges, AnimationDependencyKind::AnimatorController, "RefHero_Controller.kiteasset", true),
                  "Entity enumeration marks SkeletalMesh and AnimatorController RequiredForRuntime=true");

        std::vector<AnimationDependencyEdge> meshEdges;
        EnumerateSkeletalMeshDependencies(info.HeroMeshDef, meshEdges);
        C11_CHECK(hasEdge(meshEdges, AnimationDependencyKind::Skeleton, "RefHero_Skeleton.kiteasset", true) &&
                  hasEdge(meshEdges, AnimationDependencyKind::SkeletalGeometry, "RefHero_Geo.skelgeom", true) &&
                  hasEdge(meshEdges, AnimationDependencyKind::Material, "M_RefRed.kiteasset", true) &&
                  hasEdge(meshEdges, AnimationDependencyKind::SourceImport, "raw/hero.fbx", false),
                  "SkeletalMesh dependencies separate runtime geometry/materials from EditorOnly SourceImport");

        std::vector<AnimationDependencyEdge> ctrlEdges;
        EnumerateAnimatorControllerDependencies(info.HeroCtrlDef, ctrlEdges);
        C11_CHECK(hasEdge(ctrlEdges, AnimationDependencyKind::AnimationClip, "RefHero_Idle.kiteasset", true) &&
                  hasEdge(ctrlEdges, AnimationDependencyKind::AnimationClip, "RefHero_Walk.kiteasset", true) &&
                  hasEdge(ctrlEdges, AnimationDependencyKind::AnimationClip, "RefHero_Run.kiteasset", true) &&
                  hasEdge(ctrlEdges, AnimationDependencyKind::AnimationClip, "RefHero_Strafe.kiteasset", true) &&
                  hasEdge(ctrlEdges, AnimationDependencyKind::AnimationClip, "RefHero_UpperAim.kiteasset", true) &&
                  hasEdge(ctrlEdges, AnimationDependencyKind::AnimationClip, "RefHero_Reload.kiteasset", true),
                  "AnimatorController dependency manifest includes all states, layers, and one-shot action clips");

        std::vector<AnimationDependencyEdge> bakedEdges;
        EnumerateAnimationClipDependencies(info.CompanionBakedClipDef, bakedEdges);
        C11_CHECK(hasEdge(bakedEdges, AnimationDependencyKind::Skeleton, "Companion_Skeleton.kiteasset", true) &&
                  hasEdge(bakedEdges, AnimationDependencyKind::RetargetProfile, "BotToCompanion.kiteasset", false) &&
                  hasEdge(bakedEdges, AnimationDependencyKind::AnimationClip, "SrcBot_Motion.kiteasset", false),
                  "Baked retarget clip keeps EditorOnly source clip/profile edges RequiredForRuntime=false");

        std::vector<AnimationDependencyEdge> profEdges;
        EnumerateRetargetProfileDependencies(info.RetargetProfileDef, profEdges);
        for (const auto& e : profEdges) {
            C11_CHECK(!e.RequiredForRuntime, "RetargetProfile dependency edges never mark RequiredForRuntime=true");
        }
        return true;
    }

    bool VerifySimulationFeaturesAndPhysics(const C11FixtureInfo& info) {
        auto ps = std::make_unique<PhysicsScene>();
        Scene scene;
        C11_CHECK(SceneSerializer(&scene).Deserialize(info.ScenePath), "Deserialized scene for physics/IK simulation");

        // Lower Ground to Y = -0.25f and place static Jolt step at Y = 0.00f under FootL (X in [-4.28, -2.28]) so +X Strafe2D stays clear
        if (Entity ground = FindEntityByTag(scene, "Ground")) {
            ground.GetComponent<TransformComponent>().Translation.y = -1.25f;
        }
        {
            BoxBodyProps stepProps;
            stepProps.Position = { -3.28f, -0.125f, 0.0f };
            stepProps.HalfExtent = { 1.00f, 0.125f, 2.00f };
            stepProps.IsDynamic = false;
            ps->CreateBox(stepProps);
        }

        Entity hero = FindEntityByTag(scene, "RefHero");
        Entity weapon = FindEntityByTag(scene, "HandWeapon");
        Entity comp = FindEntityByTag(scene, "RetargetCompanion");
        C11_CHECK((bool)hero && (bool)weapon && (bool)comp, "Found all M19Reference entities");

        std::vector<std::string> busEvents;
        const uint64_t listenerId = scene.GetEventBus().Subscribe("MagInserted", UUID{ 0 },
            [&](const SceneEvent& ev) {
                if (ev.SenderUUID == hero.GetUUID()) {
                    busEvents.push_back(ev.Name);
                }
            });

        scene.OnRuntimeStart(ps.get());
        auto& heroAc = hero.GetComponent<AnimatorComponent>();
        auto& heroIk = hero.GetComponent<FootIKComponent>();
        auto& heroCcc = hero.GetComponent<CharacterControllerComponent>();
        auto& compAc = comp.GetComponent<AnimatorComponent>();
        C11_CHECK(heroAc.AnimatorInstance != nullptr && compAc.AnimatorInstance != nullptr &&
                  heroCcc.RuntimeController != nullptr,
                  "RefHero and RetargetCompanion bound AnimatorInstance and CharacterController cleanly");

        const int footLIdx = heroAc.AnimatorInstance->GetSkeleton()->FindBoneIndex("FootL");
        const int footRIdx = heroAc.AnimatorInstance->GetSkeleton()->FindBoneIndex("FootR");
        const int kneeLIdx = heroAc.AnimatorInstance->GetSkeleton()->FindBoneIndex("ShinL");
        const int headIdx  = heroAc.AnimatorInstance->GetSkeleton()->FindBoneIndex("Head");
        C11_CHECK(footLIdx >= 0 && footRIdx >= 0 && kneeLIdx >= 0 && headIdx >= 0, "Found hero Foot/Shin/Head bones");

        // Step 6 ticks at Idle with UpperAimWeight = 0: verify FootIK over Jolt step and base WeaponGlow float curve
        heroAc.AnimatorInstance->SetFloat("UpperAimWeight", 0.0f);
        for (int i = 0; i < 6; ++i) {
            scene.ExecuteFixedTick(Timestep(1.0f / 30.0f), ps.get());
        }
        const auto& globals = heroAc.AnimatorInstance->GetGlobalMatrices();
        C11_CHECK(heroIk.Diagnostic.empty() && heroIk.RuntimeState.ContinuityValid,
                  "FootIK operated without diagnostic on Jolt step");
        C11_CHECK(globals[static_cast<size_t>(footLIdx)][3].y > globals[static_cast<size_t>(footRIdx)][3].y + 0.15f,
                  "FootL plants visibly higher on raised Jolt step than FootR");
        C11_CHECK(globals[static_cast<size_t>(kneeLIdx)][3].z > 0.02f, "ShinL knee bends forward via TwoBoneIK");
        C11_CHECK(heroAc.AnimatorInstance->GetCurveValue("WeaponGlow") > 0.25f, "WeaponGlow float curve updated");
        C11_CHECK(std::abs(globals[static_cast<size_t>(headIdx)][0].z) < 0.05f,
                  "Head stays neutral when UpperAimWeight == 0");

        // Enable UpperAimLayer via runtime float parameter and verify masked Head rotation + undisturbed FootIK
        heroAc.AnimatorInstance->SetFloat("UpperAimWeight", 1.0f);
        for (int i = 0; i < 2; ++i) {
            scene.ExecuteFixedTick(Timestep(1.0f / 30.0f), ps.get());
        }
        C11_CHECK(std::abs(globals[static_cast<size_t>(headIdx)][0].z) > 0.35f,
                  "Masked UpperAimLayer rotated Head cleanly without overriding Spine/FootIK");
        C11_CHECK(globals[static_cast<size_t>(footLIdx)][3].y > globals[static_cast<size_t>(footRIdx)][3].y + 0.15f,
                  "UpperAimLayer mask preserved lower-body FootIK planting");

        // Trigger OneShotAction "Reload" via Inertialize + drain MagInserted event via AnimationEventBuffer + SceneEventBus
        const ActionCommandResult cmd = heroAc.AnimatorInstance->TriggerAction("Reload");
        C11_CHECK(cmd.Status == ActionCommandStatus::Accepted && cmd.PlaybackHandle != 0,
                  "TriggerAction(\"Reload\") accepted with live PlaybackHandle");
        for (int i = 0; i < 6; ++i) {
            scene.ExecuteFixedTick(Timestep(1.0f / 30.0f), ps.get());
        }
        scene.GetEventBus().Drain();
        C11_CHECK(!busEvents.empty() && busEvents[0] == "MagInserted",
                  "OneShotAction emitted MagInserted event through SceneEventBus::Drain");

        // Transition via Inertialize into Locomotion1D (Run/Walk) & test RootMotion advancement + Strafe2D
        const float zBeforeMove = hero.GetComponent<TransformComponent>().Translation.z;
        heroAc.AnimatorInstance->SetFloat("MoveSpeed", 1.0f);
        for (int i = 0; i < 8; ++i) {
            scene.ExecuteFixedTick(Timestep(1.0f / 30.0f), ps.get());
        }
        C11_CHECK(heroAc.AnimatorInstance->GetStateMachine()->GetCurrentStateName() == "Locomotion1D",
                  "Transitioned via Inertialize into Locomotion1D BlendSpace1D");
        C11_CHECK(hero.GetComponent<TransformComponent>().Translation.z > zBeforeMove + 0.25f,
                  "Opt-in RootMotion advanced RefHero through CharacterController in Locomotion1D");

        const float xBeforeStrafe = hero.GetComponent<TransformComponent>().Translation.x;
        heroAc.AnimatorInstance->SetBool("StrafeMode", true);
        heroAc.AnimatorInstance->SetFloat("StrafeX", 1.0f);
        heroAc.AnimatorInstance->SetFloat("StrafeY", 0.0f);
        for (int i = 0; i < 8; ++i) {
            scene.ExecuteFixedTick(Timestep(1.0f / 30.0f), ps.get());
        }
        C11_CHECK(heroAc.AnimatorInstance->GetStateMachine()->GetCurrentStateName() == "Strafe2D",
                  "Transitioned via Inertialize into Strafe2D BlendSpace2D");
        C11_CHECK(hero.GetComponent<TransformComponent>().Translation.x > xBeforeStrafe + 0.05f,
                  "Strafe2D RootMotion moved RefHero along +X");

        // Check BoneSocket follows HandR through all movement
        const glm::mat4 handRWorld = hero.GetWorldTransform() * heroAc.AnimatorInstance->GetGlobalMatrices()[5];
        const glm::vec3 expectedWeaponPos = glm::vec3(handRWorld * glm::vec4(0.55f, 0.0f, 0.0f, 1.0f));
        C11_CHECK(Near(glm::vec3(weapon.GetWorldTransform()[3]), expectedWeaponPos, 0.02f),
                  "HandWeapon BoneSocket world transform matches moving HandR joint");

        // Advance companion >= 0.40s and confirm 1.4x proportional retarget displacement (-1.96m) & preserved unmapped CompCape
        for (int i = 0; i < 6; ++i) {
            scene.ExecuteFixedTick(Timestep(1.0f / 30.0f), ps.get());
        }
        const auto& compGlobals = compAc.AnimatorInstance->GetGlobalMatrices();
        const int capeIdx = compAc.AnimatorInstance->GetSkeleton()->FindBoneIndex("CompCape");
        C11_CHECK(Near(compGlobals[0][3].y, -1.96f, 0.03f),
                  "Companion CompRoot shifted -1.96m (1.4x TransferProportional retarget)");
        C11_CHECK(capeIdx >= 0 && Near(compGlobals[static_cast<size_t>(capeIdx)][3].z, -0.30f, 0.02f),
                  "Unmapped CompCape preserved local offset during retargeted playback");

        scene.GetEventBus().Unsubscribe(listenerId);
        scene.OnRuntimeStop(ps.get());
        return true;
    }

    bool VerifyPackagedEntriesAndExclusions(const std::filesystem::path& pakPath,
                                              bool expectHeroSkelGeom,
                                              bool expectCompanionRetargetClip = true) {
        Package pkg;
        C11_CHECK(pkg.Open(pakPath), "Opened cooked Data.kitepak");

        const char* required[] = {
            "Project.kiteproj",
            "scenes/M19Reference.kitescene",
            "anim/RefHero_Skeleton.kiteasset",
            "anim/RefHero_Mesh.kiteasset",
            "anim/RefHero_Controller.kiteasset",
            "anim/RefHero_Idle.kiteasset",
            "anim/RefHero_Walk.kiteasset",
            "anim/RefHero_Run.kiteasset",
            "anim/RefHero_Strafe.kiteasset",
            "anim/RefHero_UpperAim.kiteasset",
            "anim/RefHero_Reload.kiteasset",
            "anim/Companion_Skeleton.kiteasset",
            "anim/Companion_Mesh.kiteasset",
            "anim/Companion_Geo.skelgeom",
            "anim/Companion_Controller.kiteasset",
            "materials/M_RefRed.kiteasset",
            "materials/M_RefGreen.kiteasset",
            "materials/M_RefCyan.kiteasset",
            "materials/M_CompBlue.kiteasset",
            "materials/M_CompYellow.kiteasset"
        };
        for (const char* e : required) {
            C11_CHECK(pkg.HasEntry(e), (std::string("Data.kitepak contains required entry: ") + e).c_str());
        }
        C11_CHECK(pkg.HasEntry("anim/RefHero_Geo.skelgeom") == expectHeroSkelGeom,
                  expectHeroSkelGeom ? "Data.kitepak contains anim/RefHero_Geo.skelgeom"
                                     : "Negative package omits anim/RefHero_Geo.skelgeom");
        C11_CHECK(pkg.HasEntry("anim/Companion_Retargeted.kiteasset") == expectCompanionRetargetClip,
                  expectCompanionRetargetClip ? "Data.kitepak contains anim/Companion_Retargeted.kiteasset"
                                              : "Negative package omits anim/Companion_Retargeted.kiteasset");

        const char* forbidden[] = {
            "raw/hero.fbx",
            "raw/companion.gltf",
            "raw/companion.glb",
            "raw/companion.bin",
            "retarget/BotToCompanion.kiteasset",
            "source_retarget/SrcBot_Skeleton.kiteasset",
            "source_retarget/SrcBot_Motion.kiteasset"
        };
        for (const char* f : forbidden) {
            C11_CHECK(!pkg.HasEntry(f), (std::string("Data.kitepak excludes forbidden authoring entry: ") + f).c_str());
        }
        return true;
    }

    bool VerifyAuthoringVsMountedPackageParity(const C11FixtureInfo& info,
                                               const std::filesystem::path& detachedDir,
                                               const std::filesystem::path& pakPath) {
        // Restore clean loose authoring environment after negative test checks
        FileSystem::UnmountPackage();
        AssetManager::Shutdown();
        AnimationResourceCache::Get().Clear();
        FileSystem::SetAssetDirectory(info.AssetsDir);
        AssetManager::Init(info.AssetsDir);

        // 1. Sample loose authoring scene at t = 0.50s (15 fixed ticks at 1/30s)
        glm::vec3 looseHeroSpine{}, looseWeapon{}, looseCompRoot{};
        {
            Scene looseScene;
            C11_CHECK(SceneSerializer(&looseScene).Deserialize(info.ScenePath), "Deserialized loose scene for parity");
            looseScene.OnRuntimeStart(nullptr);
            for (int i = 0; i < 15; ++i) {
                looseScene.ExecuteFixedTick(Timestep(1.0f / 30.0f), nullptr);
            }
            Entity hero = FindEntityByTag(looseScene, "RefHero");
            Entity weapon = FindEntityByTag(looseScene, "HandWeapon");
            Entity comp = FindEntityByTag(looseScene, "RetargetCompanion");
            C11_CHECK((bool)hero && (bool)weapon && (bool)comp, "Found all entities in loose parity scene");
            C11_CHECK(hero.GetComponent<AnimatorComponent>().AnimatorInstance != nullptr &&
                      comp.GetComponent<AnimatorComponent>().AnimatorInstance != nullptr,
                      "Loose parity actors bound AnimatorInstances");
            looseHeroSpine = glm::vec3(hero.GetComponent<AnimatorComponent>().AnimatorInstance->GetGlobalMatrices()[2][3]);
            looseWeapon = glm::vec3(weapon.GetWorldTransform()[3]);
            looseCompRoot = glm::vec3(comp.GetComponent<AnimatorComponent>().AnimatorInstance->GetGlobalMatrices()[0][3]);
            looseScene.OnRuntimeStop(nullptr);
        }

        // 2. Delete ALL authoring sources & external retarget sources BEFORE mounting .kitepak!
        std::error_code ec;
        std::filesystem::remove_all(info.SourceRetargetDir, ec);
        std::filesystem::remove_all(info.AuthoringRoot, ec);
        C11_CHECK(!std::filesystem::exists(info.AuthoringRoot) && !std::filesystem::exists(info.SourceRetargetDir),
                  "Deleted all authoring and source_retarget files prior to mounted package parity test");

        FileSystem::UnmountPackage();
        AssetManager::Shutdown();
        AnimationResourceCache::Get().Clear();
        C11_CHECK(FileSystem::MountPackage(pakPath), "Mounted cooked Data.kitepak");
        const auto virtualAssets = detachedDir / "assets";
        FileSystem::SetAssetDirectory(virtualAssets);
        AssetManager::Init(virtualAssets);

        Scene pakScene;
        C11_CHECK(SceneSerializer(&pakScene).Deserialize(virtualAssets / "scenes/M19Reference.kitescene"),
                  "Deserialized packaged scene without any source files on disk");
        pakScene.OnRuntimeStart(nullptr);
        for (int i = 0; i < 15; ++i) {
            pakScene.ExecuteFixedTick(Timestep(1.0f / 30.0f), nullptr);
        }
        Entity hero = FindEntityByTag(pakScene, "RefHero");
        Entity weapon = FindEntityByTag(pakScene, "HandWeapon");
        Entity comp = FindEntityByTag(pakScene, "RetargetCompanion");
        C11_CHECK((bool)hero && (bool)weapon && (bool)comp, "Found all entities in mounted package parity scene");
        C11_CHECK(hero.GetComponent<AnimatorComponent>().AnimatorInstance != nullptr &&
                  comp.GetComponent<AnimatorComponent>().AnimatorInstance != nullptr,
                  "Mounted package actors bound AnimatorInstances");
        const glm::vec3 pakHeroSpine = glm::vec3(hero.GetComponent<AnimatorComponent>().AnimatorInstance->GetGlobalMatrices()[2][3]);
        const glm::vec3 pakWeapon = glm::vec3(weapon.GetWorldTransform()[3]);
        const glm::vec3 pakCompRoot = glm::vec3(comp.GetComponent<AnimatorComponent>().AnimatorInstance->GetGlobalMatrices()[0][3]);

        C11_CHECK(Near(looseHeroSpine, pakHeroSpine, 1e-4f) &&
                  Near(looseWeapon, pakWeapon, 1e-4f) &&
                  Near(looseCompRoot, pakCompRoot, 1e-4f),
                  "Source-free mounted .kitepak animation & socket poses match authoring playback bitwise-close");

        pakScene.OnRuntimeStop(nullptr);
        FileSystem::UnmountPackage();
        return true;
    }

    bool RunMissingRequiredRuntimeAssetNegativeChecks(const std::filesystem::path& authoringAssetsDir,
                                                      const std::filesystem::path& workRoot) {
        const auto brokenAssets = workRoot / "broken_assets";
        const auto brokenExport = workRoot / "broken_export";
        std::error_code ec;
        std::filesystem::create_directories(brokenAssets, ec);
        if (!ec) {
            std::filesystem::copy(authoringAssetsDir, brokenAssets, std::filesystem::copy_options::recursive, ec);
        }
        C11_CHECK(!ec, ("Copied authoring assets for negative check: " + ec.message()).c_str());

        // Delete required RefHero_Geo.skelgeom AND Companion_Retargeted.kiteasset!
        C11_CHECK(std::filesystem::remove(brokenAssets / "anim/RefHero_Geo.skelgeom", ec) &&
                  std::filesystem::remove(brokenAssets / "anim/Companion_Retargeted.kiteasset", ec),
                  "Removed required .skelgeom and baked Companion_Retargeted.kiteasset prior to negative cook");

        CookSettings settings;
        settings.ProjectPath = authoringAssetsDir.parent_path() / "Project.kiteproj";
        settings.AssetDirectory = brokenAssets;
        settings.OutputDirectory = brokenExport;
        settings.PackageName = "Data.kitepak";
        settings.BakeMeshesToBinary = false;
        settings.IncludeShaders = false;
        settings.CopyExecutables = false;
        const CookResult res = ProjectCooker::CookProject(settings);
        C11_CHECK(res.Success, "Negative fixture cooked");
        C11_CHECK(VerifyPackagedEntriesAndExclusions(res.PackagePath, false, false),
                  "Negative .kitepak confirmed missing RefHero_Geo.skelgeom and Companion_Retargeted.kiteasset");

        std::filesystem::remove_all(brokenAssets, ec);
        FileSystem::UnmountPackage();
        AssetManager::Shutdown();
        AnimationResourceCache::Get().Clear();
        C11_CHECK(FileSystem::MountPackage(res.PackagePath), "Mounted negative Data.kitepak");
        const auto virtualRoot = brokenExport / "assets";
        FileSystem::SetAssetDirectory(virtualRoot);
        AssetManager::Init(virtualRoot);

        Scene brokenScene;
        C11_CHECK(SceneSerializer(&brokenScene).Deserialize(virtualRoot / "scenes/M19Reference.kitescene"),
                  "Deserialized negative scene safely");
        Entity hero = FindEntityByTag(brokenScene, "RefHero");
        Entity comp = FindEntityByTag(brokenScene, "RetargetCompanion");
        C11_CHECK((bool)hero && (bool)comp, "Found entities in negative scene");

        const auto& heroSmc = hero.GetComponent<SkeletalMeshComponent>();
        const auto& compAc = comp.GetComponent<AnimatorComponent>();
        C11_CHECK(heroSmc.Mesh == nullptr && !heroSmc.BindingDiagnostic.empty(),
                  "Missing RefHero_Geo.skelgeom produces null Mesh and explicit BindingDiagnostic");
        C11_CHECK(compAc.AnimatorInstance == nullptr && !compAc.BindingDiagnostic.empty(),
                  "Missing Companion_Retargeted.kiteasset produces null AnimatorInstance and explicit BindingDiagnostic");

        const RenderWorld rw = ExtractRenderWorld(brokenScene);
        C11_CHECK(rw.Skins.size() == 1u, "Only Companion skin draws when RefHero .skelgeom is missing (no hidden inline mesh)");
        FileSystem::UnmountPackage();
        return true;
    }

#ifdef _WIN32
    bool RunDetachedExecutable(const std::filesystem::path& exePath,
                               const std::filesystem::path& workingDir,
                               const std::string& args,
                               const std::filesystem::path& logPath,
                               uint32_t timeoutMs,
                               uint32_t& outExitCode,
                               std::string& outLogText) {
        std::error_code ec;
        std::filesystem::create_directories(logPath.parent_path(), ec);

        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE hLog = CreateFileW(logPath.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                  &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        C11_CHECK(hLog != INVALID_HANDLE_VALUE, "Created detached log file handle");

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = hLog;
        si.hStdError = hLog;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

        PROCESS_INFORMATION pi{};
        std::wstring cmdLine = L"\"" + exePath.wstring() + L"\"";
        if (!args.empty()) {
            cmdLine += L" " + PathFromUtf8(args).wstring();
        }
        std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
        cmdBuf.push_back(L'\0');

        const std::wstring wCwd = workingDir.wstring();
        const BOOL ok = CreateProcessW(
            nullptr, cmdBuf.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW, nullptr, wCwd.c_str(), &si, &pi);
        if (!ok) {
            CloseHandle(hLog);
            std::cerr << "CreateProcessW failed with Win32 error " << GetLastError() << "\n";
            return false;
        }

        const DWORD waitRes = WaitForSingleObject(pi.hProcess, timeoutMs);
        if (waitRes == WAIT_TIMEOUT) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 5000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            CloseHandle(hLog);
            std::cerr << "Detached KiteRuntime timed out after " << timeoutMs << "ms\n";
            return false;
        }

        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        outExitCode = static_cast<uint32_t>(code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(hLog);

        outLogText = ReadWholeText(logPath);
        return true;
    }
#endif

    bool ProjectWorldPoint(const PerspectiveCamera& cam, uint32_t width, uint32_t height,
                           const glm::vec3& wp, uint32_t& outX, uint32_t& outY) {
        const glm::vec4 clip = cam.GetViewProjectionMatrixZO() * glm::vec4(wp, 1.0f);
        if (clip.w <= 1e-5f) return false;
        const float u = (clip.x / clip.w) * 0.5f + 0.5f;
        const float v = 0.5f - (clip.y / clip.w) * 0.5f;
        if (u < 0.0f || u >= 1.0f || v < 0.0f || v >= 1.0f) return false;
        outX = std::min(width - 1u, static_cast<uint32_t>(u * static_cast<float>(width)));
        outY = std::min(height - 1u, static_cast<uint32_t>(v * static_cast<float>(height)));
        return true;
    }

    glm::ivec3 SampleAverage3x3(const ImageMipData& mip, uint32_t cx, uint32_t cy) {
        int sumR = 0, sumG = 0, sumB = 0, count = 0;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const int px = std::clamp<int>(static_cast<int>(cx) + dx, 0, static_cast<int>(mip.Width) - 1);
                const int py = std::clamp<int>(static_cast<int>(cy) + dy, 0, static_cast<int>(mip.Height) - 1);
                const size_t idx = (static_cast<size_t>(py) * mip.Width + static_cast<size_t>(px)) * 4u;
                sumR += mip.Pixels[idx + 0u];
                sumG += mip.Pixels[idx + 1u];
                sumB += mip.Pixels[idx + 2u];
                ++count;
            }
        }
        return glm::ivec3(sumR / count, sumG / count, sumB / count);
    }

    bool VerifyDetachedCapturePng(const std::filesystem::path& pngPath, bool isLateFrame, const std::string& label) {
        const ImageSourceData decoded = LoadImageSource(pngPath);
        C11_CHECK(decoded.Error.empty() && decoded.Image && !decoded.Image->Mips.empty() && !decoded.Image->HDR,
                  ("Decoded C11 PNG " + label + ": " + decoded.Error).c_str());
        const auto& mip = decoded.Image->Mips[0];
        C11_CHECK(mip.Width > 0 && mip.Height > 0 && mip.Pixels.size() == size_t(mip.Width) * mip.Height * 4u,
                  "C11 PNG has valid RGBA8 dimensions");

        const float aspect = static_cast<float>(mip.Width) / static_cast<float>(mip.Height);
        PerspectiveCamera cam(55.0f, aspect, 0.1f, 100.0f);
        const glm::vec3 eye(0.0f, 0.60f, 8.5f);
        cam.SetViewMatrix(glm::lookAtRH(eye, glm::vec3(0.0f, 0.60f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), eye);

        auto sampleWorld = [&](const glm::vec3& wp, glm::ivec3& outRgb) -> bool {
            uint32_t px = 0, py = 0;
            if (!ProjectWorldPoint(cam, mip.Width, mip.Height, wp, px, py)) return false;
            outRgb = SampleAverage3x3(mip, px, py);
            return true;
        };

        // RefHero (-2.20, 0, 0): Early Spine deltaY = -1.20, Late deltaY = +0.40
        // slot_body center x = -2.35, y = 0.00 (early) / +1.60 (late)
        // slot_gear center x = -1.55, y = +0.20 (early) / +1.80 (late)
        // HandWeapon socket cyan cube x = -1.00, y = +0.20 (early) / +1.80 (late), z = +0.22 (front face of scale 0.45 cube)
        const float heroBodyY = isLateFrame ? +1.60f : 0.00f;
        const float heroBodyVac = isLateFrame ? 0.00f : +1.60f;
        const float heroGearY = isLateFrame ? +1.80f : +0.20f;
        const float heroGearVac = isLateFrame ? +0.20f : +1.80f;

        // RetargetCompanion (+2.20, +1.10, 0): Early deltaY = 0, Late deltaY = -1.96 -> y = +1.10 (early) / -0.86 (late)
        const float compY = isLateFrame ? -0.86f : +1.10f;
        const float compVacY = isLateFrame ? +1.10f : -0.86f;

        glm::ivec3 hRed{}, hGreen{}, hCyan{}, cBlue{}, cYellow{};
        glm::ivec3 hRedVac{}, hGreenVac{}, hCyanVac{}, cBlueVac{}, cYellowVac{};
        C11_CHECK(sampleWorld({ -2.35f, heroBodyY,   0.00f }, hRed) &&
                  sampleWorld({ -1.55f, heroGearY,   0.00f }, hGreen) &&
                  sampleWorld({ -1.00f, heroGearY,   0.22f }, hCyan) &&
                  sampleWorld({ +1.90f, compY,       0.00f }, cBlue) &&
                  sampleWorld({ +2.50f, compY,       0.00f }, cYellow) &&
                  sampleWorld({ -2.35f, heroBodyVac, 0.00f }, hRedVac) &&
                  sampleWorld({ -1.55f, heroGearVac, 0.00f }, hGreenVac) &&
                  sampleWorld({ -1.00f, heroGearVac, 0.22f }, hCyanVac) &&
                  sampleWorld({ +1.90f, compVacY,    0.00f }, cBlueVac) &&
                  sampleWorld({ +2.50f, compVacY,    0.00f }, cYellowVac),
                  "Projected all C11 early/late RefHero, HandWeapon socket, and RetargetCompanion probes");

        std::cout << "  [C11 " << label << " " << mip.Width << "x" << mip.Height << "] "
                  << "HeroRed=(" << hRed.r << "," << hRed.g << "," << hRed.b << ") "
                  << "HeroGreen=(" << hGreen.r << "," << hGreen.g << "," << hGreen.b << ") "
                  << "SocketCyan=(" << hCyan.r << "," << hCyan.g << "," << hCyan.b << ") "
                  << "CompBlue=(" << cBlue.r << "," << cBlue.g << "," << cBlue.b << ") "
                  << "CompYellow=(" << cYellow.r << "," << cYellow.g << "," << cYellow.b << ")\n";

        C11_CHECK(hRed.r > 180 && hRed.r > hRed.g + 120 && hRed.r > hRed.b + 120,
                  ("C11 " + label + " RefHero slot_body rendered red").c_str());
        C11_CHECK(hGreen.g > 180 && hGreen.g > hGreen.r + 120 && hGreen.g > hGreen.b + 120,
                  ("C11 " + label + " RefHero slot_gear rendered green").c_str());
        C11_CHECK(hCyan.g > 150 && hCyan.b > 150 && hCyan.g > hCyan.r + 90 && hCyan.b > hCyan.r + 90,
                  ("C11 " + label + " HandWeapon BoneSocket cube rendered cyan").c_str());
        C11_CHECK(cBlue.b > 180 && cBlue.b > cBlue.r + 120 && cBlue.b > cBlue.g + 120,
                  ("C11 " + label + " RetargetCompanion slot_core rendered blue").c_str());
        C11_CHECK(cYellow.r > 180 && cYellow.g > 180 && cYellow.b < 60,
                  ("C11 " + label + " RetargetCompanion slot_fin rendered yellow").c_str());

        auto isDark = [](const glm::ivec3& rgb) { return rgb.r < 40 && rgb.g < 40 && rgb.b < 40; };
        C11_CHECK(isDark(hRedVac) && isDark(hGreenVac) && isDark(hCyanVac) &&
                  isDark(cBlueVac) && isDark(cYellowVac),
                  ("C11 " + label + " vacated pre/post-animation coordinates remain dark").c_str());
        return true;
    }

    bool VerifyNoGPUValidationErrors(const std::string& logText, const std::string& expectedBackend, const std::string& label) {
        C11_CHECK(logText.find("RHI Active Backend: " + expectedBackend) != std::string::npos,
                  ("C11 " + label + " ran strictly on " + expectedBackend).c_str());
        C11_CHECK(logText.find("Runtime render context: Native sampled presentation") != std::string::npos,
                  ("C11 " + label + " used native sampled presentation").c_str());
        const std::string lower = ToLowerCopy(logText);
        C11_CHECK(logText.find("[NRI Error]") == std::string::npos &&
                  logText.find("D3D12 ERROR") == std::string::npos &&
                  logText.find("VUID-") == std::string::npos &&
                  lower.find("validation error") == std::string::npos &&
                  lower.find("falling back to opengl") == std::string::npos,
                  ("C11 " + label + " had zero NRI/D3D12/Vulkan validation errors or fallbacks").c_str());
        return true;
    }

    bool RunMode(const std::string& mode) {
        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto tempBase = std::filesystem::temp_directory_path();
        const auto authoringRoot = tempBase / ("kite_m19_c11_author_" + mode + "_" + stamp);
        const auto srcRetargetDir = tempBase / ("kite_m19_c11_srcret_" + mode + "_" + stamp);
        const auto detachedDir = tempBase / ("kite_m19_c11_detached_" + mode + "_" + stamp);

        {
            const auto repoCanon = std::filesystem::weakly_canonical(KITE_TEST_SOURCE_DIR);
            const auto tempCanon = std::filesystem::weakly_canonical(tempBase);
            const auto rel = tempCanon.lexically_relative(repoCanon);
            C11_CHECK(rel.empty() || rel.is_absolute() || *rel.begin() == "..",
                      "Temp root resolves outside KiteEngine checkout");
        }

        TempDirCleanup cleanAuthor{ authoringRoot, false };
        TempDirCleanup cleanSrcRet{ srcRetargetDir, false };
        TempDirCleanup cleanDetached{ detachedDir, true };
        AssetStateGuard assetGuard;
        JobGuard jobGuard;

        C11FixtureInfo info;
        C11_CHECK(AuthorIntegratedReferenceProject(authoringRoot, srcRetargetDir, info),
                  "Authored C11 integrated RefHero + RetargetCompanion project");

        if (mode == "cook") {
            C11_CHECK(VerifyAssemblyAndPrefabRoundTrip(info), "Verified Assembly/Prefab round-trip + BoneSocket UUID remap");
            C11_CHECK(VerifyTypedM21Dependencies(info), "Verified M21 typed animation dependency closure");
            C11_CHECK(VerifySimulationFeaturesAndPhysics(info),
                      "Verified BlendSpace1D/2D, Inertialize, Mask Layer, OneShotAction+Bus, FootIK+Jolt, RootMotion, BoneSocket & Retarget");
        }

        CookSettings cookSettings;
        cookSettings.ProjectPath = info.ProjectPath;
        cookSettings.AssetDirectory = info.AssetsDir;
        cookSettings.OutputDirectory = detachedDir;
        cookSettings.PackageName = "Data.kitepak";
        cookSettings.BakeMeshesToBinary = false;
        cookSettings.IncludeShaders = false;
        cookSettings.ExecutableDirectory = KITE_DETACHED_RUNTIME_DIR;
        cookSettings.CopyExecutables = true;
        cookSettings.RequireScriptsDll = true;
        const CookResult cookRes = ProjectCooker::CookProject(cookSettings);
        C11_CHECK(cookRes.Success && cookRes.RuntimeCopied && cookRes.ScriptsCopied,
                  ("AssetCooker staged detached C11 package: " + cookRes.ErrorMessage).c_str());

        C11_CHECK(VerifyPackagedEntriesAndExclusions(cookRes.PackagePath, true),
                  "Verified Data.kitepak runtime closure & EditorOnly/raw exclusions");

        if (mode == "cook") {
            // Run negative checks BEFORE deleting info.AssetsDir
            const auto negRoot = tempBase / ("kite_m19_c11_neg_" + stamp);
            TempDirCleanup cleanNeg{ negRoot, false };
            C11_CHECK(RunMissingRequiredRuntimeAssetNegativeChecks(info.AssetsDir, negRoot),
                      "Verified missing required .skelgeom / clip explicit diagnostics");
            // Parity test deletes authoringRoot & srcRetargetDir completely after loose sampling
            C11_CHECK(VerifyAuthoringVsMountedPackageParity(info, detachedDir, cookRes.PackagePath),
                      "Verified source-deleted mounted .kitepak animation parity");
            cleanDetached.KeepOnExit = false;
            return true;
        }

        // Delete authoring & retarget sources BEFORE launching detached KiteRuntime.exe
        std::error_code ec;
        std::filesystem::remove_all(srcRetargetDir, ec);
        std::filesystem::remove_all(authoringRoot, ec);
        C11_CHECK(!std::filesystem::exists(authoringRoot) && !std::filesystem::exists(srcRetargetDir),
                  "Removed all authoring & retarget sources before launching KiteRuntime");

        FileSystem::UnmountPackage();
        AssetManager::Shutdown();

#ifdef _WIN32
        const std::string backendFlag = (mode == "vulkan") ? "vulkan" : "d3d12";
        const std::string expectedBackend = (mode == "vulkan") ? "Vulkan" : "Direct3D 12";
        const auto runtimeExe = detachedDir / "KiteRuntime.exe";

        {
            uint32_t exitCode = 1;
            std::string log;
            C11_CHECK(RunDetachedExecutable(runtimeExe, detachedDir, "--check-content", detachedDir / "preflight.log", 60000u, exitCode, log),
                      "Executed C11 detached --check-content");
            C11_CHECK(exitCode == 0u && log.find("Compiled Runtime content preflight passed") != std::string::npos,
                      ("Detached --check-content passed (code=" + std::to_string(exitCode) + ")").c_str());
        }

        {
            uint32_t exitCode = 1;
            std::string log;
            const std::string args = "--backend=" + backendFlag + " --no-fallback --rhi-validation --frames=1 --capture-frame=c11_early.png";
            C11_CHECK(RunDetachedExecutable(runtimeExe, detachedDir, args, detachedDir / "early.log", 90000u, exitCode, log),
                      "Executed C11 detached early frame capture");
            C11_CHECK(exitCode == 0u && log.find("Runtime frames presented: 1") != std::string::npos &&
                      log.find("RUNTIME_FRAME_CAPTURED") != std::string::npos &&
                      log.find("ok=true") != std::string::npos,
                      ("C11 early capture exited cleanly (code=" + std::to_string(exitCode) + ")").c_str());
            C11_CHECK(VerifyNoGPUValidationErrors(log, expectedBackend, mode + " early"),
                      "C11 early run zero GPU validation errors");
            C11_CHECK(VerifyDetachedCapturePng(detachedDir / "c11_early.png", false, mode + " early"),
                      "C11 early PNG verified RefHero, HandWeapon socket, and RetargetCompanion");
        }

        {
            uint32_t exitCode = 1;
            std::string log;
            const std::string args = "--backend=" + backendFlag + " --no-fallback --rhi-validation --frames=90 --capture-frame=c11_late.png";
            C11_CHECK(RunDetachedExecutable(runtimeExe, detachedDir, args, detachedDir / "late.log", 90000u, exitCode, log),
                      "Executed C11 detached late frame capture");
            C11_CHECK(exitCode == 0u && log.find("Runtime frames presented: 90") != std::string::npos &&
                      log.find("RUNTIME_FRAME_CAPTURED") != std::string::npos &&
                      log.find("ok=true") != std::string::npos,
                      ("C11 late capture exited cleanly (code=" + std::to_string(exitCode) + ")").c_str());
            C11_CHECK(VerifyNoGPUValidationErrors(log, expectedBackend, mode + " late"),
                      "C11 late run zero GPU validation errors");
            C11_CHECK(VerifyDetachedCapturePng(detachedDir / "c11_late.png", true, mode + " late"),
                      "C11 late PNG verified RefHero, HandWeapon socket, and proportional retarget displacement");
        }
#else
        std::cerr << "Detached Runtime process launch is only implemented on Win32.\n";
        return false;
#endif

        cleanDetached.KeepOnExit = false;
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    Log::Init();
    std::string mode = (argc > 1 && argv[1]) ? ToLowerCopy(argv[1]) : "cook";
    if (mode != "cook" && mode != "dx12" && mode != "vulkan") {
        std::cerr << "Usage: KiteAnimationC11ReferenceTests [cook|dx12|vulkan]\n";
        return 1;
    }
    if (!RunMode(mode)) {
        std::cerr << "[AnimationC11Reference] " << mode << " FAIL\n";
        return 1;
    }
    std::cout << "[AnimationC11Reference] " << mode << " PASS\n";
    return 0;
}
