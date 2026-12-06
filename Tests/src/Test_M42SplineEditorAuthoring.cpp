#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneTransactionHistory.hpp>
#include <KiteSpline/NativeSpline.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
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

template <int Tag>
struct LoadedPluginDll {
    HMODULE Handle = nullptr;
    Kite::PluginRuntime::NativePlugin Plugin;

    using FnDescriptor = const Kite::PluginRuntime::PluginDescriptor* (*)() noexcept;
    using FnStart = bool (*)(const Kite::PluginRuntime::PluginHostApi*) noexcept;
    using FnStop = void (*)() noexcept;

    static inline FnDescriptor s_Desc = nullptr;
    static inline FnStart s_Start = nullptr;
    static inline FnStop s_Stop = nullptr;

    bool Load(const char* utf8Path,
              const char* pluginId,
              const char* moduleName,
              Kite::Plugin::ModuleKind kind,
              Kite::Plugin::ProductKind product,
              Kite::PluginServiceSession& session,
              Kite::PluginRuntime::RegistrationRegistry& registry) {
        const int wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, nullptr, 0);
        if (wideLen <= 0) return false;
        std::wstring widePath(static_cast<std::size_t>(wideLen), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, widePath.data(), wideLen);

        Handle = LoadLibraryExW(
            widePath.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!Handle) return false;

        s_Desc = reinterpret_cast<FnDescriptor>(GetProcAddress(Handle, "kite_plugin_get_descriptor"));
        s_Start = reinterpret_cast<FnStart>(GetProcAddress(Handle, "kite_plugin_start"));
        s_Stop = reinterpret_cast<FnStop>(GetProcAddress(Handle, "kite_plugin_stop"));
        if (!s_Desc || !s_Start || !s_Stop) return false;

        Kite::PluginRuntime::StaticModule mod{};
        mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* { return s_Desc(); };
        mod.Start = [](const Kite::PluginRuntime::PluginHostApi* h) noexcept -> bool { return s_Start(h); };
        mod.Stop = []() noexcept { s_Stop(); };

        Kite::PluginRuntime::LoadRequest req{};
        req.Expected.PluginId = pluginId;
        req.Expected.ModuleName = moduleName;
        req.Expected.Kind = kind;
        req.Expected.Product = product;
        req.Expected.Configuration = CurrentBuildConfig();
        req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
        req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
        session.Attach(req);

        std::string diag;
        if (!Plugin.LoadStatic(req, mod, registry, diag)) {
            std::cerr << "[FAIL] LoadStatic(" << moduleName << "): " << diag << "\n";
            return false;
        }
        return true;
    }

    template <typename T>
    T Resolve(const char* name) const noexcept {
        return Handle ? reinterpret_cast<T>(GetProcAddress(Handle, name)) : nullptr;
    }

    void Unload() {
        Plugin.Stop();
        if (Handle) {
            FreeLibrary(Handle);
            Handle = nullptr;
        }
    }

    ~LoadedPluginDll() { Unload(); }
};

struct RegisteredInspectorEntry {
    std::uint64_t Owner = 0u;
    std::string TypeId;
    Kite::SDK::InspectorDraw Draw = nullptr;
    void* User = nullptr;
};

struct HeadlessEditorStub {
    Kite::SDK::EditorServices Services{};
    Kite::EditorViewportToolHostCallbacks ToolHost{};
    Kite::EditorPanelHostCallbacks PanelHost{};

    std::vector<RegisteredInspectorEntry> Inspectors;
    std::vector<std::string> EmittedTexts;
    std::vector<std::string> EmittedFloatLabels;
    std::vector<std::string> EmittedButtonLabels;
    std::function<bool(std::uint32_t op, float* inOutWorldPos3, std::uint8_t* outActive, std::uint8_t* outFinished)> GizmoScript;

