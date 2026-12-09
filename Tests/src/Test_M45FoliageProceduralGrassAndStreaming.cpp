#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/AssetLinter.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/FoliageCooker.hpp>
#include <Kite/FoliageSpeciesAsset.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/Scene.hpp>

#include <KiteFoliage/FoliageCellManager.hpp>
#include <KiteFoliage/FoliageContainer.hpp>
#include <KiteFoliage/FoliagePhysicsPool.hpp>
#include <KiteFoliage/FoliageProceduralGrass.hpp>
#include <KiteFoliage/FoliageScatterEngine.hpp>
#include <KiteFoliage/NativeFoliage.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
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

struct LoadedTestDll {
    HMODULE Handle = nullptr;
    Kite::PluginRuntime::NativePlugin Plugin;

    using FnDescriptor = const Kite::PluginRuntime::PluginDescriptor* (*)() noexcept;
    using FnStart = bool (*)(const Kite::PluginRuntime::PluginHostApi*) noexcept;
    using FnStop = void (*)() noexcept;

    static inline FnDescriptor s_ActiveDesc[4]{};
    static inline FnStart s_ActiveStart[4]{};
    static inline FnStop s_ActiveStop[4]{};

    template <std::size_t Slot>
    bool Load(const char* utf8Path,
              const char* expectedPluginId,
              const char* expectedModuleName,
              Kite::Plugin::ModuleKind kind,
              Kite::Plugin::ProductKind product,
              const char* sdkFingerprint,
              const char* toolchainFingerprint,
              Kite::PluginServiceSession& session,
              Kite::PluginRuntime::RegistrationRegistry& registry) {
        if (!utf8Path) {
            return false;
        }
        const int wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, nullptr, 0);
        if (wideLen <= 0) {
            return false;
        }
        std::wstring widePath(static_cast<std::size_t>(wideLen), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, widePath.data(), wideLen);

        Handle = LoadLibraryExW(
            widePath.c_str(),
            nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!Handle) {
            return false;
        }

        s_ActiveDesc[Slot] = reinterpret_cast<FnDescriptor>(GetProcAddress(Handle, "kite_plugin_get_descriptor"));
        s_ActiveStart[Slot] = reinterpret_cast<FnStart>(GetProcAddress(Handle, "kite_plugin_start"));
        s_ActiveStop[Slot] = reinterpret_cast<FnStop>(GetProcAddress(Handle, "kite_plugin_stop"));
        if (!s_ActiveDesc[Slot] || !s_ActiveStart[Slot] || !s_ActiveStop[Slot]) {
            return false;
        }

        Kite::PluginRuntime::StaticModule mod{};
        mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* { return s_ActiveDesc[Slot](); };
        mod.Start = [](const Kite::PluginRuntime::PluginHostApi* host) noexcept -> bool { return s_ActiveStart[Slot](host); };
        mod.Stop = []() noexcept { s_ActiveStop[Slot](); };

        Kite::PluginRuntime::LoadRequest req{};
        req.Expected.PluginId = expectedPluginId;
        req.Expected.ModuleName = expectedModuleName;
        req.Expected.Kind = kind;
        req.Expected.Product = product;
        req.Expected.Configuration = CurrentBuildConfig();
        req.Expected.SdkFingerprint = sdkFingerprint;
        req.Expected.ToolchainFingerprint = toolchainFingerprint;
        session.Attach(req);

        std::string diag;
        if (!Plugin.LoadStatic(req, mod, registry, diag)) {
            std::cerr << "[FAIL] LoadStatic(" << expectedModuleName << ") error: " << diag << "\n";
            return false;
        }
        return true;
    }

    template <typename Fn>
    Fn Resolve(const char* name) const noexcept {
        return Handle ? reinterpret_cast<Fn>(GetProcAddress(Handle, name)) : nullptr;
    }

    void Unload() {
        Plugin.Stop();
        if (Handle) {
            FreeLibrary(Handle);
            Handle = nullptr;
        }
    }

    ~LoadedTestDll() {
        Unload();
    }
};

std::string HexEncode(std::string_view bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2u);
    for (unsigned char b : bytes) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0Fu]);
    }
    return out;
}

std::string MakePluginSectionName(const char* typeId) {
    return std::string("KitePlugin_") + HexEncode(typeId ? typeId : "");
}

std::vector<std::string> MakePluginSectionLines(std::uint32_t schema,
                                                bool required,
                                                bool entityRefs,
                                                const std::string& payload) {
    return {
        "      Schema: " + std::to_string(schema),
        std::string("      Required: ") + (required ? "true" : "false"),
        std::string("      EntityReferences: ") + (entityRefs ? "true" : "false"),
        "      Payload: " + HexEncode(payload)
    };
}

Kite::SDK::FoliageInstancePOD MakeTreeInstance(float x, float y, float z, float tiltZRad = 0.0f, float scale = 1.0f) {
    Kite::SDK::FoliageInstancePOD pod{};
    const float c = std::cos(tiltZRad);
    const float s = std::sin(tiltZRad);
    pod.TransformRow0[0] = c * scale;
    pod.TransformRow0[1] = -s * scale;
    pod.TransformRow0[3] = x;
    pod.TransformRow1[0] = s * scale;
    pod.TransformRow1[1] = c * scale;
    pod.TransformRow1[3] = y;
    pod.TransformRow2[2] = scale;
    pod.TransformRow2[3] = z;
    pod.ScaleBias = scale;
    pod.GroundColorTintRGBA8 = 0xFFFFFFFFu;
    pod.DensityAndMaskFlags = 1u;
    pod.Seed = static_cast<std::uint32_t>(std::abs(static_cast<int>(x * 13.0f + z * 37.0f)) + 1);
    return pod;
}

