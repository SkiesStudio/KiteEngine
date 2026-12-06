#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Package.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SceneSpatialGrid.hpp>
#include <Kite/WorldPartition.hpp>
#include <Kite/WorldPartitionContainer.hpp>
#include <Kite/WorldPartitionSystem.hpp>

#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainContainer.hpp>
#include <KiteTerrain/TerrainStreamPager.hpp>
#include <KiteTerrain/TerrainWorldGrid.hpp>

#include <glm/glm.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

namespace {

bool Check(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        return false;
    }
    return true;
}

const char* CurrentBuildConfig() noexcept {
#ifdef NDEBUG
    return "Release";
#else
    return "Debug";
#endif
}

struct StrictModePackageGuard {
    ~StrictModePackageGuard() {
        Kite::FileSystem::SetStrictPackageMode(false);
        Kite::FileSystem::UnmountPackage();
    }
};

struct HelperWave0Plugin {
    static constexpr const char* kPluginId = "kite.test.m43wave0helper";
    static constexpr const char* kModuleName = "M43Wave0Helper";
    inline static std::uint64_t s_Owner = 0u;
    inline static const Kite::SDK::RuntimeServices* s_Runtime = nullptr;
    inline static const Kite::SDK::AssetIOService* s_AssetIO = nullptr;
    inline static const Kite::SDK::WorldQueryService* s_WorldQuery = nullptr;

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        if (!host || !host->get_service) return false;
        s_Owner = host->owner_id;
        s_Runtime = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, Kite::SDK::kRuntimeServicesV1Size));
        s_AssetIO = static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data, Kite::SDK::AssetIOServiceId, sizeof(Kite::SDK::AssetIOService)));
        s_WorldQuery = static_cast<const Kite::SDK::WorldQueryService*>(
            host->get_service(host->user_data, Kite::SDK::WorldQueryServiceId, sizeof(Kite::SDK::WorldQueryService)));
        return s_Runtime != nullptr && s_AssetIO != nullptr && s_WorldQuery != nullptr;
    }

    static void StopPlugin() noexcept {
        s_Runtime = nullptr;
        s_AssetIO = nullptr;
        s_WorldQuery = nullptr;
        s_Owner = 0u;
    }
};

bool LoadHelperPlugin(Kite::PluginServiceSession& session,
                      Kite::PluginRuntime::RegistrationRegistry& registry,
                      Kite::PluginRuntime::NativePlugin& outPlugin) {
    Kite::PluginRuntime::StaticModule mod{};
    mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* {
        static const Kite::PluginRuntime::PluginDescriptor desc{
            sizeof(Kite::PluginRuntime::PluginDescriptor),
            Kite::PluginRuntime::kPluginAbiVersion,
            HelperWave0Plugin::kPluginId,
            HelperWave0Plugin::kModuleName,
            CurrentBuildConfig(),
            KiteRuntimeHost_SdkFingerprint(),
            KiteRuntimeHost_ToolchainFingerprint()
        };
        return &desc;
    };
    mod.Start = &HelperWave0Plugin::StartPlugin;
    mod.Stop = &HelperWave0Plugin::StopPlugin;

    Kite::PluginRuntime::LoadRequest req{};
    req.Expected.PluginId = HelperWave0Plugin::kPluginId;
    req.Expected.ModuleName = HelperWave0Plugin::kModuleName;
    req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
    req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
    req.Expected.Configuration = CurrentBuildConfig();
    req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
    req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
    session.Attach(req);

    std::string diag;
    return outPlugin.LoadStatic(req, mod, registry, diag);
}

std::uint64_t QueryWorldPartitionGauge() {
    const auto snap = Kite::MemoryTelemetryRegistry::Get().GetSnapshot();
    for (const auto& dom : snap.Domains) {
        if (dom.Name == "WorldPartitionCells") {
            return dom.CurrentBytes;
        }
    }
    return 0ull;
}