    HeadlessEditorStub() {
        Services.StructSize = sizeof(Services);
        Services.Version = Kite::SDK::Version;
        Services.User = this;
        Services.Context = [](void* u) noexcept -> const void* { return u; };
        Services.RegisterInspector = [](void* u, std::uint64_t owner, const char* typeId,
                                        Kite::SDK::InspectorDraw draw, void* drawUser) noexcept -> bool {
            auto* self = static_cast<HeadlessEditorStub*>(u);
            if (!self || !typeId || !draw) return false;
            self->Inspectors.push_back({owner, typeId, draw, drawUser});
            return true;
        };
        Services.Text = [](void* u, const char* text) noexcept {
            auto* self = static_cast<HeadlessEditorStub*>(u);
            if (self && text) self->EmittedTexts.emplace_back(text);
        };
        Services.DragFloat = [](void* u, const char* label, float*, float) noexcept -> bool {
            auto* self = static_cast<HeadlessEditorStub*>(u);
            if (self && label) self->EmittedFloatLabels.emplace_back(label);
            return false;
        };
        Services.Button = [](void* u, const char* label) noexcept -> bool {
            auto* self = static_cast<HeadlessEditorStub*>(u);
            if (self && label) self->EmittedButtonLabels.emplace_back(label);
            return false;
        };

        ToolHost.User = this;
        ToolHost.CanDraw = [](void*) -> bool { return true; };
        ToolHost.DragVec3 = [](void*, const char*, float*, float) -> bool { return false; };
        ToolHost.SliderFloat = [](void*, const char*, float*, float, float) -> bool { return false; };
        ToolHost.Checkbox = [](void*, const char*, std::uint8_t*) -> bool { return false; };
        ToolHost.Combo = [](void*, const char*, std::int32_t*, const char* const*, std::uint32_t) -> bool { return false; };
        ToolHost.AssetPicker = [](void*, const char*, char*, std::uint32_t, const char*) -> bool { return false; };
        ToolHost.ManipulatePointGizmo = [](void* u, std::uint32_t op, float* pos3,
                                           std::uint8_t* outActive, std::uint8_t* outFinished) -> bool {
            if (outActive) *outActive = 0u;
            if (outFinished) *outFinished = 0u;
            auto* self = static_cast<HeadlessEditorStub*>(u);
            if (self && self->GizmoScript) {
                return self->GizmoScript(op, pos3, outActive, outFinished);
            }
            return false;
        };

        PanelHost.User = this;
        PanelHost.CanDraw = [](void*) -> bool { return true; };
        PanelHost.BeginPanelDrawScope = [](void*, std::uint64_t) {};
        PanelHost.EndPanelDrawScope = [](void*) {};
        PanelHost.SelectEntity = [](void*, std::uint64_t, std::uint64_t) -> bool { return false; };
        PanelHost.CreateEntityWithComponent = [](void*, std::uint64_t, std::uint64_t, const char*, const char*, std::uint64_t*) -> bool { return false; };
        PanelHost.SectionHeader = [](void*, const char*, bool) -> bool { return true; };
        PanelHost.Separator = [](void*) {};
        PanelHost.SameLine = [](void*, float) {};
        PanelHost.Spacing = [](void*) {};
        PanelHost.BeginDisabled = [](void*, bool) {};
        PanelHost.EndDisabled = [](void*) {};
        PanelHost.BeginTabBar = [](void*, const char*) -> bool { return true; };
        PanelHost.BeginTabItem = [](void*, const char*) -> bool { return true; };
        PanelHost.EndTabItem = [](void*) {};
        PanelHost.EndTabBar = [](void*) {};
        PanelHost.Text = [](void*, const char*) {};
        PanelHost.TextColored = [](void*, Kite::SDK::EditorPanelTone, const char*) {};
        PanelHost.Tooltip = [](void*, const char*) {};
        PanelHost.Button = [](void*, const char*) -> bool { return false; };
        PanelHost.ToggleButton = [](void*, const char*, std::uint8_t*) -> bool { return false; };
        PanelHost.Checkbox = [](void*, const char*, std::uint8_t*) -> bool { return false; };
        PanelHost.DragFloat = [](void*, const char*, float*, float) -> bool { return false; };
        PanelHost.DragInt = [](void*, const char*, std::int32_t*, float, std::int32_t, std::int32_t) -> bool { return false; };
        PanelHost.SliderFloat = [](void*, const char*, float*, float, float) -> bool { return false; };
        PanelHost.SliderInt = [](void*, const char*, std::int32_t*, std::int32_t, std::int32_t) -> bool { return false; };
        PanelHost.Combo = [](void*, const char*, std::int32_t*, const char* const*, std::uint32_t) -> bool { return false; };
        PanelHost.SegmentedButtons = [](void*, const char*, std::int32_t*, const char* const*, std::uint32_t, std::uint32_t) -> bool { return false; };
        PanelHost.ColorEdit4 = [](void*, const char*, float*) -> bool { return false; };
        PanelHost.InputText = [](void*, const char*, char*, std::uint32_t) -> bool { return false; };
        PanelHost.AssetDropPicker = [](void*, const char*, char*, std::uint32_t, const char*) -> bool { return false; };
        PanelHost.ViewportToolIconButton = [](void*, const char*, const char*, const char*, const char*, bool) -> bool { return false; };
        PanelHost.RegisterPluginIconSvg = [](void*, const char*, const char*) -> bool { return true; };
        PanelHost.UnregisterPluginIcon = [](void*, const char*) {};
        PanelHost.OpenToolPopover = [](void*, const char*) {};
        PanelHost.BeginToolPopover = [](void*, const char*) -> bool { return false; };
        PanelHost.EndToolPopover = [](void*) {};
        PanelHost.CompactSliderFloat = [](void*, const char*, float*, float, float, float, const char*) -> bool { return false; };
        PanelHost.CompactSliderInt = [](void*, const char*, std::int32_t*, std::int32_t, std::int32_t, float) -> bool { return false; };
    }

    void ClearLogs() {
        EmittedTexts.clear();
        EmittedFloatLabels.clear();
        EmittedButtonLabels.clear();
    }

    const RegisteredInspectorEntry* FindInspector(std::string_view typeId) const {
        for (const auto& entry : Inspectors) {
            if (entry.TypeId == typeId) return &entry;
        }
        return nullptr;
    }
};

struct SplineExports {
    std::uint32_t (*GetPointCount)(void*) noexcept = nullptr;
    bool (*GetPoint)(void*, std::uint32_t, float*, float*, float*, float*, float*) noexcept = nullptr;
    bool (*SetMode)(void*, std::uint32_t) noexcept = nullptr;
    void (*SetModeVoid)(void*, std::uint32_t) noexcept = nullptr;
    bool (*SetPointTangentMode)(void*, std::uint32_t, std::uint32_t) noexcept = nullptr;
    std::uint32_t (*GetPointTangentMode)(const void*, std::uint32_t) noexcept = nullptr;

