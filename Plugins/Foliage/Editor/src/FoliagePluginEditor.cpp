#include <Kite/PluginSDK.hpp>
#include <KiteFoliage/NativeFoliage.hpp>
#include <KiteFoliageEditor/FoliageBrushes.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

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
const Kite::SDK::EditorPanelService* panelService = nullptr;
const Kite::SDK::PluginBusService* busService = nullptr;
std::uint64_t g_EditorOwner = 0ull;
constexpr const char* kFoliagePanelId = "kite.foliage/PaintMode";
constexpr const char* kFoliageToolId = "kite.foliage/PaintTool";
constexpr const char* kFoliageTemplateId = "kite.foliage/FoliageVolumeTemplate";

struct FoliageEditorState {
    KiteFoliageEditor::FoliageBrushSettings Brush{};
    KiteFoliageEditor::FoliageBrushOverlayFlags Overlays{};
    KiteFoliageEditor::FoliageStrokeDelta LastDelta{};
    std::size_t LastUndoEstimatedBytes = 0u;
    bool PaintModeActive = false;
    bool HasHoverHit = false;
    std::array<float, 3> HoverWorldPos{0.0f, 0.0f, 0.0f};
    std::array<float, 3> HoverWorldNormal{0.0f, 1.0f, 0.0f};
    bool StrokeActive = false;
    bool HasLastDab = false;
    std::array<float, 3> LastDabPos{0.0f, 0.0f, 0.0f};
    std::vector<KiteFoliageEditor::FoliageStrokeDelta> StrokeDabs{};
    char SpeciesFilterBuf[128]{};
} g_EditorState{};

struct FoliageStrokeUndoPayload {
    std::uint64_t SceneId = 0ull;
    std::uint64_t EntityId = 0ull;
    std::vector<KiteFoliageEditor::FoliageStrokeDelta> Dabs{};
};

