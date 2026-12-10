#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneTransactionHistory.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>

#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainContainer.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <sstream>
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
              const char* expectedSdkFingerprint,
              Kite::PluginServiceSession& session,
              Kite::PluginRuntime::RegistrationRegistry& registry,
              Kite::Plugin::ModuleKind kind = Kite::Plugin::ModuleKind::Runtime,
              Kite::Plugin::ProductKind product = Kite::Plugin::ProductKind::Runtime,
              const char* toolchainFp = nullptr) {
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
        req.Expected.Kind = kind;
        req.Expected.Product = product;
        req.Expected.Configuration = CurrentBuildConfig();
        req.Expected.SdkFingerprint = expectedSdkFingerprint;
        req.Expected.ToolchainFingerprint = toolchainFp ? toolchainFp : KiteRuntimeHost_ToolchainFingerprint();
        session.Attach(req);

        std::string diag;
        if (!Plugin.LoadStatic(req, mod, registry, diag)) {
            std::cerr << "[FAIL] LoadStatic(" << expectedModuleName << "): " << diag << "\n";
            return false;
        }
        return true;
    }

    template <typename T>
    T ResolveSymbol(const char* name) const {
        return Handle ? reinterpret_cast<T>(GetProcAddress(Handle, name)) : nullptr;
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
    static constexpr const char* kPluginId = "kite.test.m34a1helper";
    static constexpr const char* kModuleName = "MockM34A1Helper";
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

Kite::SDK::EditorServices MakeDummyEditorServices() {
    Kite::SDK::EditorServices editorServices{};
    editorServices.StructSize = sizeof(editorServices);
    editorServices.Version = Kite::SDK::Version;
    editorServices.User = &editorServices;
    editorServices.Context = [](void* u) -> const void* { return u; };
    editorServices.RegisterInspector = [](void*, std::uint64_t, const char* typeId,
                                          Kite::SDK::InspectorDraw draw, void*) -> bool {
        return typeId && draw;
    };
    editorServices.Text = [](void*, const char*) {};
    editorServices.DragFloat = [](void*, const char*, float*, float) -> bool { return false; };
    editorServices.Button = [](void*, const char*) -> bool { return false; };
    return editorServices;
}

bool Test_LayerStackBlendingMuteSoloLockAndPerf() {
    bool ok = true;
    KiteTerrain::NativeTerrain t{};
    t.Width = 65u;
    t.Depth = 65u;
    t.ChunkSize = 33u;
    t.SplatResolutionPerChunk = 16u;
    t.Spacing = 2.0f;
    t.MinHeight = -20.0f;
    t.MaxHeight = 80.0f;
    t.EnsureRuntimeStorage(true);
    std::fill(t.Heights.begin(), t.Heights.end(), 5.0f);
    t.LayerStack.EnsureBaseCaptured(t);

    const std::uint32_t addId = t.LayerStack.CreateLayer(
        "SculptAdd", KiteTerrain::TerrainEditLayerKind::Sculpt, KiteTerrain::TerrainLayerBlendMode::Add, 0.5f);
    const std::uint32_t maxId = t.LayerStack.CreateLayer(
        "PlateauMax", KiteTerrain::TerrainEditLayerKind::Stamp, KiteTerrain::TerrainLayerBlendMode::Max, 1.0f);
    const std::uint32_t minId = t.LayerStack.CreateLayer(
        "CutMin", KiteTerrain::TerrainEditLayerKind::Stamp, KiteTerrain::TerrainLayerBlendMode::Min, 1.0f);
    const std::uint32_t alphaId = t.LayerStack.CreateLayer(
        "FlattenAlpha", KiteTerrain::TerrainEditLayerKind::Sculpt, KiteTerrain::TerrainLayerBlendMode::Alpha, 0.5f);

    ok &= Check(t.LayerStack.WriteHeightDelta(t, addId, 10u, 10u, 8.0f, 255u), "Write Add delta");
    ok &= Check(t.LayerStack.WriteHeightDelta(t, maxId, 12u, 12u, 14.0f, 255u), "Write Max target");
    ok &= Check(t.LayerStack.WriteHeightDelta(t, minId, 14u, 14u, 2.0f, 255u), "Write Min target");
    ok &= Check(t.LayerStack.WriteHeightDelta(t, alphaId, 16u, 16u, 15.0f, 255u), "Write Alpha target");

    const auto t0 = std::chrono::steady_clock::now();
    t.LayerStack.RecompositeChunks(t, {0u});
    const double msChunk = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::cout << "[INFO] RecompositeChunks(1 chunk) elapsed=" << msChunk << " ms\n";
    ok &= Check(msChunk < 5.0, "RecompositeChunks must complete quickly (< 2ms typical, <5ms CI headroom)");

    ok &= Check(std::abs(t.Heights[10u * t.Width + 10u] - 9.0f) < 1e-4f, "Add blend with opacity 0.5 -> 9.0");
    ok &= Check(std::abs(t.Heights[12u * t.Width + 12u] - 14.0f) < 1e-4f, "Max blend -> 14.0");
    ok &= Check(std::abs(t.Heights[14u * t.Width + 14u] - 2.0f) < 1e-4f, "Min blend -> 2.0");
    ok &= Check(std::abs(t.Heights[16u * t.Width + 16u] - 10.0f) < 1e-4f, "Alpha blend 0.5 toward 15 from 5 -> 10.0");

    auto* addLayer = t.LayerStack.FindLayer(addId);
    addLayer->Flags &= ~KiteTerrain::TerrainLayerFlag_Visible;
    t.LayerStack.RecompositeChunks(t, {0u});
    ok &= Check(std::abs(t.Heights[10u * t.Width + 10u] - 5.0f) < 1e-4f, "Muted Add layer restores base height 5.0");

    auto* maxLayer = t.LayerStack.FindLayer(maxId);
    maxLayer->Flags |= KiteTerrain::TerrainLayerFlag_Solo;
    addLayer->Flags |= KiteTerrain::TerrainLayerFlag_Visible;
    t.LayerStack.RecompositeChunks(t, {0u});
    ok &= Check(std::abs(t.Heights[10u * t.Width + 10u] - 5.0f) < 1e-4f, "Non-solo layer suppressed while Solo active");
    ok &= Check(std::abs(t.Heights[12u * t.Width + 12u] - 14.0f) < 1e-4f, "Solo layer remains active");
    maxLayer->Flags &= ~KiteTerrain::TerrainLayerFlag_Solo;

    addLayer->Flags |= KiteTerrain::TerrainLayerFlag_Locked;
    ok &= Check(!t.LayerStack.WriteHeightDelta(t, addId, 10u, 10u, 99.0f, 255u), "Locked layer rejects WriteHeightDelta");

    return ok;
}

bool Test_KtdcV2LayrRoundTripAndV1Compat(Kite::PluginServiceSession& session,
                                         Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;
    Kite::PluginRuntime::NativePlugin helperPlugin;
    ok &= Check(LoadHelperPlugin(session, registry, helperPlugin), "Load helper plugin for KTDC v2 test");
    const auto* assetIO = MockHelperPlugin::s_AssetIO;
    const std::uint64_t owner = MockHelperPlugin::s_Owner;

    KiteTerrain::NativeTerrain src{};
    src.Width = 33u;
    src.Depth = 33u;
    src.ChunkSize = 33u;
    src.SplatResolutionPerChunk = 16u;
    src.Spacing = 2.0f;
    src.MinHeight = -20.0f;
    src.MaxHeight = 80.0f;
    src.EnsureRuntimeStorage(true);
    for (std::uint32_t z = 0u; z < src.Depth; ++z) {
        for (std::uint32_t x = 0u; x < src.Width; ++x) {
            src.Heights[z * src.Width + x] = 3.0f + 0.1f * static_cast<float>(x);
        }
    }
    src.LayerStack.EnsureBaseCaptured(src);
    const std::uint32_t lid = src.LayerStack.CreateLayer(
        "MountainBump", KiteTerrain::TerrainEditLayerKind::Sculpt, KiteTerrain::TerrainLayerBlendMode::Add, 0.75f);
    ok &= Check(src.LayerStack.WriteHeightDelta(src, lid, 8u, 8u, 12.0f, 255u), "Write delta into LAYR v2");
    src.LayerStack.RecompositeAll(src);

    std::vector<std::uint8_t> ktdcV2Bytes;
    ok &= Check(KiteTerrain::TerrainContainer::SerializeToBytes(src, assetIO, owner, ktdcV2Bytes),
                "Serialize KTDC TERR v2 with LAYR section");

    KiteTerrain::NativeTerrain dst{};
    ok &= Check(KiteTerrain::TerrainContainer::DeserializeFromBytes(
                    ktdcV2Bytes.data(), ktdcV2Bytes.size(), assetIO, owner, dst),
                "Deserialize KTDC TERR v2");
    ok &= Check(dst.LayerStack.Initialized && dst.LayerStack.EditLayers.size() == 1u,
                "LAYR section restored edit layer");
    ok &= Check(dst.LayerStack.EditLayers[0].Name == "MountainBump" &&
                    std::abs(dst.LayerStack.EditLayers[0].Opacity - 0.75f) < 1e-5f,
                "LAYR metadata preserved across roundtrip");
    ok &= Check(std::abs(dst.LayerStack.BaseHeights[8u * 33u + 8u] - 3.8f) < 1e-4f,
                "Bit-exact float BaseHeights preserved separately from composited CHKH");
    ok &= Check(std::abs(dst.Heights[8u * 33u + 8u] - (3.8f + 9.0f)) < 1e-2f,
                "Composited height matches 3.8 + 12 * 0.75");

    KiteTerrain::NativeTerrain v1Src{};
    v1Src.Width = 33u;
    v1Src.Depth = 33u;
    v1Src.ChunkSize = 33u;
    v1Src.SplatResolutionPerChunk = 16u;
    v1Src.EnsureRuntimeStorage(true);
    std::fill(v1Src.Heights.begin(), v1Src.Heights.end(), 4.5f);
    std::vector<std::uint8_t> v1Bytes;
    ok &= Check(KiteTerrain::TerrainContainer::SerializeToBytes(v1Src, assetIO, owner, v1Bytes),
                "Serialize M33 v1-compatible container (no LAYR)");
    KiteTerrain::NativeTerrain v1Dst{};
    ok &= Check(KiteTerrain::TerrainContainer::DeserializeFromBytes(v1Bytes.data(), v1Bytes.size(), assetIO, owner, v1Dst),
                "Deserialize M33 v1-compatible container");
    ok &= Check(v1Dst.LayerStack.Initialized && v1Dst.LayerStack.EditLayers.empty() &&
                    std::abs(v1Dst.LayerStack.BaseHeights[0] - 4.5f) < 1e-2f,
                "Legacy container initializes BaseHeights cleanly");

    helperPlugin.Stop();
    return ok;
}

bool Test_NonDestructiveSplineMoveAndDelete(Kite::PluginServiceSession& session,
                                            Kite::PluginRuntime::RegistrationRegistry& registry,
                                            const std::filesystem::path& tempDir) {
    bool ok = true;
    const bool initPhysHere = !Kite::PhysicsEngine::IsInitialized();
    if (initPhysHere) Kite::PhysicsEngine::Init();
    struct PhysGuard {
        bool Owned = false;
        ~PhysGuard() { if (Owned && Kite::PhysicsEngine::IsInitialized()) Kite::PhysicsEngine::Shutdown(); }
    } physGuard{initPhysHere};

    auto editorServices = MakeDummyEditorServices();
    KiteEditorHost_BindV1(&editorServices);
    session.SetEditorServices(KiteEditorHost_GetV1(), nullptr);

    Kite::PluginRuntime::NativePlugin helperPlugin;
    ok &= Check(LoadHelperPlugin(session, registry, helperPlugin), "Load helper plugin for spline-sync test");

    LoadedTestDll terrainRuntimeDll, terrainEditorDll, splineRuntimeDll;
    ok &= Check(terrainRuntimeDll.Load<0>(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, "kite.terrain", "TerrainRuntime",
                                          KiteRuntimeHost_SdkFingerprint(), session, registry),
                "Load TerrainRuntime");
    ok &= Check(terrainEditorDll.Load<1>(KITE_TEST_TERRAIN_EDITOR_DLL_PATH, "kite.terrain", "TerrainEditor",
                                         KiteEditorHost_SdkFingerprint(), session, registry),
                "Load TerrainEditor");
    ok &= Check(splineRuntimeDll.Load<2>(KITE_TEST_SPLINE_RUNTIME_DLL_PATH, "kite.spline", "SplineRuntime",
                                         KiteRuntimeHost_SdkFingerprint(), session, registry),
                "Load SplineRuntime");
    if (!ok) {
        session.SetEditorServices(nullptr, nullptr);
        KiteEditorHost_UnbindV1(&editorServices);
        return false;
    }

    using FnGetHeight = bool (*)(const void*, std::uint32_t, std::uint32_t, float*) noexcept;
    using FnSaveKtdc = bool (*)(void*, const char*) noexcept;
    using FnCarveSpline = std::uint32_t (*)(std::uint64_t, std::uint64_t, std::uint64_t, float, std::int32_t, float) noexcept;
    using FnSplineSetPoint = bool (*)(void*, std::uint32_t, const float*, const float*, const float*, float, float) noexcept;
    using FnSplineNotify = void (*)(void*) noexcept;

    auto fnGetHeight = terrainRuntimeDll.ResolveSymbol<FnGetHeight>("kite_terrain_get_height");
    auto fnSaveKtdc = terrainRuntimeDll.ResolveSymbol<FnSaveKtdc>("kite_terrain_save_ktdc");
    auto fnCarveSpline = terrainEditorDll.ResolveSymbol<FnCarveSpline>("kite_terrain_editor_carve_spline");
    auto fnSplineSetPoint = splineRuntimeDll.ResolveSymbol<FnSplineSetPoint>("kite_spline_set_point");
    auto fnSplineNotify = splineRuntimeDll.ResolveSymbol<FnSplineNotify>("kite_spline_notify_modified");
    ok &= Check(fnGetHeight && fnSaveKtdc && fnCarveSpline && fnSplineSetPoint && fnSplineNotify,
                "Resolve terrain & spline C-ABI symbols");

    const std::filesystem::path prevAssetDir = Kite::FileSystem::GetAssetDirectory();
    Kite::FileSystem::SetAssetDirectory(tempDir);
    const auto* assetIO = MockHelperPlugin::s_AssetIO;
    const std::uint64_t helperOwner = MockHelperPlugin::s_Owner;

    KiteTerrain::NativeTerrain slope{};
    slope.Width = 65u;
    slope.Depth = 65u;
    slope.ChunkSize = 33u;
    slope.SplatResolutionPerChunk = 16u;
    slope.Spacing = 2.0f;
    slope.Elevation = 0.0f;
    slope.MinHeight = -20.0f;
    slope.MaxHeight = 80.0f;
    slope.EnsureRuntimeStorage(true);
    auto baseFn = [](std::uint32_t x, std::uint32_t z) -> float {
        return 3.0f + 0.04f * static_cast<float>(x) + 0.02f * static_cast<float>(z);
    };
    for (std::uint32_t z = 0u; z < slope.Depth; ++z) {
        for (std::uint32_t x = 0u; x < slope.Width; ++x) {
            slope.Heights[z * slope.Width + x] = baseFn(x, z);
        }
    }
    ok &= Check(KiteTerrain::TerrainContainer::SaveToVfsProject(
                    "terrain/layered_sync.kiteterrain", slope, assetIO, helperOwner),
                "Save base slope KTDC");
    slope.DataPath = "terrain/layered_sync.kiteterrain";

    std::uint64_t savedSplineUuid = 0u;
    std::string savedTerrainText;
    {
        Kite::Scene scene;
        Kite::SceneTransactionHistory history;
        session.SetSceneTransactionHistory(scene.GetInstanceId(), &history);

        Kite::Entity terrainEnt = scene.CreateEntity("Terrain1");
        terrainEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        const std::uint64_t terrainUuid = static_cast<std::uint64_t>(terrainEnt.GetUUID());
        ok &= Check(scene.DeserializeExtension(
                        terrainEnt, MakePluginSectionName("kite.terrain/Terrain"),
                        MakePluginSectionLines(2u, true, false, slope.Write())),
                    "Deserialize terrain in scene 1");

        Kite::Entity splineEnt = scene.CreateEntity("Road1");
        splineEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        savedSplineUuid = static_cast<std::uint64_t>(splineEnt.GetUUID());
        const std::string sp1 =
            "spline-native-v2 6.0 1.0 0 0 1 0 0.05 4.0 - 0 0 - 0.0 0 2 0 "
            "16.0 10.0 32.0 0 0 0 0 0 0 6.0 0.0 0 0 "
            "96.0 10.0 32.0 0 0 0 0 0 0 6.0 0.0 0 0";
        ok &= Check(scene.DeserializeExtension(
                        splineEnt, MakePluginSectionName("kite.spline/Spline"),
                        MakePluginSectionLines(2u, true, false, sp1)),
                    "Deserialize spline in scene 1");

        ok &= Check(fnCarveSpline(scene.GetInstanceId(), terrainUuid, savedSplineUuid, 4.0f, -1, 0.0f) > 0u,
                    "Carve spline into non-destructive SplineCarve layer");

        const std::uint64_t tOwner = terrainRuntimeDll.Plugin.GetHostApi()->owner_id;
        void* tComp = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, tOwner, {scene.GetInstanceId(), terrainUuid}, "kite.terrain/Terrain");
        float hAtZ16 = 0.0f;
        ok &= Check(tComp && fnGetHeight(tComp, 24u, 16u, &hAtZ16) && std::abs(hAtZ16 - 10.0f) < 0.1f,
                    "Carved corridor raised to 10.0");
        ok &= Check(fnSaveKtdc(tComp, "terrain/layered_sync_v2.kiteterrain"),
                    "Save carved KTDC TERR v2 LAYR");

        slope.DataPath = "terrain/layered_sync_v2.kiteterrain";
        savedTerrainText = slope.Write();
        history.Clear();
        scene.Clear();
    }

    {
        Kite::PhysicsScene phys{};
        Kite::Scene scene2;
        Kite::Entity terrainEnt2 = scene2.CreateEntityWithUUID(Kite::UUID(), "Terrain2");
        terrainEnt2.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        const std::uint64_t terrainUuid2 = static_cast<std::uint64_t>(terrainEnt2.GetUUID());
        ok &= Check(scene2.DeserializeExtension(
                        terrainEnt2, MakePluginSectionName("kite.terrain/Terrain"),
                        MakePluginSectionLines(2u, true, false, savedTerrainText)),
                    "Reload carved KTDC v2 terrain into scene 2");

        Kite::Entity splineEnt2 = scene2.CreateEntityWithUUID(Kite::UUID(savedSplineUuid), "Road2");
        splineEnt2.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        const std::string sp1 =
            "spline-native-v2 6.0 1.0 0 0 1 0 0.05 4.0 - 0 0 - 0.0 0 2 0 "
            "16.0 10.0 32.0 0 0 0 0 0 0 6.0 0.0 0 0 "
            "96.0 10.0 32.0 0 0 0 0 0 0 6.0 0.0 0 0";
        ok &= Check(scene2.DeserializeExtension(
                        splineEnt2, MakePluginSectionName("kite.spline/Spline"),
                        MakePluginSectionLines(2u, true, false, sp1)),
                    "Reload spline with linked UUID into scene 2");

        scene2.OnRuntimeStart(&phys);

        const std::uint64_t tOwner = terrainRuntimeDll.Plugin.GetHostApi()->owner_id;
        const std::uint64_t sOwner = splineRuntimeDll.Plugin.GetHostApi()->owner_id;
        void* tComp = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, tOwner, {scene2.GetInstanceId(), terrainUuid2}, "kite.terrain/Terrain");
        void* sComp = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, sOwner, {scene2.GetInstanceId(), savedSplineUuid}, "kite.spline/Spline");
        ok &= Check(tComp != nullptr && sComp != nullptr, "Resolve reloaded terrain & spline components");

        const float newP0[3]{16.0f, 12.0f, 96.0f};
        const float newP1[3]{96.0f, 12.0f, 96.0f};
        ok &= Check(fnSplineSetPoint(sComp, 0u, newP0, nullptr, nullptr, 6.0f, 0.0f) &&
                        fnSplineSetPoint(sComp, 1u, newP1, nullptr, nullptr, 6.0f, 0.0f),
                    "Move spline control points to z = 96");
        fnSplineNotify(sComp);

        float oldCorridorAfterMove = 0.0f, newCorridorAfterMove = 0.0f;
        ok &= Check(fnGetHeight(tComp, 24u, 16u, &oldCorridorAfterMove), "Sample old corridor z=32 after move");
        ok &= Check(fnGetHeight(tComp, 24u, 48u, &newCorridorAfterMove), "Sample new corridor z=96 after move");
        ok &= Check(std::abs(oldCorridorAfterMove - baseFn(24u, 16u)) < 2e-3f,
                    "Old corridor must restore to original BaseHeights when spline moves");
        ok &= Check(std::abs(newCorridorAfterMove - 12.0f) < 0.1f,
                    "New corridor must auto-carve to moved spline elevation 12.0");

        scene2.DestroyEntity(splineEnt2);
        float newCorridorAfterDelete = 0.0f;
        ok &= Check(fnGetHeight(tComp, 24u, 48u, &newCorridorAfterDelete), "Sample z=96 after spline delete");
        ok &= Check(std::abs(newCorridorAfterDelete - baseFn(24u, 48u)) < 2e-3f,
                    "Deleting linked spline must restore underlying BaseHeights cleanly");

        scene2.OnRuntimeStop();
        scene2.Clear();
    }

    Kite::FileSystem::SetAssetDirectory(prevAssetDir);
    splineRuntimeDll.Unload();
    terrainEditorDll.Unload();
    terrainRuntimeDll.Unload();
    helperPlugin.Stop();
    session.SetEditorServices(nullptr, nullptr);
    KiteEditorHost_UnbindV1(&editorServices);
    return ok;
}

