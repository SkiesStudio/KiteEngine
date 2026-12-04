#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/AssetLinter.hpp>
#include <Kite/Components.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/NavigationComponents.hpp>
#include <Kite/Package.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneNavigationBridge.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SceneSignificance.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/TerrainCooker.hpp>
#include <Kite/ViewportDebugDrawSettings.hpp>

#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainContainer.hpp>
#include <KiteTerrain/TerrainHLOD.hpp>
#include <KiteTerrain/TerrainStreamPager.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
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
              Kite::PluginServiceSession& session,
              Kite::PluginRuntime::RegistrationRegistry& registry) {
        if (!utf8Path) return false;
        const int wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, nullptr, 0);
        if (wideLen <= 0) return false;
        std::wstring widePath(static_cast<std::size_t>(wideLen), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, widePath.data(), wideLen);

        Handle = LoadLibraryExW(
            widePath.c_str(),
            nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!Handle) {
            std::cerr << "[FAIL] LoadLibraryExW failed for " << utf8Path << " err=" << GetLastError() << "\n";
            return false;
        }

        s_ActiveDesc[Slot] = reinterpret_cast<FnDescriptor>(GetProcAddress(Handle, "kite_plugin_get_descriptor"));
        s_ActiveStart[Slot] = reinterpret_cast<FnStart>(GetProcAddress(Handle, "kite_plugin_start"));
        s_ActiveStop[Slot] = reinterpret_cast<FnStop>(GetProcAddress(Handle, "kite_plugin_stop"));
        if (!s_ActiveDesc[Slot] || !s_ActiveStart[Slot] || !s_ActiveStop[Slot]) return false;

        Kite::PluginRuntime::StaticModule mod{};
        mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* { return s_ActiveDesc[Slot](); };
        mod.Start = [](const Kite::PluginRuntime::PluginHostApi* host) noexcept -> bool { return s_ActiveStart[Slot](host); };
        mod.Stop = []() noexcept { s_ActiveStop[Slot](); };

        Kite::PluginRuntime::LoadRequest req{};
        req.Expected.PluginId = expectedPluginId;
        req.Expected.ModuleName = expectedModuleName;
        req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
        req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
        req.Expected.Configuration = CurrentBuildConfig();
        req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
        req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
        session.Attach(req);

        std::string err;
        if (!Plugin.LoadStatic(req, mod, registry, err)) {
            std::cerr << "[FAIL] LoadStatic(" << expectedModuleName << ") error: " << err << "\n";
            return false;
        }
        return true;
    }

    template <typename Fn>
    Fn GetExport(const char* name) const noexcept {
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

struct MockHelperPlugin {
    static constexpr const char* kPluginId = "kite.test.m34c2helper";
    static constexpr const char* kModuleName = "MockM34C2Helper";
    inline static std::uint64_t s_Owner = 0u;
    inline static const Kite::SDK::AssetIOService* s_AssetIO = nullptr;

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Owner = host->owner_id;
        s_AssetIO = static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data, Kite::SDK::AssetIOServiceId, sizeof(Kite::SDK::AssetIOService)));
        return s_AssetIO != nullptr;
    }
    static void StopPlugin() noexcept {
        s_AssetIO = nullptr;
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
            MockHelperPlugin::kPluginId,
            MockHelperPlugin::kModuleName,
            CurrentBuildConfig(),
            KiteRuntimeHost_SdkFingerprint(),
            KiteRuntimeHost_ToolchainFingerprint()
        };
        return &desc;
    };
    mod.Start = &MockHelperPlugin::StartPlugin;
    mod.Stop = &MockHelperPlugin::StopPlugin;

    Kite::PluginRuntime::LoadRequest req{};
    req.Expected.PluginId = MockHelperPlugin::kPluginId;
    req.Expected.ModuleName = MockHelperPlugin::kModuleName;
    req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
    req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
    req.Expected.Configuration = CurrentBuildConfig();
    req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
    req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
    session.Attach(req);
    std::string diag;
    return outPlugin.LoadStatic(req, mod, registry, diag);
}

std::uint64_t QueryWorldStreamingGauge() {
    const auto snap = Kite::MemoryTelemetryRegistry::Get().GetSnapshot();
    for (const auto& dom : snap.Domains) {
        if (dom.Name == "WorldStreamingChunks") {
            return dom.CurrentBytes;
        }
    }
    return 0ull;
}

