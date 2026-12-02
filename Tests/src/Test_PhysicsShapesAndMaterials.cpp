#include <Kite/PhysicsHandles.hpp>
#if defined(JPH_NAMESPACE_BEGIN)
#error "PhysicsHandles.hpp must not transitively include Jolt headers"
#endif
#include <Kite/RagdollComponent.hpp>
#if defined(JPH_NAMESPACE_BEGIN)
#error "RagdollComponent.hpp must not transitively include Jolt headers"
#endif

#include <Kite/AssetLinter.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/Components.hpp>
#include <Kite/DerivedCacheStore.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/KiteJoltMaterial.hpp>
#include <Kite/Package.hpp>
#include <Kite/Path.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/PhysicsRagdoll.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PhysicsShapeCooker.hpp>
#include <Kite/PhysicsShapeSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/ScenePhysicsQueries.hpp>
#include <Kite/SceneRagdollBridge.hpp>
#include <Kite/Skeleton.hpp>
#include <Kite/Animator.hpp>
#include <Kite/Timestep.hpp>

#ifdef KITE_PHYSICS_TEST_HAS_TERRAIN
#include <KiteTerrain/TerrainCollider.hpp>
#include <KiteTerrain/TerrainData.hpp>
#endif

#include <Jolt/Physics/Body/BodyLock.h>

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtc/quaternion.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    int g_Failures = 0;