bool Test_AsyncErosionDeterminismAndFlowAutoSplat(Kite::PluginServiceSession& session,
                                                 Kite::PluginRuntime::RegistrationRegistry& registry,
                                                 const std::filesystem::path& tempDir) {
    bool ok = true;
    auto editorServices = MakeDummyEditorServices();
    KiteEditorHost_BindV1(&editorServices);
    session.SetEditorServices(KiteEditorHost_GetV1(), nullptr);

    Kite::PluginRuntime::NativePlugin helperPlugin;
    ok &= Check(LoadHelperPlugin(session, registry, helperPlugin), "Load helper plugin for erosion test");

    LoadedTestDll terrainRuntimeDll, terrainEditorDll;
    ok &= Check(terrainRuntimeDll.Load<0>(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, "kite.terrain", "TerrainRuntime",
                                          KiteRuntimeHost_SdkFingerprint(), session, registry),
                "Load TerrainRuntime for erosion test");
    ok &= Check(terrainEditorDll.Load<1>(KITE_TEST_TERRAIN_EDITOR_DLL_PATH, "kite.terrain", "TerrainEditor",
                                         KiteEditorHost_SdkFingerprint(), session, registry),
                "Load TerrainEditor for erosion test");
    if (!ok) {
        session.SetEditorServices(nullptr, nullptr);
        KiteEditorHost_UnbindV1(&editorServices);
        return false;
    }

    using FnRunErosion = bool (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t, float) noexcept;
    using FnIsPending = bool (*)(const void*) noexcept;
    using FnGetMasks = std::uint32_t (*)(const void*, std::uint8_t*, std::uint8_t*, std::uint32_t) noexcept;
    using FnGetHeight = bool (*)(const void*, std::uint32_t, std::uint32_t, float*) noexcept;
    using FnGetSplat = bool (*)(const void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint8_t*) noexcept;
    using FnLayerCount = std::uint32_t (*)(const void*) noexcept;
    using FnLayerGetInfo = bool (*)(const void*, std::uint32_t, std::uint32_t*, std::uint8_t*, std::uint8_t*,
                                    float*, std::uint32_t*, std::uint64_t*, char*, std::uint32_t) noexcept;
    using FnLayerSetProps = bool (*)(void*, std::uint32_t, std::uint8_t, float, std::uint32_t) noexcept;
    using FnRecomposite = bool (*)(void*) noexcept;
    using FnAutoSplat = std::uint32_t (*)(std::uint64_t, std::uint64_t) noexcept;

    auto fnRunErosion = terrainRuntimeDll.ResolveSymbol<FnRunErosion>("kite_terrain_run_erosion_async");
    auto fnIsPending = terrainRuntimeDll.ResolveSymbol<FnIsPending>("kite_terrain_is_erosion_pending");
    auto fnGetMasks = terrainRuntimeDll.ResolveSymbol<FnGetMasks>("kite_terrain_get_erosion_masks");
    auto fnGetHeight = terrainRuntimeDll.ResolveSymbol<FnGetHeight>("kite_terrain_get_height");
    auto fnGetSplat = terrainRuntimeDll.ResolveSymbol<FnGetSplat>("kite_terrain_get_splat_pixel");
    auto fnLayerCount = terrainRuntimeDll.ResolveSymbol<FnLayerCount>("kite_terrain_layer_count");
    auto fnLayerGetInfo = terrainRuntimeDll.ResolveSymbol<FnLayerGetInfo>("kite_terrain_layer_get_info");
    auto fnLayerSetProps = terrainRuntimeDll.ResolveSymbol<FnLayerSetProps>("kite_terrain_layer_set_props");
    auto fnRecomposite = terrainRuntimeDll.ResolveSymbol<FnRecomposite>("kite_terrain_layer_recomposite_all");
    auto fnAutoSplat = terrainEditorDll.ResolveSymbol<FnAutoSplat>("kite_terrain_editor_run_autosplat");
    ok &= Check(fnRunErosion && fnIsPending && fnGetMasks && fnGetHeight && fnGetSplat &&
                    fnLayerCount && fnLayerGetInfo && fnLayerSetProps && fnRecomposite && fnAutoSplat,
                "Resolve erosion & auto-splat C-ABI symbols");

    const std::filesystem::path prevAssetDir = Kite::FileSystem::GetAssetDirectory();
    Kite::FileSystem::SetAssetDirectory(tempDir);
    const auto* assetIO = MockHelperPlugin::s_AssetIO;
    const std::uint64_t helperOwner = MockHelperPlugin::s_Owner;

    KiteTerrain::NativeTerrain mountain{};
    mountain.Width = 65u;
    mountain.Depth = 65u;
    mountain.ChunkSize = 33u;
    mountain.SplatResolutionPerChunk = 16u;
    mountain.Spacing = 2.0f;
    mountain.MinHeight = -20.0f;
    mountain.MaxHeight = 80.0f;
    mountain.Layers = {
        KiteTerrain::TerrainLayerInfo{"Grass",     {}, {}, {}, "Grass",     0.25f, 1.0f, 0.0f, {0.2f, 0.7f, 0.2f}, 0.0f, 25.0f, -50.0f, 50.0f},
        KiteTerrain::TerrainLayerInfo{"SlopeRock", {}, {}, {}, "Rock",      0.25f, 0.9f, 0.0f, {0.4f, 0.4f, 0.4f}, 25.0f, 90.0f, -50.0f, 50.0f},
        KiteTerrain::TerrainLayerInfo{"StreamBed", {}, {}, {}, "WetRock",   0.25f, 0.4f, 0.0f, {0.2f, 0.3f, 0.4f}, 0.0f, 90.0f, -50.0f, 50.0f},
        KiteTerrain::TerrainLayerInfo{"Alluvial",  {}, {}, {}, "Sediment",  0.25f, 0.8f, 0.0f, {0.6f, 0.5f, 0.3f}, 0.0f, 90.0f, -50.0f, 50.0f}
    };
    mountain.EnsureRuntimeStorage(true);
    for (std::uint32_t z = 0u; z < 65u; ++z) {
        for (std::uint32_t x = 0u; x < 65u; ++x) {
            const float dx = static_cast<float>(x) - 32.0f;
            const float dz = static_cast<float>(z) - 32.0f;
            const float r = std::hypot(dx, dz);
            mountain.Heights[z * 65u + x] = std::max(0.0f, 28.0f - 0.8f * r + 1.5f * std::sin(dx * 0.25f));
        }
    }
    ok &= Check(KiteTerrain::TerrainContainer::SaveToVfsProject(
                    "terrain/erosion_mountain.kiteterrain", mountain, assetIO, helperOwner),
                "Save mountain KTDC for erosion test");
    mountain.DataPath = "terrain/erosion_mountain.kiteterrain";

    auto waitUntilDone = [&](void* comp) {
        for (int i = 0; i < 1000 && fnIsPending(comp); ++i) {
            session.Drain();
            Kite::JobSystem::PumpMainThreadCompletions(1024u);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        session.Drain();
        Kite::JobSystem::PumpMainThreadCompletions(1024u);
    };

    {
        Kite::Scene scene;
        Kite::SceneTransactionHistory history;
        session.SetSceneTransactionHistory(scene.GetInstanceId(), &history);

        Kite::Entity m1 = scene.CreateEntity("Mountain1");
        m1.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        const std::uint64_t m1Uuid = static_cast<std::uint64_t>(m1.GetUUID());
        ok &= Check(scene.DeserializeExtension(
                        m1, MakePluginSectionName("kite.terrain/Terrain"),
                        MakePluginSectionLines(2u, true, false, mountain.Write())),
                    "Deserialize Mountain1");

        Kite::Entity m2 = scene.CreateEntity("Mountain2");
        m2.AddComponent<Kite::TransformComponent>(glm::vec3{200.0f, 0.0f, 0.0f});
        const std::uint64_t m2Uuid = static_cast<std::uint64_t>(m2.GetUUID());
        ok &= Check(scene.DeserializeExtension(
                        m2, MakePluginSectionName("kite.terrain/Terrain"),
                        MakePluginSectionLines(2u, true, false, mountain.Write())),
                    "Deserialize Mountain2");

        const std::uint64_t tOwner = terrainRuntimeDll.Plugin.GetHostApi()->owner_id;
        void* c1 = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, tOwner, {scene.GetInstanceId(), m1Uuid}, "kite.terrain/Terrain");
        void* c2 = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, tOwner, {scene.GetInstanceId(), m2Uuid}, "kite.terrain/Terrain");
        ok &= Check(c1 && c2, "Resolve Mountain1 and Mountain2 components");

        ok &= Check(fnRunErosion(c1, 2026u, 2000u, 6u, 36.0f), "Submit async erosion on Mountain1");
        waitUntilDone(c1);
        ok &= Check(!fnIsPending(c1), "ErosionPending cleared on Mountain1 after async job completion");

        ok &= Check(fnRunErosion(c2, 2026u, 2000u, 6u, 36.0f), "Submit async erosion with same seed on Mountain2");
        waitUntilDone(c2);
        ok &= Check(!fnIsPending(c2), "ErosionPending cleared on Mountain2 after async job completion");

        const std::uint32_t pixCount = 65u * 65u;
        std::vector<std::uint8_t> f1(pixCount), d1(pixCount), f2(pixCount), d2(pixCount);
        ok &= Check(fnGetMasks(c1, f1.data(), d1.data(), pixCount) == pixCount &&
                        fnGetMasks(c2, f2.data(), d2.data(), pixCount) == pixCount,
                    "Read R8_UNORM flow and deposition masks");

        bool sameHeights = true;
        bool anyErosionChange = false;
        for (std::uint32_t z = 0u; z < 65u; ++z) {
            for (std::uint32_t x = 0u; x < 65u; ++x) {
                float h1 = 0.0f, h2 = 0.0f;
                fnGetHeight(c1, x, z, &h1);
                fnGetHeight(c2, x, z, &h2);
                if (std::abs(h1 - h2) > 1e-6f) sameHeights = false;
                if (std::abs(h1 - mountain.Heights[z * 65u + x]) > 1e-3f) anyErosionChange = true;
            }
        }
        ok &= Check(anyErosionChange, "Async hydraulic + thermal erosion produced meaningful height changes");
        ok &= Check(sameHeights && f1 == f2 && d1 == d2,
                    "Seeded async erosion must be bit-deterministic across identical runs");

        ok &= Check(fnLayerCount(c1) >= 1u, "Erosion created non-destructive layer entry");
        std::uint32_t erId = 0u, erFlags = 0u;
        std::uint8_t erKind = 0u, erBlend = 0u;
        float erOpacity = 1.0f;
        ok &= Check(fnLayerGetInfo(c1, 0u, &erId, &erKind, &erBlend, &erOpacity, &erFlags, nullptr, nullptr, 0u) &&
                        erKind == 3u,
                    "Layer 0 is Erosion kind");
        ok &= Check(fnLayerSetProps(c1, erId, erBlend, erOpacity, erFlags & ~KiteTerrain::TerrainLayerFlag_Visible),
                    "Mute Erosion layer");
        fnRecomposite(c1);
        float unmutedPeak = 0.0f;
        fnGetHeight(c1, 32u, 32u, &unmutedPeak);
        ok &= Check(std::abs(unmutedPeak - 28.0f) < 1e-2f, "Muting Erosion layer restores original BaseHeight 28.0");
        ok &= Check(fnLayerSetProps(c1, erId, erBlend, erOpacity, erFlags | KiteTerrain::TerrainLayerFlag_Visible),
                    "Unmute Erosion layer");
        fnRecomposite(c1);

        ok &= Check(fnAutoSplat(scene.GetInstanceId(), m1Uuid) > 0u, "Run flowmap-aware Auto-Splat on Mountain1");
        std::uint32_t streamOrAlluvialSum = 0u;
        for (std::uint32_t cIdx = 0u; cIdx < 4u; ++cIdx) {
            for (std::uint32_t py = 0u; py < 16u; ++py) {
                for (std::uint32_t px = 0u; px < 16u; ++px) {
                    std::uint8_t w8[8]{};
                    if (fnGetSplat(c1, cIdx, px, py, w8)) {
                        streamOrAlluvialSum += static_cast<std::uint32_t>(w8[2]) + static_cast<std::uint32_t>(w8[3]);
                    }
                }
            }
        }
        ok &= Check(streamOrAlluvialSum > 0u, "Flowmap-driven Auto-Splat assigned non-zero StreamBed/Alluvial weights");

        history.Clear();
        scene.Clear();
    }

    Kite::FileSystem::SetAssetDirectory(prevAssetDir);
    terrainEditorDll.Unload();
    terrainRuntimeDll.Unload();
    helperPlugin.Stop();
    session.SetEditorServices(nullptr, nullptr);
    KiteEditorHost_UnbindV1(&editorServices);
    return ok;
}

