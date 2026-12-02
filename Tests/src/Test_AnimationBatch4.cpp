#include "AnimationTestHarness.hpp"

#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/AnimationIK.hpp>
#include <Kite/Animator.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/CharacterController.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/GLSkeletalMeshAdapter.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/PhysicsLayers.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/RenderCapabilities.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/SceneAnimationSystem.hpp>
#include <Kite/SceneCharacterBridge.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SimulationDriver.hpp>
#include <Kite/ScriptModule.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <string>
#include <variant>
#include <vector>

namespace {

    struct Batch4TempDir {
        std::filesystem::path Path;
        explicit Batch4TempDir(const char* prefix) {
            const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
            Path = std::filesystem::temp_directory_path() / (std::string(prefix) + "_" + std::to_string(tick));
            std::filesystem::create_directories(Path);
        }
        ~Batch4TempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Path, ec);
        }
    };

    struct JobSystemTestGuard {
        bool DidInit = false;
        JobSystemTestGuard() {
            if (!Kite::JobSystem::IsInitialized()) {
                Kite::JobSystem::Init(2);
                DidInit = true;
            }
        }
        ~JobSystemTestGuard() {
            if (DidInit) {
                Kite::JobSystem::Shutdown();
            }
        }
    };

    std::shared_ptr<const Kite::AnimationClip> BuildBatch4Clip(
        const Kite::AnimationClipDefinition& def,
        const Kite::Skeleton* rig) {
        auto clip = std::make_shared<Kite::AnimationClip>(def.Name, def.Duration, def.FrameRate);
        clip->SetEvents(def.Events);
        clip->SetSyncMarkers(def.SyncMarkers);
        clip->SetRootMotion(def.RootMotion);
        clip->SetCurves(def.Curves);
        clip->ReplaceChannels(def.Channels, rig);
        return clip;
    }

    std::shared_ptr<Kite::Skeleton> BuildBatch4BipedRig() {
        auto skel = std::make_shared<Kite::Skeleton>("Batch4Rig");
        auto addBone = [&](const char* name, int parent, const glm::vec3& pos) {
            Kite::Bone b;
            b.Name = name;
            b.ParentID = parent;
            b.HasExplicitBindTRS = true;
            b.BindTranslation = pos;
            b.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            b.BindScale = glm::vec3(1.0f);
            b.LocalTransform = glm::translate(glm::mat4(1.0f), pos);
            return skel->AddBone(b);
        };
        const int root   = addBone("Root",   -1,   glm::vec3(0.0f, 0.0f, 0.0f));
        const int pelvis = addBone("Pelvis", root, glm::vec3(0.0f, 1.0f, 0.0f));
        const int thighL = addBone("ThighL", pelvis, glm::vec3(-0.2f, 0.0f, 0.0f));
        const int calfL  = addBone("CalfL",  thighL, glm::vec3(0.0f, -0.45f, 0.0f));
        addBone("FootL", calfL, glm::vec3(0.0f, -0.45f, 0.0f));
        const int thighR = addBone("ThighR", pelvis, glm::vec3(0.2f, 0.0f, 0.0f));
        const int calfR  = addBone("CalfR",  thighR, glm::vec3(0.0f, -0.45f, 0.0f));
        addBone("FootR", calfR, glm::vec3(0.0f, -0.45f, 0.0f));
        addBone("HandR", pelvis, glm::vec3(0.5f, 0.5f, 0.0f));
        skel->ComputeInverseBindMatrices();
        return skel;
    }

    class EventReadingScript final : public Kite::ScriptableEntity {
    public:
        int ObservedEventCount = 0;
        std::string LastEventName;
        uint64_t LastTickSeen = 0;

        void OnFixedUpdate(Kite::Timestep /*ts*/) override {
            // ABI v4 check happens inside actual Scene pipeline via AnimationEventBufferComponent
        }

        void OnLateUpdate(Kite::Timestep /*ts*/) override {
            if (HasAnimationEvents()) {
                const auto* buf = GetAnimationEvents();
                if (buf && !buf->Events.empty()) {
                    ObservedEventCount += static_cast<int>(buf->Events.size());
                    LastEventName = buf->Events.back().EventName;
                    LastTickSeen = buf->TickIndex;
                }
            }
        }
    };

    bool TestPhysicsQueryFiltersAndSelfIgnore() {
        using namespace Kite;
        PhysicsScene ps;

        // Static floor with top Y = 0 (layer 0)
        BoxBodyProps floorProps;
        floorProps.Position = glm::vec3(0.0f, -1.0f, 0.0f);
        floorProps.HalfExtent = glm::vec3(20.0f, 1.0f, 20.0f);
        floorProps.IsDynamic = false;
        floorProps.LayerIndex = 0;
        const BodyID floorId = ps.CreateBox(floorProps);
        ANIMATION_CHECK(!floorId.IsInvalid(), "Created static ground body");

        // Dynamic/moving box above ground (layer 2, simulates attached weapon/armor rigid body)
        BoxBodyProps boxProps;
        boxProps.Position = glm::vec3(0.0f, 2.2f, 0.0f);
        boxProps.HalfExtent = glm::vec3(0.4f, 0.4f, 0.4f);
        boxProps.IsDynamic = true;
        boxProps.LayerIndex = 2;
        const BodyID movingBoxId = ps.CreateBox(boxProps);
        ANIMATION_CHECK(!movingBoxId.IsInvalid(), "Created moving box body");

        // Character capsule standing at (0, 0, 0) on layer 1 -> covers Y in [0.0, 1.6]
        CharacterControllerSettings ccSettings;
        ccSettings.HalfHeight = 0.5f;
        ccSettings.Radius = 0.3f;
        ccSettings.LayerIndex = 1;
        CharacterController cc(ps, glm::vec3(0.0f, 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), ccSettings);
        const BodyID innerBodyId = cc.GetInnerBodyID();
        ANIMATION_CHECK(!innerBodyId.IsInvalid(), "CharacterController exposes valid InnerBodyID");

        // Step once so broadphase optimizes static/moving transforms cleanly
        ps.Step(1.0f / 60.0f);

        // Unfiltered downward ray from Y=3.0 hits moving box first (Y ~ 2.6)
        RayCastHit unfilteredHit;
        ANIMATION_CHECK(ps.CastRay(glm::vec3(0.0f, 3.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 6.0f, unfilteredHit),
                        "Unfiltered CastRay hits upper moving collider");
        ANIMATION_CHECK(unfilteredHit.Position.y > 2.0f, "Unfiltered hit occurs above Y=2");

        // Ignore moving box only -> hits character inner capsule (Y ~ 1.6)
        const std::vector<BodyID> skipBoxBodies = { movingBoxId };
        RayCastHit capsuleHit;
        ANIMATION_CHECK(ps.CastRay(glm::vec3(0.0f, 3.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 6.0f, capsuleHit,
                                   0xFFFFFFFFu, true, BodyID(), skipBoxBodies),
                        "Ray ignoring moving box hits CharacterController InnerBody");
        ANIMATION_CHECK(capsuleHit.HitBodyID == innerBodyId && capsuleHit.Position.y > 0.5f,
                        "Ray hit reports character inner body");

        // Ignore BOTH moving box and character inner body -> CastRay & SphereCast hit floor at Y=0
        const std::vector<BodyID> skipSelfBodies = { movingBoxId, innerBodyId };
        RayCastHit rayGroundHit;
        ANIMATION_CHECK(ps.CastRay(glm::vec3(0.0f, 3.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 6.0f, rayGroundHit,
                                   0xFFFFFFFFu, true, BodyID(), skipSelfBodies),
                        "Filtered CastRay ignores self bodies and hits ground");
        ANIMATION_CHECK(AnimationTests::Near(rayGroundHit.Position.y, 0.0f, 0.02f), "Filtered CastRay lands on Y=0 ground");

        RayCastHit sweepGroundHit;
        ANIMATION_CHECK(ps.SphereCast(glm::vec3(0.0f, 3.0f, 0.0f), 0.05f, glm::vec3(0.0f, -1.0f, 0.0f), 6.0f, sweepGroundHit,
                                      0xFFFFFFFFu, true, BodyID(), skipSelfBodies),
                        "Filtered SphereCast ignores self bodies and hits ground");
        ANIMATION_CHECK(AnimationTests::Near(sweepGroundHit.Position.y, 0.0f, 0.02f) && sweepGroundHit.HitBodyID == floorId,
                        "Filtered SphereCast reports floor body cleanly at Y=0");

        // LayerMask filter for ground layer 0 only skips layers 1 & 2 without IgnoredBodies list
        RayCastHit layerGroundHit;
        ANIMATION_CHECK(ps.SphereCast(glm::vec3(0.0f, 3.0f, 0.0f), 0.05f, glm::vec3(0.0f, -1.0f, 0.0f), 6.0f, layerGroundHit,
                                      (1u << 0u), true),
                        "LayerMask layer-0 SphereCast skips moving actors automatically");
        ANIMATION_CHECK(layerGroundHit.HitBodyID == floorId && AnimationTests::Near(layerGroundHit.Position.y, 0.0f, 0.02f),
                        "LayerMask filtered sweep hits static floor at Y=0");

        return true;
    }

    bool TestSceneFootIKWithJoltStepAndMissingPhysicsFallback() {
        using namespace Kite;
        auto rig = BuildBatch4BipedRig();

        AnimationClipDefinition idleDef;
        idleDef.Id = "b4-idle"; idleDef.Name = "Idle"; idleDef.Duration = 1.0f;
        AnimatorControllerDefinition ctrl;
        ctrl.Id = "b4-ctrl"; ctrl.Name = "FootIKCtrl"; ctrl.EntryStateId = "s-idle";
        ctrl.States = { { "s-idle", "Idle", AnimationNodeType::Clip, "inline:idle", 1.0f, true } };
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            { "inline:idle", BuildBatch4Clip(idleDef, rig.get()) }
        };
        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips);
        ANIMATION_CHECK(sm != nullptr, "Compiled FootIK controller");

        auto ps = std::make_unique<PhysicsScene>();
        auto scene = std::make_shared<Scene>();

        // Floor top at Y = -0.25 everywhere
        {
            BoxBodyProps floorProps;
            floorProps.Position = glm::vec3(0.0f, -1.25f, 0.0f);
            floorProps.HalfExtent = glm::vec3(20.0f, 1.0f, 20.0f);
            floorProps.IsDynamic = false;
            ps->CreateBox(floorProps);
        }
        // Raised step top at Y = 0.0 on X in [0.05, 2.05] (right leg X = +0.2 hits 0.0, left leg X = -0.2 hits -0.25!)
        {
            BoxBodyProps stepProps;
            stepProps.Position = glm::vec3(1.05f, -0.125f, 0.0f);
            stepProps.HalfExtent = glm::vec3(1.0f, 0.125f, 2.0f);
            stepProps.IsDynamic = false;
            ps->CreateBox(stepProps);
        }

        auto hero = scene->CreateEntity("FootIKHero");
        auto animator = std::make_shared<Animator>(rig);
        animator->SetStateMachine(sm);
        hero.AddComponent<AnimatorComponent>(animator);

        auto& ccc = hero.AddComponent<CharacterControllerComponent>();
        ccc.Settings.HalfHeight = 0.5f;
        ccc.Settings.Radius = 0.3f;

        auto& ik = hero.AddComponent<FootIKComponent>();
        ik.Enabled = true;
        ik.Config.PelvisBoneName = "Pelvis";
        ik.Config.MaxPelvisStepDown = 0.4f;
        ik.Config.MaxPelvisStepUp = 0.1f;
        ik.Config.PelvisSmoothSpeed = 300.0f;
        ik.Config.FootSmoothSpeed = 300.0f;
        ik.Config.Feet = {
            { "foot_l", "Left",  "ThighL", "CalfL", "FootL", glm::vec3(0.0f, 0.0f, 1.0f), 0.1f, 0.5f, 1.2f, 0.04f, glm::radians(50.0f), 1.0f },
            { "foot_r", "Right", "ThighR", "CalfR", "FootR", glm::vec3(0.0f, 0.0f, 1.0f), 0.1f, 0.5f, 1.2f, 0.04f, glm::radians(50.0f), 1.0f }
        };

        scene->OnRuntimeStart(ps.get());
        ANIMATION_CHECK(ccc.RuntimeController != nullptr, "FootIK hero runtime character created");

        const int footLIdx = rig->FindBoneIndex("FootL");
        const int calfRIdx = rig->FindBoneIndex("CalfR");
        const int footRIdx = rig->FindBoneIndex("FootR");
        ANIMATION_CHECK(footLIdx >= 0 && calfRIdx >= 0 && footRIdx >= 0, "Rig bone indices found");

        for (int i = 0; i < 6; ++i) {
            scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), ps.get());
        }

        const auto& globals = animator->GetGlobalMatrices();
        ANIMATION_CHECK(ik.Diagnostic.empty(), "FootIK executed without errors over Jolt step");
        ANIMATION_CHECK(AnimationTests::Near(ik.RuntimeState.SmoothedPelvisOffsetY, -0.25f, 0.03f),
                        "Jolt step FootIK dropped pelvis ~ -0.25m");
        ANIMATION_CHECK(AnimationTests::Near(globals[static_cast<size_t>(footLIdx)][3].y, -0.15f, 0.03f),
                        "Left ankle reaches lowered floor (-0.25 + 0.1 sole)");
        ANIMATION_CHECK(AnimationTests::Near(globals[static_cast<size_t>(footRIdx)][3].y, 0.1f, 0.03f),
                        "Right ankle plants on raised Jolt step (0.0 + 0.1 sole)");
        ANIMATION_CHECK(globals[static_cast<size_t>(calfRIdx)][3].z > 0.05f,
                        "Right knee bends forward (+Z) ignoring self character capsule");

        // Graceful fallback when PhysicsScene is missing (bypass Scene::m_RuntimePhysicsScene fallback directly)
        SceneCharacterBridge::UpdateAnimationAndVFX(*scene, Timestep(1.0f / 60.0f), nullptr);
        ANIMATION_CHECK(!ik.Diagnostic.empty() && !ik.RuntimeState.ContinuityValid,
                        "Missing PhysicsScene resets IK continuity cleanly with explicit diagnostic");

        scene->OnRuntimeStop(ps.get());
        return true;
    }

    bool TestBoneSocketPersistenceRemappingCyclesAndEmitterSync() {
        using namespace Kite;
        Batch4TempDir tmp("kite_b4_sock");
        auto rig = BuildBatch4BipedRig();

        AnimationClipDefinition handMoveDef;
        handMoveDef.Id = "b4-hand"; handMoveDef.Name = "HandMove"; handMoveDef.Duration = 1.0f;
        {
            AnimationChannel ch; ch.BoneName = "HandR";
            ch.Positions = {
                { 0.0f, glm::vec3(0.5f, 0.5f, 0.0f) },
                { 1.0f, glm::vec3(1.5f, 1.0f, 0.5f) }
            };
            handMoveDef.Channels.push_back(ch);
        }
        AnimatorControllerDefinition ctrl;
        ctrl.Id = "b4-sock-ctrl"; ctrl.Name = "SockCtrl"; ctrl.EntryStateId = "s-move";
        ctrl.States = { { "s-move", "HandMove", AnimationNodeType::Clip, "inline:hand", 1.0f, false } };
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            { "inline:hand", BuildBatch4Clip(handMoveDef, rig.get()) }
        };
        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips);
        ANIMATION_CHECK(sm != nullptr, "Compiled hand-socket animation controller");

        auto scene = std::make_shared<Scene>();
        auto hero = scene->CreateEntity("Hero");
        hero.GetComponent<TransformComponent>().Translation = glm::vec3(2.0f, 0.0f, 0.0f);
        auto animator = std::make_shared<Animator>(rig);
        animator->SetStateMachine(sm);
        hero.AddComponent<AnimatorComponent>(animator);

        auto sword = scene->CreateEntity("Sword");
        sword.SetParent(hero, false);
        auto& bsc = sword.AddComponent<BoneSocketComponent>();
        bsc.SocketId = "sock-hand-r";
        bsc.SocketName = "RightHand";
        bsc.TargetEntityUUID = hero.GetUUID();
        bsc.BoneName = "HandR";
        bsc.LocalPosition = glm::vec3(0.0f, 0.25f, 0.0f);
        bsc.AttachmentOffsetPosition = glm::vec3(0.0f, 0.0f, 0.3f);

        auto muzzle = scene->CreateEntity("SwordMuzzle");
        muzzle.SetParent(sword, false);
        muzzle.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 0.2f);
        auto& vfx = muzzle.AddComponent<VFXComponent>();
        vfx.Active = true;
        vfx.AutoPlay = true;
        auto& mCfg = vfx.InlineDefinition.Emitters[0].Config;
        mCfg.PlayOnAwake = true;
        mCfg.SimulationSpace = ParticleSimulationSpace::World;
        mCfg.EmissionRate = 1200.0f;
        mCfg.Shape.Type = ParticleEmitterShapeType::Point;
        mCfg.InitialSpeed = FloatRange(0.0f, 0.0f);

        scene->OnRuntimeStart(nullptr);
        // Tick half-way across clip (0.5s): HandR object pos = Pelvis(0,1,0) + HandR(1.0, 0.75, 0.25) = (1.0, 1.75, 0.25).
        // WorldFromEntity = (2,0,0), JointFromSocket = (0,0.25,0), AttachmentOffset = (0,0,0.3)
        // Expected Sword world pos = (2+1.0, 1.75+0.25, 0.25+0.3) = (3.0, 2.0, 0.55)
        // Expected Muzzle world pos = (3.0, 2.0, 0.75)
        scene->ExecuteFixedTick(Timestep(0.5f), nullptr);

        ANIMATION_CHECK(bsc.HasValidWorldTransform && bsc.BindingDiagnostic.empty(),
                        "BoneSocket resolved posed joint transform cleanly");
        const glm::vec3 swordPos = glm::vec3(sword.GetWorldTransform()[3]);
        const glm::vec3 muzzlePos = glm::vec3(muzzle.GetWorldTransform()[3]);
        ANIMATION_CHECK(AnimationTests::Near(swordPos, glm::vec3(3.0f, 2.0f, 0.55f), 0.01f),
                        "Sword transform matches WorldFromEntity * ObjectFromJoint * JointFromSocket * SocketFromAttachment");
        ANIMATION_CHECK(AnimationTests::Near(muzzlePos, glm::vec3(3.0f, 2.0f, 0.75f), 0.01f),
                        "Child muzzle emitter transform updates in the SAME fixed tick");

        const auto* vfxInst = scene->GetVFXSystem().GetEntityInstance(*scene, static_cast<entt::entity>(muzzle));
        ANIMATION_CHECK(vfxInst && !vfxInst->Emitters.empty() && vfxInst->Emitters[0].System &&
                        vfxInst->Emitters[0].System->GetActiveParticleCount() > 0,
                        "Socket-attached VFXComponent spawns particles in the same fixed tick");
        const glm::vec3& firstParticlePos = vfxInst->Emitters[0].System->GetPool().GetPositions()[0];
        ANIMATION_CHECK(AnimationTests::Near(firstParticlePos, muzzlePos, 0.05f),
                        "Spawned world-space particle originates at resolved socket muzzle position");

        // Verify Scene::DuplicateEntity remaps BoneSocketComponent::TargetEntityUUID cleanly
        Entity heroCopy = scene->DuplicateEntity(hero);
        ANIMATION_CHECK((bool)heroCopy && heroCopy.GetChildCount() == 1, "Duplicated Hero with child Sword");
        Entity swordCopy = heroCopy.GetChildren()[0];
        ANIMATION_CHECK(swordCopy.HasComponent<BoneSocketComponent>() &&
                        swordCopy.GetComponent<BoneSocketComponent>().TargetEntityUUID == heroCopy.GetUUID(),
                        "DuplicateEntity remapped BoneSocket TargetEntityUUID to duplicated Hero UUID");

        // Verify SceneSerializer round-trip
        SceneSerializer ser(scene.get());
        const std::string serialized = ser.SerializeToString();
        ANIMATION_CHECK(!serialized.empty(), "Serialized scene containing BoneSocketComponent");
        auto scene2 = std::make_shared<Scene>();
        SceneSerializer deser(scene2.get());
        ANIMATION_CHECK(deser.DeserializeFromString(serialized), "Deserialized scene with BoneSocketComponent");
        Entity swordLoaded = scene2->GetEntityByUUID(sword.GetUUID());
        ANIMATION_CHECK((bool)swordLoaded && swordLoaded.HasComponent<BoneSocketComponent>() &&
                        swordLoaded.GetComponent<BoneSocketComponent>().BoneName == "HandR" &&
                        swordLoaded.GetComponent<BoneSocketComponent>().TargetEntityUUID == hero.GetUUID() &&
                        AnimationTests::Near(swordLoaded.GetComponent<BoneSocketComponent>().AttachmentOffsetPosition, glm::vec3(0.0f, 0.0f, 0.3f)),
                        "SceneSerializer preserved BoneSocketComponent target, bone, and attachment offset");

        // Verify PrefabSerializer round-trip + UUID remap
        const std::filesystem::path asmPath = tmp.Path / "SocketHero.kiteasset";
        ANIMATION_CHECK(PrefabSerializer::Serialize(asmPath, hero), "PrefabSerializer serialized Hero + Socket Sword");
        auto asmData = PrefabSerializer::LoadPrefabDocument(asmPath);
        ANIMATION_CHECK(asmData.IsValid && !asmData.RootNode.Children.empty() && asmData.RootNode.Children[0].HasComponent("BoneSocketComponent"),
                        "LoadPrefabDocument parsed BoneSocketComponent on child");
        const std::filesystem::path asmResaved = tmp.Path / "SocketHeroResaved.kiteasset";
        ANIMATION_CHECK(PrefabSerializer::SavePrefabDocument(asmResaved, asmData), "SavePrefabDocument wrote BoneSocketComponent");

        auto scene3 = std::make_shared<Scene>();
        Entity spawnedHero = PrefabSerializer::Deserialize(asmResaved, scene3.get());
        ANIMATION_CHECK((bool)spawnedHero && spawnedHero.GetChildCount() == 1, "Spawned SocketHero prefab");
        Entity spawnedSword = spawnedHero.GetChildren()[0];
        ANIMATION_CHECK(spawnedSword.HasComponent<BoneSocketComponent>() &&
                        spawnedSword.GetComponent<BoneSocketComponent>().TargetEntityUUID == spawnedHero.GetUUID() &&
                        spawnedSword.GetComponent<BoneSocketComponent>().TargetEntityUUID != hero.GetUUID(),
                        "PrefabSerializer::Deserialize remapped BoneSocket TargetEntityUUID to spawned hero instance");

        // Cycle rejection + fallback transform preservation
        auto cycA = scene3->CreateEntity("CycleA");
        auto cycB = scene3->CreateEntity("CycleB");
        cycA.GetComponent<TransformComponent>().Translation = glm::vec3(9.0f, 1.0f, 2.0f);
        auto& bA = cycA.AddComponent<BoneSocketComponent>();
        bA.TargetEntityUUID = cycB.GetUUID();
        bA.BoneName = "HandR";
        auto& bB = cycB.AddComponent<BoneSocketComponent>();
        bB.TargetEntityUUID = cycA.GetUUID();
        bB.BoneName = "HandR";
        SceneCharacterBridge::ResolveBoneSockets(*scene3);
        ANIMATION_CHECK(!bA.BindingDiagnostic.empty() && !bB.BindingDiagnostic.empty() &&
                        !bA.HasValidWorldTransform && !bB.HasValidWorldTransform &&
                        AnimationTests::Near(cycA.GetComponent<TransformComponent>().Translation, glm::vec3(9.0f, 1.0f, 2.0f)),
                        "Cycle rejection preserves fallback TransformComponent and sets BindingDiagnostic");

        // Cross-scene target rejection
        auto crossSock = scene3->CreateEntity("CrossSock");
        crossSock.GetComponent<TransformComponent>().Translation = glm::vec3(-4.0f, 3.0f, 0.0f);
        auto& bCross = crossSock.AddComponent<BoneSocketComponent>();
        bCross.TargetEntityUUID = hero.GetUUID();
        bCross.TargetSceneInstanceId = scene->GetInstanceId(); // foreign scene!
        bCross.BoneName = "HandR";
        SceneCharacterBridge::ResolveBoneSockets(*scene3);
        ANIMATION_CHECK(!bCross.BindingDiagnostic.empty() && !bCross.HasValidWorldTransform &&
                        AnimationTests::Near(crossSock.GetComponent<TransformComponent>().Translation, glm::vec3(-4.0f, 3.0f, 0.0f)),
                        "Cross-scene BoneSocket binding rejected safely while preserving fallback transform");

        scene->OnRuntimeStop(nullptr);
        return true;
    }

    bool TestCharacterVFXMigratedToAnimationPhaseWithTrueFixedDt() {
        using namespace Kite;
        auto scene = std::make_shared<Scene>();
        auto actor = scene->CreateEntity("VFXRunner");

        auto& ccc = actor.AddComponent<CharacterControllerComponent>();
        ccc.IsGrounded = true;
        ccc.CurrentSpeed = 8.0f;
        ccc.Velocity = glm::vec3(8.0f, 0.0f, 0.0f);

        auto& cvfx = actor.AddComponent<CharacterVFXComponent>();
        cvfx.Enabled = true;
        cvfx.Config.FootstepMinSpeed = 0.5f;
        cvfx.Config.StrideLength = 1.0f;
        cvfx.Config.WalkPuffCount = 4;
        cvfx.Config.RunPuffCount = 4;

        scene->OnRuntimeStart(nullptr);
        ANIMATION_CHECK(cvfx.FootstepHandle.IsValid() && cvfx.LandingHandle.IsValid(),
                        "CharacterVFX SceneVFXSystem handles initialized");

        // Calling OnPostStepSync alone 5 times must NOT step CharacterVFX (legacy 0.016f path removed!)
        for (int i = 0; i < 5; ++i) {
            SceneCharacterBridge::OnPostStepSync(*scene, nullptr);
        }
        ANIMATION_CHECK(cvfx.Driver.GetFootstepCount() == 0 &&
                        scene->GetVFXSystem().GetCharacterActiveParticleCount(cvfx) == 0,
                        "CharacterVFX no longer runs inside OnPostStepSync with hardcoded 0.016f");

        // Run 3 AnimationVFX steps with fixedDt = 0.05s:
        // distance = 8.0 * 3 * 0.05 = 1.2m >= StrideLength(1.0m) -> 1 footstep!
        // (Had it used 0.016f instead of fixedDt, distance would be 0.384m -> 0 footsteps.)
        const Timestep fixedDt(0.05f);
        for (int i = 0; i < 3; ++i) {
            SceneCharacterBridge::UpdateAnimationAndVFX(*scene, fixedDt, nullptr);
        }
        ANIMATION_CHECK(cvfx.Driver.GetFootstepCount() == 1 &&
                        scene->GetVFXSystem().GetCharacterActiveParticleCount(cvfx) > 0,
                        "CharacterVFX updates in AnimationVFX phase using actual fixedDt");

        scene->OnRuntimeStop(nullptr);
        return true;
    }

    bool TestRootMotionPipelineArbitrationWallCollisionAndPurge() {
        using namespace Kite;
        auto rig = BuildBatch4BipedRig();

        AnimationClipDefinition walkRM;
        walkRM.Id = "b4-rm"; walkRM.Name = "WalkRM"; walkRM.Duration = 2.0f;
        walkRM.RootMotion.Mode = RootMotionMode::RootBone;
        walkRM.RootMotion.ExtractTranslationX = true;
        walkRM.RootMotion.ExtractTranslationZ = true;
        {
            AnimationChannel rootCh; rootCh.BoneName = "Root";
            rootCh.Positions = {
                { 0.0f, glm::vec3(0.0f, 0.0f, 0.0f) },
                { 2.0f, glm::vec3(0.0f, 0.0f, 6.0f) } // 3.0 m/s along +Z
            };
            walkRM.Channels.push_back(rootCh);
        }
        AnimatorControllerDefinition ctrl;
        ctrl.Id = "b4-rm-ctrl"; ctrl.Name = "RMCtrl"; ctrl.EntryStateId = "s-rm";
        ctrl.States = { { "s-rm", "WalkRM", AnimationNodeType::Clip, "inline:rm", 1.0f, true } };
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            { "inline:rm", BuildBatch4Clip(walkRM, rig.get()) }
        };
        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips);
        ANIMATION_CHECK(sm != nullptr, "Compiled root-motion controller");

        auto ps = std::make_unique<PhysicsScene>();
        auto scene = std::make_shared<Scene>();
        {
            BoxBodyProps floorProps;
            floorProps.Position = glm::vec3(0.0f, -1.0f, 0.0f);
            floorProps.HalfExtent = glm::vec3(30.0f, 1.0f, 30.0f);
            floorProps.IsDynamic = false;
            ps->CreateBox(floorProps);

            // Static wall at z = 0.8 (front face z = 0.7) to test Jolt wall collision
            BoxBodyProps wallProps;
            wallProps.Position = glm::vec3(0.0f, 1.0f, 0.8f);
            wallProps.HalfExtent = glm::vec3(5.0f, 2.0f, 0.1f);
            wallProps.IsDynamic = false;
            ps->CreateBox(wallProps);
        }

        auto runner = scene->CreateEntity("RMRunner");
        auto animator = std::make_shared<Animator>(rig);
        animator->SetStateMachine(sm);
        auto& ac = runner.AddComponent<AnimatorComponent>(animator);
        ac.ApplyRootMotion = true;

        auto& ccc = runner.AddComponent<CharacterControllerComponent>();
        ccc.Settings.HalfHeight = 0.5f;
        ccc.Settings.Radius = 0.3f;
        ccc.Settings.GroundAcceleration = 0.0f;
        ccc.Settings.GroundDeceleration = 0.0f;
        ccc.ConsumeRootMotion = true;

        // Also test missing-CharacterController diagnostic on a separate entity
        auto orphanAnim = scene->CreateEntity("MissingCCActor");
        auto& orphanAc = orphanAnim.AddComponent<AnimatorComponent>(animator->Clone());
        orphanAc.ApplyRootMotion = true;

        scene->OnRuntimeStart(ps.get());
        const float dt = 1.0f / 30.0f;

        // Tick 1: AnimationVFX queues PendingRootMotion for Tick 2 FixedControls; character has not moved in Z yet!
        scene->ExecuteFixedTick(Timestep(dt), ps.get());
        ANIMATION_CHECK(ccc.PendingRootMotion.Valid && AnimationTests::Near(ccc.PendingRootMotion.LocalTranslation.z, 0.1f, 1e-3f),
                        "Tick N queues PendingRootMotion for FixedControls N+1");
        ANIMATION_CHECK(runner.GetComponent<TransformComponent>().Translation.z < 0.02f,
                        "Tick 1 does not retroactively move before FixedControls N+1");
        ANIMATION_CHECK(!orphanAc.BindingDiagnostic.empty(),
                        "Entity with ApplyRootMotion=true and no CharacterController reports explicit diagnostic");

        // Tick 2: FixedControls N+1 consumes PendingRootMotion once -> moves +Z by ~0.1m via Jolt CharacterVirtual
        scene->ExecuteFixedTick(Timestep(dt), ps.get());
        const float zAfterTick2 = runner.GetComponent<TransformComponent>().Translation.z;
        ANIMATION_CHECK(zAfterTick2 > 0.07f && ccc.IsGrounded,
                        "FixedControls N+1 consumes PendingRootMotion and advances grounded character along +Z");

        ANIMATION_CHECK(ccc.PendingRootMotion.SourceTick == scene->GetLastCommittedTickId(),
                        "Root motion publishes the same tick identity as the scene");
        ccc.PendingRootMotion.SourceTick = 0;
        scene->ExecuteFixedTick(Timestep(dt), ps.get());
        ANIMATION_CHECK(std::abs(runner.GetComponent<TransformComponent>().Translation.z - zAfterTick2) < 0.02f,
                        "FixedControls discards root motion from a stale source tick");
        ++ccc.PendingRootMotion.AnimatorGeneration;
        scene->ExecuteFixedTick(Timestep(dt), ps.get());
        ANIMATION_CHECK(std::abs(runner.GetComponent<TransformComponent>().Translation.z - zAfterTick2) < 0.02f,
                        "FixedControls discards root motion from an obsolete animator generation");

        // Explicit input priority over root motion: set MoveDirection = (1, 0, 0) while root motion wants +Z
        ccc.MoveDirection = glm::vec3(1.0f, 0.0f, 0.0f);
        const float zBeforeOverride = runner.GetComponent<TransformComponent>().Translation.z;
        scene->ExecuteFixedTick(Timestep(dt), ps.get());
        ANIMATION_CHECK(runner.GetComponent<TransformComponent>().Translation.x > 0.07f &&
                        std::abs(runner.GetComponent<TransformComponent>().Translation.z - zBeforeOverride) < 0.02f,
                        "Explicit MoveDirection overrides PendingRootMotion and drains queued request");
        ccc.MoveDirection = glm::vec3(0.0f);

        // Continue root motion toward Jolt wall at z = 0.7 (20 ticks -> 2.0m desired, wall clamps capsule <= 0.45m)
        for (int i = 0; i < 20; ++i) {
            scene->ExecuteFixedTick(Timestep(dt), ps.get());
        }
        ANIMATION_CHECK(runner.GetComponent<TransformComponent>().Translation.z < 0.50f,
                        "Root motion respects Jolt static wall collision instead of tunneling");

        // Verify purge on Pause / Teleport / Rebind / Stop
        ANIMATION_CHECK(ccc.PendingRootMotion.Valid, "Queue holds next tick request before pause purge");
        SceneCharacterBridge::OnRuntimePause(*scene, true);
        ANIMATION_CHECK(!ccc.PendingRootMotion.Valid, "OnRuntimePause purges PendingRootMotion");

        scene->ExecuteFixedTick(Timestep(dt), ps.get());
        ANIMATION_CHECK(ccc.PendingRootMotion.Valid, "Resumed tick re-queues PendingRootMotion");
        SceneCharacterBridge::NotifyCharacterTeleported(*scene, (entt::entity)runner);
        ANIMATION_CHECK(!ccc.PendingRootMotion.Valid, "NotifyCharacterTeleported purges PendingRootMotion");

        scene->ExecuteFixedTick(Timestep(dt), ps.get());
        ANIMATION_CHECK(ccc.PendingRootMotion.Valid, "Tick queues PendingRootMotion before rebind purge");
        SceneCharacterBridge::NotifyControllerRebound(*scene, (entt::entity)runner);
        ANIMATION_CHECK(!ccc.PendingRootMotion.Valid, "NotifyControllerRebound purges PendingRootMotion");

        scene->OnRuntimeStop(ps.get());
        return true;
    }

    bool TestAnimationEventBufferSceneBusPreviewAndScriptABI() {
        using namespace Kite;
        static_assert(KITE_SCRIPT_ABI_VERSION == 5, "M17 Batch 4 must preserve KITE_SCRIPT_ABI_VERSION == 5");
        ANIMATION_CHECK(KITE_SCRIPT_ABI_VERSION == 5, "KITE_SCRIPT_ABI_VERSION remains 5");

        auto rig = BuildBatch4BipedRig();
        AnimationClipDefinition evClip;
        evClip.Id = "b4-ev"; evClip.Name = "StepClip"; evClip.Duration = 1.0f;
        evClip.Events = { { "ev-1", "Footstep", 0.25f, "dirt", 1.0f, 3 } };

        AnimatorControllerDefinition ctrl;
        ctrl.Id = "b4-ev-ctrl"; ctrl.Name = "EvCtrl"; ctrl.EntryStateId = "s-ev";
        ctrl.States = { { "s-ev", "StepClip", AnimationNodeType::Clip, "inline:ev", 1.0f, false } };
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            { "inline:ev", BuildBatch4Clip(evClip, rig.get()) }
        };
        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips);
        ANIMATION_CHECK(sm != nullptr, "Compiled event controller");

        auto scene = std::make_shared<Scene>();
        auto actor = scene->CreateEntity("EventHero");
        auto animator = std::make_shared<Animator>(rig);
        animator->SetStateMachine(sm);
        actor.AddComponent<AnimatorComponent>(animator);

        auto& ssc = actor.AddComponent<ScriptStackComponent>();
        ssc.AddScript<EventReadingScript>("EventReadingScript");

        std::vector<std::string> busEvents;
        const uint64_t listenerId = scene->GetEventBus().Subscribe("Footstep", UUID{ 0 },
            [&](const SceneEvent& ev) {
                if (ev.SenderUUID == actor.GetUUID()) {
                    std::string param;
                    if (const auto* s = std::get_if<std::string>(&ev.Payload)) param = *s;
                    busEvents.push_back(ev.Name + ":" + param);
                }
            });
        ANIMATION_CHECK(listenerId != 0, "Subscribed to Scene Event Bus");

        scene->OnRuntimeStart(nullptr);
        auto* script = ssc.GetScript<EventReadingScript>();
        ANIMATION_CHECK(script != nullptr, "Bound ABI-safe EventReadingScript instance");

        // Tick 1: crosses 0.25s Footstep event
        scene->StepSimulation(Timestep(0.5f), nullptr);
        ANIMATION_CHECK(busEvents.size() == 1 && busEvents[0] == "Footstep:dirt",
                        "Scene Event Bus dispatched live gameplay event");
        ANIMATION_CHECK(actor.HasComponent<AnimationEventBufferComponent>() &&
                        actor.GetComponent<AnimationEventBufferComponent>().Events.size() == 1 &&
                        actor.GetComponent<AnimationEventBufferComponent>().Events[0].EventName == "Footstep",
                        "AnimationEventBufferComponent holds committed events for tick");
        ANIMATION_CHECK(script->ObservedEventCount == 1 && script->LastEventName == "Footstep",
                        "ScriptableEntity observed per-tick animation event via non-virtual ABI-safe helpers");

        // Tick 2: no event crossed -> AnimationEventBufferComponent cleared at start of fixed tick
        scene->StepSimulation(Timestep(0.25f), nullptr);
        ANIMATION_CHECK(actor.GetComponent<AnimationEventBufferComponent>().Events.empty(),
                        "AnimationEventBufferComponent clears on next fixed tick without replaying stale events");

        // Preview scene gating: resets clip & sets IsPreviewScene(true) -> Event Bus must NOT fire!
        animator->Reset();
        scene->SetIsPreviewScene(true);
        busEvents.clear();
        scene->StepSimulation(Timestep(0.5f), nullptr);
        ANIMATION_CHECK(busEvents.empty(), "Preview scene suppresses Scene Event Bus dispatch");

        scene->GetEventBus().Unsubscribe(listenerId);
        scene->OnRuntimeStop(nullptr);
        return true;
    }

} // namespace

