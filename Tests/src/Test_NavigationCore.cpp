#include <Kite/AnimationComponents.hpp>
#include <Kite/AssetLinter.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/Compression.hpp>
#include <Kite/NavigationCooker.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Navigation/NavGeometryBuilder.hpp>
#include <Kite/Navigation/NavMeshBaker.hpp>
#include <Kite/Navigation/NavMeshSerializer.hpp>
#include <Kite/Navigation/NavMeshTileCache.hpp>
#include <Kite/Navigation/NavTypes.hpp>
#include <Kite/Navigation/NavigationModule.hpp>
#include <Kite/Navigation/NavigationWorld.hpp>
#include <Kite/NavigationComponents.hpp>
#include <Kite/NavigationGeometryAdapter.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PrefabComposer.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneNavigationBridge.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SceneSignificance.hpp>
#include <Kite/ScriptModule.hpp>
#include <Kite/ScriptableEntity.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

    using namespace Kite::Navigation;

    bool Check(bool cond, const char* msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
            return false;
        }
        return true;
    }

    NavAgentProfile MakeStandardProfile(uint32_t id, std::string name, float radius) {
        NavAgentProfile p;
        p.AgentTypeId = id;
        p.Name = std::move(name);
        p.Radius = radius;
        p.Height = 1.8f;
        p.MaxClimb = 0.4f;
        p.MaxSlopeDeg = 45.0f;
        p.CellSize = 0.25f;
        p.CellHeight = 0.2f;
        p.TileSizeVoxels = 32; // 8m x 8m world tiles
        p.MaxTiles = 512;
        p.MaxPolysPerTile = 1024;
        p.MaxAgents = 64;
        p.MaxLayersPerTile = 8;
        p.MaxObstacles = 256;
        return p;
    }

    float ComputePathLength(const std::vector<glm::vec3>& pts) {
        float total = 0.0f;
        for (size_t i = 1; i < pts.size(); ++i) {
            total += glm::distance(pts[i - 1], pts[i]);
        }
        return total;
    }

    NavGeometryInput BuildArenaSceneGeometry(std::span<const NavAgentProfile> profiles,
                                             std::span<const float> areaCosts,
                                             float halfSizeXZ,
                                             std::optional<NavAreaId> overrideArea = std::nullopt,
                                             bool withObstacleWallAndFeatures = false) {
        NavGeometryBuilder builder;
        builder.SetClipBounds(
            glm::vec3{-halfSizeXZ, -2.0f, -halfSizeXZ},
            glm::vec3{+halfSizeXZ, +6.0f, +halfSizeXZ});

        const uint32_t roadTag = ComputeNavSurfaceTagId("Road");
        builder.SetSurfaceAreaRules({
            SurfaceAreaRule{roadTag, NavAreaId::Road}
        });

        builder.AppendPlane(
            halfSizeXZ * 2.0f,
            halfSizeXZ * 2.0f,
            glm::mat4(1.0f),
            0u,
            overrideArea,
            NavGeometrySourceKind::Scene);

        if (withObstacleWallAndFeatures) {
            // Road strip along Z = -8m
            const glm::mat4 roadXf = glm::translate(glm::mat4(1.0f), glm::vec3{0.0f, 0.02f, -8.0f});
            builder.AppendPlane(24.0f, 3.0f, roadXf, roadTag, std::nullopt, NavGeometrySourceKind::Scene);

            // Central barrier wall leaving doorway/bypass room
            const glm::mat4 wallXf = glm::translate(glm::mat4(1.0f), glm::vec3{0.0f, 1.0f, 0.0f});
            builder.AppendBox(glm::vec3{0.6f, 1.0f, 5.0f}, wallXf, 0u, std::nullopt, NavGeometrySourceKind::Scene);

            // Mud modifier patch
            NavModifierInput mudMod;
            mudMod.Shape = NavModifierShape::Box;
            mudMod.Center = glm::vec3{6.0f, 0.5f, 6.0f};
            mudMod.HalfExtents = glm::vec3{2.5f, 1.0f, 2.5f};
            mudMod.AreaId = NavAreaId::Mud;
            mudMod.Priority = 1;
            builder.AppendModifier(mudMod);

            // Bidirectional off-mesh jump link over the wall at Z = 0
            NavOffMeshLinkInput jumpLink;
            jumpLink.Start = glm::vec3{-1.5f, 0.0f, 0.0f};
            jumpLink.End = glm::vec3{+1.5f, 0.0f, 0.0f};
            jumpLink.Radius = 0.6f;
            jumpLink.Bidirectional = true;
            jumpLink.AreaId = NavAreaId::Jump;
            jumpLink.UserId = 42u;
            builder.AppendOffMeshLink(jumpLink);
        }

        return builder.Finalize(profiles, areaCosts);
    }

    bool TestRecastPolyRef64AndCoreLZ4Roundtrip() {
        std::cout << "[Test] RecastPolyRef64AndCoreLZ4Roundtrip...\n";
        bool ok = true;

        ok &= Check(GetNavigationPolyRefBits() == 64u, "GetNavigationPolyRefBits() must be 64");
        ok &= Check(sizeof(NavPolyRef) == 8u, "NavPolyRef must be 8 bytes");
        const std::string_view tag = GetNavigationRecastVersionTag();
        ok &= Check(tag.find("1.6.0") != std::string_view::npos, "Recast version tag must reference 1.6.0");

        std::vector<uint8_t> raw(4096);
        for (size_t i = 0; i < raw.size(); ++i) {
            raw[i] = static_cast<uint8_t>((i * 17u) ^ (i >> 3));
        }

        std::vector<uint8_t> compressed;
        ok &= Check(Kite::Compression::CompressLZ4(raw, compressed), "Core CompressLZ4(span) must succeed");
        ok &= Check(!compressed.empty() && compressed.size() < raw.size(), "Structured payload must compress under LZ4");

        std::vector<uint8_t> decompressed;
        ok &= Check(Kite::Compression::DecompressLZ4(compressed, raw.size(), decompressed), "Core DecompressLZ4(span) must succeed");
        ok &= Check(decompressed == raw, "LZ4 round-trip payload must match bit-for-bit");

        // Corrupt compressed bytes and assert rejection.
        std::vector<uint8_t> corrupt = compressed;
        corrupt[corrupt.size() / 2] ^= 0xFFu;
        corrupt.resize(corrupt.size() > 4 ? corrupt.size() - 3 : 1);
        std::vector<uint8_t> badOut;
        ok &= Check(!Kite::Compression::DecompressLZ4(corrupt, raw.size(), badOut), "Corrupt LZ4 buffer must fail decompression");

        return ok;
    }

    bool TestGeometryBuilderQuantizationAndSplitHashes() {
        std::cout << "[Test] GeometryBuilderQuantizationAndSplitHashes...\n";
        bool ok = true;

        const uint32_t roadA = ComputeNavSurfaceTagId("  Road ");
        const uint32_t roadB = ComputeNavSurfaceTagId("road");
        ok &= Check(roadA != 0u && roadA == roadB, "ComputeNavSurfaceTagId must normalize whitespace and ASCII case");
        ok &= Check(ComputeNavSurfaceTagId("Default") == 0u, "ComputeNavSurfaceTagId('Default') must be 0");
        ok &= Check(ComputeNavSurfaceTagId("") == 0u, "ComputeNavSurfaceTagId('') must be 0");

        std::vector<NavAgentProfile> profiles = {MakeStandardProfile(0u, "Humanoid", 0.4f)};
        std::array<float, 64> costs{};
        costs.fill(1.0f);
        costs[0] = 0.0f;

        const glm::vec3 extVerts[4] = {
            {-5.0f, 0.0f, -5.0f},
            {-5.0f, 0.0f, +5.0f},
            {+5.0f, 0.0f, +5.0f},
            {+5.0f, 0.0f, -5.0f}
        };
        const uint32_t extIndices[6] = {0, 1, 2, 0, 2, 3};

        NavModifierInput mod1{};
        mod1.Shape = NavModifierShape::Box;
        mod1.Center = glm::vec3{1.0f, 0.0f, 1.0f};
        mod1.HalfExtents = glm::vec3{1.0f, 1.0f, 1.0f};
        mod1.AreaId = NavAreaId::Mud;

        NavOffMeshLinkInput link1{};
        link1.Start = glm::vec3{0.0f, 0.0f, 0.0f};
        link1.End = glm::vec3{2.0f, 0.0f, 0.0f};

        // Builder A: order 1, exact positions, mirrored plane test (det < 0)
        const glm::mat4 mirroredXf = glm::scale(glm::mat4(1.0f), glm::vec3{-1.0f, 1.0f, 1.0f});
        NavGeometryBuilder bA;
        bA.SetClipBounds(glm::vec3{-20.0f, -2.0f, -20.0f}, glm::vec3{20.0f, 5.0f, 20.0f});
        bA.SetSurfaceAreaRules({SurfaceAreaRule{roadA, NavAreaId::Road}});
        bA.AppendPlane(20.0f, 20.0f, mirroredXf, 0u, std::nullopt, NavGeometrySourceKind::Scene);
        bA.AppendBuiltinMesh(Kite::BuiltinMeshId::Cube, glm::translate(glm::mat4(1.0f), glm::vec3{3.0f, 0.5f, 3.0f}), roadA);
        bA.AppendTriangleSoup(extVerts, extIndices, glm::mat4(1.0f), roadA, std::nullopt, NavGeometrySourceKind::ExternalProvider);
        bA.AppendModifier(mod1);
        bA.AppendOffMeshLink(link1);
        const NavGeometryInput inA = bA.Finalize(profiles, costs);

        // Builder B: reversed insertion order + sub-0.2mm jitter inside 1mm quantization bucket
        const glm::mat4 jitterMirror = glm::translate(mirroredXf, glm::vec3{0.00018f, -0.00015f, 0.00019f});
        NavGeometryBuilder bB;
        bB.SetClipBounds(glm::vec3{-20.0f, -2.0f, -20.0f}, glm::vec3{20.0f, 5.0f, 20.0f});
        bB.SetSurfaceAreaRules({SurfaceAreaRule{roadA, NavAreaId::Road}});
        bB.AppendOffMeshLink(link1);
        bB.AppendModifier(mod1);
        bB.AppendTriangleSoup(extVerts, extIndices, glm::mat4(1.0f), roadA, std::nullopt, NavGeometrySourceKind::ExternalProvider);
        bB.AppendBuiltinMesh(Kite::BuiltinMeshId::Cube, glm::translate(glm::mat4(1.0f), glm::vec3{3.0f, 0.5f, 3.0f}), roadA);
        bB.AppendPlane(20.0f, 20.0f, jitterMirror, 0u, std::nullopt, NavGeometrySourceKind::Scene);
        const NavGeometryInput inB = bB.Finalize(profiles, costs);

        ok &= Check(inA.HasExternalProviders && inB.HasExternalProviders, "ExternalProvider flag must be true");
        ok &= Check(inA.Vertices == inB.Vertices, "Canonical quantized vertices must match across insertion order & <0.2mm jitter");
        ok &= Check(inA.Indices == inB.Indices, "Canonical indices must match across insertion order");
        ok &= Check(inA.TriangleAreas == inB.TriangleAreas, "Canonical triangle areas must match");
        ok &= Check(inA.SceneGeometryHash == inB.SceneGeometryHash, "SceneGeometryHash must match");
        ok &= Check(inA.ExternalProviderHash == inB.ExternalProviderHash, "ExternalProviderHash must match");
        ok &= Check(inA.ConfigAndLinksHash == inB.ConfigAndLinksHash, "ConfigAndLinksHash must match");

        // Mutate only external provider geometry -> ONLY ExternalProviderHash should change.
        NavGeometryBuilder bExtMut = bA;
        bExtMut.AppendPlane(2.0f, 2.0f, glm::mat4(1.0f), 0u, NavAreaId::Grass, NavGeometrySourceKind::ExternalProvider);
        const NavGeometryInput inExtMut = bExtMut.Finalize(profiles, costs);
        ok &= Check(inExtMut.SceneGeometryHash == inA.SceneGeometryHash, "External mutation must NOT change SceneGeometryHash");
        ok &= Check(inExtMut.ConfigAndLinksHash == inA.ConfigAndLinksHash, "External mutation must NOT change ConfigAndLinksHash");
        ok &= Check(inExtMut.ExternalProviderHash != inA.ExternalProviderHash, "External mutation MUST change ExternalProviderHash");

        // Mutate only an off-mesh link -> ONLY ConfigAndLinksHash should change.
        NavGeometryBuilder bCfgMut = bA;
        NavOffMeshLinkInput link2 = link1;
        link2.End = glm::vec3{4.0f, 0.0f, 0.0f};
        bCfgMut.AppendOffMeshLink(link2);
        const NavGeometryInput inCfgMut = bCfgMut.Finalize(profiles, costs);
        ok &= Check(inCfgMut.SceneGeometryHash == inA.SceneGeometryHash, "Link mutation must NOT change SceneGeometryHash");
        ok &= Check(inCfgMut.ExternalProviderHash == inA.ExternalProviderHash, "Link mutation must NOT change ExternalProviderHash");
        ok &= Check(inCfgMut.ConfigAndLinksHash != inA.ConfigAndLinksHash, "Link mutation MUST change ConfigAndLinksHash");

        return ok;
    }

    bool TestMultiAgentBakeAndWorkerCountDeterminism() {
        std::cout << "[Test] MultiAgentBakeAndWorkerCountDeterminism...\n";
        bool ok = true;

        std::vector<NavAgentProfile> profiles = {
            MakeStandardProfile(0u, "Humanoid", 0.4f),
            MakeStandardProfile(1u, "Large", 1.0f)
        };
        profiles[1].Height = 2.5f;

        NavBakeOptions opts;
        opts.EnableDynamicObstacles = true;
        opts.SurfaceRules = {SurfaceAreaRule{ComputeNavSurfaceTagId("Road"), NavAreaId::Road}};

        const NavGeometryInput scene = BuildArenaSceneGeometry(profiles, opts.DefaultAreaCosts, 20.0f, std::nullopt, true);

        // Pass 1: 1 worker (serial)
        Kite::JobSystem::Init(1u);
        opts.MaxWorkerThreads = 1u;
        const NavBakeResult res1 = NavMeshBaker::BakeSync(scene, profiles, opts);
        Kite::JobSystem::Shutdown();

        ok &= Check(res1.Succeeded && !res1.Cancelled, "Single-worker BakeSync must succeed");
        ok &= Check(res1.AssetData.Layers.size() == 2u, "Baked asset must contain 2 agent layers");
        ok &= Check(!res1.AssetData.Layers[0].Tiles.empty() && !res1.AssetData.Layers[1].Tiles.empty(),
                    "Both agent layers must contain baked tiles");

        // Pass 2: 4 workers (parallel JobSystem::ParallelFor)
        Kite::JobSystem::Init(4u);
        opts.MaxWorkerThreads = 0u;
        const NavBakeResult res4 = NavMeshBaker::BakeSync(scene, profiles, opts);

        ok &= Check(res4.Succeeded && !res4.Cancelled, "Multi-worker BakeSync must succeed");

        std::vector<uint8_t> bytes1;
        std::vector<uint8_t> bytes4;
        ok &= Check(NavMeshSerializer::SerializeToKTDC(res1.AssetData, bytes1), "Serialize 1-worker asset must succeed");
        ok &= Check(NavMeshSerializer::SerializeToKTDC(res4.AssetData, bytes4), "Serialize 4-worker asset must succeed");
        ok &= Check(!bytes1.empty() && bytes1 == bytes4,
                    "1-worker and N-worker KTDC NAVM outputs must be bit-identical");

        // Verify both agent layers mount and support queries cleanly (and Large cannot pass narrow gap if tighter, both have polys).
        NavigationWorld world;
        ok &= Check(world.MountVolume(NavVolumeMountDesc{1u, 0, glm::vec3{-20.f, -2.f, -20.f}, glm::vec3{20.f, 6.f, 20.f}},
                                      res4.AssetData),
                    "Multi-agent dynamic asset must mount cleanly");
        ok &= Check(world.FindNearestPoint(0u, glm::vec3{-8.0f, 0.0f, -8.0f}).Valid,
                    "Agent 0 must find valid navmesh poly");
        ok &= Check(world.FindNearestPoint(1u, glm::vec3{-8.0f, 0.0f, -8.0f}).Valid,
                    "Agent 1 must find valid navmesh poly");

        // Verify off-mesh jump link allows path across the central wall for Agent 0.
        const NavPathResult jumpPath = world.FindPath(0u, glm::vec3{-3.0f, 0.0f, 0.0f}, glm::vec3{+3.0f, 0.0f, 0.0f});
        ok &= Check(jumpPath.Status == NavPathStatus::Success && jumpPath.Points.size() >= 2u,
                    "Path over wall via off-mesh link must succeed");

        // Verify static NavMesh mode (EnableDynamicObstacles = false) also bakes and mounts cleanly.
        NavBakeOptions staticOpts = opts;
        staticOpts.EnableDynamicObstacles = false;
        const NavBakeResult staticRes = NavMeshBaker::BakeSync(scene, profiles, staticOpts);
        ok &= Check(staticRes.Succeeded && !staticRes.AssetData.Layers[0].IsTileCache,
                    "Static NavMesh bake must succeed");
        NavigationWorld staticWorld;
        ok &= Check(staticWorld.MountVolume(NavVolumeMountDesc{2u, 0, glm::vec3{-20.f, -2.f, -20.f}, glm::vec3{20.f, 6.f, 20.f}},
                                            staticRes.AssetData),
                    "Static NavMesh asset must mount cleanly");
        ok &= Check(staticWorld.FindPath(0u, glm::vec3{-8.0f, 0.0f, -8.0f}, glm::vec3{+8.0f, 0.0f, -8.0f}).Status == NavPathStatus::Success,
                    "Static NavMesh pathfind must succeed");

        Kite::JobSystem::Shutdown();
        return ok;
    }

    bool TestAsyncBakeCancelSafety() {
        std::cout << "[Test] AsyncBakeCancelSafety...\n";
        bool ok = true;

        Kite::JobSystem::Init(4u);
        std::vector<NavAgentProfile> profiles = {
            MakeStandardProfile(0u, "Humanoid", 0.4f),
            MakeStandardProfile(1u, "Large", 1.0f)
        };
        NavBakeOptions opts;
        const NavGeometryInput scene = BuildArenaSceneGeometry(profiles, opts.DefaultAreaCosts, 24.0f, std::nullopt, true);

        // Cancelled async bake: callback MUST NOT fire after OperationOwner::Invalidate().
        {
            Kite::OperationOwner owner;
            std::atomic<int> cbCount{0};
            NavAsyncBakeHandle h = NavMeshBaker::BakeAsync(
                scene, profiles, opts, owner.GetToken(),
                [&](NavBakeResult) {
                    cbCount.fetch_add(1, std::memory_order_relaxed);
                });
            owner.Invalidate();
            h.Job.Wait();
            Kite::JobSystem::PumpMainThreadCompletions(0);
            ok &= Check(cbCount.load() == 0, "Cancelled async bake must NEVER invoke main-thread callback");
            ok &= Check(h.Progress && h.Progress->Finished.load(), "Async bake progress must mark Finished=true on completion/cancel");
        }

        // Uncancelled async bake: callback MUST fire once on PumpMainThreadCompletions().
        {
            Kite::OperationOwner owner;
            std::atomic<int> cbCount{0};
            NavBakeResult captured;
            NavAsyncBakeHandle h = NavMeshBaker::BakeAsync(
                scene, profiles, opts, owner.GetToken(),
                [&](NavBakeResult res) {
                    captured = std::move(res);
                    cbCount.fetch_add(1, std::memory_order_relaxed);
                });
            h.Job.Wait();
            Kite::JobSystem::PumpMainThreadCompletions(0);
            ok &= Check(cbCount.load() == 1, "Uncancelled async bake must invoke main-thread callback once");
            ok &= Check(captured.Succeeded && !captured.Cancelled, "Uncancelled async bake result must succeed");
            ok &= Check(h.Progress->CompletedTiles.load() == h.Progress->TotalTiles.load() &&
                        h.Progress->TotalTiles.load() > 0u,
                        "Progress CompletedTiles must equal TotalTiles on completion");
        }

        Kite::JobSystem::Shutdown();
        return ok;
    }

    bool TestKTDCNavmRoundtripAndCorruptRejection() {
        std::cout << "[Test] KTDCNavmRoundtripAndCorruptRejection...\n";
        bool ok = true;

        std::vector<NavAgentProfile> profiles = {MakeStandardProfile(0u, "Humanoid", 0.4f)};
        NavBakeOptions opts;
        const NavGeometryInput scene = BuildArenaSceneGeometry(profiles, opts.DefaultAreaCosts, 15.0f, std::nullopt, true);
        const NavBakeResult bake = NavMeshBaker::BakeSync(scene, profiles, opts);
        ok &= Check(bake.Succeeded, "Bake for serialization test must succeed");

        std::vector<uint8_t> ktdc;
        std::string err;
        ok &= Check(NavMeshSerializer::SerializeToKTDC(bake.AssetData, ktdc, &err), "SerializeToKTDC must succeed");
        ok &= Check(ktdc.size() > 80u, "KTDC NAVM binary size must exceed 80-byte header");

        NavMeshMetaV1 peekMeta{};
        std::vector<NavAgentProfile> peekProfiles;
        ok &= Check(NavMeshSerializer::PeekMetaFromKTDC(ktdc, peekMeta, &peekProfiles, &err), "PeekMetaFromKTDC must succeed");
        ok &= Check(peekMeta.FormatVersion == 1u && peekMeta.PolyRefBits == 64u, "PeekMeta version/PolyRefBits must match");
        ok &= Check(peekMeta.SceneGeometryHash == bake.AssetData.Meta.SceneGeometryHash &&
                    peekMeta.ConfigAndLinksHash == bake.AssetData.Meta.ConfigAndLinksHash,
                    "PeekMeta hashes must match");
        ok &= Check(peekProfiles.size() == 1u && peekProfiles[0].Name == "Humanoid", "PeekMeta profiles must match");

        NavMeshAssetData restored;
        ok &= Check(NavMeshSerializer::DeserializeFromKTDC(ktdc, restored, &err), "DeserializeFromKTDC must succeed");
        ok &= Check(restored.Meta.SceneGeometryHash == bake.AssetData.Meta.SceneGeometryHash, "Restored SceneGeometryHash must match");
        ok &= Check(restored.Layers.size() == bake.AssetData.Layers.size(), "Restored layer count must match");
        ok &= Check(restored.Layers[0].Tiles.size() == bake.AssetData.Layers[0].Tiles.size(), "Restored tile count must match");
        ok &= Check(restored.OffMeshLinks.size() == bake.AssetData.OffMeshLinks.size(), "Restored off-mesh link count must match");
        if (!restored.Layers[0].Tiles.empty()) {
            ok &= Check(restored.Layers[0].Tiles[0].Data == bake.AssetData.Layers[0].Tiles[0].Data,
                        "Restored tile LZ4 blob must match bit-for-bit");
        }

        // Corruption tests
        {
            std::vector<uint8_t> badMetaCRC = ktdc;
            badMetaCRC[164] ^= 0x5Au; // Inside META section payload after 80 + 2*40 byte header/table
            NavMeshAssetData tmp;
            std::string badErr;
            ok &= Check(!NavMeshSerializer::DeserializeFromKTDC(badMetaCRC, tmp, &badErr) && !badErr.empty(),
                        "Flipped META payload byte (CRC mismatch) must fail cleanly");
        }
        {
            std::vector<uint8_t> badTileCRC = ktdc;
            badTileCRC[ktdc.size() - 16u] ^= 0x5Au; // Inside TILE section payload before alignment padding
            NavMeshAssetData tmp;
            std::string badErr;
            ok &= Check(!NavMeshSerializer::DeserializeFromKTDC(badTileCRC, tmp, &badErr) && !badErr.empty(),
                        "Flipped TILE payload byte (CRC mismatch) must fail cleanly");
        }
        {
            std::vector<uint8_t> badDomain = ktdc;
            badDomain[8] = 'X';
            NavMeshAssetData tmp;
            std::string badErr;
            ok &= Check(!NavMeshSerializer::DeserializeFromKTDC(badDomain, tmp, &badErr) && !badErr.empty(),
                        "Wrong KTDC domain FourCC must fail cleanly");
        }
        {
            std::vector<uint8_t> truncated(ktdc.begin(), ktdc.begin() + static_cast<ptrdiff_t>(ktdc.size() / 2));
            NavMeshAssetData tmp;
            std::string badErr;
            ok &= Check(!NavMeshSerializer::DeserializeFromKTDC(truncated, tmp, &badErr) && !badErr.empty(),
                        "Truncated KTDC NAVM buffer must fail cleanly");
        }
        {
            std::vector<uint8_t> tiny = { 'K', 'T', 'D', 'C', 1, 0 };
            NavMeshMetaV1 m{};
            std::string badErr;
            ok &= Check(!NavMeshSerializer::PeekMetaFromKTDC(tiny, m, nullptr, &badErr) && !badErr.empty(),
                        "Sub-header buffer must fail cleanly");
        }

        return ok;
    }

    bool TestDynamicObstacleCarvingAndRebuildBudget() {
        std::cout << "[Test] DynamicObstacleCarvingAndRebuildBudget...\n";
        bool ok = true;

        std::vector<NavAgentProfile> profiles = {MakeStandardProfile(0u, "Humanoid", 0.4f)};
        NavBakeOptions opts;
        opts.EnableDynamicObstacles = true;
        const NavGeometryInput scene = BuildArenaSceneGeometry(profiles, opts.DefaultAreaCosts, 16.0f, std::nullopt, false);
        const NavBakeResult bake = NavMeshBaker::BakeSync(scene, profiles, opts);
        ok &= Check(bake.Succeeded, "Dynamic arena bake must succeed");

        NavigationWorld world;
        ok &= Check(world.MountVolume(NavVolumeMountDesc{1u, 0, glm::vec3{-16.f, -2.f, -16.f}, glm::vec3{16.f, 6.f, 16.f}},
                                      bake.AssetData),
                    "Mounting dynamic TileCache volume must succeed");

        const glm::vec3 start{-10.0f, 0.0f, 0.0f};
        const glm::vec3 end{+10.0f, 0.0f, 0.0f};

        const NavPathResult directPath = world.FindPath(0u, start, end);
        ok &= Check(directPath.Status == NavPathStatus::Success, "Initial clear path must succeed");
        const float directLen = ComputePathLength(directPath.Points);
        ok &= Check(directLen >= 19.5f && directLen <= 20.5f, "Initial clear path must be nearly straight (~20m)");

        // Add blocking oriented box + cylinder in center, PLUS 70 perimeter obstacles to stress batching > MAX_REQUESTS (64).
        NavObstacleDesc blockBox;
        blockBox.Shape = NavObstacleShape::OrientedBox;
        blockBox.Position = glm::vec3{0.0f, 0.5f, 0.0f};
        blockBox.HalfExtents = glm::vec3{1.5f, 1.5f, 4.0f};
        blockBox.YawRadians = 0.2f;
        world.AddOrUpdateObstacle(100ull, blockBox);

        NavObstacleDesc blockCyl;
        blockCyl.Shape = NavObstacleShape::Cylinder;
        blockCyl.Position = glm::vec3{0.0f, 0.0f, 4.5f};
        blockCyl.Radius = 1.5f;
        blockCyl.Height = 2.0f;
        world.AddOrUpdateObstacle(101ull, blockCyl);

        for (uint64_t i = 0; i < 70u; ++i) {
            NavObstacleDesc perim;
            perim.Shape = NavObstacleShape::Cylinder;
            const float xPos = -14.0f + (static_cast<float>(i % 10u) * 3.0f);
            const float zPos = (i < 35u) ? -13.5f : +13.5f;
            perim.Position = glm::vec3{xPos, 0.0f, zPos};
            perim.Radius = 0.35f;
            perim.Height = 1.5f;
            world.AddOrUpdateObstacle(200ull + i, perim);
        }

        // Drain with strict budget = 2 tiles/tick.
        uint32_t ticks = 0;
        bool converged = false;
        while (ticks < 200u) {
            const NavTileUpdateStats st = world.TickTileUpdates(1.0f / 60.0f, 2u);
            ++ticks;
            ok &= Check(st.RebuiltTiles <= 2u, "TickTileUpdates must never exceed maxTileRebuildsPerTick=2");
            if (st.UpToDate) {
                converged = true;
                break;
            }
        }
        ok &= Check(converged && ticks > 1u, "Budgeted tile rebuilds must converge across multiple ticks");

        const NavPathResult detourPath = world.FindPath(0u, start, end);
        ok &= Check(detourPath.Status == NavPathStatus::Success, "Detour path around carved obstacle must succeed");
        const float detourLen = ComputePathLength(detourPath.Points);
        float maxAbsZ = 0.0f;
        for (const auto& pt : detourPath.Points) {
            maxAbsZ = std::max(maxAbsZ, std::abs(pt.z));
        }
        ok &= Check(detourLen > directLen + 1.0f && maxAbsZ > 2.5f,
                    "Path must visibly detour around center obstacles");

        // Remove blocking center obstacles and confirm straight corridor returns.
        world.RemoveObstacle(100ull);
        world.RemoveObstacle(101ull);
        for (uint32_t t = 0; t < 64u; ++t) {
            if (world.TickTileUpdates(1.0f / 60.0f, 4u).UpToDate) {
                break;
            }
        }
        const NavPathResult restoredPath = world.FindPath(0u, start, end);
        ok &= Check(restoredPath.Status == NavPathStatus::Success, "Restored path after obstacle removal must succeed");
        ok &= Check(ComputePathLength(restoredPath.Points) <= 20.6f, "Restored path length must return to ~20m straight");

        return ok;
    }

    bool TestMultiVolumePriorityAndCrowdSteering() {
        std::cout << "[Test] MultiVolumePriorityAndCrowdSteering...\n";
        bool ok = true;

        std::vector<NavAgentProfile> profiles = {MakeStandardProfile(0u, "Humanoid", 0.5f)};
        NavBakeOptions opts;
        opts.EnableDynamicObstacles = true;

        const NavGeometryInput walkScene = BuildArenaSceneGeometry(profiles, opts.DefaultAreaCosts, 15.0f, NavAreaId::Walkable, false);
        const NavGeometryInput roadScene = BuildArenaSceneGeometry(profiles, opts.DefaultAreaCosts, 15.0f, NavAreaId::Road, false);
        const NavBakeResult walkBake = NavMeshBaker::BakeSync(walkScene, profiles, opts);
        const NavBakeResult roadBake = NavMeshBaker::BakeSync(roadScene, profiles, opts);
        ok &= Check(walkBake.Succeeded && roadBake.Succeeded, "Multi-volume test bakes must succeed");

        NavigationWorld world;
        ok &= Check(world.MountVolume(NavVolumeMountDesc{100u, 1, glm::vec3{-15.f, -2.f, -15.f}, glm::vec3{15.f, 5.f, 15.f}},
                                      walkBake.AssetData),
                    "Mount low-priority volume must succeed");
        ok &= Check(world.MountVolume(NavVolumeMountDesc{200u, 10, glm::vec3{-15.f, -2.f, -15.f}, glm::vec3{15.f, 5.f, 15.f}},
                                      roadBake.AssetData),
                    "Mount high-priority volume must succeed");

        const NavPointSample highPriSample = world.FindNearestPoint(0u, glm::vec3{0.0f, 0.0f, 0.0f});
        ok &= Check(highPriSample.Valid && highPriSample.AreaId == NavAreaId::Road,
                    "Overlapping volumes must resolve to highest Priority volume (Road)");

        // Equal priority must tie-break deterministically by ascending VolumeId.
        world.Clear();
        ok &= Check(world.MountVolume(NavVolumeMountDesc{10u, 5, glm::vec3{-15.f, -2.f, -15.f}, glm::vec3{15.f, 5.f, 15.f}},
                                      walkBake.AssetData),
                    "Mount volume ID 10 must succeed");
        ok &= Check(world.MountVolume(NavVolumeMountDesc{20u, 5, glm::vec3{-15.f, -2.f, -15.f}, glm::vec3{15.f, 5.f, 15.f}},
                                      roadBake.AssetData),
                    "Mount volume ID 20 must succeed");
        const NavPointSample tieSample = world.FindNearestPoint(0u, glm::vec3{0.0f, 0.0f, 0.0f});
        ok &= Check(tieSample.Valid && tieSample.AreaId == NavAreaId::Walkable,
                    "Equal-priority overlapping volumes must tie-break by ascending VolumeId");

        // Crowd steering + spatial queries + debug lines + memory telemetry + incremental tile replacement.
        world.Clear();
        ok &= Check(world.MountVolume(NavVolumeMountDesc{1u, 0, glm::vec3{-15.f, -2.f, -15.f}, glm::vec3{15.f, 5.f, 15.f}},
                                      walkBake.AssetData),
                    "Mount clean crowd volume must succeed");

        NavCrowdAgentParams ap;
        ap.Radius = 0.5f;
        ap.Height = 1.8f;
        ap.MaxSpeed = 4.0f;
        ap.MaxAcceleration = 12.0f;
        ap.ObstacleAvoidance = true;
        ap.Separation = true;

        const NavCrowdAgentHandle agentA = world.AddAgent(0u, glm::vec3{-7.0f, 0.0f, 0.0f}, ap);
        const NavCrowdAgentHandle agentB = world.AddAgent(0u, glm::vec3{+7.0f, 0.0f, 0.1f}, ap);
        ok &= Check(agentA != kInvalidCrowdAgentHandle && agentB != kInvalidCrowdAgentHandle,
                    "Both crowd agents must be added successfully");
        ok &= Check(world.RequestMoveTarget(agentA, glm::vec3{+7.0f, 0.0f, 0.0f}), "RequestMoveTarget A must succeed");
        ok &= Check(world.RequestMoveTarget(agentB, glm::vec3{-7.0f, 0.0f, 0.0f}), "RequestMoveTarget B must succeed");

        float minSep = 1e6f;
        for (int step = 0; step < 240; ++step) {
            world.TickCrowd(1.0f / 60.0f);
            NavCrowdAgentState sA, sB;
            ok &= Check(world.GetAgentState(agentA, sA) && world.GetAgentState(agentB, sB),
                        "GetAgentState must succeed during simulation");
            if (step == 30) {
                ok &= Check(world.SyncAgentPositionAndVelocity(agentA, sA.Position, sA.Velocity, 0.75f),
                            "SyncAgentPositionAndVelocity must succeed");
            }
            minSep = std::min(minSep, glm::distance(sA.Position, sB.Position));
        }

        NavCrowdAgentState endA, endB;
        ok &= Check(world.GetAgentState(agentA, endA) && world.GetAgentState(agentB, endB),
                    "Final GetAgentState must succeed");
        ok &= Check(endA.Position.x > 2.0f && endB.Position.x < -2.0f,
                    "Crossing crowd agents must make substantial progress toward targets");
        ok &= Check(minSep >= 0.4f, "RVO/separation must keep crossing crowd agents from passing through center zero-distance");

        // Raycast across boundary
        const NavRaycastHit hit = world.RaycastNavMesh(0u, glm::vec3{0.0f, 0.0f, 0.0f}, glm::vec3{25.0f, 0.0f, 0.0f});
        ok &= Check(hit.Hit && hit.T < 1.0f && hit.HitPoint.x <= 15.2f, "Raycast must hit navmesh outer edge");

        // Seeded deterministic random samples
        const NavPointSample r1 = world.FindRandomPoint(0u, {}, 12345u);
        const NavPointSample r2 = world.FindRandomPoint(0u, {}, 12345u);
        ok &= Check(r1.Valid && r2.Valid && glm::distance(r1.Position, r2.Position) < 1e-5f,
                    "Seeded FindRandomPoint must be deterministic");

        const NavPointSample c1 = world.FindRandomPointAroundCircle(0u, glm::vec3{0.0f, 0.0f, 0.0f}, 4.0f, {}, 67890u);
        const NavPointSample c2 = world.FindRandomPointAroundCircle(0u, glm::vec3{0.0f, 0.0f, 0.0f}, 4.0f, {}, 67890u);
        ok &= Check(c1.Valid && c2.Valid && glm::distance(c1.Position, c2.Position) < 1e-5f,
                    "Seeded FindRandomPointAroundCircle must be deterministic");

        // Debug lines & memory telemetry
        std::vector<NavDebugLine> lines;
        world.ExtractDebugLines(NavDebugDraw_All, lines);
        ok &= Check(!lines.empty(), "ExtractDebugLines(NavDebugDraw_All) must emit lines");
        ok &= Check(world.GetTotalResidentMemoryBytes() > 0u, "Resident NavMesh memory telemetry must be > 0");
        const auto stats = Kite::MemoryTelemetryRegistry::Get().GetSnapshot();
        bool foundDomain = false;
        for (const auto& d : stats.Domains) {
            if (d.Name == "NavigationTiles" && d.CurrentBytes > 0u) {
                foundDomain = true;
                break;
            }
        }
        ok &= Check(foundDomain, "MemoryTelemetryRegistry must track non-zero 'NavigationTiles' gauge");

        // Incremental dirty tile rebuild & hot swap
        std::vector<NavBakeTileData> rebuiltTiles;
        ok &= Check(NavMeshBaker::RebuildDirtyTiles(
                        walkScene, profiles[0], opts,
                        glm::vec3{-2.0f, -1.0f, -2.0f}, glm::vec3{2.0f, 2.0f, 2.0f},
                        rebuiltTiles) && !rebuiltTiles.empty(),
                    "RebuildDirtyTiles must produce updated tiles");
        ok &= Check(world.ReplaceVolumeLayerTiles(1u, 0u, rebuiltTiles),
                    "ReplaceVolumeLayerTiles must hot-swap tiles cleanly");

        ok &= Check(world.RemoveAgent(agentA) && world.RemoveAgent(agentB), "Removing crowd agents must succeed");
        world.Clear();
        ok &= Check(world.GetMountedVolumeCount() == 0u, "Clear must unmount all volumes");

        return ok;
    }

    bool TestDualWalkableAdaptersLiveVsCookerParity() {
        std::cout << "[Test] DualWalkableAdaptersLiveVsCookerParity...\n";
        bool ok = true;

        namespace fs = std::filesystem;
        const fs::path tempRoot = fs::temp_directory_path() / "kite_m31_b11_parity";
        std::error_code ec;
        fs::remove_all(tempRoot, ec);
        fs::create_directories(tempRoot, ec);

        struct TempCleanup {
            fs::path Root;
            ~TempCleanup() {
                std::error_code err;
                fs::remove_all(Root, err);
            }
        } cleanup{ tempRoot };

        // 1. Author a Prefab containing a walkable box child and an EditorOnly box child
        Kite::Scene authorPrefabScene;
        Kite::Entity pfRoot = authorPrefabScene.CreateEntity("PropPrefabRoot");
        pfRoot.AddComponent<Kite::TransformComponent>();
        Kite::Entity pfWalkChild = authorPrefabScene.CreateEntity("WalkablePlatform");
        auto& pfChildTc = pfWalkChild.AddComponent<Kite::TransformComponent>();
        pfChildTc.Translation = glm::vec3{ 0.0f, 0.2f, 0.0f };
        auto& pfChildCol = pfWalkChild.AddComponent<Kite::CollisionShape3D>();
        pfChildCol.ShapeType = Kite::CollisionShapeType::Box;
        pfChildCol.HalfExtent = glm::vec3{ 2.0f, 0.25f, 2.0f };
        pfChildCol.SurfaceTag = "Road";
        pfWalkChild.SetParent(pfRoot, false);

        Kite::Entity pfEditorOnlyChild = authorPrefabScene.CreateEntity("EditorOnlyGizmo");
        auto& pfEoTc = pfEditorOnlyChild.AddComponent<Kite::TransformComponent>();
        pfEoTc.Translation = glm::vec3{ 5.0f, 1.0f, 0.0f };
        auto& pfEoCol = pfEditorOnlyChild.AddComponent<Kite::CollisionShape3D>();
        pfEoCol.ShapeType = Kite::CollisionShapeType::Box;
        pfEoCol.HalfExtent = glm::vec3{ 1.5f, 1.5f, 1.5f };
        pfEoTc.Scale = glm::vec3{ 1.0f };
        authorPrefabScene.SetEntityEditorOnly(pfEditorOnlyChild, true);
        pfEditorOnlyChild.SetParent(pfRoot, false);

        const fs::path prefabPath = tempRoot / "WalkProp.kiteasset";
        std::string pfErr;
        ok &= Check(Kite::PrefabSerializer::Serialize(prefabPath, pfRoot, nullptr, nullptr, &pfErr),
                    "Saving test Prefab asset must succeed");

        // 2. Build live Scene with NavMeshVolume, builtin://plane + collider, Prefab instance override, modifier & link
        Kite::Scene liveScene;
        Kite::Entity volEnt = liveScene.CreateEntity("NavVolume");
        volEnt.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f, 2.0f, 0.0f });
        auto& vol = volEnt.AddComponent<Kite::NavMeshVolumeComponent>();
        vol.HalfExtents = glm::vec3{ 20.0f, 8.0f, 20.0f };
        vol.SurfaceAreaRules.push_back(Kite::NavSurfaceAreaMapping{ "Road", static_cast<uint32_t>(NavAreaId::Road) });
        vol.AreaCosts[static_cast<size_t>(NavAreaId::Road)] = 0.5f;

        Kite::Entity floorEnt = liveScene.CreateEntity("Floor");
        floorEnt.AddComponent<Kite::TransformComponent>();
        auto& floorMesh = floorEnt.AddComponent<Kite::MeshInstance3D>();
        floorMesh.AssetPath = "builtin://plane";
        floorEnt.AddComponent<Kite::RigidBody3D>().MotionType = Kite::BodyMotionType::Static;
        auto& floorCol = floorEnt.AddComponent<Kite::CollisionShape3D>();
        floorCol.ShapeType = Kite::CollisionShapeType::Plane;
        floorCol.HalfExtent = glm::vec3{ 12.0f, 0.1f, 12.0f };
        floorCol.SurfaceTag = "Road";

        // Dynamic body entity must be ignored in static geometry bake
        Kite::Entity dynCrate = liveScene.CreateEntity("DynamicCrate");
        dynCrate.AddComponent<Kite::TransformComponent>(glm::vec3{ 2.0f, 1.0f, 0.0f });
        dynCrate.AddComponent<Kite::RigidBody3D>().MotionType = Kite::BodyMotionType::Dynamic;
        auto& crateCol = dynCrate.AddComponent<Kite::CollisionShape3D>();
        crateCol.ShapeType = Kite::CollisionShapeType::Box;
        crateCol.HalfExtent = glm::vec3{ 0.8f, 0.8f, 0.8f };

        Kite::Entity modEnt = liveScene.CreateEntity("MudZone");
        modEnt.AddComponent<Kite::TransformComponent>(glm::vec3{ -3.0f, 0.0f, 2.0f });
        auto& mod = modEnt.AddComponent<Kite::NavModifierVolumeComponent>();
        mod.HalfExtents = glm::vec3{ 2.5f, 1.0f, 2.5f };
        mod.AreaId = static_cast<uint32_t>(NavAreaId::Mud);

        Kite::Entity linkEnt = liveScene.CreateEntity("JumpLink");
        linkEnt.AddComponent<Kite::TransformComponent>(glm::vec3{ 4.0f, 0.0f, 0.0f });
        auto& lnk = linkEnt.AddComponent<Kite::NavLinkComponent>();
        lnk.StartOffset = glm::vec3{ 0.0f, 0.0f, -1.5f };
        lnk.EndOffset = glm::vec3{ 0.0f, 0.0f, +1.5f };
        lnk.Radius = 0.6f;

        std::string instErr;
        Kite::Entity pfInstRoot = Kite::PrefabComposer::InstantiatePrefab(
            prefabPath, &liveScene, nullptr, glm::vec3{ -4.0f, 0.0f, -3.0f }, nullptr, nullptr, &instErr);
        ok &= Check(static_cast<bool>(pfInstRoot), "Instantiating delta prefab into live scene must succeed");

        // Override child platform position on delta prefab instance
        if (pfInstRoot) {
            std::vector<Kite::Entity> members;
            Kite::PrefabComposer::CollectPrefabInstanceMembers(pfInstRoot, members);
            for (Kite::Entity m : members) {
                if (m.HasComponent<Kite::TagComponent>() &&
                    m.GetComponent<Kite::TagComponent>().Tag == "WalkablePlatform") {
                    m.GetComponent<Kite::TransformComponent>().Translation = glm::vec3{ 1.25f, 0.3f, 0.5f };
                    liveScene.MarkTransformDirty(static_cast<entt::entity>(m));
                }
            }
        }
        liveScene.PropagateEntityState();
        liveScene.UpdateWorldTransforms();

        const fs::path scenePath = tempRoot / "ParityScene.kitescene";
        ok &= Check(Kite::SceneSerializer(&liveScene).Serialize(scenePath),
                    "Serializing parity scene must succeed");

        // Extract from LIVE SceneNavigationBridge
        NavGeometryInput liveGeom;
        std::string liveErr;
        ok &= Check(Kite::SceneNavigationBridge::ExtractVolumeGeometry(
                        liveScene, static_cast<entt::entity>(volEnt), liveGeom, &liveErr),
                    "Live SceneNavigationBridge::ExtractVolumeGeometry must succeed");

        // Extract from HEADLESS Cooker NavigationGeometryAdapter (reads .kitescene + .kiteasset)
        Kite::ExtractedSceneNavigation cookedScene;
        std::string cookErr;
        ok &= Check(Kite::NavigationGeometryAdapter::ExtractFromSceneFile(scenePath, cookedScene, &cookErr),
                    "Cooker NavigationGeometryAdapter::ExtractFromSceneFile must succeed");
        ok &= Check(cookedScene.Volumes.size() == 1u, "Cooker adapter must extract exact 1 NavMeshVolumeComponent");

        if (cookedScene.Volumes.size() == 1u) {
            const auto& cookedVol = cookedScene.Volumes[0];
            ok &= Check(liveGeom.SceneGeometryHash != 0ull && cookedVol.Geometry.SceneGeometryHash != 0ull,
                        "Extracted SceneGeometryHash must be non-zero");
            ok &= Check(liveGeom.SceneGeometryHash == cookedVol.Geometry.SceneGeometryHash,
                        "Live and Cooker SceneGeometryHash must be byte-identical across builtins + delta prefabs + EditorOnly pruning");
            ok &= Check(liveGeom.ConfigAndLinksHash == cookedVol.Geometry.ConfigAndLinksHash,
                        "Live and Cooker ConfigAndLinksHash must be byte-identical across profiles, rules, modifiers & links");
            ok &= Check(liveGeom.Indices.size() == cookedVol.Geometry.Indices.size() &&
                        liveGeom.Modifiers.size() == cookedVol.Geometry.Modifiers.size() &&
                        liveGeom.OffMeshLinks.size() == cookedVol.Geometry.OffMeshLinks.size(),
                        "Live and Cooker geometry primitive/modifier/link counts must match");
        }

        return ok;
    }

    bool TestAssetLinterNavRulesN001ToN004() {
        std::cout << "[Test] AssetLinterNavRulesN001ToN004...\n";
        bool ok = true;

        namespace fs = std::filesystem;
        const fs::path tempRoot = fs::temp_directory_path() / "kite_m31_b21_linter";
        std::error_code ec;
        fs::remove_all(tempRoot, ec);
        fs::create_directories(tempRoot / "Assets" / "Nav", ec);
        fs::create_directories(tempRoot / "Assets" / "Scenes", ec);

        struct Cleanup {
            fs::path Root;
            ~Cleanup() { std::error_code e; fs::remove_all(Root, e); }
        } cleanup{ tempRoot };

        const fs::path projPath = tempRoot / "NavLintTest.kiteproj";
        auto proj = std::make_shared<Kite::Project>();
        auto& projCfg = proj->GetConfig();
        projCfg.Name = "NavLintTest";
        projCfg.AssetDirectory = "Assets";
        projCfg.StartScene = "Scenes/Main.kitescene";
        projCfg.DefaultCookProfile = "Shipping";
        projCfg.CookProfiles = {
            Kite::ProjectCookProfileConfig{ "Shipping" }
        };
        ok &= Check(Kite::ProjectSerializer(proj).Serialize(projPath), "Saving test project config must succeed");

        auto hasDiagCode = [](const Kite::AssetLintReport& r, std::string_view code) {
            for (const auto& d : r.Diagnostics) {
                if (d.Code == code) return true;
            }
            return false;
        };

        const fs::path scenePath = tempRoot / "Assets" / "Scenes" / "Main.kitescene";
        const fs::path navPath = tempRoot / "Assets" / "Nav" / "Main.kitenav";

        // Build scene with Volume, floor collider, unconfigured Agent (ID 9), and off-mesh NavLink
        {
            Kite::Scene s;
            Kite::Entity v = s.CreateEntity("NavVol");
            v.AddComponent<Kite::TransformComponent>();
            auto& vol = v.AddComponent<Kite::NavMeshVolumeComponent>();
            vol.HalfExtents = glm::vec3{ 16.0f, 6.0f, 16.0f };
            vol.BakedAssetPath = "Nav/Main.kitenav";

            Kite::Entity f = s.CreateEntity("Floor");
            f.AddComponent<Kite::TransformComponent>();
            f.AddComponent<Kite::RigidBody3D>().MotionType = Kite::BodyMotionType::Static;
            auto& col = f.AddComponent<Kite::CollisionShape3D>();
            col.ShapeType = Kite::CollisionShapeType::Plane;
            col.HalfExtent = glm::vec3{ 10.0f, 0.1f, 10.0f };

            Kite::Entity badAgent = s.CreateEntity("BadAgent");
            badAgent.AddComponent<Kite::TransformComponent>();
            badAgent.AddComponent<Kite::NavAgentComponent>().AgentTypeId = 9u;

            Kite::Entity link = s.CreateEntity("FloatingLink");
            link.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f, 0.0f, 0.0f });
            auto& lnk = link.AddComponent<Kite::NavLinkComponent>();
            lnk.StartOffset = glm::vec3{ 0.0f, 0.0f, 0.0f };
            lnk.EndOffset = glm::vec3{ 50.0f, 0.0f, 0.0f }; // Far off the 10x10 floor
            lnk.Radius = 0.5f;

            ok &= Check(Kite::SceneSerializer(&s).Serialize(scenePath), "Serializing lint scene must succeed");
        }

        // Case 1: Missing .kitenav in Shipping -> N001 + unconfigured agent -> N004
        Kite::AssetLintOptions lintOpts;
        lintOpts.ProfileName = "Shipping";
        lintOpts.ValidateTextures = false;
        lintOpts.GraphOptions.ValidateScriptSymbols = false;
        {
            const Kite::AssetLintReport rep = Kite::AssetLinter::LintProject(projPath, lintOpts);
            ok &= Check(hasDiagCode(rep, "N001"), "Missing .kitenav in Shipping must emit N001");
            ok &= Check(hasDiagCode(rep, "N004"), "Unconfigured AgentTypeId must emit N004");
        }

        // Case 2: Valid cook -> N001 and N002 must clear, while out-of-bounds link triggers N003
        Kite::ExtractedSceneNavigation extNav;
        ok &= Check(Kite::NavigationGeometryAdapter::ExtractFromSceneFile(scenePath, extNav) && extNav.Volumes.size() == 1u,
                    "ExtractFromSceneFile must extract volume for cook");
        if (extNav.Volumes.size() == 1u) {
            const Kite::NavMeshCookResult cooked = Kite::NavigationCooker::CookVolumeToKTDC(extNav.Volumes[0]);
            ok &= Check(cooked.Succeeded, "NavigationCooker::CookVolumeToKTDC must succeed");
            ok &= Check(Kite::FileSystem::WriteBinaryFileAtomically(
                            navPath, cooked.CookedBytes.data(), cooked.CookedBytes.size()),
                        "Writing cooked .kitenav must succeed");

            const Kite::AssetLintReport repClean = Kite::AssetLinter::LintProject(projPath, lintOpts);
            ok &= Check(!hasDiagCode(repClean, "N001"), "Freshly cooked .kitenav must have zero N001");
            ok &= Check(!hasDiagCode(repClean, "N002"), "Freshly cooked .kitenav must have zero N002");
            ok &= Check(hasDiagCode(repClean, "N003"), "Out-of-bounds NavLink must emit N003");

            // Case 3: Split-hash ExternalProvider immunity vs scene staleness
            // Bake with external provider hash set while preserving SceneGeometryHash & ConfigAndLinksHash -> zero N002!
            NavMeshAssetData assetWithExt;
            std::string dErr;
            ok &= Check(NavMeshSerializer::DeserializeFromKTDC(cooked.CookedBytes, assetWithExt, &dErr),
                        "Deserializing cooked KTDC for split-hash test must succeed");
            assetWithExt.Meta.Flags |= kNavMetaFlag_HasExternalProviders;
            assetWithExt.Meta.ExternalProviderHash = 0xCAFEBABE12345678ull;
            std::vector<uint8_t> extBytes;
            ok &= Check(NavMeshSerializer::SerializeToKTDC(assetWithExt, extBytes, &dErr),
                        "Reserializing KTDC with ExternalProviderHash must succeed");
            ok &= Check(Kite::FileSystem::WriteBinaryFileAtomically(navPath, extBytes.data(), extBytes.size()),
                        "Overwriting .kitenav with ExternalProviderHash must succeed");

            const Kite::AssetLintReport repExtOnly = Kite::AssetLinter::LintProject(projPath, lintOpts);
            ok &= Check(!hasDiagCode(repExtOnly, "N002"),
                        "ExternalProviderHash difference alone must NOT trigger false N002");

            // Corrupt SceneGeometryHash -> MUST trigger N002
            assetWithExt.Meta.SceneGeometryHash ^= 0x1234ull;
            std::vector<uint8_t> staleBytes;
            ok &= Check(NavMeshSerializer::SerializeToKTDC(assetWithExt, staleBytes, &dErr),
                        "Serializing stale SceneGeometryHash KTDC must succeed");
            ok &= Check(Kite::FileSystem::WriteBinaryFileAtomically(navPath, staleBytes.data(), staleBytes.size()),
                        "Writing stale KTDC must succeed");

            const Kite::AssetLintReport repStale = Kite::AssetLinter::LintProject(projPath, lintOpts);
            ok &= Check(hasDiagCode(repStale, "N002"), "Stale SceneGeometryHash must emit N002");

            // Case 4: Scene with kite.terrain/Terrain and HasExternalProviders==0 -> MUST trigger N001
            std::string scText = Kite::FileSystem::ReadTextFile(scenePath);
            scText += "    kite.terrain/Terrain:\n      Elevation: 0\n";
            ok &= Check(Kite::FileSystem::WriteIdentifiedTextFile(scenePath, scText),
                        "Appending kite.terrain/Terrain section to test scene must succeed");
            ok &= Check(Kite::FileSystem::WriteBinaryFileAtomically(
                            navPath, cooked.CookedBytes.data(), cooked.CookedBytes.size()),
                        "Restoring .kitenav without HasExternalProviders flag must succeed");
            const Kite::AssetLintReport repTerrain = Kite::AssetLinter::LintProject(projPath, lintOpts);
            ok &= Check(hasDiagCode(repTerrain, "N001"),
                        "Terrain scene with HasExternalProviders==0 must emit N001");
        }

        return ok;
    }

    bool TestWave1EndToEndCookAndStrictVfsRuntime() {
        std::cout << "[Test] Wave1EndToEndCookAndStrictVfsRuntime...\n";
        bool ok = true;

        namespace fs = std::filesystem;
        const fs::path tempRoot = fs::temp_directory_path() / "kite_m31_b22_e2e";
        std::error_code ec;
        fs::remove_all(tempRoot, ec);
        fs::create_directories(tempRoot / "Assets" / "Prefabs", ec);
        fs::create_directories(tempRoot / "Assets" / "Scenes", ec);
        fs::create_directories(tempRoot / "Export", ec);
        fs::create_directories(tempRoot / "DerivedCache", ec);

        struct TempVfsCleanup {
            fs::path Root;
            fs::path PrevAssetDir = Kite::FileSystem::GetAssetDirectory();
            ~TempVfsCleanup() {
                Kite::FileSystem::SetStrictPackageMode(false);
                Kite::FileSystem::UnmountPackage();
                Kite::FileSystem::SetAssetDirectory(PrevAssetDir);
                std::error_code e;
                fs::remove_all(Root, e);
            }
        } cleanup{ tempRoot };

        Kite::FileSystem::SetAssetDirectory(tempRoot / "Assets");

        // 1. Save a Prefab with a walkable floor slab + EditorOnly child
        const fs::path prefabPath = tempRoot / "Assets" / "Prefabs" / "FloorSlab.kiteasset";
        {
            Kite::Scene pfScene;
            Kite::Entity root = pfScene.CreateEntity("SlabRoot");
            root.AddComponent<Kite::TransformComponent>();
            Kite::Entity walkable = pfScene.CreateEntity("SlabBox");
            walkable.AddComponent<Kite::TransformComponent>();
            auto& wc = walkable.AddComponent<Kite::CollisionShape3D>();
            wc.ShapeType = Kite::CollisionShapeType::Box;
            wc.HalfExtent = glm::vec3{ 12.0f, 0.25f, 12.0f };
            walkable.SetParent(root, false);

            Kite::Entity eo = pfScene.CreateEntity("EditorOnlyVolumeBlocker");
            eo.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f, 1.0f, 0.0f });
            auto& eoc = eo.AddComponent<Kite::CollisionShape3D>();
            eoc.ShapeType = Kite::CollisionShapeType::Box;
            eoc.HalfExtent = glm::vec3{ 4.0f, 2.0f, 4.0f };
            pfScene.SetEntityEditorOnly(eo, true);
            eo.SetParent(root, false);

            ok &= Check(Kite::PrefabSerializer::Serialize(prefabPath, root),
                        "Serializing E2E Prefab asset must succeed");
        }

        // 2. Author scene referencing Prefab + NavMeshVolumeComponent
        const fs::path scenePath = tempRoot / "Assets" / "Scenes" / "Main.kitescene";
        {
            Kite::Scene scene;
            Kite::Entity volEnt = scene.CreateEntity("NavVol");
            volEnt.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f, 1.0f, 0.0f });
            auto& vol = volEnt.AddComponent<Kite::NavMeshVolumeComponent>();
            vol.HalfExtents = glm::vec3{ 16.0f, 6.0f, 16.0f };
            vol.BakedAssetPath = "Nav/E2E.kitenav";

            Kite::Entity pfInst = Kite::PrefabComposer::InstantiatePrefab(
                prefabPath, &scene, nullptr, glm::vec3{ 0.0f, -0.25f, 0.0f });
            ok &= Check(static_cast<bool>(pfInst), "Instantiating E2E Prefab in scene must succeed");

            ok &= Check(Kite::SceneSerializer(&scene).Serialize(scenePath),
                        "Serializing E2E scene must succeed");
        }

        // 3. Save Project config
        const fs::path projPath = tempRoot / "NavE2E.kiteproj";
        {
            auto proj = std::make_shared<Kite::Project>();
            auto& cfg = proj->GetConfig();
            cfg.Name = "NavE2E";
            cfg.AssetDirectory = "Assets";
            cfg.StartScene = "Scenes/Main.kitescene";
            ok &= Check(Kite::ProjectSerializer(proj).Serialize(projPath),
                        "Saving E2E project must succeed");
        }

        // 4. First Cook -> DerivedCache Miss + NavMeshesCooked >= 1 + KTPK v2 packed
        Kite::CookSettings cs;
        cs.ProjectPath = projPath;
        cs.AssetDirectory = tempRoot / "Assets";
        cs.OutputDirectory = tempRoot / "Export";
        cs.PackageName = "Data.kitepak";
        cs.CookTextures = false;
        cs.BakeMeshesToBinary = false;
        cs.CookPhysicsShapes = false;
        cs.CookNavMeshes = true;
        cs.IncludeShaders = false;
        cs.PrewarmShaders = false;
        cs.CopyExecutables = false;
        cs.RequireScriptsDll = false;
        cs.EnableDerivedCache = true;
        cs.DerivedCacheDirectory = tempRoot / "DerivedCache";
        cs.VerifyStagedPackageIntegrity = true;
        cs.VerifyStagedRuntimeContent = false;

        const Kite::CookResult cook1 = Kite::ProjectCooker::CookProject(cs);
        ok &= Check(cook1.Success, cook1.ErrorMessage.empty() ? "First CookProject must succeed" : cook1.ErrorMessage.c_str());
        ok &= Check(cook1.NavMeshesCooked >= 1u, "First CookProject must cook >= 1 NavMesh");
        ok &= Check(cook1.DerivedCacheMisses >= 1u, "First CookProject must record DerivedCache miss");
        ok &= Check(cook1.VerifiedPackageIntegrity, "KTPK v2 package integrity check must pass");

        // 5. Second Cook -> DerivedCache Hit
        const Kite::CookResult cook2 = Kite::ProjectCooker::CookProject(cs);
        ok &= Check(cook2.Success, "Second CookProject must succeed");
        ok &= Check(cook2.NavMeshesCooked >= 1u, "Second CookProject must pack >= 1 NavMesh");
        ok &= Check(cook2.DerivedCacheHits >= 1u, "Second CookProject must hit DerivedCache for unchanged NavMesh");

        // 6. Strict VFS mount & zero-Recast-bake Scene::OnRuntimeStart -> FindPath
        Kite::FileSystem::SetAssetDirectory(tempRoot / "MissingNonExistentDiskAssets");
        ok &= Check(Kite::FileSystem::MountPackage(cook2.PackagePath),
                    "FileSystem::MountPackage must succeed on cooked Data.kitepak");
        Kite::FileSystem::SetStrictPackageMode(true);

        const std::string vfsSceneText = Kite::FileSystem::ReadTextFile("Scenes/Main.kitescene");
        ok &= Check(!vfsSceneText.empty(), "Strict VFS must read Scenes/Main.kitescene from KTPK package");

        Kite::Scene runtimeScene;
        ok &= Check(Kite::SceneSerializer(&runtimeScene).DeserializeFromString(vfsSceneText),
                    "Deserializing scene from VFS text must succeed");

        runtimeScene.OnRuntimeStart(nullptr);
        ok &= Check(runtimeScene.GetNavigationWorld() != nullptr &&
                        runtimeScene.GetNavigationWorld()->GetMountedVolumeCount() == 1u,
                    "Scene::OnRuntimeStart in Strict VFS mode must mount pre-cooked .kitenav from KTPK");

        const NavPathResult pathRes = runtimeScene.GetNavigationWorld()->FindPath(
            0u, glm::vec3{ -8.0f, 0.0f, -8.0f }, glm::vec3{ +8.0f, 0.0f, +8.0f });
        ok &= Check(pathRes.Status == NavPathStatus::Success && pathRes.Points.size() >= 2u,
                    "FindPath on Strict-VFS mounted .kitenav (with pruned EditorOnly blocker) must succeed");

        runtimeScene.OnRuntimeStop(nullptr);
        return ok;
    }

    bool TestClosedLoopPhysicsSteeringAndPawnArbitration() {
        std::cout << "[Test] ClosedLoopPhysicsSteeringAndPawnArbitration...\n";
        bool ok = true;

        const bool initializedHere = !Kite::PhysicsEngine::IsInitialized();
        if (initializedHere) {
            Kite::PhysicsEngine::Init();
        }
        struct PhysicsGuard {
            bool ShouldShutdown = false;
            ~PhysicsGuard() {
                if (ShouldShutdown && Kite::PhysicsEngine::IsInitialized()) {
                    Kite::PhysicsEngine::Shutdown();
                }
            }
        } physGuard{ initializedHere };

        Kite::PhysicsSettings pSettings;
        pSettings.DeterministicSimulation = true;
        Kite::PhysicsScene physicsScene(pSettings);

        Kite::Scene scene;
        Kite::Entity volEnt = scene.CreateEntity("NavVol");
        volEnt.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f, 1.0f, 0.0f });
        auto& vol = volEnt.AddComponent<Kite::NavMeshVolumeComponent>();
        vol.HalfExtents = glm::vec3{ 16.0f, 6.0f, 16.0f };
        vol.EnableDynamicObstacles = true;

        Kite::Entity floorEnt = scene.CreateEntity("PhysicsFloor");
        floorEnt.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f, -0.5f, 0.0f });
        floorEnt.AddComponent<Kite::RigidBody3D>().MotionType = Kite::BodyMotionType::Static;
        auto& floorCol = floorEnt.AddComponent<Kite::CollisionShape3D>();
        floorCol.ShapeType = Kite::CollisionShapeType::Box;
        floorCol.HalfExtent = glm::vec3{ 15.0f, 0.5f, 15.0f };

        scene.PropagateEntityState();
        scene.UpdateWorldTransforms();

        std::string bakeErr;
        ok &= Check(Kite::SceneNavigationBridge::BakeVolumeSync(scene, static_cast<entt::entity>(volEnt), &bakeErr),
                    "BakeVolumeSync for closed-loop physics test must succeed");

        Kite::Entity ccAgent = scene.CreateEntity("CrowdCharacter");
        ccAgent.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f, 0.25f, 0.0f });
        ccAgent.AddComponent<Kite::CharacterControllerComponent>();
        auto& ccPawn = ccAgent.AddComponent<Kite::PawnControlInputComponent>();
        auto& ccNav = ccAgent.AddComponent<Kite::NavAgentComponent>();
        ccNav.DriveMode = static_cast<uint32_t>(Kite::NavAgentDriveMode::CharacterControllerInput);
        ccNav.Speed = 4.0f;
        ccNav.Acceleration = 20.0f;
        ccNav.YieldToPawnInput = true;
        ccNav.RepathDeviationThreshold = 0.75f;

        Kite::Entity rmAgent = scene.CreateEntity("RootMotionCharacter");
        rmAgent.AddComponent<Kite::TransformComponent>(glm::vec3{ -2.0f, 0.25f, -3.0f });
        auto& rmCtrl = rmAgent.AddComponent<Kite::CharacterControllerComponent>();
        rmCtrl.MoveDirection = glm::vec3{ 0.0f };
        auto& rmNav = rmAgent.AddComponent<Kite::NavAgentComponent>();
        rmNav.DriveMode = static_cast<uint32_t>(Kite::NavAgentDriveMode::RootMotion);
        rmNav.Speed = 4.0f;

        scene.OnRuntimeStart(&physicsScene);
        ok &= Check(ccAgent.GetComponent<Kite::CharacterControllerComponent>().RuntimeController != nullptr,
                    "CharacterControllerComponent must create Jolt RuntimeController on start");

        ccAgent.GetComponent<Kite::NavAgentComponent>().HasDestination = true;
        ccAgent.GetComponent<Kite::NavAgentComponent>().Destination = glm::vec3{ 6.0f, 0.0f, 0.0f };
        rmAgent.GetComponent<Kite::NavAgentComponent>().HasDestination = true;
        rmAgent.GetComponent<Kite::NavAgentComponent>().Destination = glm::vec3{ 6.0f, 0.0f, -3.0f };

        bool observedBypassAndSpeed = false;
        const Kite::Timestep dt(1.0f / 60.0f);
        for (int i = 0; i < 45; ++i) {
            scene.ExecuteFixedTick(dt, &physicsScene);
            const auto& c = ccAgent.GetComponent<Kite::CharacterControllerComponent>();
            if (c.DesiredSpeedOverride >= 0.0f && c.BypassLocomotionRamp) {
                observedBypassAndSpeed = true;
            }
            // RootMotion entity must NOT have crowd overwrite its MoveDirection
            const auto& r = rmAgent.GetComponent<Kite::CharacterControllerComponent>();
            ok &= Check(glm::length(r.MoveDirection) < 1e-4f && r.DesiredSpeedOverride < 0.0f,
                        "RootMotion drive mode must not overwrite CharacterControllerComponent MoveDirection");
        }

        const glm::vec3 posAfterAuto = ccAgent.GetComponent<Kite::TransformComponent>().Translation;
        ok &= Check(observedBypassAndSpeed, "Crowd steering must set DesiredSpeedOverride and BypassLocomotionRamp");
        ok &= Check(posAfterAuto.x > 1.2f, "Closed-loop physics CharacterController must advance in +X under Crowd steering");

        // Active PawnControlInput must override crowd via YieldToPawnInput and reset overrides
        ccPawn.MoveAxis = glm::vec2{ -1.0f, 0.0f };
        for (int i = 0; i < 15; ++i) {
            scene.ExecuteFixedTick(dt, &physicsScene);
        }
        const auto& pawnOwnedCtrl = ccAgent.GetComponent<Kite::CharacterControllerComponent>();
        ok &= Check(pawnOwnedCtrl.DesiredSpeedOverride < 0.0f && !pawnOwnedCtrl.BypassLocomotionRamp,
                    "Active PawnControlInputComponent must claim steering and reset DesiredSpeedOverride/BypassLocomotionRamp");
        ok &= Check(ccAgent.GetComponent<Kite::TransformComponent>().Translation.x < posAfterAuto.x,
                    "Active pawn reverse input (-X) must push CharacterController backward");

        // Release pawn input -> SyncAgentsFromPhysics keeps dtCrowd synced with physics controller and resumes path
        ccPawn.MoveAxis = glm::vec2{ 0.0f };
        scene.ExecuteFixedTick(dt, &physicsScene);

        const glm::vec3 physAfterPawn = ccAgent.GetComponent<Kite::TransformComponent>().Translation;
        const auto& syncedState = ccAgent.GetComponent<Kite::NavAgentComponent>().LastState;
        ok &= Check(syncedState.Active && glm::distance(glm::vec2{ syncedState.Position.x, syncedState.Position.z },
                                                        glm::vec2{ physAfterPawn.x, physAfterPawn.z }) < 0.5f,
                    "SyncAgentsFromPhysics must keep dtCrowdAgent synced with authoritative physics controller");

        for (int i = 0; i < 30; ++i) {
            scene.ExecuteFixedTick(dt, &physicsScene);
        }
        ok &= Check(ccAgent.GetComponent<Kite::TransformComponent>().Translation.x > physAfterPawn.x + 0.5f,
                    "Crowd must cleanly resume driving CharacterController in +X after pawn input releases");

        scene.OnRuntimeStop(&physicsScene);
        return ok;
    }

    bool TestM22DormancyThrottlingAndSceneEventBus() {
        std::cout << "[Test] M22DormancyThrottlingAndSceneEventBus...\n";
        bool ok = true;

        const bool initializedHere = !Kite::PhysicsEngine::IsInitialized();
        if (initializedHere) {
            Kite::PhysicsEngine::Init();
        }
        struct PhysicsGuard {
            bool ShouldShutdown = false;
            ~PhysicsGuard() {
                if (ShouldShutdown && Kite::PhysicsEngine::IsInitialized()) {
                    Kite::PhysicsEngine::Shutdown();
                }
            }
        } physGuard{ initializedHere };

        Kite::PhysicsSettings pSettings;
        pSettings.DeterministicSimulation = true;
        Kite::PhysicsScene physicsScene(pSettings);

        Kite::Scene scene;
        Kite::SimulationScaleSettings scaleCfg;
        scaleCfg.DistanceThresholds = { 8.0f, 16.0f, 24.0f };
        scaleCfg.EnterHysteresis = 0.5f;
        scaleCfg.ExitHysteresis = 0.5f;
        scaleCfg.MinimumResidenceTicks = 1u;
        scaleCfg.NearIntervalTicks = 2u;
        scaleCfg.FarIntervalTicks = 5u;
        ok &= Check(scene.SetSimulationScaleSettings(scaleCfg), "Configuring M22 SimulationScaleSettings must succeed");

        Kite::Entity observerPawn = scene.CreateEntity("ObserverPawn");
        observerPawn.AddComponent<Kite::TransformComponent>(glm::vec3{ -2.0f, 0.25f, 0.0f });
        Kite::Entity observerCtrl = scene.CreateEntity("ObserverController");
        observerCtrl.AddComponent<Kite::TransformComponent>();
        auto& pcc = observerCtrl.AddComponent<Kite::PlayerControllerComponent>();
        pcc.PossessedPawnUUID = observerPawn.GetUUID();
        pcc.AutoPossessOnStart = true;

        Kite::Entity volEnt = scene.CreateEntity("NavVol");
        volEnt.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f, 1.0f, 0.0f });
        auto& vol = volEnt.AddComponent<Kite::NavMeshVolumeComponent>();
        vol.HalfExtents = glm::vec3{ 20.0f, 6.0f, 20.0f };

        // Two disconnected floor slabs connected ONLY via an Off-Mesh NavLinkComponent
        // FloorA X=[-9.5, -0.5], FloorB X=[+1.5, +10.5]; endpoints at -1.5 and +2.5 sit safely inside eroded navmesh
        Kite::Entity floorA = scene.CreateEntity("FloorA");
        floorA.AddComponent<Kite::TransformComponent>(glm::vec3{ -5.0f, -0.5f, 0.0f });
        floorA.AddComponent<Kite::RigidBody3D>().MotionType = Kite::BodyMotionType::Static;
        auto& colA = floorA.AddComponent<Kite::CollisionShape3D>();
        colA.ShapeType = Kite::CollisionShapeType::Box;
        colA.HalfExtent = glm::vec3{ 4.5f, 0.5f, 6.0f };

        Kite::Entity floorB = scene.CreateEntity("FloorB");
        floorB.AddComponent<Kite::TransformComponent>(glm::vec3{ +6.0f, -0.5f, 0.0f });
        floorB.AddComponent<Kite::RigidBody3D>().MotionType = Kite::BodyMotionType::Static;
        auto& colB = floorB.AddComponent<Kite::CollisionShape3D>();
        colB.ShapeType = Kite::CollisionShapeType::Box;
        colB.HalfExtent = glm::vec3{ 4.5f, 0.5f, 6.0f };

        Kite::Entity jumpLink = scene.CreateEntity("BridgeLink");
        jumpLink.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.5f, 0.0f, 0.0f });
        auto& lnk = jumpLink.AddComponent<Kite::NavLinkComponent>();
        lnk.StartOffset = glm::vec3{ -2.0f, 0.0f, 0.0f };
        lnk.EndOffset = glm::vec3{ +2.0f, 0.0f, 0.0f };
        lnk.Radius = 0.75f;
        lnk.Bidirectional = true;

        scene.PropagateEntityState();
        scene.UpdateWorldTransforms();

        std::string bakeErr;
        ok &= Check(Kite::SceneNavigationBridge::BakeVolumeSync(scene, static_cast<entt::entity>(volEnt), &bakeErr),
                    "BakeVolumeSync with two islands + NavLink must succeed");

        int pathCompleteCount = 0;
        int pathFailedCount = 0;
        int linkEnteredCount = 0;
        scene.GetEventBus().Subscribe("Navigation.PathComplete", Kite::UUID(101), [&](const Kite::SceneEvent&) { ++pathCompleteCount; });
        scene.GetEventBus().Subscribe("Navigation.PathFailed", Kite::UUID(102), [&](const Kite::SceneEvent&) { ++pathFailedCount; });
        scene.GetEventBus().Subscribe("Navigation.OffMeshLinkEntered", Kite::UUID(103), [&](const Kite::SceneEvent&) { ++linkEnteredCount; });

        // Agent 1: TransformOnly crossing the Off-Mesh Link to reach FloorB -> triggers OffMeshLinkEntered + PathComplete
        Kite::Entity linkRunner = scene.CreateEntity("LinkRunner");
        linkRunner.AddComponent<Kite::TransformComponent>(glm::vec3{ -2.5f, 0.0f, 0.0f });
        auto& lrNav = linkRunner.AddComponent<Kite::NavAgentComponent>();
        lrNav.DriveMode = static_cast<uint32_t>(Kite::NavAgentDriveMode::TransformOnly);
        lrNav.Speed = 6.0f;
        lrNav.Acceleration = 30.0f;
        lrNav.StoppingDistance = 0.5f;

        // Agent 2: CharacterControllerInput + M22 SimulationPolicyComponent
        Kite::Entity scaledAgent = scene.CreateEntity("M22ScaledAgent");
        scaledAgent.AddComponent<Kite::TransformComponent>(glm::vec3{ -4.0f, 0.25f, +2.0f });
        scaledAgent.AddComponent<Kite::CharacterControllerComponent>();
        auto& policy = scaledAgent.AddComponent<Kite::SimulationPolicyComponent>();
        policy.OptIn = true;
        policy.AllowThrottle = true;
        policy.AllowDormancy = true;
        policy.AllowPhysicsDetachment = true;
        auto& saNav = scaledAgent.AddComponent<Kite::NavAgentComponent>();
        saNav.DriveMode = static_cast<uint32_t>(Kite::NavAgentDriveMode::CharacterControllerInput);
        saNav.Speed = 2.0f;
        saNav.Acceleration = 15.0f;

        scene.OnRuntimeStart(&physicsScene);

        lrNav.HasDestination = true;
        lrNav.Destination = glm::vec3{ +4.0f, 0.0f, 0.0f };
        saNav.HasDestination = true;
        saNav.Destination = glm::vec3{ -1.5f, 0.0f, +2.0f };

        const Kite::Timestep dt(1.0f / 60.0f);
        for (int i = 0; i < 180 && pathCompleteCount == 0; ++i) {
            scene.ExecuteFixedTick(dt, &physicsScene);
        }
        ok &= Check(linkEnteredCount >= 1, "Crossing NavLink must emit Navigation.OffMeshLinkEntered");
        ok &= Check(pathCompleteCount >= 1, "Reaching destination must emit Navigation.PathComplete");

        // Trigger PathFailed with unreachable destination outside volume
        linkRunner.GetComponent<Kite::NavAgentComponent>().HasDestination = true;
        linkRunner.GetComponent<Kite::NavAgentComponent>().Destination = glm::vec3{ 500.0f, 0.0f, 500.0f };
        scene.ExecuteFixedTick(dt, &physicsScene);
        ok &= Check(pathFailedCount >= 1, "Requesting unreachable off-mesh target must emit Navigation.PathFailed");

        // Verify Far tier repath interval throttling (distance ~20m from observer -> IntervalTicks == 5)
        const glm::vec3 agentPosNow = scaledAgent.GetComponent<Kite::TransformComponent>().Translation;
        saNav.HasDestination = true;
        saNav.Destination = glm::vec3{ -8.5f, 0.0f, +2.0f };
        saNav.Speed = 0.5f;
        scene.SetLocalTransform(static_cast<entt::entity>(observerPawn),
                                glm::vec3{ agentPosNow.x - 20.0f, 0.25f, agentPosNow.z },
                                observerPawn.GetComponent<Kite::TransformComponent>().Rotation,
                                glm::vec3{ 1.0f });
        for (int i = 0; i < 6; ++i) {
            scene.ExecuteFixedTick(dt, &physicsScene);
        }
        const auto farDec = scene.GetSimulationDecision(static_cast<entt::entity>(scaledAgent));
        ok &= Check(farDec.Tier == Kite::SimulationTier::Far && farDec.IntervalTicks == 5u,
                    "M22 observer at ~20m must place agent in Far tier (IntervalTicks=5)");

        int repathChanges = 0;
        uint64_t prevRepathTick = saNav.LastRepathTick;
        for (int i = 0; i < 12; ++i) {
            scene.ExecuteFixedTick(dt, &physicsScene);
            if (saNav.LastRepathTick != prevRepathTick) {
                ++repathChanges;
                prevRepathTick = saNav.LastRepathTick;
            }
        }
        ok &= Check(repathChanges >= 2 && repathChanges <= 3,
                    "M22 Far tier (IntervalTicks=5) must throttle periodic repaths over 12 ticks");

        // Push observer > 24m -> Dormant tier -> O(1) dtCrowd detach & CharacterController detachment
        scene.SetLocalTransform(static_cast<entt::entity>(observerPawn),
                                glm::vec3{ agentPosNow.x - 200.0f, 0.25f, agentPosNow.z },
                                observerPawn.GetComponent<Kite::TransformComponent>().Rotation,
                                glm::vec3{ 1.0f });
        for (int i = 0; i < 6; ++i) {
            scene.ExecuteFixedTick(dt, &physicsScene);
        }
        ok &= Check(scene.IsSimulationDormant(static_cast<entt::entity>(scaledAgent)),
                    "Observer beyond Dormant threshold must transition agent to Dormant");
        ok &= Check(saNav.DormantDetached && saNav.CrowdHandle == kInvalidCrowdAgentHandle,
                    "Dormant agent must be detached from dtCrowd (O(1) handle invalid)");
        ok &= Check(saNav.HasDestination, "Dormant agent must retain authored Destination intent");
        const auto& dormantCc = scaledAgent.GetComponent<Kite::CharacterControllerComponent>();
        ok &= Check(glm::length(dormantCc.MoveDirection) < 1e-5f && dormantCc.DesiredSpeedOverride < 0.0f &&
                        dormantCc.RuntimeController && !dormantCc.RuntimeController->IsEnabledInSimulation(),
                    "Dormancy must zero CharacterController steering and detach runtime physics controller");

        // Wake observer back near agent -> reattach to dtCrowd & re-enable physics controller
        scene.SetLocalTransform(static_cast<entt::entity>(observerPawn),
                                glm::vec3{ agentPosNow.x, 0.25f, agentPosNow.z },
                                observerPawn.GetComponent<Kite::TransformComponent>().Rotation,
                                glm::vec3{ 1.0f });
        for (int i = 0; i < 6; ++i) {
            scene.ExecuteFixedTick(dt, &physicsScene);
        }
        ok &= Check(!scene.IsSimulationDormant(static_cast<entt::entity>(scaledAgent)),
                    "Returning observer must wake agent from Dormancy");
        ok &= Check(!saNav.DormantDetached && saNav.CrowdHandle != kInvalidCrowdAgentHandle,
                    "Waking agent must reattach cleanly to dtCrowd");
        ok &= Check(scene.GetNavigationWorld()->GetActiveCrowdAgentCount() >= 1u,
                    "Active crowd agent count must restore after wake");
        ok &= Check(dormantCc.RuntimeController->IsEnabledInSimulation(),
                    "Waking agent must re-enable CharacterController physics simulation");

        scene.OnRuntimeStop(&physicsScene);
        return ok;
    }

    static_assert(Kite::KITE_SCRIPT_ABI_VERSION == 5, "Script ABI v5 must remain unchanged");

    class TestNavScript final : public Kite::ScriptableEntity {
    public:
        Kite::Navigation::NavPathResult QueryPath(const glm::vec3& a, const glm::vec3& b) const {
            return FindNavPath(a, b);
        }
        Kite::Navigation::NavRaycastHit QueryRay(const glm::vec3& a, const glm::vec3& b) const {
            return RaycastNavMesh(a, b);
        }
        Kite::Navigation::NavPointSample QueryPoint(const glm::vec3& p) const {
            return SampleNavMeshPoint(p);
        }
        bool GoTo(const glm::vec3& dst) { return SetNavDestination(dst); }
        bool Halt() { return StopNavAgent(); }
        Kite::Navigation::NavCrowdAgentState QueryState() const { return GetNavAgentState(); }
    };

    bool TestScriptableEntityNavHelpers() {
        std::cout << "[Test] ScriptableEntityNavHelpers...\n";
        bool ok = true;

        Kite::Scene scene;
        auto volEnt = scene.CreateEntity("ScriptVol");
        volEnt.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f, 1.0f, 0.0f });
        auto& vol = volEnt.AddComponent<Kite::NavMeshVolumeComponent>();
        vol.HalfExtents = glm::vec3{ 16.0f, 6.0f, 16.0f };

        auto floor = scene.CreateEntity("Floor");
        floor.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f, -0.5f, 0.0f });
        floor.AddComponent<Kite::RigidBody3D>().MotionType = Kite::BodyMotionType::Static;
        auto& col = floor.AddComponent<Kite::CollisionShape3D>();
        col.ShapeType = Kite::CollisionShapeType::Box;
        col.HalfExtent = glm::vec3{ 12.0f, 0.5f, 12.0f };

        auto agentEnt = scene.CreateEntity("ScriptAgent");
        agentEnt.AddComponent<Kite::TransformComponent>(glm::vec3{ -4.0f, 0.0f, 0.0f });
        auto& ag = agentEnt.AddComponent<Kite::NavAgentComponent>();
        ag.DriveMode = static_cast<uint32_t>(Kite::NavAgentDriveMode::TransformOnly);
        ag.Speed = 5.0f;
        ag.Acceleration = 25.0f;

        scene.PropagateEntityState();
        scene.UpdateWorldTransforms();

        std::string bakeErr;
        ok &= Check(Kite::SceneNavigationBridge::BakeVolumeSync(scene, static_cast<entt::entity>(volEnt), &bakeErr),
                    "BakeVolumeSync for ScriptableEntity test must succeed");

        scene.OnRuntimeStart(nullptr);
        scene.ExecuteFixedTick(0.016f, nullptr);

        TestNavScript script;
        script.SetEntity(agentEnt);

        const auto path = script.QueryPath({ -4.0f, 0.0f, 0.0f }, { +4.0f, 0.0f, 0.0f });
        ok &= Check(path.Status == Kite::Navigation::NavPathStatus::Success && path.Points.size() >= 2u,
                    "ScriptableEntity::FindNavPath returns valid path");

        const auto hit = script.QueryRay({ -4.0f, 0.0f, 0.0f }, { +4.0f, 0.0f, 0.0f });
        ok &= Check(!hit.Hit && hit.T >= 0.99f,
                    "ScriptableEntity::RaycastNavMesh succeeds cleanly");

        const auto sample = script.QueryPoint({ 0.0f, 1.5f, 0.0f });
        ok &= Check(sample.Valid && std::abs(sample.Position.y) < 0.5f,
                    "ScriptableEntity::SampleNavMeshPoint snaps onto walkable surface");

        ok &= Check(script.GoTo({ +5.0f, 0.0f, 0.0f }),
                    "ScriptableEntity::SetNavDestination succeeds");
        for (int s = 0; s < 5; ++s) {
            scene.ExecuteFixedTick(0.02f, nullptr);
        }
        const auto movingState = script.QueryState();
        ok &= Check(movingState.Active && movingState.HasTarget &&
                    glm::length(movingState.Velocity) > 0.1f,
                    "ScriptableEntity::GetNavAgentState reports active movement toward target");

        ok &= Check(script.Halt(), "ScriptableEntity::StopNavAgent succeeds");
        const auto stoppedState = script.QueryState();
        ok &= Check(!ag.HasDestination && !stoppedState.HasTarget,
                    "ScriptableEntity::StopNavAgent clears agent destination and DetourCrowd target");

        scene.OnRuntimeStop();
        return ok;
    }

} // namespace

