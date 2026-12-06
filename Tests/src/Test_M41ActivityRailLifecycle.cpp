#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneTransactionHistory.hpp>

#include <cstdint>
#include <iostream>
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

template <class ModuleTraits>
bool LoadMockStaticPlugin(Kite::PluginServiceSession& session,
                          Kite::PluginRuntime::RegistrationRegistry& registry,
                          Kite::PluginRuntime::NativePlugin& outPlugin) {
    Kite::PluginRuntime::StaticModule mod{};
    mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* {
        static const Kite::PluginRuntime::PluginDescriptor desc{
            sizeof(Kite::PluginRuntime::PluginDescriptor),
            Kite::PluginRuntime::kPluginAbiVersion,
            ModuleTraits::kPluginId,
            ModuleTraits::kModuleId,
            CurrentBuildConfig(),
            KiteRuntimeHost_SdkFingerprint(),
            KiteRuntimeHost_ToolchainFingerprint()
        };
        return &desc;
    };
    mod.Start = &ModuleTraits::StartPlugin;
    mod.Stop = &ModuleTraits::StopPlugin;

    Kite::PluginRuntime::LoadRequest req{};
    req.Expected.PluginId = ModuleTraits::kPluginId;
    req.Expected.ModuleName = ModuleTraits::kModuleId;
    req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
    req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
    req.Expected.Configuration = CurrentBuildConfig();
    req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
    req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
    session.Attach(req);

    std::string diagnostic;
    if (!outPlugin.LoadStatic(req, mod, registry, diagnostic)) {
        std::cerr << "[FAIL] LoadStatic(" << ModuleTraits::kPluginId << "): " << diagnostic << "\n";
        return false;
    }
    return true;
}

std::vector<std::string> g_EventLog;

struct PluginA {
    static constexpr const char* kPluginId = "kite.test.a";
    static constexpr const char* kModuleId = "TestA";
    static constexpr const char* kCompType = "kite.test.a/CompA";
    static constexpr const char* kModeId = "kite.test.a/ModeA";
    static constexpr const char* kUtilId = "kite.test.a/UtilPanel";
    static constexpr const char* kToolId = "kite.test.a/ToolA";