KiteFoliage::FoliageSpeciesRuntimeDesc MakeProceduralGrassSpecies(const char* id = "MeadowGrass") {
    KiteFoliage::FoliageSpeciesRuntimeDesc sp{};
    sp.SpeciesId = id;
    sp.MaterialPath = "materials/grass.kiteasset";
    sp.MeshPaths[0] = "meshes/grass.kiteasset";
    sp.LODCount = 1u;
    sp.LODDistances = {25.0f, 50.0f, 100.0f, 150.0f};
    sp.CullDistance = 40.0f;
    sp.ScaleToZeroStart = 32.0f;
    sp.DitherTransitionWidth = 4.0f;
    sp.DensityPerSqM = 0.25f;
    sp.MinSpacingMeters = 0.6f;
    sp.MinScale = 0.8f;
    sp.MaxScale = 1.2f;
    sp.MaxSlopeDeg = 60.0f;
    sp.MinHeight = -100.0f;
    sp.MaxHeight = 500.0f;
    sp.SplatLayerWeights = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    sp.NoiseClumpingScale = 0.1f;
    sp.NoiseClumpingStrength = 0.0f;
    sp.ShadeTolerance = 0.0f;
    sp.IsProceduralOnly = true;
    sp.ProceduralRingRadius = 32.0f;
    sp.SpecHash = KiteFoliage::FoliageContainer::ComputeSpeciesSpecHash(sp);
    return sp;
}

bool Test_ProceduralGrassZeroDiskAndRing() {
    std::cout << "[Test] ProceduralGrassZeroDiskAndRing (C45-04)...\n";
    bool ok = true;

    KiteFoliage::NativeFoliageVolume vol{};
    vol.CellSizeMeters = 64.0f;
    const auto grass = MakeProceduralGrassSpecies("MeadowGrass");
    vol.SpeciesPalette = {grass};

    // Place a procedural group in memory; SaveVolumeToBytes must omit procedural-only groups from disk (zero-disk)
    KiteFoliage::FoliageSpatialCell dummyCell{};
    dummyCell.CellX = 0;
    dummyCell.CellZ = 0;
    dummyCell.CellSizeMeters = 64.0f;
    dummyCell.Resident = true;
    KiteFoliage::FoliageCellSpeciesGroup procGroup{};
    procGroup.SpeciesId = grass.SpeciesId;
    procGroup.MaterialPath = grass.MaterialPath;
    procGroup.MeshPaths = grass.MeshPaths;
    procGroup.Instances.push_back(MakeTreeInstance(4.0f, 0.0f, 4.0f));
    dummyCell.Species.push_back(std::move(procGroup));
    vol.Cells.push_back(std::move(dummyCell));

    std::vector<std::uint8_t> serializedBytes;
    ok &= Check(KiteFoliage::FoliageContainer::SerializeVolumeToBytes(
                    vol.Cells, vol.CellSizeMeters, vol.SpeciesPalette, vol.Overrides, nullptr, 0ull, serializedBytes),
                "SerializeVolumeToBytes succeeds for volume with IsProceduralOnly species");

    Kite::ParsedFoliageKtdc ktdcParsed{};
    std::string parseErr;
    ok &= Check(Kite::FoliageCooker::ParseFoliageKtdc(serializedBytes, ktdcParsed, &parseErr),
                ("ParseFoliageKtdc succeeds: " + parseErr).c_str());
    ok &= Check(ktdcParsed.TotalInstanceCount == 0ull,
                "IsProceduralOnly instances occupy zero bytes / zero instances on disk in KTDC FOLI");

    // Deterministic GenerateTileSync
    KiteFoliage::ScatterEnvironmentContext env{};
    env.FallbackFlatIfNoTerrain = true;
    KiteFoliage::ProceduralGrassTile tileA{};
    KiteFoliage::ProceduralGrassTile tileB{};
    std::vector<KiteFoliage::CanopyOccluderDisc> noDiscs;
    ok &= Check(KiteFoliage::FoliageProceduralGrassStreamer::GenerateTileSync(
                    env, vol.SpeciesPalette, noDiscs, 0, 0, 16.0f, 17u, tileA),
                "GenerateTileSync pass A succeeds");
    ok &= Check(KiteFoliage::FoliageProceduralGrassStreamer::GenerateTileSync(
                    env, vol.SpeciesPalette, noDiscs, 0, 0, 16.0f, 17u, tileB),
                "GenerateTileSync pass B succeeds");
    ok &= Check(!tileA.Species.empty() && !tileA.Species[0].Instances.empty(),
                "GenerateTileSync produces grass instances inside 16m tile");
    if (!tileA.Species.empty() && !tileB.Species.empty()) {
        ok &= Check(tileA.Species[0].Instances.size() == tileB.Species[0].Instances.size(),
                    "GenerateTileSync instance count is deterministic");
        if (!tileA.Species[0].Instances.empty() && !tileB.Species[0].Instances.empty()) {
            const auto& ia = tileA.Species[0].Instances[0];
            const auto& ib = tileB.Species[0].Instances[0];
            ok &= Check(ia.Seed == ib.Seed &&
                            std::abs(ia.TransformRow0[3] - ib.TransformRow0[3]) < 1e-5f &&
                            std::abs(ia.TransformRow2[3] - ib.TransformRow2[3]) < 1e-5f,
                        "GenerateTileSync positions and seeds match deterministically");
        }
    }

    // Sliding ring around anchor -> evicts distant tiles when anchor jumps
    vol.Cells.clear();
    KiteFoliage::FoliageProceduralGrassStreamer::UpdateRing(
        vol, nullptr, nullptr, 0ull, env, 8.0, 8.0, false, nullptr);

    auto hasTile = [&](std::int32_t tx, std::int32_t tz) {
        for (const auto& t : vol.ProceduralGrassTiles) {
            if (t.TileX == tx && t.TileZ == tz && t.Resident) {
                return true;
            }
        }
        return false;
    };
    ok &= Check(!vol.ProceduralGrassTiles.empty() && hasTile(0, 0),
                "UpdateRing populates live grass tile (0,0) around anchor (8,8)");

    KiteFoliage::FoliageProceduralGrassStreamer::UpdateRing(
        vol, nullptr, nullptr, 0ull, env, 504.0, 504.0, false, nullptr);
    ok &= Check(!hasTile(0, 0) && hasTile(31, 31),
                "UpdateRing evicts stale origin tiles and generates live tiles at (504,504)");

    return ok;
}

