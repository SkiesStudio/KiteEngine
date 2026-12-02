#include <Kite/Entity.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Plugin.hpp>
#include <KiteTerrain/TerrainComponent.hpp>
#include <KiteTerrain/TerrainData.hpp>
#include <KiteTerrain/TerrainMesh.hpp>
#include <KiteTerrain/TerrainCollider.hpp>
#include <KiteTerrain/TerrainSerializer.hpp>
#include <KiteTerrain/TerrainSplineCarver.hpp>
#include <KiteTerrain/TerrainPluginRuntime.hpp>
#include <KiteTerrainEditor/TerrainSculptor.hpp>
#include <KiteSpline/SplineComponent.hpp>

#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>

#define TEST_CHECK(cond, msg) \
    do { \
        if (!(cond)) { \
            std::cerr << "[FAIL] " << msg << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            return false; \
        } \
    } while (0)

namespace {

std::filesystem::path FindRepoRoot(const std::filesystem::path& start) {
    auto current = std::filesystem::absolute(start);
    while (!current.empty()) {
        if (std::filesystem::exists(current / "Plugins/Terrain/Terrain.kiteplugin")) {
            return current;
        }
        if (current == current.parent_path()) break;
        current = current.parent_path();
    }
    return start;
}

bool Test_PluginManifest(const std::filesystem::path& repoRoot) {
    std::filesystem::path manifestPath = repoRoot / "Plugins/Terrain/Terrain.kiteplugin";
    TEST_CHECK(std::filesystem::exists(manifestPath), "Terrain.kiteplugin manifest must exist");

    std::ifstream file(manifestPath);
    std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

    TEST_CHECK(content.find("\"id\": \"kite.terrain\"") != std::string::npos, "Manifest id must be kite.terrain");
    TEST_CHECK(content.find("\"TerrainRuntime\"") != std::string::npos, "Must declare TerrainRuntime module");
    TEST_CHECK(content.find("\"TerrainEditor\"") != std::string::npos, "Must declare TerrainEditor module");
    auto catalog = Kite::Plugin::Discover({{repoRoot / "Plugins"},{}});
    auto resolved = Kite::Plugin::Resolve(catalog,{"kite.terrain"},Kite::Plugin::ProductKind::Editor);
    TEST_CHECK(resolved.IsValid() && resolved.Plugins.size()==2, "Terrain resolves its real Spline plugin/module dependencies");

    std::cout << "[PASS] Test_PluginManifest\n";
    return true;
}

bool Test_TerrainDataMath() {
    Kite::Terrain::TerrainData data(64, 64, 2.0f, 2.0f);
    TEST_CHECK(data.GetResolutionX() == 64, "ResX must be 64");
    TEST_CHECK(data.GetResolutionZ() == 64, "ResZ must be 64");
    TEST_CHECK(std::abs(data.GetWidth() - 126.0f) < 1e-4f, "Width must be (64-1)*2 = 126m");
    TEST_CHECK(std::abs(data.GetLength() - 126.0f) < 1e-4f, "Length must be (64-1)*2 = 126m");

    data.GenerateFlat(10.0f);
    TEST_CHECK(std::abs(data.GetHeight(0, 0) - 10.0f) < 1e-4f, "Flat height must be 10.0");
    TEST_CHECK(std::abs(data.SampleHeight(30.0f, 30.0f) - 10.0f) < 1e-4f, "Sampled height must be 10.0");

    data.SetHeight(10, 10, 25.0f);
    TEST_CHECK(std::abs(data.GetHeight(10, 10) - 25.0f) < 1e-4f, "Height at (10,10) must be 25.0");

    glm::vec3 normal = data.CalculateGridNormal(10, 10);
    float len = glm::length(normal);
    TEST_CHECK(std::abs(len - 1.0f) < 1e-3f, "Normal must be normalized unit vector");

    data.AutoGenerateSplatmap();
    const auto& splat = data.GetSplatWeight(0, 0);
    float sumWeights = splat.r + splat.g + splat.b + splat.a;
    TEST_CHECK(std::abs(sumWeights - 1.0f) < 1e-3f, "Splat weights must sum to 1.0");

    std::cout << "[PASS] Test_TerrainDataMath\n";
    return true;
}

bool Test_TerrainChunking() {
    Kite::Terrain::TerrainData data(64, 64, 1.0f, 1.0f);
    data.GenerateHills(0.05f, 5.0f, 2);

    std::vector<Kite::Terrain::TerrainChunk> chunks;
    Kite::Terrain::TerrainMesh::InitializeChunks(data, chunks, 32);
    TEST_CHECK(chunks.size() == 4, "64x64 grid with chunk size 32 should produce 2x2 = 4 chunks");

    Kite::Terrain::TerrainMesh::BuildAllChunksParallel(data, chunks);
    for (const auto& chunk : chunks) {
        TEST_CHECK(!chunk.Vertices.empty(), "Chunk vertices must not be empty");
        TEST_CHECK(!chunk.Indices.empty(), "Chunk indices must not be empty");
        TEST_CHECK(chunk.Indices.size() % 3 == 0, "Chunk indices must be multiples of 3");
    }

    auto vao = Kite::Terrain::TerrainMesh::BuildCombinedVAO(data);
    TEST_CHECK(vao != nullptr, "Combined VAO must be generated");

    std::cout << "[PASS] Test_TerrainChunking\n";
    return true;
}

bool Test_TerrainPhysicsCollider() {
    Kite::Terrain::TerrainData data(32, 32, 1.0f, 1.0f);
    data.GenerateHills(0.05f, 4.0f, 2);

    Kite::PhysicsScene physicsScene;

    Kite::BodyID bodyID = Kite::Terrain::TerrainCollider::CreateTerrainCollider(data, physicsScene, 0.8f, 0.1f);
    TEST_CHECK(!bodyID.IsInvalid(), "Terrain collider body must be valid");
    TEST_CHECK(physicsScene.IsBodyValid(bodyID), "PhysicsScene must recognize body as valid");

    // Raycast test
    glm::vec3 rayOrigin(15.0f, 50.0f, 15.0f);
    glm::vec3 rayDir(0.0f, -1.0f, 0.0f);
    glm::vec3 hitPoint{ 0.0f };
    bool hit = Kite::Terrain::TerrainCollider::RaycastTerrain(rayOrigin, rayDir, data, hitPoint);
    TEST_CHECK(hit, "Raycast downward from above terrain should hit surface");
    TEST_CHECK(std::abs(hitPoint.x - 15.0f) < 1.0f && std::abs(hitPoint.z - 15.0f) < 1.0f, "Hit X/Z should match ray");

    // Update body
    Kite::BodyID updatedID = Kite::Terrain::TerrainCollider::UpdateTerrainCollider(bodyID, data, physicsScene, 0.8f, 0.1f);
    TEST_CHECK(!updatedID.IsInvalid(), "Updated body ID must be valid");

    Kite::Terrain::TerrainCollider::DestroyTerrainCollider(updatedID, physicsScene);
    TEST_CHECK(!physicsScene.IsBodyValid(updatedID), "Body must be destroyed in physics scene");

    std::cout << "[PASS] Test_TerrainPhysicsCollider\n";
    return true;
}

bool Test_TerrainSplatmapSurfaceMaterialsAndLayer() {
    auto& reg = Kite::SurfaceTagRegistry::Get();
    const Kite::u32 grassId = reg.Register("Grass");
    const Kite::u32 dirtId = reg.Register("Dirt");
    const Kite::u32 gravelId = reg.Register("Gravel");
    const Kite::u32 rockId = reg.Register("Rock");
    TEST_CHECK(grassId != 0 && rockId != 0 && dirtId != 0 && gravelId != 0, "Splat surface tags must be non-zero");
    TEST_CHECK(grassId != rockId && dirtId != gravelId, "Splat surface tags must be distinct");

    Kite::PhysicsScene physicsScene;

    // 1. Square HeightField terrain with 2 splatmap layers (x < 8: Grass, x >= 8: Rock) on Layer 2
    {
        Kite::Terrain::TerrainData terrain(16, 16, 1.0f, 1.0f);
        terrain.GenerateFlat(0.0f);
        for (Kite::u32 z = 0; z < 16; ++z) {
            for (Kite::u32 x = 0; x < 16; ++x) {
                const glm::vec4 w = (x < 8)
                    ? glm::vec4(1.0f, 0.0f, 0.0f, 0.0f)
                    : glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
                terrain.SetSplatWeight(x, z, w);
            }
        }

        Kite::Terrain::TerrainColliderSettings settings;
        settings.LayerIndex = 2;
        settings.SplatMaterials[0].SurfaceTag = "Grass";
        settings.SplatMaterials[0].Friction = 0.8f;
        settings.SplatMaterials[3].SurfaceTag = "Rock";
        settings.SplatMaterials[3].Friction = 0.4f;

        Kite::BodyID bodyID = Kite::Terrain::TerrainCollider::CreateTerrainCollider(terrain, physicsScene, settings);
        TEST_CHECK(!bodyID.IsInvalid(), "Square splatmap terrain collider must be valid");

        // Layer filtering check: layer 0 mask misses layer-2 terrain; layer 2 mask hits
        const glm::vec3 grassRayOrigin = terrain.GridToWorld(3, 7) + glm::vec3(0.5f, 10.0f, 0.5f);
        const glm::vec3 rockRayOrigin = terrain.GridToWorld(11, 7) + glm::vec3(0.5f, 10.0f, 0.5f);

        Kite::RayCastHit missedHit{};
        TEST_CHECK(!physicsScene.CastRay(grassRayOrigin, glm::vec3(0.0f, -1.0f, 0.0f), 30.0f, missedHit, (1u << 0)),
                   "Ray filtered to layer 0 must not hit layer-2 terrain");

        Kite::RayCastHit hitGrass{};
        Kite::RayCastHit hitRock{};
        TEST_CHECK(physicsScene.CastRay(grassRayOrigin, glm::vec3(0.0f, -1.0f, 0.0f), 30.0f, hitGrass, (1u << 2)),
                   "Ray must hit Grass zone of terrain");
        TEST_CHECK(physicsScene.CastRay(rockRayOrigin, glm::vec3(0.0f, -1.0f, 0.0f), 30.0f, hitRock, (1u << 2)),
                   "Ray must hit Rock zone of terrain");
        TEST_CHECK(hitGrass.SurfaceTagId == grassId, "Grass zone raycast must return Grass SurfaceTagId");
        TEST_CHECK(hitRock.SurfaceTagId == rockId, "Rock zone raycast must return Rock SurfaceTagId");
        TEST_CHECK(hitGrass.SurfaceTagId != hitRock.SurfaceTagId, "2 splatmap layers must return distinct SurfaceTagIds");

        Kite::Terrain::TerrainCollider::DestroyTerrainCollider(bodyID, physicsScene);
    }

    // 2. Non-square MeshShape fallback terrain (z < 6: Dirt, z >= 6: Gravel)
    {
        Kite::Terrain::TerrainData nonSquare(16, 12, 1.0f, 1.0f);
        nonSquare.GenerateFlat(-2.0f);
        for (Kite::u32 z = 0; z < 12; ++z) {
            for (Kite::u32 x = 0; x < 16; ++x) {
                const glm::vec4 w = (z < 6)
                    ? glm::vec4(0.0f, 1.0f, 0.0f, 0.0f)
                    : glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
                nonSquare.SetSplatWeight(x, z, w);
            }
        }

        Kite::Terrain::TerrainColliderSettings settings;
        settings.LayerIndex = 1;
        Kite::BodyID bodyID = Kite::Terrain::TerrainCollider::CreateTerrainCollider(nonSquare, physicsScene, settings);
        TEST_CHECK(!bodyID.IsInvalid(), "Non-square terrain collider must be valid");

        const glm::vec3 dirtRayOrigin = nonSquare.GridToWorld(7, 2) + glm::vec3(0.5f, 10.0f, 0.5f);
        const glm::vec3 gravelRayOrigin = nonSquare.GridToWorld(7, 8) + glm::vec3(0.5f, 10.0f, 0.5f);

        Kite::RayCastHit hitDirt{};
        Kite::RayCastHit hitGravel{};
        TEST_CHECK(physicsScene.CastRay(dirtRayOrigin, glm::vec3(0.0f, -1.0f, 0.0f), 30.0f, hitDirt, (1u << 1)),
                   "Ray must hit Dirt zone on non-square terrain");
        TEST_CHECK(physicsScene.CastRay(gravelRayOrigin, glm::vec3(0.0f, -1.0f, 0.0f), 30.0f, hitGravel, (1u << 1)),
                   "Ray must hit Gravel zone on non-square terrain");
        TEST_CHECK(hitDirt.SurfaceTagId == dirtId, "Non-square Dirt hit must return Dirt SurfaceTagId");
        TEST_CHECK(hitGravel.SurfaceTagId == gravelId, "Non-square Gravel hit must return Gravel SurfaceTagId");

        Kite::Terrain::TerrainCollider::DestroyTerrainCollider(bodyID, physicsScene);
    }

    std::cout << "[PASS] Test_TerrainSplatmapSurfaceMaterialsAndLayer\n";
    return true;
}

bool Test_TerrainSplineCarver() {
    Kite::Terrain::TerrainData data(64, 64, 1.0f, 1.0f);
    data.GenerateHills(0.05f, 10.0f, 2);

    Kite::Spline::SplineComponent splineComp(Kite::Spline::SplineType::CatmullRom, false);
    splineComp.Curve.AddNode({ glm::vec3(10.0f, 5.0f, 10.0f), 0.0f, 1.0f });
    splineComp.Curve.AddNode({ glm::vec3(30.0f, 5.0f, 30.0f), 0.0f, 1.0f });
    splineComp.Curve.AddNode({ glm::vec3(50.0f, 5.0f, 50.0f), 0.0f, 1.0f });
    splineComp.Curve.RebuildCache();

    // Snap spline to terrain
    bool snapped = Kite::Terrain::TerrainSplineCarver::SnapSplineToTerrain(splineComp, data, 0.2f);
    TEST_CHECK(snapped, "SnapSplineToTerrain must succeed");

    float expectedHeight = data.SampleHeight(30.0f, 30.0f) + 0.2f;
    TEST_CHECK(std::abs(splineComp.Curve.GetNodes()[1].Position.y - expectedHeight) < 1e-3f, "Snapped node Y must match terrain height + offset");

    // Carve spline road into terrain
    Kite::Terrain::CarveSettings carveSettings;
    carveSettings.RoadWidth = 6.0f;
    carveSettings.ShoulderWidth = 4.0f;
    bool carved = Kite::Terrain::TerrainSplineCarver::CarveSplineRoad(data, splineComp.Curve, carveSettings);
    TEST_CHECK(carved, "CarveSplineRoad must succeed");

    std::cout << "[PASS] Test_TerrainSplineCarver\n";
    return true;
}

bool Test_TerrainSculpting() {
    Kite::Terrain::TerrainData data(64, 64, 1.0f, 1.0f);
    data.GenerateFlat(0.0f);

    Kite::Terrain::SculptSettings settings;
    settings.Mode = Kite::Terrain::BrushMode::Raise;
    settings.Falloff = Kite::Terrain::BrushFalloff::Smoothstep;
    settings.Radius = 10.0f;
    settings.Strength = 5.0f;

    auto result = Kite::Terrain::TerrainSculptor::ApplyBrush(data, 32.0f, 32.0f, settings, 0.1f);
    TEST_CHECK(result.Modified, "Brush deformation must modify terrain");

    float centerHeight = data.SampleHeight(32.0f, 32.0f);
    TEST_CHECK(centerHeight > 0.0f, "Center height must be raised");

    std::cout << "[PASS] Test_TerrainSculpting\n";
    return true;
}

bool Test_TerrainSerializationAndCloning() {
    Kite::Terrain::TerrainComponent tc(128, 128, 1.5f, 1.5f);
    tc.UseChunkedLOD = true;
    tc.ChunkSize = 16;
    tc.Friction = 0.92f;
    tc.Restitution = 0.08f;
    tc.DataFilePath = "assets/terrain/test.kiteterrain";

    std::string text = Kite::Terrain::TerrainSerializer::SerializeToString(tc);
    TEST_CHECK(text.find("ResolutionX: 128") != std::string::npos, "Serialized text must contain ResolutionX");
    TEST_CHECK(text.find("SpacingX: 1.5") != std::string::npos, "Serialized text must contain SpacingX");
    TEST_CHECK(text.find("Friction: 0.92") != std::string::npos, "Serialized text must contain Friction");

    Kite::Terrain::TerrainComponent deserialized;
    bool ok = Kite::Terrain::TerrainSerializer::DeserializeFromString(deserialized, text);
    TEST_CHECK(ok, "DeserializeFromString must succeed");
    TEST_CHECK(deserialized.Data.GetResolutionX() == 128, "Deserialized ResX must match");
    TEST_CHECK(std::abs(deserialized.Data.GetSpacingX() - 1.5f) < 1e-4f, "Deserialized spacing must match");
    TEST_CHECK(deserialized.UseChunkedLOD == true, "Deserialized UseChunkedLOD must match");
    TEST_CHECK(deserialized.ChunkSize == 16, "Deserialized ChunkSize must match");
    TEST_CHECK(std::abs(deserialized.Friction - 0.92f) < 1e-4f, "Deserialized friction must match");

    // Test cloning
    Kite::Terrain::TerrainComponent clone = deserialized;
    TEST_CHECK(clone.Data.GetResolutionX() == 128, "Cloned ResX must match");
    TEST_CHECK(clone.PhysicsBodyID.IsInvalid(), "Cloned body ID must be invalid/reset");

    std::cout << "[PASS] Test_TerrainSerializationAndCloning\n";
    return true;
}

} // namespace

int main(int argc, char** argv) {
    Kite::Log::Init();
    Kite::JobSystem::Init(2);
    Kite::PhysicsEngine::Init();

    std::cout << "Running KiteTerrainPluginTests...\n";

    std::filesystem::path startPath = (argc > 1) ? argv[1] : ".";
    std::filesystem::path repoRoot = FindRepoRoot(startPath);

    if (!Test_PluginManifest(repoRoot)) return 1;
    if (!Test_TerrainDataMath()) return 1;
    if (!Test_TerrainChunking()) return 1;
    if (!Test_TerrainPhysicsCollider()) return 1;
    if (!Test_TerrainSplatmapSurfaceMaterialsAndLayer()) return 1;
    if (!Test_TerrainSplineCarver()) return 1;
    if (!Test_TerrainSculpting()) return 1;
    if (!Test_TerrainSerializationAndCloning()) return 1;

    std::cout << "All Terrain Plugin Tests PASSED successfully!\n";
    Kite::JobSystem::Shutdown();
    return 0;
}