    inline static std::uint64_t s_Owner = 0ull;
    inline static const Kite::SDK::RuntimeServices* s_Runtime = nullptr;
    inline static const Kite::SDK::EditorPanelService* s_Panel = nullptr;
    inline static const Kite::SDK::EditorViewportToolService* s_Tools = nullptr;
    inline static int s_ToolDraws = 0;
    inline static std::uint64_t s_LastToolTarget = 0ull;
    inline static std::uint64_t s_LastPanelTarget = 0ull;

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Owner = host->owner_id;
        s_Runtime = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, Kite::SDK::kRuntimeServicesV1Size));
        s_Panel = static_cast<const Kite::SDK::EditorPanelService*>(
            host->get_service(host->user_data, Kite::SDK::EditorPanelServiceId, sizeof(Kite::SDK::EditorPanelService)));
        s_Tools = static_cast<const Kite::SDK::EditorViewportToolService*>(
            host->get_service(host->user_data, Kite::SDK::EditorViewportToolServiceId, sizeof(Kite::SDK::EditorViewportToolService)));
        if (!s_Runtime || !s_Panel || !s_Tools) return false;

        Kite::SDK::ComponentType ct{};
        ct.StructSize = sizeof(ct);
        ct.TypeId = kCompType;
        ct.Schema = 1u;
        ct.Create = [](void*, Kite::SDK::EntityRef, const char*, std::uint32_t) -> void* { return new int(1); };
        ct.Destroy = [](void*, void* p) { delete static_cast<int*>(p); };
        ct.Serialize = [](void*, const void*, Kite::SDK::TextSink s, void* su) -> bool { return s ? s(su, "1", 1u) : true; };
        ct.Clone = [](void*, const void*, Kite::SDK::EntityRef, const Kite::SDK::EntityRemap*, std::uint32_t) -> void* {
            return new int(1);
        };
        if (!s_Runtime->RegisterComponent(s_Runtime->User, s_Owner, &ct)) return false;

        Kite::SDK::ViewportToolCallbacksPOD tool{};
        tool.StructSize = sizeof(tool);
        tool.Version = Kite::SDK::Version;
        tool.ToolId = kToolId;
        tool.DisplayName = "Tool A";
        tool.IsActive = [](void*, std::uint64_t, std::uint64_t selected) -> bool {
            s_LastToolTarget = selected;
            return selected != 0ull;
        };
        tool.WantsCapture = [](void*, std::uint64_t, const Kite::SDK::ViewportMouseStatePOD*) -> bool { return true; };
        tool.OnViewportEvent = [](void*, std::uint64_t, std::uint64_t, const Kite::SDK::ViewportMouseStatePOD*) -> bool {
            ++s_ToolDraws;
            return true;
        };
        if (s_Tools->RegisterViewportTool(s_Tools->User, s_Owner, &tool) != Kite::SDK::EditorViewportToolStatus::Ok) {
            return false;
        }

        Kite::SDK::EditorPanelDescPOD mode{};
        mode.StructSize = sizeof(mode);
        mode.Version = Kite::SDK::Version;
        mode.PanelId = kModeId;
        mode.Title = "Mode A";
        mode.ShortLabel = "Mode A";
        mode.IconName = "terrain";
        mode.LinkedViewportToolId = kToolId;
        mode.TargetComponentTypeId = kCompType;
        mode.Kind = Kite::SDK::EditorPanelKind::ViewportMode;
        mode.DefaultSlot = Kite::SDK::EditorPanelSlot::ViewportToolbar;
        mode.SortOrder = 10;
        mode.Draw = [](void*, const Kite::SDK::EditorPanelContextPOD* ctx) {
            s_LastPanelTarget = ctx ? ctx->PrimaryTargetEntityUUID : 0ull;
        };
        mode.OnActivated = [](void*, const Kite::SDK::EditorPanelContextPOD*) {
            g_EventLog.push_back("Activate:ModeA");
        };
        mode.OnDeactivated = [](void*, const Kite::SDK::EditorPanelContextPOD*) {
            g_EventLog.push_back("Deactivate:ModeA");
        };
        if (s_Panel->RegisterPanel(s_Panel->User, s_Owner, &mode) != Kite::SDK::EditorPanelStatus::Ok) {
            return false;
        }

        Kite::SDK::EditorPanelDescPOD util{};
        util.StructSize = sizeof(util);
        util.Version = Kite::SDK::Version;
        util.PanelId = kUtilId;
        util.Title = "Util Panel";
        util.ShortLabel = "Util";
        util.IconName = "vehicle";
        util.Kind = Kite::SDK::EditorPanelKind::UtilityPanel;
        util.DefaultSlot = Kite::SDK::EditorPanelSlot::RightDock;
        util.SortOrder = 200;
        util.Draw = [](void*, const Kite::SDK::EditorPanelContextPOD*) {};
        return s_Panel->RegisterPanel(s_Panel->User, s_Owner, &util) == Kite::SDK::EditorPanelStatus::Ok;
    }

    static void StopPlugin() noexcept {
        s_Tools = nullptr;
        s_Panel = nullptr;
        s_Runtime = nullptr;
        s_Owner = 0ull;
    }
};

struct PluginB {
    static constexpr const char* kPluginId = "kite.test.b";
    static constexpr const char* kModuleId = "TestB";
    static constexpr const char* kCompType = "kite.test.b/CompB";
    static constexpr const char* kModeId = "kite.test.b/ModeB";
    static constexpr const char* kToolId = "kite.test.b/ToolB";

