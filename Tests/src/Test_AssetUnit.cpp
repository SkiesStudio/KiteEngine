// Keep test assertions active in Release as well as Debug.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <Kite/AssetManager.hpp>
#include <Kite/AssetMetadataSerializer.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/Material.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <iostream>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <cmath>

namespace {

    std::filesystem::path CreateTempDir(const std::string& name) {
        auto p = std::filesystem::temp_directory_path() / ("Kite_AssetUnit_" + name);
        std::error_code ec;
        std::filesystem::remove_all(p, ec);
        std::filesystem::create_directories(p, ec);
        return p;
    }

    void CleanupTempDir(const std::filesystem::path& p) {
        std::error_code ec;
        std::filesystem::remove_all(p, ec);
    }

    void TestHeadlessAssetManagerRegistry() {
        std::cout << "[RUN] TestHeadlessAssetManagerRegistry..." << std::endl;
        auto root = CreateTempDir("Registry");
        auto assetDir = root / "assets";
        std::filesystem::create_directories(assetDir);

        Kite::AssetManager::Init(assetDir);
        assert(Kite::AssetManager::GetAssetCount() == 0);

        // Write an identified native asset file
        auto matPath = assetDir / "Wood.kiteasset";
        uint64_t targetUUID = 0x123456789ABCDEF0ULL;
        std::string content = "# KiteFileIdentity: 1 " + std::to_string(targetUUID) + "\nMaterial {\n    name: \"Wood\"\n    roughness: 0.65\n}\n";
        bool writeOk = Kite::FileSystem::WriteTextFile(matPath, content);
        assert(writeOk);

        Kite::AssetManager::Sync();
        assert(Kite::AssetManager::GetAssetCount() == 1);
        assert(Kite::AssetManager::HasAsset(Kite::UUID(targetUUID)));
        assert(Kite::AssetManager::GetAssetUUID(matPath) == Kite::UUID(targetUUID));

        auto relPath = Kite::AssetManager::GetRelativeAssetPath(Kite::UUID(targetUUID));
        assert(!relPath.empty());

        auto meta = Kite::AssetManager::GetMetadata(Kite::UUID(targetUUID));
        assert(meta != nullptr);
        assert(meta->Handle == Kite::UUID(targetUUID));

        // Test referenced asset tracking & diagnostics
        Kite::AssetManager::TrackReferencedAsset(0x9999999ULL, "missing.kiteasset");
        assert(Kite::AssetManager::IsAssetReferenced(0x9999999ULL));
        Kite::AssetManager::ReportDiagnostic(Kite::AssetDiagnostic::Level::Error, "Missing asset", "missing.kiteasset", 0x9999999ULL);
        assert(Kite::AssetManager::HasDiagnostics());
        assert(Kite::AssetManager::HasDiagnosticErrors());
        Kite::AssetManager::ClearDiagnostics();
        assert(!Kite::AssetManager::HasDiagnostics());

        Kite::AssetManager::Shutdown();
        CleanupTempDir(root);
        std::cout << "[PASS] TestHeadlessAssetManagerRegistry" << std::endl;
    }

    void TestAssetDocumentAndDSLCodec() {
        std::cout << "[RUN] TestAssetDocumentAndDSLCodec..." << std::endl;

        std::string dslSource =
            "Material {\n"
            "    name: \"BrushedMetal\"\n"
            "    albedoColor: \"#E0E0E0FF\"\n"
            "    roughness: 0.25\n"
            "    metallic: 0.95\n"
            "    bounds: [1.0, 2.0, 3.0]\n"
            "}\n";

        Kite::AssetDocument doc;
        std::string error;
        bool parseOk = Kite::AssetDSL::ParseSource(dslSource, doc, &error);
        assert(parseOk);
        assert(doc.IsValid());
        assert(doc.Root != nullptr);
        assert(doc.Root->Type == "Material");
        assert(doc.Root->GetString("name", "") == "BrushedMetal");
        assert(std::abs(doc.Root->GetFloat("roughness", 0.0f) - 0.25f) < 1e-4f);
        assert(std::abs(doc.Root->GetFloat("metallic", 0.0f) - 0.95f) < 1e-4f);

        auto bounds = doc.Root->GetVec3("bounds", glm::vec3(0.0f));
        assert(std::abs(bounds.x - 1.0f) < 1e-4f);
        assert(std::abs(bounds.y - 2.0f) < 1e-4f);
        assert(std::abs(bounds.z - 3.0f) < 1e-4f);

        std::cout << "[PASS] TestAssetDocumentAndDSLCodec" << std::endl;
    }

