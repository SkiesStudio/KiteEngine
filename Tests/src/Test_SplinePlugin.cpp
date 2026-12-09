#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/AssetSerializer.hpp>
#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/NavigationComponents.hpp>
#include <Kite/Navigation/NavTypes.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneNavigationBridge.hpp>
#include <Kite/SceneTransactionHistory.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>

#include <KiteSpline/NativeSpline.hpp>
#include <KiteSpline/SplineCurve.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << "\n";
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
    Kite::PluginRuntime::PluginDescriptor DescriptorCopy{};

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
              const char* expectedSdkFingerprint,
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
        if (!s_ActiveDesc[Slot] || !s_ActiveStart[Slot] || !s_ActiveStop[Slot]) {
            std::cerr << "[FAIL] Missing plugin exports in " << utf8Path << "\n";
            return false;
        }

        Kite::PluginRuntime::StaticModule mod{};
        mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* {
            return s_ActiveDesc[Slot]();
        };
        mod.Start = [](const Kite::PluginRuntime::PluginHostApi* host) noexcept -> bool {
            return s_ActiveStart[Slot](host);
        };
        mod.Stop = []() noexcept {
            s_ActiveStop[Slot]();
        };

        Kite::PluginRuntime::LoadRequest req{};
        req.Expected.PluginId = expectedPluginId;
        req.Expected.ModuleName = expectedModuleName;
        // NativePlugin::LoadStatic requires Runtime identity in LoadRequest::Expected;
        // Editor services are still supplied by PluginServiceSession::SetEditorServices.
        (void)kind;
        (void)product;
        req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
        req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
        req.Expected.Configuration = CurrentBuildConfig();
        req.Expected.SdkFingerprint = expectedSdkFingerprint;
        req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
        session.Attach(req);

        std::string diag;
        if (!Plugin.LoadStatic(req, mod, registry, diag)) {
            std::cerr << "[FAIL] NativePlugin::LoadStatic(" << expectedModuleName << "): " << diag << "\n";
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

struct HeadlessEditorStub {
    struct InspectorEntry {
        std::string TypeId;
        Kite::SDK::InspectorDraw Draw = nullptr;
        void* User = nullptr;
    };
    inline static std::vector<InspectorEntry> s_Inspectors;
    inline static bool s_NextButtonHit = false;
    inline static std::string s_TargetButtonLabel;
    inline static int s_DragFloatCount = 0;

    Kite::SDK::EditorServices Services{};
    Kite::EditorViewportToolHostCallbacks ViewportHost{};

    void Bind(Kite::PluginServiceSession& session) {
        s_Inspectors.clear();
        Services = {};
        Services.StructSize = sizeof(Services);
        Services.Version = Kite::SDK::Version;
        Services.User = this;
        Services.Context = [](void* u) -> const void* { return u; };
        Services.RegisterInspector = [](void*, std::uint64_t, const char* typeId,
                                        Kite::SDK::InspectorDraw draw, void* user) -> bool {
            if (!typeId || !draw) return false;
            s_Inspectors.push_back({typeId, draw, user});
            return true;
        };
        Services.Text = [](void*, const char*) {};
        Services.DragFloat = [](void*, const char*, float*, float) -> bool {
            ++s_DragFloatCount;
            return false;
        };
        Services.Button = [](void*, const char* label) -> bool {
            if (s_NextButtonHit && label && s_TargetButtonLabel == label) {
                s_NextButtonHit = false;
                return true;
            }
            return false;
        };
        KiteEditorHost_BindV1(&Services);
        session.SetEditorServices(KiteEditorHost_GetV1(), nullptr);

        ViewportHost = {};
        ViewportHost.User = this;
        ViewportHost.CanDraw = [](void*) -> bool { return true; };
        ViewportHost.DragVec3 = [](void*, const char*, float*, float) -> bool { return false; };
        ViewportHost.SliderFloat = [](void*, const char*, float*, float, float) -> bool { return false; };
        ViewportHost.Checkbox = [](void*, const char*, std::uint8_t*) -> bool { return false; };
        ViewportHost.Combo = [](void*, const char*, std::int32_t*, const char* const*, std::uint32_t) -> bool { return false; };
        ViewportHost.AssetPicker = [](void*, const char*, char*, std::uint32_t, const char*) -> bool { return false; };
        session.SetEditorViewportToolHost(&ViewportHost, nullptr);
    }

    void Unbind(Kite::PluginServiceSession& session) {
        session.SetEditorViewportToolHost(nullptr, nullptr);
        session.SetEditorServices(nullptr, nullptr);
        KiteEditorHost_UnbindV1(this);
        s_Inspectors.clear();
    }
};

// Mock consumer plugin to query PluginBus, WorldQuery, Events, Physics Raycasts, and Component raw ptrs
struct MockConsumerPlugin {
    static constexpr const char* kPluginId = "kite.test.spline_consumer";
    static constexpr const char* kModuleId = "SplineConsumerRuntime";
    inline static std::uint64_t s_Owner = 0u;
    inline static const Kite::SDK::RuntimeServices* s_Runtime = nullptr;
    inline static const Kite::SDK::PhysicsService* s_Physics = nullptr;
    inline static const Kite::SDK::PluginBusService* s_Bus = nullptr;
    inline static const Kite::SDK::WorldQueryService* s_WorldQuery = nullptr;
    inline static const Kite::SDK::EditorViewportToolService* s_ViewportTool = nullptr;

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Owner = host->owner_id;
        auto getSvc = [&](std::uint32_t id, std::uint32_t sz) {
            return host->get_service(host->user_data, id, sz);
        };
        s_Runtime = static_cast<const Kite::SDK::RuntimeServices*>(
            getSvc(Kite::SDK::RuntimeService, Kite::SDK::kRuntimeServicesV1Size));
        s_Physics = static_cast<const Kite::SDK::PhysicsService*>(
            getSvc(Kite::SDK::PhysicsServiceId, sizeof(Kite::SDK::PhysicsService)));
        s_Bus = static_cast<const Kite::SDK::PluginBusService*>(
            getSvc(Kite::SDK::PluginBusServiceId, sizeof(Kite::SDK::PluginBusService)));
        s_WorldQuery = static_cast<const Kite::SDK::WorldQueryService*>(
            getSvc(Kite::SDK::WorldQueryServiceId, sizeof(Kite::SDK::WorldQueryService)));
        s_ViewportTool = static_cast<const Kite::SDK::EditorViewportToolService*>(
            getSvc(Kite::SDK::EditorViewportToolServiceId, sizeof(Kite::SDK::EditorViewportToolService)));
        return s_Runtime && s_Physics && s_Bus && s_WorldQuery && s_ViewportTool;
    }
    static void StopPlugin() noexcept {
        s_Owner = 0u;
        s_Runtime = nullptr;
        s_Physics = nullptr;
        s_Bus = nullptr;
        s_WorldQuery = nullptr;
        s_ViewportTool = nullptr;
    }
};

