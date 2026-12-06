#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Package.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneTransactionHistory.hpp>
#include <Kite/ViewportDebugDrawSettings.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>

#include <KiteFoliage/FoliageCellManager.hpp>
#include <KiteFoliage/FoliageContainer.hpp>
#include <KiteFoliage/FoliageScatterEngine.hpp>
#include <KiteFoliage/NativeFoliage.hpp>
#include <KiteFoliageEditor/FoliageBrushes.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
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
              Kite::Plugin::ModuleKind kind,
              Kite::Plugin::ProductKind product,
              const char* sdkFingerprint,
              const char* toolchainFingerprint,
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
        if (!Handle) return false;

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

struct MockContractPlugin {
    static constexpr const char* kPluginId = "kite.test.m35b2helper";
    static constexpr const char* kModuleName = "MockM35B2Helper";
    inline static const Kite::SDK::RuntimeServices* s_Services = nullptr;
    inline static const Kite::SDK::PluginBusService* s_Bus = nullptr;
    inline static const Kite::SDK::AssetIOService* s_AssetIO = nullptr;
    inline static std::uint64_t s_Owner = 0ull;

    static bool Start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Owner = host->owner_id;
        s_Services = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        s_Bus = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId, sizeof(Kite::SDK::PluginBusService)));
        s_AssetIO = static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data, Kite::SDK::AssetIOServiceId, sizeof(Kite::SDK::AssetIOService)));
        return s_Services && s_Bus && s_AssetIO;
    }

    static void Stop() noexcept {
        s_Bus = nullptr;
        s_AssetIO = nullptr;
        s_Services = nullptr;
        s_Owner = 0ull;
    }
};

bool LoadMockHelper(Kite::PluginServiceSession& session,
                    Kite::PluginRuntime::RegistrationRegistry& registry,
                    Kite::PluginRuntime::NativePlugin& outPlugin) {
    Kite::PluginRuntime::StaticModule mod{};
    mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* {
        static const Kite::PluginRuntime::PluginDescriptor desc{
            sizeof(Kite::PluginRuntime::PluginDescriptor),
            Kite::PluginRuntime::kPluginAbiVersion,
            MockContractPlugin::kPluginId,
            MockContractPlugin::kModuleName,
            CurrentBuildConfig(),
            KiteRuntimeHost_SdkFingerprint(),
            KiteRuntimeHost_ToolchainFingerprint()
        };
        return &desc;
    };
    mod.Start = &MockContractPlugin::Start;
    mod.Stop = &MockContractPlugin::Stop;
    Kite::PluginRuntime::LoadRequest req{};
    req.Expected.PluginId = MockContractPlugin::kPluginId;
    req.Expected.ModuleName = MockContractPlugin::kModuleName;
    req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
    req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
    req.Expected.Configuration = CurrentBuildConfig();
    req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
    req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
    session.Attach(req);
    std::string err;
    return outPlugin.LoadStatic(req, mod, registry, err);
}