#define SM_CHECK(cond, msg)                                                                                            \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::cerr << "[FAIL] Line " << __LINE__ << ": " << (msg) << " (" << #cond << ")" << std::endl;             \
            ++g_Failures;                                                                                              \
        }                                                                                                              \
    } while (false)

    std::filesystem::path CreateTempDir(const char* prefix) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        std::filesystem::path dir =
            std::filesystem::temp_directory_path() / (std::string(prefix) + "_" + std::to_string(stamp));
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        return dir;
    }

    bool AllMatricesFinite(const std::vector<glm::mat4>& mats) {
        for (const glm::mat4& m : mats) {
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    if (!std::isfinite(m[c][r])) {
                        return false;
                    }
                }
            }
        }
        return true;
    }

    Kite::KiteMeshSource MakeBowlMeshSource() {
        Kite::KiteMeshSource src;
        src.Name = "BowlMesh";
        src.Vertices = {
            { -6.0f, 0.25f, -6.0f },
            {  6.0f, 0.25f, -6.0f },
            {  6.0f, 0.25f,  6.0f },
            { -6.0f, 0.25f,  6.0f },
            {  0.0f, -0.25f, 0.0f }
        };
        src.Indices = {
            0, 4, 1,
            1, 4, 2,
            2, 4, 3,
            3, 4, 0
        };
        return src;
    }

    Kite::KiteMeshSource MakeWedgeHullSource() {
        Kite::KiteMeshSource src;
        src.Name = "WedgeHull";
        src.Vertices = {
            { -0.5f, -0.4f, -0.5f },
            {  0.5f, -0.4f, -0.5f },
            {  0.5f, -0.4f,  0.5f },
            { -0.5f, -0.4f,  0.5f },
            { -0.2f,  0.5f, -0.2f },
            {  0.2f,  0.5f,  0.2f }
        };
        return src;
    }

    void TestCapsulesHullsMeshAndCompounds() {
        using namespace Kite;
        std::cout << "[RUN] TestCapsulesHullsMeshAndCompounds..." << std::endl;

        PhysicsScene physics;
        Scene scene;

        // 1. Static concave Mesh bowl
        auto bowlSrc = std::make_shared<KiteMeshSource>(MakeBowlMeshSource());
        Entity floor = scene.CreateEntity("StaticBowl");
        floor.AddComponent<MeshInstance3D>().Source = bowlSrc;
        floor.AddComponent<CollisionShape3D>(CollisionShapeType::Mesh);
        floor.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

        // 2. Dynamic Mesh must be rejected safely by ScenePhysicsBridge
        Entity badDynMesh = scene.CreateEntity("BadDynamicMesh");
        badDynMesh.AddComponent<MeshInstance3D>().Source = bowlSrc;
        badDynMesh.AddComponent<CollisionShape3D>(CollisionShapeType::Mesh);
        badDynMesh.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic);

        // 3. Dynamic Capsules (vertical Y and horizontal X axis)
        Entity capY = scene.CreateEntity("CapsuleY");
        capY.GetComponent<TransformComponent>().Translation = { -2.0f, 3.0f, 0.0f };
        auto& capYShape = capY.AddComponent<CollisionShape3D>(CollisionShapeType::Capsule);
        capYShape.Radius = 0.35f;
        capYShape.HalfHeight = 0.5f;
        capYShape.CapsuleAxis = 1;
        capY.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic).Mass = 2.0f;

        Entity capX = scene.CreateEntity("CapsuleX");
        capX.GetComponent<TransformComponent>().Translation = { 2.0f, 3.0f, 0.0f };
        auto& capXShape = capX.AddComponent<CollisionShape3D>(CollisionShapeType::Capsule);
        capXShape.Radius = 0.3f;
        capXShape.HalfHeight = 0.45f;
        capXShape.CapsuleAxis = 0;
        capX.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic).Mass = 2.0f;

        // 4. Dynamic ConvexHull
        auto hullSrc = std::make_shared<KiteMeshSource>(MakeWedgeHullSource());
        Entity hullEnt = scene.CreateEntity("DynamicHull");
        hullEnt.GetComponent<TransformComponent>().Translation = { 0.0f, 3.2f, 0.0f };
        hullEnt.AddComponent<MeshInstance3D>().Source = hullSrc;
        hullEnt.AddComponent<CollisionShape3D>(CollisionShapeType::ConvexHull);
        hullEnt.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic).Mass = 3.0f;

        // 5. Child collider aggregation into Compound parent + explicit Mutable CompoundCollider3D
        Entity childCompRoot = scene.CreateEntity("ChildCompoundRoot");
        childCompRoot.GetComponent<TransformComponent>().Translation = { 0.0f, 2.0f, 2.5f };
        childCompRoot.AddComponent<CollisionShape3D>(CollisionShapeType::Box).HalfExtent = glm::vec3(0.4f);
        childCompRoot.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic).Mass = 4.0f;
        Entity childSub = scene.CreateEntity("ChildColliderPart");
        scene.SetParent(childSub, childCompRoot, false);
        childSub.GetComponent<TransformComponent>().Translation = { 0.8f, 0.0f, 0.0f };
        childSub.AddComponent<CollisionShape3D>(CollisionShapeType::Sphere).Radius = 0.35f;

        Entity explicitComp = scene.CreateEntity("ExplicitMutableCompound");
        explicitComp.GetComponent<TransformComponent>().Translation = { 0.0f, 2.0f, -2.5f };
        auto& cc = explicitComp.AddComponent<CompoundCollider3D>();
        cc.AllowRuntimeShapeMutation = true;
        CompoundSubShapeEntry s0;
        s0.ShapeType = CollisionShapeType::Box;
        s0.HalfExtent = glm::vec3(0.4f);
        s0.Offset = glm::vec3(-0.4f, 0.0f, 0.0f);
        CompoundSubShapeEntry s1;
        s1.ShapeType = CollisionShapeType::Sphere;
        s1.Radius = 0.35f;
        s1.Offset = glm::vec3(0.4f, 0.0f, 0.0f);
        cc.SubShapes = { s0, s1 };
        explicitComp.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic).Mass = 5.0f;

        scene.OnRuntimeStart(&physics);

        SM_CHECK(!floor.GetComponent<RigidBody3D>().RuntimeBodyID.IsInvalid(), "Static mesh floor must exist");
        SM_CHECK(badDynMesh.GetComponent<RigidBody3D>().RuntimeBodyID.IsInvalid(), "Dynamic MeshShape must be rejected");
        SM_CHECK(!capY.GetComponent<RigidBody3D>().RuntimeBodyID.IsInvalid(), "Capsule Y body must exist");
        SM_CHECK(!capX.GetComponent<RigidBody3D>().RuntimeBodyID.IsInvalid(), "Capsule X body must exist");
        SM_CHECK(!hullEnt.GetComponent<RigidBody3D>().RuntimeBodyID.IsInvalid(), "ConvexHull body must exist");

        const auto childRootHandle = childCompRoot.GetComponent<RigidBody3D>().RuntimeBodyID;
        SM_CHECK(physics.IsCompoundBody(childRootHandle) && physics.GetCompoundSubShapeCount(childRootHandle) == 2u,
                 "Hierarchy child collider must aggregate into 2-part compound shape");

        const auto expHandle = explicitComp.GetComponent<RigidBody3D>().RuntimeBodyID;
        SM_CHECK(physics.IsCompoundBody(expHandle) && physics.GetCompoundSubShapeCount(expHandle) == 2u,
                 "Explicit CompoundCollider3D must initialize with 2 subshapes");

        // Runtime subshape mutation: Add -> UpdateTransform -> Remove
        CompoundSubShapeDesc extraSub;
        extraSub.Shape.Kind = PhysicsShapeKind::Box;
        extraSub.Shape.HalfExtent = glm::vec3(0.25f);
        extraSub.Shape.Offset = glm::vec3(0.0f, 0.5f, 0.0f);
        SM_CHECK(physics.AddCompoundSubShape(expHandle, extraSub), "AddCompoundSubShape must succeed on MutableCompound");
        SM_CHECK(physics.GetCompoundSubShapeCount(expHandle) == 3u, "Compound count must become 3 after add");
        SM_CHECK(physics.UpdateCompoundSubShapeTransform(expHandle, 2u, glm::vec3(0.0f, 0.9f, 0.0f), glm::quat(1, 0, 0, 0)),
                 "UpdateCompoundSubShapeTransform must succeed");
        SM_CHECK(physics.RemoveCompoundSubShape(expHandle, 2u), "RemoveCompoundSubShape must succeed");
        SM_CHECK(physics.GetCompoundSubShapeCount(expHandle) == 2u, "Compound count must return to 2 after remove");

        for (int i = 0; i < 120; ++i) {
            scene.ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
        }

        SM_CHECK(capY.GetComponent<TransformComponent>().Translation.y > -0.3f &&
                 capY.GetComponent<TransformComponent>().Translation.y < 1.5f,
                 "Capsule Y must rest on Static Bowl mesh");
        SM_CHECK(hullEnt.GetComponent<TransformComponent>().Translation.y > -0.3f &&
                 hullEnt.GetComponent<TransformComponent>().Translation.y < 1.5f,
                 "Dynamic ConvexHull wedge must rest on Static Bowl mesh");

        scene.OnRuntimeStop(&physics);
        scene.Clear();
        std::cout << "[PASS] TestCapsulesHullsMeshAndCompounds" << std::endl;
    }

    void TestKTDCCookDerivedCacheKTPKAndAssetLintP001ToP005() {
        using namespace Kite;
        std::cout << "[RUN] TestKTDCCookDerivedCacheKTPKAndAssetLintP001ToP005..." << std::endl;

        const std::filesystem::path prevAssetDir = FileSystem::GetAssetDirectory();
        const bool prevStrict = FileSystem::IsStrictPackageMode();
        const std::filesystem::path tempDir = CreateTempDir("kite_m27_shapes_materials_cook");

        auto cleanup = [&]() {
            FileSystem::UnmountPackage();
            FileSystem::SetStrictPackageMode(prevStrict);
            FileSystem::SetAssetDirectory(prevAssetDir);
            std::error_code ec;
            std::filesystem::remove_all(tempDir, ec);
        };

        FileSystem::UnmountPackage();
        FileSystem::SetStrictPackageMode(false);
        FileSystem::SetAssetDirectory(tempDir);

        const KiteMeshSource bowl = MakeBowlMeshSource();
        const SHA256Digest meshHash = SHA256Hasher::ComputeString("bowl-src-v1");
        const SHA256Digest profHash = SHA256Hasher::ComputeString("shipping");

        PhysicsShapeCookRequest cookReq{};
        cookReq.Kind = PhysicsShapeKind::Mesh;
        cookReq.Scale = { 1.0f, 1.0f, 1.0f };
        const SHA256Digest prodKey = PhysicsShapeCooker::ComputePhysicsShapeProductKey(
            42001ULL, "assets/meshes/bowl.kite", meshHash, profHash, cookReq);

        // 1. DerivedCacheStore Put/TryGet + KTDC PHYS deserialize
        DerivedCacheStore cache(tempDir / "derived_cache");
        bool producerRan = false;
        std::vector<uint8_t> cachedBytes;
        bool fromCache = false;
        std::string cacheErr;
        SM_CHECK(cache.GetOrBuild(
                     prodKey,
                     kPhysicsCookedDomain,
                     [&](std::vector<uint8_t>& out, std::string& err) {
                         producerRan = true;
                         const auto res = PhysicsShapeCooker::CookShapeBinary(bowl, prodKey, cookReq);
                         err = res.ErrorMessage;
                         out = res.CookedBytes;
                         return res.Success;
                     },
                     cachedBytes,
                     &fromCache,
                     &cacheErr),
                 "DerivedCacheStore initial physics cook build failed: " + cacheErr);
        SM_CHECK(producerRan && !fromCache && !cachedBytes.empty(), "First GetOrBuild must run producer cleanly");

        std::vector<uint8_t> cachedBytes2;
        bool fromCache2 = false;
        SM_CHECK(cache.GetOrBuild(
                     prodKey,
                     kPhysicsCookedDomain,
                     [&](std::vector<uint8_t>&, std::string&) { return false; },
                     cachedBytes2,
                     &fromCache2,
                     &cacheErr),
                 "Second DerivedCacheStore lookup must hit cache");
        SM_CHECK(fromCache2 && cachedBytes == cachedBytes2, "DerivedCacheStore cache hit must return identical bytes");

        CookedPhysicsShapeMetaV1 meta{};
        std::string desErr;
        JPH::ShapeRefC restored = PhysicsShapeSerializer::DeserializeShapeFromKTDC(cachedBytes, &meta, &desErr);
        SM_CHECK(restored != nullptr, "DeserializeShapeFromKTDC failed: " + desErr);

        // 2. Pack valid & corrupt .kitephys into KTPK v2 and verify strict package restore + corrupt rejection
        std::vector<uint8_t> corruptBytes = cachedBytes;
        corruptBytes[corruptBytes.size() - 8] ^= 0xFFu;
        const std::filesystem::path pkgPath = tempDir / "Shapes.kitepak";
        {
            PackageWriter pw;
            SM_CHECK(pw.Begin(pkgPath), "PackageWriter::Begin failed");
            SM_CHECK(pw.AddData("cooked/bowl.kitephys", cachedBytes.data(), cachedBytes.size()), "AddData bowl failed");
            SM_CHECK(pw.AddData("cooked/corrupt.kitephys", corruptBytes.data(), corruptBytes.size()), "AddData corrupt failed");
            SM_CHECK(pw.Finish(), "PackageWriter::Finish failed");
        }

        FileSystem::SetAssetDirectory(tempDir / "empty_disk");
        SM_CHECK(FileSystem::MountPackage(pkgPath), "MountPackage failed");
        FileSystem::SetStrictPackageMode(true);
        {
            PhysicsScene strictPhysics;
            std::string diag;
            SM_CHECK(strictPhysics.RestoreCookedShape("cooked/bowl.kitephys", nullptr, &diag) != nullptr,
                     "Strict KTPK restore of valid cooked mesh must succeed");
            SM_CHECK(strictPhysics.RestoreCookedShape("cooked/corrupt.kitephys", nullptr, &diag) == nullptr,
                     "Strict KTPK restore of corrupt blob must return nullptr");
        }
        FileSystem::UnmountPackage();
        FileSystem::SetStrictPackageMode(false);
        FileSystem::SetAssetDirectory(prevAssetDir);

        // 3. AssetLinter P001..P005 checks directly via API
        {
            const std::filesystem::path lintRoot = tempDir / "lint_project";
            std::filesystem::create_directories(lintRoot / "assets" / "scenes");
            std::filesystem::create_directories(lintRoot / "assets" / "meshes");
            std::filesystem::create_directories(lintRoot / "Scripts");
            FileSystem::WriteTextFile(lintRoot / "Game.kiteproj",
                "Project:\n"
                "  SchemaVersion: 2\n"
                "  Name: ShapesLintFixture\n"
                "  StartScene: scenes/Start.kitescene\n"
                "  AssetDirectory: assets\n"
                "  ScriptDirectory: Scripts\n");

            KiteMeshSource validTri;
            validTri.Name = "Tri";
            validTri.Vertices = { {0,0,0}, {1,0,0}, {0,1,0} };
            validTri.Indices = { 0, 1, 2 };
            SM_CHECK(AssetSerializer::SaveToKiteText(lintRoot / "assets" / "meshes" / "Tri.kite", validTri),
                     "Save valid mesh for lint");

            KiteMeshSource degenTri;
            degenTri.Name = "Degen";
            degenTri.Vertices = { {0,0,0}, {1,0,0}, {2,0,0} };
            degenTri.Indices = { 0, 1, 2 };
            SM_CHECK(AssetSerializer::SaveToKiteText(lintRoot / "assets" / "meshes" / "Degen.kite", degenTri),
                     "Save degen mesh for lint");

            FileSystem::WriteTextFile(lintRoot / "assets" / "scenes" / "Start.kitescene",
                "# KiteFileIdentity: 1 1001\n"
                "Scene: Start\n"
                "Entities:\n"
                "  - Entity: 10\n"
                "    TagComponent:\n"
                "      Tag: DynMeshP001\n"
                "    TransformComponent:\n"
                "      Translation: [0, 0, 0]\n"
                "      Rotation: [1, 0, 0, 0]\n"
                "      Scale: [1, 1, 1]\n"
                "    MeshInstance3D:\n"
                "      AssetPath: meshes/Tri.kite\n"
                "    RigidBody3D:\n"
                "      MotionType: Dynamic\n"
                "      Mass: 2.0\n"
                "    CollisionShape3D:\n"
                "      ShapeType: Mesh\n"
                "  - Entity: 20\n"
                "    TagComponent:\n"
                "      Tag: BadExtP002\n"
                "    TransformComponent:\n"
                "      Translation: [2, 0, 0]\n"
                "      Rotation: [1, 0, 0, 0]\n"
                "      Scale: [1, 1, 1]\n"
                "    RigidBody3D:\n"
                "      MotionType: Dynamic\n"
                "      AutoMassFromDensity: false\n"
                "      Mass: 0.0\n"
                "    CollisionShape3D:\n"
                "      ShapeType: Box\n"
                "      HalfExtent: [0.0, 1.0, 1.0]\n"
                "  - Entity: 30\n"
                "    TagComponent:\n"
                "      Tag: WarningsP003P004P005\n"
                "    TransformComponent:\n"
                "      Translation: [4, 0, 0]\n"
                "      Rotation: [1, 0, 0, 0]\n"
                "      Scale: [1, 1, 1]\n"
                "    MeshInstance3D:\n"
                "      AssetPath: meshes/Degen.kite\n"
                "    RigidBody3D:\n"
                "      MotionType: Static\n"
                "    CollisionShape3D:\n"
                "      ShapeType: Mesh\n"
                "      PhysicsMaterialPath: materials/DoesNotExist.kiteasset\n"
                "    HingeJoint3D:\n"
                "      ConnectedEntityUUID: 99999\n");

            const AssetLintReport report = AssetLinter::LintProject(lintRoot / "Game.kiteproj");
            auto hasCode = [&](const char* code) {
                for (const auto& diag : report.Diagnostics) {
                    if (diag.Code == code) return true;
                }
                return false;
            };
            SM_CHECK(!report.Passed() && report.ErrorCount >= 2, "P001 + P002 must fail LintProject");
            SM_CHECK(hasCode("P001"), "LintReport must include P001 (dynamic MeshShape)");
            SM_CHECK(hasCode("P002"), "LintReport must include P002 (zero extent / mass)");
            SM_CHECK(hasCode("P003"), "LintReport must include P003 (missing PhysicsMaterial asset)");
            SM_CHECK(hasCode("P004"), "LintReport must include P004 (dangling joint target)");
            SM_CHECK(hasCode("P005"), "LintReport must include P005 (degenerate triangles in Mesh)");
        }

        cleanup();
        std::cout << "[PASS] TestKTDCCookDerivedCacheKTPKAndAssetLintP001ToP005" << std::endl;
    }

    void TestMaterialCombineModesAutoMassAndTerrainSplat() {
        using namespace Kite;
        std::cout << "[RUN] TestMaterialCombineModesAutoMassAndTerrainSplat..." << std::endl;

        // 1. PhysicsCombineMode formula & precedence verification (Max > Multiply > Min > Average)
        SM_CHECK(std::abs(PhysicsMaterial::CombineValues(0.2f, 0.8f, PhysicsCombineMode::Average, PhysicsCombineMode::Average) - 0.5f) < 1e-5f,
                 "Average combine failed");
        SM_CHECK(std::abs(PhysicsMaterial::CombineValues(0.2f, 0.8f, PhysicsCombineMode::Average, PhysicsCombineMode::Min) - 0.2f) < 1e-5f,
                 "Min overrides Average");
        SM_CHECK(std::abs(PhysicsMaterial::CombineValues(0.2f, 0.8f, PhysicsCombineMode::Min, PhysicsCombineMode::Max) - 0.8f) < 1e-5f,
                 "Max overrides Min");
        SM_CHECK(std::abs(PhysicsMaterial::CombineValues(0.5f, 0.8f, PhysicsCombineMode::Multiply, PhysicsCombineMode::Min) - 0.4f) < 1e-5f,
                 "Multiply overrides Min");

        // 2. Live bounce height test under RestitutionCombine Max vs Min + AutoMassFromDensity
        {
            PhysicsScene physics;
            Scene scene;

            Entity deadFloor = scene.CreateEntity("ZeroRestitutionFloor");
            deadFloor.GetComponent<TransformComponent>().Translation = { 0.0f, -0.5f, 0.0f };
            auto& floorCol = deadFloor.AddComponent<CollisionShape3D>(CollisionShapeType::Box);
            floorCol.HalfExtent = glm::vec3(20.0f, 0.5f, 20.0f);
            floorCol.Restitution = 0.0f;
            floorCol.RestitutionCombine = PhysicsCombineMode::Average;
            deadFloor.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

            // Max-restitution bouncy ball (0.9 vs floor 0.0 under Max => 0.9)
            Entity bouncyMax = scene.CreateEntity("BouncyMaxBall");
            bouncyMax.GetComponent<TransformComponent>().Translation = { -2.0f, 3.0f, 0.0f };
            auto& maxCol = bouncyMax.AddComponent<CollisionShape3D>(CollisionShapeType::Sphere);
            maxCol.Radius = 0.5f;
            maxCol.Restitution = 0.9f;
            maxCol.RestitutionCombine = PhysicsCombineMode::Max;
            bouncyMax.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic).Mass = 1.0f;

            // Min-restitution damped ball (0.9 vs floor 0.0 under Min => 0.0)
            Entity bouncyMin = scene.CreateEntity("BouncyMinBall");
            bouncyMin.GetComponent<TransformComponent>().Translation = { 2.0f, 3.0f, 0.0f };
            auto& minCol = bouncyMin.AddComponent<CollisionShape3D>(CollisionShapeType::Sphere);
            minCol.Radius = 0.5f;
            minCol.Restitution = 0.9f;
            minCol.RestitutionCombine = PhysicsCombineMode::Min;
            bouncyMin.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic).Mass = 1.0f;

            // AutoMassFromDensity boxes (2000 kg/m^3 vs 1000 kg/m^3)
            Entity lightBox = scene.CreateEntity("LightDensityBox");
            lightBox.GetComponent<TransformComponent>().Translation = { 0.0f, 1.0f, 5.0f };
            auto& lightCol = lightBox.AddComponent<CollisionShape3D>(CollisionShapeType::Box);
            lightCol.HalfExtent = glm::vec3(0.5f);
            lightCol.Density = 1000.0f;
            auto& lightRb = lightBox.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic);
            lightRb.AutoMassFromDensity = true;

            Entity heavyBox = scene.CreateEntity("HeavyDensityBox");
            heavyBox.GetComponent<TransformComponent>().Translation = { 3.0f, 1.0f, 5.0f };
            auto& heavyCol = heavyBox.AddComponent<CollisionShape3D>(CollisionShapeType::Box);
            heavyCol.HalfExtent = glm::vec3(0.5f);
            heavyCol.Density = 2000.0f;
            auto& heavyRb = heavyBox.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic);
            heavyRb.AutoMassFromDensity = true;

            scene.OnRuntimeStart(&physics);

            {
                const JPH::BodyID ids[2] = {
                    JPH::BodyID(lightRb.RuntimeBodyID.Raw),
                    JPH::BodyID(heavyRb.RuntimeBodyID.Raw)
                };
                JPH::BodyLockMultiRead lock(physics.GetSystem().GetBodyLockInterface(), ids, 2);
                const JPH::Body* bLight = lock.GetBody(0);
                const JPH::Body* bHeavy = lock.GetBody(1);
                SM_CHECK(bLight && bHeavy, "Both AutoMass bodies must lock");
                const float invLight = bLight->GetMotionProperties()->GetInverseMass();
                const float invHeavy = bHeavy->GetMotionProperties()->GetInverseMass();
                SM_CHECK(invHeavy > 0.0f && std::abs((invLight / invHeavy) - 2.0f) < 0.05f,
                         "2x density box must yield 2x mass (half inverse mass)");
            }

            float maxPeakAfterBounce = 0.0f;
            float minPeakAfterBounce = 0.0f;
            bool maxBounced = false;
            bool minHitFloor = false;
            for (int tick = 0; tick < 120; ++tick) {
                scene.ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
                const float vyMax = physics.GetLinearVelocity(bouncyMax.GetComponent<RigidBody3D>().RuntimeBodyID).y;
                const float yMax = bouncyMax.GetComponent<TransformComponent>().Translation.y;
                const float vyMin = physics.GetLinearVelocity(bouncyMin.GetComponent<RigidBody3D>().RuntimeBodyID).y;
                const float yMin = bouncyMin.GetComponent<TransformComponent>().Translation.y;
                if (vyMax > 1.0f) maxBounced = true;
                if (maxBounced) maxPeakAfterBounce = std::max(maxPeakAfterBounce, yMax);
                if (yMin < 0.65f) minHitFloor = true;
                if (minHitFloor && std::abs(vyMin) > 0.01f) {
                    minPeakAfterBounce = std::max(minPeakAfterBounce, yMin);
                }
            }
            SM_CHECK(maxBounced && maxPeakAfterBounce > 1.5f,
                     "RestitutionCombine::Max must rebound strongly off floor");
            SM_CHECK(minHitFloor && minPeakAfterBounce < 0.85f,
                     "RestitutionCombine::Min (vs 0.0 floor) must absorb impact without high rebound");

            scene.OnRuntimeStop(&physics);
            scene.Clear();
        }

        // 3. TerrainCollider splatmap SurfaceTagId attribution