bool Test_4kmStrictVfsStreamingTeleportHysteresisAndCoordination(
    Kite::PluginServiceSession& session,
    Kite::PluginRuntime::RegistrationRegistry& registry,
    const std::filesystem::path& tempDir) {
    bool ok = true;

    Kite::PluginRuntime::NativePlugin helperPlugin;
    ok &= Check(LoadHelperPlugin(session, registry, helperPlugin), "Load helper plugin for streaming test");
    const auto* assetIO = MockHelperPlugin::s_AssetIO;
    const std::uint64_t helperOwner = MockHelperPlugin::s_Owner;

    LoadedTestDll terrainDll{};
    ok &= Check(terrainDll.Load<0>(
                    KITE_TEST_TERRAIN_RUNTIME_DLL_PATH,
                    "kite.terrain", "TerrainRuntime", session, registry),
                "Load KiteTestTerrainRuntimeDll");
    if (!ok) return false;

    const auto fnTickStream = terrainDll.GetExport<bool(*)(void*, float, float, float)>("kite_terrain_tick_streaming");
    const auto fnGetStats = terrainDll.GetExport<bool(*)(const void*, KiteTerrain::TerrainStreamingStats*)>("kite_terrain_get_streaming_stats");
    ok &= Check(fnTickStream && fnGetStats, "Streaming C-ABI exports must resolve");
    if (!ok) return false;

    // 1. Author real 4km x 4km terrain (2049 x 2049, Spacing=2.0m, ChunkSize=65 -> 32x32 = 1024 chunks, 128m/chunk)
    KiteTerrain::NativeTerrain worldTerr{};
    worldTerr.Width = 2049u;
    worldTerr.Depth = 2049u;
    worldTerr.ChunkSize = 65u;
    worldTerr.SplatResolutionPerChunk = 16u;
    worldTerr.Spacing = 2.0f;
    worldTerr.Elevation = 0.0f;
    worldTerr.MinHeight = -20.0f;
    worldTerr.MaxHeight = 80.0f;
    worldTerr.EnsureRuntimeStorage(true);

    // Deterministic gentle rolling terrain (direct raw pointer loop for fast setup)
    float* __restrict hPtr = worldTerr.Heights.data();
    const std::uint32_t W = worldTerr.Width;
    const std::uint32_t D = worldTerr.Depth;
    for (std::uint32_t z = 0u; z < D; ++z) {
        const float fz = static_cast<float>(z) * 0.015f;
        const float sz = std::sin(fz);
        for (std::uint32_t x = 0u; x < W; ++x) {
            const float fx = static_cast<float>(x) * 0.015f;
            hPtr[static_cast<std::size_t>(z) * W + x] = 10.0f + 5.0f * std::sin(fx) + 5.0f * sz;
        }
    }
    worldTerr.LayerStack.EnsureBaseCaptured(worldTerr);

    std::vector<std::uint8_t> ktdcBytes;
    const auto tSer0 = std::chrono::steady_clock::now();
    ok &= Check(KiteTerrain::TerrainContainer::SerializeToBytesWithHlod(worldTerr, assetIO, helperOwner, ktdcBytes) &&
                    !ktdcBytes.empty(),
                "Serialize 4km x 4km KTDC TERR v2 + HLOD section");
    const double serMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tSer0).count();
    std::cout << "[INFO] 4km KTDC TERR v2 + HLOD serialize: " << (ktdcBytes.size() / 1024u)
              << " KB in " << serMs << " ms\n";
    // Free CPU source array before starting streaming test so we verify O(1) runtime streaming footprint cleanly
    worldTerr.Heights.clear();
    worldTerr.Heights.shrink_to_fit();
    worldTerr.HoleQuads.clear();
    worldTerr.HoleQuads.shrink_to_fit();
    worldTerr.Chunks.clear();
    worldTerr.Chunks.shrink_to_fit();

    // 2. Pack store-only into KTPK v2 and mount in Strict VFS mode
    std::filesystem::create_directories(tempDir);
    const std::filesystem::path pakPath = tempDir / "World4km.kitepak";
    {
        Kite::PackageWriter writer;
        ok &= Check(writer.Begin(pakPath), "Begin World4km.kitepak PackageWriter");
        ok &= Check(writer.AddData("terrain_4km.kiteterrain",
                                   ktdcBytes.data(), ktdcBytes.size(),
                                   Kite::UUID(123456789ull), 0u, /*allowCompression=*/false),
                    "Add store-only terrain_4km.kiteterrain to KTPK v2");
        ok &= Check(writer.Finish(), "Finish World4km.kitepak");
    }
    ktdcBytes.clear();
    ktdcBytes.shrink_to_fit();

    ok &= Check(Kite::FileSystem::MountPackage(pakPath), "Mount World4km.kitepak");
    Kite::FileSystem::SetStrictPackageMode(true);

    // 3. Attach streaming terrain component to Scene under Strict VFS
    constexpr std::uint64_t kRamBudget = 12ull * 1024ull * 1024ull;
    constexpr std::uint64_t kVramBudget = 24ull * 1024ull * 1024ull;
    {
        Kite::Scene scene;
        Kite::PhysicsScene physicsScene{};

        worldTerr.DataPath = "terrain_4km.kiteterrain";
        worldTerr.EnableStreaming = true;
        worldTerr.StreamInRadius = 300.0f;
        worldTerr.StreamOutRadius = 460.0f;
        worldTerr.StreamRamBudgetBytes = kRamBudget;
        worldTerr.StreamVramBudgetBytes = kVramBudget;
        worldTerr.StreamMaxConcurrentLoads = 8u;
        const std::string terrPayload = worldTerr.Write();

        Kite::Entity terrEnt = scene.CreateEntity("World4kmTerrain");
        terrEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        const std::uint64_t terrUuid = static_cast<std::uint64_t>(terrEnt.GetUUID());
        ok &= Check(scene.DeserializeExtension(
                        terrEnt, MakePluginSectionName("kite.terrain/Terrain"),
                        MakePluginSectionLines(2u, true, false, terrPayload)),
                    "Deserialize streaming 4km Terrain under Strict VFS");

        Kite::Entity navEntNear = scene.CreateEntity("NavNear");
        navEntNear.AddComponent<Kite::TransformComponent>(glm::vec3{500.0f, 10.0f, 500.0f});
        navEntNear.AddComponent<Kite::NavMeshVolumeComponent>().HalfExtents = {200.0f, 80.0f, 200.0f};

        Kite::Entity navEntFar = scene.CreateEntity("NavFar");
        navEntFar.AddComponent<Kite::TransformComponent>(glm::vec3{3800.0f, 10.0f, 3800.0f});
        navEntFar.AddComponent<Kite::NavMeshVolumeComponent>().HalfExtents = {200.0f, 80.0f, 200.0f};
        scene.UpdateWorldTransforms();

        void* terrComp = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User,
            terrainDll.Plugin.GetHostApi()->owner_id,
            {scene.GetInstanceId(), terrUuid},
            "kite.terrain/Terrain");
        ok &= Check(terrComp != nullptr, "Resolve streaming terrain component handle");

        scene.OnRuntimeStart(&physicsScene);

        auto pumpObserverUntilSettled = [&](float obsX, float obsZ) {
            for (int tick = 0; tick < 80; ++tick) {
                fnTickStream(terrComp, obsX, 20.0f, obsZ);
                session.Drain();
                Kite::JobSystem::PumpMainThreadCompletions(1024u);
                KiteTerrain::TerrainStreamingStats st{};
                fnGetStats(terrComp, &st);
                if (st.PendingLoadCount == 0u && st.ResidentChunkCount > 0u && tick >= 6) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(4));
            }
        };

        // Stream in around (500, 500)
        pumpObserverUntilSettled(500.0f, 500.0f);

        KiteTerrain::TerrainStreamingStats stInitial{};
        ok &= Check(fnGetStats(terrComp, &stInitial), "Get streaming stats at (500,500)");
        std::cout << "[INFO] Initial settled at (500,500): resident=" << stInitial.ResidentChunkCount
                  << ", hlodVisible=" << stInitial.ResidentHlodCount
                  << ", ram=" << (stInitial.CurrentRamBytes / 1024u) << "KB"
                  << ", vram=" << (stInitial.CurrentVramBytes / 1024u) << "KB\n";

        ok &= Check(stInitial.ResidentChunkCount > 0u && stInitial.ResidentChunkCount < 120u,
                    "Only local chunks around (500,500) should be resident out of 1024 total");
        ok &= Check(stInitial.CurrentRamBytes <= kRamBudget && stInitial.CurrentVramBytes <= kVramBudget,
                    "Resident RAM and VRAM must stay strictly within budgets");
        ok &= Check(stInitial.ResidentHlodCount > 0u,
                    "4x4 Distant HLOD superchunks must cover non-resident tiles with zero void holes");
        ok &= Check(QueryWorldStreamingGauge() == (stInitial.CurrentRamBytes + stInitial.CurrentVramBytes) &&
                    QueryWorldStreamingGauge() > 0ull,
                    "M24 MemoryTelemetryRegistry must report WorldStreamingChunks > 0");

        // Jolt collider check: hit at (500,500), miss at unloaded (3800,3800)
        Kite::RayCastHit hitNear{}, hitFar{};
        ok &= Check(physicsScene.CastRay({500.0f, 80.0f, 500.0f}, {0.0f, -1.0f, 0.0f}, 160.0f, hitNear),
                    "Jolt HeightField raycast must hit resident chunk at (500,500)");
        ok &= Check(!physicsScene.CastRay({3800.0f, 80.0f, 3800.0f}, {0.0f, -1.0f, 0.0f}, 160.0f, hitFar),
                    "Unloaded chunk at (3800,3800) must not have a Jolt collider before streaming in");

        // M22 Simulation Scale dormancy threshold sync check
        if (auto* sig = scene.GetSignificance()) {
            const auto& th = sig->GetSettings().DistanceThresholds;
            ok &= Check(std::abs(th[1] - 300.0f) < 1.0f && th[2] >= 460.0f,
                        "M22 SimulationScale DistanceThresholds must sync with StreamIn/StreamOut radii");
        }

        // M31 NavMesh resident-only extraction check
        {
            Kite::Navigation::NavGeometryInput navNear{}, navFar{};
            std::string err1, err2;
            ok &= Check(Kite::SceneNavigationBridge::ExtractVolumeGeometry(
                            scene, static_cast<entt::entity>(navEntNear), navNear, &err1) &&
                            navNear.GetTriangleCount() > 0u,
                        "NavMesh extraction around resident (500,500) must emit triangles");
            (void)Kite::SceneNavigationBridge::ExtractVolumeGeometry(
                scene, static_cast<entt::entity>(navEntFar), navFar, &err2);
            ok &= Check(!navFar.HasExternalProviders || navFar.GetTriangleCount() == 0u,
                        "NavMesh extraction around unloaded (3800,3800) must emit zero terrain triangles");
        }

        // Hysteresis check: oscillate +-20m around (500,500) -> zero thrashing
        const std::uint32_t evictedBeforeJiggle = stInitial.EvictedTotalCount;
        for (int j = 0; j < 10; ++j) {
            const float dx = (j % 2 == 0) ? 20.0f : -20.0f;
            fnTickStream(terrComp, 500.0f + dx, 20.0f, 500.0f - dx);
            session.Drain();
            Kite::JobSystem::PumpMainThreadCompletions(1024u);
        }
        KiteTerrain::TerrainStreamingStats stJiggle{};
        fnGetStats(terrComp, &stJiggle);
        ok &= Check(stJiggle.EvictedTotalCount == evictedBeforeJiggle,
                    "Oscillating +-20m within hysteresis ring must trigger zero evictions");

        // Instant 3.5km teleport to (3800, 3800)
        pumpObserverUntilSettled(3800.0f, 3800.0f);
        KiteTerrain::TerrainStreamingStats stTeleport{};
        fnGetStats(terrComp, &stTeleport);
        std::cout << "[INFO] Post-teleport at (3800,3800): resident=" << stTeleport.ResidentChunkCount
                  << ", evictedTotal=" << stTeleport.EvictedTotalCount
                  << ", hlodVisible=" << stTeleport.ResidentHlodCount
                  << ", peakRam=" << (stTeleport.PeakRamBytes / 1024u) << "KB\n";

        ok &= Check(stTeleport.EvictedTotalCount > 0u && stTeleport.ResidentChunkCount > 0u,
                    "3.5km teleport must evict old chunks and stream in destination chunks");
        ok &= Check(stTeleport.PeakRamBytes <= kRamBudget && stTeleport.PeakVramBytes <= kVramBudget,
                    "Peak RAM and VRAM across teleport must remain within budgets");
        ok &= Check(physicsScene.CastRay({3800.0f, 80.0f, 3800.0f}, {0.0f, -1.0f, 0.0f}, 160.0f, hitFar),
                    "Post-teleport Jolt raycast must hit newly streamed terrain at (3800,3800)");
        ok &= Check(!physicsScene.CastRay({500.0f, 80.0f, 500.0f}, {0.0f, -1.0f, 0.0f}, 160.0f, hitNear),
                    "Post-teleport evicted chunks at (500,500) must release Jolt colliders");

        scene.OnRuntimeStop(&physicsScene);
        ok &= Check(QueryWorldStreamingGauge() == 0ull,
                    "Stopping streaming terrain must reset WorldStreamingChunks gauge to 0");
        scene.Clear();
    }

    Kite::FileSystem::SetStrictPackageMode(false);
    Kite::FileSystem::UnmountPackage();
    helperPlugin.Stop();
    terrainDll.Unload();
    return ok;
}