    void TestAssetSerializerCPUBoundary() {
        std::cout << "[RUN] TestAssetSerializerCPUBoundary..." << std::endl;
        auto root = CreateTempDir("MeshCPU");
        auto meshPath = root / "Cube.kite";
        auto binPath = root / ".cache" / "Cube.kitebin";

        Kite::KiteMeshSource src;
        src.Name = "TestCube";
        src.Vertices = {
            { -0.5f, -0.5f, 0.0f },
            {  0.5f, -0.5f, 0.0f },
            {  0.5f,  0.5f, 0.0f },
            { -0.5f,  0.5f, 0.0f }
        };
        src.Normals = {
            { 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, 1.0f }
        };
        src.UVs = {
            { 0.0f, 0.0f },
            { 1.0f, 0.0f },
            { 1.0f, 1.0f },
            { 0.0f, 1.0f }
        };
        src.Indices = { 0, 1, 2, 2, 3, 0 };
        src.BoundingSize = glm::vec3(1.0f, 1.0f, 0.0f);

        // Save to text
        bool saveTextOk = Kite::AssetSerializer::SaveToKiteText(meshPath, src);
        assert(saveTextOk);

        // Load from text
        Kite::KiteMeshSource loadedText;
        bool loadTextOk = Kite::AssetSerializer::LoadFromKiteText(meshPath, loadedText);
        assert(loadTextOk);
        assert(loadedText.Vertices.size() == 4);
        assert(loadedText.Indices.size() == 6);

        // Save to binary
        bool saveBinOk = Kite::AssetSerializer::SaveToKiteBinary(binPath, src);
        assert(saveBinOk);

        // Load from binary
        Kite::KiteMeshSource loadedBin;
        bool loadBinOk = Kite::AssetSerializer::LoadFromKiteBinary(binPath, loadedBin);
        assert(loadBinOk);
        assert(loadedBin.Vertices.size() == 4);
        assert(loadedBin.Indices.size() == 6);

        // LoadMesh pure CPU without GPU context
        auto loaded = Kite::AssetSerializer::LoadMesh(meshPath);
        assert(loaded.Success);
        assert(loaded.SourceData.Vertices.size() == 4);
        assert(loaded.SourceData.Indices.size() == 6);

        CleanupTempDir(root);
        std::cout << "[PASS] TestAssetSerializerCPUBoundary" << std::endl;
    }

