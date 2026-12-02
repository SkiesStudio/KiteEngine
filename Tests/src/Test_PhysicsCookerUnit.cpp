#include <Kite/PhysicsShapeCooker.hpp>
#include <Kite/PhysicsShapeSerializer.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/CookManifest.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Package.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/Log.hpp>

#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {
    int g_Failures = 0;

#define COOK_CHECK(cond, msg)                                                                                          \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::cerr << "[FAIL] Line " << __LINE__ << ": " << (msg) << " (" << #cond << ")" << std::endl;             \
            ++g_Failures;                                                                                              \
        }                                                                                                              \
    } while (false)

    Kite::KiteMeshSource MakeBowlMeshSource() {
        Kite::KiteMeshSource src;
        src.Name = "CookedBowlFloor";
        src.Vertices = {
            { -6.0f, 0.0f, -6.0f },
            {  6.0f, 0.0f, -6.0f },
            {  6.0f, 0.0f,  6.0f },
            { -6.0f, 0.0f,  6.0f },
            {  0.0f, -0.35f, 0.0f },
        };
        src.Indices = {
            0, 4, 1,
            1, 4, 2,
            2, 4, 3,
            3, 4, 0,
        };
        return src;
    }

    Kite::KiteMeshSource MakeWedgeHullSource() {
        Kite::KiteMeshSource src;
        src.Name = "CookedWedgeHull";
        src.Vertices = {
            { -0.6f, -0.4f, -0.5f },
            {  0.6f, -0.4f, -0.5f },
            {  0.6f, -0.4f,  0.5f },
            { -0.6f, -0.4f,  0.5f },
            { -0.3f,  0.6f, -0.25f },
            {  0.3f,  0.6f,  0.25f },
        };
        src.Indices = {
            0, 2, 1,
            0, 3, 2,
            0, 1, 4,
            1, 5, 4,
            2, 5, 1,
            3, 4, 5,
            3, 5, 2,
            0, 4, 3,
        };
        return src;
    }

    std::filesystem::path CreateTempDir(const char* prefix) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        std::filesystem::path dir =
            std::filesystem::temp_directory_path() / (std::string(prefix) + "_" + std::to_string(stamp));
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        return dir;
    }

    void TestProductKeyAndDeterministicKTDCPhys() {
        using namespace Kite;

        const KiteMeshSource bowl = MakeBowlMeshSource();
        const KiteMeshSource hull = MakeWedgeHullSource();
        const SHA256Digest meshHash = SHA256Hasher::ComputeString("mesh-src-hash");
        const SHA256Digest profileHash = SHA256Hasher::ComputeString("profile-shipping");

        PhysicsShapeCookRequest reqMeshA;
        reqMeshA.Kind = PhysicsShapeKind::Mesh;
        reqMeshA.Scale = { 1.0f, 1.0f, 1.0f };

        PhysicsShapeCookRequest reqMeshB = reqMeshA;
        reqMeshB.Scale = { 2.0f, 1.0f, 1.0f };

        PhysicsShapeCookRequest reqHullA;
        reqHullA.Kind = PhysicsShapeKind::ConvexHull;
        reqHullA.HullTolerance = 1.0e-3f;
        reqHullA.MaxConvexRadius = 0.04f;
        reqHullA.CookMaterialIntoShape = true;
        reqHullA.Material.SurfaceTag = "Hardwood";
        reqHullA.Material.Friction = 0.65f;

        const SHA256Digest keyA1 = PhysicsShapeCooker::ComputePhysicsShapeProductKey(
            1001ULL, "assets/meshes/bowl.kite", meshHash, profileHash, reqMeshA);
        const SHA256Digest keyA2 = PhysicsShapeCooker::ComputePhysicsShapeProductKey(
            1001ULL, "assets/meshes/bowl.kite", meshHash, profileHash, reqMeshA);
        const SHA256Digest keyB = PhysicsShapeCooker::ComputePhysicsShapeProductKey(
            1001ULL, "assets/meshes/bowl.kite", meshHash, profileHash, reqMeshB);
        const SHA256Digest keyHull = PhysicsShapeCooker::ComputePhysicsShapeProductKey(
            1001ULL, "assets/meshes/bowl.kite", meshHash, profileHash, reqHullA);

        COOK_CHECK(keyA1 == keyA2 && !keyA1.IsZero(), "ProductKey must be deterministic and non-zero");
        COOK_CHECK(keyA1 != keyB, "Changing Scale must produce a distinct ProductKey");
        COOK_CHECK(keyA1 != keyHull, "Changing ShapeKind must produce a distinct ProductKey");

        const PhysicsShapeCookResult cook1 = PhysicsShapeCooker::CookShapeBinary(bowl, keyA1, reqMeshA);
        const PhysicsShapeCookResult cook2 = PhysicsShapeCooker::CookShapeBinary(bowl, keyA1, reqMeshA);
        COOK_CHECK(cook1.Success && cook2.Success, "Static Mesh cook must succeed");
        COOK_CHECK(cook1.CookedBytes == cook2.CookedBytes, "KTDC PHYS bytes must be byte-for-byte deterministic");
        COOK_CHECK(cook1.TriangleOrVertexCount == 4u, "Static Mesh valid triangle count must equal 4");

        SectionedBinaryReader reader;
        std::string err;
        COOK_CHECK(reader.Parse(cook1.CookedBytes, kPhysicsCookedDomain, &err), "SectionedBinaryReader Parse PHYS failed");
        COOK_CHECK(reader.ValidateMandatorySections(&err), "ValidateMandatorySections failed");
        COOK_CHECK(reader.ProductKey() == keyA1, "KTDC ProductKey mismatch");

        std::span<const uint8_t> metaSpan;
        COOK_CHECK(reader.ReadSection(kPhysicsMetaSection, kPhysicsCookedMetaSchemaVersion, metaSpan) ==
                       SectionedBinaryReader::SectionReadStatus::Ok,
                   "META section read failed");
        COOK_CHECK(metaSpan.size() == sizeof(CookedPhysicsShapeMetaV1), "META section byte size mismatch");
        CookedPhysicsShapeMetaV1 meta{};
        std::memcpy(&meta, metaSpan.data(), sizeof(meta));
        COOK_CHECK(meta.MagicVersion == 1u, "META MagicVersion must equal 1");
        COOK_CHECK(meta.JoltVersion == PhysicsShapeSerializer::GetExpectedJoltVersion(), "META JoltVersion mismatch");
        COOK_CHECK(meta.JoltFeatures == PhysicsShapeSerializer::GetExpectedJoltFeatures(), "META JoltFeatures mismatch");
        COOK_CHECK(meta.ShapeKind == static_cast<uint32_t>(PhysicsShapeKind::Mesh), "META ShapeKind mismatch");

        const PhysicsShapeCookResult hull1 = PhysicsShapeCooker::CookShapeBinary(hull, keyHull, reqHullA);
        const PhysicsShapeCookResult hull2 = PhysicsShapeCooker::CookShapeBinary(hull, keyHull, reqHullA);
        COOK_CHECK(hull1.Success && hull2.Success, "ConvexHull cook must succeed");
        COOK_CHECK(hull1.CookedBytes == hull2.CookedBytes, "ConvexHull KTDC PHYS must be deterministic");
        COOK_CHECK(hull1.MaterialSlotCount == 1u, "CookMaterialIntoShape should populate 1 material slot");

        std::cout << "[PASS] TestProductKeyAndDeterministicKTDCPhys" << std::endl;
    }

    void TestRuntimeRestoreStrictPackageAndEditorFallback() {
        using namespace Kite;

        const std::filesystem::path prevAssetDir = FileSystem::GetAssetDirectory();
        const bool prevStrict = FileSystem::IsStrictPackageMode();
        const std::filesystem::path tempDir = CreateTempDir("kite_phys_cooker_test");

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
        const KiteMeshSource hull = MakeWedgeHullSource();

        const SHA256Digest keyMesh = SHA256Hasher::ComputeString("cooked-bowl-key");
        const SHA256Digest keyHull = SHA256Hasher::ComputeString("cooked-hull-key");

        PhysicsShapeCookRequest reqMesh;
        reqMesh.Kind = PhysicsShapeKind::Mesh;
        PhysicsShapeCookRequest reqHull;
        reqHull.Kind = PhysicsShapeKind::ConvexHull;

        const std::filesystem::path meshPhysDisk = tempDir / "cooked" / "bowl.kitephys";
        const std::filesystem::path hullPhysDisk = tempDir / "cooked" / "wedge.kitephys";

        PhysicsShapeCookResult meshRes, hullRes;
        std::string err;
        COOK_CHECK(PhysicsShapeCooker::CookShapeToFile(bowl, meshPhysDisk, keyMesh, reqMesh, &err, &meshRes),
                   "CookShapeToFile for Mesh failed: " + err);
        COOK_CHECK(PhysicsShapeCooker::CookShapeToFile(hull, hullPhysDisk, keyHull, reqHull, &err, &hullRes),
                   "CookShapeToFile for ConvexHull failed: " + err);

        // 1. Scene Entity loads cooked .kitephys via CollisionShape3D::CookedShapePath WITHOUT MeshInstance3D
        {
            PhysicsScene physics;
            auto scene = std::make_shared<Scene>();

            Entity floor = scene->CreateEntity("CookedStaticBowl");
            floor.AddComponent<TransformComponent>();
            auto& floorCol = floor.AddComponent<CollisionShape3D>(CollisionShapeType::Mesh);
            floorCol.CookedShapePath = "cooked/bowl.kitephys";
            floorCol.SurfaceTag = "CookedGranite";
            floor.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Static);

            Entity wedge = scene->CreateEntity("CookedDynamicWedge");
            wedge.AddComponent<TransformComponent>().Translation = { 0.0f, 3.0f, 0.0f };
            auto& wedgeCol = wedge.AddComponent<CollisionShape3D>(CollisionShapeType::ConvexHull);
            wedgeCol.CookedShapePath = "cooked/wedge.kitephys";
            wedgeCol.SurfaceTag = "CookedOak";
            wedge.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic);

            scene->OnRuntimeStart(&physics);
            COOK_CHECK(!floor.GetComponent<RigidBody3D>().RuntimeBodyID.IsInvalid(),
                       "Static Mesh entity with CookedShapePath must build without MeshInstance3D");
            COOK_CHECK(!wedge.GetComponent<RigidBody3D>().RuntimeBodyID.IsInvalid(),
                       "Dynamic ConvexHull entity with CookedShapePath must build without MeshInstance3D");

            RayCastHit hit{};
            COOK_CHECK(physics.CastRay({ 1.5f, 2.0f, 1.5f }, { 0.0f, -1.0f, 0.0f }, 5.0f, hit),
                       "Raycast must hit cooked Static Mesh");
            COOK_CHECK(hit.SurfaceTagId == SurfaceTagRegistry::Get().Find("CookedGranite"),
                       "Cooked Static Mesh must carry runtime SurfaceTagId override");

            for (int i = 0; i < 120; ++i) {
                scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
            }
            const float wedgeY = wedge.GetComponent<TransformComponent>().Translation.y;
            COOK_CHECK(wedgeY > -0.2f && wedgeY < 1.2f,
                       "Dynamic cooked ConvexHull wedge must stop against cooked Static Mesh floor");

            scene->OnRuntimeStop(&physics);
            scene->Clear();
        }

        // 2. Build a corrupted-CRC blob AND a version-mismatched KTDC PHYS blob
        std::vector<uint8_t> corruptBytes = meshRes.CookedBytes;
        COOK_CHECK(corruptBytes.size() > 128, "Unexpectedly tiny cooked blob");
        corruptBytes[corruptBytes.size() - 10] ^= 0xFFu;

        std::vector<uint8_t> wrongVerBytes;
        {
            SectionedBinaryReader r;
            COOK_CHECK(r.Parse(meshRes.CookedBytes, kPhysicsCookedDomain), "Parse valid cooked bytes");
            std::span<const uint8_t> metaSpan, shapeSpan;
            r.ReadSection(kPhysicsMetaSection, kPhysicsCookedMetaSchemaVersion, metaSpan);
            r.ReadSection(kPhysicsShapeSection, kPhysicsCookedShapeSchemaVersion, shapeSpan);

            CookedPhysicsShapeMetaV1 badMeta{};
            std::memcpy(&badMeta, metaSpan.data(), sizeof(badMeta));
            badMeta.JoltVersion ^= 0x00010000u; // simulate older/newer Jolt ABI version

            SectionedBinaryWriter::SectionInput mSec;
            std::memcpy(mSec.FourCC, kPhysicsMetaSection, 4);
            mSec.SchemaVersion = kPhysicsCookedMetaSchemaVersion;
            mSec.Flags = KTDC_SECTION_MANDATORY;
            mSec.Data.resize(sizeof(badMeta));
            std::memcpy(mSec.Data.data(), &badMeta, sizeof(badMeta));

            SectionedBinaryWriter::SectionInput sSec;
            std::memcpy(sSec.FourCC, kPhysicsShapeSection, 4);
            sSec.SchemaVersion = kPhysicsCookedShapeSchemaVersion;
            sSec.Flags = KTDC_SECTION_MANDATORY;
            sSec.Data.assign(shapeSpan.begin(), shapeSpan.end());

            COOK_CHECK(SectionedBinaryWriter::Serialize(
                           kPhysicsCookedDomain, keyMesh, { mSec, sSec }, wrongVerBytes),
                       "Resign version-mismatch KTDC blob");
        }

        const std::filesystem::path badCrcPath = tempDir / "cooked" / "corrupt.kitephys";
        const std::filesystem::path badVerPath = tempDir / "cooked" / "wrongver.kitephys";
        {
            std::ofstream f(badCrcPath, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char*>(corruptBytes.data()), static_cast<std::streamsize>(corruptBytes.size()));
        }
        {
            std::ofstream f(badVerPath, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char*>(wrongVerBytes.data()), static_cast<std::streamsize>(wrongVerBytes.size()));
        }

        // 3. Editor / Dev (non-strict): direct RestoreCookedShape fails gracefully, BodyDesc WITH raw mesh falls back cleanly
        {
            PhysicsScene physics;
            std::string diag;
            COOK_CHECK(physics.RestoreCookedShape("cooked/corrupt.kitephys", nullptr, &diag) == nullptr,
                       "Corrupt cooked blob must return null in RestoreCookedShape");
            COOK_CHECK(physics.RestoreCookedShape("cooked/wrongver.kitephys", nullptr, &diag) == nullptr,
                       "Version-mismatched cooked blob must return null in RestoreCookedShape");

            BodyDesc fallbackDesc;
            fallbackDesc.IsDynamic = false;
            fallbackDesc.Shape.Kind = PhysicsShapeKind::Mesh;
            fallbackDesc.Shape.CookedShapePath = "cooked/wrongver.kitephys";
            fallbackDesc.MeshVertices = bowl.Vertices;
            fallbackDesc.MeshIndices = bowl.Indices;
            const PhysicsBodyHandle fbHandle = physics.CreateBody(fallbackDesc);
            COOK_CHECK(!fbHandle.IsInvalid() && physics.IsBodyAlive(fbHandle),
                       "Editor/Dev CreateBody must fall back to MeshVertices/Indices when cooked blob fails");
        }

        // 4. Strict Packaged Mode with real KTPK v2 Data.kitepak:
        //    - Valid .kitephys inside package succeeds with zero disk fallback
        //    - Missing/corrupt/version-mismatched .kitephys inside package fails safely (NO raw rebuild)
        {
            const std::filesystem::path pkgPath = tempDir / "Data.kitepak";
            PackageWriter pw;
            COOK_CHECK(pw.Begin(pkgPath), "PackageWriter::Begin failed");
            COOK_CHECK(pw.AddData("cooked/bowl.kitephys", meshRes.CookedBytes.data(), meshRes.CookedBytes.size()),
                       "AddData valid bowl.kitephys failed");
            COOK_CHECK(pw.AddData("cooked/corrupt.kitephys", corruptBytes.data(), corruptBytes.size()),
                       "AddData corrupt.kitephys failed");
            COOK_CHECK(pw.AddData("cooked/wrongver.kitephys", wrongVerBytes.data(), wrongVerBytes.size()),
                       "AddData wrongver.kitephys failed");
            COOK_CHECK(pw.Finish(), "PackageWriter::Finish failed: " + pw.GetLastError());

            FileSystem::SetAssetDirectory(tempDir / "nonexistent_loose_assets");
            COOK_CHECK(FileSystem::MountPackage(pkgPath), "MountPackage failed");
            FileSystem::SetStrictPackageMode(true);

            PhysicsScene physics;
            std::string diag;
            COOK_CHECK(physics.RestoreCookedShape("cooked/bowl.kitephys", nullptr, &diag) != nullptr,
                       "Strict packaged mode must restore valid cooked .kitephys directly from KTPK");

            BodyDesc validPackedDesc;
            validPackedDesc.IsDynamic = false;
            validPackedDesc.Shape.Kind = PhysicsShapeKind::Mesh;
            validPackedDesc.Shape.CookedShapePath = "cooked/bowl.kitephys";
            const PhysicsBodyHandle packedHandle = physics.CreateBody(validPackedDesc);
            COOK_CHECK(!packedHandle.IsInvalid() && physics.IsBodyAlive(packedHandle),
                       "Strict packaged mode CreateBody must load cooked .kitephys from KTPK");

            // Strict mode MUST NOT fall back even if fallback vertices are supplied!
            for (const char* badVfs : { "cooked/corrupt.kitephys", "cooked/wrongver.kitephys", "cooked/missing.kitephys" }) {
                BodyDesc badDesc;
                badDesc.IsDynamic = false;
                badDesc.Shape.Kind = PhysicsShapeKind::Mesh;
                badDesc.Shape.CookedShapePath = badVfs;
                badDesc.MeshVertices = bowl.Vertices;
                badDesc.MeshIndices = bowl.Indices;
                COOK_CHECK(physics.CreateBody(badDesc).IsInvalid(),
                           std::string("Strict packaged mode must fail safely without fallback for ") + badVfs);
            }
        }

        cleanup();
        std::cout << "[PASS] TestRuntimeRestoreStrictPackageAndEditorFallback" << std::endl;
    }

    void TestProjectCookerDerivedCacheManifestAndStrictRuntimeRestore() {
        using namespace Kite;

        const std::filesystem::path prevAssets = FileSystem::GetAssetDirectory();
        const bool prevStrict = FileSystem::IsStrictPackageMode();
        const std::filesystem::path tempDir = CreateTempDir("kite_m27_d31_e2e");
        const std::filesystem::path root = tempDir / "Proj";
        const std::filesystem::path assets = root / "assets";
        const std::filesystem::path outDir = tempDir / "Export";
        const std::filesystem::path cacheDir = tempDir / "DerivedCache";

        auto cleanup = [&]() {
            FileSystem::SetStrictPackageMode(prevStrict);
            FileSystem::UnmountPackage();
            FileSystem::SetAssetDirectory(prevAssets);
            std::error_code ec;
            std::filesystem::remove_all(tempDir, ec);
        };

        std::filesystem::create_directories(assets / "scenes");
        std::filesystem::create_directories(assets / "meshes");
        std::filesystem::create_directories(assets / "materials");
        std::filesystem::create_directories(root / "Scripts");

        const std::filesystem::path projPath = root / "Arena.kiteproj";
        FileSystem::WriteTextFile(projPath,
            "Project:\n"
            "  SchemaVersion: 2\n"
            "  Name: PhysicsCookE2E\n"
            "  StartScene: scenes/Arena.kitescene\n"
            "  AssetDirectory: assets\n");

        const KiteMeshSource bowl = MakeBowlMeshSource();
        const KiteMeshSource wedge = MakeWedgeHullSource();
        COOK_CHECK(AssetSerializer::SaveToKiteText(assets / "meshes" / "ArenaFloor.kite", bowl),
                   "Save ArenaFloor.kite");
        COOK_CHECK(AssetSerializer::SaveToKiteText(assets / "meshes" / "DynamicCrate.kite", wedge),
                   "Save DynamicCrate.kite");
        COOK_CHECK(AssetSerializer::SaveToKiteText(assets / "meshes" / "EditorGizmo.kite", wedge),
                   "Save EditorGizmo.kite");

        KitePhysicsMaterialAsset stoneMat;
        stoneMat.Name = "Stone";
        stoneMat.Friction = 0.85f;
        stoneMat.Restitution = 0.1f;
        stoneMat.Density = 2400.0f;
        stoneMat.SurfaceTag = "StoneSurface";
        COOK_CHECK(AssetSerializer::SavePhysicsMaterial(assets / "materials" / "Stone.kiteasset", stoneMat),
                   "Save Stone PhysicsMaterial");

        KitePhysicsMaterialAsset edMat;
        edMat.Name = "EditorGizmoMat";
        edMat.SurfaceTag = "EditorOnlySurface";
        COOK_CHECK(AssetSerializer::SavePhysicsMaterial(assets / "materials" / "EditorOnlyMat.kiteasset", edMat),
                   "Save EditorOnly PhysicsMaterial");

        FileSystem::WriteTextFile(assets / "scenes" / "Arena.kitescene",
            "# KiteFileIdentity: 1 7001\n"
            "Scene: Arena\n"
            "Entities:\n"
            "  - Entity: 101\n"
            "    TagComponent:\n"
            "      Tag: Floor\n"
            "    TransformComponent:\n"
            "      Translation: [0, 0, 0]\n"
            "      Rotation: [1, 0, 0, 0]\n"
            "      Scale: [1, 1, 1]\n"
            "    MeshInstance3D:\n"
            "      AssetPath: meshes/ArenaFloor.kite\n"
            "    RigidBody3D:\n"
            "      MotionType: Static\n"
            "    CollisionShape3D:\n"
            "      ShapeType: Mesh\n"
            "      PhysicsMaterialPath: materials/Stone.kiteasset\n"
            "  - Entity: 102\n"
            "    TagComponent:\n"
            "      Tag: Crate\n"
            "    TransformComponent:\n"
            "      Translation: [0, 2.5, 0]\n"
            "      Rotation: [1, 0, 0, 0]\n"
            "      Scale: [1, 1, 1]\n"
            "    MeshInstance3D:\n"
            "      AssetPath: meshes/DynamicCrate.kite\n"
            "    RigidBody3D:\n"
            "      MotionType: Dynamic\n"
            "      AutoMassFromDensity: true\n"
            "    CollisionShape3D:\n"
            "      ShapeType: ConvexHull\n"
            "  - Entity: 103\n"
            "    TagComponent:\n"
            "      Tag: EditorCollider\n"
            "    EntityStateComponent:\n"
            "      EditorOnly: true\n"
            "    TransformComponent:\n"
            "      Translation: [20, 0, 0]\n"
            "      Rotation: [1, 0, 0, 0]\n"
            "      Scale: [1, 1, 1]\n"
            "    MeshInstance3D:\n"
            "      AssetPath: meshes/EditorGizmo.kite\n"
            "    RigidBody3D:\n"
            "      MotionType: Static\n"
            "    CollisionShape3D:\n"
            "      ShapeType: Mesh\n"
            "      PhysicsMaterialPath: materials/EditorOnlyMat.kiteasset\n");

        CookSettings settings;
        settings.ProjectPath = projPath;
        settings.AssetDirectory = assets;
        settings.OutputDirectory = outDir;
        settings.Profile = CookProfile::Shipping;
        settings.CopyExecutables = false;
        settings.IncludeShaders = false;
        settings.PrewarmShaders = false;
        settings.CookTextures = false;
        settings.CookPhysicsShapes = true;
        settings.BakeMeshesToBinary = true;
        settings.EnableDerivedCache = true;
        settings.DerivedCacheDirectory = cacheDir;
        settings.RunAssetLintPreflight = true;

        // 1. Cold cook -> compiles physics shapes into DerivedCacheStore and Data.kitepak
        const CookResult r1 = ProjectCooker::CookProject(settings);
        COOK_CHECK(r1.Success, "Cold ProjectCooker with physics shapes failed: " + r1.ErrorMessage);
        COOK_CHECK(r1.PhysicsShapesCooked == 2,
                   "Expected 2 cooked physics shapes (Static Mesh + Dynamic ConvexHull, EditorOnly pruned)");
        COOK_CHECK(r1.DerivedCacheMisses >= 2 && r1.DerivedCacheHits == 0,
                   "Cold cook must miss DerivedCacheStore on first run");

        // 2. Warm incremental re-cook -> hits DerivedCacheStore with 0 misses
        const CookResult r2 = ProjectCooker::CookProject(settings);
        COOK_CHECK(r2.Success, "Warm incremental ProjectCooker failed: " + r2.ErrorMessage);
        COOK_CHECK(r2.PhysicsShapesCooked == 2, "Warm cook still packages 2 physics shapes into Data.kitepak");
        COOK_CHECK(r2.DerivedCacheHits >= 2 && r2.DerivedCacheMisses == 0,
                   "Warm incremental cook must hit DerivedCacheStore cleanly without re-cooking");

        // 3. Inspect KTPK v2 Data.kitepak + CookManifest
        Package pkg;
        COOK_CHECK(pkg.Open(r2.PackagePath), "Failed opening cooked Data.kitepak");
        COOK_CHECK(pkg.VerifyIntegrity(), "Cooked Data.kitepak integrity verification failed");
        COOK_CHECK(pkg.HasEntry(CookManifest::CanonicalPackagePath), "CookManifest present in Data.kitepak");
        COOK_CHECK(pkg.HasEntry("materials/Stone.kiteasset"), "Runtime Stone PhysicsMaterial packed");
        COOK_CHECK(!pkg.HasEntry("materials/EditorOnlyMat.kiteasset") &&
                   !pkg.HasEntry("meshes/EditorGizmo.kite") &&
                   !pkg.HasEntry("meshes/.cache/EditorGizmo.kitebin"),
                   "EditorOnly collider mesh & material pruned cleanly from Data.kitepak");

        CookManifest manifest;
        const std::string manifestTxt = pkg.ReadEntryAsText(CookManifest::CanonicalPackagePath);
        COOK_CHECK(CookManifest::Deserialize(manifestTxt, manifest), "Deserialize CookManifest failed");
        const auto* floorEntry = manifest.FindPhysicsShape("meshes/arenafloor.kite", "Mesh");
        const auto* crateEntry = manifest.FindPhysicsShape("meshes/dynamiccrate.kite", "ConvexHull");
        const auto* edEntry = manifest.FindPhysicsShape("meshes/editorgizmo.kite", "Mesh");
        COOK_CHECK(floorEntry != nullptr && crateEntry != nullptr && edEntry == nullptr,
                   "CookManifest maps Floor Mesh & Crate ConvexHull while excluding EditorOnly");
        if (floorEntry && crateEntry) {
            COOK_CHECK(pkg.HasEntry(floorEntry->DerivedPath) && pkg.HasEntry(crateEntry->DerivedPath),
                       "KTPK v2 Data.kitepak contains both cooked .kitephys blobs");
            COOK_CHECK(floorEntry->TriangleOrVertexCount == 4 && crateEntry->TriangleOrVertexCount == 6,
                       "CookManifest records accurate triangle/vertex counts");
        }
        pkg.Close();

        // 4. Delete loose assets directory so packaged runtime CANNOT touch raw disk .kite/.kitebin
        std::filesystem::remove_all(assets);
        FileSystem::SetAssetDirectory(assets);
        COOK_CHECK(FileSystem::MountPackage(r2.PackagePath), "Mount cooked Data.kitepak failed");
        FileSystem::SetStrictPackageMode(true);

        {
            PhysicsScene physics;
            Scene scene;
            SceneSerializer serializer(&scene, &physics);
            COOK_CHECK(serializer.Deserialize("scenes/Arena.kitescene"),
                       "Deserialize cooked Arena.kitescene from mounted Data.kitepak");

            // Also verify packaged runtime can create bodies even when MeshInstance3D.Source is null (zero BVH rebuild)
            Entity floorEnt = scene.GetEntityByUUID(UUID(101ull));
            Entity crateEnt = scene.GetEntityByUUID(UUID(102ull));
            COOK_CHECK(floorEnt && crateEnt && !scene.GetEntityByUUID(UUID(103ull)),
                       "Runtime entities present and EditorOnly entity 103 absent from cooked scene");
            if (floorEnt && floorEnt.HasComponent<MeshInstance3D>()) {
                floorEnt.GetComponent<MeshInstance3D>().Source.reset();
            }
            if (crateEnt && crateEnt.HasComponent<MeshInstance3D>()) {
                crateEnt.GetComponent<MeshInstance3D>().Source.reset();
            }

            scene.OnRuntimeStart(&physics);
            COOK_CHECK(physics.GetCookedShapeRestoreCount() >= 2,
                       "Packaged Runtime restored cooked .kitephys shapes from Data.kitepak without rebuilding BVH");

            const glm::vec3 startPos = crateEnt.GetComponent<TransformComponent>().Translation;
            for (int i = 0; i < 90; ++i) {
                scene.ExecuteFixedTick(Timestep(1.0f / 60.0f), &physics);
            }
            const glm::vec3 endPos = crateEnt.GetComponent<TransformComponent>().Translation;
            COOK_CHECK(endPos.y < startPos.y && endPos.y > -0.5f,
                       "Dynamic ConvexHull crate settles onto Static Mesh floor restored from .kitephys");

            scene.OnRuntimeStop(&physics);
        }

        cleanup();
        std::cout << "[PASS] TestProjectCookerDerivedCacheManifestAndStrictRuntimeRestore" << std::endl;
    }

} // namespace

int main() {
    Kite::Log::Init();
    Kite::JobSystem::Init(2);
    Kite::PhysicsEngine::Init();

    TestProductKeyAndDeterministicKTDCPhys();
    TestRuntimeRestoreStrictPackageAndEditorFallback();
    TestProjectCookerDerivedCacheManifestAndStrictRuntimeRestore();

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();

    if (g_Failures != 0) {
        std::cerr << "Test_PhysicsCookerUnit FAILED with " << g_Failures << " error(s)." << std::endl;
        return 1;
    }
    std::cout << "[PASS] PhysicsCookerUnitTests (100%)" << std::endl;
    return 0;
}
