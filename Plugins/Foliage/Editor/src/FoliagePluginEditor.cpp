#include <Kite/PluginSDK.hpp>
#include <KiteFoliage/NativeFoliage.hpp>
#include <KiteFoliageEditor/FoliageBrushes.hpp>
#include <cstdio>
#include <cstdint>
#include <memory>

#if defined(_WIN32)
#define MODULE_IMPORT extern "C" __declspec(dllimport)
#else
#define MODULE_IMPORT extern "C"
#endif

MODULE_IMPORT std::uint32_t kite_foliage_get_api_version() noexcept;
MODULE_IMPORT void kite_foliage_sync_batches(void*) noexcept;
MODULE_IMPORT void* kite_foliage_find_volume(std::uint64_t, std::uint64_t) noexcept;

namespace {

const Kite::SDK::EditorServices* editor = nullptr;
const Kite::SDK::RuntimeServices* runtime = nullptr;
const Kite::SDK::EditorViewportToolService* viewportTools = nullptr;
const Kite::SDK::PluginBusService* busService = nullptr;
std::uint64_t g_EditorOwner = 0ull;

struct FoliageEditorState {
    KiteFoliageEditor::FoliageBrushSettings Brush{};
    KiteFoliageEditor::FoliageBrushOverlayFlags Overlays{};
    KiteFoliageEditor::FoliageStrokeDelta LastDelta{};
    std::size_t LastUndoEstimatedBytes = 0u;
} g_EditorState{};

struct FoliageStrokeUndoPayload {
    std::uint64_t SceneId = 0ull;
    std::uint64_t EntityId = 0ull;
    KiteFoliageEditor::FoliageStrokeDelta Delta{};
};

void PushFoliageDeltaUndo(std::uint64_t sceneId,
                          std::uint64_t entityId,
                          const char* label,
                          KiteFoliageEditor::FoliageStrokeDelta delta) {
    g_EditorState.LastUndoEstimatedBytes = delta.EstimatedBytes();
    g_EditorState.LastDelta = delta;
    if (!viewportTools || !viewportTools->PushPluginUndoCommand || delta.IsEmpty() || g_EditorOwner == 0ull) {
        return;
    }
    auto* payload = new FoliageStrokeUndoPayload{sceneId, entityId, std::move(delta)};
    Kite::SDK::PluginUndoCallbacksPOD cb{};
    cb.StructSize = sizeof(cb);
    cb.Version = Kite::SDK::Version;
    cb.Data = payload;
    cb.EstimatedBytes = static_cast<std::uint32_t>(payload->Delta.EstimatedBytes());
    cb.Undo = [](void* d) -> bool {
        auto* p = static_cast<FoliageStrokeUndoPayload*>(d);
        if (!p || g_EditorOwner == 0ull) return false;
        auto* comp = static_cast<KiteFoliage::NativeFoliageVolume*>(
            kite_foliage_find_volume(p->SceneId, p->EntityId));
        if (!comp || !p->Delta.ApplyBefore(*comp)) return false;
        kite_foliage_sync_batches(comp);
        return true;
    };
    cb.Redo = [](void* d) -> bool {
        auto* p = static_cast<FoliageStrokeUndoPayload*>(d);
        if (!p || g_EditorOwner == 0ull) return false;
        auto* comp = static_cast<KiteFoliage::NativeFoliageVolume*>(
            kite_foliage_find_volume(p->SceneId, p->EntityId));
        if (!comp || !p->Delta.ApplyAfter(*comp)) return false;
        kite_foliage_sync_batches(comp);
        return true;
    };
    cb.Destroy = [](void* d) {
        delete static_cast<FoliageStrokeUndoPayload*>(d);
    };
    if (viewportTools->PushPluginUndoCommand(viewportTools->User, g_EditorOwner, sceneId, label, &cb) !=
        Kite::SDK::EditorViewportToolStatus::Ok) {
        delete payload;
    }
}

void DrawInspector(void*, Kite::SDK::EntityRef entity, void* component) {
    auto* data = static_cast<KiteFoliage::NativeFoliageVolume*>(component);
    if (!data || !editor) return;
    if (editor->DragFloat) {
        editor->DragFloat(editor->User, "Cell Size (m)", &data->CellSizeMeters, 1.0f);
        editor->DragFloat(editor->User, "Stream In Radius", &data->StreamInRadius, 1.0f);
        editor->DragFloat(editor->User, "Trunk Collision Radius", &data->TrunkCollisionRadiusMeters, 0.5f);
        editor->DragFloat(editor->User, "Brush Radius (m)", &g_EditorState.Brush.RadiusMeters, 0.5f);
        editor->DragFloat(editor->User, "Brush Density", &g_EditorState.Brush.Density, 0.05f);
        editor->DragFloat(editor->User, "Brush Scale Mul", &g_EditorState.Brush.ScaleMultiplier, 0.05f);
    }
    if (editor->Button && editor->Button(editor->User, "Apply Foliage Stroke")) {
        KiteFoliageEditor::FoliageStrokeDelta delta{};
        if (KiteFoliageEditor::FoliageBrushes::ApplyStroke(
                *data, g_EditorState.Brush, 0.0f, 0.0f, 0.0f, &delta) > 0u) {
            kite_foliage_sync_batches(data);
            PushFoliageDeltaUndo(entity.Scene, entity.Entity, "Foliage Brush Stroke", std::move(delta));
        }
    }
    if (editor->Button && editor->Button(editor->User, "Re-bake Impostor")) {
        if (busService && busService->PublishPluginEvent && g_EditorOwner != 0ull) {
            const char* spId = !data->SpeciesPalette.empty() ? data->SpeciesPalette.front().SpeciesId.c_str() : "Default";
            busService->PublishPluginEvent(
                busService->User, g_EditorOwner, entity.Scene, "foliage.editor.rebake_impostor",
                spId, static_cast<std::uint32_t>(std::char_traits<char>::length(spId) + 1u));
        }
    }
    if (editor->Text) {
        char buf[256]{};
        std::snprintf(buf, sizeof(buf), "Cells: %zu | LastUndoBytes: %zu | DataPath: %s",
                      data->Cells.size(),
                      g_EditorState.LastUndoEstimatedBytes,
                      data->DataPath.empty() ? "<unset>" : data->DataPath.c_str());
        editor->Text(editor->User, buf);
    }
}

} // namespace