class SplineProbeScript final : public Kite::ScriptableEntity {
};

bool LoadMockConsumer(Kite::PluginServiceSession& session,
                      Kite::PluginRuntime::RegistrationRegistry& registry,
                      Kite::PluginRuntime::NativePlugin& outPlugin) {
    Kite::PluginRuntime::StaticModule mod{};
    mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* {
        static const Kite::PluginRuntime::PluginDescriptor desc{
            sizeof(Kite::PluginRuntime::PluginDescriptor),
            Kite::PluginRuntime::kPluginAbiVersion,
            MockConsumerPlugin::kPluginId,
            MockConsumerPlugin::kModuleId,
            CurrentBuildConfig(),
            KiteRuntimeHost_SdkFingerprint(),
            KiteRuntimeHost_ToolchainFingerprint()
        };
        return &desc;
    };
    mod.Start = &MockConsumerPlugin::StartPlugin;
    mod.Stop = &MockConsumerPlugin::StopPlugin;

    Kite::PluginRuntime::LoadRequest req{};
    req.Expected.PluginId = MockConsumerPlugin::kPluginId;
    req.Expected.ModuleName = MockConsumerPlugin::kModuleId;
    req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
    req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
    req.Expected.Configuration = CurrentBuildConfig();
    req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
    req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
    session.Attach(req);

    std::string diag;
    return outPlugin.LoadStatic(req, mod, registry, diag);
}