#ifdef KITE_PHYSICS_TEST_HAS_TERRAIN
        {
            auto& reg = SurfaceTagRegistry::Get();
            const u32 grassId = reg.Register("Grass");
            const u32 rockId = reg.Register("Rock");

            PhysicsScene physics;
            Terrain::TerrainData terrain(16, 16, 1.0f, 1.0f);
            terrain.GenerateFlat(0.0f);
            for (u32 z = 0; z < 16; ++z) {
                for (u32 x = 0; x < 16; ++x) {
                    const glm::vec4 w = (x < 8)
                        ? glm::vec4(1.0f, 0.0f, 0.0f, 0.0f)
                        : glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
                    terrain.SetSplatWeight(x, z, w);
                }
            }

            Terrain::TerrainColliderSettings ts;
            ts.LayerIndex = 2;
            ts.UseSplatmapMaterials = true;
            ts.SplatMaterials[0].SurfaceTag = "Grass";
            ts.SplatMaterials[3].SurfaceTag = "Rock";
            const BodyID tid = Terrain::TerrainCollider::CreateTerrainCollider(terrain, physics, ts);
            SM_CHECK(!tid.IsInvalid(), "TerrainCollider must create valid Jolt heightfield body");

            RayCastHit hGrass{}, hRock{};
            SM_CHECK(physics.CastRay(terrain.GridToWorld(3, 8) + glm::vec3(0.5f, 5.0f, 0.5f),
                                     glm::vec3(0, -1, 0), 15.0f, hGrass, (1u << 2)),
                     "Raycast on Grass zone must hit");
            SM_CHECK(physics.CastRay(terrain.GridToWorld(12, 8) + glm::vec3(0.5f, 5.0f, 0.5f),
                                     glm::vec3(0, -1, 0), 15.0f, hRock, (1u << 2)),
                     "Raycast on Rock zone must hit");
            SM_CHECK(hGrass.SurfaceTagId == grassId && hRock.SurfaceTagId == rockId && grassId != rockId,
                     "Terrain splatmap materials must emit distinct Grass vs Rock SurfaceTagIds");

            Terrain::TerrainCollider::DestroyTerrainCollider(tid, physics);
        }