bool Test_AssetLinterW001W002W003AndStreamingRingsDefaultOff(
    Kite::PluginServiceSession& session,
    Kite::PluginRuntime::RegistrationRegistry& registry,
    const std::filesystem::path& tempDir) {
    bool ok = true;

    Kite::ViewportDebugDrawSettings dbgDefaults{};
    auto srIt = dbgDefaults.CustomChannels.find("StreamingRings");
    ok &= Check(srIt != dbgDefaults.CustomChannels.end() && !srIt->second,
                "ViewportDebugDrawSettings must register 'StreamingRings' default-off");

    Kite::PluginRuntime::NativePlugin helperPlugin;
    ok &= Check(LoadHelperPlugin(session, registry, helperPlugin), "Load helper plugin for W001-W003 test");
    const auto* assetIO = MockHelperPlugin::s_AssetIO;
    const std::uint64_t helperOwner = MockHelperPlugin::s_Owner;

    const std::filesystem::path projRoot = tempDir / "lint_w_proj";
    const std::filesystem::path assetsRoot = projRoot / "Assets";
    std::error_code ec;
    std::filesystem::remove_all(projRoot, ec);
    std::filesystem::create_directories(assetsRoot / "Scenes");
    std::filesystem::create_directories(assetsRoot / "Terrain");
    std::filesystem::create_directories(assetsRoot / "Materials");
    std::filesystem::create_directories(assetsRoot / "Nav");

    const std::filesystem::path projPath = projRoot / "M34Lint.kiteproj";
    {
        auto proj = std::make_shared<Kite::Project>();
        auto& cfg = proj->GetConfig();
        cfg.Name = "M34Lint";
        cfg.AssetDirectory = "Assets";
        cfg.StartScene = "Scenes/Main.kitescene";
        cfg.DefaultCookProfile = "Shipping";
        Kite::ProjectCookProfileConfig ship{};
        ship.Name = "Shipping";
        cfg.CookProfiles = {Kite::ProjectCookProfileConfig{"Development"}, ship};
        ok &= Check(Kite::ProjectSerializer(proj).Serialize(projPath), "Serialize M34Lint.kiteproj");
    }

    // Valid small 33x33 terrain + HLOD
    KiteTerrain::NativeTerrain t{};
    t.Width = 33u;
    t.Depth = 33u;
    t.ChunkSize = 33u;
    t.SplatResolutionPerChunk = 16u;
    t.Spacing = 2.0f;
    t.MinHeight = -20.0f;
    t.MaxHeight = 80.0f;
    t.EnsureRuntimeStorage(true);
    std::fill(t.Heights.begin(), t.Heights.end(), 2.0f);
    t.LayerStack.EnsureBaseCaptured(t);
    t.DataPath = "Terrain/world.kiteterrain";

    std::vector<std::uint8_t> validKtdcBytes;
    ok &= Check(KiteTerrain::TerrainContainer::SerializeToBytesWithHlod(t, assetIO, helperOwner, validKtdcBytes),
                "Serialize valid 33x33 KTDC TERR + HLOD");
    const std::filesystem::path ktdcDisk = assetsRoot / "Terrain" / "world.kiteterrain";
    ok &= Check(Kite::FileSystem::WriteBinaryFileAtomically(ktdcDisk, validKtdcBytes.data(), validKtdcBytes.size()),
                "Write clean Terrain/world.kiteterrain");

    const std::filesystem::path badMatDisk = assetsRoot / "Materials" / "NoWindWater.kitematerial";
    {
        Kite::MaterialGraphDocument gDoc = Kite::MaterialGraph::Create("NoWindWater");
        gDoc.SurfaceType = "Transparent";
        std::string gSrc;
        ok &= Check(Kite::MaterialGraph::Serialize(gDoc, gSrc) &&
                    Kite::FileSystem::WriteTextFileAtomically(badMatDisk, gSrc),
                    "Write NoWindWater.kitematerial without Wind nodes");
    }

    const std::filesystem::path scenePath = assetsRoot / "Scenes" / "Main.kitescene";
    auto writeScene = [&](const std::string& terrainPayload, const std::string& waterMatRef) -> bool {
        Kite::Scene s;
        Kite::Entity nv = s.CreateEntity("NavVol");
        nv.AddComponent<Kite::TransformComponent>(glm::vec3{32.0f, 2.0f, 32.0f});
        auto& vol = nv.AddComponent<Kite::NavMeshVolumeComponent>();
        vol.HalfExtents = {40.0f, 20.0f, 40.0f};
        vol.BakedAssetPath = "Nav/Main.kitenav";

        Kite::Entity te = s.CreateEntity("Terrain");
        te.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        s.StorePassiveSection(te, MakePluginSectionName("kite.terrain/Terrain"),
                              MakePluginSectionLines(2u, true, false, terrainPayload));

        if (!waterMatRef.empty()) {
            Kite::Entity we = s.CreateEntity("Water");
            we.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
            const std::string wp = "waterribbon-native-v1 0 8.0 2.0 1.5 1000.0 1.2 1.0 0.0 h:" +
                HexEncode(waterMatRef) + " h:" + HexEncode("Water") + " 1 1";
            s.StorePassiveSection(we, MakePluginSectionName("kite.spline/WaterRibbon"),
                                  MakePluginSectionLines(1u, true, true, wp));
        }
        return Kite::SceneSerializer(&s).Serialize(scenePath);
    };

    auto hasCode = [](const Kite::AssetLintReport& rep, std::string_view code) {
        for (const auto& d : rep.Diagnostics) {
            if (d.Code == code) return true;
        }
        return false;
    };

    Kite::AssetLintOptions shipOpts{};
    shipOpts.ProfileName = "Shipping";
    shipOpts.ValidateTextures = false;
    shipOpts.ValidateNaniteGeometry = false;
    shipOpts.GraphOptions.ValidateScriptSymbols = false;

    const std::string terrPayload = t.Write();
    ok &= Check(writeScene(terrPayload, ""), "Write clean M34 lint scene");

    // 1. W001: valid KTDC TERR container with corrupted chunk payload
    {
        Kite::SectionedBinaryReader rd;
        std::span<const uint8_t> secMeta, secHole, secSpla;
        ok &= Check(rd.Parse(validKtdcBytes, "TERR") &&
                    rd.ReadSection("META", 1u, secMeta) == Kite::SectionedBinaryReader::SectionReadStatus::Ok &&
                    rd.ReadSection("HOLE", 1u, secHole) == Kite::SectionedBinaryReader::SectionReadStatus::Ok &&
                    rd.ReadSection("SPLA", 1u, secSpla) == Kite::SectionedBinaryReader::SectionReadStatus::Ok,
                    "Extract KTDC sections for W001 fixture");

        auto makeSec = [](const char fcc[4], std::vector<uint8_t> data) {
            Kite::SectionedBinaryWriter::SectionInput si{};
            std::memcpy(si.FourCC, fcc, 4u);
            si.SchemaVersion = 1u;
            si.Flags = Kite::KTDC_SECTION_MANDATORY;
            si.Data = std::move(data);
            return si;
        };
        std::vector<uint8_t> brokenKtdc;
        Kite::SectionedBinaryWriter::Serialize("TERR", Kite::SHA256Digest{}, {
            makeSec("META", std::vector<uint8_t>(secMeta.begin(), secMeta.end())),
            makeSec("CHKH", {0xDEu, 0xADu, 0xBEu, 0xEFu}),
            makeSec("HOLE", std::vector<uint8_t>(secHole.begin(), secHole.end())),
            makeSec("SPLA", std::vector<uint8_t>(secSpla.begin(), secSpla.end()))
        }, brokenKtdc);
        ok &= Check(Kite::FileSystem::WriteBinaryFileAtomically(ktdcDisk, brokenKtdc.data(), brokenKtdc.size()),
                    "Write W001 corrupt-chunk KTDC TERR");
        const auto rep = Kite::AssetLinter::LintProject(projPath, shipOpts);
        ok &= Check(hasCode(rep, "W001"), "Corrupt KTDC TERR chunk payload with valid header must emit W001 Error");
    }

    // Restore valid ktdc
    ok &= Check(Kite::FileSystem::WriteBinaryFileAtomically(ktdcDisk, validKtdcBytes.data(), validKtdcBytes.size()),
                "Restore valid world.kiteterrain");

    // 2. W002: WaterRibbon material lacking Wind / WaterRibbonSurface
    {
        ok &= Check(writeScene(terrPayload, "Materials/NoWindWater.kitematerial"), "Write W002 test scene");
        const auto rep = Kite::AssetLinter::LintProject(projPath, shipOpts);
        ok &= Check(hasCode(rep, "W002"), "WaterRibbon referencing material without EngineWind must emit W002 Error");
    }

    // 3. W003: Stale embedded HLOD hash
    {
        ok &= Check(writeScene(terrPayload, ""), "Restore clean scene for W003 check");
        Kite::SectionedBinaryReader rd;
        std::span<const uint8_t> secMeta, secChkh, secHole, secSpla, secLayr, secHlod;
        ok &= Check(rd.Parse(validKtdcBytes, "TERR") &&
                    rd.ReadSection("META", 1u, secMeta) == Kite::SectionedBinaryReader::SectionReadStatus::Ok &&
                    rd.ReadSection("CHKH", 1u, secChkh) == Kite::SectionedBinaryReader::SectionReadStatus::Ok &&
                    rd.ReadSection("HOLE", 1u, secHole) == Kite::SectionedBinaryReader::SectionReadStatus::Ok &&
                    rd.ReadSection("SPLA", 1u, secSpla) == Kite::SectionedBinaryReader::SectionReadStatus::Ok &&
                    rd.ReadSection("HLOD", 1u, secHlod) == Kite::SectionedBinaryReader::SectionReadStatus::Ok &&
                    secHlod.size() >= 48u,
                    "Extract KTDC HLOD section for W003 check");
        std::vector<uint8_t> staleHlod(secHlod.begin(), secHlod.end());
        staleHlod[8u] ^= 0x5Au; // Mutate embedded 32-byte SourceLayrHash

        auto makeSec = [](const char fcc[4], uint32_t ver, uint32_t flags, std::vector<uint8_t> data) {
            Kite::SectionedBinaryWriter::SectionInput si{};
            std::memcpy(si.FourCC, fcc, 4u);
            si.SchemaVersion = ver;
            si.Flags = flags;
            si.Data = std::move(data);
            return si;
        };
        std::vector<Kite::SectionedBinaryWriter::SectionInput> secs{
            makeSec("META", 1u, Kite::KTDC_SECTION_MANDATORY, {secMeta.begin(), secMeta.end()}),
            makeSec("CHKH", 1u, Kite::KTDC_SECTION_MANDATORY, {secChkh.begin(), secChkh.end()}),
            makeSec("HOLE", 1u, Kite::KTDC_SECTION_MANDATORY, {secHole.begin(), secHole.end()}),
            makeSec("SPLA", 1u, Kite::KTDC_SECTION_MANDATORY, {secSpla.begin(), secSpla.end()})
        };
        if (rd.ReadSection("LAYR", 2u, secLayr) == Kite::SectionedBinaryReader::SectionReadStatus::Ok) {
            secs.push_back(makeSec("LAYR", 2u, 0u, {secLayr.begin(), secLayr.end()}));
        }
        secs.push_back(makeSec("HLOD", 1u, 0u, std::move(staleHlod)));

        std::vector<uint8_t> staleKtdc;
        Kite::SectionedBinaryWriter::Serialize("TERR", Kite::SHA256Digest{}, secs, staleKtdc);
        ok &= Check(Kite::FileSystem::WriteBinaryFileAtomically(ktdcDisk, staleKtdc.data(), staleKtdc.size()),
                    "Write KTDC TERR with stale embedded HLOD hash");
        const auto rep = Kite::AssetLinter::LintProject(projPath, shipOpts);
        ok &= Check(hasCode(rep, "W003"), "Stale embedded HLOD hash must emit AssetLinter W003 Warning");
    }

    helperPlugin.Stop();
    return ok;
}

