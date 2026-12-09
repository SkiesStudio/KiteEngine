#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <Kite/Components.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Plugin.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RenderQualityPreset.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/TerrainCooker.hpp>

#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainHeightfieldAtlas.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Kite::TestM49Scorecard {

namespace {

bool Check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        return false;
    }
    return true;
}

std::string HexEncode(std::string_view bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2u);
    for (unsigned char b : bytes) {
        out.push_back(kHex[b >> 4u]);
        out.push_back(kHex[b & 0x0Fu]);
    }
    return out;
}

std::string MakePluginSectionName(std::string_view typeId) {
    return "KitePlugin_" + HexEncode(typeId);
}

std::vector<std::string> MakePluginSectionLines(uint32_t schema, bool req, bool refs, const std::string& payload) {
    return {
        "      Schema: " + std::to_string(schema),
        std::string("      Required: ") + (req ? "true" : "false"),
        std::string("      EntityReferences: ") + (refs ? "true" : "false"),
        "      Payload: " + HexEncode(payload)
    };
}

const char* CurrentBuildConfig() noexcept {
#ifdef NDEBUG
    return "Release";
#else
    return "Debug";
#endif
}

struct LoadedTerrainDll {
    HMODULE Handle = nullptr;
    PluginRuntime::NativePlugin Plugin;
    std::uint64_t Owner = 0ull;

    using FnDescriptor = const PluginRuntime::PluginDescriptor* (*)() noexcept;
    using FnStart = bool (*)(const PluginRuntime::PluginHostApi*) noexcept;
    using FnStop = void (*)() noexcept;
    static inline FnDescriptor s_Desc = nullptr;
    static inline FnStart s_Start = nullptr;
    static inline FnStop s_Stop = nullptr;

    bool Load(const char* utf8Path,
              const char* sdkFp,
              PluginServiceSession& session,
              PluginRuntime::RegistrationRegistry& reg) {
        if (!utf8Path) return false;
        const int wLen = MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, nullptr, 0);
        if (wLen <= 0) return false;
        std::wstring wPath(static_cast<size_t>(wLen), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, wPath.data(), wLen);
        Handle = LoadLibraryExW(wPath.c_str(), nullptr,
                                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!Handle) return false;
        s_Desc = reinterpret_cast<FnDescriptor>(GetProcAddress(Handle, "kite_plugin_get_descriptor"));
        s_Start = reinterpret_cast<FnStart>(GetProcAddress(Handle, "kite_plugin_start"));
        s_Stop = reinterpret_cast<FnStop>(GetProcAddress(Handle, "kite_plugin_stop"));
        if (!s_Desc || !s_Start || !s_Stop) return false;

        PluginRuntime::StaticModule mod{};
        mod.Descriptor = []() noexcept -> const PluginRuntime::PluginDescriptor* { return s_Desc(); };
        mod.Start = [](const PluginRuntime::PluginHostApi* h) noexcept -> bool { return s_Start(h); };
        mod.Stop = []() noexcept { s_Stop(); };

        PluginRuntime::LoadRequest req{};
        req.Expected = {
            "kite.terrain", "TerrainRuntime", Plugin::ModuleKind::Runtime, Plugin::ProductKind::Runtime,
            CurrentBuildConfig(), sdkFp, KiteRuntimeHost_ToolchainFingerprint()
        };
        session.Attach(req);
        std::string err;
        if (!Plugin.LoadStatic(req, mod, reg, err)) return false;
        Owner = Plugin.GetHostApi()->owner_id;
        return true;
    }

    template <typename Fn>
    Fn Resolve(const char* sym) const noexcept {
        return Handle ? reinterpret_cast<Fn>(GetProcAddress(Handle, sym)) : nullptr;
    }

    void Unload() {
        Plugin.Stop();
        if (Handle) {
            FreeLibrary(Handle);
            Handle = nullptr;
        }
        Owner = 0ull;
    }

    ~LoadedTerrainDll() { Unload(); }
};

} // namespace

