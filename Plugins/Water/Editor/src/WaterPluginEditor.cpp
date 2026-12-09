#include "WaterEditorInternal.hpp"

#include <cstring>
#include <string>

namespace KiteWater::Editor {

const Kite::SDK::EditorServices* EditorSvc = nullptr;
const Kite::SDK::RuntimeServices* RuntimeSvc = nullptr;
const Kite::SDK::EditorViewportToolService* ViewportToolsSvc = nullptr;
const Kite::SDK::EditorPanelService* PanelSvc = nullptr;
const Kite::SDK::WorldQueryService* WorldQuerySvc = nullptr;
std::uint64_t EditorOwner = 0ull;
WaterEditorToolState ToolState{};

namespace {

constexpr const char* kWaterSvgIcon =
    "<svg viewBox='0 0 24 24' fill='none' stroke='currentColor' stroke-width='2'>"
    "<path d='M2 12c2.5-2.5 5-2.5 7.5 0s5 2.5 7.5 0 5-2.5 5-2.5'/>"
    "<path d='M2 17c2.5-2.5 5-2.5 7.5 0s5 2.5 7.5 0 5-2.5 5-2.5'/>"
    "<path d='M12 3v4'/></svg>";

struct WaterUndoPayload {
    std::uint64_t SceneId = 0ull;
    std::uint64_t EntityId = 0ull;
    std::uint32_t Kind = 0u;
    std::string Before;
    std::string After;
};

} // namespace

const char* ComponentTypeIdForKind(std::uint32_t kind) noexcept {
    switch (kind) {
        case kWaterCompOcean:       return "kite.water/Ocean";
        case kWaterCompLake:        return "kite.water/Lake";
        case kWaterCompVolume:      return "kite.water/WaterVolume";
        case kWaterCompBuoyancy:    return "kite.water/Buoyancy";
        case kWaterCompWakeEmitter: return "kite.water/WakeEmitter";
        default:                    return "kite.water/Ocean";
    }
}

std::string CaptureWaterSnapshot(std::uint32_t kind, const void* comp) {
    if (!comp) return {};
    const std::uint32_t needed = kite_water_serialize_snapshot(kind, comp, nullptr, 0u);
    if (needed == 0u) return {};
    std::string buf(needed + 1u, '\0');
    kite_water_serialize_snapshot(kind, comp, buf.data(), needed + 1u);
    buf.resize(needed);
    return buf;
}

const std::string& EnsureWaterUndoAnchor(std::uint32_t kind,
                                         std::uint64_t sceneId,
                                         std::uint64_t entityId,
                                         void* comp) {
    if (ToolState.UndoAnchor.SceneId != sceneId ||
        ToolState.UndoAnchor.EntityId != entityId ||
        ToolState.UndoAnchor.CompKind != kind ||
        ToolState.UndoAnchor.ComponentPtr != comp ||
        ToolState.UndoAnchor.Snapshot.empty()) {
        ToolState.UndoAnchor.SceneId = sceneId;
        ToolState.UndoAnchor.EntityId = entityId;
        ToolState.UndoAnchor.CompKind = kind;
        ToolState.UndoAnchor.ComponentPtr = comp;
        ToolState.UndoAnchor.Snapshot = CaptureWaterSnapshot(kind, comp);
    }
    return ToolState.UndoAnchor.Snapshot;
}

void PushWaterUndoSnapshot(std::uint32_t kind,
                           std::uint64_t sceneId,
                           std::uint64_t entityId,
                           const char* label,
                           std::string before,
                           std::string after) {
    if (!ViewportToolsSvc || !ViewportToolsSvc->PushPluginUndoCommand ||
        before.empty() || after.empty() || before == after) {
        return;
    }
    auto* payload = new WaterUndoPayload{sceneId, entityId, kind, std::move(before), std::move(after)};
    Kite::SDK::PluginUndoCallbacksPOD cb{};
    cb.StructSize = sizeof(cb);
    cb.Version = Kite::SDK::Version;
    cb.Data = payload;
    cb.EstimatedBytes = static_cast<std::uint32_t>(
        payload->Before.size() + payload->After.size() + sizeof(WaterUndoPayload));
    cb.Undo = [](void* d) -> bool {
        auto* p = static_cast<WaterUndoPayload*>(d);
        if (!p || !RuntimeSvc || !RuntimeSvc->GetComponent || EditorOwner == 0ull) return false;
        void* comp = RuntimeSvc->GetComponent(
            RuntimeSvc->User, EditorOwner, {p->SceneId, p->EntityId}, ComponentTypeIdForKind(p->Kind));
        if (!comp || !kite_water_apply_snapshot(p->Kind, comp, p->Before.data(), static_cast<std::uint32_t>(p->Before.size()))) {
            return false;
        }
        if (ToolState.UndoAnchor.SceneId == p->SceneId && ToolState.UndoAnchor.EntityId == p->EntityId &&
            ToolState.UndoAnchor.CompKind == p->Kind) {
            ToolState.UndoAnchor.Snapshot = p->Before;
        }
        return true;
    };
    cb.Redo = [](void* d) -> bool {
        auto* p = static_cast<WaterUndoPayload*>(d);
        if (!p || !RuntimeSvc || !RuntimeSvc->GetComponent || EditorOwner == 0ull) return false;
        void* comp = RuntimeSvc->GetComponent(
            RuntimeSvc->User, EditorOwner, {p->SceneId, p->EntityId}, ComponentTypeIdForKind(p->Kind));
        if (!comp || !kite_water_apply_snapshot(p->Kind, comp, p->After.data(), static_cast<std::uint32_t>(p->After.size()))) {
            return false;
        }
        if (ToolState.UndoAnchor.SceneId == p->SceneId && ToolState.UndoAnchor.EntityId == p->EntityId &&
            ToolState.UndoAnchor.CompKind == p->Kind) {
            ToolState.UndoAnchor.Snapshot = p->After;
        }
        return true;
    };
    cb.Destroy = [](void* d) {
        delete static_cast<WaterUndoPayload*>(d);
    };
    if (ViewportToolsSvc->PushPluginUndoCommand(ViewportToolsSvc->User, EditorOwner, sceneId, label, &cb) !=
        Kite::SDK::EditorViewportToolStatus::Ok) {
        delete payload;
    } else {
        ToolState.UndoAnchor.Snapshot = payload->After;
    }
}

} // namespace KiteWater::Editor