#include <Kite/SceneSerializer.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <cstring>
#include <filesystem>

namespace {

    std::shared_ptr<const Kite::SkeletalMesh> BuildMinimalBatch4SkinnedMesh(
        const std::shared_ptr<const Kite::Skeleton>& rig) {
        using namespace Kite;
        const int footLIdx = rig ? rig->FindBoneIndex("FootL") : -1;
        SkeletalMeshData data;
        data.Name = "Batch4MinimalHero";
        data.SkeletonRef = rig;

        SkeletalVertex v0, v1, v2;
        v0.Position = glm::vec3(-0.2f, 0.0f, 0.0f);
        v1.Position = glm::vec3(0.2f, 0.0f, 0.0f);
        v2.Position = glm::vec3(0.0f, 0.3f, 0.0f);
        for (auto* v : { &v0, &v1, &v2 }) {
            v->Normal = glm::vec3(0.0f, 0.0f, 1.0f);
            v->AddBoneData(footLIdx >= 0 ? footLIdx : 0, 1.0f);
            v->NormalizeWeights(0);
        }
        data.Vertices = { v0, v1, v2 };
        data.Indices = { 0, 1, 2 };
        data.Submeshes = { { 0, 3, 0 } };
        data.MaterialSlots = { { "slot_body", "Body", "assets/mat_body.kitemat" } };
        data.ComputeTangents();
        data.ComputeJointInfluenceBounds();
        std::string diag;
        return SkeletalMesh::Create(std::move(data), &diag);
    }