bool Test_GPUBackendParityForStreamingTerrain() {
    using namespace Kite;
    using namespace Kite::RHI;
    bool ok = true;

    if (!RHIShaderCompiler::Get().IsInitialized() && !RHIShaderCompiler::Get().Init()) {
        std::cerr << "[FAIL] RHIShaderCompiler::Init failed\n";
        return false;
    }

    // Standard terrain PBR graph for HLOD & streamed terrain proxies across D3D12 + Vulkan
    MaterialGraphDocument doc = MaterialGraph::Create("StreamedTerrainHlodMat");
    uint64_t surfId = 0u;
    for (const auto& n : doc.Nodes) {
        if (n.Type == "PBRMasterOutput") {
            surfId = n.ID;
            break;
        }
    }
    MaterialGraphParameter sliceParam{};
    sliceParam.Name = "ChunkSliceIndex";
    sliceParam.Default = MaterialValue{MaterialValueType::Float, {0.0f}};
    MaterialGraphParameter countParam{};
    countParam.Name = "LayerCount";
    countParam.Default = MaterialValue{MaterialValueType::Float, {2.0f}};
    doc.Parameters.push_back(sliceParam);
    doc.Parameters.push_back(countParam);

    MaterialGraphNode uvNode{};
    uvNode.ID = 300u;
    uvNode.Type = "InputUV";
    uvNode.Outputs = {{"uv", MaterialValueType::Float2}};

    MaterialGraphNode sliceNode{};
    sliceNode.ID = 301u;
    sliceNode.Type = "ParameterRef";
    sliceNode.Attributes = {{"parameter", MaterialNodePropertyValue{std::string("ChunkSliceIndex")}}};
    sliceNode.Outputs = {{"value", MaterialValueType::Float}};

    MaterialGraphNode countNode{};
    countNode.ID = 302u;
    countNode.Type = "ParameterRef";
    countNode.Attributes = {{"parameter", MaterialNodePropertyValue{std::string("LayerCount")}}};
    countNode.Outputs = {{"value", MaterialValueType::Float}};

    auto fVal = [](float v) {
        return std::optional<MaterialValue>{MaterialValue{MaterialValueType::Float, {v}}};
    };
    MaterialGraphNode splatNode{};
    splatNode.ID = 303u;
    splatNode.Type = "TerrainSplatBlend";
    splatNode.Inputs = {
        {"uv", MaterialValueType::Float2, std::nullopt},
        {"chunkSlice", MaterialValueType::Float, std::nullopt},
        {"layerCount", MaterialValueType::Float, std::nullopt},
        {"tilingScale", MaterialValueType::Float, fVal(0.25f)},
        {"farTilingScale", MaterialValueType::Float, fVal(0.05f)},
        {"farBlendStart", MaterialValueType::Float, fVal(40.0f)},
        {"farBlendEnd", MaterialValueType::Float, fVal(120.0f)},
        {"heightContrast", MaterialValueType::Float, fVal(0.25f)},
        {"triplanarThreshold", MaterialValueType::Float, fVal(0.65f)},
    };
    splatNode.Outputs = {
        {"baseColor", MaterialValueType::Float3},
        {"normal", MaterialValueType::Float3},
        {"roughness", MaterialValueType::Float},
        {"metallic", MaterialValueType::Float},
        {"ao", MaterialValueType::Float},
    };
    doc.Nodes.push_back(uvNode);
    doc.Nodes.push_back(sliceNode);
    doc.Nodes.push_back(countNode);
    doc.Nodes.push_back(splatNode);
    doc.Connections.push_back({{300u, "uv"}, {303u, "uv"}});
    doc.Connections.push_back({{301u, "value"}, {303u, "chunkSlice"}});
    doc.Connections.push_back({{302u, "value"}, {303u, "layerCount"}});
    doc.Connections.push_back({{303u, "baseColor"}, {surfId, "BaseColor"}});
    doc.Connections.push_back({{303u, "normal"}, {surfId, "Normal"}});
    doc.Connections.push_back({{303u, "roughness"}, {surfId, "Roughness"}});
    doc.Connections.push_back({{303u, "metallic"}, {surfId, "Metallic"}});
    doc.Connections.push_back({{303u, "ao"}, {surfId, "AO"}});

    struct BackendRun {
        RHIType Backend;
        RHIShaderFormat Format;
        const char* Name;
    };
    const std::array<BackendRun, 2> runs{{
        {RHIType::Direct3D12, RHIShaderFormat::DXIL, "Direct3D12"},
        {RHIType::Vulkan, RHIShaderFormat::SPIRV, "Vulkan"}
    }};

    for (const auto& r : runs) {
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = r.Backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = false;

        auto& device = RHIDevice::Get();
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << r.Name << " unavailable; skipping live GPU streaming check\n";
            continue;
        }

        {
            MaterialGraphTarget target{};
            target.Format = r.Format;
            target.Native = true;
            target.Backend = device.GetBackend();
            MaterialGraphRuntime runtime(doc.Identity, target);
            const bool reloaded = runtime.Reload(doc);
            if (!reloaded) {
                std::cerr << "[DIAG] " << r.Name << " reload diag [" << runtime.Diagnostic().Code << "]: "
                          << runtime.Diagnostic().Message << "\n";
            }
            ok &= Check(reloaded && runtime.Ready() != nullptr && runtime.Ready()->Native != nullptr,
                        "MaterialGraphRuntime::Reload for streamed terrain/HLOD must succeed on GPU backend");
            if (runtime.Ready() && runtime.Ready()->Native) {
                ok &= Check(runtime.Ready()->Native->LayoutDescription.DescriptorSets.size() <= 7u,
                            "Streamed terrain pipeline layout must stay <= 7 descriptor sets");
                ResolvedSurface baseSurface{};
                MaterialGraphInstance inst{};
                const ShaderSurfaceResult resolved = MaterialGraphRuntime::ResolveSurface(
                    *runtime.Ready(), baseSurface, inst, {}, {});
                ok &= Check(std::holds_alternative<ResolvedShaderSurface>(resolved),
                            "ResolveSurface must succeed for streamed terrain/HLOD on GPU backend");
            }
            runtime.Clear();
        }

        RHIBindlessRegistry::Get().Shutdown();
        RHIPipelineCache::Get().Clear();
        device.Shutdown();
    }
    return ok;
}

} // namespace