#if defined(KITE_PLUGIN_DESCRIPTOR) && defined(KITE_PLUGIN_ID) && defined(KITE_PLUGIN_MODULE_NAME)
KITE_PLUGIN_DESCRIPTOR(KITE_PLUGIN_ID, KITE_PLUGIN_MODULE_NAME)
#endif

KITE_PLUGIN_EXPORT bool kite_plugin_start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
    try {
        if (!host || host->struct_size != sizeof(*host) ||
            host->abi_version != Kite::PluginRuntime::kPluginAbiVersion || !host->get_service) {
            return false;
        }
        using namespace KiteWater::Editor;
        EditorOwner = host->owner_id;
        EditorSvc = static_cast<const Kite::SDK::EditorServices*>(
            host->get_service(host->user_data, Kite::SDK::EditorService, sizeof(Kite::SDK::EditorServices)));
        if (!EditorSvc || EditorSvc != KiteEditorHost_GetV1()) return false;

        if (!EditorSvc->RegisterInspector(EditorSvc->User, EditorOwner, "kite.water/Ocean", DrawOceanInspector, nullptr) ||
            !EditorSvc->RegisterInspector(EditorSvc->User, EditorOwner, "kite.water/Lake", DrawLakeInspector, nullptr) ||
            !EditorSvc->RegisterInspector(EditorSvc->User, EditorOwner, "kite.water/WaterVolume", DrawWaterVolumeInspector, nullptr) ||
            !EditorSvc->RegisterInspector(EditorSvc->User, EditorOwner, "kite.water/Buoyancy", DrawBuoyancyInspector, nullptr) ||
            !EditorSvc->RegisterInspector(EditorSvc->User, EditorOwner, "kite.water/WakeEmitter", DrawWakeEmitterInspector, nullptr)) {
            return false;
        }

        RuntimeSvc = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        ViewportToolsSvc = static_cast<const Kite::SDK::EditorViewportToolService*>(
            host->get_service(host->user_data, Kite::SDK::EditorViewportToolServiceId, sizeof(Kite::SDK::EditorViewportToolService)));
        PanelSvc = static_cast<const Kite::SDK::EditorPanelService*>(
            host->get_service(host->user_data, Kite::SDK::EditorPanelServiceId, sizeof(Kite::SDK::EditorPanelService)));
        WorldQuerySvc = static_cast<const Kite::SDK::WorldQueryService*>(
            host->get_service(host->user_data, Kite::SDK::WorldQueryServiceId, sizeof(Kite::SDK::WorldQueryService)));

        if (ViewportToolsSvc && ViewportToolsSvc->RegisterViewportTool) {
            Kite::SDK::ViewportToolCallbacksPOD tool{};
            tool.StructSize = sizeof(tool);
            tool.Version = Kite::SDK::Version;
            tool.ToolId = kWaterToolId;
            tool.DisplayName = "Water Boundary & Wake Tool";
            tool.IsActive = &WaterToolIsActive;
            tool.WantsCapture = &WaterToolWantsCapture;
            tool.OnViewportEvent = &WaterToolOnViewportEvent;
            tool.OnDrawOverlay = &WaterToolOnDrawOverlay;
            (void)ViewportToolsSvc->RegisterViewportTool(ViewportToolsSvc->User, EditorOwner, &tool);
        }

        if (PanelSvc && PanelSvc->RegisterIconSvg) {
            (void)PanelSvc->RegisterIconSvg(PanelSvc->User, EditorOwner, "kite.water/water", kWaterSvgIcon);
        }
        if (PanelSvc && PanelSvc->RegisterPanel) {
            Kite::SDK::EditorPanelDescPOD panel{};
            panel.StructSize = sizeof(panel);
            panel.Version = Kite::SDK::Version;
            panel.PanelId = kWaterPanelId;
            panel.Title = "Water Tools";
            panel.ShortLabel = "Water";
            panel.IconName = "kite.water/water";
            panel.Tooltip = "Lake boundary polygon editing, optical water presets, and wake brush";
            panel.LinkedViewportToolId = kWaterToolId;
            panel.TargetComponentTypeId = "kite.water/Lake";
            panel.Kind = Kite::SDK::EditorPanelKind::ViewportMode;
            panel.DefaultSlot = Kite::SDK::EditorPanelSlot::ViewportToolbar;
            panel.SortOrder = 40;
            panel.Draw = &DrawWaterToolPanel;
            panel.OnActivated = &OnWaterToolPanelActivated;
            panel.OnDeactivated = &OnWaterToolPanelDeactivated;
            (void)PanelSvc->RegisterPanel(PanelSvc->User, EditorOwner, &panel);
        }
        if (PanelSvc && PanelSvc->RegisterEntityTemplate) {
            auto regTmpl = [&](const char* id, const char* name, const char* comp, const char* panel, std::int32_t order) {
                Kite::SDK::EditorEntityTemplateDescPOD tmpl{};
                tmpl.StructSize = sizeof(tmpl);
                tmpl.Version = Kite::SDK::Version;
                tmpl.TemplateId = id;
                tmpl.DisplayName = name;
                tmpl.Category = "Water";
                tmpl.IconName = "kite.water/water";
                tmpl.ComponentTypeId = comp;
                tmpl.ActivatePanelId = panel;
                tmpl.SortOrder = order;
                (void)PanelSvc->RegisterEntityTemplate(PanelSvc->User, EditorOwner, &tmpl);
            };
            regTmpl("kite.water/OceanTmpl", "Ocean", "kite.water/Ocean", nullptr, 40);
            regTmpl("kite.water/LakeTmpl", "Lake", "kite.water/Lake", kWaterPanelId, 41);
            regTmpl("kite.water/VolumeTmpl", "Water Volume", "kite.water/WaterVolume", nullptr, 42);
            regTmpl("kite.water/BuoyancyTmpl", "Buoyancy Body", "kite.water/Buoyancy", nullptr, 43);
            regTmpl("kite.water/WakeTmpl", "Wake Emitter", "kite.water/WakeEmitter", nullptr, 44);
        }
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    using namespace KiteWater::Editor;
    if (PanelSvc && PanelSvc->UnregisterEntityTemplate && EditorOwner != 0ull) {
        PanelSvc->UnregisterEntityTemplate(PanelSvc->User, EditorOwner, "kite.water/OceanTmpl");
        PanelSvc->UnregisterEntityTemplate(PanelSvc->User, EditorOwner, "kite.water/LakeTmpl");
        PanelSvc->UnregisterEntityTemplate(PanelSvc->User, EditorOwner, "kite.water/VolumeTmpl");
        PanelSvc->UnregisterEntityTemplate(PanelSvc->User, EditorOwner, "kite.water/BuoyancyTmpl");
        PanelSvc->UnregisterEntityTemplate(PanelSvc->User, EditorOwner, "kite.water/WakeTmpl");
    }
    if (PanelSvc && PanelSvc->UnregisterPanel && EditorOwner != 0ull) {
        PanelSvc->UnregisterPanel(PanelSvc->User, EditorOwner, kWaterPanelId);
    }
    if (PanelSvc && PanelSvc->UnregisterIcon && EditorOwner != 0ull) {
        PanelSvc->UnregisterIcon(PanelSvc->User, EditorOwner, "kite.water/water");
    }
    if (ViewportToolsSvc && ViewportToolsSvc->UnregisterViewportTool && EditorOwner != 0ull) {
        ViewportToolsSvc->UnregisterViewportTool(ViewportToolsSvc->User, EditorOwner, kWaterToolId);
    }
    ToolState = {};
    WorldQuerySvc = nullptr;
    PanelSvc = nullptr;
    ViewportToolsSvc = nullptr;
    RuntimeSvc = nullptr;
    EditorSvc = nullptr;
    EditorOwner = 0ull;
}