    bool TestParallelAnimationEvaluationAndDeterministicEventOrder() {
        using namespace Kite;
        auto rig = BuildBatch4BipedRig();

        AnimationClipDefinition clipDef;
        clipDef.Id = "b4-m19-par-walk";
        clipDef.Name = "ParWalk";
        clipDef.Duration = 1.0f;
        clipDef.FrameRate = 60.0f;
        {
            AnimationChannel thigh;
            thigh.BoneName = "ThighL";
            thigh.Rotations = {
                { 0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) },
                { 1.0f, glm::angleAxis(glm::radians(60.0f), glm::vec3(1.0f, 0.0f, 0.0f)) }
            };
            clipDef.Channels.push_back(thigh);

            AnimationEventDefinition evt;
            evt.Id = "evt-step";
            evt.Name = "Step";
            evt.Time = 0.25f;
            evt.StringParam = "left";
            evt.FloatParam = 1.5f;
            evt.IntParam = 7;
            evt.JointRef = "FootL";
            clipDef.Events.push_back(evt);

            AnimationFloatCurve curve;
            curve.Id = "cur-pow";
            curve.Name = "Power";
            curve.Interpolation = AnimationInterpolation::Linear;
            curve.Keys = { { 0.0f, 0.0f }, { 1.0f, 2.0f } };
            clipDef.Curves.push_back(curve);
        }

