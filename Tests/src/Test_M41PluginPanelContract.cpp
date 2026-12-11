#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneTransactionHistory.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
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
                          Kite::PluginRuntime::NativePlugin& outPlugin,
                          const std::filesystem::path& pluginRoot = {}) {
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
    req.PluginRoot = pluginRoot;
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

struct MockPanelPlugin {
    static constexpr const char* kPluginId = "kite.test.panel";
    static constexpr const char* kModuleId = "TestPanelEditor";
    static constexpr const char* kCompType = "kite.test.panel/MockVolume";
    inline static std::uint64_t s_Owner = 0ull;
    inline static const Kite::SDK::RuntimeServices* s_Runtime = nullptr;
    inline static const Kite::SDK::EditorPanelService* s_Panel = nullptr;

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Owner = host->owner_id;
        s_Runtime = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, Kite::SDK::kRuntimeServicesV1Size));
        s_Panel = static_cast<const Kite::SDK::EditorPanelService*>(
            host->get_service(host->user_data, Kite::SDK::EditorPanelServiceId, sizeof(Kite::SDK::EditorPanelService)));
        if (!s_Runtime || !s_Panel) return false;

        Kite::SDK::ComponentType ct{};
        ct.StructSize = sizeof(ct);
        ct.TypeId = kCompType;
        ct.Schema = 1u;
        ct.Create = [](void*, Kite::SDK::EntityRef, const char*, std::uint32_t) -> void* { return new int(42); };
        ct.Destroy = [](void*, void* p) { delete static_cast<int*>(p); };
        ct.Serialize = [](void*, const void*, Kite::SDK::TextSink sink, void* sinkUser) -> bool {
            return sink ? sink(sinkUser, "42", 2u) : true;
        };
        ct.Clone = [](void*, const void* src, Kite::SDK::EntityRef, const Kite::SDK::EntityRemap*, std::uint32_t) -> void* {
            return new int(src ? *static_cast<const int*>(src) : 42);
        };
        return s_Runtime->RegisterComponent(s_Runtime->User, s_Owner, &ct);
    }

    static void StopPlugin() noexcept {
        s_Owner = 0ull;
        s_Runtime = nullptr;
        s_Panel = nullptr;
    }
};

struct MockHostState {
    Kite::Scene* Scene = nullptr;
    Kite::SceneTransactionHistory* History = nullptr;
    std::uint64_t LastSelectedUUID = 0ull;
    bool CanDraw = false;
    int SectionHeaderCalls = 0;
    int SegmentedCalls = 0;
    int AssetDropCalls = 0;
    int TabCalls = 0;
    int TextColoredCalls = 0;
    int ToolIconButtonCalls = 0;
    int OpenPopoverCalls = 0;
    int BeginPopoverCalls = 0;
    int EndPopoverCalls = 0;
    int CompactFloatCalls = 0;
    int CompactIntCalls = 0;
    int RegisterIconCalls = 0;
    int UnregisterIconCalls = 0;
    std::string LastRegisteredIcon;
    std::string LastUnregisteredIcon;
    std::string LastSelectedAsset;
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
        Kite::SceneTransactionHistory history;
        const std::uint64_t sceneId = scene.GetInstanceId();

        MockHostState hostState{};
        hostState.Scene = &scene;
        hostState.History = &history;