    inline static std::uint64_t s_Owner = 0ull;
    inline static const Kite::SDK::RuntimeServices* s_Runtime = nullptr;
    inline static const Kite::SDK::EditorPanelService* s_Panel = nullptr;
    inline static const Kite::SDK::EditorViewportToolService* s_Tools = nullptr;
    inline static int s_ToolDraws = 0;

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Owner = host->owner_id;
        s_Runtime = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, Kite::SDK::kRuntimeServicesV1Size));
        s_Panel = static_cast<const Kite::SDK::EditorPanelService*>(
            host->get_service(host->user_data, Kite::SDK::EditorPanelServiceId, sizeof(Kite::SDK::EditorPanelService)));
        s_Tools = static_cast<const Kite::SDK::EditorViewportToolService*>(
            host->get_service(host->user_data, Kite::SDK::EditorViewportToolServiceId, sizeof(Kite::SDK::EditorViewportToolService)));
        if (!s_Runtime || !s_Panel || !s_Tools) return false;

        Kite::SDK::ComponentType ct{};
        ct.StructSize = sizeof(ct);
        ct.TypeId = kCompType;
        ct.Schema = 1u;
        ct.Create = [](void*, Kite::SDK::EntityRef, const char*, std::uint32_t) -> void* { return new int(2); };
        ct.Destroy = [](void*, void* p) { delete static_cast<int*>(p); };
        ct.Serialize = [](void*, const void*, Kite::SDK::TextSink s, void* su) -> bool { return s ? s(su, "2", 1u) : true; };
        ct.Clone = [](void*, const void*, Kite::SDK::EntityRef, const Kite::SDK::EntityRemap*, std::uint32_t) -> void* {
            return new int(2);
        };
        if (!s_Runtime->RegisterComponent(s_Runtime->User, s_Owner, &ct)) return false;

        Kite::SDK::ViewportToolCallbacksPOD tool{};
        tool.StructSize = sizeof(tool);
        tool.Version = Kite::SDK::Version;
        tool.ToolId = kToolId;
        tool.DisplayName = "Tool B";
        tool.IsActive = [](void*, std::uint64_t, std::uint64_t selected) -> bool { return selected != 0ull; };
        tool.WantsCapture = [](void*, std::uint64_t, const Kite::SDK::ViewportMouseStatePOD*) -> bool { return true; };
        tool.OnViewportEvent = [](void*, std::uint64_t, std::uint64_t, const Kite::SDK::ViewportMouseStatePOD*) -> bool {
            ++s_ToolDraws;
            return true;
        };
        if (s_Tools->RegisterViewportTool(s_Tools->User, s_Owner, &tool) != Kite::SDK::EditorViewportToolStatus::Ok) {
            return false;
        }

        Kite::SDK::EditorPanelDescPOD mode{};
        mode.StructSize = sizeof(mode);
        mode.Version = Kite::SDK::Version;
        mode.PanelId = kModeId;
        mode.Title = "Mode B";
        mode.ShortLabel = "Mode B";
        mode.IconName = "spline";
        mode.LinkedViewportToolId = kToolId;
        mode.TargetComponentTypeId = kCompType;
        mode.Kind = Kite::SDK::EditorPanelKind::ViewportMode;
        mode.DefaultSlot = Kite::SDK::EditorPanelSlot::ViewportToolbar;
        mode.SortOrder = 20;
        mode.Draw = [](void*, const Kite::SDK::EditorPanelContextPOD*) {};
        mode.OnActivated = [](void*, const Kite::SDK::EditorPanelContextPOD*) {
            g_EventLog.push_back("Activate:ModeB");
        };
        mode.OnDeactivated = [](void*, const Kite::SDK::EditorPanelContextPOD*) {
            g_EventLog.push_back("Deactivate:ModeB");
        };
        return s_Panel->RegisterPanel(s_Panel->User, s_Owner, &mode) == Kite::SDK::EditorPanelStatus::Ok;
    }

    static void StopPlugin() noexcept {
        s_Tools = nullptr;
        s_Panel = nullptr;
        s_Runtime = nullptr;
        s_Owner = 0ull;
    }
};

} // namespace