bool Test_PoissonClusteringSplineAndAlbedo() {
    using namespace KiteFoliage;
    bool ok = true;

    // Mock TerrainSurfaceInterfaceV1 returning deterministic albedo & flat slope
    Kite::SDK::Contracts::TerrainSurfaceInterfaceV1 terrainVtable{};
    terrainVtable.StructSize = sizeof(terrainVtable);
    terrainVtable.Version = Kite::SDK::Version;
    terrainVtable.SampleSurface = [](void*, std::uint64_t, float worldX, float worldZ,
                                     Kite::SDK::Contracts::TerrainSurfaceSampleV1* outSample) -> bool {
        if (!outSample) return false;
        outSample->StructSize = sizeof(*outSample);
        outSample->Version = Kite::SDK::Version;
        outSample->Found = 1u;
        outSample->IsHole = 0u;
        outSample->Height = 12.5f + 0.01f * worldX + 0.005f * worldZ;
        outSample->Normal[0] = 0.0f;
        outSample->Normal[1] = 1.0f;
        outSample->Normal[2] = 0.0f;
        outSample->LayerIndices[0] = 0u;
        outSample->LayerWeights[0] = 1.0f;
        outSample->GroundAlbedoRGB[0] = 0.80f;
        outSample->GroundAlbedoRGB[1] = 0.40f;
        outSample->GroundAlbedoRGB[2] = 0.20f;
        return true;
    };

    // Mock SplineCurveInterfaceV1 representing an east-west road corridor along z = 32.0, width = 6.0m
    Kite::SDK::Contracts::SplineCurveInterfaceV1 splineVtable{};
    splineVtable.StructSize = sizeof(splineVtable);
    splineVtable.Version = Kite::SDK::Version;
    splineVtable.ListSceneSplines = [](void*, std::uint64_t, std::uint64_t* outIds, std::uint32_t maxCount) -> std::uint32_t {
        if (outIds && maxCount > 0u) outIds[0] = 9001ull;
        return 1u;
    };
    splineVtable.ClosestPoint = [](void*, std::uint64_t, std::uint64_t entityId, const float* worldPos3,
                                   Kite::SDK::Contracts::SplineSampleV1* outSample) -> bool {
        if (entityId != 9001ull || !worldPos3 || !outSample) return false;
        outSample->StructSize = sizeof(*outSample);
        outSample->Version = Kite::SDK::Version;
        outSample->Valid = 1u;
        outSample->Position[0] = worldPos3[0];
        outSample->Position[1] = 12.5f;
        outSample->Position[2] = 32.0f;
        outSample->Tangent[0] = 1.0f;
        outSample->Width = 6.0f;
        return true;
    };

    ScatterEnvironmentContext env{};
    env.SceneId = 1ull;
    env.TerrainSurface = &terrainVtable;
    env.SplineCurve = &splineVtable;
    env.SceneSplineIds = {9001ull};
    env.SplineExclusionMargin = 1.0f; // Half-width + margin = 4.0m (z in [28, 36])

    FoliageSpeciesRuntimeDesc parent{};
    parent.SpeciesId = "PineTree";
    parent.MinSpacingMeters = 2.0f;
    parent.DensityPerSqM = 0.16f;
    parent.MinHeight = -100.0f;
    parent.MaxHeight = 500.0f;
    parent.MinSlopeDeg = 0.0f;
    parent.MaxSlopeDeg = 60.0f;
    parent.MinScale = 0.9f;
    parent.MaxScale = 1.2f;

    FoliageSpeciesRuntimeDesc child{};
    child.SpeciesId = "ForestFern";
    child.ParentSpeciesId = "PineTree";
    child.MinSpacingMeters = 0.6f;
    child.ClusterRadiusMin = 1.5f;
    child.ClusterRadiusMax = 4.0f;
    child.ClusterCountMin = 2u;
    child.ClusterCountMax = 3u;

    std::vector<FoliageSpeciesRuntimeDesc> palette{parent, child};

    std::size_t totalParents = 0u;
    std::size_t totalChildren = 0u;
    for (std::int32_t cz = 0; cz < 2; ++cz) {
        for (std::int32_t cx = 0; cx < 3; ++cx) {
            FoliageSpatialCell cellA{}, cellB{};
            ok &= Check(FoliageScatterEngine::ScatterCellDirect(env, palette, cx, cz, 64.0f, 42u, cellA),
                        "ScatterCellDirect succeeds");
            ok &= Check(FoliageScatterEngine::ScatterCellDirect(env, palette, cx, cz, 64.0f, 42u, cellB),
                        "ScatterCellDirect determinism repeat succeeds");
            ok &= Check(cellA.Species.size() == cellB.Species.size(), "Deterministic species group count");

            const auto& pGroup = cellA.Species[0];
            const auto& pGroupB = cellB.Species[0];
            ok &= Check(pGroup.Instances.size() == pGroupB.Instances.size(), "Deterministic instance count");
            if (!pGroup.Instances.empty()) {
                ok &= Check(std::memcmp(pGroup.Instances.data(), pGroupB.Instances.data(),
                                        pGroup.Instances.size() * sizeof(Kite::SDK::FoliageInstancePOD)) == 0,
                            "Deterministic scatter produces bit-identical POD arrays");
            }

            // Pairwise Poisson minimum radius check + spline corridor exclusion + ground albedo check
            for (std::size_t i = 0; i < pGroup.Instances.size(); ++i) {
                const float xi = pGroup.Instances[i].TransformRow0[3];
                const float zi = pGroup.Instances[i].TransformRow2[3];
                ok &= Check(std::abs(zi - 32.0f) >= 2.95f,
                            "Poisson parent avoids Spline road corridor");
                const std::uint32_t rgba = pGroup.Instances[i].GroundColorTintRGBA8;
                const std::uint32_t r = rgba & 0xFFu;
                const std::uint32_t g = (rgba >> 8u) & 0xFFu;
                const std::uint32_t b = (rgba >> 16u) & 0xFFu;
                ok &= Check(r >= 195u && r <= 215u && g >= 95u && g <= 112u && b >= 45u && b <= 60u,
                            "GroundColorTintRGBA8 packs terrain albedo RGB");
                for (std::size_t j = i + 1; j < pGroup.Instances.size(); ++j) {
                    const float dx = xi - pGroup.Instances[j].TransformRow0[3];
                    const float dz = zi - pGroup.Instances[j].TransformRow2[3];
                    const float dist = std::sqrt(dx * dx + dz * dz);
                    if (dist < parent.MinSpacingMeters - 1e-3f) {
                        ok = Check(false, "Poisson minimum spacing violated");
                        break;
                    }
                }
            }

            const auto& cGroup = cellA.Species[1];
            for (const auto& cInst : cGroup.Instances) {
                const float cxPos = cInst.TransformRow0[3];
                const float czPos = cInst.TransformRow2[3];
                bool nearParent = false;
                for (const auto& pInst : pGroup.Instances) {
                    const float dx = cxPos - pInst.TransformRow0[3];
                    const float dz = czPos - pInst.TransformRow2[3];
                    const float d = std::sqrt(dx * dx + dz * dz);
                    if (d >= child.ClusterRadiusMin - 1e-3f && d <= child.ClusterRadiusMax + 1e-3f) {
                        nearParent = true;
                        break;
                    }
                }
                if (!nearParent) {
                    ok = Check(false, "Child species clustered outside parent [ClusterRadiusMin, Max]");
                    break;
                }
            }

            totalParents += pGroup.Instances.size();
            totalChildren += cGroup.Instances.size();
        }
    }

    ok &= Check(totalParents + totalChildren >= 1000u,
                "Multi-cell Poisson + cluster scatter produces >= 1000 instances");
    return ok;
}