        Kite::EditorPanelHostCallbacks host{};
        host.User = &hostState;
        host.CanDraw = [](void* u) -> bool { return static_cast<MockHostState*>(u)->CanDraw; };
        host.BeginPanelDrawScope = [](void* u, std::uint64_t) { static_cast<MockHostState*>(u)->CanDraw = true; };
        host.EndPanelDrawScope = [](void* u) { static_cast<MockHostState*>(u)->CanDraw = false; };
        host.SelectEntity = [](void* u, std::uint64_t sId, std::uint64_t uuid) -> bool {
            auto* h = static_cast<MockHostState*>(u);
            if (!h->Scene || h->Scene->GetInstanceId() != sId) return false;
            h->LastSelectedUUID = uuid;
            return true;
        };
        host.CreateEntityWithComponent = [](void* u,
                                            std::uint64_t owner,
                                            std::uint64_t sId,
                                            const char* name,
                                            const char* typeId,
                                            std::uint64_t* outEntityUUID) -> bool {
            auto* h = static_cast<MockHostState*>(u);
            if (!h->Scene || h->Scene->GetInstanceId() != sId || !typeId) return false;
            if (h->History) h->History->BeginTransaction(*h->Scene, "Create Plugin Entity", {});
            Kite::Entity ent = h->Scene->CreateEntity(name ? name : "PluginEntity");
            const std::uint64_t uuid = static_cast<std::uint64_t>(ent.GetUUID());
            const bool added = MockPanelPlugin::s_Runtime->SetComponent(
                MockPanelPlugin::s_Runtime->User, owner, {sId, uuid}, typeId, nullptr, 0u);
            if (!added) {
                h->Scene->DestroyEntity(ent);
                if (h->History) h->History->CancelTransaction();
                return false;
            }
            if (h->History) h->History->CommitTransaction(*h->Scene);
            h->LastSelectedUUID = uuid;
            if (outEntityUUID) *outEntityUUID = uuid;
            return true;
        };
        host.SectionHeader = [](void* u, const char*, bool) -> bool {
            ++static_cast<MockHostState*>(u)->SectionHeaderCalls;
            return true;
        };
        host.BeginTabBar = [](void* u, const char*) -> bool {
            ++static_cast<MockHostState*>(u)->TabCalls;
            return true;
        };
        host.BeginTabItem = [](void* u, const char*) -> bool {
            ++static_cast<MockHostState*>(u)->TabCalls;
            return true;
        };
        host.EndTabItem = [](void*) {};
        host.EndTabBar = [](void*) {};
        host.TextColored = [](void* u, Kite::SDK::EditorPanelTone, const char*) {
            ++static_cast<MockHostState*>(u)->TextColoredCalls;
        };
        host.SegmentedButtons = [](void* u, const char*, std::int32_t* idx, const char* const*, std::uint32_t, std::uint32_t) -> bool {
            ++static_cast<MockHostState*>(u)->SegmentedCalls;
            if (idx) *idx = 2;
            return true;
        };
        host.AssetDropPicker = [](void* u, const char*, char* buf, std::uint32_t cap, const char*) -> bool {
            ++static_cast<MockHostState*>(u)->AssetDropCalls;
            if (buf && cap > 16u) std::strcpy(buf, "assets/stamp.png");
            return true;
        };
        host.ViewportToolIconButton = [](void* u,
                                           const char*,
                                           const char* iconName,
                                           const char*,
                                           const char*,
                                           bool) -> bool {
            auto* h = static_cast<MockHostState*>(u);
            ++h->ToolIconButtonCalls;
            return iconName && std::string_view(iconName) == "kite.test.panel/mock";
        };
        host.RegisterPluginIconSvg = [](void* u, const char* iconName, const char* svgContent) -> bool {
            auto* h = static_cast<MockHostState*>(u);
            ++h->RegisterIconCalls;
            h->LastRegisteredIcon = iconName ? iconName : "";
            return svgContent && svgContent[0] != '\0';
        };
        host.UnregisterPluginIcon = [](void* u, const char* iconName) {
            auto* h = static_cast<MockHostState*>(u);
            ++h->UnregisterIconCalls;
            h->LastUnregisteredIcon = iconName ? iconName : "";
        };
        host.OpenToolPopover = [](void* u, const char*) {
            ++static_cast<MockHostState*>(u)->OpenPopoverCalls;
        };
        host.BeginToolPopover = [](void* u, const char*) -> bool {
            ++static_cast<MockHostState*>(u)->BeginPopoverCalls;
            return true;
        };
        host.EndToolPopover = [](void* u) {
            ++static_cast<MockHostState*>(u)->EndPopoverCalls;
        };
        host.CompactSliderFloat = [](void* u, const char*, float*, float, float, float, const char*) -> bool {
            ++static_cast<MockHostState*>(u)->CompactFloatCalls;
            return true;
        };
        host.CompactSliderInt = [](void* u, const char*, std::int32_t*, std::int32_t, std::int32_t, float) -> bool {
            ++static_cast<MockHostState*>(u)->CompactIntCalls;
            return true;
        };
        host.SelectAsset = [](void* u, const char* path) -> bool {
            if (!path || path[0] == '\0') return false;
            auto* h = static_cast<MockHostState*>(u);
            h->LastSelectedAsset = path;
            return std::string_view(path) != "missing.kiteasset";
        };
        session.SetEditorPanelHost(&host, {});