int main(int argc, char** argv) {
    bool gpuMode = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--gpu") gpuMode = true;
    }

    if (gpuMode) {
        const bool ok = Test_GPUBackendParityForStreamingTerrain();
        if (Kite::RHI::RHIShaderCompiler::Get().IsInitialized()) {
            Kite::RHI::RHIShaderCompiler::Get().Shutdown();
        }
        if (Kite::JobSystem::IsInitialized() && Kite::JobSystem::IsMainThread()) {
            Kite::JobSystem::Shutdown();
        }
        Kite::MemoryTelemetryRegistry::Get().Shutdown();
        Kite::Log::Shutdown();
        if (!ok) {
            std::cerr << "KiteWorldStreamingTests (--gpu) FAILED\n";
            return 1;
        }
        std::cout << "KiteWorldStreamingTests (--gpu) PASSED\n";
        return 0;
    }

    Kite::RegisterCoreEngineSubsystems();
    std::string initErr;
    if (!Kite::EngineSubsystemRegistry::Get().InitAll(&initErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll: " << initErr << "\n";
        return 1;
    }

    const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "kite_m34_world_streaming_test";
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

        ok &= Test_4kmStrictVfsStreamingTeleportHysteresisAndCoordination(session, registry, tempDir);
        ok &= Test_AssetLinterW001W002W003AndStreamingRingsDefaultOff(session, registry, tempDir);
        session.Stop();
    }

    std::filesystem::remove_all(tempDir, ec);
    if (Kite::RHI::RHIShaderCompiler::Get().IsInitialized()) {
        Kite::RHI::RHIShaderCompiler::Get().Shutdown();
    }
    Kite::EngineSubsystemRegistry::Get().ShutdownAll();
    if (!ok) {
        std::cerr << "KiteWorldStreamingTests FAILED\n";
        return 1;
    }
    std::cout << "KiteWorldStreamingTests PASSED\n";
    return 0;
}