bool Test_PluginBusAsyncRebuildAndStreamingResidency() {
    using namespace Kite;
    bool ok = true;

    const std::filesystem::path prevAssetDir = FileSystem::GetAssetDirectory();
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "kite_m35_scatter_streaming";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir / "foliage", ec);
    FileSystem::SetAssetDirectory(dir);

    const bool didInitJobs = !JobSystem::IsInitialized();
    if (didInitJobs) JobSystem::Init(2);

    PluginRuntime::RegistrationRegistry registry;
    PluginServiceSession session(registry);
    std::string bindErr;
    ok &= Check(session.Bind(bindErr), "Session Bind for streaming test");

    Scene scene;
    SceneTransactionHistory history;
    session.SetSceneTransactionHistory(scene.GetInstanceId(), &history);

    PluginRuntime::NativePlugin helperPlugin;
    ok &= Check(LoadMockHelper(session, registry, helperPlugin), "Load M35 B2 helper");

    SDK::EditorServices editorServices{};
    editorServices.StructSize = sizeof(editorServices);
    editorServices.Version = SDK::Version;
    editorServices.User = &editorServices;
    editorServices.Context = [](void* u) -> const void* { return u; };
    editorServices.RegisterInspector = [](void*, std::uint64_t, const char*, SDK::InspectorDraw, void*) -> bool {
        return true;
    };
    editorServices.Text = [](void*, const char*) {};
    editorServices.DragFloat = [](void*, const char*, float*, float) -> bool { return false; };
    editorServices.Button = [](void*, const char*) -> bool { return false; };
    KiteEditorHost_BindV1(&editorServices);
    session.SetEditorServices(KiteEditorHost_GetV1(), nullptr);

    LoadedTestDll foliageRt{};
    LoadedTestDll foliageEd{};
    ok &= Check(foliageRt.Load<0>(
                    KITE_TEST_FOLIAGE_RUNTIME_DLL_PATH,
                    "kite.foliage", "FoliageRuntime",
                    Plugin::ModuleKind::Runtime, Plugin::ProductKind::Runtime,
                    KiteRuntimeHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint(),
                    session, registry),
                "Load FoliageRuntime DLL");
    ok &= Check(foliageEd.Load<1>(
                    KITE_TEST_FOLIAGE_EDITOR_DLL_PATH,
                    "kite.foliage", "FoliageEditor",
                    Plugin::ModuleKind::Runtime, Plugin::ProductKind::Runtime,
                    KiteEditorHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint(),
                    session, registry),
                "Load FoliageEditor DLL");

    {
        std::vector<RegisteredEntityTemplateInfo> templates;
        session.GetRegisteredEntityTemplates(templates);
        bool foundTemplate = false;
        for (const auto& tmpl : templates) {
            if (tmpl.TemplateId == "kite.foliage/FoliageVolumeTemplate") {
                foundTemplate = (tmpl.DisplayName == "Foliage Volume" &&
                                 tmpl.ComponentTypeId == "kite.foliage/FoliageVolume" &&
                                 tmpl.ActivatePanelId == "kite.foliage/PaintMode");
            }
        }
        ok &= Check(foundTemplate,
                    "FoliageEditor must register kite.foliage/FoliageVolumeTemplate activating kite.foliage/PaintMode");

        std::vector<RegisteredEditorPanelInfo> panels;
        session.GetRegisteredEditorPanels(panels);
        bool foundToolbarPanel = false;
        for (const auto& p : panels) {
            if (p.PanelId == "kite.foliage/PaintMode") {
                foundToolbarPanel = (p.DefaultSlot == SDK::EditorPanelSlot::ViewportToolbar &&
                                     p.HasViewportBottomBar);
            }
        }
        ok &= Check(foundToolbarPanel,
                    "FoliageEditor must register kite.foliage/PaintMode in ViewportToolbar with bottom bar");
    }

    using FnFindVol = void* (*)(std::uint64_t, std::uint64_t) noexcept;
    using FnRebuildAsync = bool (*)(void*, std::int32_t, std::int32_t, std::uint32_t) noexcept;
    using FnTickStream = void (*)(void*, float, float) noexcept;
    using FnStreamStats = KiteFoliage::CellStreamingStats (*)(const void*) noexcept;
    using FnDirtyCount = std::uint32_t (*)(const void*) noexcept;
    using FnIsResident = bool (*)(const void*, std::int32_t, std::int32_t) noexcept;
    using FnApplyBrush = std::uint32_t (*)(void*, std::uint64_t, std::uint64_t, std::uint8_t,
                                           float, float, float, float, float, float, std::uint32_t,
                                           const char*, float) noexcept;
    using FnLastUndoBytes = std::uint32_t (*)() noexcept;

    auto fnFindVol = foliageRt.Resolve<FnFindVol>("kite_foliage_find_volume");
    auto fnRebuildAsync = foliageRt.Resolve<FnRebuildAsync>("kite_foliage_rebuild_cell_async");
    auto fnTickStream = foliageRt.Resolve<FnTickStream>("kite_foliage_tick_streaming");
    auto fnStreamStats = foliageRt.Resolve<FnStreamStats>("kite_foliage_get_streaming_stats");
    auto fnDirtyCount = foliageRt.Resolve<FnDirtyCount>("kite_foliage_get_dirty_cell_count");
    auto fnIsResident = foliageRt.Resolve<FnIsResident>("kite_foliage_is_cell_resident");
    auto fnApplyBrush = foliageEd.Resolve<FnApplyBrush>("kite_foliage_editor_apply_brush");
    auto fnLastUndoBytes = foliageEd.Resolve<FnLastUndoBytes>("kite_foliage_editor_get_last_undo_bytes");

    ok &= Check(fnFindVol && fnRebuildAsync && fnTickStream && fnStreamStats &&
                    fnDirtyCount && fnIsResident && fnApplyBrush && fnLastUndoBytes,
                "Resolve FoliageRuntime & FoliageEditor streaming/brush C exports");

    // Prepare 2-cell KTDC FOLI container at cell (0,0) and cell (4,0)
    std::vector<KiteFoliage::FoliageSpatialCell> containerCells(2);
    containerCells[0].CellX = 0;
    containerCells[0].CellZ = 0;
    containerCells[0].CellSizeMeters = 64.0f;
    containerCells[0].BoundsMin = {0.0f, 0.0f, 0.0f};
    containerCells[0].BoundsMax = {64.0f, 16.0f, 64.0f};
    containerCells[0].Species.resize(1);
    containerCells[0].Species[0].SpeciesId = "OakTree";
    containerCells[0].Species[0].LODCount = 1u;
    containerCells[0].Species[0].Instances.resize(2);
    containerCells[0].Species[0].Instances[0].TransformRow0[3] = 20.0f;
    containerCells[0].Species[0].Instances[0].TransformRow2[3] = 20.0f;
    containerCells[0].Species[0].Instances[0].ScaleBias = 1.0f;
    containerCells[0].Species[0].Instances[1].TransformRow0[3] = 35.0f;
    containerCells[0].Species[0].Instances[1].TransformRow2[3] = 35.0f;
    containerCells[0].Species[0].Instances[1].ScaleBias = 1.0f;
    containerCells[0].Species[0].VisibilityBitmask = {~0ull};

    containerCells[1].CellX = 4;
    containerCells[1].CellZ = 0;
    containerCells[1].CellSizeMeters = 64.0f;
    containerCells[1].BoundsMin = {256.0f, 0.0f, 0.0f};
    containerCells[1].BoundsMax = {320.0f, 16.0f, 64.0f};
    containerCells[1].Species.resize(1);
    containerCells[1].Species[0].SpeciesId = "OakTree";
    containerCells[1].Species[0].LODCount = 1u;
    containerCells[1].Species[0].Instances.resize(1);
    containerCells[1].Species[0].Instances[0].TransformRow0[3] = 280.0f;
    containerCells[1].Species[0].Instances[0].TransformRow2[3] = 32.0f;
    containerCells[1].Species[0].Instances[0].ScaleBias = 1.0f;
    containerCells[1].Species[0].VisibilityBitmask = {~0ull};

    std::vector<std::uint8_t> ktdfBytes;
    ok &= Check(KiteFoliage::FoliageContainer::SerializeCellsToBytes(
                    containerCells, 64.0f, MockContractPlugin::s_AssetIO, MockContractPlugin::s_Owner, ktdfBytes),
                "Serialize KTDC FOLI streaming fixture");
    const auto packPath = dir / "ScatterStream.kitepak";
    PackageWriter writer;
    ok &= Check(writer.Begin(packPath) &&
                writer.AddData("foliage/stream_world.kitefoliagecells", ktdfBytes.data(), ktdfBytes.size(), 0, 0, false) &&
                writer.Finish(),
                "Write streaming KTPK fixture");
    FileSystem::MountPackage(packPath);
    FileSystem::SetStrictPackageMode(true);

    Entity foliageEnt = scene.CreateEntity("StreamingFoliageVolume");
    const std::string payload =
        "Visible=1\nEnableStreaming=1\nStreamInRadius=80.000\nStreamOutRadius=110.000\n"
        "CellSizeMeters=64.000\nTrunkCollisionRadiusMeters=45.000\nDataPath=foliage/stream_world.kitefoliagecells\n";
    ok &= Check(scene.DeserializeExtension(foliageEnt,
                                           MakePluginSectionName("kite.foliage/FoliageVolume"),
                                           MakePluginSectionLines(1u, false, false, payload)),
                "Deserialize kite.foliage/FoliageVolume onto entity");

    void* volPtr = fnFindVol(scene.GetInstanceId(), static_cast<std::uint64_t>(foliageEnt.GetUUID()));
    ok &= Check(volPtr != nullptr, "Locate tracked NativeFoliageVolume");
    if (volPtr) {
        auto* vol = static_cast<KiteFoliage::NativeFoliageVolume*>(volPtr);
        KiteFoliage::FoliageSpeciesRuntimeDesc desc{};
        desc.SpeciesId = "OakTree";
        desc.MinSpacingMeters = 2.0f;
        desc.DensityPerSqM = 0.08f;
        desc.MinScale = 0.9f;
        desc.MaxScale = 1.1f;
        vol->SpeciesPalette = {desc};

        // Trigger Start via component lifecycle or ReadIndexFromVfs + tick streaming
        ok &= Check(KiteFoliage::FoliageContainer::ReadIndexFromVfs(
                        "foliage/stream_world.kitefoliagecells",
                        MockContractPlugin::s_AssetIO, MockContractPlugin::s_Owner, vol->VfsIndex),
                    "Read VFS index for streaming");

        // Approach cell (0,0) at (32, 32)
        fnTickStream(volPtr, 32.0f, 32.0f);
        ok &= Check(fnIsResident(volPtr, 0, 0), "Streaming loads nearby cell (0,0)");
        ok &= Check(!fnIsResident(volPtr, 4, 0), "Streaming keeps far cell (4,0) non-resident");

        // Publish PluginBus world.terrain.modified overlapping only cell (0,0)
        SDK::Contracts::TerrainModifiedEventV1 evt{};
        evt.StructSize = sizeof(evt);
        evt.Version = SDK::Version;
        evt.SceneId = scene.GetInstanceId();
        evt.BoundsMin[0] = 5.0f;  evt.BoundsMin[1] = -5.0f; evt.BoundsMin[2] = 5.0f;
        evt.BoundsMax[0] = 20.0f; evt.BoundsMax[1] = 20.0f; evt.BoundsMax[2] = 20.0f;
        evt.ModificationMask = 1u;
        ok &= Check(MockContractPlugin::s_Bus->PublishPluginEvent(
                        MockContractPlugin::s_Bus->User,
                        MockContractPlugin::s_Owner,
                        evt.SceneId,
                        SDK::Contracts::kTerrainModifiedEventTopic,
                        &evt, sizeof(evt)) == SDK::PluginBusStatus::Ok,
                    "Publish world.terrain.modified event");
        ok &= Check(fnDirtyCount(volPtr) == 1u, "TerrainModified marks overlapping foliage cell dirty");

        // Async SubmitJob rebuild on dirty cell (0,0)
        ok &= Check(fnRebuildAsync(volPtr, 0, 0, 99u), "kite_foliage_rebuild_cell_async submits job");
        for (int spin = 0; spin < 250; ++spin) {
            session.Drain();
            JobSystem::PumpMainThreadCompletions();
            if (fnStreamStats(volPtr).PendingAsyncJobs == 0u) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        const auto stAfterAsync = fnStreamStats(volPtr);
        ok &= Check(stAfterAsync.PendingAsyncJobs == 0u, "session.Drain completes async scatter job");
        ok &= Check(fnDirtyCount(volPtr) == 0u, "Async rebuild clears dirty flag on cell (0,0)");

        // Exercise Editor DLL brush + SceneTransactionHistory undo/redo integration
        const std::uint32_t painted = fnApplyBrush(
            volPtr, evt.SceneId, static_cast<std::uint64_t>(foliageEnt.GetUUID()),
            static_cast<std::uint8_t>(KiteFoliageEditor::FoliageBrushMode::Paint),
            30.0f, 0.0f, 30.0f, 8.0f, 0.8f, 1.0f, 555u, "OakTree", 1.5f);
        ok &= Check(painted > 0u, "FoliageEditor Paint brush places instances");
        ok &= Check(fnLastUndoBytes() > 0u && fnLastUndoBytes() < 65536u,
                    "Cell-delta brush Undo stays < 64 KB");

        auto totalOakInVol = [&]() -> std::size_t {
            std::size_t sum = 0u;
            for (const auto& c : vol->Cells) {
                for (const auto& g : c.Species) {
                    if (g.SpeciesId == "OakTree") sum += g.Instances.size();
                }
            }
            return sum;
        };
        const auto countAfterPaint = totalOakInVol();
        ok &= Check(history.CanUndo() && history.Undo(scene), "SceneTransactionHistory::Undo reverts Foliage brush");
        ok &= Check(totalOakInVol() == countAfterPaint - painted,
                    "Undo restores exact pre-stroke instance count");
        ok &= Check(history.CanRedo() && history.Redo(scene), "SceneTransactionHistory::Redo reapplies Foliage brush");
        ok &= Check(totalOakInVol() == countAfterPaint,
                    "Redo restores exact post-stroke instance count");

        // Move observer past StreamOutRadius (x = 285 -> dist to cell (0,0) > 220m; cell (4,0) dist ~ 3m)
        fnTickStream(volPtr, 285.0f, 32.0f);
        ok &= Check(!fnIsResident(volPtr, 0, 0), "Hysteresis evicts cell (0,0) past StreamOutRadius");
        ok &= Check(fnIsResident(volPtr, 4, 0), "Hysteresis streams in cell (4,0) on approach");
    }

    FileSystem::SetStrictPackageMode(false);
    FileSystem::UnmountPackage();
    history.Clear();
    session.SetSceneTransactionHistory(scene.GetInstanceId(), nullptr);
    scene.Clear();
    session.Stop();
    foliageEd.Unload();
    foliageRt.Unload();
    helperPlugin.Stop();
    session.SetEditorServices(nullptr, nullptr);
    KiteEditorHost_UnbindV1(&editorServices);
    if (didInitJobs) JobSystem::Shutdown();
    FileSystem::SetAssetDirectory(prevAssetDir);
    std::filesystem::remove_all(dir, ec);
    return ok;
}