    void TestDecoupledPhysicsMaterial() {
        std::cout << "[RUN] TestDecoupledPhysicsMaterial..." << std::endl;
        auto root = CreateTempDir("PhysMat");

        // Declarative .kiteasset format
        Kite::PhysicsMaterial mat;
        mat.Name = "Rubber";
        mat.Friction = 0.95f;
        mat.Restitution = 0.85f;
        mat.Density = 1100.0f;

        std::string serialized = Kite::PhysicsMaterial::Serialize(mat);
        assert(serialized.find("PhysicsMaterial {") != std::string::npos);

        Kite::PhysicsMaterial deserialized;
        bool desOk = Kite::PhysicsMaterial::Deserialize(serialized, deserialized);
        assert(desOk);
        assert(deserialized.Name == "Rubber");
        assert(std::abs(deserialized.Friction - 0.95f) < 1e-4f);
        assert(std::abs(deserialized.Restitution - 0.85f) < 1e-4f);
        assert(std::abs(deserialized.Density - 1100.0f) < 1e-4f);

        // File Save/Load roundtrip
        auto path = root / "Rubber.kiteasset";
        bool saveOk = Kite::PhysicsMaterial::Save(path, mat);
        assert(saveOk);

        Kite::PhysicsMaterial loaded;
        bool loadOk = Kite::PhysicsMaterial::Load(path, loaded);
        assert(loadOk);
        assert(std::abs(loaded.Friction - 0.95f) < 1e-4f);

        // Legacy format parsing
        std::string legacySource =
            "# Legacy PhysMat\n"
            "PhysicsMaterial:\n"
            "  Friction: 0.42\n"
            "  Restitution: 0.15\n"
            "  Density: 750.0\n";
        Kite::PhysicsMaterial legacyMat;
        bool legOk = Kite::PhysicsMaterial::Deserialize(legacySource, legacyMat);
        assert(legOk);
        assert(std::abs(legacyMat.Friction - 0.42f) < 1e-4f);
        assert(std::abs(legacyMat.Restitution - 0.15f) < 1e-4f);
        assert(std::abs(legacyMat.Density - 750.0f) < 1e-4f);

        CleanupTempDir(root);
        std::cout << "[PASS] TestDecoupledPhysicsMaterial" << std::endl;
    }

    void TestMaterialCacheDeduplicationAndReload() {
        std::cout << "[RUN] TestMaterialCacheDeduplicationAndReload..." << std::endl;
        auto root = CreateTempDir("MatCache");
        auto matPath = root / "TestMat.kiteasset";

        uint64_t targetUUID = 0xABCD0001ULL;
        std::string matContent =
            "# KiteFileIdentity: 1 " + std::to_string(targetUUID) + "\n"
            "Material {\n"
            "    name: \"TestMat\"\n"
            "    roughness: 0.75\n"
            "    metallic: 0.20\n"
            "}\n";
        Kite::FileSystem::WriteTextFile(matPath, matContent);

        // Initial fetch
        auto mat1 = Kite::MaterialCache::GetMaterial(matPath);
        assert(mat1 != nullptr);
        assert(mat1->GetHandle() == Kite::UUID(targetUUID));
        assert(std::abs(mat1->GetRoughness() - 0.75f) < 1e-3f);

        // Deduplication test
        auto mat2 = Kite::MaterialCache::GetMaterial(matPath);
        assert(mat1.get() == mat2.get());

        // By UUID lookup
        auto matUUID = Kite::MaterialCache::GetMaterial(Kite::UUID(targetUUID));
        assert(matUUID.get() == mat1.get());

        // In-place live reload
        std::string modifiedContent =
            "# KiteFileIdentity: 1 " + std::to_string(targetUUID) + "\n"
            "Material {\n"
            "    name: \"TestMat\"\n"
            "    roughness: 0.10\n"
            "    metallic: 0.90\n"
            "}\n";
        Kite::FileSystem::WriteTextFile(matPath, modifiedContent);

        Kite::MaterialCache::ReloadMaterial(matPath);

        // Pointer must remain identical, but properties are updated
        assert(mat1.get() == mat2.get());
        assert(std::abs(mat1->GetRoughness() - 0.10f) < 1e-3f);
        assert(std::abs(mat1->GetMetallic() - 0.90f) < 1e-3f);

        Kite::MaterialCache::ClearAll();
        CleanupTempDir(root);
        std::cout << "[PASS] TestMaterialCacheDeduplicationAndReload" << std::endl;
    }