bool Test_ApplyMaterialAssetsAndPackSeparateOrm(Kite::PluginServiceSession& session,
                                                Kite::PluginRuntime::RegistrationRegistry& registry,
                                                const std::filesystem::path& tempDir) {
    bool ok = true;
    auto editorServices = MakeDummyEditorServices();
    KiteEditorHost_BindV1(&editorServices);
    session.SetEditorServices(KiteEditorHost_GetV1(), nullptr);

    Kite::PluginRuntime::NativePlugin helperPlugin;
    ok &= Check(LoadHelperPlugin(session, registry, helperPlugin), "Load helper plugin for material drop test");

    LoadedTestDll terrainRuntimeDll, terrainEditorDll;
    ok &= Check(terrainRuntimeDll.Load<0>(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, "kite.terrain", "TerrainRuntime",
                                          KiteRuntimeHost_SdkFingerprint(), session, registry),
                "Load TerrainRuntime for material drop test");
    ok &= Check(terrainEditorDll.Load<1>(KITE_TEST_TERRAIN_EDITOR_DLL_PATH, "kite.terrain", "TerrainEditor",
                                         KiteEditorHost_SdkFingerprint(), session, registry),
                "Load TerrainEditor for material drop test");
    if (!ok) {
        session.SetEditorServices(nullptr, nullptr);
        KiteEditorHost_UnbindV1(&editorServices);
        return false;
    }

    using FnGetLayerMat = bool (*)(const void*, std::uint32_t, char*, std::uint32_t, char*, std::uint32_t,
                                   char*, std::uint32_t, char*, std::uint32_t, char*, std::uint32_t,
                                   float*, float*, float*, float*) noexcept;
    using FnApplyMat = bool (*)(std::uint64_t, std::uint64_t, std::uint32_t, const char*) noexcept;
    auto fnGetLayerMat = terrainRuntimeDll.ResolveSymbol<FnGetLayerMat>("kite_terrain_get_layer_material");
    auto fnApplyMat = terrainEditorDll.ResolveSymbol<FnApplyMat>("kite_terrain_editor_apply_layer_material_asset");
    ok &= Check(fnGetLayerMat && fnApplyMat, "Resolve layer material & apply-material C-ABI symbols");

    const std::filesystem::path assetRoot = tempDir / "mat_drop_assets";
    std::error_code ec;
    std::filesystem::create_directories(assetRoot / "materials", ec);
    std::filesystem::create_directories(assetRoot / "textures/Grass_Wild", ec);
    std::filesystem::create_directories(assetRoot / "meshes", ec);

    const std::filesystem::path prevAssetDir = Kite::FileSystem::GetAssetDirectory();
    Kite::FileSystem::SetAssetDirectory(assetRoot);
    const auto* assetIO = MockHelperPlugin::s_AssetIO;
    const std::uint64_t helperOwner = MockHelperPlugin::s_Owner;

    auto writeConstantPng = [&](const char* relPath, std::uint32_t w, std::uint32_t h, std::uint16_t val) {
        std::vector<std::uint16_t> px(static_cast<std::size_t>(w) * h * 3u, val);
        std::vector<std::uint8_t> png;
        const auto encSt = assetIO->EncodePng16(
            assetIO->User, helperOwner, w, h, 3u, px.data(),
            [](void* u, const void* ptr, std::uint64_t sz) -> bool {
                auto* dst = static_cast<std::vector<std::uint8_t>*>(u);
                const auto* b = static_cast<const std::uint8_t*>(ptr);
                if (b && sz > 0u) dst->assign(b, b + sz);
                return true;
            },
            &png);
        if (encSt != Kite::SDK::AssetIOStatus::Ok || png.empty()) return false;
        return assetIO->WriteProjectBinary(
                   assetIO->User, helperOwner, relPath, png.data(), png.size()) == Kite::SDK::AssetIOStatus::Ok;
    };

    const std::uint16_t aoVal = 46260u;  // ~180/255
    const std::uint16_t rghVal = 52428u; // ~204/255
    ok &= Check(writeConstantPng("textures/Grass_Wild/AO.png", 4u, 4u, aoVal), "Write test AO.png");
    ok &= Check(writeConstantPng("textures/Grass_Wild/Roughness.png", 8u, 8u, rghVal), "Write test Roughness.png");

    auto writeTextAsset = [&](const char* relPath, const std::string& body) {
        return assetIO->WriteProjectBinary(
                   assetIO->User, helperOwner, relPath, body.data(), body.size()) == Kite::SDK::AssetIOStatus::Ok;
    };

    ok &= Check(writeTextAsset("materials/Mossy_Ground.kiteasset",
        "# KiteFileIdentity: 1 111111\nMaterial {\n"
        "    name: \"Mossy_Ground\"\n"
        "    textureMode: \"PackedORM\"\n"
        "    albedoMap: \"textures/Mossy_Ground/B.png\"\n"
        "    normalMap: \"textures/Mossy_Ground/N.png\"\n"
        "    ormMap: \"textures/Mossy_Ground/ORM.png\"\n"
        "    albedoColor: [ 0.9 , 0.95 , 0.85 , 1 ]\n"
        "    metallic: 1\n"
        "    roughness: 0.9\n"
        "    uvTiling: [ 2 , 2 ]\n"
        "    useORMMap: true\n"
        "    useAlbedoMap: true\n"
        "    useNormalMap: true\n"
        "}\n"), "Write PackedORM Material fixture");

    ok &= Check(writeTextAsset("materials/Grass_Wild.kiteasset",
        "# KiteFileIdentity: 1 222222\nMaterial {\n"
        "    name: \"Grass_Wild\"\n"
        "    textureMode: \"SeparateMaps\"\n"
        "    albedoMap: \"textures/Grass_Wild/BaseColor.png\"\n"
        "    normalMap: \"textures/Grass_Wild/Normal.png\"\n"
        "    roughnessMap: \"textures/Grass_Wild/Roughness.png\"\n"
        "    occlusionMap: \"textures/Grass_Wild/AO.png\"\n"
        "    metallic: 0\n"
        "    roughness: 1\n"
        "    uvTiling: [ 1 , 1 ]\n"
        "    useRoughnessMap: true\n"
        "    useAOMap: true\n"
        "}\n"), "Write SeparateMaps Material fixture");

    ok &= Check(writeTextAsset("materials/Grass_Variant.kiteasset",
        "# KiteFileIdentity: 1 333333\nMaterialInstance {\n"
        "    name: \"Grass_Variant\"\n"
        "    parentMaterialPath: \"materials/Mossy_Ground.kiteasset\"\n"
        "    ScalarOverrides {\n"
        "        UVTiling: [4, 4]\n"
        "        Roughness: 0.75\n"
        "    }\n"
        "    TextureOverrides {\n"
        "        Albedo: \"textures/Mossy_Ground/AltB.png\"\n"
        "    }\n"
        "}\n"), "Write MaterialInstance fixture");

    ok &= Check(writeTextAsset("meshes/Rock.kiteasset", "Mesh {\n    name: \"Rock\"\n}\n"), "Write Mesh fixture");

    {
        Kite::Scene scene;
        Kite::Entity terrEnt = scene.CreateEntity("TerrainMatTest");
        terrEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        const std::uint64_t terrUuid = static_cast<std::uint64_t>(terrEnt.GetUUID());
        KiteTerrain::NativeTerrain terrain{};
        terrain.Width = 33u;
        terrain.Depth = 33u;
        terrain.ChunkSize = 33u;
        terrain.EnsureRuntimeStorage(true);
        ok &= Check(scene.DeserializeExtension(
                        terrEnt, MakePluginSectionName("kite.terrain/Terrain"),
                        MakePluginSectionLines(2u, true, false, terrain.Write())),
                    "Deserialize test terrain entity");

        const std::uint64_t tOwner = terrainRuntimeDll.Plugin.GetHostApi()->owner_id;
        void* comp = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, tOwner, {scene.GetInstanceId(), terrUuid}, "kite.terrain/Terrain");
        ok &= Check(comp != nullptr, "Resolve terrain component");

        const std::string absMossy = (assetRoot / "materials/Mossy_Ground.kiteasset").generic_string();
        ok &= Check(fnApplyMat(scene.GetInstanceId(), terrUuid, 0u, absMossy.c_str()),
                    "Apply PackedORM Material via ContentBrowser-style absolute path");

        char n[128]{}, t[64]{}, a[260]{}, nr[260]{}, o[260]{};
        float rgb[3]{}, tile = 0.0f, rgh = 0.0f, met = 1.0f;
        ok &= Check(fnGetLayerMat(comp, 0u, n, sizeof(n), t, sizeof(t), a, sizeof(a), nr, sizeof(nr), o, sizeof(o),
                                  rgb, &tile, &rgh, &met),
                    "Read Layer 0 after PackedORM drop");
        ok &= Check(std::string(n) == "Mossy_Ground" &&
                        std::string(a) == "textures/Mossy_Ground/B.png" &&
                        std::string(nr) == "textures/Mossy_Ground/N.png" &&
                        std::string(o) == "textures/Mossy_Ground/ORM.png" &&
                        std::abs(tile - 0.5f) < 1e-4f &&
                        std::abs(rgh - 0.9f) < 1e-4f &&
                        std::abs(met - 0.0f) < 1e-4f,
                    "Layer 0 populated PackedORM fields cleanly with zeroed MetallicScale");

        ok &= Check(fnApplyMat(scene.GetInstanceId(), terrUuid, 1u, "materials/Grass_Wild.kiteasset"),
                    "Apply SeparateMaps Material and auto-pack ORM.png");
        ok &= Check(fnGetLayerMat(comp, 1u, n, sizeof(n), t, sizeof(t), a, sizeof(a), nr, sizeof(nr), o, sizeof(o),
                                  rgb, &tile, &rgh, &met),
                    "Read Layer 1 after SeparateMaps drop");
        ok &= Check(std::string(n) == "Grass_Wild" &&
                        std::string(a) == "textures/Grass_Wild/BaseColor.png" &&
                        std::string(nr) == "textures/Grass_Wild/Normal.png" &&
                        std::string(o) == "textures/Grass_Wild/Grass_Wild_ORM.png" &&
                        std::abs(tile - 0.25f) < 1e-4f &&
                        std::abs(rgh - 1.0f) < 1e-4f &&
                        std::abs(met - 0.0f) < 1e-4f,
                    "Layer 1 generated packed ORM and mapped SeparateMaps cleanly");

        // Verify packed ORM pixel channels (R=AO, G=Roughness, B=0).
        std::vector<std::uint8_t> packedBytes;
        ok &= Check(assetIO->ReadVfsBinary(
                        assetIO->User, helperOwner, "textures/Grass_Wild/Grass_Wild_ORM.png",
                        [](void* u, const void* ptr, std::uint64_t sz) -> bool {
                            auto* dst = static_cast<std::vector<std::uint8_t>*>(u);
                            const auto* b = static_cast<const std::uint8_t*>(ptr);
                            if (b && sz > 0u) dst->assign(b, b + sz);
                            return true;
                        },
                        &packedBytes) == Kite::SDK::AssetIOStatus::Ok && !packedBytes.empty(),
                    "Read generated Grass_Wild_ORM.png");
        struct DecodedCheck { std::uint32_t W = 0u, H = 0u; std::uint16_t R = 0u, G = 0u, B = 0u; } dec{};
        ok &= Check(assetIO->DecodeImage16(
                        assetIO->User, helperOwner, packedBytes.data(), packedBytes.size(), 4u,
                        [](void* u, std::uint32_t w, std::uint32_t h, std::uint32_t ch,
                           const std::uint16_t* px, std::uint64_t) -> bool {
                            auto* out = static_cast<DecodedCheck*>(u);
                            out->W = w;
                            out->H = h;
                            if (px && w > 0u && h > 0u && ch >= 3u) {
                                out->R = px[0];
                                out->G = px[1];
                                out->B = px[2];
                            }
                            return true;
                        },
                        &dec) == Kite::SDK::AssetIOStatus::Ok,
                    "Decode generated Grass_Wild_ORM.png");
        ok &= Check(dec.W == 8u && dec.H == 8u &&
                        std::abs(static_cast<int>(dec.R) - static_cast<int>(aoVal)) <= 257 &&
                        std::abs(static_cast<int>(dec.G) - static_cast<int>(rghVal)) <= 257 &&
                        dec.B == 0u,
                    "Generated ORM PNG encodes AO in R, Roughness in G, and Metallic=0 in B at max(8x8) size");

        ok &= Check(fnApplyMat(scene.GetInstanceId(), terrUuid, 2u, "materials/Grass_Variant.kiteasset"),
                    "Apply MaterialInstance inheriting parent Material");
        ok &= Check(fnGetLayerMat(comp, 2u, n, sizeof(n), t, sizeof(t), a, sizeof(a), nr, sizeof(nr), o, sizeof(o),
                                  rgb, &tile, &rgh, &met),
                    "Read Layer 2 after MaterialInstance drop");
        ok &= Check(std::string(n) == "Grass_Variant" &&
                        std::string(a) == "textures/Mossy_Ground/AltB.png" &&
                        std::string(nr) == "textures/Mossy_Ground/N.png" &&
                        std::string(o) == "textures/Mossy_Ground/ORM.png" &&
                        std::abs(tile - 1.0f) < 1e-4f &&
                        std::abs(rgh - 0.75f) < 1e-4f,
                    "Layer 2 resolved parent + MaterialInstance overrides");

        ok &= Check(!fnApplyMat(scene.GetInstanceId(), terrUuid, 0u, "meshes/Rock.kiteasset"),
                    "Reject non-Material Mesh .kiteasset cleanly");
        ok &= Check(fnGetLayerMat(comp, 0u, n, sizeof(n), t, sizeof(t), a, sizeof(a), nr, sizeof(nr), o, sizeof(o),
                                  rgb, &tile, &rgh, &met) &&
                        std::string(n) == "Mossy_Ground",
                    "Layer 0 remains unchanged after rejected Mesh drop");

        scene.Clear();
    }

    Kite::FileSystem::SetAssetDirectory(prevAssetDir);
    terrainEditorDll.Unload();
    terrainRuntimeDll.Unload();
    helperPlugin.Stop();
    session.SetEditorServices(nullptr, nullptr);
    KiteEditorHost_UnbindV1(&editorServices);
    return ok;
}

} // namespace