bool Test_TransformLWCSerializationSpatialGridAndPhysics(
    Kite::PluginServiceSession& session,
    Kite::PluginRuntime::RegistrationRegistry& registry) {
    std::cout << "[Test] M43-A0.1 LWC Double Transforms, Serialization, SpatialGrid, WorldQuery v4 & Physics...\n";
    bool ok = true;

    Kite::PluginRuntime::NativePlugin helperPlugin;
    ok &= Check(LoadHelperPlugin(session, registry, helperPlugin), "Load HelperWave0Plugin for WorldQuery v4");
    const auto* worldQuery = HelperWave0Plugin::s_WorldQuery;
    const std::uint64_t owner = HelperWave0Plugin::s_Owner;
    ok &= Check(worldQuery != nullptr &&
                    worldQuery->GetWorldOriginD != nullptr &&
                    worldQuery->SampleTerrainSurfaceD != nullptr &&
                    worldQuery->RegisterTerrainSurfaceProviderD != nullptr,
                "WorldQueryService v4 double-precision APIs must resolve");
    if (!ok) return false;

    Kite::Scene scene;
    const glm::dvec3 originD(100000.0, 0.0, -100000.0);
    scene.SetWorldOrigin(originD);

    Kite::Entity parent = scene.CreateEntity("LwcParent");
    const glm::dvec3 parentPosD(100000.125, 42.5, -99999.875);
    parent.GetComponent<Kite::TransformComponent>().SetTranslationD(parentPosD);

    Kite::Entity child = scene.CreateEntity("LwcChild");
    const glm::dvec3 childLocalD(1.25, -2.5, 0.75);
    child.GetComponent<Kite::TransformComponent>().SetTranslationD(childLocalD);
    scene.SetParent(child, parent, false);

    scene.UpdateWorldTransforms();

    const glm::dvec3 parentWorldD = parent.GetComponent<Kite::TransformComponent>().GetWorldTranslationD();
    const glm::dvec3 childWorldD = child.GetComponent<Kite::TransformComponent>().GetWorldTranslationD();
    const glm::dvec3 expectedChildWorldD = parentPosD + childLocalD;
    ok &= Check(glm::length(parentWorldD - parentPosD) < 1e-6,
                "Parent WorldTranslationD preserves +/-100km precision");
    ok &= Check(glm::length(childWorldD - expectedChildWorldD) < 1e-6,
                "Child WorldTranslationD preserves hierarchy sum at +/-100km");

    // Roundtrip serialization
    Kite::SceneSerializer ser(&scene);
    const std::string serialized = ser.SerializeToString();
    ok &= Check(!serialized.empty(), "SerializeToString succeeds for LWC scene");

    {
        Kite::Scene restored;
        Kite::SceneSerializer deser(&restored);
        ok &= Check(deser.DeserializeFromString(serialized), "DeserializeFromString succeeds for LWC scene");
        restored.UpdateWorldTransforms();

        Kite::Entity restoredParent = restored.GetEntityByUUID(parent.GetUUID());
        ok &= Check(static_cast<bool>(restoredParent), "Restored LwcParent entity found");
        if (restoredParent) {
            const auto& tc = restoredParent.GetComponent<Kite::TransformComponent>();
            ok &= Check(tc.UseDoubleTranslation, "Restored TransformComponent keeps UseDoubleTranslation=true");
            ok &= Check(glm::length(tc.GetLocalTranslationD() - parentPosD) < 1e-6,
                        "Restored LocalTranslationD matches +/-100km value within 1e-6");
            ok &= Check(glm::length(tc.GetWorldTranslationD() - parentPosD) < 1e-6,
                        "Restored WorldTranslationD matches +/-100km value within 1e-6");
        }
    }

    // Legacy direct float Translation mutation detection
    {
        Kite::TransformComponent legacyTc;
        legacyTc.SetTranslationD(glm::dvec3(100000.125, 42.5, -99999.875));
        legacyTc.Translation = glm::vec3(10.0f, 2.0f, -5.0f);
        const glm::dvec3 resolvedD = legacyTc.GetLocalTranslationD();
        ok &= Check(glm::length(resolvedD - glm::dvec3(10.0, 2.0, -5.0)) < 1e-4,
                    "GetLocalTranslationD honors direct legacy float Translation mutations");
    }

    // SpatialGrid double-precision QueryRadiusD at +/-100 km
    {
        Kite::SceneSpatialGrid grid(64.0f);
        Kite::SpatialEntity e0{};
        e0.Handle = static_cast<entt::entity>(1u);
        e0.StableID = Kite::UUID(101ull);
        e0.PositionD = glm::dvec3(100000.125, 0.0, -99999.875);
        e0.Position = glm::vec3(e0.PositionD);
        e0.UseDoublePosition = true;
        e0.Bounds = { glm::vec3(-0.5f), glm::vec3(0.5f) };

        Kite::SpatialEntity e1{};
        e1.Handle = static_cast<entt::entity>(2u);
        e1.StableID = Kite::UUID(102ull);
        e1.PositionD = glm::dvec3(100000.625, 0.0, -99999.875);
        e1.Position = glm::vec3(e1.PositionD);
        e1.UseDoublePosition = true;
        e1.Bounds = { glm::vec3(-0.5f), glm::vec3(0.5f) };

        Kite::SpatialEntity eFar{};
        eFar.Handle = static_cast<entt::entity>(3u);
        eFar.StableID = Kite::UUID(103ull);
        eFar.PositionD = glm::dvec3(100200.0, 0.0, -99999.875);
        eFar.Position = glm::vec3(eFar.PositionD);
        eFar.UseDoublePosition = true;
        eFar.Bounds = { glm::vec3(-0.5f), glm::vec3(0.5f) };

        grid.Upsert(e0);
        grid.Upsert(e1);
        grid.Upsert(eFar);

        std::vector<Kite::SpatialEntity> nearby;
        grid.QueryRadiusD(glm::dvec3(100000.25, 0.0, -99999.875), 1.0, nearby);
        ok &= Check(nearby.size() == 2u,
                    "SceneSpatialGrid::QueryRadiusD returns exact 2 neighbors within 1.0m at +/-100km");
    }

    // WorldQuery v4 GetWorldOriginD & RegisterTerrainSurfaceProviderD
    {
        double queriedOrigin[3]{};
        const auto originStatus = worldQuery->GetWorldOriginD(worldQuery->User, owner, scene.GetInstanceId(), queriedOrigin);
        ok &= Check(originStatus == Kite::SDK::WorldQueryStatus::Ok, "WorldQuery::GetWorldOriginD returns Ok");
        ok &= Check(glm::length(glm::dvec3(queriedOrigin[0], queriedOrigin[1], queriedOrigin[2]) - originD) < 1e-6,
                    "WorldQuery::GetWorldOriginD returns exact scene double origin");

        auto terrainDCallback = [](void*, std::uint64_t, double worldX, double worldZ, Kite::SDK::WorldTerrainSamplePOD* outSample) -> bool {
            if (!outSample) return false;
            outSample->StructSize = sizeof(Kite::SDK::WorldTerrainSamplePOD);
            outSample->Version = Kite::SDK::Version;
            outSample->Valid = 1u;
            outSample->IsHole = 0u;
            outSample->Height = static_cast<float>((worldX - 100000.0) + (worldZ + 100000.0));
            outSample->Normal[0] = 0.0f;
            outSample->Normal[1] = 1.0f;
            outSample->Normal[2] = 0.0f;
            outSample->SurfaceTagId = 7u;
            outSample->DominantLayerIndex = 2u;
            return true;
        };

        const std::uint64_t providerId = 4301ull;
        ok &= Check(worldQuery->RegisterTerrainSurfaceProviderD(
                        worldQuery->User, owner, providerId, terrainDCallback, nullptr) == Kite::SDK::WorldQueryStatus::Ok,
                    "RegisterTerrainSurfaceProviderD succeeds");

        Kite::SDK::WorldTerrainSamplePOD sample{};
        sample.StructSize = sizeof(sample);
        sample.Version = Kite::SDK::Version;
        ok &= Check(worldQuery->SampleTerrainSurfaceD(
                        worldQuery->User, owner, scene.GetInstanceId(), 100000.375, -99999.75, &sample) == Kite::SDK::WorldQueryStatus::Ok,
                    "SampleTerrainSurfaceD returns Ok");
        ok &= Check(sample.Valid == 1u && std::abs(sample.Height - 0.625f) < 1e-4f && sample.SurfaceTagId == 7u,
                    "SampleTerrainSurfaceD preserves double-precision offset at +/-100km");

        ok &= Check(worldQuery->UnregisterTerrainSurfaceProvider(
                        worldQuery->User, owner, providerId) == Kite::SDK::WorldQueryStatus::Ok,
                    "UnregisterTerrainSurfaceProvider cleans up double provider");
    }

    // ScenePhysicsBridge double-position body creation & sync
    {
        Kite::PhysicsScene physicsScene;
        Kite::Entity physEnt = scene.CreateEntity("LwcKinematicBox");
        const glm::dvec3 boxPosD(12000.125, 10.0, -12000.375);
        physEnt.GetComponent<Kite::TransformComponent>().SetTranslationD(boxPosD);
        auto& col = physEnt.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box, glm::vec3(1.0f));
        (void)col;
        physEnt.AddComponent<Kite::RigidBodyComponent>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Kinematic);

        Kite::ScenePhysicsBridge::InitializeBodyIndex(scene);
        Kite::ScenePhysicsBridge::CreateBodyForEntity(scene, static_cast<entt::entity>(physEnt), &physicsScene);

        const auto handle = physEnt.GetComponent<Kite::RigidBodyComponent>().RuntimeBodyID;
        ok &= Check(!handle.IsInvalid(), "ScenePhysicsBridge creates body for double-translated entity");

        const glm::dvec3 bodyPosD = physicsScene.GetBodyPositionD(handle);
        const double tol = Kite::PhysicsScene::IsDoublePrecisionEnabled() ? 1e-4 : 1e-2;
        ok &= Check(glm::length(bodyPosD - boxPosD) < tol,
                    "Physics body initial PositionD matches entity TranslationD within precision mode tolerance");

        const glm::dvec3 targetD(12000.625, 11.5, -12000.125);
        physEnt.GetComponent<Kite::TransformComponent>().SetTranslationD(targetD);
        scene.UpdateWorldTransforms();
        Kite::ScenePhysicsBridge::SyncKinematicBodies(scene, &physicsScene, 1.0f / 60.0f);
        physicsScene.Step(Kite::Timestep(1.0f / 60.0f));
        Kite::ScenePhysicsBridge::SynchronizeTransforms(scene, &physicsScene);

        const glm::dvec3 steppedBodyD = physicsScene.GetBodyPositionD(handle);
        const glm::dvec3 syncedEcD = physEnt.GetComponent<Kite::TransformComponent>().GetWorldTranslationD();
        ok &= Check(std::isfinite(steppedBodyD.x) && std::isfinite(syncedEcD.x),
                    "Kinematic double-precision sync remains finite after physics step");
        ok &= Check(glm::length(steppedBodyD - targetD) < tol,
                    "MoveKinematicD moves physics body accurately");

        Kite::ScenePhysicsBridge::TeardownEntityPhysics(scene, static_cast<entt::entity>(physEnt), &physicsScene);
    }

    return ok;
}