bool RunCPUChecks() {
    bool ok = true;

    // 1. Quality tier preset sync & ProjectSerializer TerrainQuality persistence
    {
        SceneRenderSettings low{}, med{}, high{}, ultra{};
        ApplyRenderQualityPreset(low, RenderQualityPreset::Low);
        ApplyRenderQualityPreset(med, RenderQualityPreset::Medium);
        ApplyRenderQualityPreset(high, RenderQualityPreset::High);
        ApplyRenderQualityPreset(ultra, RenderQualityPreset::Ultra);
        ok &= Check(low.TerrainQuality == TerrainQualityTier::Low &&
                    med.TerrainQuality == TerrainQualityTier::Medium &&
                    high.TerrainQuality == TerrainQualityTier::High &&
                    ultra.TerrainQuality == TerrainQualityTier::Ultra,
                    "RenderQualityPreset must map Low..Ultra TerrainQualityTier cleanly");

        std::error_code ec;
        const auto tmpDir = std::filesystem::temp_directory_path(ec) / "KiteM49Scorecard_Proj";
        std::filesystem::remove_all(tmpDir, ec);
        std::filesystem::create_directories(tmpDir / "assets", ec);

        auto proj = std::make_shared<Project>();
        proj->GetConfig().Name = "M49ScoreProj";
        proj->GetConfig().AssetDirectory = "assets";
        proj->GetConfig().HasAuthoredRenderSettings = true;
        proj->GetConfig().RenderSettings.TerrainQuality = 3;
        ProjectSerializer ser(proj);
        const auto projPath = tmpDir / "M49Score.kiteproj";
        ok &= Check(ser.Serialize(projPath), "Serialize M49 scorecard project");

        auto reloaded = std::make_shared<Project>();
        ProjectSerializer reloadSer(reloaded);
        ok &= Check(reloadSer.Deserialize(projPath) && reloaded->GetConfig().RenderSettings.TerrainQuality == 3,
                    "ProjectSerializer must round-trip RenderSettings.TerrainQuality");
        std::filesystem::remove_all(tmpDir, ec);
    }

    // 2. 32 km x 32 km GPUHeightfieldAtlas vs CPU Mesh Memory Savings + TERR v3 + 64 Craters + 16 Vehicles Stress
    {
        PluginRuntime::RegistrationRegistry registry;
        PluginServiceSession session(registry);
        std::string bindErr;
        ok &= Check(session.Bind(bindErr), "PluginServiceSession::Bind: " + bindErr);

        LoadedTerrainDll terrainDll;
        ok &= Check(terrainDll.Load(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, KiteRuntimeHost_SdkFingerprint(), session, registry),
                    "Load KiteTestTerrainRuntimeDll for M49 Scorecard");

        auto fnRecreate = terrainDll.Resolve<bool (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
                                                      float, float, bool, bool, std::uint64_t, float, float) noexcept>("kite_terrain_recreate_grid");
        auto fnSyncNow = terrainDll.Resolve<bool (*)(void*, double, double, double) noexcept>("kite_terrain_sync_clipmap_now");
        auto fnGetStats = terrainDll.Resolve<bool (*)(const void*, KiteTerrain::TerrainHeightfieldAtlasStats*) noexcept>("kite_terrain_get_clipmap_atlas_stats");
        auto fnPushDeform = terrainDll.Resolve<bool (*)(void*, double, double, double, double, double, double, float, float, float, float, std::uint32_t, std::uint32_t, bool) noexcept>("kite_terrain_push_deform_stamp");
        auto fnPumpPhys = terrainDll.Resolve<bool (*)(void*, std::uint32_t, bool) noexcept>("kite_terrain_pump_physics_deform");
        auto fnGetPhysStats = terrainDll.Resolve<bool (*)(const void*, std::uint64_t*, std::uint64_t*, std::uint64_t*, std::uint32_t*, std::uint32_t*) noexcept>("kite_terrain_get_physics_deform_stats");
        auto fnSaveKtdc = terrainDll.Resolve<bool (*)(void*, const char*) noexcept>("kite_terrain_save_ktdc");
        ok &= Check(fnRecreate && fnSyncNow && fnGetStats && fnPushDeform && fnPumpPhys && fnGetPhysStats && fnSaveKtdc,
                    "Resolve TerrainRuntime M49 Scorecard C-ABI entrypoints");

        if (ok) {
            std::error_code ec;
            const auto vfsDir = std::filesystem::temp_directory_path(ec) / "KiteM49Score_Vfs";
            std::filesystem::remove_all(vfsDir, ec);
            std::filesystem::create_directories(vfsDir / "terrain", ec);
            const auto prevAssetDir = FileSystem::GetAssetDirectory();
            FileSystem::SetAssetDirectory(vfsDir);

            // Part A: 32 km x 32 km (2048x2048 R16_UNORM) Infinite Procedural WorldGrid comparison
            {
                PhysicsScene worldPhys{};
                Scene worldScene;
                Entity wEnt = worldScene.CreateEntity("World32kmClipmap");
                wEnt.AddComponent<TransformComponent>(glm::vec3(0.0f));

                KiteTerrain::NativeTerrain worldInit{};
                worldInit.Width = 65u;
                worldInit.Depth = 65u;
                worldInit.ChunkSize = 33u;
                worldInit.Spacing = 2.0f;
                worldInit.MinHeight = -20.0f;
                worldInit.MaxHeight = 140.0f;
                worldInit.RenderMode = KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap;
                worldInit.ClipmapConfig.Enabled = true;
                worldInit.ClipmapConfig.HeightFormat = KiteTerrain::TerrainAtlasFormat::R16_UNORM;
                worldInit.ClipmapConfig.AtlasTileSize = 256u;
                worldInit.ClipmapConfig.AtlasTilesPerSide = 8u; // 2048 x 2048 = 4,194,304 samples
                worldInit.ClipmapConfig.ClipmapRings = 8u;
                worldInit.ClipmapConfig.ClipmapRadiusMeters = 16384.0f; // 32.768 km diameter
                worldInit.EnsureRuntimeStorage(true);

                ok &= Check(worldScene.DeserializeExtension(wEnt, MakePluginSectionName("kite.terrain/Terrain"),
                                                          MakePluginSectionLines(2u, true, false, worldInit.Write())),
                            "Attach 32km x 32km WorldGrid clipmap entity");
                void* wComp = KiteRuntimeHost_GetV1()->GetComponent(
                    KiteRuntimeHost_GetV1()->User, terrainDll.Owner,
                    { worldScene.GetInstanceId(), static_cast<uint64_t>(wEnt.GetUUID()) }, "kite.terrain/Terrain");
                ok &= Check(wComp && fnRecreate(wComp, 65u, 65u, 33u, 16u, 2.0f, 0.0f, false, true, 1337ull, 64.0f, 0.0025f),
                            "Enable procedural TerrainWorldGrid backing on 32km clipmap entity");
                worldScene.OnRuntimeStart(&worldPhys);
                ok &= Check(fnSyncNow(wComp, 8192.0, 40.0, -4096.0),
                            "Sync 32 km x 32 km clipmap heightfield atlas at LWC origin (8192, 40, -4096)");

                KiteTerrain::TerrainHeightfieldAtlasStats st32{};
                ok &= Check(fnGetStats(wComp, &st32), "Read 32km atlas stats");
                const uint64_t totalGpuAtlasBytes = st32.AtlasTextureBytes + st32.HoleMaskBytes + st32.SplatAtlasBytes;
                const double ratio = (totalGpuAtlasBytes > 0ull)
                    ? (static_cast<double>(st32.EquivalentCpuMeshBytes) / static_cast<double>(totalGpuAtlasBytes))
                    : 0.0;
                std::cout << "[BENCH_MEM] 32km x 32km (" << st32.AtlasWidth << "x" << st32.AtlasHeight
                          << ", " << st32.BytesPerSample << " B/sample): GPU_Atlas="
                          << std::fixed << std::setprecision(2) << (static_cast<double>(st32.AtlasTextureBytes) / (1024.0 * 1024.0))
                          << " MiB (Total w/ Splat+Hole=" << (static_cast<double>(totalGpuAtlasBytes) / (1024.0 * 1024.0))
                          << " MiB) vs Equivalent_CPU_Mesh=" << (static_cast<double>(st32.EquivalentCpuMeshBytes) / (1024.0 * 1024.0))
                          << " MiB (Reduction=" << ratio << "x)\n";
                ok &= Check(st32.AtlasWidth == 2048u && st32.AtlasHeight == 2048u &&
                            st32.BytesPerSample == 2u &&
                            st32.WorldSpanX >= 32000.0 && st32.WorldSpanZ >= 32000.0 &&
                            ratio >= 4.0,
                            "32km x 32km R16_UNORM GPU clipmap must achieve >= 4x RAM/VRAM reduction vs CPU mesh");

                worldScene.OnRuntimeStop(&worldPhys);
                worldScene.Clear();
            }

            // Part B: Deformable 16-chunk Terrain + TERR v3 disk round-trip + 64 Craters + 16 Vehicles CPU bench
            {
                PhysicsScene phys{};
                Scene deformScene;
                Entity dEnt = deformScene.CreateEntity("ScoreDeformTerrain");
                dEnt.AddComponent<TransformComponent>(glm::vec3(0.0f));

                KiteTerrain::NativeTerrain init{};
                init.Width = 129u;
                init.Depth = 129u;
                init.ChunkSize = 33u;
                init.Spacing = 2.0f;
                init.Elevation = 0.0f;
                init.MinHeight = -24.0f;
                init.MaxHeight = 60.0f;
                init.RenderMode = KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap;
                init.ClipmapConfig.Enabled = true;
                init.ClipmapConfig.DeformResolution = 1024u;
                init.ClipmapConfig.DeformGridMeters = 256.0f;
                init.ClipmapConfig.CollisionDeformThreshold = 0.25f;
                init.ClipmapConfig.MaxPhysicsPatchesPerStep = 4u;
                init.EnsureRuntimeStorage(true);
                std::fill(init.Heights.begin(), init.Heights.end(), 2.0f);

                ok &= Check(deformScene.DeserializeExtension(dEnt, MakePluginSectionName("kite.terrain/Terrain"),
                                                             MakePluginSectionLines(2u, true, false, init.Write())),
                            "Attach M49 Scorecard deformable terrain");
                deformScene.OnRuntimeStart(&phys);
                void* comp = KiteRuntimeHost_GetV1()->GetComponent(
                    KiteRuntimeHost_GetV1()->User, terrainDll.Owner,
                    { deformScene.GetInstanceId(), static_cast<uint64_t>(dEnt.GetUUID()) }, "kite.terrain/Terrain");
                ok &= Check(comp != nullptr, "Resolve deformable terrain component");

                ok &= Check(fnSaveKtdc(comp, "terrain/score_v3.kiteterrain"),
                            "Save TERR v3 KTDC container via kite_terrain_save_ktdc");
                const auto ktdcBytes = FileSystem::ReadBinaryFile(vfsDir / "terrain/score_v3.kiteterrain");
                ParsedTerrainKtdc parsedV3{};
                std::string kErr;
                ok &= Check(!ktdcBytes.empty() && TerrainCooker::ParseKtdcTerrain(ktdcBytes, parsedV3, &kErr) &&
                            parsedV3.IsTerrV3 && parsedV3.HasCompactHeightPages && parsedV3.HasClipmapSection &&
                            parsedV3.CompactHeightPageCount > 0u && parsedV3.ClipmapEnabled,
                            "TerrainCooker must verify saved TERR v3 HPGS compact pages & CLIP config: " + kErr);

                const uint32_t trackFlags = SDK::TerrainDeformFlagAffectsPhysics | SDK::TerrainDeformFlagPersistDelta;
                const uint32_t craterFlags = SDK::TerrainDeformFlagAffectsPhysics | SDK::TerrainDeformFlagPersistDelta;
                for (int v = 0; v < 16; ++v) {
                    const double bx = 24.0 + static_cast<double>(v % 4) * 52.0;
                    const double bz = 24.0 + static_cast<double>(v / 4) * 52.0;
                    for (int w = 0; w < 4; ++w) {
                        fnPushDeform(comp, bx + (w % 2) * 1.8, 2.0, bz + (w / 2) * 2.4 + 2.0,
                                     bx + (w % 2) * 1.8, 2.0, bz + (w / 2) * 2.4,
                                     0.55f, -0.10f, 0.03f, 0.65f, 1u, trackFlags, false);
                    }
                }
                for (int c = 0; c < 64; ++c) {
                    const double cx = 22.0 + static_cast<double>(c % 8) * 30.0;
                    const double cz = 22.0 + static_cast<double>(c / 8) * 30.0;
                    fnPushDeform(comp, cx, 2.0, cz, cx, 2.0, cz,
                                 4.2f, -1.6f, 0.30f, 0.9f, 0u, craterFlags, false);
                }

                const auto t0 = std::chrono::steady_clock::now();
                constexpr uint32_t kSteps = 60u;
                for (uint32_t s = 0u; s < kSteps; ++s) {
                    deformScene.OnUpdateRuntime(1.0f / 60.0f, &phys);
                    phys.Step(Timestep(1.0f / 60.0f));
                }
                ok &= Check(fnPumpPhys(comp, 0u, true), "Drain async physics patches");
                const auto t1 = std::chrono::steady_clock::now();
                const double avgCpuStepMs = std::chrono::duration<double, std::milli>(t1 - t0).count() / static_cast<double>(kSteps);

                uint64_t qCnt = 0u, dCnt = 0u, skipCnt = 0u;
                uint32_t pendQ = 0u, inFlight = 0u;
                ok &= Check(fnGetPhysStats(comp, &qCnt, &dCnt, &skipCnt, &pendQ, &inFlight), "Query physics stats");
                std::cout << "[BENCH_CPU] 64 craters + 16 vehicles (64 tracks): avgStep=" << std::fixed << std::setprecision(4)
                          << avgCpuStepMs << " ms/frame | queuedPatches=" << qCnt << " applied=" << dCnt
                          << " skippedRuts=" << skipCnt << "\n";
                ok &= Check(skipCnt >= 64ull && dCnt == qCnt && qCnt > 0ull && pendQ == 0u && inFlight == 0u,
                            "Threshold gate skipped >= 64 tracks and async Jolt Clone()+SetHeights() applied all crater patches");

                deformScene.OnRuntimeStop(&phys);
                deformScene.Clear();
            }

            FileSystem::SetAssetDirectory(prevAssetDir);
            std::filesystem::remove_all(vfsDir, ec);
        }

        terrainDll.Unload();
        session.Stop();
    }

    return ok;
}

} // namespace Kite::TestM49Scorecard