        AnimatorControllerDefinition ctrl;
        ctrl.Id = "b4-m19-par-ctrl";
        ctrl.Name = "ParCtrl";
        ctrl.EntryStateId = "s-walk";
        ctrl.States = { { "s-walk", "Walk", AnimationNodeType::Clip, "inline:walk", 1.0f, true } };
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            { "inline:walk", BuildBatch4Clip(clipDef, rig.get()) }
        };
        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips);
        ANIMATION_CHECK(sm != nullptr, "Compiled M19 parallel test controller");

        auto protoAnimator = std::make_shared<Animator>(rig);
        protoAnimator->SetStateMachine(sm);

        auto scene = std::make_shared<Scene>();
        constexpr int kActors = 40;
        std::vector<UUID> expectedOrder;
        std::vector<std::shared_ptr<Animator>> serialRefs;
        expectedOrder.reserve(kActors);
        serialRefs.reserve(kActors);

        for (int i = 0; i < kActors; ++i) {
            auto e = scene->CreateEntity("ParActor_" + std::to_string(i));
            expectedOrder.push_back(e.GetUUID());
            auto cloneA = protoAnimator->Clone();
            auto cloneRef = protoAnimator->Clone();
            e.AddComponent<AnimatorComponent>(cloneA);
            serialRefs.push_back(cloneRef);
        }

        std::vector<UUID> observedOrder;
        observedOrder.reserve(kActors);
        scene->GetEventBus().Subscribe("Step", UUID(999999ull), [&](const SceneEvent& ev) {
            observedOrder.push_back(ev.SenderUUID);
        });

        scene->OnRuntimeStart(nullptr);
        const float dt = 1.0f / 60.0f;
        PoseEvalScratch refScratch;
        for (int step = 0; step < 18; ++step) {
            scene->ExecuteFixedTick(Timestep(dt), nullptr);
            for (int i = 0; i < kActors; ++i) {
                serialRefs[i]->UpdateAndPrune(dt, refScratch, 0);
                serialRefs[i]->ExecuteActiveOps(refScratch, 0);
            }
        }
        scene->GetEventBus().Drain();

        ANIMATION_CHECK(observedOrder.size() == static_cast<size_t>(kActors),
                        "All 40 parallel actors emitted the committed animation event once");
        ANIMATION_CHECK(observedOrder == expectedOrder,
                        "Parallel SceneEventBus dispatch order is strictly ascending by entity");

        for (int i = 0; i < kActors; ++i) {
            auto e = scene->GetEntityByUUID(expectedOrder[i]);
            ANIMATION_CHECK(e, "Parallel actor entity lookup valid");
            const auto& ac = e.GetComponent<AnimatorComponent>();
            const auto& parPose = ac.AnimatorInstance->GetCurrentPose().Transforms;
            const auto& refPose = serialRefs[i]->GetCurrentPose().Transforms;
            const auto& parMats = ac.AnimatorInstance->GetSkinningMatrices();
            const auto& refMats = serialRefs[i]->GetSkinningMatrices();
            ANIMATION_CHECK(parPose.size() == refPose.size() && parMats.size() == refMats.size(),
                            "Parallel vs serial pose/matrix count match");
            ANIMATION_CHECK(std::memcmp(parPose.data(), refPose.data(), parPose.size() * sizeof(BoneTransform)) == 0,
                            "Parallel pose evaluation matches serial reference bit-for-bit");
            ANIMATION_CHECK(std::memcmp(parMats.data(), refMats.data(), parMats.size() * sizeof(glm::mat4)) == 0,
                            "Parallel skinning matrices match serial reference bit-for-bit");
            ANIMATION_CHECK(AnimationTests::Near(ac.GetCurveValue("Power"), serialRefs[i]->GetCurveValue("Power"), 1e-6f),
                            "Parallel float curve matches serial reference");
        }
        return true;
    }

    bool TestPrePhysicsTargetPoseOptInGateAndNoDoubleStep() {
        using namespace Kite;
        auto rig = BuildBatch4BipedRig();

        AnimationClipDefinition clipDef;
        clipDef.Id = "b4-m19-prephys";
        clipDef.Name = "PrePhys";
        clipDef.Duration = 1.0f;
        {
            AnimationChannel thigh;
            thigh.BoneName = "ThighL";
            thigh.Rotations = {
                { 0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) },
                { 1.0f, glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f)) }
            };
            clipDef.Channels.push_back(thigh);
        }

        AnimatorControllerDefinition ctrl;
        ctrl.Id = "b4-m19-pp-ctrl";
        ctrl.Name = "PrePhysCtrl";
        ctrl.EntryStateId = "s-idle";
        ctrl.States = { { "s-idle", "Idle", AnimationNodeType::Clip, "inline:pp", 1.0f, true } };
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            { "inline:pp", BuildBatch4Clip(clipDef, rig.get()) }
        };
        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips);
        ANIMATION_CHECK(sm != nullptr, "Compiled PrePhysics test controller");

        auto animOptOut = std::make_shared<Animator>(rig);
        animOptOut->SetStateMachine(sm);
        auto animOptIn = animOptOut->Clone();

        auto scene = std::make_shared<Scene>();
        auto eOut = scene->CreateEntity("OptOutActor");
        auto& acOut = eOut.AddComponent<AnimatorComponent>(animOptOut);
        acOut.RequiresPrePhysicsPose = false;

        auto eIn = scene->CreateEntity("OptInActor");
        auto& acIn = eIn.AddComponent<AnimatorComponent>(animOptIn);
        acIn.RequiresPrePhysicsPose = true;

        scene->OnRuntimeStart(nullptr);
        const float timeBeforeControls = acIn.AnimatorInstance->GetStateMachine()->GetCurrentStateTime();
        scene->ExecuteFixedControlsPhase(Timestep(0.25f), nullptr);

        ANIMATION_CHECK(!acOut.PrePhysicsPoseEvaluated,
                        "Gate 1 skips actors with RequiresPrePhysicsPose == false");
        ANIMATION_CHECK(acIn.PrePhysicsPoseEvaluated,
                        "Gate 1 evaluates actors with RequiresPrePhysicsPose == true");
        ANIMATION_CHECK(AnimationTests::Near(acIn.AnimatorInstance->GetStateMachine()->GetCurrentStateTime(), timeBeforeControls, 1e-6f),
                        "Gate 1 evaluates pre-physics pose at dt=0 without advancing clip clock");

        // Now run 1 complete fixed tick (FixedControls + AnimationVFX) and verify zero double-stepping.
        scene->ExecuteFixedTick(Timestep(0.25f), nullptr);
        ANIMATION_CHECK(AnimationTests::Near(acIn.AnimatorInstance->GetStateMachine()->GetCurrentStateTime(), 0.25f, 1e-5f) &&
                        AnimationTests::Near(acOut.AnimatorInstance->GetStateMachine()->GetCurrentStateTime(), 0.25f, 1e-5f),
                        "PrePhysics opt-in actor advances clip time by exact 1x fixedDt without double-step");
        const auto& poseIn = acIn.AnimatorInstance->GetCurrentPose().Transforms;
        const auto& poseOut = acOut.AnimatorInstance->GetCurrentPose().Transforms;
        ANIMATION_CHECK(std::memcmp(poseIn.data(), poseOut.data(), poseIn.size() * sizeof(BoneTransform)) == 0,
                        "PrePhysics opt-in actor final tick pose matches opt-out actor identically");
        return true;
    }

    bool TestSimulationClockPresentationLerpAndZeroClockMutation() {
        using namespace Kite;
        auto rig = BuildBatch4BipedRig();
        auto skelMesh = BuildMinimalBatch4SkinnedMesh(rig);
        ANIMATION_CHECK(skelMesh != nullptr, "Built minimal skinned mesh for presentation test");

        AnimationClipDefinition clipDef;
        clipDef.Id = "b4-m19-pres";
        clipDef.Name = "PresClip";
        clipDef.Duration = 1.0f;
        {
            AnimationChannel thigh;
            thigh.BoneName = "ThighL";
            thigh.Rotations = {
                { 0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) },
                { 1.0f, glm::angleAxis(glm::radians(80.0f), glm::vec3(1.0f, 0.0f, 0.0f)) }
            };
            clipDef.Channels.push_back(thigh);
        }

        AnimatorControllerDefinition ctrl;
        ctrl.Id = "b4-m19-pres-ctrl";
        ctrl.Name = "PresCtrl";
        ctrl.EntryStateId = "s-pres";
        ctrl.States = { { "s-pres", "Pres", AnimationNodeType::Clip, "inline:pres", 1.0f, true } };
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            { "inline:pres", BuildBatch4Clip(clipDef, rig.get()) }
        };
        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips);
        ANIMATION_CHECK(sm != nullptr, "Compiled presentation lerp controller");

        auto animator = std::make_shared<Animator>(rig);
        animator->SetStateMachine(sm);

        auto scene = std::make_shared<Scene>();
        auto hero = scene->CreateEntity("PresHero");
        hero.AddComponent<SkeletalMeshComponent>(skelMesh);
        auto& ac = hero.AddComponent<AnimatorComponent>(animator);

        auto prop = scene->CreateEntity("PresSocketProp");
        auto& bsc = prop.AddComponent<BoneSocketComponent>();
        bsc.TargetEntityUUID = hero.GetUUID();
        bsc.BoneName = "FootL";
        MeshInstance3D propMesh;
        propMesh.AssetPath = "builtin://cube";
        prop.AddComponent<MeshInstance3D>(propMesh);

        SimulationDriver driver(0.10f);
        scene->OnRuntimeStart(nullptr);

        // Tick 1 at X = 0.0f
        hero.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 0.0f);
        driver.ExecuteFixedTick(0.10f, *scene, nullptr);

        // Tick 2 via AdvanceFrame(0.125f): advances 1 tick at X = 10.0f and leaves accumulator = 0.025s (alpha = 0.25)
        hero.GetComponent<TransformComponent>().Translation = glm::vec3(10.0f, 0.0f, 0.0f);
        scene->UpdateWorldTransforms();
        const uint32_t ticks = driver.AdvanceFrame(0.125f, *scene, nullptr);
        ANIMATION_CHECK(ticks == 1, "AdvanceFrame executed 1 fixed tick");
        ANIMATION_CHECK(AnimationTests::Near(scene->GetPresentationAlpha(), 0.25f, 1e-4f),
                        "SimulationDriver publishes fractional clock alpha to Scene presentation alpha");

        const float clockTimeBefore = animator->GetStateMachine()->GetCurrentStateTime();
        const uint64_t tickIndexBefore = ac.CurrTickIndex;

        auto extractAt = [&](float alpha) {
            SceneExtractionOptions opts;
            opts.PresentationAlphaOverride = alpha;
            return ExtractRenderWorld(*scene, opts);
        };

        const RenderWorld w0 = extractAt(0.0f);
        const RenderWorld w25 = extractAt(0.25f);
        const RenderWorld w50 = extractAt(0.50f);
        const RenderWorld w10 = extractAt(1.0f);

        ANIMATION_CHECK(w0.Skins.size() == 1 && w25.Skins.size() == 1 && w50.Skins.size() == 1 && w10.Skins.size() == 1,
                        "Extracted skinned entity cleanly at all alpha samples");
        ANIMATION_CHECK(w0.Meshes.size() == 1 && w25.Meshes.size() == 1 && w50.Meshes.size() == 1 && w10.Meshes.size() == 1,
                        "Extracted socket prop mesh cleanly at all alpha samples");

        ANIMATION_CHECK(AnimationTests::Near(w0.Skins[0].WorldTransform[3].x, 0.0f, 1e-4f) &&
                        AnimationTests::Near(w25.Skins[0].WorldTransform[3].x, 2.5f, 1e-4f) &&
                        AnimationTests::Near(w50.Skins[0].WorldTransform[3].x, 5.0f, 1e-4f) &&
                        AnimationTests::Near(w10.Skins[0].WorldTransform[3].x, 10.0f, 1e-4f),
                        "Skinned entity presentation world transform interpolates across alpha=0,0.25,0.5,1");

        const int footLIdx = rig->FindBoneIndex("FootL");
        ANIMATION_CHECK(footLIdx >= 0 && static_cast<size_t>(footLIdx) < w10.Skins[0].BoneMatrices.size(),
                        "FootL bone matrix present in extracted palette");
        const float y0 = w0.Skins[0].BoneMatrices[footLIdx][3].y;
        const float y50 = w50.Skins[0].BoneMatrices[footLIdx][3].y;
        const float y10 = w10.Skins[0].BoneMatrices[footLIdx][3].y;
        ANIMATION_CHECK(std::abs(y0 - y10) > 1e-4f &&
                        y50 > std::min(y0, y10) && y50 < std::max(y0, y10),
                        "Presentation skinning matrices slerp strictly between PrevTick and CurrTick poses");

        glm::mat4 sock50(1.0f);
        ANIMATION_CHECK(SceneAnimationSystem::ResolvePresentationSocketTransform(*scene, (entt::entity)prop, 0.5f, sock50),
                        "ResolvePresentationSocketTransform succeeded at alpha=0.5");
        ANIMATION_CHECK(AnimationTests::Near(sock50[3].x, w50.Meshes[0].WorldTransform[3].x, 1e-4f) &&
                        w0.Meshes[0].WorldTransform[3].x < w25.Meshes[0].WorldTransform[3].x &&
                        w25.Meshes[0].WorldTransform[3].x < w50.Meshes[0].WorldTransform[3].x &&
                        w50.Meshes[0].WorldTransform[3].x < w10.Meshes[0].WorldTransform[3].x,
                        "Socket prop presentation world transform interpolates monotonically across alphas");

        ANIMATION_CHECK(animator->GetStateMachine()->GetCurrentStateTime() == clockTimeBefore &&
                        ac.CurrTickIndex == tickIndexBefore,
                        "Repeated ExtractRenderWorld calls never mutate simulation clock or tick index");

        driver.Pause();
        driver.RequestSingleStep();
        driver.AdvanceFrame(0.016f, *scene, nullptr);
        ANIMATION_CHECK(AnimationTests::Near(scene->GetPresentationAlpha(), 1.0f, 1e-6f),
                        "Single-step forces presentation alpha to 1.0");
        return true;
    }

    bool TestPresentationTeleportDiscontinuitySnap() {
        using namespace Kite;
        auto rig = BuildBatch4BipedRig();
        auto skelMesh = BuildMinimalBatch4SkinnedMesh(rig);

        AnimationClipDefinition clipDef;
        clipDef.Id = "b4-m19-tp";
        clipDef.Name = "TeleportClip";
        clipDef.Duration = 1.0f;
        AnimatorControllerDefinition ctrl;
        ctrl.Id = "b4-m19-tp-ctrl";
        ctrl.Name = "TeleportCtrl";
        ctrl.EntryStateId = "s-tp";
        ctrl.States = { { "s-tp", "TP", AnimationNodeType::Clip, "inline:tp", 1.0f, true } };
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            { "inline:tp", BuildBatch4Clip(clipDef, rig.get()) }
        };
        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips);
        auto animator = std::make_shared<Animator>(rig);
        animator->SetStateMachine(sm);

        auto scene = std::make_shared<Scene>();
        auto hero = scene->CreateEntity("TeleportHero");
        hero.AddComponent<SkeletalMeshComponent>(skelMesh);
        auto& ac = hero.AddComponent<AnimatorComponent>(animator);

        scene->OnRuntimeStart(nullptr);
        hero.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f);
        scene->ExecuteFixedTick(Timestep(0.1f), nullptr);
        hero.GetComponent<TransformComponent>().Translation = glm::vec3(1.0f, 0.0f, 0.0f);
        scene->ExecuteFixedTick(Timestep(0.1f), nullptr);
        ANIMATION_CHECK(ac.HasPresentationHistory, "Presentation history established prior to teleport");

        SceneCharacterBridge::NotifyCharacterTeleported(*scene, (entt::entity)hero);
        ANIMATION_CHECK(!ac.HasPresentationHistory, "NotifyCharacterTeleported invalidates stale presentation history");
        hero.GetComponent<TransformComponent>().Translation = glm::vec3(50.0f, 0.0f, 0.0f);
        scene->UpdateWorldTransforms();

        SceneExtractionOptions opts;
        opts.PresentationAlphaOverride = 0.5f;
        const RenderWorld world = ExtractRenderWorld(*scene, opts);
        ANIMATION_CHECK(world.Skins.size() == 1 && AnimationTests::Near(world.Skins[0].WorldTransform[3].x, 50.0f, 1e-4f),
                        "Post-teleport ExtractRenderWorld snaps immediately to new transform at alpha=0.5");

        AnimationPose outPose;
        std::vector<glm::mat4> outGlobals, outSkins;
        glm::mat4 outWorld(1.0f);
        ANIMATION_CHECK(SceneAnimationSystem::SamplePresentationPose(*scene, (entt::entity)hero, 0.5f,
                                                                     outPose, outGlobals, outSkins, &outWorld) &&
                        AnimationTests::Near(outWorld[3].x, 50.0f, 1e-4f),
                        "SamplePresentationPose snaps directly after teleport discontinuity");
        return true;
    }

    bool TestAnimatorComponentHelpersAndRequiresPrePhysicsPoseSerialization() {
        using namespace Kite;
        auto rig = BuildBatch4BipedRig();

        AnimationClipDefinition idleDef;
        idleDef.Id = "b4-m19-idle";
        idleDef.Name = "Idle";
        idleDef.Duration = 1.0f;
        {
            AnimationFloatCurve wc;
            wc.Id = "cur-wc";
            wc.Name = "WeightCurve";
            wc.Interpolation = AnimationInterpolation::Linear;
            wc.Keys = { { 0.0f, 0.0f }, { 1.0f, 10.0f } };
            idleDef.Curves.push_back(wc);
        }

        AnimationClipDefinition swingDef;
        swingDef.Id = "b4-m19-swing";
        swingDef.Name = "Swing";
        swingDef.Duration = 0.4f;
        {
            AnimationChannel ch;
            ch.BoneName = "ThighL";
            ch.Rotations = {
                { 0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) },
                { 0.4f, glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f)) }
            };
            swingDef.Channels.push_back(ch);
        }

        AnimatorControllerDefinition ctrl;
        ctrl.Id = "b4-m19-helper-ctrl";
        ctrl.Name = "HelperCtrl";
        ctrl.EntryStateId = "s-idle";
        ctrl.States = { { "s-idle", "Idle", AnimationNodeType::Clip, "inline:idle", 1.0f, true } };
        OneShotActionDefinition act;
        act.Id = "act-swing";
        act.Name = "Swing";
        act.ClipRef = "inline:swing";
        act.FadeInSeconds = 0.05f;
        act.FadeOutSeconds = 0.1f;
        act.SpeedMultiplier = 1.0f;
        act.EmitGameplayEvents = true;
        act.FadeMode = TransitionBlendMode::Inertialize;
        ctrl.Actions.push_back(act);

        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            { "inline:idle", BuildBatch4Clip(idleDef, rig.get()) },
            { "inline:swing", BuildBatch4Clip(swingDef, rig.get()) }
        };
        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips);
        ANIMATION_CHECK(sm != nullptr, "Compiled helper & OneShotAction test controller");

        auto animator = std::make_shared<Animator>(rig);
        animator->SetStateMachine(sm);

        auto scene = std::make_shared<Scene>();
        auto eTrue = scene->CreateEntity("HelperActor");
        auto& acTrue = eTrue.AddComponent<AnimatorComponent>(animator);
        acTrue.RequiresPrePhysicsPose = true;

        auto eFalse = scene->CreateEntity("OptOutActor");
        auto& acFalse = eFalse.AddComponent<AnimatorComponent>(animator->Clone());
        acFalse.RequiresPrePhysicsPose = false;

        scene->OnRuntimeStart(nullptr);
        scene->ExecuteFixedTick(Timestep(0.05f), nullptr);
        ANIMATION_CHECK(AnimationTests::Near(acTrue.GetCurveValue("WeightCurve"), 0.5f, 1e-4f),
                        "AnimatorComponent::GetCurveValue tracks clip float curve at t=0.05s");

        const ActionCommandResult playRes = acTrue.PlayAction("Swing");
        ANIMATION_CHECK(playRes.Status == ActionCommandStatus::Accepted && playRes.PlaybackHandle != 0,
                        "AnimatorComponent::PlayAction accepted OneShotAction");
        ANIMATION_CHECK(acTrue.IsActionActive(playRes.PlaybackHandle),
                        "AnimatorComponent::IsActionActive reports active immediately after trigger");

        scene->ExecuteFixedTick(Timestep(0.05f), nullptr);
        const ActionCommandResult cancelRes = acTrue.CancelAction(playRes.PlaybackHandle);
        ANIMATION_CHECK(cancelRes.Status == ActionCommandStatus::Cancelled,
                        "AnimatorComponent::CancelAction initiates fade-out cleanly");
        for (int i = 0; i < 8; ++i) {
            scene->ExecuteFixedTick(Timestep(0.05f), nullptr);
        }
        ANIMATION_CHECK(!acTrue.IsActionActive(playRes.PlaybackHandle),
                        "Canceled OneShotAction completes fade-out and deactivates");
        ANIMATION_CHECK(AnimationTests::Near(acTrue.GetCurveValue("WeightCurve"), 5.0f, 1e-4f),
                        "AnimatorComponent::GetCurveValue restores base curve at t=0.50s after action fade-out");

        SceneSerializer serializer(scene.get());
        const std::string encoded = serializer.SerializeToString();
        auto decodedScene = std::make_shared<Scene>();
        SceneSerializer deserializer(decodedScene.get());
        ANIMATION_CHECK(deserializer.DeserializeFromString(encoded),
                        "SceneSerializer round-trip deserialize succeeded");

        auto dTrue = decodedScene->GetEntityByUUID(eTrue.GetUUID());
        auto dFalse = decodedScene->GetEntityByUUID(eFalse.GetUUID());
        ANIMATION_CHECK(dTrue && dFalse &&
                        dTrue.HasComponent<AnimatorComponent>() && dFalse.HasComponent<AnimatorComponent>(),
                        "Deserialized entities contain AnimatorComponent");
        ANIMATION_CHECK(dTrue.GetComponent<AnimatorComponent>().RequiresPrePhysicsPose == true &&
                        dFalse.GetComponent<AnimatorComponent>().RequiresPrePhysicsPose == false,
                        "RequiresPrePhysicsPose round-trips accurately through SceneSerializer");

        const auto tempAssembly = std::filesystem::temp_directory_path() / "kite_m19_a14_prefab_test.kiteasset";
        std::error_code ec;
        std::filesystem::remove(tempAssembly, ec);
        ANIMATION_CHECK(PrefabSerializer::Serialize(tempAssembly, eTrue),
                        "PrefabSerializer::Serialize succeeded for RequiresPrePhysicsPose entity");
        const PrefabDocument loadedAssembly = PrefabSerializer::LoadPrefabDocument(tempAssembly);
        std::filesystem::remove(tempAssembly, ec);
        const auto* reqPrePhysics = loadedAssembly.RootNode.FindProperty("AnimatorComponent", "RequiresPrePhysicsPose");
        ANIMATION_CHECK(loadedAssembly.IsValid && loadedAssembly.RootNode.HasComponent("AnimatorComponent") &&
                        reqPrePhysics && reqPrePhysics->AsBool(false) == true,
                        "RequiresPrePhysicsPose round-trips accurately through PrefabSerializer");
        return true;
    }

    bool TestM19A21SkinnedExtractionPalettesOverridesAndDeformedBounds() {
        using namespace Kite;
        auto rig = BuildBatch4BipedRig();
        const int footLIdx = rig->FindBoneIndex("FootL");
        const int handRIdx = rig->FindBoneIndex("HandR");
        ANIMATION_CHECK(footLIdx >= 0 && handRIdx >= 0, "Biped rig FootL and HandR indices valid");

        SkeletalMeshData meshData;
        meshData.Name = "TwoSlotHero";
        meshData.SkeletonRef = rig;

        SkeletalVertex v0, v1, v2, v3, v4, v5;
        v0.Position = glm::vec3(-0.2f, 0.0f, 0.0f);
        v1.Position = glm::vec3(0.2f, 0.0f, 0.0f);
        v2.Position = glm::vec3(0.0f, 0.3f, 0.0f);
        for (auto* v : { &v0, &v1, &v2 }) {
            v->Normal = glm::vec3(0.0f, 0.0f, 1.0f);
            v->AddBoneData(footLIdx, 1.0f);
            v->NormalizeWeights(0);
        }

        v3.Position = glm::vec3(0.0f, 0.8f, -0.1f);
        v4.Position = glm::vec3(0.2f, 0.8f, 0.1f);
        v5.Position = glm::vec3(0.0f, 1.0f, 0.1f);
        for (auto* v : { &v3, &v4, &v5 }) {
            v->Normal = glm::vec3(0.0f, 0.0f, 1.0f);
            v->AddBoneData(handRIdx, 1.0f);
            v->NormalizeWeights(0);
        }

        meshData.Vertices = { v0, v1, v2, v3, v4, v5 };
        meshData.Indices = { 0, 1, 2, 3, 4, 5 };
        meshData.Submeshes = {
            { 0, 3, 0 },
            { 3, 3, 1 }
        };
        meshData.MaterialSlots = {
            { "slot_body", "Body", "assets/mat_body_default.kitemat" },
            { "slot_head", "Head", "assets/mat_head_default.kitemat" }
        };
        meshData.ComputeTangents();
        meshData.ComputeJointInfluenceBounds();
        std::string meshDiag;
        auto skelMesh = SkeletalMesh::Create(std::move(meshData), &meshDiag);
        ANIMATION_CHECK(skelMesh != nullptr, "Created valid 2-submesh SkeletalMesh");

        AnimationClipDefinition stretchDef;
        stretchDef.Id = "b4-m19-stretch";
        stretchDef.Name = "StretchHand";
        stretchDef.Duration = 1.0f;
        {
            AnimationChannel handCh;
            handCh.BoneName = "HandR";
            handCh.Positions = {
                { 0.0f, glm::vec3(0.0f, 0.0f, 0.0f) },
                { 1.0f, glm::vec3(10.0f, 0.0f, 0.0f) }
            };
            stretchDef.Channels.push_back(handCh);
        }

        AnimatorControllerDefinition ctrl;
        ctrl.Id = "b4-m19-a21-ctrl";
        ctrl.Name = "A21Ctrl";
        ctrl.EntryStateId = "s-stretch";
        ctrl.States = { { "s-stretch", "Stretch", AnimationNodeType::Clip, "inline:stretch", 1.0f, false } };
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            { "inline:stretch", BuildBatch4Clip(stretchDef, rig.get()) }
        };
        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips);
        ANIMATION_CHECK(sm != nullptr, "Compiled A2.1 stretch controller");

        auto animator = std::make_shared<Animator>(rig);
        animator->SetStateMachine(sm);

        auto scene = std::make_shared<Scene>();
        auto hero = scene->CreateEntity("A21Hero");
        hero.GetComponent<TransformComponent>().Translation = glm::vec3(1.0f, 0.0f, 0.0f);
        auto& smc = hero.AddComponent<SkeletalMeshComponent>(skelMesh, "assets/hero.kiteskmesh");
        smc.MaterialOverrides["slot_head"] = "assets/mat_head_override.kitemat";
        auto& ac = hero.AddComponent<AnimatorComponent>(animator);

        scene->OnRuntimeStart(nullptr);
        scene->ExecuteFixedTick(Timestep(0.5f), nullptr);
        scene->ExecuteFixedTick(Timestep(0.5f), nullptr);

        SceneExtractionOptions opts;
        opts.PresentationAlphaOverride = 1.0f;
        opts.SkinningRouteOverride = SkinningRoutePolicy::ComputePreDeformedVB;
        const RenderWorld world = ExtractRenderWorld(*scene, opts);

        ANIMATION_CHECK(world.Skins.size() == 1, "Extracted single RenderSkinInstance");
        const auto& skin = world.Skins[0];
        ANIMATION_CHECK(skin.EntityID == static_cast<uint32_t>(hero) &&
                        skin.StableUUID == hero.GetUUID() &&
                        skin.MeshURI == "assets/hero.kiteskmesh" &&
                        skin.SourceSkinnedMesh.get() == skelMesh.get(),
                        "RenderSkinInstance identity and opaque SourceSkinnedMesh populated");
        ANIMATION_CHECK(skin.RoutePolicy == SkinningRoutePolicy::ComputePreDeformedVB,
                        "SkinningRouteOverride propagates to RenderSkinInstance::RoutePolicy");
        ANIMATION_CHECK(skin.SubmeshMaterials.size() == 2 &&
                        skin.SubmeshMaterials[0].MaterialPath == "assets/mat_body_default.kitemat" &&
                        skin.SubmeshMaterials[1].MaterialPath == "assets/mat_head_override.kitemat",
                        "SubmeshMaterials resolves DefaultMaterialRef and SlotId MaterialOverrides accurately");
        ANIMATION_CHECK(skin.HasMotionHistory &&
                        skin.CurrPalette.size() == rig->GetBoneCount() &&
                        skin.PrevPalette.size() == rig->GetBoneCount(),
                        "Steady animation ticks populate HasMotionHistory and packed 48B CurrPalette/PrevPalette");

        // Verify exact row-major 48B packing vs AnimationPose::ComputePackedSkinningMatrices
        std::vector<glm::mat4> refGlobals;
        std::vector<PackedBoneMatrix3x4> refPacked;
        ANIMATION_CHECK(ac.CurrTickPose.ComputePackedSkinningMatrices(*rig, 0, refGlobals, refPacked) &&
                        refPacked.size() == skin.CurrPalette.size() &&
                        std::memcmp(refPacked.data(), skin.CurrPalette.data(),
                                    refPacked.size() * sizeof(RenderPackedBoneMatrix3x4)) == 0,
                        "Extracted 48B CurrPalette matches ComputePackedSkinningMatrices bit-for-bit");

        // Verify conservative deformed world AABB expands past bind AABB when HandR moves +10m along +X
        const glm::vec3 bindWorldMaxX = skelMesh->GetBoundsMax() + glm::vec3(1.0f, 0.0f, 0.0f);
        ANIMATION_CHECK(skin.HasValidBounds && skin.WorldBoundsMax.x > bindWorldMaxX.x + 5.0f,
                        "Conservative deformed world AABB expands beyond bind pose bounds when bone translates +10m");

        // Verify RenderWorldNeedsResourceResolution detects unresolved native skinned mesh before upload
        ANIMATION_CHECK(RenderWorldNeedsResourceResolution(world, true, false),
                        "RenderWorldNeedsResourceResolution returns true before native RHISkinnedMesh resolution");

        // Verify teleport ContinuityEpoch bump + history reset resets PrevPalette == CurrPalette & HasMotionHistory == false
        const uint64_t epochBeforeTp = skin.ContinuityEpoch;
        SceneCharacterBridge::NotifyCharacterTeleported(*scene, (entt::entity)hero);
        const RenderWorld worldTp = ExtractRenderWorld(*scene, opts);
        ANIMATION_CHECK(worldTp.Skins.size() == 1 &&
                        !worldTp.Skins[0].HasMotionHistory &&
                        worldTp.Skins[0].ContinuityEpoch > epochBeforeTp &&
                        worldTp.Skins[0].PrevPalette.size() == worldTp.Skins[0].CurrPalette.size() &&
                        std::memcmp(worldTp.Skins[0].PrevPalette.data(), worldTp.Skins[0].CurrPalette.data(),
                                    worldTp.Skins[0].CurrPalette.size() * sizeof(RenderPackedBoneMatrix3x4)) == 0,
                        "Teleport resets HasMotionHistory, bumps ContinuityEpoch, and snaps PrevPalette == CurrPalette");
        return true;
    }

    bool TestM19A33CaptureFilteringRTAndOpenGLCompatibility() {
        using namespace Kite;
        // 1) FilterCaptureWorld for reflection probes & planar reflectors on Skins
        RenderWorld srcWorld;
        srcWorld.ViewSceneRevision = 777ull;
        srcWorld.SceneRevision = 888ull;

        RHI::RHIMaterialDesc opaqueMatDesc;
        opaqueMatDesc.Name = "CapOpaque";
        opaqueMatDesc.SurfaceType = SurfaceType::Opaque;
        opaqueMatDesc.CullMode = CullMode::None;
        RHI::RHIMaterialDesc transpMatDesc;
        transpMatDesc.Name = "CapTransp";
        transpMatDesc.SurfaceType = SurfaceType::Transparent;
        transpMatDesc.CullMode = CullMode::None;

        RenderMaterialData opaqueMat;
        opaqueMat.RHIMaterialAsset = std::make_shared<RHI::RHIMaterial>(opaqueMatDesc);
        RenderMaterialData transpMat;
        transpMat.RHIMaterialAsset = std::make_shared<RHI::RHIMaterial>(transpMatDesc);

        auto makeSkin = [&](uint32_t id, UUID uuid, std::vector<RenderMaterialData> mats, bool visible = true) {
            RenderSkinInstance s;
            s.EntityID = id;
            s.StableUUID = uuid;
            s.Visible = visible;
            s.SubmeshMaterials = std::move(mats);
            s.CurrPalette.resize(1);
            return s;
        };

        srcWorld.Skins.push_back(makeSkin(10u, UUID(1010ull), { opaqueMat }));             // excluded primary
        srcWorld.Skins.push_back(makeSkin(11u, UUID(1011ull), { opaqueMat }));             // excluded additional
        srcWorld.Skins.push_back(makeSkin(12u, UUID(1012ull), { opaqueMat }));             // included opaque
        srcWorld.Skins.push_back(makeSkin(13u, UUID(1013ull), { transpMat }));             // included transparent
        srcWorld.Skins.push_back(makeSkin(14u, UUID(1014ull), { opaqueMat, transpMat }));  // mixed opaque+transparent
        srcWorld.Skins.push_back(makeSkin(15u, UUID(1015ull), { opaqueMat }, false));      // hidden

        ReflectionCaptureContract::ReflectionCapturePolicy probePol;
        probePol.ExcludeEntityID = 10u;
        probePol.AdditionalExcludedEntityIDs = { 11u };
        probePol.IncludeOpaqueAndCutout = true;
        probePol.IncludeTransparent = false;
        const RenderWorld probeOpaqueOnly = ReflectionCaptureContract::FilterCaptureWorld(srcWorld, probePol);
        ANIMATION_CHECK(probeOpaqueOnly.ViewSceneRevision == srcWorld.ViewSceneRevision,
                        "Reflection FilterCaptureWorld preserves ViewSceneRevision");
        ANIMATION_CHECK(probeOpaqueOnly.Skins.size() == 2 &&
                        probeOpaqueOnly.Skins[0].EntityID == 12u &&
                        probeOpaqueOnly.Skins[0].CaptureSurfaceMask == RenderSkinInstance::kSurfaceMaskOpaqueCutout &&
                        probeOpaqueOnly.Skins[1].EntityID == 14u &&
                        probeOpaqueOnly.Skins[1].CaptureSurfaceMask == RenderSkinInstance::kSurfaceMaskOpaqueCutout,
                        "Reflection FilterCaptureWorld filters excluded/hidden/transparent skins and masks mixed skins");

        probePol.IncludeOpaqueAndCutout = false;
        probePol.IncludeTransparent = true;
        const RenderWorld probeTranspOnly = ReflectionCaptureContract::FilterCaptureWorld(srcWorld, probePol);
        ANIMATION_CHECK(probeTranspOnly.Skins.size() == 2 &&
                        probeTranspOnly.Skins[0].EntityID == 13u &&
                        probeTranspOnly.Skins[0].CaptureSurfaceMask == RenderSkinInstance::kSurfaceMaskTransparent &&
                        probeTranspOnly.Skins[1].EntityID == 14u &&
                        probeTranspOnly.Skins[1].CaptureSurfaceMask == RenderSkinInstance::kSurfaceMaskTransparent,
                        "Reflection FilterCaptureWorld keeps only transparent mask when opaque disabled");

        RenderPlanarReflector reflector;
        reflector.EntityID = 999u;
        reflector.StableUUID = UUID(1012ull); // Matches Entity 12 StableUUID -> excluded from planar!
        PlanarReflectionContract::PlanarReflectionPolicy planarPol;
        planarPol.ExcludeEntityID = 10u;
        planarPol.AdditionalExcludedEntityIDs = { 11u };
        planarPol.IncludeOpaqueAndCutout = true;
        planarPol.IncludeTransparent = true;
        const RenderWorld planarFiltered = PlanarReflectionContract::FilterCaptureWorld(srcWorld, reflector, planarPol);
        ANIMATION_CHECK(planarFiltered.Skins.size() == 2 &&
                        planarFiltered.Skins[0].EntityID == 13u &&
                        planarFiltered.Skins[1].EntityID == 14u &&
                        planarFiltered.Skins[1].CaptureSurfaceMask == RenderSkinInstance::kSurfaceMaskAll,
                        "Planar FilterCaptureWorld excludes reflector StableUUID and respects combined surface mask");

        // 2) RenderWorld::SummarizeSkinningRouting() deferred M16 RT omission diagnostics
        RenderWorld rtWorld;
        RenderSkinInstance vs1; vs1.Visible = true; vs1.CurrPalette.resize(4); vs1.RoutePolicy = SkinningRoutePolicy::VertexShader;
        RenderSkinInstance vs2; vs2.Visible = true; vs2.CurrPalette.resize(4); vs2.RoutePolicy = SkinningRoutePolicy::VertexShader;
        RenderSkinInstance cmp; cmp.Visible = true; cmp.CurrPalette.resize(4); cmp.RoutePolicy = SkinningRoutePolicy::ComputePreDeformedVB;
        RenderSkinInstance inv; inv.Visible = false; inv.CurrPalette.resize(4); inv.RoutePolicy = SkinningRoutePolicy::VertexShader;
        rtWorld.Skins = { vs1, vs2, cmp, inv };
        const auto rtSummary = rtWorld.SummarizeSkinningRouting();
        ANIMATION_CHECK(rtSummary.TotalVisibleSkins == 3u &&
                        rtSummary.VertexShaderSkinnedCount == 2u &&
                        rtSummary.ComputePreDeformedCount == 1u &&
                        rtSummary.DeferredRTOmittedCount == 2u &&
                        rtSummary.OmissionReason.find("M16_RT_DEFERRED_VS_SKINNING_OMITTED") != std::string::npos,
                        "SummarizeSkinningRouting tracks VS vs ComputePreDeformedVB counts and M16 RT omission reason");

        // 3) Native capabilities report SupportsGPUSkinning == true
        const auto dxCaps = QueryRendererCapabilities(RendererBackendType::ModernRHI_D3D12);
        const auto vkCaps = QueryRendererCapabilities(RendererBackendType::ModernRHI_Vulkan);
        ANIMATION_CHECK(dxCaps.SupportsGPUSkinning && vkCaps.SupportsGPUSkinning,
                        "Modern RHI D3D12 and Vulkan capabilities report SupportsGPUSkinning == true");

        // 4) OpenGL >128-joint boundary compatibility inspection
        auto rig140 = std::make_shared<Skeleton>("Rig140");
        for (int b = 0; b < 140; ++b) {
            Bone bone;
            bone.Name = "B" + std::to_string(b);
            bone.ParentID = b - 1;
            bone.HasExplicitBindTRS = true;
            bone.LocalTransform = glm::mat4(1.0f);
            rig140->AddBone(bone);
        }
        rig140->ComputeInverseBindMatrices();
        SkeletalMeshData md140;
        md140.Name = "Mesh140";
        md140.SkeletonRef = rig140;
        for (int vIdx = 0; vIdx < 3; ++vIdx) {
            SkeletalVertex v;
            v.Position = glm::vec3(static_cast<float>(vIdx), 0.0f, 0.0f);
            v.Normal = glm::vec3(0.0f, 0.0f, 1.0f);
            v.TexCoord = glm::vec2(0.0f);
            v.Color = glm::vec4(1.0f);
            v.AddBoneData(135u, 1.0f);
            v.NormalizeWeights(0);
            md140.Vertices.push_back(v);
        }
        md140.Indices = { 0u, 1u, 2u };
        md140.Submeshes = { { 0u, 3u, 0u } };
        md140.MaterialSlots = { { "slot_0", "Mat", "" } };
        md140.ComputeJointInfluenceBounds();
        std::string meshDiag140;
        auto skel140 = SkeletalMesh::Create(md140, &meshDiag140);
        ANIMATION_CHECK(skel140 != nullptr, ("Created 140-joint mesh for GL compat check: " + meshDiag140).c_str());
        const auto glInfo = InspectGLSkeletalMeshCompatibility(*skel140, 140u);
        ANIMATION_CHECK(glInfo.SkeletonBoneCount == 140u &&
                        glInfo.MaxReferencedJoint == 135u &&
                        glInfo.ExceedsLegacyBoneLimit &&
                        glInfo.Diagnostic.find("GL_SKINNING_BONE_LIMIT_CLAMPED") != std::string::npos,
                        "InspectGLSkeletalMeshCompatibility flags >128-joint mesh with GL_SKINNING_BONE_LIMIT_CLAMPED");
        return true;
    }

    class SocketSlashVFXScript final : public Kite::ScriptableEntity {
    public:
        Kite::ScriptVFXHandle SpawnedHandle{};
        int MarkerFireCount = 0;
        bool FloatSetOk = false;

        void OnCreate() override {
            SubscribeEvent("SlashImpact", [this](const Kite::SceneEvent& ev) {
                if (ev.SenderUUID != GetEntity().GetUUID()) return;
                ++MarkerFireCount;
                const auto children = GetChildren();
                if (children.empty()) return;
                const Kite::Entity socketTarget = children[0];
                SpawnedHandle = SpawnVFXAtSocket(socketTarget, "", true);
                if (IsVFXHandleValid(SpawnedHandle)) {
                    const glm::vec3 socketPos = glm::vec3(socketTarget.GetWorldTransform()[3]);
                    EmitVFXBurst(SpawnedHandle, 8, socketPos);
                    SetVFXVec3(SpawnedHandle, "nonexistent", glm::vec3(1.0f));
                    FloatSetOk = SetVFXFloat(SpawnedHandle, "intensity", 2.0f);
                    (void)FloatSetOk;
                }
            });
        }
    };

    bool TestM19MarkerSocketSpawnLerpAndScriptVFXAPI() {
        using namespace Kite;
        auto rig = BuildBatch4BipedRig();

        AnimationClipDefinition clipDef;
        clipDef.Id = "b4-m20-slash";
        clipDef.Name = "SlashClip";
        clipDef.Duration = 1.0f;
        clipDef.FrameRate = 60.0f;
        {
            AnimationChannel handChan;
            handChan.BoneName = "HandR";
            handChan.Positions = {
                {0.0f, glm::vec3(0.0f, 0.0f, 0.0f)},
                {1.0f, glm::vec3(2.0f, 0.0f, 0.0f)}
            };
            clipDef.Channels.push_back(handChan);
        }
        clipDef.Events = { {"ev-slash", "SlashImpact", 0.45f, "", 0.0f, 0} };

        AnimatorControllerDefinition ctrl;
        ctrl.Id = "b4-m20-ctrl";
        ctrl.Name = "SlashCtrl";
        ctrl.EntryStateId = "s-slash";
        ctrl.States = { {"s-slash", "SlashClip", AnimationNodeType::Clip, "inline:slash", 1.0f, false} };
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips;
        clips["inline:slash"] = BuildBatch4Clip(clipDef, rig.get());
        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips);
        ANIMATION_CHECK(sm != nullptr, "Compiled SlashCtrl state machine");

        auto scene = std::make_shared<Scene>();
        auto hero = scene->CreateEntity("SlashHero");
        auto animator = std::make_shared<Animator>(rig);
        animator->SetStateMachine(sm);
        hero.AddComponent<AnimatorComponent>(animator);

        auto sword = scene->CreateEntity("SlashSocket");
        sword.SetParent(hero, false);
        auto& bsc = sword.AddComponent<BoneSocketComponent>();
        bsc.SocketId = "hand-r-sock";
        bsc.SocketName = "RightHand";
        bsc.TargetEntityUUID = hero.GetUUID();
        bsc.BoneName = "HandR";

        auto& ssc = hero.AddComponent<ScriptStackComponent>();
        ssc.AddScript<SocketSlashVFXScript>("SocketSlashVFXScript");

        scene->OnRuntimeStart(nullptr);
        auto* script = ssc.GetScript<SocketSlashVFXScript>();
        ANIMATION_CHECK(script != nullptr, "Initialized SocketSlashVFXScript instance");

        // Four equal fixed ticks establish the pose immediately before the marker.
        for (int i = 0; i < 4; ++i) scene->ExecuteFixedTick(Timestep(0.1f), nullptr);
        ANIMATION_CHECK(script->MarkerFireCount == 0 && !script->SpawnedHandle.IsValid(),
                        "SlashImpact does not fire before trigger time 0.45s");

        // The fifth tick crosses the marker and steps its VFX in the same tick.
        scene->ExecuteFixedTick(Timestep(0.1f), nullptr);
        ANIMATION_CHECK(script->MarkerFireCount == 1 && script->IsVFXHandleValid(script->SpawnedHandle),
                        "M19 SlashImpact marker fires exactly once and spawns socket VFX in the same tick");

        const VFXInstanceHandle vfxHandle{script->SpawnedHandle.Slot, script->SpawnedHandle.Generation};
        ANIMATION_CHECK(scene->GetVFXSystem().GetActiveParticleCount(vfxHandle) >= 8,
                        "Spawned socket VFX emits particles immediately on trigger tick (zero 1-tick lag)");

        // Multiple SceneExtraction calls at PresentationAlpha 0.0, 0.5, 1.0 interpolate smoothly without double-drain
        SceneExtractionOptions opt0; opt0.PresentationAlphaOverride = 0.0f;
        SceneExtractionOptions optHalf; optHalf.PresentationAlphaOverride = 0.5f;
        SceneExtractionOptions opt1; opt1.PresentationAlphaOverride = 1.0f;
        const auto world0 = ExtractRenderWorld(*scene, opt0);
        const auto worldHalf = ExtractRenderWorld(*scene, optHalf);
        const auto world1 = ExtractRenderWorld(*scene, opt1);
        ANIMATION_CHECK(script->MarkerFireCount == 1, "Multiple ExtractRenderWorld views never double-drain events");
        ANIMATION_CHECK(!world0.VFX.IsEmpty() && !worldHalf.VFX.IsEmpty() && !world1.VFX.IsEmpty(),
                        "Presentation interpolation extracts socket VFX across all alpha weights");
        ANIMATION_CHECK(world0.VFX.Batches[0].Position.x < worldHalf.VFX.Batches[0].Position.x &&
                            worldHalf.VFX.Batches[0].Position.x < world1.VFX.Batches[0].Position.x,
                        "Socket VFX extraction interpolates cleanly between PrevTickPose and CurrTickPose");

        scene->ExecuteFixedTick(Timestep(0.05f), nullptr);
        const auto cutStart = ExtractRenderWorld(*scene, opt0);
        const auto cutEnd = ExtractRenderWorld(*scene, opt1);
        ANIMATION_CHECK(!cutStart.VFX.IsEmpty() && !cutEnd.VFX.IsEmpty() &&
                            AnimationTests::Near(cutStart.VFX.Batches[0].Position.x,
                                                 cutEnd.VFX.Batches[0].Position.x, 1e-4f),
                        "A fixed-dt change cuts socket presentation interpolation");

        // Entity/slot teardown and runtime stop invalidate ScriptVFXHandle safely with zero UAF or leaked listeners
        const Kite::ScriptVFXHandle staleHandle = script->SpawnedHandle;
        scene->GetVFXSystem().TeardownEntity(*scene, scene->GetVFXSystem().GetInstance(vfxHandle)->OwnerEntity);
        ANIMATION_CHECK(!script->IsVFXHandleValid(staleHandle),
                        "Entity VFX teardown invalidates ScriptVFXHandle cleanly while script stays alive");
        script->PlayVFX(staleHandle);
        script->StopVFXAndClear(staleHandle);

        scene->OnRuntimeStop(nullptr);
        ANIMATION_CHECK(scene->GetVFXSystem().GetInstance(vfxHandle) == nullptr &&
                            scene->GetEventBus().GetSubscriptionCount() == 0,
                        "OnRuntimeStop clears runtime instances and unsubscribes script event listeners cleanly");
        return true;
    }

    bool TestM22D12AnimationUROAndSharedCache() {
        using namespace Kite;
        auto rig = BuildBatch4BipedRig();

        AnimationClipDefinition clipDef;
        clipDef.Id = "b4-m22-uro-clip";
        clipDef.Name = "UROWalk";
        clipDef.Duration = 0.5f;
        clipDef.FrameRate = 60.0f;
        clipDef.RootMotion.Mode = RootMotionMode::RootBone;
        clipDef.RootMotion.ExtractTranslationZ = true;
        {
            AnimationChannel rootCh;
            rootCh.BoneName = "Root";
            rootCh.Positions = { {0.0f, {0.0f, 0.0f, 0.0f}}, {0.5f, {0.0f, 0.0f, 2.0f}} };
            clipDef.Channels.push_back(rootCh);

            AnimationChannel handCh;
            handCh.BoneName = "HandR";
            handCh.Positions = { {0.0f, {0.0f, 0.0f, 0.0f}}, {0.5f, {3.0f, 0.0f, 0.0f}} };
            clipDef.Channels.push_back(handCh);

            AnimationFloatCurve curve;
            curve.Id = "cur-energy";
            curve.Name = "Energy";
            curve.Interpolation = AnimationInterpolation::Linear;
            curve.Keys = { {0.0f, 0.0f}, {0.5f, 10.0f} };
            clipDef.Curves.push_back(curve);

            clipDef.Events = {
                {"ev-1", "M_Early", 0.15f, "", 0.0f, 0},
                {"ev-2", "M_Late", 0.35f, "", 0.0f, 0}
            };
        }

        AnimatorControllerDefinition ctrl;
        ctrl.Id = "b4-m22-uro-ctrl";
        ctrl.Name = "UROCtrl";
        ctrl.EntryStateId = "s-walk";
        ctrl.States = { {"s-walk", "Walk", AnimationNodeType::Clip, "inline:walk", 1.0f, true} };
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            {"inline:walk", BuildBatch4Clip(clipDef, rig.get())}
        };
        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips);
        ANIMATION_CHECK(sm != nullptr, "Compiled URO test controller");

        SkeletalMeshData md;
        md.Name = "UROMesh";
        md.SkeletonRef = rig;
        for (int i = 0; i < 3; ++i) {
            SkeletalVertex v;
            v.Position = {float(i), 0.0f, 0.0f};
            v.Normal = {0.0f, 1.0f, 0.0f};
            v.TexCoord = {0.0f, 0.0f};
            v.Color = {1.0f, 1.0f, 1.0f, 1.0f};
            v.AddBoneData(0, 1.0f);
            v.NormalizeWeights(0);
            md.Vertices.push_back(v);
        }
        md.Indices = {0, 1, 2};
        md.Submeshes = {{0, 3, 0}};
        md.MaterialSlots = {{"slot_0", "Mat", ""}};
        md.ComputeJointInfluenceBounds();
        auto skelMesh = SkeletalMesh::Create(md);
        ANIMATION_CHECK(skelMesh != nullptr, "Created URO SkeletalMesh");

        auto ps = std::make_unique<PhysicsScene>();
        {
            BoxBodyProps floorProps;
            floorProps.Position = glm::vec3(0.0f, -1.0f, 0.0f);
            floorProps.HalfExtent = glm::vec3(50.0f, 1.0f, 50.0f);
            floorProps.IsDynamic = false;
            ps->CreateBox(floorProps);
        }

        auto scene = std::make_shared<Scene>();
        auto fullActor = scene->CreateEntity("FullActor");
        scene->SetLocalTransform(fullActor, {-2.0f, 0.0f, 0.0f}, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        auto fullAnim = std::make_shared<Animator>(rig);
        fullAnim->SetStateMachine(AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips));
        auto& fullAc = fullActor.AddComponent<AnimatorComponent>(fullAnim);
        fullAc.AllowSceneEventDispatch = false;
        fullAc.ApplyRootMotion = true;
        auto& fullCC = fullActor.AddComponent<CharacterControllerComponent>();
        fullCC.Settings.HalfHeight = 0.5f;
        fullCC.Settings.Radius = 0.3f;
        fullCC.ConsumeRootMotion = true;

        auto uroActor = scene->CreateEntity("UROActor");
        scene->SetLocalTransform(uroActor, {+2.0f, 0.0f, 0.0f}, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        auto uroAnim = std::make_shared<Animator>(rig);
        uroAnim->SetStateMachine(AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips));
        auto& uroAc = uroActor.AddComponent<AnimatorComponent>(uroAnim);
        uroAc.AllowSceneEventDispatch = false;
        uroAc.ApplyRootMotion = true;
        uroAc.PresentationPoseIntervalTicks = 4;
        auto& uroCC = uroActor.AddComponent<CharacterControllerComponent>();
        uroCC.Settings.HalfHeight = 0.5f;
        uroCC.Settings.Radius = 0.3f;
        uroCC.ConsumeRootMotion = true;

        auto socketTarget = scene->CreateEntity("SocketTarget");
        auto sockAnim = std::make_shared<Animator>(rig);
        sockAnim->SetStateMachine(AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips));
        socketTarget.AddComponent<SkeletalMeshComponent>(skelMesh);
        auto& sockAc = socketTarget.AddComponent<AnimatorComponent>(sockAnim);
        sockAc.AllowSceneEventDispatch = false;
        sockAc.PresentationPoseIntervalTicks = 4;

        auto attachedBlade = scene->CreateEntity("Blade");
        attachedBlade.SetParent(socketTarget, false);
        attachedBlade.AddComponent<MeshInstance3D>().AssetPath = "builtin:cube";
        auto& bsc = attachedBlade.AddComponent<BoneSocketComponent>();
        bsc.TargetEntityUUID = socketTarget.GetUUID();
        bsc.BoneName = "HandR";

        scene->OnRuntimeStart(ps.get());
        std::vector<std::string> fullEvents, uroEvents;
        for (int t = 0; t < 24; ++t) {
            scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), ps.get());
            if (auto* eb = fullActor.GetSceneData()->GetRegistry().try_get<AnimationEventBufferComponent>(fullActor)) {
                for (const auto& e : eb->Events) fullEvents.push_back(e.EventName);
            }
            if (auto* eb = uroActor.GetSceneData()->GetRegistry().try_get<AnimationEventBufferComponent>(uroActor)) {
                for (const auto& e : eb->Events) uroEvents.push_back(e.EventName);
            }
        }
        ANIMATION_CHECK(fullEvents == uroEvents && !fullEvents.empty(),
                        "M22-D1.2 URO preserves exact marker sequence vs full-rate baseline");
        ANIMATION_CHECK(std::abs(fullAc.GetCurveValue("Energy") - uroAc.GetCurveValue("Energy")) < 1e-4f,
                        "M22-D1.2 URO preserves exact float curve values on skipped ticks");
        const float fullZ = fullActor.GetComponent<TransformComponent>().Translation.z;
        const float uroZ = uroActor.GetComponent<TransformComponent>().Translation.z;
        ANIMATION_CHECK(fullZ > 1.0f && std::abs(fullZ - uroZ) < 1e-2f,
                        "M22-D1.2 URO preserves authoritative root-motion displacement across skipped ticks");
        ANIMATION_CHECK(fullAc.SkippedPoseEvalCount == 0 && uroAc.SkippedPoseEvalCount >= 16,
                        "M22-D1.2 URO decimates pose evaluations when interval > 1");
        ANIMATION_CHECK(sockAc.SkippedPoseEvalCount == 0,
                        "M22-D1.2 keeps BoneSocketComponent target full-rate");

        // Shared cache check across socket extraction + skinned extraction + 2 views
        SceneAnimationSystem::ResetPresentationCacheStats(*scene);
        SceneExtractionOptions extOpts;
        extOpts.UpdateTransforms = false;
        extOpts.PresentationAlphaOverride = 0.5f;
        const auto extStart = std::chrono::steady_clock::now();
        const RenderWorld viewMain = ExtractRenderWorld(*scene, extOpts);
        const RenderWorld viewShadow = ExtractRenderWorld(*scene, extOpts);
        const double extUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - extStart).count();
        const auto cacheStats = SceneAnimationSystem::GetPresentationCacheStats(*scene);
        ANIMATION_CHECK(viewMain.Skins.size() == 1 && viewShadow.Skins.size() == 1,
                        "Both views extracted skinned actor cleanly");
        ANIMATION_CHECK(cacheStats.Misses == 1 && cacheStats.PrevPaletteComputes == 1 && cacheStats.Hits >= 3,
                        "M22-D1.2 shared pose cache avoids double SamplePresentationPose and per-view PrevTickPose rebuild");
        ANIMATION_CHECK(viewMain.Skins[0].CurrPalette.size() == rig->GetBoneCount() &&
                        std::memcmp(viewMain.Skins[0].CurrPalette.data(), viewShadow.Skins[0].CurrPalette.data(),
                                    viewMain.Skins[0].CurrPalette.size() * sizeof(RenderPackedBoneMatrix3x4)) == 0 &&
                        std::memcmp(viewMain.Skins[0].PrevPalette.data(), viewShadow.Skins[0].PrevPalette.data(),
                                    viewMain.Skins[0].PrevPalette.size() * sizeof(RenderPackedBoneMatrix3x4)) == 0,
                        "M22-D1.2 multi-view cached palettes match bit-for-bit");

        scene->OnRuntimeStop(ps.get());

        // CPU measurement: Full-rate vs URO interval=8 across 120 actors (48-bone rig, 32 channels) x 40 ticks
        auto benchRig = std::make_shared<Skeleton>("UROBenchRig48");
        for (int b = 0; b < 48; ++b) {
            Bone bone;
            bone.Name = "B" + std::to_string(b);
            bone.ParentID = b - 1;
            bone.HasExplicitBindTRS = true;
            bone.BindTranslation = {0.0f, 0.1f, 0.0f};
            bone.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            bone.BindScale = glm::vec3(1.0f);
            bone.LocalTransform = glm::translate(glm::mat4(1.0f), bone.BindTranslation);
            benchRig->AddBone(bone);
        }
        benchRig->ComputeInverseBindMatrices();

        AnimationClipDefinition benchClipDef;
        benchClipDef.Id = "b4-m22-uro-bench-clip";
        benchClipDef.Name = "UROBenchWalk";
        benchClipDef.Duration = 1.0f;
        benchClipDef.FrameRate = 60.0f;
        for (int b = 0; b < 32; ++b) {
            AnimationChannel ch;
            ch.BoneName = "B" + std::to_string(b);
            ch.Rotations = {
                {0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)},
                {0.5f, glm::angleAxis(glm::radians(25.0f), glm::vec3(0.0f, 1.0f, 0.0f))},
                {1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)}
            };
            benchClipDef.Channels.push_back(std::move(ch));
        }
        {
            AnimationFloatCurve curve;
            curve.Id = "cur-energy-bench";
            curve.Name = "Energy";
            curve.Interpolation = AnimationInterpolation::Linear;
            curve.Keys = { {0.0f, 0.0f}, {1.0f, 10.0f} };
            benchClipDef.Curves.push_back(curve);
        }
        AnimatorControllerDefinition benchCtrl;
        benchCtrl.Id = "b4-m22-uro-bench-ctrl";
        benchCtrl.Name = "UROBenchCtrl";
        benchCtrl.EntryStateId = "s-walk";
        benchCtrl.States = { {"s-walk", "Walk", AnimationNodeType::Clip, "inline:bench", 1.0f, true} };
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> benchClips{
            {"inline:bench", BuildBatch4Clip(benchClipDef, benchRig.get())}
        };
        ANIMATION_CHECK(AnimationAssetCodec::CompileStateMachineFromDefinition(benchCtrl, benchRig, "", nullptr, &benchClips) != nullptr,
                        "Compiled URO 48-bone benchmark controller");

        auto measureScene = [&](uint32_t interval) -> std::pair<double, uint64_t> {
            auto benchScene = std::make_shared<Scene>();
            std::vector<Entity> actors;
            actors.reserve(120);
            for (int i = 0; i < 120; ++i) {
                auto a = benchScene->CreateEntity("A_" + std::to_string(i));
                auto anim = std::make_shared<Animator>(benchRig);
                anim->SetStateMachine(AnimationAssetCodec::CompileStateMachineFromDefinition(benchCtrl, benchRig, "", nullptr, &benchClips));
                auto& ac = a.AddComponent<AnimatorComponent>(anim);
                ac.AllowSceneEventDispatch = false;
                ac.PresentationPoseIntervalTicks = interval;
                actors.push_back(a);
            }
            benchScene->OnRuntimeStart(nullptr);
            for (int w = 0; w < 8; ++w) {
                benchScene->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
            }
            const auto t0 = std::chrono::steady_clock::now();
            for (int t = 0; t < 40; ++t) {
                benchScene->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
            }
            const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
            uint64_t skippedTotal = 0;
            for (auto a : actors) {
                skippedTotal += a.GetComponent<AnimatorComponent>().SkippedPoseEvalCount;
            }
            benchScene->OnRuntimeStop(nullptr);
            return { us, skippedTotal };
        };
        const auto [fullPoseUs, fullSkipped] = measureScene(1);
        const auto [uroPoseUs, uroSkipped] = measureScene(8);
        std::cout << "  [M22-D1.2] PoseVM 120x40 (48-bone, 32ch): full=" << fullPoseUs << " us (skipped=" << fullSkipped
                  << "), interval8=" << uroPoseUs << " us (skipped=" << uroSkipped
                  << "); 2-view cached extraction=" << extUs << " us\n";
        ANIMATION_CHECK(fullSkipped == 0 && uroSkipped > 0 && uroPoseUs < fullPoseUs,
                        "M22-D1.2 URO reduces PoseVM CPU time across 120 actors");
        return true;
    }

    bool TestM22D13AncestorClosedBoneLODAndFullPaletteFallback() {
        using namespace Kite;
        auto rig = BuildBatch4BipedRig();
        // Rig indices: 0 Root, 1 Pelvis, 2 ThighL, 3 CalfL, 4 FootL, 5 ThighR, 6 CalfR, 7 FootR, 8 HandR
        const int rootIdx = rig->FindBoneIndex("Root");
        const int pelvisIdx = rig->FindBoneIndex("Pelvis");
        const int thighLIdx = rig->FindBoneIndex("ThighL");
        const int calfLIdx = rig->FindBoneIndex("CalfL");
        const int footLIdx = rig->FindBoneIndex("FootL");
        const int footRIdx = rig->FindBoneIndex("FootR");
        const int handRIdx = rig->FindBoneIndex("HandR");
        ANIMATION_CHECK(rootIdx == 0 && pelvisIdx == 1 && footLIdx == 4 && footRIdx == 7 && handRIdx == 8,
                        "Verified biped bone layout for LOD test");

        // 1. Direct Skeleton::BuildBoneLODPlan ancestor-closure check
        BoneLODPlan directPlan;
        const std::vector<uint32_t> onlyFootL = { static_cast<uint32_t>(footLIdx) };
        ANIMATION_CHECK(rig->BuildBoneLODPlan(onlyFootL, directPlan) &&
                        directPlan.IsValidFor(rig->GetBoneCount()) && !directPlan.IsFullSkeleton(),
                        "BuildBoneLODPlan succeeded for FootL leaf requirement");
        ANIMATION_CHECK(directPlan.RetainedMask[rootIdx] == 1 &&
                        directPlan.RetainedMask[pelvisIdx] == 1 &&
                        directPlan.RetainedMask[thighLIdx] == 1 &&
                        directPlan.RetainedMask[calfLIdx] == 1 &&
                        directPlan.RetainedMask[footLIdx] == 1 &&
                        directPlan.RetainedMask[footRIdx] == 0 &&
                        directPlan.RetainedMask[handRIdx] == 0,
                        "BoneLODPlan enforces strict ancestor closure while pruning sibling branches");
        ANIMATION_CHECK(directPlan.NearestRetainedAncestor[footRIdx] == pelvisIdx &&
                        directPlan.NearestRetainedAncestor[handRIdx] == pelvisIdx,
                        "Pruned sibling leaves map to nearest retained ancestor Pelvis");

        // 2. Scene integration: Pelvis moves +1.5m Y, FootR also has keyframe motion in clip,
        //    so when FootR is pruned its full-length GPU skinning matrix must follow Pelvis rigidly (never identity)
        AnimationClipDefinition clipDef;
        clipDef.Id = "b4-m22-bonelod-clip";
        clipDef.Name = "LODMove";
        clipDef.Duration = 1.0f;
        clipDef.FrameRate = 60.0f;
        {
            AnimationChannel pelvisCh;
            pelvisCh.BoneName = "Pelvis";
            pelvisCh.Positions = { {0.0f, {0.0f, 1.0f, 0.0f}}, {1.0f, {0.0f, 2.5f, 0.0f}} };
            clipDef.Channels.push_back(pelvisCh);

            AnimationChannel handCh;
            handCh.BoneName = "HandR";
            handCh.Positions = { {0.0f, {0.5f, 0.5f, 0.0f}}, {1.0f, {1.8f, 0.5f, 0.0f}} };
            clipDef.Channels.push_back(handCh);

            AnimationChannel footRCh;
            footRCh.BoneName = "FootR";
            footRCh.Positions = { {0.0f, {0.0f, -0.45f, 0.0f}}, {1.0f, {0.0f, -0.95f, 0.0f}} };
            clipDef.Channels.push_back(footRCh);
        }

        AnimatorControllerDefinition ctrl;
        ctrl.Id = "b4-m22-bonelod-ctrl";
        ctrl.Name = "LODCtrl";
        ctrl.EntryStateId = "s-lod";
        ctrl.States = { {"s-lod", "LOD", AnimationNodeType::Clip, "inline:lod", 1.0f, true} };
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            {"inline:lod", BuildBatch4Clip(clipDef, rig.get())}
        };
        ANIMATION_CHECK(AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips) != nullptr,
                        "Compiled BoneLOD test controller");

        SkeletalMeshData md;
        md.Name = "BoneLODMesh";
        md.SkeletonRef = rig;
        const glm::vec3 verts[3] = { {0.2f, 0.1f, 0.0f}, {0.3f, 0.1f, 0.0f}, {0.2f, 0.2f, 0.1f} };
        for (int i = 0; i < 3; ++i) {
            SkeletalVertex v;
            v.Position = verts[i];
            v.Normal = {0.0f, 0.0f, 1.0f};
            v.TexCoord = {0.0f, 0.0f};
            v.Color = {1.0f, 1.0f, 1.0f, 1.0f};
            v.AddBoneData(static_cast<uint32_t>(footRIdx), 1.0f); // Weighted to pruned leaf bone!
            v.NormalizeWeights(0);
            md.Vertices.push_back(v);
        }
        md.Indices = {0, 1, 2};
        md.Submeshes = {{0, 3, 0}};
        md.MaterialSlots = {{"slot_0", "Mat", ""}};
        md.ComputeJointInfluenceBounds();
        auto skelMesh = SkeletalMesh::Create(md);
        ANIMATION_CHECK(skelMesh != nullptr, "Created FootR-weighted SkeletalMesh for BoneLOD fallback test");

        auto scene = std::make_shared<Scene>();
        auto actor = scene->CreateEntity("LODActor");
        auto anim = std::make_shared<Animator>(rig);
        anim->SetStateMachine(AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips));
        actor.AddComponent<SkeletalMeshComponent>(skelMesh);
        auto& ac = actor.AddComponent<AnimatorComponent>(anim);
        ac.AllowSceneEventDispatch = false;
        ac.ActiveBoneCount = 2; // Keep Root + Pelvis in prefix; plus socket HandR + FootIK chain

        auto& ik = actor.AddComponent<FootIKComponent>();
        ik.Enabled = true;
        ik.Config.Enabled = true;
        ik.Config.PelvisBoneName = "Pelvis";
        TwoBoneIKChainConfig leftLeg;
        leftLeg.HipBoneName = "ThighL";
        leftLeg.KneeBoneName = "CalfL";
        leftLeg.AnkleBoneName = "FootL";
        ik.Config.Feet.push_back(leftLeg);

        auto prop = scene->CreateEntity("HandSocket");
        prop.SetParent(actor, false);
        auto& bsc = prop.AddComponent<BoneSocketComponent>();
        bsc.TargetEntityUUID = actor.GetUUID();
        bsc.BoneName = "HandR";

        scene->OnRuntimeStart(nullptr);
        scene->ExecuteFixedTick(Timestep(0.25f), nullptr);
        scene->ExecuteFixedTick(Timestep(0.25f), nullptr);

        ANIMATION_CHECK(ac.ActiveLODPlan.IsValidFor(rig->GetBoneCount()) && !ac.ActiveLODPlan.IsFullSkeleton(),
                        "SceneAnimationSystem built non-full ancestor-closed BoneLODPlan");
        ANIMATION_CHECK(ac.ActiveLODPlan.RetainedMask[footLIdx] == 1 &&
                        ac.ActiveLODPlan.RetainedMask[thighLIdx] == 1 &&
                        ac.ActiveLODPlan.RetainedMask[handRIdx] == 1 &&
                        ac.ActiveLODPlan.RetainedMask[footRIdx] == 0,
                        "ActiveLODPlan retained FootIK chain + socket joint while pruning FootR");

        SceneExtractionOptions extOpts;
        extOpts.UpdateTransforms = false;
        extOpts.PresentationAlphaOverride = 1.0f;
        RenderWorld wLod = ExtractRenderWorld(*scene, extOpts);
        ANIMATION_CHECK(wLod.Skins.size() == 1 && wLod.Skins[0].CurrPalette.size() == rig->GetBoneCount(),
                        "M22-D1.3 emits full-length skinning palette for un-remapped mesh (0 OOB reads)");
        ANIMATION_CHECK(wLod.Skins[0].HasMotionHistory, "Steady BoneLOD preserves valid motion history");

        // Compare FootR skinning matrix against Pelvis skinning matrix (rigid fallback) and non-identity Pelvis motion
        const auto& boneMats = wLod.Skins[0].BoneMatrices;
        float maxDiff = 0.0f;
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                maxDiff = std::max(maxDiff, std::abs(boneMats[footRIdx][c][r] - boneMats[pelvisIdx][c][r]));
            }
        }
        ANIMATION_CHECK(boneMats[pelvisIdx][3][1] > 0.5f && maxDiff < 1e-4f,
                        "Pruned FootR inherits Pelvis rigid motion via nearest-retained-ancestor fallback");
        ANIMATION_CHECK(wLod.Skins[0].WorldBoundsMax.y > 0.6f,
                        "Conservative deformed bounds move upward with rigid FootR ancestor fallback");

        // Switch LOD back to full skeleton (ActiveBoneCount = 0) and verify HasMotionHistory invalidates on transition tick
        ac.ActiveBoneCount = 0;
        scene->ExecuteFixedTick(Timestep(0.25f), nullptr);
        RenderWorld wTransition = ExtractRenderWorld(*scene, extOpts);
        ANIMATION_CHECK(wTransition.Skins.size() == 1 && !wTransition.Skins[0].HasMotionHistory &&
                        ac.PrevLODLayoutHash != ac.CurrLODLayoutHash,
                        "LOD layout transition invalidates velocity motion history on transition frame");
        scene->ExecuteFixedTick(Timestep(0.25f), nullptr);
        RenderWorld wSteadyFull = ExtractRenderWorld(*scene, extOpts);
        ANIMATION_CHECK(wSteadyFull.Skins.size() == 1 && wSteadyFull.Skins[0].HasMotionHistory &&
                        ac.PrevLODLayoutHash == ac.CurrLODLayoutHash,
                        "Motion history recovers cleanly on subsequent steady frame");

        scene->OnRuntimeStop(nullptr);

        // 3. CPU timing comparison on 64-bone rig (64 vs 12 retained bones, 200 actors x 40 ticks)
        auto rig64 = std::make_shared<Skeleton>("LODBenchRig64");
        for (int b = 0; b < 64; ++b) {
            Bone bone;
            bone.Name = "B" + std::to_string(b);
            bone.ParentID = b - 1;
            bone.HasExplicitBindTRS = true;
            bone.BindTranslation = {0.0f, 0.05f, 0.0f};
            bone.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            bone.BindScale = glm::vec3(1.0f);
            bone.LocalTransform = glm::translate(glm::mat4(1.0f), bone.BindTranslation);
            rig64->AddBone(bone);
        }
        rig64->ComputeInverseBindMatrices();

        AnimationClipDefinition clip64;
        clip64.Id = "b4-m22-bonelod64-clip";
        clip64.Name = "LODBench64";
        clip64.Duration = 1.0f;
        clip64.FrameRate = 60.0f;
        for (int b = 0; b < 64; ++b) {
            AnimationChannel ch;
            ch.BoneName = "B" + std::to_string(b);
            ch.Rotations = {
                {0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)},
                {0.5f, glm::angleAxis(glm::radians(20.0f), glm::vec3(0.0f, 1.0f, 0.0f))},
                {1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)}
            };
            clip64.Channels.push_back(std::move(ch));
        }
        AnimatorControllerDefinition ctrl64;
        ctrl64.Id = "b4-m22-bonelod64-ctrl";
        ctrl64.Name = "LODBench64Ctrl";
        ctrl64.EntryStateId = "s-run";
        ctrl64.States = { {"s-run", "Run", AnimationNodeType::Clip, "inline:lod64", 1.0f, true} };
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips64{
            {"inline:lod64", BuildBatch4Clip(clip64, rig64.get())}
        };
        ANIMATION_CHECK(AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl64, rig64, "", nullptr, &clips64) != nullptr,
                        "Compiled 64-bone BoneLOD benchmark controller");

        auto benchBoneLOD = [&](uint32_t activeBones) -> double {
            auto s = std::make_shared<Scene>();
            for (int i = 0; i < 200; ++i) {
                auto a = s->CreateEntity("L_" + std::to_string(i));
                auto an = std::make_shared<Animator>(rig64);
                an->SetStateMachine(AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl64, rig64, "", nullptr, &clips64));
                auto& comp = a.AddComponent<AnimatorComponent>(an);
                comp.AllowSceneEventDispatch = false;
                comp.ActiveBoneCount = activeBones;
            }
            s->OnRuntimeStart(nullptr);
            for (int w = 0; w < 4; ++w) s->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
            const auto t0 = std::chrono::steady_clock::now();
            for (int t = 0; t < 40; ++t) s->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
            const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
            s->OnRuntimeStop(nullptr);
            return us;
        };
        const double full64Us = benchBoneLOD(0);
        const double lod12Us = benchBoneLOD(12);
        std::cout << "  [M22-D1.3] BoneLOD 200x40 (64-bone): full64=" << full64Us
                  << " us, lod12=" << lod12Us << " us\n";
        ANIMATION_CHECK(lod12Us < full64Us, "M22-D1.3 BoneLOD reduces CPU cost across 64-bone actors");
        return true;
    }

    bool TestM22E22CameraPresentationLODAndAnimatorCodecRoundTrip() {
        using namespace Kite;
        auto rig = std::make_shared<Skeleton>("CamLODRig64");
        for (int b = 0; b < 64; ++b) {
            Bone bone;
            bone.Name = "B" + std::to_string(b);
            bone.ParentID = b - 1;
            bone.HasExplicitBindTRS = true;
            bone.BindTranslation = (b == 0) ? glm::vec3(0.0f) : glm::vec3(0.0f, 0.05f, 0.0f);
            bone.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            bone.BindScale = glm::vec3(1.0f);
            bone.LocalTransform = glm::translate(glm::mat4(1.0f), bone.BindTranslation);
            rig->AddBone(bone);
        }
        rig->ComputeInverseBindMatrices();

        AnimationClipDefinition clipDef;
        clipDef.Id = "b4-m22e22-clip";
        clipDef.Name = "CamLODClip";
        clipDef.Duration = 1.0f;
        clipDef.FrameRate = 60.0f;
        {
            AnimationChannel chReq;
            chReq.BoneName = "B40";
            chReq.Rotations = {
                {0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)},
                {0.5f, glm::angleAxis(glm::radians(35.0f), glm::vec3(0.0f, 0.0f, 1.0f))},
                {1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)}
            };
            clipDef.Channels.push_back(std::move(chReq));
        }
        AnimatorControllerDefinition ctrlDef;
        ctrlDef.Id = "b4-m22e22-ctrl";
        ctrlDef.Name = "CamLODCtrl";
        ctrlDef.EntryStateId = "s-run";
        ctrlDef.States = { {"s-run", "Run", AnimationNodeType::Clip, "inline:camlod", 1.0f, true} };
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            {"inline:camlod", BuildBatch4Clip(clipDef, rig.get())}
        };
        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrlDef, rig, "", nullptr, &clips);
        ANIMATION_CHECK(sm != nullptr, "Compiled M22-E2.2 camera presentation LOD controller");

        auto scene = std::make_shared<Scene>();
        auto actor = scene->CreateEntity("CamLODActor");
        scene->SetLocalTransform(actor, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        auto anim = std::make_shared<Animator>(rig);
        anim->SetStateMachine(sm);
        auto& ac = actor.AddComponent<AnimatorComponent>(anim);
        ac.AllowSceneEventDispatch = false;
        ac.UseCameraPresentationLOD = true;
        ac.RequiredBoneNames = {"B40"};

        scene->OnRuntimeStart(nullptr);

        // Near camera looking directly at actor -> full rate (URO=1) and all bones (ResolvedActiveBoneCount == 0).
        scene->SetAnimationPresentationCameraHint({glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f, 0.0f, -1.0f), 60.0f, true});
        scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
        ANIMATION_CHECK(ac.ResolvedPoseIntervalTicks == 1 && ac.ResolvedActiveBoneCount == 0,
                        "Near camera hint uses full pose interval and all bones");

        // Far camera -> screen fraction < 0.02 triggers thinned URO + Bone LOD while preserving RequiredBoneNames B40.
        scene->SetAnimationPresentationCameraHint({glm::vec3(0.0f, 0.0f, 180.0f), glm::vec3(0.0f, 0.0f, -1.0f), 60.0f, true});
        for (int t = 0; t < 4; ++t) {
            scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
        }
        ANIMATION_CHECK(ac.ResolvedPoseIntervalTicks >= 4 && ac.ResolvedActiveBoneCount > 0 && ac.ResolvedActiveBoneCount < 64 &&
                        ac.SkippedPoseEvalCount > 0,
                        "Far camera hint activates URO skipping and reduced active bone prefix");
        ANIMATION_CHECK(ac.ActiveLODPlan.RetainedMask.size() == 64 && ac.ActiveLODPlan.RetainedMask[40] != 0,
                        "RequiredBoneNames bone B40 stays active under camera-driven Bone LOD");

        // Codec serialization round-trip preserves M22 AnimatorComponent fields.
        ac.ActiveBoneCount = 16;
        ac.PresentationPoseIntervalTicks = 3;
        ac.UseCameraPresentationLOD = true;
        ac.RequiredBoneNames = {"B40", "B12"};
        SceneSerializer ser(scene.get());
        const std::string yaml = ser.SerializeToString();
        auto scene2 = std::make_shared<Scene>();
        SceneSerializer deser(scene2.get());
        ANIMATION_CHECK(deser.DeserializeFromString(yaml), "Deserialized M22 AnimatorComponent YAML");
        Entity loaded = scene2->GetEntityByUUID(actor.GetUUID());
        ANIMATION_CHECK((bool)loaded && loaded.HasComponent<AnimatorComponent>(), "Loaded AnimatorComponent entity");
        const auto& loadedAc = loaded.GetComponent<AnimatorComponent>();
        ANIMATION_CHECK(loadedAc.ActiveBoneCount == 16 &&
                        loadedAc.PresentationPoseIntervalTicks == 3 &&
                        loadedAc.UseCameraPresentationLOD &&
                        loadedAc.RequiredBoneNames.size() == 2 &&
                        loadedAc.RequiredBoneNames[0] == "B40" &&
                        loadedAc.RequiredBoneNames[1] == "B12",
                        "SceneSerializer round-trips all M22 AnimatorComponent LOD/URO fields cleanly");

        scene->OnRuntimeStop(nullptr);
        return true;
    }

} // namespace