bool Test_WorldPartitionSystemAndKTDCWPAR(const std::filesystem::path& tempDir) {
    std::cout << "[Test] M43-A0.2 WorldPartitionContainer (KTDC WPAR) & WorldPartitionSystem Streaming...\n";
    bool ok = true;
    StrictModePackageGuard guard;

    std::vector<Kite::WorldTileCoord> coords;
    for (std::int32_t z = -1; z <= 1; ++z) {
        for (std::int32_t x = -1; x <= 1; ++x) {
            coords.push_back(Kite::WorldTileCoord{ x, z });
        }
    }
    const Kite::WorldTileCoord farCoord{ 390, -390 }; // ~100km * 256m
    coords.push_back(farCoord);

    std::filesystem::create_directories(tempDir);
    const std::filesystem::path pakPath = tempDir / "m43_wpar_cells.kitepak";
    {
        Kite::PackageWriter writer;
        ok &= Check(writer.Begin(pakPath), "Begin m43_wpar_cells.kitepak PackageWriter");
        for (std::size_t i = 0; i < coords.size(); ++i) {
            const auto c = coords[i];
            Kite::WorldPartitionCellPayload p{};
            p.TileX = c.X;
            p.TileZ = c.Z;
            p.CellSizeMeters = 256.0;
            p.SceneDeltaText = "# delta for tile " + std::to_string(c.X) + "," + std::to_string(c.Z) + "\n";
            p.TerrainTilePaths = { "tiles/t_" + std::to_string(c.X) + "_" + std::to_string(c.Z) + ".kiteterrain" };
            p.FoliageCellPaths = { "foliage/f_" + std::to_string(c.X) + "_" + std::to_string(c.Z) + ".kitefoliage" };
            p.EmbeddedSplineUUIDs = { 1000000ull + static_cast<std::uint64_t>(i) };

            std::vector<std::uint8_t> bytes;
            std::string serErr;
            ok &= Check(Kite::WorldPartitionContainer::SerializeCell(p, bytes, &serErr) && !bytes.empty(),
                        "WorldPartitionContainer::SerializeCell succeeds");

            if (c == farCoord) {
                Kite::WorldPartitionCellPayload decoded{};
                std::string deserErr;
                ok &= Check(Kite::WorldPartitionContainer::DeserializeCell(bytes, decoded, &deserErr),
                            "DeserializeCell roundtrips far tile payload");
                ok &= Check(decoded.TileX == p.TileX && decoded.TileZ == p.TileZ &&
                                decoded.CellSizeMeters == p.CellSizeMeters &&
                                decoded.SceneDeltaText == p.SceneDeltaText &&
                                decoded.TerrainTilePaths == p.TerrainTilePaths &&
                                decoded.FoliageCellPaths == p.FoliageCellPaths &&
                                decoded.EmbeddedSplineUUIDs == p.EmbeddedSplineUUIDs,
                            "Far tile KTDC WPAR roundtrip matches bit-for-bit");
            }

            const std::string vfsPath =
                "world_cells/cell_" + std::to_string(c.X) + "_" + std::to_string(c.Z) + ".kitecell";
            ok &= Check(writer.AddData(vfsPath, bytes.data(), bytes.size(),
                                       Kite::UUID(900000ull + static_cast<std::uint64_t>(i)), 0u, false),
                        "Add store-only .kitecell to PackageWriter");
        }
        ok &= Check(writer.Finish(), "Finish m43_wpar_cells.kitepak");
    }

    ok &= Check(Kite::FileSystem::MountPackage(pakPath), "Mount m43_wpar_cells.kitepak");
    Kite::FileSystem::SetStrictPackageMode(true);

    Kite::Scene scene;
    Kite::WorldPartitionSystem wps;
    Kite::WorldPartitionConfig cfg{};
    cfg.Enabled = true;
    cfg.CellSizeMeters = 256.0;
    cfg.StreamInRadiusMeters = 300.0;
    cfg.StreamOutRadiusMeters = 420.0;
    cfg.MaxConcurrentLoads = 4u;
    cfg.MaxActivationsPerTick = 4u;
    cfg.RamBudgetBytes = 64ull * 1024ull * 1024ull;
    cfg.CellDirectory = "world_cells";
    wps.Configure(cfg);

    for (const auto c : coords) {
        wps.RegisterCell(c, "world_cells/cell_" + std::to_string(c.X) + "_" + std::to_string(c.Z) + ".kitecell");
    }

    auto pumpAnchorUntilResident = [&](const glm::dvec3& anchorD, Kite::WorldTileCoord target) {
        const glm::dvec3 anchors[1]{ anchorD };
        for (int tick = 0; tick < 80; ++tick) {
            wps.UpdateWithAnchors(&scene, nullptr, anchors);
            const auto st = wps.GetStats();
            if (wps.IsCellResident(target) && st.LoadingCellCount == 0u && tick >= 3) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
    };

    pumpAnchorUntilResident(glm::dvec3(128.0, 0.0, 128.0), Kite::WorldTileCoord{ 0, 0 });

    const auto stOrigin = wps.GetStats();
    ok &= Check(wps.IsCellResident({ 0, 0 }), "Origin tile (0,0) becomes resident around (128,0,128)");
    ok &= Check(stOrigin.ResidentCellCount >= 1u && stOrigin.CompletedLoads >= 1u,
                "WorldPartitionSystem reports resident and completed cells");
    ok &= Check(!wps.IsCellResident(farCoord), "Far +/-100km tile stays unloaded when camera is near origin");
    ok &= Check(QueryWorldPartitionGauge() == stOrigin.CurrentRamBytes && QueryWorldPartitionGauge() > 0ull,
                "MemoryTelemetryRegistry WorldPartitionCells gauge matches CurrentRamBytes > 0");

    if (const auto* payload00 = wps.GetCellPayload({ 0, 0 })) {
        ok &= Check(payload00->TerrainTilePaths.size() == 1u &&
                        payload00->TerrainTilePaths[0] == "tiles/t_0_0.kiteterrain" &&
                        payload00->EmbeddedSplineUUIDs.size() == 1u,
                    "Resident tile (0,0) payload contains expected terrain/spline metadata");
    } else {
        ok &= Check(false, "GetCellPayload({0,0}) returned non-null");
    }

    // Hysteresis stability check: nudge slightly inside StreamOut radius -> no eviction churn
    const std::uint32_t evictedBeforeNudge = wps.GetStats().EvictedCells;
    {
        const glm::dvec3 nudgeAnchors[1]{ glm::dvec3(145.0, 0.0, 145.0) };
        for (int i = 0; i < 4; ++i) {
            wps.UpdateWithAnchors(&scene, nullptr, nudgeAnchors);
        }
    }
    ok &= Check(wps.IsCellResident({ 0, 0 }) && wps.GetStats().EvictedCells == evictedBeforeNudge,
                "Hysteresis keeps tile (0,0) resident without eviction churn inside StreamOutRadius");

    // Teleport anchor to ~100km far tile (390, -390)
    const glm::dvec3 farAnchorD(390.5 * 256.0, 0.0, -389.5 * 256.0);
    pumpAnchorUntilResident(farAnchorD, farCoord);
    ok &= Check(wps.IsCellResident(farCoord), "Far tile (390,-390) at +/-100km streams in when observer teleports");
    ok &= Check(!wps.IsCellResident({ 0, 0 }) && wps.GetStats().EvictedCells > evictedBeforeNudge,
                "Origin tile (0,0) evicts after teleport to +/-100km");

    // Tiny RAM budget LRU eviction check (must evict cleanly down to 0 without underflow)
    Kite::WorldPartitionConfig tinyCfg = cfg;
    tinyCfg.RamBudgetBytes = 1ull;
    wps.Configure(tinyCfg);
    {
        const glm::dvec3 anchors[1]{ farAnchorD };
        wps.UpdateWithAnchors(&scene, nullptr, anchors);
    }
    ok &= Check(wps.GetStats().ResidentCellCount == 0u && wps.GetStats().CurrentRamBytes == 0ull,
                "LRU RAM budget enforcement evicts down cleanly without unsigned underflow");

    wps.Shutdown(&scene, nullptr);
    ok &= Check(wps.GetStats().ResidentCellCount == 0u && QueryWorldPartitionGauge() == 0ull,
                "Shutdown clears resident cells and resets WorldPartitionCells gauge to 0");

    return ok;
}

bool Test_TerrainWorldGridAndAsyncWorkerPager(
    Kite::PluginServiceSession& session,
    Kite::PluginRuntime::RegistrationRegistry& registry,
    const std::filesystem::path& tempDir) {
    std::cout << "[Test] M43-A1.1 TerrainWorldGrid Procedural Borders & Async Worker-Thread Pager...\n";
    bool ok = true;

    // 1. Procedural infinite grid border continuity near origin and at +/-100 km
    {
        KiteTerrain::TerrainWorldGrid grid;
        KiteTerrain::TerrainWorldGridConfig gcfg{};
        gcfg.TileVertsPerSide = 65u;
        gcfg.ChunkSize = 65u;
        gcfg.SplatResPerChunk = 16u;
        gcfg.Spacing = 4.0f; // TileWorldSpan = 64 * 4 = 256.0m
        gcfg.Procedural.Enabled = true;
        gcfg.Procedural.Seed = 1337u;
        gcfg.Procedural.BaseElevation = 15.0f;
        gcfg.Procedural.Amplitude = 40.0f;
        gcfg.Procedural.Frequency = 0.0045f;
        gcfg.Procedural.Octaves = 4u;
        grid.Configure(gcfg);

        ok &= Check(std::abs(grid.TileWorldSpan() - 256.0) < 1e-6, "TileWorldSpan == 256.0m");

        // Near origin seam: (0,0) right edge (lx = 64) == (1,0) left edge (lx = 0)
        KiteTerrain::StreamedChunkPayload p00{}, p10{};
        ok &= Check(grid.BuildTileChunkPayload({ 0, 0 }, 0u, 0u, p00), "BuildTileChunkPayload (0,0)");
        ok &= Check(grid.BuildTileChunkPayload({ 1, 0 }, 0u, 0u, p10), "BuildTileChunkPayload (1,0)");

        float maxNearSeamDiff = 0.0f;
        for (std::uint32_t lz = 0u; lz < 65u; ++lz) {
            const float hLeft = p00.LocalHeights[static_cast<std::size_t>(lz) * 65u + 64u];
            const float hRight = p10.LocalHeights[static_cast<std::size_t>(lz) * 65u + 0u];
            maxNearSeamDiff = std::max(maxNearSeamDiff, std::abs(hLeft - hRight));
        }
        ok &= Check(maxNearSeamDiff < 1e-5f, "Tile border (0,0)<->(1,0) height diff < 1e-5m");

        // Far +/-100km seam: (390,-390) right edge == (391,-390) left edge
        KiteTerrain::StreamedChunkPayload pFarA{}, pFarB{};
        ok &= Check(grid.BuildTileChunkPayload({ 390, -390 }, 0u, 0u, pFarA), "BuildTileChunkPayload (390,-390)");
        ok &= Check(grid.BuildTileChunkPayload({ 391, -390 }, 0u, 0u, pFarB), "BuildTileChunkPayload (391,-390)");

        float maxFarSeamDiff = 0.0f;
        for (std::uint32_t lz = 0u; lz < 65u; ++lz) {
            const float hLeft = pFarA.LocalHeights[static_cast<std::size_t>(lz) * 65u + 64u];
            const float hRight = pFarB.LocalHeights[static_cast<std::size_t>(lz) * 65u + 0u];
            maxFarSeamDiff = std::max(maxFarSeamDiff, std::abs(hLeft - hRight));
        }
        ok &= Check(maxFarSeamDiff < 1e-5f, "Tile border (390,-390)<->(391,-390) at +/-100km height diff < 1e-5m");

        double originFarX = 0.0, originFarZ = 0.0;
        grid.GetTileOriginD({ 390, -390 }, originFarX, originFarZ);
        const float evalDirect = grid.EvaluateProceduralHeightD(originFarX + 10.0 * 4.0, originFarZ + 12.0 * 4.0);
        const float payloadVal = pFarA.LocalHeights[12u * 65u + 10u];
        ok &= Check(std::abs(evalDirect - payloadVal) < 1e-5f,
                    "EvaluateProceduralHeightD matches chunk payload height at +/-100km");

        // Sparse delta override
        grid.RecordSparseHeightDelta({ 390, -390 }, 10u, 12u, 7.5f);
        ok &= Check(std::abs(grid.GetSparseHeightDelta({ 390, -390 }, 10u, 12u) - 7.5f) < 1e-6f &&
                        grid.HasSparseDeltasForTile({ 390, -390 }),
                    "Sparse height delta stored accurately");
        KiteTerrain::StreamedChunkPayload pFarEdited{};
        ok &= Check(grid.BuildTileChunkPayload({ 390, -390 }, 0u, 0u, pFarEdited), "BuildTileChunkPayload after delta");
        ok &= Check(std::abs(pFarEdited.LocalHeights[12u * 65u + 10u] - (evalDirect + 7.5f)) < 1e-4f,
                    "BuildTileChunkPayload applies sparse height delta");

        // Authored tile registration
        grid.RegisterAuthoredTile({ 0, 0 }, "tiles/t_0_0.kiteterrain");
        ok &= Check(grid.HasAuthoredTile({ 0, 0 }) &&
                        grid.GetAuthoredTilePath({ 0, 0 }) == "tiles/t_0_0.kiteterrain",
                    "Authored tile registration lookup works");
    }

    // 2. Async Worker-Thread VFS+LZ4 TerrainStreamPager test (MainThreadIoBytes == 0)
    {
        StrictModePackageGuard guard;

        Kite::PluginRuntime::NativePlugin helperPlugin;
        ok &= Check(LoadHelperPlugin(session, registry, helperPlugin), "Load HelperWave0Plugin for StreamPager");
        const auto* runtimeSvc = HelperWave0Plugin::s_Runtime;
        const auto* assetIO = HelperWave0Plugin::s_AssetIO;
        const std::uint64_t owner = HelperWave0Plugin::s_Owner;
        ok &= Check(runtimeSvc && assetIO && owner != 0u, "RuntimeServices & AssetIOService available");
        if (!ok) return false;

        KiteTerrain::NativeTerrain srcTerr{};
        srcTerr.Width = 129u;
        srcTerr.Depth = 129u;
        srcTerr.ChunkSize = 65u;
        srcTerr.SplatResolutionPerChunk = 16u;
        srcTerr.Spacing = 2.0f; // Total span = 256m -> 2x2 = 4 chunks of 128m
        srcTerr.MinHeight = -20.0f;
        srcTerr.MaxHeight = 60.0f;
        srcTerr.EnsureRuntimeStorage(true);
        for (std::uint32_t z = 0u; z < srcTerr.Depth; ++z) {
            for (std::uint32_t x = 0u; x < srcTerr.Width; ++x) {
                srcTerr.Heights[static_cast<std::size_t>(z) * srcTerr.Width + x] =
                    8.0f + 4.0f * std::sin(static_cast<float>(x) * 0.08f) +
                    3.0f * std::cos(static_cast<float>(z) * 0.08f);
            }
        }
        srcTerr.LayerStack.EnsureBaseCaptured(srcTerr);

        std::vector<std::uint8_t> terrBytes;
        ok &= Check(KiteTerrain::TerrainContainer::SerializeToBytesWithHlod(srcTerr, assetIO, owner, terrBytes) &&
                        !terrBytes.empty(),
                    "Serialize 129x129 KTDC TERR v2 container");

        std::filesystem::create_directories(tempDir);
        const std::filesystem::path pakPath = tempDir / "m43_pager_test.kitepak";
        {
            Kite::PackageWriter writer;
            ok &= Check(writer.Begin(pakPath), "Begin m43_pager_test.kitepak");
            ok &= Check(writer.AddData("m43_test.kiteterrain", terrBytes.data(), terrBytes.size(),
                                       Kite::UUID(543210ull), 0u, false),
                        "Add store-only m43_test.kiteterrain");
            ok &= Check(writer.Finish(), "Finish m43_pager_test.kitepak");
        }

        ok &= Check(Kite::FileSystem::MountPackage(pakPath), "Mount m43_pager_test.kitepak");
        Kite::FileSystem::SetStrictPackageMode(true);

        Kite::Scene pagerScene;
        KiteTerrain::NativeTerrain streamTerr{};
        streamTerr.SceneId = pagerScene.GetInstanceId();

        KiteTerrain::TerrainStreamingConfig scfg{};
        scfg.Enabled = true;
        scfg.StreamInRadius = 256.0f;
        scfg.StreamOutRadius = 512.0f;
        scfg.RamBudgetBytes = 64ull * 1024ull * 1024ull;
        scfg.VramBudgetBytes = 64ull * 1024ull * 1024ull;
        scfg.MaxConcurrentLoads = 4u;
        scfg.MaxMountsPerTick = 4u;

        KiteTerrain::TerrainStreamPager pager;
        ok &= Check(pager.InitializeFromVfs("m43_test.kiteterrain", assetIO, owner, streamTerr, scfg),
                    "TerrainStreamPager::InitializeFromVfs succeeds");

        const double originD[3]{ 0.0, 0.0, 0.0 };
        const double observerD[3]{ 128.0, 0.0, 128.0 };
        Kite::SDK::Transform xf{};
        xf.Position[0] = 0.0f; xf.Position[1] = 0.0f; xf.Position[2] = 0.0f;
        xf.Scale[0] = 1.0f; xf.Scale[1] = 1.0f; xf.Scale[2] = 1.0f;

        for (int tick = 0; tick < 100; ++tick) {
            pager.TickD(runtimeSvc, nullptr, nullptr, assetIO, owner, streamTerr, originD, xf, observerD);
            session.Drain();
            Kite::JobSystem::PumpMainThreadCompletions(1024u);
            const auto st = pager.GetStats();
            if (st.ResidentChunkCount == 4u && st.PendingLoadCount == 0u && tick >= 2) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }

        const auto stats = pager.GetStats();
        std::cout << "  [INFO] StreamPager settled: resident=" << stats.ResidentChunkCount
                  << ", workerIoCount=" << stats.WorkerIoCount
                  << ", workerIoBytes=" << stats.WorkerIoBytes
                  << ", mainThreadIoBytes=" << stats.MainThreadIoBytes << "\n";
        ok &= Check(stats.ResidentChunkCount == 4u, "All 4 chunks mounted asynchronously");
        ok &= Check(stats.WorkerIoCount >= 4ull && stats.WorkerIoBytes > 0ull,
                    "Worker threads performed VFS+LZ4 chunk reads (WorkerIoCount >= 4, WorkerIoBytes > 0)");
        ok &= Check(stats.MainThreadIoBytes == 0ull,
                    "Main thread performed ZERO VFS/LZ4 chunk reads (MainThreadIoBytes == 0)");

        pager.Shutdown(nullptr, nullptr, owner, streamTerr);
        session.Drain();
        Kite::JobSystem::PumpMainThreadCompletions(1024u);
    }

    return ok;
}

} // namespace

