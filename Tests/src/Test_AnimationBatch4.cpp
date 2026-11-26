#include "AnimationTestHarness.hpp"

#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/AnimationDefinition.hpp>
#include <Axle/AnimationIK.hpp>
#include <Axle/Animator.hpp>
#include <Axle/AssemblySerializer.hpp>
#include <Axle/CharacterController.hpp>
#include <Axle/Components.hpp>
#include <Axle/Entity.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/PhysicsLayers.hpp>
#include <Axle/PhysicsScene.hpp>
#include <Axle/Scene.hpp>
#include <Axle/SceneCharacterBridge.hpp>
#include <Axle/SceneSerializer.hpp>
#include <Axle/ScriptModule.hpp>
#include <Axle/ScriptableEntity.hpp>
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
            if (!Axle::JobSystem::IsInitialized()) {
                Axle::JobSystem::Init(2);
                DidInit = true;
            }
        }
        ~JobSystemTestGuard() {
            if (DidInit) {
                Axle::JobSystem::Shutdown();
            }
        }
    };

    std::shared_ptr<const Axle::AnimationClip> BuildBatch4Clip(
        const Axle::AnimationClipDefinition& def,
        const Axle::Skeleton* rig) {
        auto clip = std::make_shared<Axle::AnimationClip>(def.Name, def.Duration, def.FrameRate);
        clip->SetEvents(def.Events);
        clip->SetSyncMarkers(def.SyncMarkers);
        clip->SetRootMotion(def.RootMotion);
        clip->ReplaceChannels(def.Channels, rig);
        return clip;
    }

    std::shared_ptr<Axle::Skeleton> BuildBatch4BipedRig() {
        auto skel = std::make_shared<Axle::Skeleton>("Batch4Rig");
        auto addBone = [&](const char* name, int parent, const glm::vec3& pos) {
            Axle::Bone b;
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

    class EventReadingScript final : public Axle::ScriptableEntity {
    public:
        int ObservedEventCount = 0;
        std::string LastEventName;
        uint64_t LastTickSeen = 0;

        void OnFixedUpdate(Axle::Timestep /*ts*/) override {
            // ABI v4 check happens inside actual Scene pipeline via AnimationEventBufferComponent
        }

        void OnLateUpdate(Axle::Timestep /*ts*/) override {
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
        using namespace Axle;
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
        using namespace Axle;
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
        using namespace Axle;
        Batch4TempDir tmp("axle_b4_sock");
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
        auto& pec = muzzle.AddComponent<ParticleEmitterComponent>();
        pec.Active = true;
        pec.AutoPlay = true;
        pec.Config.PlayOnAwake = true;
        pec.Config.SimulationSpace = ParticleSimulationSpace::World;
        pec.Config.EmissionRate = 1200.0f;
        pec.Config.Shape.Type = ParticleEmitterShapeType::Point;
        pec.Config.InitialSpeed = FloatRange(0.0f, 0.0f);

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

        ANIMATION_CHECK(pec.System && pec.System->GetActiveParticleCount() > 0,
                        "Socket-attached ParticleEmitter spawns particles in the same fixed tick");
        const glm::vec3& firstParticlePos = pec.System->GetPool().GetPositions()[0];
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

        // Verify AssemblySerializer round-trip + UUID remap
        const std::filesystem::path asmPath = tmp.Path / "SocketHero.axle";
        ANIMATION_CHECK(AssemblySerializer::Serialize(asmPath, hero), "AssemblySerializer serialized Hero + Socket Sword");
        auto asmData = AssemblySerializer::LoadAssemblyData(asmPath);
        ANIMATION_CHECK(asmData.IsValid && !asmData.RootNode.Children.empty() && asmData.RootNode.Children[0].HasBoneSocket,
                        "LoadAssemblyData parsed BoneSocketComponent on child");
        const std::filesystem::path asmResaved = tmp.Path / "SocketHeroResaved.axle";
        ANIMATION_CHECK(AssemblySerializer::SaveAssemblyData(asmResaved, asmData), "SaveAssemblyData wrote BoneSocketComponent");

        auto scene3 = std::make_shared<Scene>();
        Entity spawnedHero = AssemblySerializer::Deserialize(asmResaved, scene3.get());
        ANIMATION_CHECK((bool)spawnedHero && spawnedHero.GetChildCount() == 1, "Spawned SocketHero assembly");
        Entity spawnedSword = spawnedHero.GetChildren()[0];
        ANIMATION_CHECK(spawnedSword.HasComponent<BoneSocketComponent>() &&
                        spawnedSword.GetComponent<BoneSocketComponent>().TargetEntityUUID == spawnedHero.GetUUID() &&
                        spawnedSword.GetComponent<BoneSocketComponent>().TargetEntityUUID != hero.GetUUID(),
                        "AssemblySerializer::Deserialize remapped BoneSocket TargetEntityUUID to spawned hero instance");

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
        using namespace Axle;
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
        ANIMATION_CHECK(cvfx.RuntimeVFX != nullptr, "CharacterVFX RuntimeVFX initialized");

        // Calling OnPostStepSync alone 5 times must NOT step CharacterVFX (legacy 0.016f path removed!)
        for (int i = 0; i < 5; ++i) {
            SceneCharacterBridge::OnPostStepSync(*scene, nullptr);
        }
        ANIMATION_CHECK(cvfx.RuntimeVFX->GetFootstepCount() == 0 && cvfx.RuntimeVFX->GetTotalActiveParticles() == 0,
                        "CharacterVFX no longer runs inside OnPostStepSync with hardcoded 0.016f");

        // Run 3 AnimationVFX steps with fixedDt = 0.05s:
        // distance = 8.0 * 3 * 0.05 = 1.2m >= StrideLength(1.0m) -> 1 footstep!
        // (Had it used 0.016f instead of fixedDt, distance would be 0.384m -> 0 footsteps.)
        const Timestep fixedDt(0.05f);
        for (int i = 0; i < 3; ++i) {
            SceneCharacterBridge::UpdateAnimationAndVFX(*scene, fixedDt, nullptr);
        }
        ANIMATION_CHECK(cvfx.RuntimeVFX->GetFootstepCount() == 1 && cvfx.RuntimeVFX->GetTotalActiveParticles() > 0,
                        "CharacterVFX updates in AnimationVFX phase using actual fixedDt");

        scene->OnRuntimeStop(nullptr);
        return true;
    }

    bool TestRootMotionPipelineArbitrationWallCollisionAndPurge() {
        using namespace Axle;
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
        using namespace Axle;
        static_assert(AXLE_SCRIPT_ABI_VERSION == 5, "M17 Batch 4 must preserve AXLE_SCRIPT_ABI_VERSION == 5");
        ANIMATION_CHECK(AXLE_SCRIPT_ABI_VERSION == 5, "AXLE_SCRIPT_ABI_VERSION remains 5");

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

bool RunAnimationBatch4Tests() {
    JobSystemTestGuard jobGuard;
    if (!TestPhysicsQueryFiltersAndSelfIgnore()) return false;
    if (!TestSceneFootIKWithJoltStepAndMissingPhysicsFallback()) return false;
    if (!TestBoneSocketPersistenceRemappingCyclesAndEmitterSync()) return false;
    if (!TestCharacterVFXMigratedToAnimationPhaseWithTrueFixedDt()) return false;
    if (!TestRootMotionPipelineArbitrationWallCollisionAndPurge()) return false;
    if (!TestAnimationEventBufferSceneBusPreviewAndScriptABI()) return false;
    return true;
}