bool RunAnimationBatch4Tests() {
    JobSystemTestGuard jobGuard;
    if (!TestPhysicsQueryFiltersAndSelfIgnore()) return false;
    if (!TestSceneFootIKWithJoltStepAndMissingPhysicsFallback()) return false;
    if (!TestBoneSocketPersistenceRemappingCyclesAndEmitterSync()) return false;
    if (!TestCharacterVFXMigratedToAnimationPhaseWithTrueFixedDt()) return false;
    if (!TestRootMotionPipelineArbitrationWallCollisionAndPurge()) return false;
    if (!TestAnimationEventBufferSceneBusPreviewAndScriptABI()) return false;
    if (!TestParallelAnimationEvaluationAndDeterministicEventOrder()) return false;
    if (!TestPrePhysicsTargetPoseOptInGateAndNoDoubleStep()) return false;
    if (!TestSimulationClockPresentationLerpAndZeroClockMutation()) return false;
    if (!TestPresentationTeleportDiscontinuitySnap()) return false;
    if (!TestAnimatorComponentHelpersAndRequiresPrePhysicsPoseSerialization()) return false;
    if (!TestM19A21SkinnedExtractionPalettesOverridesAndDeformedBounds()) return false;
    if (!TestM19A33CaptureFilteringRTAndOpenGLCompatibility()) return false;
    if (!TestM19MarkerSocketSpawnLerpAndScriptVFXAPI()) return false;
    if (!TestM22D12AnimationUROAndSharedCache()) return false;
    if (!TestM22D13AncestorClosedBoneLODAndFullPaletteFallback()) return false;
    if (!TestM22E22CameraPresentationLODAndAnimatorCodecRoundTrip()) return false;
    return true;
}