bool Test_CurveMathAndParallelTransport() {
    bool ok = true;
    KiteSpline::NativeSpline spline;
    spline.Mode = KiteSpline::SplineInterpolationMode::CatmullRom;
    spline.ClosedLoop = false;
    spline.ControlPoints.clear();

    // Vertical + spiral climbing curve: tests parallel transport where naive +Y cross would gimbal lock
    const int steps = 8;
    for (int i = 0; i < steps; ++i) {
        const float t = static_cast<float>(i);
        KiteSpline::SplineControlPoint cp{};
        cp.Position = {std::cos(t * 0.4f) * 2.0f, t * 4.0f, std::sin(t * 0.4f) * 2.0f};
        cp.Width = 6.0f + 0.5f * t;
        cp.RollDeg = t * 15.0f;
        cp.SurfaceTagId = 42u;
        spline.ControlPoints.push_back(cp);
    }

    Kite::SDK::Transform xf{};
    xf.Rotation[0] = 1.0f;
    xf.Scale[0] = xf.Scale[1] = xf.Scale[2] = 1.0f;

    KiteSpline::SplineArcLengthTable table;
    table.Build(spline, xf, 16u);
    const float totalLen = table.TotalLength();
    ok &= Check(totalLen > 25.0f, "Vertical climbing spline must produce positive total arc length");

    KiteSpline::SplineFrameSample prev{};
    for (int i = 0; i <= 40; ++i) {
        const float d = totalLen * (static_cast<float>(i) / 40.0f);
        const auto s = table.SampleAtDistance(d);
        auto norm3 = [](const float v[3]) { return std::sqrt(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]); };
        auto dot3 = [](const float a[3], const float b[3]) { return a[0]*b[0] + a[1]*b[1] + a[2]*b[2]; };
        ok &= Check(std::abs(norm3(s.Tangent) - 1.0f) < 1e-3f &&
                    std::abs(norm3(s.Up) - 1.0f) < 1e-3f &&
                    std::abs(norm3(s.Right) - 1.0f) < 1e-3f &&
                    std::abs(dot3(s.Tangent, s.Up)) < 1e-3f &&
                    std::abs(dot3(s.Tangent, s.Right)) < 1e-3f &&
                    std::abs(dot3(s.Up, s.Right)) < 1e-3f,
                    "Parallel-transport frames on climbing curve must stay strictly orthonormal");
        if (i > 0) {
            // Check adjacent up vectors do not suddenly invert 180 deg
            ok &= Check(dot3(prev.Up, s.Up) > 0.25f,
                        "Parallel-transport frame must avoid sudden gimbal sign-flip discontinuities");
        }
        prev = s;
    }

    const auto midSample = table.SampleAtDistance(totalLen * 0.5f);
    const float probe[3] = {
        midSample.Position[0] + midSample.Right[0] * 1.25f,
        midSample.Position[1] + midSample.Right[1] * 1.25f,
        midSample.Position[2] + midSample.Right[2] * 1.25f
    };
    const auto closest = table.ClosestPoint(probe);
    ok &= Check(std::abs(closest.Distance - totalLen * 0.5f) < 0.35f,
                "ClosestPoint on climbing curve must match expected arc-length coordinate");

    const auto scatter = table.SampleScatterTransforms(3.0f, 1.5f);
    ok &= Check(scatter.size() >= 6u, "SampleScatterTransforms must populate staggered placement samples");

    // Verify v1 -> v2 read migration & all 4 interpolation modes roundtrip
    KiteSpline::NativeSpline migrated;
    ok &= Check(migrated.Read("spline-native-v1 12.0 0.5 3 0 0 0 10 2 0 20 0 5"),
                "NativeSpline::Read must migrate legacy spline-native-v1 payloads");
    ok &= Check(migrated.ControlPoints.size() == 3u && std::abs(migrated.ControlPoints[1].Position[1] - 2.0f) < 1e-4f,
                "Migrated v1 control points must preserve positions");
    migrated.Mode = KiteSpline::SplineInterpolationMode::CubicBezier;
    migrated.ClosedLoop = true;
    migrated.MaterialPath = "Assets/Materials/Road Surface.kiteasset";
    migrated.ControlPoints[1].RollDeg = 22.5f;
    migrated.ControlPoints[1].SurfaceTagId = 99u;
    const std::string v3Text = migrated.Write();
    KiteSpline::NativeSpline decodedV3;
    ok &= Check(v3Text.rfind("spline-native-v3", 0) == 0 && decodedV3.Read(v3Text) &&
                decodedV3.Mode == KiteSpline::SplineInterpolationMode::CubicBezier &&
                decodedV3.ClosedLoop &&
                decodedV3.MaterialPath == "Assets/Materials/Road Surface.kiteasset" &&
                std::abs(decodedV3.ControlPoints[1].RollDeg - 22.5f) < 1e-3f &&
                decodedV3.ControlPoints[1].SurfaceTagId == 99u,
                "spline-native-v3 must roundtrip all authored fields including spaces in paths");

    const std::string explicitV2 =
        "spline-native-v2 8 1 2 1 1 0 0.05 4 h:4173736574732f526f6164204d61742e6b6974656173736574 1 1 - 0 77 2 0 "
        "0 0 0 -2 0 0 2 0 0 8 0 0 77 "
        "10 0 0 -2 0 0 2 0 0 8 15 0 77";
    KiteSpline::NativeSpline decodedExplicitV2;
    ok &= Check(decodedExplicitV2.Read(explicitV2) &&
                decodedExplicitV2.Mode == KiteSpline::SplineInterpolationMode::CubicBezier &&
                decodedExplicitV2.ClosedLoop &&
                decodedExplicitV2.MaterialPath == "Assets/Road Mat.kiteasset" &&
                decodedExplicitV2.DefaultSurfaceTagId == 77u &&
                decodedExplicitV2.ControlPoints.size() == 2u &&
                std::abs(decodedExplicitV2.ControlPoints[1].RollDeg - 15.0f) < 1e-3f &&
                decodedExplicitV2.ControlPoints[0].TangentMode == KiteSpline::SplineKnotTangentMode::Free,
                "NativeSpline::Read must losslessly migrate legacy spline-native-v2 payloads");

    return ok;
}