        const std::filesystem::path tempRoot = std::filesystem::temp_directory_path() / "kite_m41_icon_contract";
        std::error_code ec;
        std::filesystem::remove_all(tempRoot, ec);
        const std::filesystem::path pluginRoot = tempRoot / "MockPlugin";
        std::filesystem::create_directories(pluginRoot / "Resources" / "Icons", ec);
        {
            std::ofstream f(pluginRoot / "Resources" / "Icons" / "mock.svg", std::ios::binary);
            f << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"24\" height=\"24\" viewBox=\"0 0 24 24\"><circle cx=\"12\" cy=\"12\" r=\"6\"/></svg>\n";
        }
        {
            std::ofstream f(pluginRoot / "Resources" / "Icons" / "not_svg.txt", std::ios::binary);
            f << "text";
        }
        {
            std::ofstream f(tempRoot / "escape.svg", std::ios::binary);
            f << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"24\" height=\"24\"/>\n";
        }

        {
            Kite::PluginRuntime::NativePlugin plugin;
            ok &= Check(LoadMockStaticPlugin<MockPanelPlugin>(session, registry, plugin, pluginRoot),
                        "LoadMockStaticPlugin must succeed");
            if (!ok) return 1;

            const auto* svc = MockPanelPlugin::s_Panel;
            const std::uint64_t owner = MockPanelPlugin::s_Owner;
            ok &= Check(svc && svc->StructSize == sizeof(Kite::SDK::EditorPanelService) && svc->Version == Kite::SDK::Version,
                        "EditorPanelService metadata must match SDK v1");

            // 1. StructSize/version & <plugin-id>/ prefix enforcement
            Kite::SDK::EditorPanelDescPOD badDesc{};
            badDesc.StructSize = 8u;
            badDesc.Version = Kite::SDK::Version;
            badDesc.PanelId = "kite.test.panel/bad";
            badDesc.Draw = [](void*, const Kite::SDK::EditorPanelContextPOD*) {};
            ok &= Check(svc->RegisterPanel(svc->User, owner, &badDesc) == Kite::SDK::EditorPanelStatus::UnsupportedVersion,
                        "RegisterPanel must reject invalid StructSize");

            Kite::SDK::EditorPanelDescPOD badPrefix{};
            badPrefix.StructSize = sizeof(badPrefix);
            badPrefix.Version = Kite::SDK::Version;
            badPrefix.PanelId = "other.plugin/hijack";
            badPrefix.Draw = [](void*, const Kite::SDK::EditorPanelContextPOD*) {};
            ok &= Check(svc->RegisterPanel(svc->User, owner, &badPrefix) == Kite::SDK::EditorPanelStatus::InvalidArgument,
                        "RegisterPanel must enforce <plugin-id>/ prefix");

            {
                Kite::SDK::EditorPanelDescPOD badModeSlot{};
                badModeSlot.StructSize = sizeof(badModeSlot);
                badModeSlot.Version = Kite::SDK::Version;
                badModeSlot.PanelId = "kite.test.panel/bad_mode_slot";
                badModeSlot.Kind = Kite::SDK::EditorPanelKind::ViewportMode;
                badModeSlot.DefaultSlot = Kite::SDK::EditorPanelSlot::RightDock;
                badModeSlot.Draw = [](void*, const Kite::SDK::EditorPanelContextPOD*) {};
                ok &= Check(svc->RegisterPanel(svc->User, owner, &badModeSlot) == Kite::SDK::EditorPanelStatus::InvalidArgument,
                            "RegisterPanel must reject ViewportMode outside ViewportToolbar");

                Kite::SDK::EditorPanelDescPOD badUtilSlot{};
                badUtilSlot.StructSize = sizeof(badUtilSlot);
                badUtilSlot.Version = Kite::SDK::Version;
                badUtilSlot.PanelId = "kite.test.panel/bad_util_slot";
                badUtilSlot.Kind = Kite::SDK::EditorPanelKind::UtilityPanel;
                badUtilSlot.DefaultSlot = Kite::SDK::EditorPanelSlot::ViewportToolbar;
                badUtilSlot.Draw = [](void*, const Kite::SDK::EditorPanelContextPOD*) {};
                ok &= Check(svc->RegisterPanel(svc->User, owner, &badUtilSlot) == Kite::SDK::EditorPanelStatus::InvalidArgument,
                            "RegisterPanel must reject UtilityPanel in ViewportToolbar");
            }

            struct PanelUserData {
                const Kite::SDK::EditorPanelService* Svc = nullptr;
                std::uint64_t Owner = 0ull;
                int DrawCalls = 0;
                int ActivatedCalls = 0;
                int DeactivatedCalls = 0;
                std::uint64_t LastPrimaryTarget = 0ull;
                std::int32_t ModeIdx = 0;
                char StampPath[64]{};
                float Radius = 10.0f;
                std::int32_t Layer = 1;
                int BottomBarCalls = 0;
            };
            auto* userData = new PanelUserData{svc, owner};

            Kite::SDK::EditorPanelDescPOD desc{};
            desc.StructSize = sizeof(desc);
            desc.Version = Kite::SDK::Version;
            desc.PanelId = "kite.test.panel/MockMode";
            desc.Title = "Mock Tool Mode";
            desc.ShortLabel = "MT";
            desc.IconName = "kite.test.panel/mock";
            desc.TargetComponentTypeId = MockPanelPlugin::kCompType;
            desc.Kind = Kite::SDK::EditorPanelKind::ViewportMode;
            desc.DefaultSlot = Kite::SDK::EditorPanelSlot::ViewportToolbar;
            desc.User = userData;
            desc.Draw = [](void* u, const Kite::SDK::EditorPanelContextPOD* ctx) {
                auto* d = static_cast<PanelUserData*>(u);
                ++d->DrawCalls;
                d->LastPrimaryTarget = ctx ? ctx->PrimaryTargetEntityUUID : 0ull;
                d->Svc->SectionHeader(d->Svc->User, d->Owner, "Brush", true);
                if (d->Svc->BeginTabBar(d->Svc->User, d->Owner, "Tabs")) {
                    if (d->Svc->BeginTabItem(d->Svc->User, d->Owner, "Sculpt")) {
                        static const char* const kLabels[] = {"Raise", "Smooth", "Flatten"};
                        d->Svc->SegmentedButtons(d->Svc->User, d->Owner, "Mode", &d->ModeIdx, kLabels, 3u, 3u);
                        d->Svc->AssetDropPicker(d->Svc->User, d->Owner, "Stamp", d->StampPath, sizeof(d->StampPath), ".png");
                        d->Svc->EndTabItem(d->Svc->User, d->Owner);
                    }
                    d->Svc->EndTabBar(d->Svc->User, d->Owner);
                }
                if (d->Svc->ViewportToolIconButton(d->Svc->User, d->Owner, "##MockIcon",
                                                  "kite.test.panel/mock", "R+", "Raise", false)) {
                    d->Svc->OpenToolPopover(d->Svc->User, d->Owner, "MockPopover");
                }
                if (d->Svc->BeginToolPopover(d->Svc->User, d->Owner, "MockPopover")) {
                    d->Svc->EndToolPopover(d->Svc->User, d->Owner);
                }
                d->Svc->TextColored(d->Svc->User, d->Owner, Kite::SDK::EditorPanelTone::Accent, "Ready");
            };
            desc.DrawViewportBottomBar = [](void* u, const Kite::SDK::EditorPanelContextPOD*) {
                auto* d = static_cast<PanelUserData*>(u);
                ++d->BottomBarCalls;
                d->Svc->CompactSliderFloat(d->Svc->User, d->Owner, "Size", &d->Radius, 1.0f, 64.0f, 100.0f, "%.1f m");
                d->Svc->CompactSliderInt(d->Svc->User, d->Owner, "Layer", &d->Layer, 0, 7, 70.0f);
            };
            desc.OnActivated = [](void* u, const Kite::SDK::EditorPanelContextPOD*) {
                ++static_cast<PanelUserData*>(u)->ActivatedCalls;
            };
            desc.OnDeactivated = [](void* u, const Kite::SDK::EditorPanelContextPOD*) {
                ++static_cast<PanelUserData*>(u)->DeactivatedCalls;
            };
            desc.DestroyUser = [](void* u) {
                delete static_cast<PanelUserData*>(u);
            };

            ok &= Check(svc->RegisterPanel(svc->User, owner, &desc) == Kite::SDK::EditorPanelStatus::Ok,
                        "RegisterPanel valid ViewportMode must succeed");
            ok &= Check(svc->RegisterPanel(svc->User, owner, &desc) == Kite::SDK::EditorPanelStatus::AlreadyRegistered,
                        "Duplicate RegisterPanel must return AlreadyRegistered");

            // 2. Auto-discovery across 0 -> 1 -> 2 entities + Undo/Redo CreateEntityWithComponent
            std::array<std::uint64_t, 4> foundUUIDs{};
            std::uint32_t totalFound = 99u;
            ok &= Check(svc->FindEntitiesWithComponent(svc->User, owner, sceneId, MockPanelPlugin::kCompType,
                                                       foundUUIDs.data(), 4u, &totalFound) == Kite::SDK::EditorPanelStatus::Ok &&
                            totalFound == 0u,
                        "FindEntitiesWithComponent must return 0 on empty scene");

            std::uint64_t ent1 = 0ull, ent2 = 0ull;
            ok &= Check(svc->CreateEntityWithComponent(svc->User, owner, sceneId, "TerrainA",
                                                       MockPanelPlugin::kCompType, &ent1) == Kite::SDK::EditorPanelStatus::Ok &&
                            ent1 != 0ull && hostState.LastSelectedUUID == ent1,
                        "CreateEntityWithComponent must create entity, attach component, and select it");
            ok &= Check(svc->CreateEntityWithComponent(svc->User, owner, sceneId, "TerrainB",
                                                       MockPanelPlugin::kCompType, &ent2) == Kite::SDK::EditorPanelStatus::Ok &&
                            ent2 != 0ull && ent2 != ent1,
                        "Second CreateEntityWithComponent must succeed");

            ok &= Check(svc->FindEntitiesWithComponent(svc->User, owner, sceneId, MockPanelPlugin::kCompType,
                                                       foundUUIDs.data(), 4u, &totalFound) == Kite::SDK::EditorPanelStatus::Ok &&
                            totalFound == 2u && foundUUIDs[0] == ent1 && foundUUIDs[1] == ent2,
                        "FindEntitiesWithComponent must list both entities in TypeBucket");

            // Undo second creation and verify bucket drops back to 1 entity
            ok &= Check(history.Undo(scene), "SceneTransactionHistory Undo must remove second created entity");
            ok &= Check(svc->FindEntitiesWithComponent(svc->User, owner, sceneId, MockPanelPlugin::kCompType,
                                                       foundUUIDs.data(), 4u, &totalFound) == Kite::SDK::EditorPanelStatus::Ok &&
                            totalFound == 1u && foundUUIDs[0] == ent1,
                        "FindEntitiesWithComponent must reflect Undo cleanly");
            ok &= Check(history.Redo(scene), "SceneTransactionHistory Redo must restore second entity");

            // 3. Activate mode + DrawRegisteredEditorPanel widget forwarding + PrimaryTargetEntity resolution
            ok &= Check(svc->SetActiveMode(svc->User, owner, "kite.test.panel/MockMode") == Kite::SDK::EditorPanelStatus::Ok &&
                            userData->ActivatedCalls == 1,
                        "SetActiveMode must activate panel and invoke OnActivated");

            char activeBuf[64]{};
            const std::uint32_t activeLen = svc->GetActiveMode(svc->User, owner, activeBuf, sizeof(activeBuf));
            ok &= Check(activeLen > 0u && std::string(activeBuf) == "kite.test.panel/MockMode",
                        "GetActiveMode must return active panel ID");

            ok &= Check(session.DrawRegisteredEditorPanel("kite.test.panel/MockMode", sceneId, 0ull, false) &&
                            session.DrawRegisteredEditorPanelBottomBar("kite.test.panel/MockMode", sceneId, 0ull, false) &&
                            userData->DrawCalls == 1 &&
                            userData->BottomBarCalls == 1 &&
                            userData->LastPrimaryTarget == ent1 &&
                            userData->ModeIdx == 2 &&
                            std::string(userData->StampPath) == "assets/stamp.png" &&
                            hostState.SectionHeaderCalls == 1 &&
                            hostState.SegmentedCalls == 1 &&
                            hostState.AssetDropCalls == 1 &&
                            hostState.TabCalls == 2 &&
                            hostState.TextColoredCalls == 1 &&
                            hostState.ToolIconButtonCalls == 1 &&
                            hostState.OpenPopoverCalls == 1 &&
                            hostState.BeginPopoverCalls == 1 &&
                            hostState.EndPopoverCalls == 1 &&
                            hostState.CompactFloatCalls == 1 &&
                            hostState.CompactIntCalls == 1 &&
                            !hostState.CanDraw,
                        "DrawRegisteredEditorPanel & BottomBar must resolve PrimaryTargetEntity and forward all host widgets safely");

            ok &= Check(session.HasComponentOnEntity(sceneId, ent1, MockPanelPlugin::kCompType) &&
                            !session.HasComponentOnEntity(sceneId, 999999ull, MockPanelPlugin::kCompType),
                        "HasComponentOnEntity must accurately query TypeBucket membership");

            // 4. RegisterEntityTemplate / UnregisterEntityTemplate & validation contracts
            {
                Kite::SDK::EditorEntityTemplateDescPOD badPrefix{};
                badPrefix.StructSize = sizeof(badPrefix);
                badPrefix.Version = Kite::SDK::Version;
                badPrefix.TemplateId = "other.plugin/Bad";
                badPrefix.DisplayName = "Bad";
                badPrefix.ComponentTypeId = MockPanelPlugin::kCompType;
                ok &= Check(svc->RegisterEntityTemplate(svc->User, owner, &badPrefix) == Kite::SDK::EditorPanelStatus::InvalidArgument,
                            "RegisterEntityTemplate must enforce <plugin-id>/ prefix");

                Kite::SDK::EditorEntityTemplateDescPOD foreignComp{};
                foreignComp.StructSize = sizeof(foreignComp);
                foreignComp.Version = Kite::SDK::Version;
                foreignComp.TemplateId = "kite.test.panel/Foreign";
                foreignComp.DisplayName = "Foreign";
                foreignComp.ComponentTypeId = "other.plugin/MissingComp";
                ok &= Check(svc->RegisterEntityTemplate(svc->User, owner, &foreignComp) == Kite::SDK::EditorPanelStatus::InactiveScope,
                            "RegisterEntityTemplate must reject component types not owned by caller");

                Kite::SDK::EditorEntityTemplateDescPOD tmpl{};
                tmpl.StructSize = sizeof(tmpl);
                tmpl.Version = Kite::SDK::Version;
                tmpl.TemplateId = "kite.test.panel/MockTemplate";
                tmpl.DisplayName = "Mock Entity";
                tmpl.ComponentTypeId = MockPanelPlugin::kCompType;
                tmpl.ActivatePanelId = "kite.test.panel/MockMode";
                tmpl.DefaultPosition[0] = -128.0f;
                tmpl.DefaultPosition[2] = -128.0f;
                tmpl.SortOrder = 5;
                ok &= Check(svc->RegisterEntityTemplate(svc->User, owner, &tmpl) == Kite::SDK::EditorPanelStatus::Ok,
                            "RegisterEntityTemplate valid template must succeed");
                ok &= Check(svc->RegisterEntityTemplate(svc->User, owner, &tmpl) == Kite::SDK::EditorPanelStatus::AlreadyRegistered,
                            "Duplicate RegisterEntityTemplate must return AlreadyRegistered");

                std::vector<Kite::RegisteredEntityTemplateInfo> templates;
                session.GetRegisteredEntityTemplates(templates);
                ok &= Check(templates.size() == 1u &&
                                templates[0].TemplateId == "kite.test.panel/MockTemplate" &&
                                templates[0].DisplayName == "Mock Entity" &&
                                templates[0].DefaultPosition[0] == -128.0f &&
                                templates[0].ActivatePanelId == "kite.test.panel/MockMode",
                            "GetRegisteredEntityTemplates must return registered template fields cleanly");

                ok &= Check(svc->UnregisterEntityTemplate(svc->User, owner, "kite.test.panel/MockTemplate") ==
                                Kite::SDK::EditorPanelStatus::Ok,
                            "UnregisterEntityTemplate must remove registered template");
                session.GetRegisteredEntityTemplates(templates);
                ok &= Check(templates.empty(), "Template list must be empty after UnregisterEntityTemplate");

                // Re-register so automatic plugin stop cleanup is also exercised
                ok &= Check(svc->RegisterEntityTemplate(svc->User, owner, &tmpl) == Kite::SDK::EditorPanelStatus::Ok,
                            "Re-register entity template before plugin stop cleanup test");
            }

            // 5. RegisterIconFile / RegisterIconSvg / UnregisterIcon contracts
            {
                ok &= Check(svc->RegisterIconFile(svc->User, owner, "other.plugin/hijack", "Resources/Icons/mock.svg") ==
                                Kite::SDK::EditorPanelStatus::InvalidArgument,
                            "RegisterIconFile must enforce <plugin-id>/ prefix");
                ok &= Check(svc->RegisterIconFile(svc->User, owner, "kite.test.panel/escape", "../escape.svg") ==
                                Kite::SDK::EditorPanelStatus::InvalidArgument,
                            "RegisterIconFile must reject parent directory traversal");
                ok &= Check(svc->RegisterIconFile(svc->User, owner, "kite.test.panel/bad_ext", "Resources/Icons/not_svg.txt") ==
                                Kite::SDK::EditorPanelStatus::InvalidArgument,
                            "RegisterIconFile must reject non-.svg extension");
                ok &= Check(svc->RegisterIconFile(svc->User, owner, "kite.test.panel/missing", "Resources/Icons/missing.svg") ==
                                Kite::SDK::EditorPanelStatus::NotFound,
                            "RegisterIconFile must return NotFound for missing .svg file");

                ok &= Check(svc->RegisterIconFile(svc->User, owner, "kite.test.panel/mock", "Resources/Icons/mock.svg") ==
                                Kite::SDK::EditorPanelStatus::Ok,
                            "RegisterIconFile must load valid .svg from plugin root");
                ok &= Check(svc->RegisterIconFile(svc->User, owner, "kite.test.panel/mock", "Resources/Icons/mock.svg") ==
                                Kite::SDK::EditorPanelStatus::AlreadyRegistered,
                            "Duplicate RegisterIconFile must return AlreadyRegistered");

                static constexpr const char* kInlineSvg =
                    "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\"><path d=\"M4 12h16\"/></svg>";
                ok &= Check(svc->RegisterIconSvg(svc->User, owner, "kite.test.panel/inline", kInlineSvg) ==
                                Kite::SDK::EditorPanelStatus::Ok,
                            "RegisterIconSvg must succeed");

                std::vector<Kite::RegisteredPluginIconInfo> icons;
                session.GetRegisteredPluginIcons(icons);
                ok &= Check(icons.size() == 2u && hostState.RegisterIconCalls == 2,
                            "Host must receive registered plugin SVGs");

                ok &= Check(svc->UnregisterIcon(svc->User, owner, "kite.test.panel/inline") ==
                                Kite::SDK::EditorPanelStatus::Ok &&
                                hostState.UnregisterIconCalls == 1 &&
                                hostState.LastUnregisteredIcon == "kite.test.panel/inline",
                            "UnregisterIcon must remove icon and notify host");

                ok &= Check(svc->RegisterIconSvg(svc->User, owner, "kite.test.panel/inline", kInlineSvg) ==
                                Kite::SDK::EditorPanelStatus::Ok,
                            "Re-registering an unregistered icon must succeed without cleanup-token collision");
            }

            ok &= Check(svc->SelectEntity(svc->User, owner, sceneId, ent2) == Kite::SDK::EditorPanelStatus::Ok &&
                            hostState.LastSelectedUUID == ent2,
                        "SelectEntity must forward to Editor host");

            ok &= Check(svc->SelectAsset(svc->User, owner, "materials/Stone.kiteasset") == Kite::SDK::EditorPanelStatus::Ok &&
                            hostState.LastSelectedAsset == "materials/Stone.kiteasset" &&
                            svc->SelectAsset(svc->User, owner, "missing.kiteasset") == Kite::SDK::EditorPanelStatus::NotFound &&
                            svc->SelectAsset(svc->User, owner, "") == Kite::SDK::EditorPanelStatus::InvalidArgument,
                        "SelectAsset must forward valid paths and enforce NotFound / InvalidArgument status");

            // Unload/stop plugin and verify automatic cleanup
            plugin.Stop();
            session.Drain();

            std::vector<Kite::RegisteredEditorPanelInfo> remaining;
            session.GetRegisteredEditorPanels(remaining);
            std::vector<Kite::RegisteredEntityTemplateInfo> remainingTemplates;
            session.GetRegisteredEntityTemplates(remainingTemplates);
            std::vector<Kite::RegisteredPluginIconInfo> remainingIcons;
            session.GetRegisteredPluginIcons(remainingIcons);
            ok &= Check(remaining.empty() && remainingTemplates.empty() && remainingIcons.empty() &&
                            session.GetActiveViewportModePanelId().empty(),
                        "Plugin stop must cleanly unregister all EditorPanels, EntityTemplates, PluginIcons, and clear active mode");
        }
        std::filesystem::remove_all(tempRoot, ec);

        session.Stop();
    }

    subsystems.ShutdownAll();
    if (!ok) return 1;
    std::cout << "KiteM41PluginPanelContractTests: PASS\n";
    return 0;
}