bool Test_EditorBrushesUndoAndDebugDefaults() {
    using namespace KiteFoliageEditor;
    bool ok = true;

    Kite::ViewportDebugDrawSettings dbg{};
    auto findChannel = [&](const char* name, bool& outEnabled) -> bool {
        for (const auto& ch : dbg.CustomChannels) {
            if (ch.first == name) {
                outEnabled = ch.second;
                return true;
            }
        }
        return false;
    };
    bool chCells = true, chPool = true, chBend = true;
    ok &= Check(findChannel("FoliageCells", chCells) && !chCells, "FoliageCells debug channel defaults false");
    ok &= Check(findChannel("FoliageCollisionPool", chPool) && !chPool, "FoliageCollisionPool debug channel defaults false");
    ok &= Check(findChannel("GrassBendMap", chBend) && !chBend, "GrassBendMap debug channel defaults false");

    KiteFoliage::NativeFoliageVolume vol{};
    vol.CellSizeMeters = 64.0f;
    KiteFoliage::FoliageSpeciesRuntimeDesc spOak{};
    spOak.SpeciesId = "Oak";
    spOak.MinSpacingMeters = 1.2f;
    KiteFoliage::FoliageSpeciesRuntimeDesc spBirch{};
    spBirch.SpeciesId = "Birch";
    spBirch.MinSpacingMeters = 1.2f;
    vol.SpeciesPalette = {spOak, spBirch};

    auto countSpecies = [&](const std::string& id) -> std::size_t {
        std::size_t n = 0u;
        for (const auto& c : vol.Cells) {
            for (const auto& g : c.Species) {
                if (g.SpeciesId == id) n += g.Instances.size();
            }
        }
        return n;
    };

    // 1. SinglePlace + Undo/Redo
    {
        FoliageBrushSettings s{};
        s.Mode = FoliageBrushMode::SinglePlace;
        s.SpeciesFilterId = "Oak";
        s.ScaleMultiplier = 1.35f;
        FoliageStrokeDelta d{};
        ok &= Check(FoliageBrushes::ApplyStroke(vol, s, 10.0f, 2.0f, 10.0f, &d) == 1u, "SinglePlace adds 1 instance");
        ok &= Check(d.EstimatedBytes() < FoliageStrokeDelta::kMaxStrokeBytes, "SinglePlace delta < 64 KB");
        ok &= Check(countSpecies("Oak") == 1u, "Oak count == 1");
        ok &= Check(d.ApplyBefore(vol) && countSpecies("Oak") == 0u, "SinglePlace undo");
        ok &= Check(d.ApplyAfter(vol) && countSpecies("Oak") == 1u, "SinglePlace redo");
    }

    // 2. Paint Oak & Birch + Undo/Redo
    {
        FoliageBrushSettings sOak{};
        sOak.Mode = FoliageBrushMode::Paint;
        sOak.RadiusMeters = 8.0f;
        sOak.Density = 0.8f;
        sOak.Seed = 11u;
        sOak.SpeciesFilterId = "Oak";
        FoliageStrokeDelta dOak{};
        const auto addedOak = FoliageBrushes::ApplyStroke(vol, sOak, 20.0f, 0.0f, 20.0f, &dOak);
        ok &= Check(addedOak > 2u && dOak.EstimatedBytes() < FoliageStrokeDelta::kMaxStrokeBytes,
                    "Paint brush adds instances with < 64 KB delta");

        FoliageBrushSettings sBirch = sOak;
        sBirch.Seed = 29u;
        sBirch.SpeciesFilterId = "Birch";
        FoliageStrokeDelta dBirch{};
        ok &= Check(FoliageBrushes::ApplyStroke(vol, sBirch, 20.0f, 0.0f, 20.0f, &dBirch) > 2u,
                    "Paint Birch instances");
    }

    // 3. DensityScale + Undo
    {
        const float preScale = vol.Cells[0].Species[0].Instances[0].ScaleBias;
        FoliageBrushSettings s{};
        s.Mode = FoliageBrushMode::DensityScale;
        s.RadiusMeters = 25.0f;
        s.ScaleMultiplier = 1.5f;
        s.SpeciesFilterId = "Oak";
        FoliageStrokeDelta d{};
        ok &= Check(FoliageBrushes::ApplyStroke(vol, s, 20.0f, 0.0f, 20.0f, &d) > 0u, "DensityScale modifies Oak");
        ok &= Check(std::abs(vol.Cells[0].Species[0].Instances[0].ScaleBias - preScale * 1.5f) < 1e-3f,
                    "DensityScale updates ScaleBias");
        ok &= Check(d.ApplyBefore(vol) &&
                        std::abs(vol.Cells[0].Species[0].Instances[0].ScaleBias - preScale) < 1e-4f,
                    "DensityScale undo restores ScaleBias");
    }

    // 4. ReSeed + Undo
    {
        const auto preSeed = vol.Cells[0].Species[0].Instances[0].Seed;
        FoliageBrushSettings s{};
        s.Mode = FoliageBrushMode::ReSeed;
        s.RadiusMeters = 25.0f;
        s.Seed = 909u;
        s.SpeciesFilterId = "Oak";
        FoliageStrokeDelta d{};
        ok &= Check(FoliageBrushes::ApplyStroke(vol, s, 20.0f, 0.0f, 20.0f, &d) > 0u, "ReSeed modifies Oak");
        ok &= Check(vol.Cells[0].Species[0].Instances[0].Seed != preSeed, "ReSeed updates instance seeds");
        ok &= Check(d.ApplyBefore(vol) && vol.Cells[0].Species[0].Instances[0].Seed == preSeed,
                    "ReSeed undo restores original seeds");
    }

    // 5. SpeciesFilter + Undo
    {
        const auto birchBefore = countSpecies("Birch");
        const auto oakBefore = countSpecies("Oak");
        FoliageBrushSettings s{};
        s.Mode = FoliageBrushMode::SpeciesFilter;
        s.RadiusMeters = 25.0f;
        s.SpeciesFilterId = "Oak";
        FoliageStrokeDelta d{};
        ok &= Check(FoliageBrushes::ApplyStroke(vol, s, 20.0f, 0.0f, 20.0f, &d) == birchBefore,
                    "SpeciesFilter strips non-target Birch while keeping Oak");
        ok &= Check(countSpecies("Birch") == 0u && countSpecies("Oak") == oakBefore,
                    "SpeciesFilter result verified");
        ok &= Check(d.ApplyBefore(vol) && countSpecies("Birch") == birchBefore,
                    "SpeciesFilter undo restores Birch");
    }

    // 6. Erase + Undo
    {
        const auto oakBefore = countSpecies("Oak");
        FoliageBrushSettings s{};
        s.Mode = FoliageBrushMode::Erase;
        s.RadiusMeters = 25.0f;
        s.SpeciesFilterId = "Oak";
        FoliageStrokeDelta d{};
        ok &= Check(FoliageBrushes::ApplyStroke(vol, s, 20.0f, 0.0f, 20.0f, &d) == oakBefore,
                    "Erase removes Oak inside radius");
        ok &= Check(countSpecies("Oak") == 0u, "Oak count == 0 after Erase");
        ok &= Check(d.ApplyBefore(vol) && countSpecies("Oak") == oakBefore,
                    "Erase undo restores Oak count");
    }

    // Overlay segments off when flags false, non-empty when flags true
    std::vector<FoliageOverlayLineSegment> segs;
    FoliageBrushOverlayFlags offFlags{};
    FoliageBrushes::BuildOverlaySegments(vol, offFlags, 20.0f, 20.0f, segs);
    ok &= Check(segs.empty(), "Overlay segments empty when debug flags default false");
    FoliageBrushOverlayFlags onFlags{true, true, false};
    FoliageBrushes::BuildOverlaySegments(vol, onFlags, 20.0f, 20.0f, segs);
    ok &= Check(!segs.empty(), "Overlay segments emitted when FoliageCells / FoliageCollisionPool toggled");

    return ok;
}

} // namespace

int main() {
    bool allOk = true;
    allOk &= Test_PoissonClusteringSplineAndAlbedo();
    allOk &= Test_PluginBusAsyncRebuildAndStreamingResidency();
    allOk &= Test_EditorBrushesUndoAndDebugDefaults();
    if (!allOk) {
        std::cerr << "FoliageScatterTests FAILED\n";
        return 1;
    }
    std::cout << "FoliageScatterTests PASSED\n";
    return 0;
}