#endif

        std::cout << "[PASS] TestMaterialCombineModesAutoMassAndTerrainSplat" << std::endl;
    }

    std::shared_ptr<Kite::Skeleton> BuildMinimalRagdollSkeleton() {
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
        const int rArm = add("RightArm", torso, glm::vec3(0.30f, 0.25f, 0.0f));
        (void)head;
        (void)lArm;
        (void)rArm;
        skel->ComputeInverseBindMatrices();
        skel->RebuildDerivedData();
        return skel;
    }

    void TestRagdollModeTransitionsNoNaN() {
        using namespace Kite;
        std::cout << "[RUN] TestRagdollModeTransitionsNoNaN..." << std::endl;

        PhysicsScene physics;
        Scene scene;

        Entity ground = scene.CreateEntity("Ground");
        ground.GetComponent<TransformComponent>().Translation = { 0.0f, -0.5f, 0.0f };
        ground.AddComponent<CollisionShape3D>(CollisionShapeType::Box).HalfExtent = glm::vec3(20.0f, 0.5f, 20.0f);
        ground.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

        auto skel = BuildMinimalRagdollSkeleton();
        auto sm = std::make_shared<AnimationStateMachine>();
        auto clip = std::make_shared<AnimationClip>("Idle", 1.0f);
        AnimationState st;
        st.Name = "Idle";
        st.Clip = clip;
        st.Loop = true;
        sm->AddState(st);
        sm->SetEntryState("Idle");
        auto animator = std::make_shared<Animator>(skel);
        animator->SetStateMachine(sm);

        Entity hero = scene.CreateEntity("RagdollActor");
        auto& ac = hero.AddComponent<AnimatorComponent>(animator);
        ac.Playing = true;
        auto& ccc = hero.AddComponent<CharacterControllerComponent>();
        auto& rag = hero.AddComponent<RagdollComponent>();
        rag.Mode = RagdollMode::KinematicHitboxes;
        rag.AutoGenerateFromSkeleton = true;
        rag.DisableCharacterControllerInFullRagdoll = true;

        scene.OnRuntimeStart(&physics);
        SM_CHECK(rag.RuntimeRagdoll != nullptr && rag.RuntimeRagdoll->IsInSimulation(),
                 "Ragdoll must attach cleanly on OnRuntimeStart");

        const float dt = 1.0f / 60.0f;
        const RagdollMode sequence[] = {
            RagdollMode::KinematicHitboxes,
            RagdollMode::ActiveRagdoll,
            RagdollMode::FullRagdoll,
            RagdollMode::KinematicHitboxes,
            RagdollMode::Disabled
        };

        for (RagdollMode mode : sequence) {
            rag.Mode = mode;
            for (int step = 0; step < 15; ++step) {
                scene.StepSimulation(Timestep(dt), &physics);
            }
            SM_CHECK(AllMatricesFinite(ac.AnimatorInstance->GetGlobalMatrices()),
                     "Animator GlobalMatrices must remain finite across Ragdoll mode transitions");
            SM_CHECK(AllMatricesFinite(ac.AnimatorInstance->GetSkinningMatrices()),
                     "Animator SkinningMatrices must remain finite across Ragdoll mode transitions");
            if (mode == RagdollMode::FullRagdoll) {
                SM_CHECK(ccc.RuntimeController && !ccc.RuntimeController->IsEnabledInSimulation(),
                         "CharacterController must suppress during FullRagdoll");
                SM_CHECK(AllMatricesFinite(rag.CachedWorldBoneMatrices),
                         "CachedWorldBoneMatrices must stay finite in FullRagdoll");
            }
            if (mode == RagdollMode::KinematicHitboxes) {
                SM_CHECK(ccc.RuntimeController && ccc.RuntimeController->IsEnabledInSimulation(),
                         "CharacterController must re-enable when leaving FullRagdoll");
            }
        }

        scene.OnRuntimeStop(&physics);
        scene.Clear();
        std::cout << "[PASS] TestRagdollModeTransitionsNoNaN" << std::endl;
    }

} // namespace

int main() {
    Kite::JobSystem::Init(2);
    Kite::PhysicsEngine::Init();

    TestCapsulesHullsMeshAndCompounds();
    TestKTDCCookDerivedCacheKTPKAndAssetLintP001ToP005();
    TestMaterialCombineModesAutoMassAndTerrainSplat();
    TestRagdollModeTransitionsNoNaN();

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();

    if (g_Failures != 0) {
        std::cerr << "Test_PhysicsShapesAndMaterials FAILED with " << g_Failures << " error(s)." << std::endl;
        return 1;
    }
    std::cout << "ALL PhysicsShapesAndMaterialsTests PASSED." << std::endl;
    return 0;
}