bool MockSampleSurfaceD(void*,
                        std::uint64_t,
                        double worldX,
                        double,
                        Kite::SDK::Contracts::TerrainSurfaceSampleV1* outSample) {
    if (!outSample) {
        return false;
    }
    *outSample = {};
    outSample->StructSize = sizeof(*outSample);
    outSample->Version = 1u;
    outSample->Found = 1u;
    outSample->IsHole = 0u;
    outSample->Height = 0.0f;
    outSample->Normal[0] = 0.0f;
    outSample->Normal[1] = 1.0f;
    outSample->Normal[2] = 0.0f;
    if (worldX >= 50000.0) {
        outSample->DominantSurfaceTagId = 5u;
        outSample->LayerIndices[0] = 5u;
        outSample->LayerWeights[0] = 0.90f;
    } else {
        outSample->DominantSurfaceTagId = 6u;
        outSample->LayerIndices[0] = 6u;
        outSample->LayerWeights[0] = 0.85f;
    }
    return true;
}

bool Test_EightSplatBridgeClumpingAndCanopyShade() {
    std::cout << "[Test] EightSplatBridgeClumpingAndCanopyShade (C45-05)...\n";
    bool ok = true;

    Kite::SDK::Contracts::TerrainWorldGridInterfaceV1 worldGrid{};
    worldGrid.StructSize = sizeof(worldGrid);
    worldGrid.Version = 1u;
    worldGrid.SampleSurfaceD = &MockSampleSurfaceD;

    KiteFoliage::ScatterEnvironmentContext env{};
    env.SceneId = 1ull;
    env.TerrainWorldGrid = &worldGrid;
    env.FallbackFlatIfNoTerrain = false;

    KiteFoliage::ScatterGridSample sEast{};
    KiteFoliage::ScatterGridSample sWest{};
    ok &= Check(KiteFoliage::FoliageScatterEngine::EvaluateWorldPointD(env, 50012.5, 10.0, sEast),
                "EvaluateWorldPointD queries TerrainWorldGrid at +50km East");
    ok &= Check(KiteFoliage::FoliageScatterEngine::EvaluateWorldPointD(env, 49988.0, 10.0, sWest),
                "EvaluateWorldPointD queries TerrainWorldGrid at +49.988km West");
    ok &= Check(std::abs(sEast.LayerWeights[5] - 0.90f) < 1e-4f && sEast.LayerWeights[6] < 1e-4f,
                "8-splat sparse unpacking populates channel 5");
    ok &= Check(std::abs(sWest.LayerWeights[6] - 0.85f) < 1e-4f && sWest.LayerWeights[5] < 1e-4f,
                "8-splat sparse unpacking populates channel 6");

    // 2D clumping determinism
    const float c0 = KiteFoliage::FoliageScatterEngine::SampleClumpingNoise2D(12.34f, 56.78f, 0.15f);
    const float c1 = KiteFoliage::FoliageScatterEngine::SampleClumpingNoise2D(12.34f, 56.78f, 0.15f);
    const float c2 = KiteFoliage::FoliageScatterEngine::SampleClumpingNoise2D(98.76f, 54.32f, 0.15f);
    ok &= Check(c0 >= 0.0f && c0 <= 1.0f && std::abs(c0 - c1) < 1e-6f && std::abs(c0 - c2) > 1e-4f,
                "SampleClumpingNoise2D is deterministic, bounded in [0,1], and varies spatially");

    // M42 3D bridge clearance vs ground-level road corridor
    KiteFoliage::FoliageSpeciesRuntimeDesc shrub{};
    shrub.SpeciesId = "BridgeShrub";
    shrub.DensityPerSqM = 0.08f;
    shrub.MinSpacingMeters = 1.5f;
    shrub.MinScale = 1.0f;
    shrub.MaxScale = 1.0f;
    shrub.MaxSlopeDeg = 60.0f;
    shrub.MinHeight = -50.0f;
    shrub.MaxHeight = 50.0f;
    shrub.SplatLayerWeights = {0, 0, 0, 0, 0, 0, 1.0f, 0};

    Kite::SDK::Contracts::FoliageExclusionCorridorV1 bridgeCorridor{};
    bridgeCorridor.StructSize = sizeof(bridgeCorridor);
    bridgeCorridor.Version = 1u;
    bridgeCorridor.SceneId = 1ull;
    bridgeCorridor.SourceEntityId = 101ull;
    bridgeCorridor.HalfWidthMeters = 32.0f;
    bridgeCorridor.VerticalClearanceMeters = 3.0f;
    bridgeCorridor.BoundsMin[0] = 0.0f;
    bridgeCorridor.BoundsMin[1] = 8.0f;
    bridgeCorridor.BoundsMin[2] = 0.0f;
    bridgeCorridor.BoundsMax[0] = 64.0f;
    bridgeCorridor.BoundsMax[1] = 10.0f;
    bridgeCorridor.BoundsMax[2] = 64.0f;

    KiteFoliage::ScatterEnvironmentContext bridgeEnv = env;
    bridgeEnv.ExclusionCorridors = {bridgeCorridor};
    KiteFoliage::FoliageSpatialCell bridgeCell{};
    ok &= Check(KiteFoliage::FoliageScatterEngine::ScatterCellDirect(
                    bridgeEnv, {shrub}, 0, 0, 64.0f, 1u, bridgeCell),
                "ScatterCellDirect succeeds under elevated bridge corridor");
    ok &= Check(!bridgeCell.Species.empty() && !bridgeCell.Species[0].Instances.empty(),
                "Ground at y=0 under 8m-high bridge (VerticalClearanceMeters=3m) still spawns foliage");

    Kite::SDK::Contracts::FoliageExclusionCorridorV1 roadCorridor = bridgeCorridor;
    roadCorridor.SourceEntityId = 102ull;
    roadCorridor.VerticalClearanceMeters = 0.0f;
    roadCorridor.BoundsMin[1] = -2.0f;
    roadCorridor.BoundsMax[1] = 2.0f;
    KiteFoliage::ScatterEnvironmentContext roadEnv = env;
    roadEnv.ExclusionCorridors = {roadCorridor};
    KiteFoliage::FoliageSpatialCell roadCell{};
    (void)KiteFoliage::FoliageScatterEngine::ScatterCellDirect(
        roadEnv, {shrub}, 0, 0, 64.0f, 1u, roadCell);
    std::size_t roadCount = 0u;
    for (const auto& g : roadCell.Species) {
        roadCount += g.Instances.size();
    }
    ok &= Check(roadCount == 0u,
                "Ground-level road corridor (VerticalClearanceMeters=0) suppresses scatter cleanly");

    // Canopy shade competition
    auto shadeGrass = MakeProceduralGrassSpecies("ShadeIntolerantGrass");
    shadeGrass.DensityPerSqM = 0.5f;
    shadeGrass.ShadeTolerance = 0.0f;
    KiteFoliage::ScatterEnvironmentContext flatEnv{};
    flatEnv.FallbackFlatIfNoTerrain = true;
    KiteFoliage::CanopyOccluderDisc disc{8.0f, 8.0f, 5.0f};
    KiteFoliage::ProceduralGrassTile shadedTile{};
    ok &= Check(KiteFoliage::FoliageProceduralGrassStreamer::GenerateTileSync(
                    flatEnv, {shadeGrass}, {disc}, 0, 0, 16.0f, 42u, shadedTile),
                "GenerateTileSync with CanopyOccluderDisc succeeds");
    ok &= Check(!shadedTile.Species.empty() && !shadedTile.Species[0].Instances.empty(),
                "Shade-intolerant grass spawns outside canopy disc");
    bool insideCanopy = false;
    if (!shadedTile.Species.empty()) {
        for (const auto& inst : shadedTile.Species[0].Instances) {
            const float dx = inst.TransformRow0[3] - 8.0f;
            const float dz = inst.TransformRow2[3] - 8.0f;
            if ((dx * dx + dz * dz) < (4.95f * 4.95f)) {
                insideCanopy = true;
                break;
            }
        }
    }
    ok &= Check(!insideCanopy, "ShadeTolerance=0 excludes all grass inside 5m CanopyOccluderDisc");

    return ok;
}