    template <int Tag>
    bool Resolve(const LoadedPluginDll<Tag>& dll) {
        GetPointCount = dll.template Resolve<std::uint32_t (*)(void*) noexcept>("kite_spline_get_point_count");
        GetPoint = dll.template Resolve<bool (*)(void*, std::uint32_t, float*, float*, float*, float*, float*) noexcept>("kite_spline_get_point");
        SetModeVoid = dll.template Resolve<void (*)(void*, std::uint32_t) noexcept>("kite_spline_set_mode");
        SetPointTangentMode = dll.template Resolve<bool (*)(void*, std::uint32_t, std::uint32_t) noexcept>("kite_spline_set_point_tangent_mode");
        GetPointTangentMode = dll.template Resolve<std::uint32_t (*)(const void*, std::uint32_t) noexcept>("kite_spline_get_point_tangent_mode");
        return GetPointCount && GetPoint && SetModeVoid && SetPointTangentMode && GetPointTangentMode;
    }
};

struct MockOverlayTool {
    inline static std::uint64_t s_Owner = 0u;
    inline static const Kite::SDK::EditorViewportToolService* s_ToolSvc = nullptr;
    inline static bool s_GizmoChanged = false;
    inline static std::uint8_t s_GizmoActive = 0u;
    inline static std::uint8_t s_GizmoFinished = 0u;
    inline static float s_GizmoWorld[3]{1.0f, 2.0f, 3.0f};

    static bool Start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Owner = host->owner_id;
        s_ToolSvc = static_cast<const Kite::SDK::EditorViewportToolService*>(
            host->get_service(host->user_data, Kite::SDK::EditorViewportToolServiceId, sizeof(Kite::SDK::EditorViewportToolService)));
        if (!s_ToolSvc || !s_ToolSvc->RegisterViewportTool) return false;
        Kite::SDK::ViewportToolCallbacksPOD cb{};
        cb.StructSize = sizeof(cb);
        cb.Version = Kite::SDK::Version;
        cb.ToolId = "kite.test.mock_overlay/Tool";
        cb.DisplayName = "Mock Overlay Tool";
        cb.IsActive = [](void*, std::uint64_t, std::uint64_t) -> bool { return true; };
        cb.WantsCapture = [](void*, std::uint64_t, const Kite::SDK::ViewportMouseStatePOD*) -> bool { return false; };
        cb.OnViewportEvent = [](void*, std::uint64_t, std::uint64_t, const Kite::SDK::ViewportMouseStatePOD*) -> bool { return false; };
        cb.OnDrawOverlay = [](void*, std::uint64_t sceneId, std::uint64_t, const Kite::SDK::ViewportMouseStatePOD*) {
            Kite::SDK::DebugLineDesc lines[2]{};
            lines[0].From[0] = 0.0f; lines[0].To[0] = 5.0f;
            lines[0].Color[0] = 1.0f; lines[0].Color[3] = 1.0f;
            lines[0].DepthTest = 1u;
            lines[1].From[1] = 1.0f; lines[1].To[1] = 4.0f;
            lines[1].Color[1] = 1.0f; lines[1].Color[3] = 1.0f;
            lines[1].DepthTest = 0u;
            (void)s_ToolSvc->DrawOverlayLines(s_ToolSvc->User, s_Owner, sceneId, lines, 2u);
            s_GizmoChanged = s_ToolSvc->ManipulatePointGizmo(
                s_ToolSvc->User, s_Owner, sceneId, 0u, s_GizmoWorld, &s_GizmoActive, &s_GizmoFinished);
        };
        return s_ToolSvc->RegisterViewportTool(s_ToolSvc->User, s_Owner, &cb) == Kite::SDK::EditorViewportToolStatus::Ok;
    }

    static void Stop() noexcept {
        if (s_ToolSvc && s_ToolSvc->UnregisterViewportTool && s_Owner != 0u) {
            s_ToolSvc->UnregisterViewportTool(s_ToolSvc->User, s_Owner, "kite.test.mock_overlay/Tool");
        }
        s_ToolSvc = nullptr;
        s_Owner = 0u;
    }
};

Kite::SDK::ViewportMouseStatePOD MakeMouseRay(float ox, float oy, float oz,
                                             float dx, float dy, float dz) {
    Kite::SDK::ViewportMouseStatePOD m{};
    m.StructSize = sizeof(m);
    m.ViewportWidth = 1280.0f;
    m.ViewportHeight = 720.0f;
    m.Hovered = 1u;
    m.RayOrigin[0] = ox; m.RayOrigin[1] = oy; m.RayOrigin[2] = oz;
    const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (len > 1e-6f) {
        m.RayDirection[0] = dx / len;
        m.RayDirection[1] = dy / len;
        m.RayDirection[2] = dz / len;
    }
    return m;
}

Kite::Entity AttachSplineEntity(Kite::Scene& scene,
                                  const char* name,
                                  const KiteSpline::NativeSpline& splineData) {
    Kite::Entity ent = scene.CreateEntity(name);
    ent.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
    scene.DeserializeExtension(
        ent,
        MakePluginSectionName("kite.spline/Spline"),
        MakePluginSectionLines(2u, true, false, splineData.Write()));
    scene.UpdateWorldTransforms();
    return ent;
}

} // namespace