int main() {
    Kite::RegisterCoreEngineSubsystems();
    auto& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll: " << dagErr << "\n";
        return 1;
    }

    bool ok = true;
    {
        Kite::PluginRuntime::RegistrationRegistry registry;
        Kite::PluginServiceSession session(registry);
        std::string err;
        ok &= Check(session.Bind(err), "PluginServiceSession::Bind must succeed");

        Kite::Scene scene;
        const std::uint64_t sceneId = scene.GetInstanceId();

        // 1. 0-panel empty state
        {
            std::vector<Kite::RegisteredEditorPanelInfo> panels;
            session.GetRegisteredEditorPanels(panels);
            ok &= Check(panels.empty() && session.GetActiveViewportModePanelId().empty(),
                        "0-panel state must have empty panel list and no active ViewportMode");
            ok &= Check(session.ResolveActiveModeTargetEntity(sceneId, 12345ull) == 12345ull,
                        "ResolveActiveModeTargetEntity without active mode must return selectedEntityUUID");
        }

        // Load two plugins
        Kite::PluginRuntime::NativePlugin pluginA;
        Kite::PluginRuntime::NativePlugin pluginB;
        if (LoadMockStaticPlugin<PluginA>(session, registry, pluginA) &&
            LoadMockStaticPlugin<PluginB>(session, registry, pluginB)) {
            session.Drain();

            // Create entities: entA (CompA), entA2 (CompA), entB (CompB), entOther (no plugin comp)
            Kite::Entity entA = scene.CreateEntity("EntA");
            Kite::Entity entB = scene.CreateEntity("EntB");
            Kite::Entity entOther = scene.CreateEntity("EntOther");
            Kite::Entity entA2 = scene.CreateEntity("EntA2");
            const std::uint64_t uuidA = static_cast<std::uint64_t>(entA.GetUUID());
            const std::uint64_t uuidB = static_cast<std::uint64_t>(entB.GetUUID());
            const std::uint64_t uuidOther = static_cast<std::uint64_t>(entOther.GetUUID());
            const std::uint64_t uuidA2 = static_cast<std::uint64_t>(entA2.GetUUID());

            ok &= Check(PluginA::s_Runtime->SetComponent(
                            PluginA::s_Runtime->User, PluginA::s_Owner, {sceneId, uuidA}, PluginA::kCompType, nullptr, 0u),
                        "Attach CompA to entA");
            ok &= Check(PluginA::s_Runtime->SetComponent(
                            PluginA::s_Runtime->User, PluginA::s_Owner, {sceneId, uuidA2}, PluginA::kCompType, nullptr, 0u),
                        "Attach CompA to entA2");
            ok &= Check(PluginB::s_Runtime->SetComponent(
                            PluginB::s_Runtime->User, PluginB::s_Owner, {sceneId, uuidB}, PluginB::kCompType, nullptr, 0u),
                        "Attach CompB to entB");

            Kite::SDK::ViewportMouseStatePOD mouse{};
            mouse.Hovered = 1u;

            // 2. Activate ModeA & check tool isolation + PrimaryTargetEntity auto-discovery
            ok &= Check(session.SetActiveViewportModePanel(PluginA::kModeId, sceneId, 0ull, false),
                        "SetActiveViewportModePanel(ModeA) must succeed");
            ok &= Check(session.GetActiveViewportModePanelId() == PluginA::kModeId &&
                            session.GetActiveViewportModeTitle() == "Mode A" &&
                            session.IsEditorPanelOpen(PluginA::kModeId) &&
                            !session.IsEditorPanelOpen(PluginB::kModeId),
                        "ModeA active state mismatch");

            ok &= Check(session.DrawRegisteredEditorPanel(PluginA::kModeId, sceneId, 0ull, false) &&
                            PluginA::s_LastPanelTarget == uuidA,
                        "ModeA Draw with selected=0 must auto-discover uuidA");
            ok &= Check(session.DrawRegisteredEditorPanel(PluginA::kModeId, sceneId, uuidOther, false) &&
                            PluginA::s_LastPanelTarget == uuidA,
                        "ModeA Draw with selected=entOther must keep auto-discovered uuidA");
            ok &= Check(session.DrawRegisteredEditorPanel(PluginA::kModeId, sceneId, uuidA2, false) &&
                            PluginA::s_LastPanelTarget == uuidA2,
                        "ModeA Draw with selected=entA2 must honor selected CompA entity");

            bool consumed = false;
            ok &= Check(session.QueryViewportToolCapture(sceneId, 0ull, mouse) &&
                            session.DispatchViewportToolFrame(sceneId, 0ull, mouse, true, &consumed) &&
                            consumed &&
                            PluginA::s_ToolDraws == 1 &&
                            PluginA::s_LastToolTarget == uuidA2 &&
                            PluginB::s_ToolDraws == 0,
                        "While ModeA active, ONLY ToolA receives capture/dispatch with resolved sticky target uuidA2");

            // 3. Exclusive ModeA -> ModeB switch (Deactivate ModeA strictly before Activate ModeB)
            g_EventLog.clear();
            ok &= Check(session.SetActiveViewportModePanel(PluginB::kModeId, sceneId, 0ull, false),
                        "Switch ModeA -> ModeB must succeed");
            ok &= Check(g_EventLog.size() == 2u &&
                            g_EventLog[0] == "Deactivate:ModeA" &&
                            g_EventLog[1] == "Activate:ModeB",
                        "OnDeactivated(ModeA) must execute strictly before OnActivated(ModeB)");
            ok &= Check(session.GetActiveViewportModePanelId() == PluginB::kModeId &&
                            !session.IsEditorPanelOpen(PluginA::kModeId) &&
                            session.IsEditorPanelOpen(PluginB::kModeId),
                        "ModeB must replace ModeA exclusively");

            consumed = false;
            ok &= Check(session.QueryViewportToolCapture(sceneId, 0ull, mouse) &&
                            session.DispatchViewportToolFrame(sceneId, 0ull, mouse, true, &consumed) &&
                            consumed &&
                            PluginA::s_ToolDraws == 1 &&
                            PluginB::s_ToolDraws == 1,
                        "While ModeB active, ToolB draws and ToolA stays inactive");

            // 4. UtilityPanel orthogonality across ViewportMode switch & Select exit
            ok &= Check(session.SetEditorPanelOpen(PluginA::kUtilId, true) &&
                            session.IsEditorPanelOpen(PluginA::kUtilId) &&
                            session.GetActiveViewportModePanelId() == PluginB::kModeId,
                        "Opening UtilityPanel must leave ModeB active");

            ok &= Check(session.SetActiveViewportModePanel(nullptr, sceneId, 0ull, false) &&
                            session.GetActiveViewportModePanelId().empty() &&
                            !session.IsEditorPanelOpen(PluginB::kModeId) &&
                            session.IsEditorPanelOpen(PluginA::kUtilId),
                        "Exiting to Select mode must close ModeB while UtilityPanel remains open");

            // 5. Play-Mode suspension and resume
            ok &= Check(session.SetActiveViewportModePanel(PluginA::kModeId, sceneId, 0ull, false),
                        "Re-activate ModeA before Play-Mode suspension test");
            g_EventLog.clear();
            session.SetViewportModeSuspendedForPlay(true, sceneId, 0ull);
            ok &= Check(session.IsViewportModeSuspendedForPlay() &&
                            session.GetActiveViewportModePanelId() == PluginA::kModeId &&
                            g_EventLog.size() == 1u && g_EventLog[0] == "Deactivate:ModeA" &&
                            !session.QueryViewportToolCapture(sceneId, 0ull, mouse),
                        "Play-Mode suspension must deactivate ModeA and block viewport capture while preserving remembered mode ID");

            session.SetViewportModeSuspendedForPlay(false, sceneId, 0ull);
            ok &= Check(!session.IsViewportModeSuspendedForPlay() &&
                            g_EventLog.size() == 2u && g_EventLog[1] == "Activate:ModeA" &&
                            session.QueryViewportToolCapture(sceneId, 0ull, mouse),
                        "Exiting Play-Mode must resume remembered ModeA and viewport capture");

            // 6. Plugin unload cleanup while ModeA & UtilPanel active
            pluginA.Stop();
            session.Drain();

            std::vector<Kite::RegisteredEditorPanelInfo> afterStop;
            session.GetRegisteredEditorPanels(afterStop);
            ok &= Check(session.GetActiveViewportModePanelId().empty() &&
                            afterStop.size() == 1u &&
                            afterStop[0].PanelId == PluginB::kModeId,
                        "Unloading PluginA must unregister ModeA/UtilPanel/ToolA and clear active mode while keeping ModeB");

            pluginB.Stop();
            session.Drain();
        } else {
            ok = false;
        }

        session.Stop();
    }

    subsystems.ShutdownAll();
    if (!ok) return 1;
    std::cout << "KiteM41ActivityRailLifecycleTests: PASS\n";
    return 0;
}