int main() {
    bool ok = true;

    ok &= TestRecastPolyRef64AndCoreLZ4Roundtrip();
    ok &= TestGeometryBuilderQuantizationAndSplitHashes();
    ok &= TestMultiAgentBakeAndWorkerCountDeterminism();
    ok &= TestAsyncBakeCancelSafety();
    ok &= TestKTDCNavmRoundtripAndCorruptRejection();
    ok &= TestDynamicObstacleCarvingAndRebuildBudget();
    ok &= TestMultiVolumePriorityAndCrowdSteering();
    ok &= TestDualWalkableAdaptersLiveVsCookerParity();
    ok &= TestAssetLinterNavRulesN001ToN004();
    ok &= TestWave1EndToEndCookAndStrictVfsRuntime();
    ok &= TestClosedLoopPhysicsSteeringAndPawnArbitration();
    ok &= TestM22DormancyThrottlingAndSceneEventBus();
    ok &= TestScriptableEntityNavHelpers();

    Kite::JobSystem::Shutdown();
    Kite::MemoryTelemetryRegistry::Get().Shutdown();

    if (!ok) {
        std::cerr << "KiteNavigationCoreTests: FAIL\n";
        return 1;
    }
    std::cout << "KiteNavigationCoreTests: PASS\n";
    return 0;
}