int main() {
    Kite::RegisterCoreEngineSubsystems();
    Kite::EngineSubsystemRegistry& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!Check(subsystems.InitAll(&dagErr), "InitAll subsystems")) return 1;

    bool ok = true;
    HeadlessEditorStub editorStub;
    Kite::PluginRuntime::RegistrationRegistry registry;
    Kite::PluginServiceSession session(registry);
    session.SetEditorViewportToolHost(&editorStub.ToolHost, {});
    session.SetEditorPanelHost(&editorStub.PanelHost, {});
    std::string bindErr;
    if (!Check(session.Bind(bindErr), "Bind PluginServiceSession")) {
        subsystems.ShutdownAll();
        return 1;
    }

    ok &= Check(KiteEditorHost_BindV1(&editorStub.Services), "KiteEditorHost_BindV1 must succeed");
    session.SetEditorServices(KiteEditorHost_GetV1(), {});

    LoadedPluginDll<0> runtimeDll;
    LoadedPluginDll<1> editorDll;
    ok &= Check(runtimeDll.Load(KITE_TEST_SPLINE_RUNTIME_DLL_PATH,
                                 "kite.spline", "SplineRuntime",
                                 Kite::Plugin::ModuleKind::Runtime, Kite::Plugin::ProductKind::Runtime,
                                 session, registry),
                "Load KiteTestSplineRuntimeDll");
    ok &= Check(editorDll.Load(KITE_TEST_SPLINE_EDITOR_DLL_PATH,
                                "kite.spline", "SplineEditor",
                                Kite::Plugin::ModuleKind::Runtime, Kite::Plugin::ProductKind::Runtime,
                                session, registry),
                "Load KiteTestSplineEditorDll");

    SplineExports api;
    ok &= Check(api.Resolve(runtimeDll), "Resolve SplineRuntime C-ABI exports");
    if (!ok) {
        editorDll.Unload();
        runtimeDll.Unload();
        session.Stop();
        KiteEditorHost_UnbindV1(editorStub.Services.User);
        subsystems.ShutdownAll();
        return 1;
    }

    const std::uint64_t runtimeOwner = runtimeDll.Plugin.GetHostApi()->owner_id;
    const Kite::SDK::RuntimeServices* runtimeSvc = &session.Services();

    // Test 1: ViewportTool SDK ABI size, DrawOverlayLines DepthTest roundtrip, ManipulatePointGizmo callback
    ok &= Check(Kite::SDK::kEditorViewportToolServiceV1Size < sizeof(Kite::SDK::EditorViewportToolService),
                "Test 1: kEditorViewportToolServiceV1Size must remain strictly smaller than EditorViewportToolService");
    {
        Kite::PluginRuntime::NativePlugin mockTool;
        Kite::PluginRuntime::StaticModule mod{};
        mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* {
            static const Kite::PluginRuntime::PluginDescriptor d{
                sizeof(Kite::PluginRuntime::PluginDescriptor), Kite::PluginRuntime::kPluginAbiVersion,
                "kite.test.mock_overlay", "MockOverlay", CurrentBuildConfig(),
                KiteRuntimeHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint()
            };
            return &d;
        };
        mod.Start = &MockOverlayTool::Start;
        mod.Stop = &MockOverlayTool::Stop;
        Kite::PluginRuntime::LoadRequest req{};
        req.Expected.PluginId = "kite.test.mock_overlay";
        req.Expected.ModuleName = "MockOverlay";
        req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
        req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
        req.Expected.Configuration = CurrentBuildConfig();
        req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
        req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
        session.Attach(req);
        std::string diag;
        ok &= Check(mockTool.LoadStatic(req, mod, registry, diag), "Test 1: Load MockOverlayTool");

        Kite::Scene s;
        const std::uint64_t sid = s.GetInstanceId();
        editorStub.GizmoScript = [](std::uint32_t, float* pos3, std::uint8_t* active, std::uint8_t* finished) -> bool {
            pos3[1] += 4.5f;
            if (active) *active = 1u;
            if (finished) *finished = 1u;
            return true;
        };
        MockOverlayTool::s_GizmoWorld[1] = 2.0f;
        const auto m = MakeMouseRay(0.0f, 10.0f, 0.0f, 0.0f, -1.0f, 0.0f);
        ok &= Check(session.DispatchViewportToolFrame(sid, 0ull, m, false),
                    "Test 1: DispatchViewportToolFrame must invoke active MockOverlayTool");
        ok &= Check(MockOverlayTool::s_GizmoChanged &&
                        std::abs(MockOverlayTool::s_GizmoWorld[1] - 6.5f) < 1e-3f &&
                        MockOverlayTool::s_GizmoActive == 1u &&
                        MockOverlayTool::s_GizmoFinished == 1u,
                    "Test 1: ManipulatePointGizmo must invoke host callback and propagate values/flags");

        std::vector<Kite::PluginViewportOverlayLine> lines;
        session.ExtractViewportToolOverlayLines(sid, lines);
        const bool hasDepthTrue = std::any_of(lines.begin(), lines.end(), [](const auto& l) { return l.DepthTest; });
        const bool hasDepthFalse = std::any_of(lines.begin(), lines.end(), [](const auto& l) { return !l.DepthTest; });
        ok &= Check(lines.size() == 2u && hasDepthTrue && hasDepthFalse,
                    "Test 1: ExtractViewportToolOverlayLines must preserve DepthTest true/false flags");
        editorStub.GizmoScript = {};
        mockTool.Stop();
        s.Clear();
    }

    // Scene setup for Tests 2-8 (inner scope ensures Scene destroys before DLLs unload)
    {
    Kite::Scene scene;
    const std::uint64_t sceneId = scene.GetInstanceId();
    Kite::SceneTransactionHistory history;
    session.SetSceneTransactionHistory(sceneId, &history);

    // Test 2: CubicBezier overlay emission (>= 24 lines, DepthTest true curve + DepthTest false X-Ray handles)
    {
        KiteSpline::NativeSpline sp2;
        sp2.Mode = KiteSpline::SplineInterpolationMode::CubicBezier;
        sp2.ControlPoints.clear();
        sp2.ControlPoints.push_back({{0.0f, 0.0f, 0.0f}, {-2.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, 8.0f, 0.0f, 0u, 0u});
        sp2.ControlPoints.push_back({{10.0f, 0.0f, 0.0f}, {-2.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, 8.0f, 0.0f, 0u, 0u});
        sp2.ControlPoints.push_back({{20.0f, 0.0f, 10.0f}, {-2.0f, 0.0f, -2.0f}, {2.0f, 0.0f, 2.0f}, 8.0f, 0.0f, 0u, 0u});
        const Kite::Entity ent2 = AttachSplineEntity(scene, "BezierOverlay", sp2);
        const std::uint64_t uuid2 = static_cast<std::uint64_t>(ent2.GetUUID());

        ok &= Check(session.SetActiveViewportModePanel("kite.spline/EditMode", sceneId, uuid2, false),
                    "Test 2: Activate kite.spline/EditMode");
        const auto m = MakeMouseRay(0.0f, 15.0f, 0.0f, 0.0f, -1.0f, 0.0f);
        ok &= Check(session.DispatchViewportToolFrame(sceneId, uuid2, m, false),
                    "Test 2: DispatchViewportToolFrame for BezierOverlay");

        std::vector<Kite::PluginViewportOverlayLine> lines;
        session.ExtractViewportToolOverlayLines(sceneId, lines);
        const bool hasDepthTrue = std::any_of(lines.begin(), lines.end(), [](const auto& l) { return l.DepthTest; });
        const bool hasDepthFalse = std::any_of(lines.begin(), lines.end(), [](const auto& l) { return !l.DepthTest; });
        ok &= Check(lines.size() >= 24u && hasDepthTrue && hasDepthFalse,
                    "Test 2: CubicBezier overlay must emit >= 24 lines with DepthTest true and false");
    }

    // Test 3: Empty-scene Shift+Click ground-plane fallback + 1-step Undo
    {
        KiteSpline::NativeSpline sp3;
        sp3.Mode = KiteSpline::SplineInterpolationMode::Linear;
        sp3.ControlPoints.clear();
        sp3.ControlPoints.push_back({{0.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 8.0f, 0.0f, 0u, 0u});
        sp3.ControlPoints.push_back({{10.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 8.0f, 0.0f, 0u, 0u});
        const Kite::Entity ent3 = AttachSplineEntity(scene, "ShiftClickEmpty", sp3);
        const std::uint64_t uuid3 = static_cast<std::uint64_t>(ent3.GetUUID());
        void* raw3 = runtimeSvc->GetComponent(runtimeSvc->User, runtimeOwner, {sceneId, uuid3}, "kite.spline/Spline");
        ok &= Check(raw3 != nullptr && api.GetPointCount(raw3) == 2u,
                    "Test 3: Spline must start with 2 points");

        auto m = MakeMouseRay(5.0f, 10.0f, 5.0f, 0.0f, -1.0f, 0.0f);
        m.ShiftHeld = 1u;
        m.LeftPressed = 1u;
        m.LeftDown = 1u;

        const std::size_t undoBefore = history.GetUndoCount();
        ok &= Check(session.QueryViewportToolCapture(sceneId, uuid3, m),
                    "Test 3: QueryViewportToolCapture must capture Shift+LeftPressed");
        bool consumed = false;
        ok &= Check(session.DispatchViewportToolFrame(sceneId, uuid3, m, true, &consumed) && consumed,
                    "Test 3: DispatchViewportToolFrame must consume Shift+Click");
        float pt[3]{};
        const std::uint32_t cntAfter = api.GetPointCount(raw3);
        ok &= Check(cntAfter == 3u && api.GetPoint(raw3, 2u, pt, nullptr, nullptr, nullptr, nullptr) &&
                        std::hypot(pt[0] - 5.0f, pt[1], pt[2] - 5.0f) < 0.25f,
                    "Test 3: Shift+Click in empty scene must append point near ground-plane hit (5,0,5)");
        ok &= Check(history.GetUndoCount() == undoBefore + 1u,
                    "Test 3: Shift+Click must push 1 Undo entry");
        ok &= Check(history.Undo(scene) && api.GetPointCount(raw3) == 2u,
                    "Test 3: Single Undo must restore 2-point spline");
    }

    // Test 4: Ctrl+Click mid-segment split + 1-step Undo
    {
        KiteSpline::NativeSpline sp4;
        sp4.Mode = KiteSpline::SplineInterpolationMode::Linear;
        sp4.ControlPoints.clear();
        sp4.ControlPoints.push_back({{0.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 8.0f, 0.0f, 0u, 0u});
        sp4.ControlPoints.push_back({{10.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 8.0f, 0.0f, 0u, 0u});
        const Kite::Entity ent4 = AttachSplineEntity(scene, "CtrlSplit", sp4);
        const std::uint64_t uuid4 = static_cast<std::uint64_t>(ent4.GetUUID());
        void* raw4 = runtimeSvc->GetComponent(runtimeSvc->User, runtimeOwner, {sceneId, uuid4}, "kite.spline/Spline");

        auto m = MakeMouseRay(5.0f, 10.0f, 0.0f, 0.0f, -1.0f, 0.0f);
        m.CtrlHeld = 1u;
        m.LeftPressed = 1u;
        m.LeftDown = 1u;

        const std::size_t undoBefore = history.GetUndoCount();
        ok &= Check(session.QueryViewportToolCapture(sceneId, uuid4, m),
                    "Test 4: QueryViewportToolCapture must capture Ctrl+LeftPressed");
        bool consumed = false;
        ok &= Check(session.DispatchViewportToolFrame(sceneId, uuid4, m, true, &consumed) && consumed,
                    "Test 4: DispatchViewportToolFrame must consume Ctrl+Click split");
        float midPt[3]{};
        ok &= Check(api.GetPointCount(raw4) == 3u &&
                        api.GetPoint(raw4, 1u, midPt, nullptr, nullptr, nullptr, nullptr) &&
                        std::hypot(midPt[0] - 5.0f, midPt[1], midPt[2]) < 0.35f,
                    "Test 4: Ctrl+Click must split segment at midpoint near (5,0,0)");
        ok &= Check(history.GetUndoCount() == undoBefore + 1u,
                    "Test 4: Ctrl+Click split must push 1 Undo entry");
        ok &= Check(history.Undo(scene) && api.GetPointCount(raw4) == 2u,
                    "Test 4: Single Undo must restore 2-point spline");
    }

    // Test 5: Multi-frame Mirrored tangent handle drag + single Undo
    {
        KiteSpline::NativeSpline sp5;
        sp5.Mode = KiteSpline::SplineInterpolationMode::CubicBezier;
        sp5.ControlPoints.clear();
        sp5.ControlPoints.push_back({{0.0f, 0.0f, 0.0f}, {-2.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, 8.0f, 0.0f, 0u, 0u});
        sp5.ControlPoints.push_back({{20.0f, 0.0f, 0.0f}, {-2.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, 8.0f, 0.0f, 0u, 0u});
        const Kite::Entity ent5 = AttachSplineEntity(scene, "TangentDrag", sp5);
        const std::uint64_t uuid5 = static_cast<std::uint64_t>(ent5.GetUUID());
        void* raw5 = runtimeSvc->GetComponent(runtimeSvc->User, runtimeOwner, {sceneId, uuid5}, "kite.spline/Spline");
        ok &= Check(api.SetPointTangentMode(raw5, 0u, static_cast<std::uint32_t>(KiteSpline::SplineKnotTangentMode::Mirrored)),
                    "Test 5: Set point 0 TangentMode = Mirrored (2)");

        // Click knot 0 cleanly to ensure point 0 is selected before picking its tangent arm
        auto selClick = MakeMouseRay(0.0f, 10.0f, 0.0f, 0.0f, -1.0f, 0.0f);
        selClick.LeftPressed = 1u; selClick.LeftDown = 1u;
        session.DispatchViewportToolFrame(sceneId, uuid5, selClick, true);
        auto selRel = MakeMouseRay(0.0f, 10.0f, 0.0f, 0.0f, -1.0f, 0.0f);
        selRel.LeftReleased = 1u;
        session.DispatchViewportToolFrame(sceneId, uuid5, selRel, true);

        const std::size_t undoBefore = history.GetUndoCount();

        // Pick TangentOut handle at (2, 0, 0)
        auto f1 = MakeMouseRay(2.0f, 10.0f, 0.0f, 0.0f, -1.0f, 0.0f);
        f1.LeftPressed = 1u; f1.LeftDown = 1u;
        bool c1 = false;
        session.DispatchViewportToolFrame(sceneId, uuid5, f1, true, &c1);
        ok &= Check(c1, "Test 5: Frame 1 must pick TangentOut handle at (2,0,0)");

        // Multi-frame drag to (3, 0, 1)
        auto f2 = MakeMouseRay(2.5f, 10.0f, 0.5f, 0.0f, -1.0f, 0.0f);
        f2.LeftDown = 1u;
        session.DispatchViewportToolFrame(sceneId, uuid5, f2, true);

        auto f3 = MakeMouseRay(3.0f, 10.0f, 1.0f, 0.0f, -1.0f, 0.0f);
        f3.LeftDown = 1u;
        session.DispatchViewportToolFrame(sceneId, uuid5, f3, true);

        auto f4 = MakeMouseRay(3.0f, 10.0f, 1.0f, 0.0f, -1.0f, 0.0f);
        f4.LeftReleased = 1u;
        session.DispatchViewportToolFrame(sceneId, uuid5, f4, true);

        float tin[3]{}, tout[3]{};
        ok &= Check(api.GetPoint(raw5, 0u, nullptr, tin, tout, nullptr, nullptr) &&
                        std::hypot(tout[0] - 3.0f, tout[1], tout[2] - 1.0f) < 1e-2f &&
                        std::hypot(tin[0] + 3.0f, tin[1], tin[2] + 1.0f) < 1e-2f,
                    "Test 5: Mirrored tangent drag must set TangentOut=(3,0,1) and TangentIn=(-3,0,-1)");
        ok &= Check(history.GetUndoCount() == undoBefore + 1u,
                    "Test 5: Multi-frame tangent drag must push exactly 1 coalesced Undo entry");
        ok &= Check(history.Undo(scene) &&
                        api.GetPoint(raw5, 0u, nullptr, tin, tout, nullptr, nullptr) &&
                        std::hypot(tout[0] - 2.0f, tout[1], tout[2]) < 1e-2f,
                    "Test 5: Single Undo must restore original TangentOut=(2,0,0)");
    }

    // Test 6: Delete key removes selected knot + 1-step Undo
    {
        KiteSpline::NativeSpline sp6;
        sp6.Mode = KiteSpline::SplineInterpolationMode::Linear;
        sp6.ControlPoints.clear();
        sp6.ControlPoints.push_back({{0.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 8.0f, 0.0f, 0u, 0u});
        sp6.ControlPoints.push_back({{5.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 8.0f, 0.0f, 0u, 0u});
        sp6.ControlPoints.push_back({{10.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 8.0f, 0.0f, 0u, 0u});
        const Kite::Entity ent6 = AttachSplineEntity(scene, "DeletePoint", sp6);
        const std::uint64_t uuid6 = static_cast<std::uint64_t>(ent6.GetUUID());
        void* raw6 = runtimeSvc->GetComponent(runtimeSvc->User, runtimeOwner, {sceneId, uuid6}, "kite.spline/Spline");

        auto clickMid = MakeMouseRay(5.0f, 10.0f, 0.0f, 0.0f, -1.0f, 0.0f);
        clickMid.LeftPressed = 1u; clickMid.LeftDown = 1u;
        session.DispatchViewportToolFrame(sceneId, uuid6, clickMid, true);
        auto relMid = MakeMouseRay(5.0f, 10.0f, 0.0f, 0.0f, -1.0f, 0.0f);
        relMid.LeftReleased = 1u;
        session.DispatchViewportToolFrame(sceneId, uuid6, relMid, true);

        auto delMouse = MakeMouseRay(5.0f, 10.0f, 0.0f, 0.0f, -1.0f, 0.0f);
        delMouse.KeyFlags = Kite::SDK::kViewportKeyFlagDeletePressed;

        const std::size_t undoBefore = history.GetUndoCount();
        ok &= Check(session.QueryViewportToolCapture(sceneId, uuid6, delMouse),
                    "Test 6: QueryViewportToolCapture must capture Delete key");
        bool consumed = false;
        ok &= Check(session.DispatchViewportToolFrame(sceneId, uuid6, delMouse, true, &consumed) && consumed,
                    "Test 6: Delete key must consume event and remove point");
        ok &= Check(api.GetPointCount(raw6) == 2u,
                    "Test 6: Delete key must reduce point count from 3 to 2");
        ok &= Check(history.GetUndoCount() == undoBefore + 1u,
                    "Test 6: Delete key must push 1 Undo entry");
        ok &= Check(history.Undo(scene) && api.GetPointCount(raw6) == 3u,
                    "Test 6: Single Undo must restore removed spline point");
    }

    // Test 7: Multi-frame host ManipulatePointGizmo vertical Y drag + coalesced 1-entry Undo
    {
        KiteSpline::NativeSpline sp7;
        sp7.Mode = KiteSpline::SplineInterpolationMode::Linear;
        sp7.ControlPoints.clear();
        sp7.ControlPoints.push_back({{0.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 8.0f, 0.0f, 0u, 0u});
        sp7.ControlPoints.push_back({{10.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 8.0f, 0.0f, 0u, 0u});
        const Kite::Entity ent7 = AttachSplineEntity(scene, "GizmoDrag", sp7);
        const std::uint64_t uuid7 = static_cast<std::uint64_t>(ent7.GetUUID());
        void* raw7 = runtimeSvc->GetComponent(runtimeSvc->User, runtimeOwner, {sceneId, uuid7}, "kite.spline/Spline");

        // Select knot 0 first
        auto clickZero = MakeMouseRay(0.0f, 10.0f, 0.0f, 0.0f, -1.0f, 0.0f);
        clickZero.LeftPressed = 1u; clickZero.LeftDown = 1u;
        session.DispatchViewportToolFrame(sceneId, uuid7, clickZero, true);
        auto relZero = MakeMouseRay(0.0f, 10.0f, 0.0f, 0.0f, -1.0f, 0.0f);
        relZero.LeftReleased = 1u;
        session.DispatchViewportToolFrame(sceneId, uuid7, relZero, true);

        const std::size_t undoBefore = history.GetUndoCount();
        int stepIdx = 0;
        editorStub.GizmoScript = [&stepIdx](std::uint32_t, float* pos3, std::uint8_t* active, std::uint8_t* finished) -> bool {
            static constexpr float kSteps[3]{2.5f, 5.0f, 7.5f};
            if (stepIdx >= 3) return false;
            pos3[1] = kSteps[stepIdx];
            if (active) *active = (stepIdx < 2) ? 1u : 0u;
            if (finished) *finished = (stepIdx == 2) ? 1u : 0u;
            ++stepIdx;
            return true;
        };

        const auto idleMouse = MakeMouseRay(0.0f, 10.0f, 0.0f, 0.0f, -1.0f, 0.0f);
        session.DispatchViewportToolFrame(sceneId, uuid7, idleMouse, false);
        session.DispatchViewportToolFrame(sceneId, uuid7, idleMouse, false);
        session.DispatchViewportToolFrame(sceneId, uuid7, idleMouse, false);
        editorStub.GizmoScript = {};
        session.DispatchViewportToolFrame(sceneId, uuid7, idleMouse, false);

        float pt[3]{};
        ok &= Check(api.GetPoint(raw7, 0u, pt, nullptr, nullptr, nullptr, nullptr) &&
                        std::abs(pt[1] - 7.5f) < 1e-3f,
                    "Test 7: Multi-frame gizmo drag must update knot 0 Y to 7.5");
        ok &= Check(history.GetUndoCount() == undoBefore + 1u,
                    "Test 7: Multi-frame gizmo drag must coalesce into exactly 1 Undo entry");
        ok &= Check(history.Undo(scene) &&
                        api.GetPoint(raw7, 0u, pt, nullptr, nullptr, nullptr, nullptr) &&
                        std::abs(pt[1]) < 1e-3f,
                    "Test 7: Single Undo must restore knot 0 Y to 0.0");
    }

    // Test 8: All 4 Inspectors (Spline first) & 4 Create Entity Templates + zero idle Undo pushes
    {
        std::vector<Kite::RegisteredEntityTemplateInfo> templates;
        session.GetRegisteredEntityTemplates(templates);
        auto hasTemplate = [&](std::string_view id) {
            return std::any_of(templates.begin(), templates.end(), [&](const auto& t) { return t.TemplateId == id; });
        };
        ok &= Check(hasTemplate("kite.spline/SplineTemplate") &&
                        hasTemplate("kite.spline/FollowerTemplate") &&
                        hasTemplate("kite.spline/JunctionTemplate") &&
                        hasTemplate("kite.spline/WaterRibbonTemplate"),
                    "Test 8: All 4 Spline Create Entity Templates must be registered");

        ok &= Check(!editorStub.Inspectors.empty() &&
                        editorStub.Inspectors[0].TypeId == "kite.spline/Spline" &&
                        editorStub.FindInspector("kite.spline/SplineFollower") != nullptr &&
                        editorStub.FindInspector("kite.spline/Junction") != nullptr &&
                        editorStub.FindInspector("kite.spline/WaterRibbon") != nullptr,
                    "Test 8: All 4 Inspectors must be registered with kite.spline/Spline first");

        Kite::Entity eSp = scene.CreateEntity("UiSpline");
        Kite::Entity eFol = scene.CreateEntity("UiFollower");
        Kite::Entity eJun = scene.CreateEntity("UiJunction");
        Kite::Entity eWat = scene.CreateEntity("UiWater");
        for (Kite::Entity e : {eSp, eFol, eJun, eWat}) {
            e.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        }
        scene.DeserializeExtension(eSp, MakePluginSectionName("kite.spline/Spline"), MakePluginSectionLines(2u, true, false, ""));
        scene.DeserializeExtension(eFol, MakePluginSectionName("kite.spline/SplineFollower"), MakePluginSectionLines(1u, true, true, ""));
        scene.DeserializeExtension(eJun, MakePluginSectionName("kite.spline/Junction"), MakePluginSectionLines(1u, true, true, ""));
        scene.DeserializeExtension(eWat, MakePluginSectionName("kite.spline/WaterRibbon"), MakePluginSectionLines(1u, true, true, ""));
        scene.UpdateWorldTransforms();

        const auto drawOne = [&](const char* typeId, Kite::Entity e) {
            const auto* ins = editorStub.FindInspector(typeId);
            void* ptr = runtimeSvc->GetComponent(runtimeSvc->User, runtimeOwner, {sceneId, static_cast<std::uint64_t>(e.GetUUID())}, typeId);
            if (!ins || !ptr) return false;
            ins->Draw(ins->User, {sceneId, static_cast<std::uint64_t>(e.GetUUID())}, ptr);
            return true;
        };

        editorStub.ClearLogs();
        const std::size_t undoBefore = history.GetUndoCount();
        ok &= Check(drawOne("kite.spline/Spline", eSp) &&
                        drawOne("kite.spline/SplineFollower", eFol) &&
                        drawOne("kite.spline/Junction", eJun) &&
                        drawOne("kite.spline/WaterRibbon", eWat),
                    "Test 8: All 4 component Inspectors must execute without errors");

        auto hasButton = [&](std::string_view label) {
            return std::any_of(editorStub.EmittedButtonLabels.begin(), editorStub.EmittedButtonLabels.end(),
                               [&](const auto& s) { return s == label; });
        };
        ok &= Check(hasButton("Open Spline Edit Mode") && hasButton("Snap Points to Terrain"),
                    "Test 8: Spline Inspector must preserve Open Spline Edit Mode and Snap Points to Terrain buttons");

        ok &= Check(session.SetActiveViewportModePanel("kite.spline/EditMode", sceneId, static_cast<std::uint64_t>(eSp.GetUUID()), false) &&
                        session.DrawRegisteredEditorPanel("kite.spline/EditMode", sceneId, static_cast<std::uint64_t>(eSp.GetUUID()), false) &&
                        session.DrawRegisteredEditorPanelBottomBar("kite.spline/EditMode", sceneId, static_cast<std::uint64_t>(eSp.GetUUID()), false),
                    "Test 8: Spline LeftToolbar and Viewport BottomBar panels must draw cleanly");
        ok &= Check(history.GetUndoCount() == undoBefore,
                    "Test 8: Idle UI draws across all 4 Inspectors and panels must push 0 Undo entries");
    }

    session.SetSceneTransactionHistory(sceneId, nullptr);
    scene.Clear();
    } // end Scene scope before DLLs unload
    editorDll.Unload();
    runtimeDll.Unload();
    KiteEditorHost_UnbindV1(editorStub.Services.User);
    session.Stop();
    subsystems.ShutdownAll();

    if (!ok) {
        std::cerr << "KiteM42SplineEditorAuthoringTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM42SplineEditorAuthoringTests PASSED\n";
    return 0;
}
