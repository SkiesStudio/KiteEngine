#include <Kite/RagdollComponent.hpp>
#include <Kite/SceneRagdollBridge.hpp>
#include <Kite/PhysicsRagdoll.hpp>
#include <Kite/PhysicsHandles.hpp>
#if defined(JPH_NAMESPACE_BEGIN)
#error "RagdollComponent.hpp, SceneRagdollBridge.hpp, and PhysicsRagdoll.hpp must remain Jolt-free"
#endif

#include <Kite/AnimationClip.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/AnimationStateMachine.hpp>
#include <Kite/Animator.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/AssetTypes.hpp>
#include <Kite/AudioComponents.hpp>
#include <Kite/AudioEngine.hpp>
#include <Kite/AudioListener.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneAudioBridge.hpp>
#include <Kite/ScenePhysicsQueries.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/Skeleton.hpp>

#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    int g_Failures = 0;

    void Check(bool condition, const char* expr, int line) {
        if (!condition) {
            std::cerr << "[FAIL] Test_PhysicsCharactersVehiclesAndRagdoll.cpp:" << line
                      << " (" << expr << ")" << std::endl;
            ++g_Failures;
        }
    }

#define KITE_TEST_CHECK(cond) Check((cond), #cond, __LINE__)

    bool AllMatricesFinite(const std::vector<glm::mat4>& mats) {
        for (const auto& m : mats) {
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    if (!std::isfinite(m[c][r])) return false;
                }
            }
        }
        return true;
    }

    std::shared_ptr<Kite::Skeleton> BuildRagdollTestSkeleton() {
        auto skel = std::make_shared<Kite::Skeleton>("RagdollHero");
        auto add = [&](const std::string& name, int parentIdx, const glm::vec3& pos) {
            Kite::Bone b;
            b.Name = name;
            b.ParentID = parentIdx;
            b.HasExplicitBindTRS = true;
            b.BindTranslation = pos;
            b.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            b.BindScale = glm::vec3(1.0f);
            b.LocalTransform = Kite::BoneTransform(pos, b.BindRotation, b.BindScale).ToMatrix();
            return skel->AddBone(b);
        };
        const int pelvis = add("Pelvis", -1, glm::vec3(0.0f, 1.0f, 0.0f));
        const int torso = add("Torso", pelvis, glm::vec3(0.0f, 0.45f, 0.0f));
        const int head = add("Head", torso, glm::vec3(0.0f, 0.40f, 0.0f));
        const int lArm = add("LeftArm", torso, glm::vec3(-0.30f, 0.25f, 0.0f));
        const int lHand = add("LeftHand", lArm, glm::vec3(-0.40f, 0.0f, 0.0f));
        const int rArm = add("RightArm", torso, glm::vec3(0.30f, 0.25f, 0.0f));
        const int rHand = add("RightHand", rArm, glm::vec3(0.40f, 0.0f, 0.0f));
        (void)head;
        (void)lHand;
        (void)rHand;
        skel->ComputeInverseBindMatrices();
        skel->RebuildDerivedData();
        return skel;
    }

    std::shared_ptr<Kite::Animator> BuildSwingingAnimator(const std::shared_ptr<Kite::Skeleton>& skel) {
        auto clip = std::make_shared<Kite::AnimationClip>("SwingArms", 1.0f);
        Kite::AnimationChannel armCh;
        armCh.BoneName = "RightArm";
        armCh.Rotations = {
            { 0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) },
            { 0.5f, glm::angleAxis(glm::radians(75.0f), glm::vec3(0.0f, 0.0f, 1.0f)) },
            { 1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) }
        };
        clip->AddChannel(armCh);

        Kite::AnimationChannel handCh;
        handCh.BoneName = "RightHand";
        handCh.Rotations = {
            { 0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) },
            { 0.5f, glm::angleAxis(glm::radians(35.0f), glm::vec3(0.0f, 0.0f, 1.0f)) },
            { 1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) }
        };
        clip->AddChannel(handCh);

        auto sm = std::make_shared<Kite::AnimationStateMachine>();
        Kite::AnimationState s;
        s.Name = "Swing";
        s.Clip = clip;
        s.Loop = true;
        sm->AddState(s);
        sm->SetEntryState("Swing");

        auto animator = std::make_shared<Kite::Animator>(skel);
        animator->SetStateMachine(sm);
        return animator;
    }

    void TestPhysicsRagdollAssetRoundTrip() {
        std::cout << "[RUN] TestPhysicsRagdollAssetRoundTrip..." << std::endl;
        const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "kite_m27_f11_ragdoll_asset";
        std::filesystem::remove_all(tempDir);
        std::filesystem::create_directories(tempDir);
        const std::filesystem::path assetPath = tempDir / "HeroRagdoll.kiteasset";

        Kite::KitePhysicsRagdollAsset src;
        src.Name = "HeroRagdoll";
        src.SkeletonPath = "assets/hero.skel.kiteasset";
        src.LinearDamping = 0.10f;
        src.AngularDamping = 0.25f;

        Kite::KitePhysicsRagdollBoneAsset pelvis;
        pelvis.BoneName = "Pelvis";
        pelvis.Shape = Kite::RagdollBoneShapeKind::Box;
        pelvis.HalfExtents = glm::vec3(0.16f, 0.14f, 0.12f);
        pelvis.Mass = 22.0f;
        pelvis.SurfaceTag = "Flesh";
        src.Bones.push_back(pelvis);

        Kite::KitePhysicsRagdollBoneAsset head;
        head.BoneName = "Head";
        head.ParentBoneName = "Pelvis";
        head.Shape = Kite::RagdollBoneShapeKind::Sphere;
        head.Radius = 0.13f;
        head.Mass = 5.5f;
        head.TwistMinDeg = -45.0f;
        head.TwistMaxDeg = 45.0f;
        head.NormalHalfConeDeg = 40.0f;
        head.PlaneHalfConeDeg = 35.0f;
        src.Bones.push_back(head);

        std::string err;
        KITE_TEST_CHECK(Kite::AssetSerializer::SavePhysicsRagdoll(assetPath, src, &err));
        KITE_TEST_CHECK(Kite::AssetDSL::PeekAssetKindFromFile(assetPath) == Kite::AssetKind::PhysicsRagdoll);
        KITE_TEST_CHECK(Kite::GetAssetTypeFromPath(assetPath) == Kite::AssetType::PhysicsRagdoll);

        Kite::KitePhysicsRagdollAsset loaded;
        KITE_TEST_CHECK(Kite::AssetSerializer::LoadPhysicsRagdoll(assetPath, loaded, &err));
        KITE_TEST_CHECK(loaded.SkeletonPath == src.SkeletonPath);
        KITE_TEST_CHECK(std::abs(loaded.LinearDamping - src.LinearDamping) < 1e-4f);
        KITE_TEST_CHECK(loaded.Bones.size() == 2);
        KITE_TEST_CHECK(loaded.Bones[0].BoneName == "Pelvis" && loaded.Bones[0].Shape == Kite::RagdollBoneShapeKind::Box);
        KITE_TEST_CHECK(loaded.Bones[1].BoneName == "Head" && loaded.Bones[1].ParentBoneName == "Pelvis");
        KITE_TEST_CHECK(loaded.Bones[1].Shape == Kite::RagdollBoneShapeKind::Sphere);
        KITE_TEST_CHECK(std::abs(loaded.Bones[1].TwistMaxDeg - 45.0f) < 1e-4f);

        std::cout << "[PASS] TestPhysicsRagdollAssetRoundTrip" << std::endl;
    }

    void TestRagdollModesKinematicActiveAndFullSimulation() {
        std::cout << "[RUN] TestRagdollModesKinematicActiveAndFullSimulation..." << std::endl;

        auto skel = BuildRagdollTestSkeleton();
        Kite::PhysicsScene physicsScene;
        Kite::Scene scene;

        // Ground plane at y = 0
        Kite::Entity ground = scene.CreateEntity("Ground");
        scene.SetLocalTransform(ground, glm::vec3(0.0f, -0.5f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        ground.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Static);
        ground.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box, glm::vec3(20.0f, 0.5f, 20.0f));

        // Character with Animator, CharacterController, BoneSocket, and RagdollComponent
        Kite::Entity hero = scene.CreateEntity("RagdollActor");
        scene.SetLocalTransform(hero, glm::vec3(0.0f, 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        auto& ac = hero.AddComponent<Kite::AnimatorComponent>(BuildSwingingAnimator(skel));
        ac.Playing = true;
        auto& ccc = hero.AddComponent<Kite::CharacterControllerComponent>();
        ccc.Settings.HalfHeight = 0.5f;
        ccc.Settings.Radius = 0.3f;

        auto& rag = hero.AddComponent<Kite::RagdollComponent>();
        rag.Mode = Kite::RagdollMode::KinematicHitboxes;
        rag.AutoGenerateFromSkeleton = true;
        rag.DefaultBoneRadius = 0.09f;
        rag.MotorStiffness = 14.0f;
        rag.MotorDamping = 0.85f;
        rag.MaxMotorTorque = 1800.0f;

        Kite::Entity handProp = scene.CreateEntity("HandSword");
        handProp.SetParent(hero, false);
        auto& sock = handProp.AddComponent<Kite::BoneSocketComponent>();
        sock.BoneName = "RightHand";

        // Test Scene::Copy clears transient runtime ragdoll handles cleanly
        {
            auto copied = Kite::Scene::Copy(std::shared_ptr<Kite::Scene>(&scene, [](Kite::Scene*) {}));
            KITE_TEST_CHECK(copied != nullptr);
            Kite::Entity copiedHero = copied->GetEntityByUUID(hero.GetUUID());
            KITE_TEST_CHECK(copiedHero && copiedHero.HasComponent<Kite::RagdollComponent>());
            KITE_TEST_CHECK(copiedHero.GetComponent<Kite::RagdollComponent>().Mode == Kite::RagdollMode::KinematicHitboxes);
            KITE_TEST_CHECK(copiedHero.GetComponent<Kite::RagdollComponent>().RuntimeRagdoll == nullptr);
        }

        scene.OnRuntimeStart(&physicsScene);
        KITE_TEST_CHECK(rag.RuntimeRagdoll != nullptr && rag.RuntimeRagdoll->IsInSimulation());
        KITE_TEST_CHECK(rag.RuntimeBoneBindings.size() >= 5);

        const float dt = 1.0f / 60.0f;

        // 1. KinematicHitboxes: advance animation to peak arm raise (t=0.5s), raycast raised arm height for limb hit!
        for (int i = 0; i < 30; ++i) {
            scene.StepSimulation(Kite::Timestep(dt), &physicsScene);
        }
        KITE_TEST_CHECK(AllMatricesFinite(ac.AnimatorInstance->GetGlobalMatrices()));
        KITE_TEST_CHECK(AllMatricesFinite(ac.AnimatorInstance->GetSkinningMatrices()));

        // Raycast across Head bone region (Pelvis=1.0 + Torso=0.45 + Head=0.40 => ~1.85m..2.05m)
        Kite::SceneHitResult limbHit{};
        Kite::SceneQueryFilter limbFilter;
        if (ccc.RuntimeController) {
            // Ignore character inner capsule so we strictly hit skeletal ragdoll hitboxes.
            const auto innerH = Kite::PhysicsBodyHandle(ccc.RuntimeController->GetInnerBodyID().GetIndexAndSequenceNumber());
            std::vector<Kite::PhysicsBodyHandle> ignoreChar{ innerH };
            limbFilter.IgnoreBodies = ignoreChar;
            KITE_TEST_CHECK(Kite::ScenePhysicsQueries::Raycast(
                scene, &physicsScene, glm::vec3(0.0f, 1.92f, 2.0f), glm::vec3(0.0f, 0.0f, -1.0f), 5.0f, limbHit, limbFilter));
        } else {
            KITE_TEST_CHECK(Kite::ScenePhysicsQueries::Raycast(
                scene, &physicsScene, glm::vec3(0.0f, 1.92f, 2.0f), glm::vec3(0.0f, 0.0f, -1.0f), 5.0f, limbHit, limbFilter));
        }
        KITE_TEST_CHECK(limbHit.HitEntity == hero);
        int32_t hitSkelBone = -1;
        std::string hitBoneName;
        const auto resolvedOwner = Kite::SceneRagdollBridge::FindEntityAndBoneByBody(
            scene,
            Kite::PhysicsBodyHandle{}, // unused sanity call
            nullptr,
            nullptr);
        KITE_TEST_CHECK(resolvedOwner == entt::null);

        // Verify via Raw PhysicsScene::CastRay -> FindEntityAndBoneByBody using exact body handle
        Kite::PhysicsQueryFilter rawFilter;
        Kite::RayCastHit rawLimbHit{};
        std::vector<Kite::PhysicsBodyHandle> rawIgnore;
        if (ccc.RuntimeController) {
            rawIgnore.emplace_back(ccc.RuntimeController->GetInnerBodyID().GetIndexAndSequenceNumber());
            rawFilter.IgnoreBodies = rawIgnore;
        }
        KITE_TEST_CHECK(physicsScene.CastRay(
            glm::vec3(0.0f, 1.92f, 2.0f), glm::vec3(0.0f, 0.0f, -1.0f), 5.0f, rawLimbHit, rawFilter));
        const Kite::PhysicsBodyHandle hitBodyHandle(rawLimbHit.HitBodyID.GetIndexAndSequenceNumber());
        KITE_TEST_CHECK(Kite::SceneRagdollBridge::FindEntityAndBoneByBody(scene, hitBodyHandle, &hitSkelBone, &hitBoneName) ==
                        static_cast<entt::entity>(hero));
        KITE_TEST_CHECK(hitBoneName == "Head" || hitBoneName == "Torso");

        // 2. ActiveRagdoll: transition smoothly -> motors drive limbs physically with finite pose & no crash.
        rag.Mode = Kite::RagdollMode::ActiveRagdoll;
        for (int i = 0; i < 20; ++i) {
            scene.StepSimulation(Kite::Timestep(dt), &physicsScene);
        }
        KITE_TEST_CHECK(rag.RuntimeRagdoll->GetDriveMode() == Kite::RagdollDriveMode::ActiveMotor);
        KITE_TEST_CHECK(AllMatricesFinite(ac.AnimatorInstance->GetGlobalMatrices()));
        KITE_TEST_CHECK(AllMatricesFinite(ac.AnimatorInstance->GetSkinningMatrices()));

        // 3. FullRagdoll: disables CharacterController pushing, collapses onto ground plane without NaNs or tunneling.
        rag.Mode = Kite::RagdollMode::FullRagdoll;
        rag.RuntimeRagdoll->AddImpulse(glm::vec3(15.0f, 0.0f, 0.0f));
        for (int i = 0; i < 75; ++i) {
            scene.StepSimulation(Kite::Timestep(dt), &physicsScene);
        }
        KITE_TEST_CHECK(ccc.RuntimeController && !ccc.RuntimeController->IsEnabledInSimulation());
        KITE_TEST_CHECK(AllMatricesFinite(ac.AnimatorInstance->GetGlobalMatrices()));
        KITE_TEST_CHECK(AllMatricesFinite(ac.AnimatorInstance->GetSkinningMatrices()));
        KITE_TEST_CHECK(rag.HasValidWorldPoseCache && !rag.CachedWorldBoneMatrices.empty());
        const float fallenPelvisY = rag.CachedWorldBoneMatrices[0][3].y;
        KITE_TEST_CHECK(fallenPelvisY < 0.75f && fallenPelvisY > -0.25f);
        KITE_TEST_CHECK(handProp.GetComponent<Kite::BoneSocketComponent>().HasValidWorldTransform);

        // Transition back to Disabled re-enables CharacterController cleanly; OnRuntimeStop frees all ragdoll bodies.
        rag.Mode = Kite::RagdollMode::Disabled;
        scene.StepSimulation(Kite::Timestep(dt), &physicsScene);
        KITE_TEST_CHECK(ccc.RuntimeController && ccc.RuntimeController->IsEnabledInSimulation());
        KITE_TEST_CHECK(!rag.RuntimeRagdoll->IsInSimulation());

        scene.OnRuntimeStop(&physicsScene);
        KITE_TEST_CHECK(rag.RuntimeRagdoll == nullptr);
        KITE_TEST_CHECK(physicsScene.GetNumBodies() == 0);

        std::cout << "[PASS] TestRagdollModesKinematicActiveAndFullSimulation (fallenPelvisY="
                  << fallenPelvisY << ", hitBone=" << hitBoneName << ")" << std::endl;
    }

    void TestAudioDopplerAndBudgetedOcclusion() {
        std::cout << "[RUN] TestAudioDopplerAndBudgetedOcclusion..." << std::endl;
        Kite::PhysicsScene physicsScene;
        Kite::Scene scene;

        // Ground & Occluder wall at x = 3.0 blocking sources at x >= 5.0
        Kite::Entity ground = scene.CreateEntity("Floor");
        scene.SetLocalTransform(ground, glm::vec3(0.0f, -0.5f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        ground.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Static);
        ground.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box, glm::vec3(50.0f, 0.5f, 50.0f));

        Kite::Entity wall = scene.CreateEntity("AcousticWall");
        scene.SetLocalTransform(wall, glm::vec3(3.0f, 1.5f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        wall.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Static);
        wall.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box, glm::vec3(0.3f, 4.0f, 20.0f));

        // Moving character with child AudioListener verifying Doppler velocity propagation
        Kite::Entity player = scene.CreateEntity("MovingListenerActor");
        scene.SetLocalTransform(player, glm::vec3(0.0f, 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        auto& ccc = player.AddComponent<Kite::CharacterControllerComponent>();
        ccc.WalkSpeed = 6.0f;
        ccc.Settings.GroundAcceleration = 0.0f;
        ccc.Settings.GroundDeceleration = 0.0f;
        ccc.MoveDirection = glm::vec3(0.0f, 0.0f, 1.0f);

        Kite::Entity earNode = scene.CreateEntity("EarChild");
        earNode.SetParent(player, false);
        scene.SetLocalTransform(earNode, glm::vec3(0.0f, 1.6f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        earNode.AddComponent<Kite::AudioListenerComponent>(true);

        // 12 occluded-enabled audio sources: 6 behind the wall (x=6.0) + 6 clear line-of-sight (x=-4.0)
        std::vector<Kite::Entity> occludedSources;
        std::vector<Kite::Entity> clearSources;
        for (int i = 0; i < 6; ++i) {
            Kite::Entity sOcc = scene.CreateEntity("OccludedSrc_" + std::to_string(i));
            scene.SetLocalTransform(sOcc, glm::vec3(6.0f, 1.5f, static_cast<float>(i) * 0.8f - 2.0f),
                                    glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            auto& aOcc = sOcc.AddComponent<Kite::AudioSourceComponent>();
            aOcc.Spatialized = true;
            aOcc.OcclusionEnabled = true;
            aOcc.OcclusionGain = 0.25f;
            aOcc.OcclusionSmoothing = 0.0f; // Snap factor for clear verification
            aOcc.MaxDistance = 80.0f;
            occludedSources.push_back(sOcc);

            Kite::Entity sClr = scene.CreateEntity("ClearSrc_" + std::to_string(i));
            scene.SetLocalTransform(sClr, glm::vec3(-4.0f, 1.5f, static_cast<float>(i) * 0.8f - 2.0f),
                                    glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            auto& aClr = sClr.AddComponent<Kite::AudioSourceComponent>();
            aClr.Spatialized = true;
            aClr.OcclusionEnabled = true;
            aClr.OcclusionGain = 0.25f;
            aClr.OcclusionSmoothing = 0.0f;
            aClr.MaxDistance = 80.0f;
            clearSources.push_back(sClr);
        }

        Kite::SceneAudioBridge::SetOcclusionSettings(scene, Kite::SceneAudioOcclusionSettings{ 4u });

        scene.OnRuntimeStart(&physicsScene);
        const float dt = 1.0f / 60.0f;
        scene.StepSimulation(Kite::Timestep(dt), &physicsScene);

        // Occlusion obeys strict 4/tick budget and character listener velocity builds toward WalkSpeed
        KITE_TEST_CHECK(Kite::SceneAudioBridge::GetLastTickOcclusionQueryCount(scene) == 4u);
        KITE_TEST_CHECK(Kite::AudioListener::GetVelocity().z > 1.5f);

        // Two more ticks complete round-robin across all 12 sources (4 * 3 = 12) and reach grounded WalkSpeed (~6 m/s).
        scene.StepSimulation(Kite::Timestep(dt), &physicsScene);
        scene.StepSimulation(Kite::Timestep(dt), &physicsScene);
        KITE_TEST_CHECK(Kite::AudioListener::GetVelocity().z > 5.0f);

        for (const Kite::Entity& e : occludedSources) {
            const auto& asc = e.GetComponent<Kite::AudioSourceComponent>();
            KITE_TEST_CHECK(asc.IsOccluded);
            KITE_TEST_CHECK(std::abs(asc.CurrentOcclusionFactor - 0.25f) < 0.01f);
        }
        for (const Kite::Entity& e : clearSources) {
            const auto& asc = e.GetComponent<Kite::AudioSourceComponent>();
            KITE_TEST_CHECK(!asc.IsOccluded);
            KITE_TEST_CHECK(std::abs(asc.CurrentOcclusionFactor - 1.0f) < 0.01f);
        }

        scene.OnRuntimeStop(&physicsScene);
        std::cout << "[PASS] TestAudioDopplerAndBudgetedOcclusion" << std::endl;
    }

    void TestPhysicsImpactAudioCooldownAndSurfaceTags() {
        std::cout << "[RUN] TestPhysicsImpactAudioCooldownAndSurfaceTags..." << std::endl;
        Kite::PhysicsScene physicsScene;
        Kite::Scene scene;

        const uint32_t metalId = Kite::SurfaceTagRegistry::Get().Register("Metal");

        Kite::Entity plate = scene.CreateEntity("MetalPlate");
        scene.SetLocalTransform(plate, glm::vec3(0.0f, -0.5f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        plate.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Static);
        auto& plateShape = plate.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box, glm::vec3(10.0f, 0.5f, 10.0f));
        plateShape.SurfaceTag = "Metal";
        plateShape.Restitution = 0.0f;

        Kite::Entity ball = scene.CreateEntity("IronBall");
        scene.SetLocalTransform(ball, glm::vec3(0.0f, 2.5f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
        ball.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Dynamic);
        auto& ballShape = ball.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Sphere, 0.4f);
        ballShape.SurfaceTag = "Iron";
        auto& imp = ball.AddComponent<Kite::PhysicsImpactAudioComponent>();
        imp.MinImpactSpeed = 0.5f;
        imp.MinNormalImpulse = 0.1f;
        imp.CooldownSeconds = 0.25f;
        imp.SurfaceRules.push_back(Kite::PhysicsImpactAudioRule{ "Metal", "", 0.85f, 0.9f, 1.1f });

        scene.OnRuntimeStart(&physicsScene);
        const float dt = 1.0f / 60.0f;
        for (int i = 0; i < 65 && imp.TotalTriggeredCount == 0; ++i) {
            scene.StepSimulation(Kite::Timestep(dt), &physicsScene);
        }
        // Step 2 more frames during settling so continuous stay/scrape falls within CooldownSeconds=0.25s.
        scene.StepSimulation(Kite::Timestep(dt), &physicsScene);
        scene.StepSimulation(Kite::Timestep(dt), &physicsScene);

        // Physical impact + cooldown suppression on persistent sliding/settling contacts
        KITE_TEST_CHECK(imp.TotalTriggeredCount == 1u);
        KITE_TEST_CHECK(imp.LastTriggeredSurfaceTagId == metalId);
        KITE_TEST_CHECK(imp.LastTriggeredVolume > 0.0f);

        // Explicit burst below cooldown is suppressed; after advancing time past 0.25s another hard impact triggers again.
        KITE_TEST_CHECK(!Kite::SceneAudioBridge::OnPhysicsContact(
            scene, static_cast<entt::entity>(ball), static_cast<uint64_t>(plate.GetUUID()),
            4.0f, 10.0f, metalId, glm::vec3(0.0f), false));
        KITE_TEST_CHECK(imp.TotalSuppressedByCooldown >= 1u);

        imp.RuntimeTimeSeconds += 0.30f;
        KITE_TEST_CHECK(Kite::SceneAudioBridge::OnPhysicsContact(
            scene, static_cast<entt::entity>(ball), static_cast<uint64_t>(plate.GetUUID()),
            5.0f, 15.0f, metalId, glm::vec3(0.0f), false));
        KITE_TEST_CHECK(imp.TotalTriggeredCount == 2u);

        scene.OnRuntimeStop(&physicsScene);
        std::cout << "[PASS] TestPhysicsImpactAudioCooldownAndSurfaceTags" << std::endl;
    }

} // namespace

int main() {
    Kite::JobSystem::Init(2);
    Kite::PhysicsEngine::Init();
    Kite::AudioEngineSpecification audioSpec{};
    audioSpec.HeadlessSafe = true;
    audioSpec.NoDevice = true;
    Kite::AudioEngine::Init(audioSpec);

    TestPhysicsRagdollAssetRoundTrip();
    TestRagdollModesKinematicActiveAndFullSimulation();
    TestAudioDopplerAndBudgetedOcclusion();
    TestPhysicsImpactAudioCooldownAndSurfaceTags();

    Kite::AudioEngine::Shutdown();
    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();

    if (g_Failures != 0) {
        std::cerr << "Test_PhysicsCharactersVehiclesAndRagdoll FAILED with " << g_Failures << " error(s)." << std::endl;
        return 1;
    }
    std::cout << "ALL PhysicsCharactersVehiclesAndRagdollTests PASSED." << std::endl;
    return 0;
}