int main() {
    Kite::RegisterCoreEngineSubsystems();
    std::string initErr;
    if (!Kite::EngineSubsystemRegistry::Get().InitAll(&initErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll: " << initErr << "\n";
        return 1;
    }

    const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "kite_m43_wave0_test";
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
    std::filesystem::create_directories(tempDir, ec);

    bool ok = true;
    {
        Kite::PluginRuntime::RegistrationRegistry registry;
        Kite::PluginServiceSession session(registry);
        std::string bindErr;
        if (!session.Bind(bindErr)) {
            std::cerr << "[FAIL] PluginServiceSession::Bind: " << bindErr << "\n";
            return 1;
        }

        ok &= Test_TransformLWCSerializationSpatialGridAndPhysics(session, registry);
        ok &= Test_WorldPartitionSystemAndKTDCWPAR(tempDir);
        ok &= Test_TerrainWorldGridAndAsyncWorkerPager(session, registry, tempDir);

        session.Stop();
    }

    Kite::FileSystem::SetStrictPackageMode(false);
    Kite::FileSystem::UnmountPackage();
    std::filesystem::remove_all(tempDir, ec);
    Kite::EngineSubsystemRegistry::Get().ShutdownAll();

    if (!ok) {
        std::cerr << "KiteM43WorldPartitionAndGridTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM43WorldPartitionAndGridTests PASSED\n";
    return 0;
}