bool Test_AsyncVfsStreamingLwcZeroIdleUploadAndRamReclaim() {
    using namespace Kite;
    std::cout << "[Test] AsyncVfsStreamingLwcZeroIdleUploadAndRamReclaim (C45-06)...\n";
    bool ok = true;

    const auto prevAssetDir = FileSystem::GetAssetDirectory();
    const auto tempRoot = std::filesystem::temp_directory_path() / "KiteM45StreamingVfsTest";
    std::error_code ec;
    std::filesystem::remove_all(tempRoot, ec);
    std::filesystem::create_directories(tempRoot / "foliage", ec);
    FileSystem::SetAssetDirectory(tempRoot);

    PluginRuntime::RegistrationRegistry registry;
    PluginServiceSession session(registry);
    std::string bindErr;
    ok &= Check(session.Bind(bindErr), "Bind PluginServiceSession for async VFS streaming test");

    {
        Scene saveScene;
        Scene streamScene;
        LoadedTestDll rtDll;
        ok &= Check(rtDll.Load<0>(
                        KITE_TEST_FOLIAGE_RUNTIME_DLL_PATH,
                        "kite.foliage", "FoliageRuntime",
                        Plugin::ModuleKind::Runtime, Plugin::ProductKind::Runtime,
                        KiteRuntimeHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint(),
                        session, registry),
                    "Load KiteTestFoliageRuntimeDll");

        using FnFindVol = void* (*)(std::uint64_t, std::uint64_t) noexcept;
        using FnSaveVol = bool (*)(void*, const char*) noexcept;
        using FnTickStreamD = void (*)(void*, double, double, bool) noexcept;
        using FnGetStats = KiteFoliage::CellStreamingStats (*)(const void*) noexcept;
        using FnIsRes = bool (*)(const void*, std::int32_t, std::int32_t) noexcept;
        using FnGetUploads = std::uint64_t (*)(const void*) noexcept;

        auto fnFindVol = rtDll.Resolve<FnFindVol>("kite_foliage_find_volume");
        auto fnSaveVol = rtDll.Resolve<FnSaveVol>("kite_foliage_save_volume_data");
        auto fnTickStreamD = rtDll.Resolve<FnTickStreamD>("kite_foliage_tick_streaming_d");
        auto fnGetStats = rtDll.Resolve<FnGetStats>("kite_foliage_get_streaming_stats");
        auto fnIsRes = rtDll.Resolve<FnIsRes>("kite_foliage_is_cell_resident");
        auto fnGetUploads = rtDll.Resolve<FnGetUploads>("kite_foliage_get_gpu_upload_count");

        ok &= Check(fnFindVol && fnSaveVol && fnTickStreamD && fnGetStats && fnIsRes && fnGetUploads,
                    "Resolve LWC streaming and GPU upload C-ABI exports");

        if (fnFindVol && fnSaveVol && fnTickStreamD && fnGetStats && fnIsRes && fnGetUploads) {
            // 1. Author and persist a KTDC FOLI v2 file containing +50km cell (781,0)
            const std::string payload =
                "Visible=1\nEnableStreaming=1\nStreamInRadius=100.000\nStreamOutRadius=140.000\n"
                "CellSizeMeters=64.000\nTrunkCollisionRadiusMeters=40.000\nDataPath=foliage/lwc_world.kitefoliagecells\n";

            {
                Entity saveEnt = saveScene.CreateEntity("AuthorVolume");
                saveEnt.AddComponent<TransformComponent>(glm::vec3{0.0f});
                ok &= Check(saveScene.DeserializeExtension(
                                saveEnt,
                                MakePluginSectionName("kite.foliage/FoliageVolume"),
                                MakePluginSectionLines(1u, false, false, payload)),
                            "Deserialize author FoliageVolume onto entity");

                void* saveVolPtr = fnFindVol(saveScene.GetInstanceId(), static_cast<std::uint64_t>(saveEnt.GetUUID()));
                ok &= Check(saveVolPtr != nullptr, "Locate author NativeFoliageVolume");
                if (saveVolPtr) {
                    auto* saveVol = static_cast<KiteFoliage::NativeFoliageVolume*>(saveVolPtr);
                    KiteFoliage::FoliageSpeciesRuntimeDesc treeSp{};
                    treeSp.SpeciesId = "LwcPine";
                    treeSp.MaterialPath = "materials/pine.kiteasset";
                    treeSp.MeshPaths[0] = "meshes/pine.kiteasset";
                    treeSp.LODCount = 1u;
                    treeSp.CullDistance = 250.0f;
                    saveVol->SpeciesPalette = {treeSp};

                    // CellX = 781 -> [49984, 50048] m (+50 km LWC world space)
                    KiteFoliage::FoliageSpatialCell lwcCell{};
                    lwcCell.CellX = 781;
                    lwcCell.CellZ = 0;
                    lwcCell.CellSizeMeters = 64.0f;
                    lwcCell.BoundsMin = {49984.0f, 0.0f, 0.0f};
                    lwcCell.BoundsMax = {50048.0f, 16.0f, 64.0f};
                    lwcCell.Resident = true;

                    KiteFoliage::FoliageCellSpeciesGroup g{};
                    g.SpeciesId = treeSp.SpeciesId;
                    g.MaterialPath = treeSp.MaterialPath;
                    g.MeshPaths = treeSp.MeshPaths;
                    g.LODCount = 1u;
                    g.CullDistance = 250.0f;
                    for (int i = 0; i < 12; ++i) {
                        g.Instances.push_back(MakeTreeInstance(49990.0f + static_cast<float>(i) * 4.0f, 0.0f, 16.0f));
                    }
                    g.VisibilityBitmask.assign(1u, ~0ull);
                    lwcCell.Species.push_back(std::move(g));
                    saveVol->Cells = {std::move(lwcCell)};

                    ok &= Check(fnSaveVol(saveVolPtr, "foliage/lwc_world.kitefoliagecells"),
                                "Save KTDC FOLI v2 container with +50km LWC cell via VFS");
                }
            }
            saveScene.Clear();

            // 2. Fresh streaming scene: OnRuntimeStart reads VFS INDX header with 0 resident cells in RAM
            Entity ent = streamScene.CreateEntity("LwcStreamingVolume");
            ent.AddComponent<TransformComponent>(glm::vec3{0.0f});
            ok &= Check(streamScene.DeserializeExtension(
                            ent,
                            MakePluginSectionName("kite.foliage/FoliageVolume"),
                            MakePluginSectionLines(1u, false, false, payload)),
                        "Deserialize streaming FoliageVolume onto fresh scene entity");
            streamScene.PropagateEntityState();
            streamScene.UpdateWorldTransforms();
            streamScene.OnRuntimeStart();

            void* volPtr = fnFindVol(streamScene.GetInstanceId(), static_cast<std::uint64_t>(ent.GetUUID()));
            ok &= Check(volPtr != nullptr, "Locate streaming NativeFoliageVolume");
            if (volPtr) {
                auto* vol = static_cast<KiteFoliage::NativeFoliageVolume*>(volPtr);
                ok &= Check(vol->VfsIndex.Valid && vol->Cells.empty(),
                            "OnRuntimeStart populates VfsIndex asynchronously ready with zero initial RAM cells");

                fnTickStreamD(volPtr, 50016.0, 32.0, true);
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
                while (fnGetStats(volPtr).PendingAsyncJobs > 0u && std::chrono::steady_clock::now() < deadline) {
                    session.Drain();
                    JobSystem::PumpMainThreadCompletions();
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
                session.Drain();
                JobSystem::PumpMainThreadCompletions();
                fnTickStreamD(volPtr, 50016.0, 32.0, true);

                std::size_t loadedInstances = 0u;
                for (const auto& c : vol->Cells) {
                    if (c.CellX == 781 && c.CellZ == 0) {
                        for (const auto& sg : c.Species) {
                            loadedInstances += sg.Instances.size();
                        }
                    }
                }
                ok &= Check(fnIsRes(volPtr, 781, 0) && loadedInstances == 12u,
                            "Async VFS enkiTS streaming loads +50km cell (781,0) with 12 instances");

                // 0 redundant GPU uploads when observer is stationary
                const std::uint64_t uploadsAfterLoad = fnGetUploads(volPtr);
                for (int frame = 0; frame < 10; ++frame) {
                    fnTickStreamD(volPtr, 50016.0, 32.0, true);
                }
                ok &= Check(fnGetUploads(volPtr) == uploadsAfterLoad,
                            "Zero redundant GPU batch uploads during 10 idle frames at +50km");

                // Move observer far away -> evict + reclaim RAM (Species empty + capacity 0)
                fnTickStreamD(volPtr, 0.0, 0.0, true);
                bool reclaimed = !fnIsRes(volPtr, 781, 0);
                for (const auto& c : vol->Cells) {
                    if (c.CellX == 781 && c.CellZ == 0) {
                        reclaimed &= c.Species.empty() && (c.Species.capacity() == 0u);
                    }
                }
                ok &= Check(reclaimed,
                            "Far observer evicts +50km cell and shrink_to_fit reclaims Species RAM");
            }
            streamScene.OnRuntimeStop();
        }

        streamScene.Clear();
        session.Stop();
        rtDll.Unload();
    }

    FileSystem::SetAssetDirectory(prevAssetDir);
    std::filesystem::remove_all(tempRoot, ec);
    return ok;
}

bool Test_PhysicsColliderPool400TiltedTrees() {
    using namespace Kite;
    std::cout << "[Test] PhysicsColliderPool400TiltedTrees (C45-07)...\n";
    bool ok = true;

    PluginRuntime::RegistrationRegistry registry;
    PluginServiceSession session(registry);
    std::string bindErr;
    ok &= Check(session.Bind(bindErr), "Bind PluginServiceSession for 400-tree physics test");

    {
        PhysicsScene physicsScene{};
        Scene scene;
        LoadedTestDll rtDll;
        ok &= Check(rtDll.Load<0>(
                        KITE_TEST_FOLIAGE_RUNTIME_DLL_PATH,
                        "kite.foliage", "FoliageRuntime",
                        Plugin::ModuleKind::Runtime, Plugin::ProductKind::Runtime,
                        KiteRuntimeHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint(),
                        session, registry),
                    "Load KiteTestFoliageRuntimeDll for physics test");

        using FnFindVol = void* (*)(std::uint64_t, std::uint64_t) noexcept;
        using FnUpdatePool = void (*)(void*, float, float, float) noexcept;
        using FnPoolStats = void (*)(const void*, std::uint32_t*, std::uint32_t*, bool*) noexcept;

        auto fnFindVol = rtDll.Resolve<FnFindVol>("kite_foliage_find_volume");
        auto fnUpdatePool = rtDll.Resolve<FnUpdatePool>("kite_foliage_update_physics_pool");
        auto fnPoolStats = rtDll.Resolve<FnPoolStats>("kite_foliage_get_physics_pool_stats");
        ok &= Check(fnFindVol && fnUpdatePool && fnPoolStats, "Resolve physics pool exports");

        if (fnFindVol && fnUpdatePool && fnPoolStats) {
            Entity ent = scene.CreateEntity("TiltedForest");
            ent.AddComponent<TransformComponent>(glm::vec3{0.0f});
            const std::string payload =
                "Visible=1\nEnableStreaming=0\nStreamInRadius=250.000\nStreamOutRadius=280.000\n"
                "CellSizeMeters=128.000\nTrunkCollisionRadiusMeters=80.000\nMaxActiveTrunkColliders=64\nDataPath=\n";
            ok &= Check(scene.DeserializeExtension(
                            ent,
                            MakePluginSectionName("kite.foliage/FoliageVolume"),
                            MakePluginSectionLines(1u, false, false, payload)),
                        "Deserialize 400-tree FoliageVolume");

            void* volPtr = fnFindVol(scene.GetInstanceId(), static_cast<std::uint64_t>(ent.GetUUID()));
            ok &= Check(volPtr != nullptr, "Locate NativeFoliageVolume");
            if (volPtr) {
                auto* vol = static_cast<KiteFoliage::NativeFoliageVolume*>(volPtr);
                vol->TrunkCollisionRadiusMeters = 80.0f;
                vol->MaxActiveTrunkColliders = 64u;

                KiteFoliage::FoliageSpeciesRuntimeDesc tiltedPine{};
                tiltedPine.SpeciesId = "TiltedPine";
                tiltedPine.MaterialPath = "materials/pine.kiteasset";
                tiltedPine.MeshPaths[0] = "meshes/pine.kiteasset";
                tiltedPine.EnableTrunkCollider = true;
                tiltedPine.TrunkColliderRadius = 0.45f;
                tiltedPine.TrunkColliderHeight = 6.0f;
                vol->SpeciesPalette = {tiltedPine};

                KiteFoliage::FoliageSpatialCell cell{};
                cell.CellX = 0;
                cell.CellZ = 0;
                cell.CellSizeMeters = 128.0f;
                cell.BoundsMin = {-40.0f, -2.0f, -40.0f};
                cell.BoundsMax = {40.0f, 16.0f, 40.0f};
                cell.Resident = true;

                KiteFoliage::FoliageCellSpeciesGroup g{};
                g.SpeciesId = tiltedPine.SpeciesId;
                g.MaterialPath = tiltedPine.MaterialPath;
                g.MeshPaths = tiltedPine.MeshPaths;
                g.LODCount = 1u;

                constexpr float kTilt30Rad = 30.0f * (3.14159265358979323846f / 180.0f);
                // 20x20 grid (400 tilted trees) with tree (0,0) right at world origin
                for (int gz = 0; gz < 20; ++gz) {
                    for (int gx = 0; gx < 20; ++gx) {
                        const float x = static_cast<float>(gx - 10) * 3.0f;
                        const float z = static_cast<float>(gz - 10) * 3.0f;
                        g.Instances.push_back(MakeTreeInstance(x, 0.0f, z, kTilt30Rad, 1.0f));
                    }
                }
                g.VisibilityBitmask.assign((g.Instances.size() + 63u) / 64u, ~0ull);
                cell.Species.push_back(std::move(g));
                vol->Cells = {std::move(cell)};

                scene.PropagateEntityState();
                scene.UpdateWorldTransforms();
                scene.OnRuntimeStart(&physicsScene);

                fnUpdatePool(volPtr, 0.0f, 1.0f, 0.0f);
                std::uint32_t activeCount = 0u, eligibleCount = 0u;
                bool saturated = false;
                fnPoolStats(volPtr, &activeCount, &eligibleCount, &saturated);
                ok &= Check(activeCount == 64u && eligibleCount == 400u && saturated,
                            "FoliagePhysicsPool tracks 400 tilted trunks and caps active Jolt colliders at 64");

                // For a 6m capsule rotated +30 deg around +Z anchored with center (0, 3*cos30, 0) or (x0=-sin30*3, y0=cos30*3):
                // Verify directly against FoliagePhysicsPool + mock PhysicsService that RotationWxyz matches +30 deg around Z!
                struct MockPhyCapture {
                    std::uint64_t NextId = 1ull;
                    std::uint32_t CreatedCount = 0u;
                    std::array<float, 4> LastRotWxyz{1.0f, 0.0f, 0.0f, 0.0f};
                } capture{};

                Kite::SDK::PhysicsService mockPhy{};
                mockPhy.StructSize = sizeof(mockPhy);
                mockPhy.Version = Kite::SDK::Version;
                mockPhy.User = &capture;
                mockPhy.CreateStaticPrimitiveBody = [](void* u,
                                                       std::uint64_t,
                                                       std::uint64_t,
                                                       const Kite::SDK::StaticPrimitiveBodyDescPOD* desc,
                                                       std::uint64_t* outBodyId) -> Kite::SDK::PhysicsStatus {
                    auto* cap = static_cast<MockPhyCapture*>(u);
                    if (!cap || !desc || !outBodyId) return Kite::SDK::PhysicsStatus::InvalidArgument;
                    ++cap->CreatedCount;
                    std::memcpy(cap->LastRotWxyz.data(), desc->RotationWxyz, sizeof(cap->LastRotWxyz));
                    *outBodyId = cap->NextId++;
                    return Kite::SDK::PhysicsStatus::Ok;
                };
                mockPhy.DestroyPluginBody = [](void*, std::uint64_t, std::uint64_t, std::uint64_t) -> Kite::SDK::PhysicsStatus {
                    return Kite::SDK::PhysicsStatus::Ok;
                };

                KiteFoliage::FoliagePhysicsPool unitPool{};
                unitPool.Update(*vol, &mockPhy, 1ull, 0.0f, 1.0f, 0.0f);
                ok &= Check(capture.CreatedCount == 64u &&
                                std::abs(capture.LastRotWxyz[0] - std::cos(kTilt30Rad * 0.5f)) < 1e-2f &&
                                std::abs(capture.LastRotWxyz[3] - std::sin(kTilt30Rad * 0.5f)) < 1e-2f,
                            "FoliagePhysicsPool transmits non-identity 3D RotationWxyz (~30 deg Z tilt) to PhysicsService");

                scene.OnRuntimeStop();
            }
        }

        scene.Clear();
        session.Stop();
        rtDll.Unload();
    }

    return ok;
}

bool HasLintCode(const Kite::AssetLintReport& rep,
                 Kite::CookGraphDiagnosticSeverity sev,
                 std::string_view code) {
    for (const auto& d : rep.Diagnostics) {
        if (d.Severity == sev && d.Code == code) {
            return true;
        }
    }
    return false;
}

bool Test_AssetLinterF005AndF006() {
    using namespace Kite;
    std::cout << "[Test] AssetLinterF005AndF006 (C45-07)...\n";
    bool ok = true;

    std::error_code ec;
    const std::filesystem::path tmpRoot = std::filesystem::temp_directory_path(ec) / "KiteM45LintF005F006Test";
    std::filesystem::remove_all(tmpRoot, ec);
    std::filesystem::create_directories(tmpRoot / "assets/foliage", ec);
    std::filesystem::create_directories(tmpRoot / "assets/meshes", ec);
    std::filesystem::create_directories(tmpRoot / "assets/materials", ec);

    // Valid closed octahedron mesh & minimal MaterialGraph referenced by test descriptors
    {
        KiteMeshSource mesh{};
        mesh.Name = "OakLod0";
        mesh.Vertices = {
            { 1.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f},
            { 0.0f, 1.0f, 0.0f}, { 0.0f,-1.0f, 0.0f},
            { 0.0f, 0.0f, 1.0f}, { 0.0f, 0.0f,-1.0f}
        };
        mesh.Normals = mesh.Vertices;
        mesh.UVs.assign(mesh.Vertices.size(), {0.5f, 0.5f});
        mesh.Indices = {0, 2, 4, 4, 2, 1, 1, 2, 5, 5, 2, 0, 4, 3, 0, 1, 3, 4, 5, 3, 1, 0, 3, 5};
        mesh.BoundingSize = {2.0f, 2.0f, 2.0f};
        mesh.HalfExtent = {1.0f, 1.0f, 1.0f};
        ok &= Check(AssetSerializer::SaveToKiteText(tmpRoot / "assets/meshes/oak.kiteasset", mesh),
                    "Save test mesh for AssetLinter");
    }
    {
        MaterialGraphDocument mat = MaterialGraph::Create("OakMat");
        mat.Identity = 965001ull;
        ok &= Check(MaterialGraph::Save(tmpRoot / "assets/materials/oak.kiteasset", mat),
                    "Save test MaterialGraph for AssetLinter");
    }

    const std::filesystem::path projPath = tmpRoot / "LintM45.kiteproj";
    {
        auto project = std::make_shared<Project>();
        auto& cfg = project->GetConfig();
        cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
        cfg.Name = "LintM45";
        cfg.StartScene = "Start.kitescene";
        cfg.AssetDirectory = "assets";
        cfg.DefaultCookProfile = "Development";
        cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
        ProjectSerializer ser(project);
        ok &= Check(ser.Serialize(projPath), "Serialize test .kiteproj");
    }

    {
        const std::string folPayload =
            "Visible=1\nEnableStreaming=0\nStreamInRadius=200.000\nStreamOutRadius=240.000\n"
            "CellSizeMeters=64.000\nTrunkCollisionRadiusMeters=40.000\nDataPath=\n";
        std::ostringstream oss;
        oss << "Scene: LintM45Scene\nEntities:\n"
            << "  - Entity: 2001\n"
            << "    TagComponent:\n      Tag: FoliageVol\n"
            << "    TransformComponent:\n      Translation: [0, 0, 0]\n      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
            << "    " << MakePluginSectionName("kite.foliage/FoliageVolume") << ":\n"
            << "      Schema: 1\n      Required: false\n      EntityReferences: false\n"
            << "      Payload: " << HexEncode(folPayload) << "\n";
        std::string err;
        ok &= Check(FileSystem::WriteTextFileAtomically(tmpRoot / "assets/Start.kitescene", oss.str(), &err),
                    "Write Start.kitescene");
    }

    // Bad F005 (FoliageSpecies .kiteasset): excessive ProceduralRingRadius (>160m) & DensityPerSqM (>64/sqm)
    {
        FoliageSpeciesAsset sp5{};
        sp5.SpeciesId = "BadF005Grass";
        sp5.Name = "BadF005Grass";
        sp5.MaterialPath = "materials/oak.kiteasset";
        sp5.MeshPaths[0] = "meshes/oak.kiteasset";
        sp5.IsProceduralOnly = true;
        sp5.ProceduralRingRadius = 250.0f;
        sp5.DensityPerSqM = 80.0f;
        sp5.SplatLayerWeights[0] = 1.0f;
        ok &= Check(FoliageSpeciesAsset::Save(tmpRoot / "assets/foliage/bad_f005.kiteasset", sp5),
                    "Save bad_f005.kiteasset");
    }

    // Bad F006 (FoliageSpecies .kiteasset): inverted scale bounds + zero splat weights
    {
        FoliageSpeciesAsset sp6{};
        sp6.SpeciesId = "BadF006Tree";
        sp6.Name = "BadF006Tree";
        sp6.MaterialPath = "materials/oak.kiteasset";
        sp6.MeshPaths[0] = "meshes/oak.kiteasset";
        sp6.MinScale = 2.5f;
        sp6.MaxScale = 1.0f;
        sp6.SplatLayerWeights.fill(0.0f);
        ok &= Check(FoliageSpeciesAsset::Save(tmpRoot / "assets/foliage/bad_f006.kiteasset", sp6),
                    "Save bad_f006.kiteasset");
    }

    const AssetLintReport report = AssetLinter::LintProject(projPath);
    ok &= Check(!report.Passed() &&
                    HasLintCode(report, CookGraphDiagnosticSeverity::Warning, "F005") &&
                    HasLintCode(report, CookGraphDiagnosticSeverity::Error, "F006"),
                ("AssetLinter emits F005 (Warning) and F006 (Error) for FoliageSpecies .kiteasset:\n" + report.FormatText()).c_str());

    std::filesystem::remove_all(tmpRoot, ec);
    return ok;
}

} // namespace

int main() {
    Kite::RegisterCoreEngineSubsystems();
    auto& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll: " << dagErr << "\n";
        return 1;
    }

    bool allOk = true;
    allOk &= Test_ProceduralGrassZeroDiskAndRing();
    allOk &= Test_EightSplatBridgeClumpingAndCanopyShade();
    allOk &= Test_AsyncVfsStreamingLwcZeroIdleUploadAndRamReclaim();
    allOk &= Test_PhysicsColliderPool400TiltedTrees();
    allOk &= Test_AssetLinterF005AndF006();

    subsystems.ShutdownAll();

    if (!allOk) {
        std::cerr << "[RESULT] M45FoliageProceduralGrassAndStreamingTests FAILED\n";
        return 1;
    }
    std::cout << "[RESULT] M45FoliageProceduralGrassAndStreamingTests PASSED\n";
    return 0;
}