bool Test_FullSplineDllLifecycle(Kite::PluginServiceSession& session,
                                 Kite::PluginRuntime::RegistrationRegistry& registry,
                                 const std::filesystem::path& tempAssetDir) {
    bool ok = true;

    HeadlessEditorStub editorStub;
    editorStub.Bind(session);

    LoadedTestDll runtimeDll;
    LoadedTestDll editorDll;
    ok &= Check(runtimeDll.Load<0>(
                    KITE_TEST_SPLINE_RUNTIME_DLL_PATH,
                    "kite.spline", "SplineRuntime",
                    Kite::Plugin::ModuleKind::Runtime, Kite::Plugin::ProductKind::Runtime,
                    KiteRuntimeHost_SdkFingerprint(),
                    session, registry),
                "Load real KiteTestSplineRuntimeDll");
    ok &= Check(editorDll.Load<1>(
                    KITE_TEST_SPLINE_EDITOR_DLL_PATH,
                    "kite.spline", "SplineEditor",
                    Kite::Plugin::ModuleKind::Editor, Kite::Plugin::ProductKind::Editor,
                    KiteEditorHost_SdkFingerprint(),
                    session, registry),
                "Load real KiteTestSplineEditorDll");

    {
        std::vector<Kite::RegisteredEntityTemplateInfo> templates;
        session.GetRegisteredEntityTemplates(templates);
        bool foundTemplate = false;
        for (const auto& tmpl : templates) {
            if (tmpl.TemplateId == "kite.spline/SplineTemplate") {
                foundTemplate = (tmpl.DisplayName == "Spline" &&
                                 tmpl.ComponentTypeId == "kite.spline/Spline" &&
                                 tmpl.ActivatePanelId == "kite.spline/EditMode");
            }
        }
        ok &= Check(foundTemplate,
                    "SplineEditor must register kite.spline/SplineTemplate activating kite.spline/EditMode");

        std::vector<Kite::RegisteredEditorPanelInfo> panels;
        session.GetRegisteredEditorPanels(panels);
        bool foundToolbarPanel = false;
        for (const auto& p : panels) {
            if (p.PanelId == "kite.spline/EditMode") {
                foundToolbarPanel = (p.DefaultSlot == Kite::SDK::EditorPanelSlot::ViewportToolbar &&
                                     p.HasViewportBottomBar);
            }
        }
        ok &= Check(foundToolbarPanel,
                    "SplineEditor must register kite.spline/EditMode in ViewportToolbar with bottom bar");
    }

    Kite::PluginRuntime::NativePlugin consumerPlugin;
    ok &= Check(LoadMockConsumer(session, registry, consumerPlugin), "Load mock consumer plugin");
    if (!ok) return false;

    using FnSetPoint = bool (*)(void*, std::uint32_t, const float*, const float*, const float*, float, float) noexcept;
    using FnNotifyMod = void (*)(void*) noexcept;
    using FnSetProfile = void (*)(void*, std::uint32_t) noexcept;
    using FnRebuildNow = void (*)(void*) noexcept;
    using FnSetDeformer = void (*)(void*, const char*) noexcept;
    using FnGetPoint = bool (*)(void*, std::uint32_t, float*, float*, float*, float*, float*) noexcept;
    using FnGetPointCount = std::uint32_t (*)(void*) noexcept;
    auto fnSetPoint = runtimeDll.ResolveSymbol<FnSetPoint>("kite_spline_set_point");
    auto fnNotifyMod = runtimeDll.ResolveSymbol<FnNotifyMod>("kite_spline_notify_modified");
    auto fnSetProfile = runtimeDll.ResolveSymbol<FnSetProfile>("kite_spline_set_profile");
    auto fnRebuildNow = runtimeDll.ResolveSymbol<FnRebuildNow>("kite_spline_rebuild_now");
    auto fnSetDeformer = runtimeDll.ResolveSymbol<FnSetDeformer>("kite_spline_set_deformer_mesh");
    auto fnGetPoint = runtimeDll.ResolveSymbol<FnGetPoint>("kite_spline_get_point");
    auto fnGetPointCount = runtimeDll.ResolveSymbol<FnGetPointCount>("kite_spline_get_point_count");
    ok &= Check(fnSetPoint && fnNotifyMod && fnSetProfile && fnRebuildNow && fnSetDeformer && fnGetPoint && fnGetPointCount,
                "SplineRuntime C-ABI bridge symbols must be exported from real DLL");

    {
        Kite::PhysicsScene physicsScene{};
        Kite::Scene scene;
        Kite::SceneTransactionHistory history;
        const std::uint64_t sceneId = scene.GetInstanceId();
        scene.OnRuntimeStart(&physicsScene);
        scene.OnRuntimeStop(&physicsScene);

        // Prepare a real NavMeshVolume so M31 walkable emission + InvalidateWalkableBounds are tested live
        Kite::Entity navVolEnt = scene.CreateEntity("RoadNavVol");
        navVolEnt.AddComponent<Kite::TransformComponent>(glm::vec3{10.0f, 1.0f, 0.0f});
        auto& navVol = navVolEnt.AddComponent<Kite::NavMeshVolumeComponent>();
        navVol.HalfExtents = glm::vec3{40.0f, 8.0f, 40.0f};
        navVol.GeometrySourceMask = Kite::NavGeoSource_ExternalProviders;
        navVol.EnableDynamicObstacles = true;

        Kite::Entity splineEnt = scene.CreateEntity("RoadSpline");
        splineEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f, 0.0f, 0.0f});
        const std::uint64_t splineUuid = static_cast<std::uint64_t>(splineEnt.GetUUID());

        // Build custom v2 spline along +X from 0 to 20
        KiteSpline::NativeSpline authored;
        authored.Mode = KiteSpline::SplineInterpolationMode::CatmullRom;
        authored.ProfileKind = KiteSpline::SplineProfileKind::CrownedRoadWithCurbs;
        authored.Width = 6.0f;
        authored.DefaultSurfaceTagId = 19u;
        authored.CustomProfile = {
            {-3.0f, -0.5f, 0.0f, 0u},
            {-2.5f,  0.0f, 0.25f, 0u},
            { 2.5f,  0.0f, 0.75f, 0u},
            { 3.0f, -0.5f, 1.0f, 0u}
        };
        authored.ControlPoints = {
            KiteSpline::SplineControlPoint{{0.0f, 0.0f, 0.0f}, {-2.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, 6.0f, 0.0f, 0u, 19u},
            KiteSpline::SplineControlPoint{{10.0f, 0.0f, 0.0f}, {-2.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, 6.0f, 0.0f, 0u, 19u},
            KiteSpline::SplineControlPoint{{20.0f, 0.0f, 0.0f}, {-2.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, 6.0f, 0.0f, 0u, 19u}
        };

        const std::string splineSection = MakePluginSectionName("kite.spline/Spline");
        ok &= Check(scene.DeserializeExtension(
                        splineEnt, splineSection,
                        MakePluginSectionLines(2u, true, false, authored.Write())),
                    "Attach kite.spline/Spline via Scene::DeserializeExtension (Edit mode)");

        // 1. Edit-mode Multi-LOD ProceduralGeometry check (without StartExtensions!)
        auto procMeshes = scene.ExtractExtensionProceduralMeshes();
        ok &= Check(procMeshes.size() == 1u && procMeshes[0].LODCount == 3u &&
                        procMeshes[0].LODs[0].Indices && procMeshes[0].LODs[0].Indices->size() >= 6u,
                    "SplineExtruder must populate 3-LOD ProceduralMeshProxy in Edit mode");
        if (!procMeshes.empty() && procMeshes[0].LODs[0].Vertices) {
            bool anyUpNormal = false;
            for (const auto& v : *procMeshes[0].LODs[0].Vertices) {
                if (v.Normal[1] > 0.7f) { anyUpNormal = true; break; }
            }
            ok &= Check(anyUpNormal, "CrownedRoadWithCurbs CCW triangles must have upward +Y normals");
        }

        // Check remaining profiles produce valid LODs too
        void* rawSpline = MockConsumerPlugin::s_Runtime->GetComponent(
            MockConsumerPlugin::s_Runtime->User, runtimeDll.Plugin.GetHostApi()->owner_id,
            {sceneId, splineUuid}, "kite.spline/Spline");
        ok &= Check(rawSpline != nullptr, "RuntimeServices::GetComponent must resolve live spline pointer");
        for (std::uint32_t prof : {0u, 2u, 3u, 1u}) {
            fnSetProfile(rawSpline, prof);
            fnRebuildNow(rawSpline);
            auto pm = scene.ExtractExtensionProceduralMeshes();
            ok &= Check(pm.size() == 1u && pm[0].LODCount == 3u &&
                            pm[0].LODs[0].Indices && !pm[0].LODs[0].Indices->empty(),
                        "All 4 SplineProfileKind presets must build 3-LOD meshes cleanly");
        }

        // 2. Write a real .kiteasset source mesh into tempAssetDir & verify SplineMeshDeformer via AssetIOServiceId = 11
        std::filesystem::create_directories(tempAssetDir / "Meshes");
        Kite::KiteMeshSource railMesh;
        railMesh.Vertices = {
            {-1.0f, 0.25f, 0.0f},
            { 1.0f, 0.25f, 0.0f},
            { 1.0f, 0.25f, 2.0f},
            {-1.0f, 0.25f, 2.0f}
        };
        railMesh.Normals = {
            {0.0f, 1.0f, 0.0f},
            {0.0f, 1.0f, 0.0f},
            {0.0f, 1.0f, 0.0f},
            {0.0f, 1.0f, 0.0f}
        };
        railMesh.UVs = {
            {0.0f, 0.0f},
            {1.0f, 0.0f},
            {1.0f, 1.0f},
            {0.0f, 1.0f}
        };
        railMesh.Indices = {0u, 2u, 1u, 0u, 3u, 2u};
        railMesh.BoundingSize = {2.0f, 0.5f, 2.0f};
        railMesh.HalfExtent = {1.0f, 0.25f, 1.0f};
        ok &= Check(Kite::AssetSerializer::SaveToKiteText(tempAssetDir / "Meshes" / "GuardRail.kiteasset", railMesh),
                    "Save temporary GuardRail.kiteasset source mesh");

        const std::filesystem::path prevAssetDir = Kite::FileSystem::GetAssetDirectory();
        Kite::FileSystem::SetAssetDirectory(tempAssetDir);

        fnSetDeformer(rawSpline, "Meshes/GuardRail.kiteasset");
        fnRebuildNow(rawSpline);
        auto deformerMeshes = scene.ExtractExtensionProceduralMeshes();
        ok &= Check(deformerMeshes.size() == 2u && deformerMeshes[1].LODs[0].Indices &&
                        !deformerMeshes[1].LODs[0].Indices->empty(),
                    "SplineMeshDeformer must emit second ProceduralMeshProxy after AssetIOService::ReadSourceMeshGeometry");

        // 3. PluginBus "kite.spline.curve/v1" + "world.spline.modified" subscriber
        const auto* splineBus = static_cast<const Kite::SDK::Contracts::SplineCurveInterfaceV1*>(
            MockConsumerPlugin::s_Bus->QueryPluginInterface(
                MockConsumerPlugin::s_Bus->User, MockConsumerPlugin::s_Owner,
                Kite::SDK::Contracts::kSplineCurveInterfaceV1,
                sizeof(Kite::SDK::Contracts::SplineCurveInterfaceV1)));
        ok &= Check(splineBus != nullptr, "PluginBus must expose kite.spline.curve/v1");

        float busLen = 0.0f;
        std::uint64_t listedIds[8]{};
        Kite::SDK::Contracts::SplineSampleV1 busSample{};
        ok &= Check(splineBus &&
                    splineBus->ListSceneSplines(splineBus->User, sceneId, listedIds, 8u) == 1u &&
                    listedIds[0] == splineUuid &&
                    splineBus->GetTotalLength(splineBus->User, sceneId, splineUuid, &busLen) &&
                    std::abs(busLen - 20.0f) < 0.25f &&
                    splineBus->SampleAtDistance(splineBus->User, sceneId, splineUuid, 10.0f, &busSample) &&
                    busSample.Valid && std::abs(busSample.Position[0] - 10.0f) < 0.25f &&
                    busSample.SurfaceTagId == 19u,
                    "PluginBus kite.spline.curve/v1 must return valid length, scene list, and frame sample");

        int modEvents = 0;
        std::uint64_t subId = 0u;
        MockConsumerPlugin::s_Bus->SubscribePluginEvent(
            MockConsumerPlugin::s_Bus->User, MockConsumerPlugin::s_Owner,
            Kite::SDK::Contracts::kSplineModifiedEventTopic,
            [](void* u, std::uint64_t, const char*, const void* bytes, std::uint32_t sz) {
                if (bytes && sz == sizeof(Kite::SDK::Contracts::SplineModifiedEventV1)) {
                    ++(*static_cast<int*>(u));
                }
            },
            &modEvents, &subId);

        // 4. Physics Jolt collider + ScriptableEntity ABI v5 + Navigation NavAreaId::Road + SplineFollower
        scene.PropagateEntityState();
        scene.UpdateWorldTransforms();

        std::string bakeErr;
        ok &= Check(Kite::SceneNavigationBridge::BakeVolumeSync(scene, static_cast<entt::entity>(navVolEnt), &bakeErr),
                    "BakeVolumeSync with active Spline NavAreaId::Road provider must succeed");
        ok &= Check(navVol.BakedNavBytes && !navVol.BakedNavBytes->empty(),
                    "NavMesh volume must bake external spline road geometry");

        {
            Kite::Navigation::NavGeometryInput navInput;
            std::string navExtErr;
            ok &= Check(Kite::SceneNavigationBridge::ExtractVolumeGeometry(
                            scene, static_cast<entt::entity>(navVolEnt), navInput, &navExtErr),
                        "ExtractVolumeGeometry must succeed with Spline NavWalkableProvider");
            bool sawRoadArea = false;
            for (const auto area : navInput.TriangleAreas) {
                if (area == static_cast<std::uint8_t>(Kite::Navigation::NavAreaId::Road)) {
                    sawRoadArea = true;
                    break;
                }
            }
            ok &= Check(sawRoadArea, "Spline NavWalkableProvider must emit NavAreaId::Road (2)");
        }

        // SplineFollower component + EntityRemap
        Kite::Entity followerEnt = scene.CreateEntity("Cart");
        followerEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        {
            std::ostringstream fp;
            fp << "spline-follower-v1 " << splineUuid << " 10.0 0.0 0 1 1 0.0 1.0";
            ok &= Check(scene.DeserializeExtension(
                            followerEnt, MakePluginSectionName("kite.spline/SplineFollower"),
                            MakePluginSectionLines(1u, true, true, fp.str())),
                        "Attach kite.spline/SplineFollower component");
        }

        scene.OnRuntimeStart(&physicsScene);

        Kite::RayCastHit physHit{};
        ok &= Check(physicsScene.CastRay({10.0f, 10.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 30.0f, physHit) &&
                        std::abs(physHit.Position.y) < 0.4f,
                    "Jolt static MeshShape collider must hit extruded spline road");

        SplineProbeScript script;
        script.SetEntity(followerEnt);
        const auto sDist = script.SampleSplineAtDistance(splineEnt, 12.0f);
        const auto sClose = script.ClosestPointOnSpline(splineEnt, glm::vec3{7.5f, 4.0f, 2.0f});
        ok &= Check(sDist.Valid && std::abs(sDist.Position.x - 12.0f) < 0.25f &&
                        sClose.Valid && std::abs(sClose.Distance - 7.5f) < 0.35f,
                    "ScriptableEntity::SampleSplineAtDistance & ClosestPointOnSpline must query live SplineRuntime");

        scene.ExecuteFixedControlsPhase(0.5f, &physicsScene);
        const float movedX = followerEnt.GetComponent<Kite::TransformComponent>().Translation.x;
        ok &= Check(std::abs(movedX - 5.0f) < 0.5f,
                    "SplineFollower FixedControls step (speed=10 * dt=0.5) must advance entity to x~5.0");

        Kite::Entity dupSpline = scene.CreateEntity("DupSpline");
        Kite::Entity dupFollower = scene.DuplicateEntity(followerEnt, &physicsScene);
        {
            const std::uint64_t newSplineUuid = static_cast<std::uint64_t>(dupSpline.GetUUID());
            const std::unordered_map<std::uint64_t, std::uint64_t> explicitRemap{{splineUuid, newSplineUuid}};
            Kite::Entity remappedFollower = scene.CreateEntity("RemappedFollower");
            ok &= Check(scene.CopyExtensions(remappedFollower, followerEnt, explicitRemap),
                        "CopyExtensions must support EntityRemap on SplineFollower");
            std::ostringstream remapSer;
            ok &= Check(scene.SerializeExtensions(remappedFollower, remapSer) &&
                            remapSer.str().find(HexEncode(std::to_string(newSplineUuid))) != std::string::npos,
                        "SplineFollower Clone with EntityRemap must rewrite TargetSplineEntityUUID to destination spline UUID");
        }
        std::ostringstream dupSer;
        ok &= Check(dupFollower && scene.SerializeExtensions(dupFollower, dupSer) &&
                        dupSer.str().find(HexEncode(std::to_string(splineUuid))) != std::string::npos,
                    "Duplicated SplineFollower must serialize intact");

        // 5. SplineEditor + WorldQuery Terrain mock + Snap to Terrain + PushPluginUndoCommand Undo/Redo
        session.SetSceneTransactionHistory(sceneId, &history);

        MockConsumerPlugin::s_WorldQuery->RegisterTerrainSurfaceProvider(
            MockConsumerPlugin::s_WorldQuery->User, MockConsumerPlugin::s_Owner, 88u,
            [](void*, std::uint64_t, float, float, Kite::SDK::WorldTerrainSamplePOD* out) -> bool {
                *out = {};
                out->StructSize = sizeof(*out);
                out->Version = Kite::SDK::Version;
                out->Valid = 1u;
                out->Height = 12.5f;
                out->Normal[1] = 1.0f;
                return true;
            },
            nullptr);

        ok &= Check(!editorStub.s_Inspectors.empty() &&
                        editorStub.s_Inspectors[0].TypeId == "kite.spline/Spline",
                    "SplineEditor must register inspector for kite.spline/Spline");
        if (!editorStub.s_Inspectors.empty()) {
            HeadlessEditorStub::s_TargetButtonLabel = "Snap Points to Terrain";
            HeadlessEditorStub::s_NextButtonHit = true;
            editorStub.s_Inspectors[0].Draw(
                editorStub.s_Inspectors[0].User,
                {sceneId, splineUuid},
                rawSpline);
        }
        float snappedPos[3]{};
        ok &= Check(fnGetPoint(rawSpline, 1u, snappedPos, nullptr, nullptr, nullptr, nullptr) &&
                        std::abs(snappedPos[1] - 12.5f) < 1e-2f,
                    "Snap Points to Terrain must snap spline control points onto WorldQuery terrain height 12.5");
        ok &= Check(modEvents >= 1, "Editor mutation must publish world.spline.modified event");
        ok &= Check(navVol.HasDirtyBounds, "Spline modification must trigger M31 Nav InvalidateWalkableBounds");

        ok &= Check(history.Undo(scene), "SceneTransactionHistory::Undo must restore pre-snap spline heights");
        fnGetPoint(rawSpline, 1u, snappedPos, nullptr, nullptr, nullptr, nullptr);
        ok &= Check(std::abs(snappedPos[1]) < 1e-2f, "Undo must restore original point y=0.0");

        ok &= Check(history.Redo(scene), "SceneTransactionHistory::Redo must reapply snapped spline heights");
        fnGetPoint(rawSpline, 1u, snappedPos, nullptr, nullptr, nullptr, nullptr);
        ok &= Check(std::abs(snappedPos[1] - 12.5f) < 1e-2f, "Redo must restore snapped point y=12.5");

        // Direct viewport shift+click event (auto-activated via ToolIsActive when Spline entity is selected)
        {
            const std::uint32_t beforePts = fnGetPointCount(rawSpline);
            Kite::SDK::ViewportMouseStatePOD mouse{};
            mouse.Hovered = 1u;
            mouse.LeftPressed = 1u;
            mouse.ShiftHeld = 1u;
            mouse.RayOrigin[0] = 15.0f;
            mouse.RayOrigin[1] = 30.0f;
            mouse.RayOrigin[2] = 0.0f;
            mouse.RayDirection[0] = 0.0f;
            mouse.RayDirection[1] = -1.0f;
            mouse.RayDirection[2] = 0.0f;
            const bool wantsCap = session.QueryViewportToolCapture(sceneId, splineUuid, mouse);
            ok &= Check(wantsCap, "SplineEditTool must auto-activate and claim viewport capture on Shift+Click");
            bool consumed = false;
            const bool dispatched = session.DispatchViewportToolFrame(sceneId, splineUuid, mouse, true, &consumed);
            const std::uint32_t afterPts = fnGetPointCount(rawSpline);
            ok &= Check(dispatched && consumed && afterPts == beforePts + 1u,
                        "SplineEditTool Shift+Click must append point via viewport raycast");
        }

        scene.OnRuntimeStop(&physicsScene);
        session.SetSceneTransactionHistory(sceneId, nullptr);
        Kite::FileSystem::SetAssetDirectory(prevAssetDir);

        // 6. Strict Teardown Barriers: Stop Editor DLL -> Stop Runtime DLL -> Verify clean revocation while scene & physicsScene live
        editorDll.Plugin.Stop();
        runtimeDll.Plugin.Stop();

        ok &= Check(MockConsumerPlugin::s_Bus->QueryPluginInterface(
                        MockConsumerPlugin::s_Bus->User, MockConsumerPlugin::s_Owner,
                        Kite::SDK::Contracts::kSplineCurveInterfaceV1,
                        sizeof(Kite::SDK::Contracts::SplineCurveInterfaceV1)) == nullptr,
                    "SplineRuntime StopOwner must revoke kite.spline.curve/v1");
        ok &= Check(!script.SampleSplineAtDistance(splineEnt, 5.0f).Valid,
                    "SplineRuntime StopOwner must revoke WorldQuery spline provider");
        ok &= Check(!physicsScene.CastRay({10.0f, 10.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 30.0f, physHit),
                    "SplineRuntime StopOwner must destroy all owned Jolt static MeshShape colliders");
        ok &= Check(scene.ExtractExtensionProceduralMeshes().empty(),
                    "SplineRuntime StopOwner must remove all owned procedural mesh proxies");

        history.Clear();
        scene.Clear();
    }

    editorDll.Unload();
    runtimeDll.Unload();
    consumerPlugin.Stop();
    editorStub.Unbind(session);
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

    Kite::PluginRuntime::RegistrationRegistry registry;
    Kite::PluginServiceSession session(registry);
    std::string bindErr;
    if (!session.Bind(bindErr)) {
        std::cerr << "[FAIL] PluginServiceSession::Bind: " << bindErr << "\n";
        subsystems.ShutdownAll();
        return 1;
    }

    const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "kite_m33_spline_plugin_test";
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
    std::filesystem::create_directories(tempDir, ec);

    bool ok = true;
    ok &= Test_CurveMathAndParallelTransport();
    ok &= Test_FullSplineDllLifecycle(session, registry, tempDir);

    std::filesystem::remove_all(tempDir, ec);
    session.Stop();
    subsystems.ShutdownAll();

    if (!ok) {
        std::cerr << "KiteSplinePluginTests FAILED\n";
        return 1;
    }
    std::cout << "KiteSplinePluginTests PASSED\n";
    return 0;
}