int main() {
    std::cout << "Running KiteTerrainLayerAndErosionTests (" << CurrentBuildConfig() << ")...\n";
    Kite::RegisterCoreEngineSubsystems();
    auto& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll: " << dagErr << "\n";
        return 1;
    }

    Kite::PluginRuntime::RegistrationRegistry registry;
    Kite::PluginServiceSession session(registry);
    std::string bindErr;
    if (!session.Bind(bindErr)) {
        std::cerr << "[FAIL] PluginServiceSession::Bind: " << bindErr << "\n";
        subsystems.ShutdownAll();
        return 1;
    }

    const auto stamp = static_cast<std::uint64_t>(
        std::chrono::high_resolution_clock::now().time_since_epoch().count());
    const std::filesystem::path tempRoot =
        std::filesystem::temp_directory_path() / ("kite_m34_layer_erosion_" + std::to_string(stamp));
    std::error_code ec;
    std::filesystem::create_directories(tempRoot, ec);

    bool ok = true;
    ok &= Test_LayerStackBlendingMuteSoloLockAndPerf();
    ok &= Test_KtdcV2LayrRoundTripAndV1Compat(session, registry);
    ok &= Test_NonDestructiveSplineMoveAndDelete(session, registry, tempRoot);
    ok &= Test_AsyncErosionDeterminismAndFlowAutoSplat(session, registry, tempRoot);
    ok &= Test_ApplyMaterialAssetsAndPackSeparateOrm(session, registry, tempRoot);

    std::filesystem::remove_all(tempRoot, ec);
    session.Stop();
    subsystems.ShutdownAll();

    std::cout << (ok ? "[PASS] KiteTerrainLayerAndErosionTests\n" : "[FAIL] KiteTerrainLayerAndErosionTests\n");
    return ok ? 0 : 1;
}