KITE_PLUGIN_EXPORT std::uint32_t kite_foliage_editor_apply_brush(void* compPtr,
                                                                 std::uint64_t sceneId,
                                                                 std::uint64_t entityId,
                                                                 std::uint8_t mode,
                                                                 float wx,
                                                                 float wy,
                                                                 float wz,
                                                                 float radius,
                                                                 float density,
                                                                 float scaleMul,
                                                                 std::uint32_t seed,
                                                                 const char* speciesFilter,
                                                                 float minSpacing) noexcept {
    auto* data = static_cast<KiteFoliage::NativeFoliageVolume*>(compPtr);
    if (!data) return 0u;
    KiteFoliageEditor::FoliageBrushSettings settings{};
    settings.Mode = static_cast<KiteFoliageEditor::FoliageBrushMode>(mode);
    settings.RadiusMeters = radius;
    settings.Density = density;
    settings.ScaleMultiplier = scaleMul;
    settings.Seed = seed;
    settings.SpeciesFilterId = speciesFilter ? speciesFilter : "";
    settings.MinSpacingMeters = minSpacing;
    KiteFoliageEditor::FoliageStrokeDelta delta{};
    const std::uint32_t affected = KiteFoliageEditor::FoliageBrushes::ApplyStroke(*data, settings, wx, wy, wz, &delta);
    if (!delta.IsEmpty()) {
        kite_foliage_sync_batches(data);
        PushFoliageDeltaUndo(sceneId, entityId, "Foliage Brush Stroke", std::move(delta));
    }
    return affected;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_foliage_editor_get_last_undo_bytes() noexcept {
    return static_cast<std::uint32_t>(g_EditorState.LastUndoEstimatedBytes);
}

KITE_PLUGIN_EXPORT bool kite_foliage_editor_apply_last_undo(void* compPtr, bool undo) noexcept {
    auto* data = static_cast<KiteFoliage::NativeFoliageVolume*>(compPtr);
    if (!data || g_EditorState.LastDelta.IsEmpty()) return false;
    const bool ok = undo ? g_EditorState.LastDelta.ApplyBefore(*data)
                         : g_EditorState.LastDelta.ApplyAfter(*data);
    if (ok) {
        kite_foliage_sync_batches(data);
    }
    return ok;
}

KITE_PLUGIN_EXPORT bool kite_foliage_editor_request_impostor_rebake(std::uint64_t sceneId,
                                                                   const char* speciesId) noexcept {
    if (!busService || !busService->PublishPluginEvent || g_EditorOwner == 0ull) return false;
    const char* name = (speciesId && speciesId[0] != '\0') ? speciesId : "Default";
    return busService->PublishPluginEvent(
               busService->User, g_EditorOwner, sceneId, "foliage.editor.rebake_impostor",
               name, static_cast<std::uint32_t>(std::char_traits<char>::length(name) + 1u)) ==
           Kite::SDK::PluginBusStatus::Ok;
}

#if defined(KITE_PLUGIN_DESCRIPTOR) && defined(KITE_PLUGIN_ID) && defined(KITE_PLUGIN_MODULE_NAME)
KITE_PLUGIN_DESCRIPTOR(KITE_PLUGIN_ID, KITE_PLUGIN_MODULE_NAME)
#endif

KITE_PLUGIN_EXPORT bool kite_plugin_start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
    try {
        if (!host || host->struct_size != sizeof(*host) ||
            host->abi_version != Kite::PluginRuntime::kPluginAbiVersion || !host->get_service) {
            return false;
        }
        (void)kite_foliage_get_api_version();
        g_EditorOwner = host->owner_id;
        editor = static_cast<const Kite::SDK::EditorServices*>(
            host->get_service(host->user_data, Kite::SDK::EditorService, sizeof(Kite::SDK::EditorServices)));
        if (!editor || editor != KiteEditorHost_GetV1()) return false;
        if (!editor->RegisterInspector(editor->User, g_EditorOwner, "kite.foliage/FoliageVolume", DrawInspector, nullptr)) {
            return false;
        }
        runtime = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        viewportTools = static_cast<const Kite::SDK::EditorViewportToolService*>(
            host->get_service(host->user_data, Kite::SDK::EditorViewportToolServiceId,
                              sizeof(Kite::SDK::EditorViewportToolService)));
        busService = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId,
                              sizeof(Kite::SDK::PluginBusService)));
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    busService = nullptr;
    viewportTools = nullptr;
    runtime = nullptr;
    editor = nullptr;
    g_EditorOwner = 0ull;
}