    void TestCanonicalPhysicsMaterialDSL() {
        std::cout << "[RUN] TestCanonicalPhysicsMaterialDSL..." << std::endl;
        static_assert(static_cast<uint8_t>(Kite::PhysicsMaterialCombineMode::Average) ==
                      static_cast<uint8_t>(Kite::PhysicsCombineMode::Average));
        static_assert(static_cast<uint8_t>(Kite::PhysicsMaterialCombineMode::Min) ==
                      static_cast<uint8_t>(Kite::PhysicsCombineMode::Min));
        static_assert(static_cast<uint8_t>(Kite::PhysicsMaterialCombineMode::Max) ==
                      static_cast<uint8_t>(Kite::PhysicsCombineMode::Max));
        static_assert(static_cast<uint8_t>(Kite::PhysicsMaterialCombineMode::Multiply) ==
                      static_cast<uint8_t>(Kite::PhysicsCombineMode::Multiply));

        auto root = CreateTempDir("CanonicalPhysMatDSL");
        const auto dslPath = root / "GrateSurface.kiteasset";

        Kite::KitePhysicsMaterialAsset asset;
        asset.Name = "GrateSurface";
        asset.Friction = 0.72f;
        asset.Restitution = 0.35f;
        asset.Density = 2400.0f;
        asset.SurfaceTag = "Metal_Grate";
        asset.FrictionCombine = Kite::PhysicsMaterialCombineMode::Multiply;
        asset.RestitutionCombine = Kite::PhysicsMaterialCombineMode::Min;

        std::string saveErr;
        assert(Kite::AssetSerializer::SavePhysicsMaterial(dslPath, asset, &saveErr));
        assert(saveErr.empty());
        assert(Kite::AssetDSL::PeekAssetKindFromFile(dslPath) == Kite::AssetKind::PhysicsMaterial);

        Kite::KitePhysicsMaterialAsset loadedAsset;
        std::string loadErr;
        assert(Kite::AssetSerializer::LoadPhysicsMaterial(dslPath, loadedAsset, &loadErr));
        assert(loadErr.empty());
        assert(loadedAsset.Name == "GrateSurface");
        assert(std::abs(loadedAsset.Friction - 0.72f) < 1e-4f);
        assert(std::abs(loadedAsset.Restitution - 0.35f) < 1e-4f);
        assert(std::abs(loadedAsset.Density - 2400.0f) < 1e-2f);
        assert(loadedAsset.SurfaceTag == "Metal_Grate");
        assert(loadedAsset.FrictionCombine == Kite::PhysicsMaterialCombineMode::Multiply);
        assert(loadedAsset.RestitutionCombine == Kite::PhysicsMaterialCombineMode::Min);

        // Interoperability with Kite::PhysicsMaterial
        Kite::PhysicsMaterial physMat;
        assert(Kite::PhysicsMaterial::Load(dslPath, physMat));
        assert(physMat.SurfaceTag == "Metal_Grate");
        assert(physMat.FrictionCombine == Kite::PhysicsCombineMode::Multiply);
        assert(physMat.RestitutionCombine == Kite::PhysicsCombineMode::Min);

        // Reject unrelated DSL asset kinds cleanly
        Kite::KitePhysicsMaterialAsset wrongKind;
        std::string wrongErr;
        assert(!Kite::AssetSerializer::DeserializePhysicsMaterial(
            "Material {\n  name: \"NotPhys\"\n  roughness: 0.4\n}\n", wrongKind, &wrongErr));
        assert(!wrongErr.empty());

        CleanupTempDir(root);
        std::cout << "[PASS] TestCanonicalPhysicsMaterialDSL" << std::endl;
    }

}

int main() {
    std::cout << "=========================================" << std::endl;
    std::cout << "  Kite Asset Registry & Format Unit Tests " << std::endl;
    std::cout << "=========================================" << std::endl;

    TestHeadlessAssetManagerRegistry();
    TestAssetDocumentAndDSLCodec();
    TestAssetSerializerCPUBoundary();
    TestDecoupledPhysicsMaterial();
    TestMaterialCacheDeduplicationAndReload();
    TestCanonicalPhysicsMaterialDSL();

    std::cout << "=========================================" << std::endl;
    std::cout << "  ALL ASSET UNIT TESTS PASSED (100%)     " << std::endl;
    std::cout << "=========================================" << std::endl;
    return 0;
}