void PushFoliageCompoundUndo(std::uint64_t sceneId,
                             std::uint64_t entityId,
                             const char* label,
                             std::vector<KiteFoliageEditor::FoliageStrokeDelta> dabs) {
    if (dabs.empty()) return;
    std::size_t totalBytes = 0u;
    for (const auto& d : dabs) {
        totalBytes += d.EstimatedBytes();
    }
    g_EditorState.LastUndoEstimatedBytes = totalBytes;
    g_EditorState.LastDelta = dabs.back();
    if (!viewportTools || !viewportTools->PushPluginUndoCommand || totalBytes == 0u || g_EditorOwner == 0ull) {
        return;
    }
    auto* payload = new FoliageStrokeUndoPayload{sceneId, entityId, std::move(dabs)};
    Kite::SDK::PluginUndoCallbacksPOD cb{};
    cb.StructSize = sizeof(cb);
    cb.Version = Kite::SDK::Version;
    cb.Data = payload;
    cb.EstimatedBytes = static_cast<std::uint32_t>(std::min<std::size_t>(totalBytes, UINT32_MAX));
    cb.Undo = [](void* d) -> bool {
        auto* p = static_cast<FoliageStrokeUndoPayload*>(d);
        if (!p || g_EditorOwner == 0ull) return false;
        auto* comp = static_cast<KiteFoliage::NativeFoliageVolume*>(
            kite_foliage_find_volume(p->SceneId, p->EntityId));
        if (!comp) return false;
        for (auto it = p->Dabs.rbegin(); it != p->Dabs.rend(); ++it) {
            if (!it->ApplyBefore(*comp)) return false;
        }
        kite_foliage_sync_batches(comp);
        return true;
    };
    cb.Redo = [](void* d) -> bool {
        auto* p = static_cast<FoliageStrokeUndoPayload*>(d);
        if (!p || g_EditorOwner == 0ull) return false;
        auto* comp = static_cast<KiteFoliage::NativeFoliageVolume*>(
            kite_foliage_find_volume(p->SceneId, p->EntityId));
        if (!comp) return false;
        for (const auto& dab : p->Dabs) {
            if (!dab.ApplyAfter(*comp)) return false;
        }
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

void PushFoliageDeltaUndo(std::uint64_t sceneId,
                          std::uint64_t entityId,
                          const char* label,
                          KiteFoliageEditor::FoliageStrokeDelta delta) {
    if (delta.IsEmpty()) return;
    std::vector<KiteFoliageEditor::FoliageStrokeDelta> dabs;
    dabs.push_back(std::move(delta));
    PushFoliageCompoundUndo(sceneId, entityId, label, std::move(dabs));
}

KiteFoliage::NativeFoliageVolume* LookupFoliageVolume(std::uint64_t sceneId, std::uint64_t entityId) {
    if (sceneId == 0ull || entityId == 0ull) return nullptr;
    if (runtime && runtime->GetComponent && g_EditorOwner != 0ull) {
        if (void* p = runtime->GetComponent(runtime->User, g_EditorOwner, {sceneId, entityId}, "kite.foliage/FoliageVolume")) {
            return static_cast<KiteFoliage::NativeFoliageVolume*>(p);
        }
    }
    return static_cast<KiteFoliage::NativeFoliageVolume*>(kite_foliage_find_volume(sceneId, entityId));
}

void CommitFoliageStroke(std::uint64_t sceneId, std::uint64_t entityId) {
    if (g_EditorState.StrokeActive && !g_EditorState.StrokeDabs.empty()) {
        PushFoliageCompoundUndo(sceneId, entityId, "Foliage Paint Stroke", std::move(g_EditorState.StrokeDabs));
    }
    g_EditorState.StrokeActive = false;
    g_EditorState.HasLastDab = false;
    g_EditorState.StrokeDabs.clear();
}

bool FoliageToolIsActive(void*, std::uint64_t sceneId, std::uint64_t selectedEntityUUID) {
    return g_EditorState.PaintModeActive && LookupFoliageVolume(sceneId, selectedEntityUUID) != nullptr;
}

bool FoliageToolWantsCapture(void*, std::uint64_t, const Kite::SDK::ViewportMouseStatePOD* mouse) {
    return g_EditorState.PaintModeActive && mouse && mouse->Hovered != 0u && mouse->AltHeld == 0u;
}

bool FoliageToolOnViewportEvent(void*,
                                std::uint64_t sceneId,
                                std::uint64_t selectedEntityUUID,
                                const Kite::SDK::ViewportMouseStatePOD* mouse) {
    if (!g_EditorState.PaintModeActive || !mouse || !viewportTools) return false;
    auto* comp = LookupFoliageVolume(sceneId, selectedEntityUUID);
    if (!comp) {
        CommitFoliageStroke(sceneId, selectedEntityUUID);
        g_EditorState.HasHoverHit = false;
        return false;
    }

    if (mouse->LeftReleased != 0u && g_EditorState.StrokeActive) {
        CommitFoliageStroke(sceneId, selectedEntityUUID);
        return true;
    }

    if (mouse->AltHeld != 0u) return false;

    Kite::SDK::ViewportRayHitPOD hit{};
    if (!viewportTools->RaycastViewport ||
        viewportTools->RaycastViewport(
            viewportTools->User, g_EditorOwner, sceneId,
            mouse->RayOrigin, mouse->RayDirection, 5000.0f, &hit) !=
            Kite::SDK::EditorViewportToolStatus::Ok ||
        hit.Hit == 0u) {
        g_EditorState.HasHoverHit = false;
        return false;
    }

    g_EditorState.HasHoverHit = true;
    std::memcpy(g_EditorState.HoverWorldPos.data(), hit.Position, sizeof(hit.Position));
    std::memcpy(g_EditorState.HoverWorldNormal.data(), hit.Normal, sizeof(hit.Normal));

    const float dx = g_EditorState.HoverWorldPos[0] - g_EditorState.LastDabPos[0];
    const float dy = g_EditorState.HoverWorldPos[1] - g_EditorState.LastDabPos[1];
    const float dz = g_EditorState.HoverWorldPos[2] - g_EditorState.LastDabPos[2];
    const float distSq = dx * dx + dy * dy + dz * dz;
    const float stepDist = std::max(0.5f, g_EditorState.Brush.RadiusMeters * 0.35f);

    const bool shouldDab = (mouse->LeftPressed != 0u) ||
                           (mouse->LeftDown != 0u && g_EditorState.StrokeActive &&
                            (!g_EditorState.HasLastDab || distSq >= stepDist * stepDist));
    if (!shouldDab) {
        return false;
    }

    if (mouse->LeftPressed != 0u) {
        g_EditorState.StrokeActive = true;
        g_EditorState.StrokeDabs.clear();
    }

    KiteFoliageEditor::FoliageBrushSettings dabSettings = g_EditorState.Brush;
    if (mouse->ShiftHeld != 0u && dabSettings.Mode == KiteFoliageEditor::FoliageBrushMode::Paint) {
        dabSettings.Mode = KiteFoliageEditor::FoliageBrushMode::Erase;
    }

    KiteFoliageEditor::FoliageStrokeDelta dabDelta{};
    const std::uint32_t affected = KiteFoliageEditor::FoliageBrushes::ApplyStroke(
        *comp, dabSettings,
        g_EditorState.HoverWorldPos[0], g_EditorState.HoverWorldPos[1], g_EditorState.HoverWorldPos[2],
        &dabDelta);
    g_EditorState.LastDabPos = g_EditorState.HoverWorldPos;
    g_EditorState.HasLastDab = true;
    if (!dabDelta.IsEmpty()) {
        kite_foliage_sync_batches(comp);
        g_EditorState.LastDelta = dabDelta;
        g_EditorState.StrokeDabs.push_back(std::move(dabDelta));
    }
    return affected > 0u || mouse->LeftPressed != 0u;
}

void FoliageToolOnDrawOverlay(void*,
                              std::uint64_t sceneId,
                              std::uint64_t selectedEntityUUID,
                              const Kite::SDK::ViewportMouseStatePOD* mouse) {
    if (!g_EditorState.PaintModeActive || !g_EditorState.HasHoverHit ||
        !viewportTools || !viewportTools->DrawBrushDecalRing) {
        return;
    }
    if (!LookupFoliageVolume(sceneId, selectedEntityUUID)) return;
    const bool erasing = (g_EditorState.Brush.Mode == KiteFoliageEditor::FoliageBrushMode::Erase) ||
                         (mouse && mouse->ShiftHeld != 0u &&
                          g_EditorState.Brush.Mode == KiteFoliageEditor::FoliageBrushMode::Paint);
    const float paintColor[4]{0.25f, 0.85f, 0.35f, 0.9f};
    const float eraseColor[4]{0.92f, 0.28f, 0.25f, 0.9f};
    const float outerR = std::max(0.25f, g_EditorState.Brush.RadiusMeters);
    const float innerR = std::max(0.1f, outerR * 0.55f);
    viewportTools->DrawBrushDecalRing(
        viewportTools->User, g_EditorOwner, sceneId,
        g_EditorState.HoverWorldPos.data(), g_EditorState.HoverWorldNormal.data(),
        innerR, outerR, erasing ? eraseColor : paintColor);
}

void OnFoliageModeActivated(void*, const Kite::SDK::EditorPanelContextPOD*) {
    g_EditorState.PaintModeActive = true;
}

void OnFoliageModeDeactivated(void*, const Kite::SDK::EditorPanelContextPOD* ctx) {
    if (ctx && g_EditorState.StrokeActive) {
        CommitFoliageStroke(ctx->ActiveSceneId, ctx->PrimaryTargetEntityUUID);
    }
    g_EditorState.PaintModeActive = false;
    g_EditorState.HasHoverHit = false;
    g_EditorState.StrokeActive = false;
    g_EditorState.HasLastDab = false;
    g_EditorState.StrokeDabs.clear();
}

void DrawFoliageLeftToolbar(void*, const Kite::SDK::EditorPanelContextPOD* ctx) {
    if (!panelService || g_EditorOwner == 0ull || !ctx) return;

    const std::uint64_t sceneId = ctx->ActiveSceneId;
    const std::uint64_t targetUUID = ctx->PrimaryTargetEntityUUID;
    auto* data = LookupFoliageVolume(sceneId, targetUUID);
    if (!data) {
        if (panelService->ViewportToolIconButton &&
            panelService->ViewportToolIconButton(
                panelService->User, g_EditorOwner, "##FoliageCreate",
                "plus", "+", "Create Foliage Volume Entity", false) &&
            panelService->CreateEntityWithComponent && sceneId != 0ull) {
            std::uint64_t createdUUID = 0ull;
            panelService->CreateEntityWithComponent(
                panelService->User, g_EditorOwner, sceneId, "FoliageVolume", "kite.foliage/FoliageVolume", &createdUUID);
        }
        return;
    }

    struct BrushToolItem {
        const char* Id;
        const char* IconName;
        const char* ShortLabel;
        const char* Tooltip;
    };
    static constexpr BrushToolItem kTools[6] = {
        {"##FB_Paint",   "kite.foliage/paint",   "Pt", "Paint foliage instances (Hold Shift to Erase)"},
        {"##FB_Erase",   "kite.foliage/erase",   "Er", "Erase foliage instances"},
        {"##FB_Density", "kite.foliage/density", "Dn", "Scale foliage instance density"},
        {"##FB_ReSeed",  "kite.foliage/reseed",  "Rs", "Re-seed foliage instances within brush"},
        {"##FB_Filter",  "kite.foliage/filter",  "Fl", "Filter scatter by species ID"},
        {"##FB_Single",  "kite.foliage/single",  "1x", "Place single foliage instance"},
    };

    for (std::int32_t i = 0; i < 6; ++i) {
        const bool active = (static_cast<std::int32_t>(g_EditorState.Brush.Mode) == i);
        if (panelService->ViewportToolIconButton &&
            panelService->ViewportToolIconButton(
                panelService->User, g_EditorOwner, kTools[i].Id,
                kTools[i].IconName, kTools[i].ShortLabel, kTools[i].Tooltip, active)) {
            g_EditorState.Brush.Mode = static_cast<KiteFoliageEditor::FoliageBrushMode>(i);
        }
    }

    if (panelService->Separator) panelService->Separator(panelService->User, g_EditorOwner);

    if (panelService->ViewportToolIconButton &&
        panelService->ViewportToolIconButton(
            panelService->User, g_EditorOwner, "##FB_Volume",
            "settings", "Vl", "Foliage Volume Settings, Filter & Actions", false)) {
        if (panelService->OpenToolPopover) {
            panelService->OpenToolPopover(panelService->User, g_EditorOwner, "FoliageVolumePopover");
        }
    }
    if (panelService->BeginToolPopover &&
        panelService->BeginToolPopover(panelService->User, g_EditorOwner, "FoliageVolumePopover")) {
        if (panelService->TextColored) {
            panelService->TextColored(panelService->User, g_EditorOwner,
                                      Kite::SDK::EditorPanelTone::Accent, "Foliage Volume");
        }
        if (panelService->Separator) panelService->Separator(panelService->User, g_EditorOwner);

        if (panelService->FindEntitiesWithComponent && panelService->SelectEntity) {
            std::array<std::uint64_t, 16> uuids{};
            std::uint32_t total = 0u;
            if (panelService->FindEntitiesWithComponent(
                    panelService->User, g_EditorOwner, sceneId, "kite.foliage/FoliageVolume",
                    uuids.data(), static_cast<std::uint32_t>(uuids.size()), &total) == Kite::SDK::EditorPanelStatus::Ok &&
                total > 1u) {
                const std::uint32_t count = std::min<std::uint32_t>(total, static_cast<std::uint32_t>(uuids.size()));
                std::int32_t currentIdx = 0;
                std::vector<std::string> labels(count);
                std::vector<const char*> ptrs(count);
                for (std::uint32_t i = 0u; i < count; ++i) {
                    char buf[64]{};
                    std::snprintf(buf, sizeof(buf), "Foliage #%llu", static_cast<unsigned long long>(uuids[i]));
                    labels[i] = buf;
                    ptrs[i] = labels[i].c_str();
                    if (uuids[i] == targetUUID) currentIdx = static_cast<std::int32_t>(i);
                }
                if (panelService->Combo &&
                    panelService->Combo(panelService->User, g_EditorOwner, "Target Volume", &currentIdx, ptrs.data(), count) &&
                    currentIdx >= 0 && static_cast<std::uint32_t>(currentIdx) < count) {
                    panelService->SelectEntity(panelService->User, g_EditorOwner, sceneId,
                                               uuids[static_cast<std::uint32_t>(currentIdx)]);
                }
            }
        }

        std::int32_t seedInt = static_cast<std::int32_t>(g_EditorState.Brush.Seed);
        if (panelService->DragInt &&
            panelService->DragInt(panelService->User, g_EditorOwner, "Random Seed", &seedInt, 1.0f, 0, 999999)) {
            g_EditorState.Brush.Seed = static_cast<std::uint32_t>(std::max(0, seedInt));
        }
        std::snprintf(g_EditorState.SpeciesFilterBuf, sizeof(g_EditorState.SpeciesFilterBuf), "%s",
                      g_EditorState.Brush.SpeciesFilterId.c_str());
        if (panelService->InputText &&
            panelService->InputText(panelService->User, g_EditorOwner, "Species Filter",
                                    g_EditorState.SpeciesFilterBuf, sizeof(g_EditorState.SpeciesFilterBuf))) {
            g_EditorState.Brush.SpeciesFilterId = g_EditorState.SpeciesFilterBuf;
        }
        if (panelService->Separator) panelService->Separator(panelService->User, g_EditorOwner);
        if (panelService->Button && panelService->Button(panelService->User, g_EditorOwner, "Re-bake Impostor")) {
            if (busService && busService->PublishPluginEvent && g_EditorOwner != 0ull) {
                const char* spId = !data->SpeciesPalette.empty() ? data->SpeciesPalette.front().SpeciesId.c_str() : "Default";
                busService->PublishPluginEvent(
                    busService->User, g_EditorOwner, sceneId, "foliage.editor.rebake_impostor",
                    spId, static_cast<std::uint32_t>(std::char_traits<char>::length(spId) + 1u));
            }
        }
        if (panelService->TextColored) {
            char telemetry[128]{};
            std::snprintf(telemetry, sizeof(telemetry), "Cells: %zu | LastUndo: %zu B",
                          data->Cells.size(), g_EditorState.LastUndoEstimatedBytes);
            panelService->TextColored(panelService->User, g_EditorOwner, Kite::SDK::EditorPanelTone::Muted, telemetry);
        }
        if (panelService->EndToolPopover) panelService->EndToolPopover(panelService->User, g_EditorOwner);
    }

    if (panelService->Separator) panelService->Separator(panelService->User, g_EditorOwner);

    if (panelService->ViewportToolIconButton &&
        panelService->ViewportToolIconButton(
            panelService->User, g_EditorOwner, "##FB_Exit",
            "select", "SL", "Exit Foliage Paint Mode (Esc)", false)) {
        if (panelService->SetActiveMode) {
            panelService->SetActiveMode(panelService->User, g_EditorOwner, nullptr);
        }
    }
}

void DrawFoliageBottomBar(void*, const Kite::SDK::EditorPanelContextPOD* ctx) {
    if (!panelService || g_EditorOwner == 0ull || !ctx) return;
    auto* data = LookupFoliageVolume(ctx->ActiveSceneId, ctx->PrimaryTargetEntityUUID);
    if (!data) {
        if (panelService->TextColored) {
            panelService->TextColored(panelService->User, g_EditorOwner,
                                      Kite::SDK::EditorPanelTone::Muted,
                                      "Select or create a Foliage Volume entity to paint.");
        }
        return;
    }

    static constexpr const char* kBrushDisplayNames[6] = {
        "Paint", "Erase", "Density", "Re-Seed", "Species Filter", "Single Place"
    };
    const int modeIdx = std::clamp(static_cast<int>(g_EditorState.Brush.Mode), 0, 5);
    if (panelService->TextColored) {
        panelService->TextColored(panelService->User, g_EditorOwner,
                                  Kite::SDK::EditorPanelTone::Accent, kBrushDisplayNames[modeIdx]);
    }
    if (panelService->SameLine) panelService->SameLine(panelService->User, g_EditorOwner, 10.0f);

    if (panelService->CompactSliderFloat) {
        panelService->CompactSliderFloat(panelService->User, g_EditorOwner, "Radius",
                                         &g_EditorState.Brush.RadiusMeters, 0.5f, 64.0f, 100.0f, "%.1f m");
        if (panelService->SameLine) panelService->SameLine(panelService->User, g_EditorOwner, 10.0f);
        panelService->CompactSliderFloat(panelService->User, g_EditorOwner, "Density",
                                         &g_EditorState.Brush.Density, 0.05f, 5.0f, 85.0f, "%.2f");
        if (panelService->SameLine) panelService->SameLine(panelService->User, g_EditorOwner, 10.0f);
        panelService->CompactSliderFloat(panelService->User, g_EditorOwner, "Scale",
                                         &g_EditorState.Brush.ScaleMultiplier, 0.1f, 4.0f, 80.0f, "%.2f");
        if (panelService->SameLine) panelService->SameLine(panelService->User, g_EditorOwner, 10.0f);
        panelService->CompactSliderFloat(panelService->User, g_EditorOwner, "Spacing",
                                         &g_EditorState.Brush.MinSpacingMeters, 0.2f, 16.0f, 85.0f, "%.1f m");
    }

    if (panelService->SameLine) panelService->SameLine(panelService->User, g_EditorOwner, 14.0f);
    if (panelService->TextColored) {
        panelService->TextColored(panelService->User, g_EditorOwner,
                                  Kite::SDK::EditorPanelTone::Muted,
                                  "LMB: Paint | Shift: Erase | Alt: Orbit | Esc: Exit");
    }
}

void DrawInspector(void*, Kite::SDK::EntityRef entity, void* component) {
    auto* data = static_cast<KiteFoliage::NativeFoliageVolume*>(component);
    if (!data || !editor) return;
    if (editor->DragFloat) {
        editor->DragFloat(editor->User, "Cell Size (m)", &data->CellSizeMeters, 1.0f);
        editor->DragFloat(editor->User, "Stream In Radius", &data->StreamInRadius, 1.0f);
        editor->DragFloat(editor->User, "Trunk Collision Radius", &data->TrunkCollisionRadiusMeters, 0.5f);
    }
    if (editor->Text) {
        char buf[256]{};
        std::snprintf(buf, sizeof(buf), "Cells: %zu | LastUndoBytes: %zu | DataPath: %s",
                      data->Cells.size(),
                      g_EditorState.LastUndoEstimatedBytes,
                      data->DataPath.empty() ? "<unset>" : data->DataPath.c_str());
        editor->Text(editor->User, buf);
    }

    if (panelService && panelService->SetActiveMode && g_EditorOwner != 0ull) {
        if (editor->Button && editor->Button(editor->User, "Open Foliage Paint Mode")) {
            panelService->SetActiveMode(panelService->User, g_EditorOwner, kFoliagePanelId);
        }
        return;
    }

    if (editor->DragFloat) {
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

namespace {
struct FoliageIconAsset {
    const char* Name;
    const char* Path;
};
constexpr FoliageIconAsset kFoliageIconAssets[] = {
    {"kite.foliage/foliage", "Resources/Icons/foliage.svg"},
    {"kite.foliage/paint",   "Resources/Icons/paint.svg"},
    {"kite.foliage/erase",   "Resources/Icons/erase.svg"},
    {"kite.foliage/density", "Resources/Icons/density.svg"},
    {"kite.foliage/reseed",  "Resources/Icons/reseed.svg"},
    {"kite.foliage/filter",  "Resources/Icons/filter.svg"},
    {"kite.foliage/single",  "Resources/Icons/single.svg"},
};
} // namespace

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
        panelService = static_cast<const Kite::SDK::EditorPanelService*>(
            host->get_service(host->user_data, Kite::SDK::EditorPanelServiceId,
                              sizeof(Kite::SDK::EditorPanelService)));
        busService = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId,
                              sizeof(Kite::SDK::PluginBusService)));

        if (viewportTools && viewportTools->RegisterViewportTool) {
            Kite::SDK::ViewportToolCallbacksPOD tool{};
            tool.StructSize = sizeof(tool);
            tool.Version = Kite::SDK::Version;
            tool.ToolId = kFoliageToolId;
            tool.DisplayName = "Foliage Brush Tool";
            tool.IsActive = &FoliageToolIsActive;
            tool.WantsCapture = &FoliageToolWantsCapture;
            tool.OnViewportEvent = &FoliageToolOnViewportEvent;
            tool.OnDrawOverlay = &FoliageToolOnDrawOverlay;
            viewportTools->RegisterViewportTool(viewportTools->User, g_EditorOwner, &tool);
        }

        if (panelService && panelService->RegisterIconFile) {
            for (const auto& icon : kFoliageIconAssets) {
                (void)panelService->RegisterIconFile(panelService->User, g_EditorOwner, icon.Name, icon.Path);
            }
        }
        if (panelService && panelService->RegisterPanel) {
            Kite::SDK::EditorPanelDescPOD panel{};
            panel.StructSize = sizeof(panel);
            panel.Version = Kite::SDK::Version;
            panel.PanelId = kFoliagePanelId;
            panel.Title = "Foliage Paint";
            panel.ShortLabel = "Foliage";
            panel.IconName = "kite.foliage/foliage";
            panel.Tooltip = "Procedural & painted foliage scatter brush";
            panel.LinkedViewportToolId = kFoliageToolId;
            panel.TargetComponentTypeId = "kite.foliage/FoliageVolume";
            panel.Kind = Kite::SDK::EditorPanelKind::ViewportMode;
            panel.DefaultSlot = Kite::SDK::EditorPanelSlot::ViewportToolbar;
            panel.SortOrder = 20;
            panel.Draw = &DrawFoliageLeftToolbar;
            panel.OnActivated = &OnFoliageModeActivated;
            panel.OnDeactivated = &OnFoliageModeDeactivated;
            panel.DrawViewportBottomBar = &DrawFoliageBottomBar;
            (void)panelService->RegisterPanel(panelService->User, g_EditorOwner, &panel);
        }
        if (panelService && panelService->RegisterEntityTemplate) {
            Kite::SDK::EditorEntityTemplateDescPOD tmpl{};
            tmpl.StructSize = sizeof(tmpl);
            tmpl.Version = Kite::SDK::Version;
            tmpl.TemplateId = kFoliageTemplateId;
            tmpl.DisplayName = "Foliage Volume";
            tmpl.Category = nullptr;
            tmpl.IconName = "kite.foliage/foliage";
            tmpl.ComponentTypeId = "kite.foliage/FoliageVolume";
            tmpl.ActivatePanelId = kFoliagePanelId;
            tmpl.SortOrder = 20;
            (void)panelService->RegisterEntityTemplate(panelService->User, g_EditorOwner, &tmpl);
        }
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    if (panelService && panelService->UnregisterEntityTemplate && g_EditorOwner != 0ull) {
        panelService->UnregisterEntityTemplate(panelService->User, g_EditorOwner, kFoliageTemplateId);
    }
    if (panelService && panelService->UnregisterPanel && g_EditorOwner != 0ull) {
        panelService->UnregisterPanel(panelService->User, g_EditorOwner, kFoliagePanelId);
    }
    if (panelService && panelService->UnregisterIcon && g_EditorOwner != 0ull) {
        for (const auto& icon : kFoliageIconAssets) {
            panelService->UnregisterIcon(panelService->User, g_EditorOwner, icon.Name);
        }
    }
    if (viewportTools && viewportTools->UnregisterViewportTool && g_EditorOwner != 0ull) {
        viewportTools->UnregisterViewportTool(viewportTools->User, g_EditorOwner, kFoliageToolId);
    }
    g_EditorState = {};
    busService = nullptr;
    panelService = nullptr;
    viewportTools = nullptr;
    runtime = nullptr;
    editor = nullptr;
    g_EditorOwner = 0ull;
}
