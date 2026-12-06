#include <Kite/PluginSDK.hpp>
#include <KiteTerrainEditor/TerrainAutoSplat.hpp>
#include <KiteTerrainEditor/TerrainBrushes.hpp>
#include <KiteTerrainEditor/TerrainLayerPanel.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#if defined(_WIN32)
#define MODULE_IMPORT extern "C" __declspec(dllimport)
#else
#define MODULE_IMPORT extern "C"
#endif

MODULE_IMPORT float* kite_terrain_elevation(void*) noexcept;
MODULE_IMPORT float* kite_terrain_spacing(void*) noexcept;
MODULE_IMPORT bool kite_terrain_save_ktdc(void*, const char*) noexcept;
MODULE_IMPORT std::uint32_t kite_terrain_get_chunk_count(const void*) noexcept;
MODULE_IMPORT bool kite_terrain_get_dimensions(const void*, std::uint32_t*, std::uint32_t*, std::uint32_t*,
                                               std::uint32_t*, std::uint32_t*, float*, float*) noexcept;
MODULE_IMPORT void* kite_terrain_carve_spline(void*, std::uint64_t, float, std::int32_t, float) noexcept;
MODULE_IMPORT bool kite_terrain_carve_undo_apply(void*, void*, bool) noexcept;
MODULE_IMPORT void kite_terrain_carve_undo_destroy(void*) noexcept;
MODULE_IMPORT std::uint32_t kite_terrain_carve_undo_bytes(const void*) noexcept;
MODULE_IMPORT bool kite_terrain_run_erosion_async(void*, std::uint32_t, std::uint32_t, std::uint32_t, float) noexcept;
MODULE_IMPORT std::uint32_t kite_terrain_layer_create(void*, const char*, std::uint8_t, std::uint8_t, float) noexcept;
MODULE_IMPORT bool kite_terrain_layer_remove(void*, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_terrain_layer_set_props(void*, std::uint32_t, std::uint8_t, float, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_terrain_layer_move(void*, std::uint32_t, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_terrain_layer_recomposite_all(void*) noexcept;
MODULE_IMPORT void* kite_terrain_layer_stack_snapshot_capture(const void*) noexcept;
MODULE_IMPORT void kite_terrain_layer_stack_snapshot_destroy(void*) noexcept;

namespace {

const Kite::SDK::EditorServices* editor = nullptr;
const Kite::SDK::RuntimeServices* runtime = nullptr;
const Kite::SDK::EditorViewportToolService* viewportTools = nullptr;
const Kite::SDK::EditorPanelService* panelService = nullptr;
const Kite::SDK::AssetIOService* assetIO = nullptr;
const Kite::SDK::PluginBusService* busService = nullptr;
std::uint64_t g_EditorOwner = 0u;
constexpr const char* kTerrainPanelId = "kite.terrain/SculptMode";
constexpr const char* kTerrainTemplateId = "kite.terrain/TerrainTemplate";

struct TerrainEditorToolState {
    std::uint8_t SculptEnabled = 0u;
    std::uint8_t BrushModeIdx = 0u;
    KiteTerrainEditor::TerrainBrushSettings Brush{};
    KiteTerrainEditor::AlphaStampBuffer AlphaStamp{};
    bool HasAlphaStamp = false;

    std::uint64_t ActiveSceneId = 0u;
    std::uint64_t ActiveEntityId = 0u;
    bool StrokeActive = false;
    KiteTerrainEditor::TerrainStrokeDelta ActiveDelta{};

    bool HasHoverHit = false;
    std::array<float, 3> HoverWorldPos{0.0f, 0.0f, 0.0f};
    std::array<float, 3> HoverWorldNormal{0.0f, 1.0f, 0.0f};
    std::string KtdcSavePath = "terrain/edited_terrain.kiteterrain";
    char KtdcPathBuf[260]{"terrain/edited_terrain.kiteterrain"};
    char StampPathBuf[260]{};
} g_ToolState{};

struct TerrainStrokeUndoPayload {
    std::uint64_t SceneId = 0u;
    std::uint64_t EntityId = 0u;
    KiteTerrainEditor::TerrainStrokeDelta Delta{};
};

void PushDeltaUndo(std::uint64_t sceneId,
                   std::uint64_t entityId,
                   const char* label,
                   KiteTerrainEditor::TerrainStrokeDelta delta) {
    if (!viewportTools || !viewportTools->PushPluginUndoCommand || delta.IsEmpty() || g_EditorOwner == 0u) {
        return;
    }
    auto* payload = new TerrainStrokeUndoPayload{sceneId, entityId, std::move(delta)};
    Kite::SDK::PluginUndoCallbacksPOD cb{};
    cb.StructSize = sizeof(cb);
    cb.Version = Kite::SDK::Version;
    cb.Data = payload;
    cb.EstimatedBytes = payload->Delta.EstimatedBytes();
    cb.Undo = [](void* d) -> bool {
        auto* p = static_cast<TerrainStrokeUndoPayload*>(d);
        if (!p || !runtime || !runtime->GetComponent || g_EditorOwner == 0u) return false;
        void* comp = runtime->GetComponent(
            runtime->User, g_EditorOwner, {p->SceneId, p->EntityId}, "kite.terrain/Terrain");
        return comp && p->Delta.ApplyBefore(comp);
    };
    cb.Redo = [](void* d) -> bool {
        auto* p = static_cast<TerrainStrokeUndoPayload*>(d);
        if (!p || !runtime || !runtime->GetComponent || g_EditorOwner == 0u) return false;
        void* comp = runtime->GetComponent(
            runtime->User, g_EditorOwner, {p->SceneId, p->EntityId}, "kite.terrain/Terrain");
        return comp && p->Delta.ApplyAfter(comp);
    };
    cb.Destroy = [](void* d) {
        delete static_cast<TerrainStrokeUndoPayload*>(d);
    };
    if (viewportTools->PushPluginUndoCommand(viewportTools->User, g_EditorOwner, sceneId, label, &cb) !=
        Kite::SDK::EditorViewportToolStatus::Ok) {
        delete payload;
    }
}

void GetEntityTransform(std::uint64_t sceneId, std::uint64_t entityId, Kite::SDK::Transform& outXf) {
    outXf = {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}};
    if (runtime && runtime->GetTransform && g_EditorOwner != 0u) {
        (void)runtime->GetTransform(runtime->User, g_EditorOwner, {sceneId, entityId}, &outXf);
    }
}

void WorldToLocal(const Kite::SDK::Transform& t, const float world3[3], float local3[3]) {
    const float v[3]{world3[0] - t.Position[0], world3[1] - t.Position[1], world3[2] - t.Position[2]};
    const float qw = t.Rotation[0], qx = -t.Rotation[1], qy = -t.Rotation[2], qz = -t.Rotation[3];
    const float cross[3]{
        2.0f * (qy * v[2] - qz * v[1]),
        2.0f * (qz * v[0] - qx * v[2]),
        2.0f * (qx * v[1] - qy * v[0]),
    };
    const float unrot[3]{
        v[0] + qw * cross[0] + qy * cross[2] - qz * cross[1],
        v[1] + qw * cross[1] + qz * cross[0] - qx * cross[2],
        v[2] + qw * cross[2] + qx * cross[1] - qy * cross[0],
    };
    local3[0] = (std::abs(t.Scale[0]) > 1e-6f) ? (unrot[0] / t.Scale[0]) : unrot[0];
    local3[1] = (std::abs(t.Scale[1]) > 1e-6f) ? (unrot[1] / t.Scale[1]) : unrot[1];
    local3[2] = (std::abs(t.Scale[2]) > 1e-6f) ? (unrot[2] / t.Scale[2]) : unrot[2];
}

void* LookupTerrainComp(std::uint64_t sceneId, std::uint64_t entityId) {
    if (!runtime || !runtime->GetComponent || g_EditorOwner == 0u || sceneId == 0u || entityId == 0u) {
        return nullptr;
    }
    return runtime->GetComponent(runtime->User, g_EditorOwner, {sceneId, entityId}, "kite.terrain/Terrain");
}

bool ToolIsActive(void*, std::uint64_t sceneId, std::uint64_t selectedEntityUUID) {
    if (g_ToolState.SculptEnabled == 0u || sceneId == 0u || selectedEntityUUID == 0u) {
        return false;
    }
    return LookupTerrainComp(sceneId, selectedEntityUUID) != nullptr;
}

bool ToolWantsCapture(void*, std::uint64_t, const Kite::SDK::ViewportMouseStatePOD* mouse) {
    if (g_ToolState.SculptEnabled == 0u || !mouse) {
        return false;
    }
    return mouse->Hovered != 0u && mouse->AltHeld == 0u;
}

bool ToolOnViewportEvent(void*,
                         std::uint64_t sceneId,
                         std::uint64_t selectedEntityUUID,
                         const Kite::SDK::ViewportMouseStatePOD* mouse) {
    if (!mouse || !viewportTools || g_ToolState.SculptEnabled == 0u) return false;
    void* comp = LookupTerrainComp(sceneId, selectedEntityUUID);
    if (!comp) return false;

    if (mouse->LeftReleased != 0u && g_ToolState.StrokeActive) {
        if (KiteTerrainEditor::TerrainBrushEngine::EndStrokeCommit(comp, g_ToolState.ActiveDelta)) {
            PushDeltaUndo(sceneId, selectedEntityUUID, "Terrain Sculpt Stroke", std::move(g_ToolState.ActiveDelta));
        }
        g_ToolState.StrokeActive = false;
        g_ToolState.ActiveDelta = {};
        return true;
    }

    if (mouse->AltHeld != 0u) return false;

    Kite::SDK::ViewportRayHitPOD hit{};
    if (viewportTools->RaycastViewport &&
        viewportTools->RaycastViewport(
            viewportTools->User, g_EditorOwner, sceneId,
            mouse->RayOrigin, mouse->RayDirection, 5000.0f, &hit) ==
            Kite::SDK::EditorViewportToolStatus::Ok &&
        hit.Hit != 0u && hit.EntityUUID == selectedEntityUUID) {
        g_ToolState.HasHoverHit = true;
        std::memcpy(g_ToolState.HoverWorldPos.data(), hit.Position, sizeof(hit.Position));
        std::memcpy(g_ToolState.HoverWorldNormal.data(), hit.Normal, sizeof(hit.Normal));
    } else {
        g_ToolState.HasHoverHit = false;
        return false;
    }

    Kite::SDK::Transform xf{};
    GetEntityTransform(sceneId, selectedEntityUUID, xf);
    float localHit[3]{};
    WorldToLocal(xf, g_ToolState.HoverWorldPos.data(), localHit);

    const bool invert = (mouse->ShiftHeld != 0u);
    if (mouse->LeftPressed != 0u) {
        g_ToolState.ActiveSceneId = sceneId;
        g_ToolState.ActiveEntityId = selectedEntityUUID;
        g_ToolState.StrokeActive = true;
        g_ToolState.ActiveDelta = {};
        g_ToolState.ActiveDelta.SceneId = sceneId;
        g_ToolState.ActiveDelta.EntityId = selectedEntityUUID;
        if (g_ToolState.Brush.Mode == KiteTerrainEditor::TerrainBrushMode::Ramp && !g_ToolState.Brush.HasRampStart) {
            g_ToolState.Brush.HasRampStart = true;
            g_ToolState.Brush.RampStartLocal = {localHit[0], localHit[1], localHit[2]};
        }
        return KiteTerrainEditor::TerrainBrushEngine::ApplyDab(
            comp, g_ToolState.Brush, g_ToolState.HasAlphaStamp ? &g_ToolState.AlphaStamp : nullptr,
            localHit[0], localHit[2], 0.016f, invert, g_ToolState.ActiveDelta);
    }

    if (mouse->LeftDown != 0u && g_ToolState.StrokeActive) {
        return KiteTerrainEditor::TerrainBrushEngine::ApplyDab(
            comp, g_ToolState.Brush, g_ToolState.HasAlphaStamp ? &g_ToolState.AlphaStamp : nullptr,
            localHit[0], localHit[2], 0.016f, invert, g_ToolState.ActiveDelta);
    }
    return false;
}

void ToolOnDrawOverlay(void*,
                       std::uint64_t sceneId,
                       std::uint64_t selectedEntityUUID,
                       const Kite::SDK::ViewportMouseStatePOD*) {
    if (!viewportTools || !viewportTools->DrawBrushDecalRing || g_ToolState.SculptEnabled == 0u || !g_ToolState.HasHoverHit) {
        return;
    }
    if (!LookupTerrainComp(sceneId, selectedEntityUUID)) return;
    const float color[4]{0.2f, 0.9f, 0.4f, 0.9f};
    const float innerR = std::max(0.1f, g_ToolState.Brush.Radius * (1.0f - g_ToolState.Brush.Falloff));
    viewportTools->DrawBrushDecalRing(
        viewportTools->User, g_EditorOwner, sceneId,
        g_ToolState.HoverWorldPos.data(), g_ToolState.HoverWorldNormal.data(),
        innerR, g_ToolState.Brush.Radius, color);
}

void TriggerSplineCarve(std::uint64_t sceneId, std::uint64_t entityId, void* value) {
    if (!value) return;
    void* snap = kite_terrain_carve_spline(
        value, 0ull, 4.0f, g_ToolState.Brush.TargetLayerIndex, 0.0f);
    if (snap && viewportTools && viewportTools->PushPluginUndoCommand && g_EditorOwner != 0u) {
        struct SplineCarveUndoPayload {
            std::uint64_t SceneId = 0u;
            std::uint64_t EntityId = 0u;
            void* Snapshot = nullptr;
        };
        auto* payload = new SplineCarveUndoPayload{sceneId, entityId, snap};
        Kite::SDK::PluginUndoCallbacksPOD cb{};
        cb.StructSize = sizeof(cb);
        cb.Version = Kite::SDK::Version;
        cb.Data = payload;
        cb.EstimatedBytes = kite_terrain_carve_undo_bytes(snap);
        cb.Undo = [](void* d) -> bool {
            auto* p = static_cast<SplineCarveUndoPayload*>(d);
            void* comp = p ? LookupTerrainComp(p->SceneId, p->EntityId) : nullptr;
            return comp && kite_terrain_carve_undo_apply(comp, p->Snapshot, false);
        };
        cb.Redo = [](void* d) -> bool {
            auto* p = static_cast<SplineCarveUndoPayload*>(d);
            void* comp = p ? LookupTerrainComp(p->SceneId, p->EntityId) : nullptr;
            return comp && kite_terrain_carve_undo_apply(comp, p->Snapshot, true);
        };
        cb.Destroy = [](void* d) {
            auto* p = static_cast<SplineCarveUndoPayload*>(d);
            if (p) {
                kite_terrain_carve_undo_destroy(p->Snapshot);
                delete p;
            }
        };
        if (viewportTools->PushPluginUndoCommand(
                viewportTools->User, g_EditorOwner, sceneId, "Carve Spline", &cb) !=
            Kite::SDK::EditorViewportToolStatus::Ok) {
            kite_terrain_carve_undo_destroy(snap);
            delete payload;
        }
    } else if (snap) {
        kite_terrain_carve_undo_destroy(snap);
    }
}

void Draw(void*, Kite::SDK::EntityRef entity, void* value) {
    if (!editor || !value) return;
    std::uint32_t w = 0u, d = 0u, cSize = 0u, splatRes = 0u, layers = 0u;
    float spacing = 0.0f, elev = 0.0f;
    if (kite_terrain_get_dimensions(value, &w, &d, &cSize, &splatRes, &layers, &spacing, &elev)) {
        const std::uint32_t chunks = kite_terrain_get_chunk_count(value);
        const float spanX = (w > 1u ? static_cast<float>(w - 1u) * spacing : 0.0f);
        const float spanZ = (d > 1u ? static_cast<float>(d - 1u) * spacing : 0.0f);
        char summary[160]{};
        std::snprintf(summary, sizeof(summary),
                      "Terrain %ux%u (%.0fx%.0f m, %u chunks, %u layers)",
                      w, d, spanX, spanZ, chunks, layers);
        editor->Text(editor->User, summary);
    } else {
        editor->Text(editor->User, "Terrain authored heightfield component");
    }
    editor->DragFloat(editor->User, "Elevation", kite_terrain_elevation(value), 0.1f);
    editor->DragFloat(editor->User, "Grid spacing", kite_terrain_spacing(value), 0.05f);

    if (panelService && panelService->SetActiveMode && g_EditorOwner != 0ull) {
        if (editor->Button && editor->Button(editor->User, "Open Terrain Sculpting Mode")) {
            panelService->SetActiveMode(panelService->User, g_EditorOwner, kTerrainPanelId);
        }
        return;
    }

    if (viewportTools) {
        if (viewportTools->Checkbox) {
            viewportTools->Checkbox(viewportTools->User, g_EditorOwner, "Sculpt Tool Active", &g_ToolState.SculptEnabled);
        }
        if (viewportTools->Combo) {
            static const char* const kBrushNames[] = {
                "Raise / Lower", "Smooth", "Flatten", "Ramp", "Paint Layer", "Paint Holes", "Noise", "Alpha Stamp"
            };
            std::int32_t modeIdx = static_cast<std::int32_t>(g_ToolState.Brush.Mode);
            if (viewportTools->Combo(viewportTools->User, g_EditorOwner, "Brush Mode", &modeIdx, kBrushNames, 8u)) {
                g_ToolState.Brush.Mode = static_cast<KiteTerrainEditor::TerrainBrushMode>(std::clamp(modeIdx, 0, 7));
            }
        }
        if (viewportTools->SliderFloat) {
            viewportTools->SliderFloat(viewportTools->User, g_EditorOwner, "Brush Radius", &g_ToolState.Brush.Radius, 0.5f, 64.0f);
            viewportTools->SliderFloat(viewportTools->User, g_EditorOwner, "Brush Strength", &g_ToolState.Brush.Strength, 0.05f, 20.0f);
            viewportTools->SliderFloat(viewportTools->User, g_EditorOwner, "Brush Falloff", &g_ToolState.Brush.Falloff, 0.0f, 1.0f);
            viewportTools->SliderFloat(viewportTools->User, g_EditorOwner, "Flatten Height", &g_ToolState.Brush.FlattenHeight, -100.0f, 200.0f);
            viewportTools->SliderFloat(viewportTools->User, g_EditorOwner, "Noise Frequency", &g_ToolState.Brush.NoiseFrequency, 0.005f, 1.0f);
            viewportTools->SliderFloat(viewportTools->User, g_EditorOwner, "Stamp Rotation", &g_ToolState.Brush.StampRotationDeg, -180.0f, 180.0f);
        }
        if (viewportTools->AssetPicker &&
            viewportTools->AssetPicker(viewportTools->User, g_EditorOwner, "Alpha Stamp",
                                       g_ToolState.StampPathBuf, sizeof(g_ToolState.StampPathBuf), ".png;.r16;.raw")) {
            g_ToolState.HasAlphaStamp = KiteTerrainEditor::TerrainBrushEngine::LoadAlphaStamp(
                assetIO, g_EditorOwner, g_ToolState.StampPathBuf, g_ToolState.AlphaStamp);
        }
    }
    if (editor->Button && editor->Button(editor->User, "Auto-Splat (Height/Slope)")) {
        KiteTerrainEditor::TerrainStrokeDelta delta{};
        delta.SceneId = entity.Scene;
        delta.EntityId = entity.Entity;
        if (KiteTerrainEditor::TerrainAutoSplat::GenerateFromHeightAndSlope(value, delta)) {
            PushDeltaUndo(entity.Scene, entity.Entity, "Terrain Auto-Splat", std::move(delta));
        }
    }
    if (editor->Button && editor->Button(editor->User, "Carve Spline")) {
        TriggerSplineCarve(entity.Scene, entity.Entity, value);
    }
    if (editor->Button && editor->Button(editor->User, "Save KTDC Terrain")) {
        (void)kite_terrain_save_ktdc(value, g_ToolState.KtdcSavePath.c_str());
    }
    if (editor->Button && editor->Button(editor->User, "Run Hydraulic/Thermal Erosion")) {
        (void)kite_terrain_run_erosion_async(value, 1337u, 12000u, 12u, 38.0f);
    }
    (void)KiteTerrainEditor::TerrainLayerPanel::FlushPendingErosionUndo(runtime, viewportTools, g_EditorOwner, entity, value);
    KiteTerrainEditor::TerrainLayerPanel::Draw(editor, runtime, viewportTools, g_EditorOwner, entity, value);
}

void OnTerrainModeActivated(void*, const Kite::SDK::EditorPanelContextPOD*) {
    g_ToolState.SculptEnabled = 1u;
}

void OnTerrainModeDeactivated(void*, const Kite::SDK::EditorPanelContextPOD*) {
    if (g_ToolState.StrokeActive) {
        void* comp = LookupTerrainComp(g_ToolState.ActiveSceneId, g_ToolState.ActiveEntityId);
        if (comp && !g_ToolState.ActiveDelta.IsEmpty() &&
            KiteTerrainEditor::TerrainBrushEngine::EndStrokeCommit(comp, g_ToolState.ActiveDelta)) {
            PushDeltaUndo(g_ToolState.ActiveSceneId, g_ToolState.ActiveEntityId,
                          "Terrain Sculpt Stroke", std::move(g_ToolState.ActiveDelta));
        }
    }
    g_ToolState.StrokeActive = false;
    g_ToolState.ActiveDelta = {};
    g_ToolState.SculptEnabled = 0u;
    g_ToolState.HasHoverHit = false;
}

void DrawTerrainLeftToolbar(void*, const Kite::SDK::EditorPanelContextPOD* ctx) {
    if (!panelService || g_EditorOwner == 0ull || !ctx) return;

    const std::uint64_t sceneId = ctx->ActiveSceneId;
    const std::uint64_t targetUUID = ctx->PrimaryTargetEntityUUID;
    void* value = LookupTerrainComp(sceneId, targetUUID);
    if (!value) {
        if (panelService->ViewportToolIconButton &&
            panelService->ViewportToolIconButton(
                panelService->User, g_EditorOwner, "##TerrainCreate",
                "plus", "+", "Create Terrain Entity (256x256 m)", false) &&
            panelService->CreateEntityWithComponent && sceneId != 0ull) {
            std::uint64_t createdUUID = 0ull;
            panelService->CreateEntityWithComponent(
                panelService->User, g_EditorOwner, sceneId, "Terrain", "kite.terrain/Terrain", &createdUUID);
        }
        return;
    }

    struct BrushToolItem {
        const char* Id;
        const char* IconName;
        const char* ShortLabel;
        const char* Tooltip;
    };
    static constexpr BrushToolItem kTools[8] = {
        {"##TB_Raise",   "kite.terrain/raise",   "R+", "Raise / Lower (Hold Shift to invert)"},
        {"##TB_Smooth",  "kite.terrain/smooth",  "Sm", "Smooth terrain heightfield"},
        {"##TB_Flatten", "kite.terrain/flatten", "Fl", "Flatten terrain to target height"},
        {"##TB_Ramp",    "kite.terrain/ramp",    "Rm", "Ramp slope between stroke points"},
        {"##TB_Paint",   "kite.terrain/paint",   "Pt", "Paint surface splat layer"},
        {"##TB_Holes",   "kite.terrain/holes",   "Hl", "Paint or erase terrain holes"},
        {"##TB_Noise",   "kite.terrain/noise",   "Ns", "Sculpt procedural fractal noise"},
        {"##TB_Stamp",   "kite.terrain/stamp",   "St", "Stamp custom alpha height mask"},
    };

    for (std::int32_t i = 0; i < 8; ++i) {
        const bool active = (static_cast<std::int32_t>(g_ToolState.Brush.Mode) == i);
        if (panelService->ViewportToolIconButton &&
            panelService->ViewportToolIconButton(
                panelService->User, g_EditorOwner, kTools[i].Id,
                kTools[i].IconName, kTools[i].ShortLabel, kTools[i].Tooltip, active)) {
            g_ToolState.Brush.Mode = static_cast<KiteTerrainEditor::TerrainBrushMode>(i);
        }
    }

    if (panelService->Separator) panelService->Separator(panelService->User, g_EditorOwner);

    if (panelService->ViewportToolIconButton &&
        panelService->ViewportToolIconButton(
            panelService->User, g_EditorOwner, "##TB_Layers",
            "kite.terrain/layers", "Ly", "Terrain Sculpt & Blend Layers", false)) {
        if (panelService->OpenToolPopover) {
            panelService->OpenToolPopover(panelService->User, g_EditorOwner, "TerrainLayersPopover");
        }
    }
    if (panelService->BeginToolPopover &&
        panelService->BeginToolPopover(panelService->User, g_EditorOwner, "TerrainLayersPopover")) {
        if (panelService->TextColored) {
            panelService->TextColored(panelService->User, g_EditorOwner,
                                      Kite::SDK::EditorPanelTone::Accent, "Terrain Layers");
        }
        if (panelService->Separator) panelService->Separator(panelService->User, g_EditorOwner);
        (void)KiteTerrainEditor::TerrainLayerPanel::FlushPendingErosionUndo(
            runtime, viewportTools, g_EditorOwner, {sceneId, targetUUID}, value);
        KiteTerrainEditor::TerrainLayerPanel::DrawInPanel(
            panelService, runtime, viewportTools, g_EditorOwner, {sceneId, targetUUID}, value);
        if (panelService->EndToolPopover) panelService->EndToolPopover(panelService->User, g_EditorOwner);
    }

    if (panelService->ViewportToolIconButton &&
        panelService->ViewportToolIconButton(
            panelService->User, g_EditorOwner, "##TB_World",
            "globe", "Wd", "World Settings, Erosion & KTDC Export", false)) {
        if (panelService->OpenToolPopover) {
            panelService->OpenToolPopover(panelService->User, g_EditorOwner, "TerrainWorldPopover");
        }
    }
    if (panelService->BeginToolPopover &&
        panelService->BeginToolPopover(panelService->User, g_EditorOwner, "TerrainWorldPopover")) {
        if (panelService->TextColored) {
            panelService->TextColored(panelService->User, g_EditorOwner,
                                      Kite::SDK::EditorPanelTone::Accent, "World & Terrain Tools");
        }
        if (panelService->Separator) panelService->Separator(panelService->User, g_EditorOwner);

        if (panelService->FindEntitiesWithComponent && panelService->SelectEntity) {
            std::array<std::uint64_t, 16> uuids{};
            std::uint32_t total = 0u;
            if (panelService->FindEntitiesWithComponent(
                    panelService->User, g_EditorOwner, sceneId, "kite.terrain/Terrain",
                    uuids.data(), static_cast<std::uint32_t>(uuids.size()), &total) == Kite::SDK::EditorPanelStatus::Ok &&
                total > 1u) {
                const std::uint32_t count = std::min<std::uint32_t>(total, static_cast<std::uint32_t>(uuids.size()));
                std::int32_t currentIdx = 0;
                std::vector<std::string> labels(count);
                std::vector<const char*> ptrs(count);
                for (std::uint32_t i = 0u; i < count; ++i) {
                    char buf[64]{};
                    std::snprintf(buf, sizeof(buf), "Terrain #%llu", static_cast<unsigned long long>(uuids[i]));
                    labels[i] = buf;
                    ptrs[i] = labels[i].c_str();
                    if (uuids[i] == targetUUID) currentIdx = static_cast<std::int32_t>(i);
                }
                if (panelService->Combo &&
                    panelService->Combo(panelService->User, g_EditorOwner, "Target Terrain", &currentIdx, ptrs.data(), count) &&
                    currentIdx >= 0 && static_cast<std::uint32_t>(currentIdx) < count) {
                    panelService->SelectEntity(panelService->User, g_EditorOwner, sceneId,
                                               uuids[static_cast<std::uint32_t>(currentIdx)]);
                }
            }
        }

        if (panelService->DragFloat) {
            panelService->DragFloat(panelService->User, g_EditorOwner, "Elevation", kite_terrain_elevation(value), 0.1f);
            panelService->DragFloat(panelService->User, g_EditorOwner, "Grid Spacing", kite_terrain_spacing(value), 0.05f);
        }
        if (panelService->Separator) panelService->Separator(panelService->User, g_EditorOwner);
        if (panelService->Button && panelService->Button(panelService->User, g_EditorOwner, "Auto-Splat (Height/Slope)")) {
            KiteTerrainEditor::TerrainStrokeDelta delta{};
            delta.SceneId = sceneId;
            delta.EntityId = targetUUID;
            if (KiteTerrainEditor::TerrainAutoSplat::GenerateFromHeightAndSlope(value, delta)) {
                PushDeltaUndo(sceneId, targetUUID, "Terrain Auto-Splat", std::move(delta));
            }
        }
        if (panelService->Button && panelService->Button(panelService->User, g_EditorOwner, "Carve Spline")) {
            TriggerSplineCarve(sceneId, targetUUID, value);
        }
        if (panelService->Button && panelService->Button(panelService->User, g_EditorOwner, "Run Hydraulic/Thermal Erosion")) {
            (void)kite_terrain_run_erosion_async(value, 1337u, 12000u, 12u, 38.0f);
        }
        if (panelService->Separator) panelService->Separator(panelService->User, g_EditorOwner);
        if (panelService->InputText &&
            panelService->InputText(panelService->User, g_EditorOwner, "KTDC Save Path",
                                    g_ToolState.KtdcPathBuf, sizeof(g_ToolState.KtdcPathBuf))) {
            g_ToolState.KtdcSavePath = g_ToolState.KtdcPathBuf;
        }
        if (panelService->Button && panelService->Button(panelService->User, g_EditorOwner, "Save KTDC Terrain")) {
            (void)kite_terrain_save_ktdc(value, g_ToolState.KtdcSavePath.c_str());
        }
        if (panelService->EndToolPopover) panelService->EndToolPopover(panelService->User, g_EditorOwner);
    }

    if (panelService->Separator) panelService->Separator(panelService->User, g_EditorOwner);

    if (panelService->ViewportToolIconButton &&
        panelService->ViewportToolIconButton(
            panelService->User, g_EditorOwner, "##TB_Exit",
            "select", "SL", "Exit Terrain Sculpt Mode (Esc)", false)) {
        if (panelService->SetActiveMode) {
            panelService->SetActiveMode(panelService->User, g_EditorOwner, nullptr);
        }
    }
}

void DrawTerrainBottomBar(void*, const Kite::SDK::EditorPanelContextPOD* ctx) {
    if (!panelService || g_EditorOwner == 0ull || !ctx) return;
    void* value = LookupTerrainComp(ctx->ActiveSceneId, ctx->PrimaryTargetEntityUUID);
    if (!value) {
        if (panelService->TextColored) {
            panelService->TextColored(panelService->User, g_EditorOwner,
                                      Kite::SDK::EditorPanelTone::Muted,
                                      "Select or create a Terrain entity to sculpt.");
        }
        return;
    }

    static constexpr const char* kBrushDisplayNames[8] = {
        "Raise/Lower", "Smooth", "Flatten", "Ramp", "Paint Layer", "Paint Holes", "Noise", "Alpha Stamp"
    };
    const int modeIdx = std::clamp(static_cast<int>(g_ToolState.Brush.Mode), 0, 7);
    if (panelService->TextColored) {
        panelService->TextColored(panelService->User, g_EditorOwner,
                                  Kite::SDK::EditorPanelTone::Accent, kBrushDisplayNames[modeIdx]);
    }
    if (panelService->SameLine) panelService->SameLine(panelService->User, g_EditorOwner, 10.0f);

    if (panelService->CompactSliderFloat) {
        panelService->CompactSliderFloat(panelService->User, g_EditorOwner, "Size",
                                         &g_ToolState.Brush.Radius, 1.0f, 64.0f, 110.0f, "%.1f m");
        if (panelService->SameLine) panelService->SameLine(panelService->User, g_EditorOwner, 10.0f);
        panelService->CompactSliderFloat(panelService->User, g_EditorOwner, "Strength",
                                         &g_ToolState.Brush.Strength, 0.05f, 20.0f, 95.0f, "%.2f");
        if (panelService->SameLine) panelService->SameLine(panelService->User, g_EditorOwner, 10.0f);
        panelService->CompactSliderFloat(panelService->User, g_EditorOwner, "Falloff",
                                         &g_ToolState.Brush.Falloff, 0.0f, 1.0f, 80.0f, "%.2f");
    }

    switch (g_ToolState.Brush.Mode) {
    case KiteTerrainEditor::TerrainBrushMode::Flatten:
        if (panelService->SameLine) panelService->SameLine(panelService->User, g_EditorOwner, 10.0f);
        if (panelService->CompactSliderFloat) {
            panelService->CompactSliderFloat(panelService->User, g_EditorOwner, "Height",
                                             &g_ToolState.Brush.FlattenHeight, -100.0f, 200.0f, 90.0f, "%.1f m");
        }
        break;
    case KiteTerrainEditor::TerrainBrushMode::PaintLayer:
        if (panelService->SameLine) panelService->SameLine(panelService->User, g_EditorOwner, 10.0f);
        if (panelService->CompactSliderInt) {
            panelService->CompactSliderInt(panelService->User, g_EditorOwner, "Layer",
                                           &g_ToolState.Brush.TargetLayerIndex, 0, 7, 70.0f);
        }
        break;
    case KiteTerrainEditor::TerrainBrushMode::PaintHoles:
        if (panelService->SameLine) panelService->SameLine(panelService->User, g_EditorOwner, 10.0f);
        if (panelService->Checkbox) {
            panelService->Checkbox(panelService->User, g_EditorOwner, "Erase Holes", &g_ToolState.Brush.EraseHoles);
        }
        break;
    case KiteTerrainEditor::TerrainBrushMode::Noise:
        if (panelService->SameLine) panelService->SameLine(panelService->User, g_EditorOwner, 10.0f);
        if (panelService->CompactSliderFloat) {
            panelService->CompactSliderFloat(panelService->User, g_EditorOwner, "Freq",
                                             &g_ToolState.Brush.NoiseFrequency, 0.005f, 1.0f, 80.0f, "%.3f");
        }
        break;
    case KiteTerrainEditor::TerrainBrushMode::CustomAlphaStamp:
        if (panelService->SameLine) panelService->SameLine(panelService->User, g_EditorOwner, 10.0f);
        if (panelService->CompactSliderFloat) {
            panelService->CompactSliderFloat(panelService->User, g_EditorOwner, "Rot",
                                             &g_ToolState.Brush.StampRotationDeg, -180.0f, 180.0f, 75.0f, "%.0f deg");
        }
        if (panelService->SameLine) panelService->SameLine(panelService->User, g_EditorOwner, 8.0f);
        if (panelService->Button && panelService->Button(panelService->User, g_EditorOwner, "Stamp...")) {
            if (panelService->OpenToolPopover) {
                panelService->OpenToolPopover(panelService->User, g_EditorOwner, "TerrainStampPopover");
            }
        }
        if (panelService->BeginToolPopover &&
            panelService->BeginToolPopover(panelService->User, g_EditorOwner, "TerrainStampPopover")) {
            if (panelService->AssetDropPicker &&
                panelService->AssetDropPicker(panelService->User, g_EditorOwner, "Alpha Stamp",
                                              g_ToolState.StampPathBuf, sizeof(g_ToolState.StampPathBuf), ".png;.r16;.raw")) {
                g_ToolState.HasAlphaStamp = KiteTerrainEditor::TerrainBrushEngine::LoadAlphaStamp(
                    assetIO, g_EditorOwner, g_ToolState.StampPathBuf, g_ToolState.AlphaStamp);
            }
            if (panelService->EndToolPopover) panelService->EndToolPopover(panelService->User, g_EditorOwner);
        }
        break;
    default:
        break;
    }

    if (panelService->SameLine) panelService->SameLine(panelService->User, g_EditorOwner, 14.0f);
    if (panelService->TextColored) {
        panelService->TextColored(panelService->User, g_EditorOwner,
                                  Kite::SDK::EditorPanelTone::Muted,
                                  "LMB: Sculpt | Shift: Invert | Alt: Orbit | Esc: Exit");
    }
}

} // namespace

// Editor C-ABI hooks for automated M33-D1 viewport & stroke verification
KITE_PLUGIN_EXPORT void kite_terrain_editor_set_brush_mode(std::int32_t mode) noexcept {
    g_ToolState.SculptEnabled = 1u;
    g_ToolState.Brush.Mode = static_cast<KiteTerrainEditor::TerrainBrushMode>(std::clamp(mode, 0, 7));
}

KITE_PLUGIN_EXPORT void kite_terrain_editor_set_brush_params(float radius,
                                                             float strength,
                                                             float falloff,
                                                             float flattenHeight,
                                                             std::int32_t targetLayer,
                                                             float noiseFreq,
                                                             float stampRotDeg) noexcept {
    g_ToolState.Brush.Radius = std::max(0.25f, radius);
    g_ToolState.Brush.Strength = strength;
    g_ToolState.Brush.Falloff = std::clamp(falloff, 0.0f, 1.0f);
    g_ToolState.Brush.FlattenHeight = flattenHeight;
    g_ToolState.Brush.TargetLayerIndex = std::clamp(targetLayer, 0, 7);
    g_ToolState.Brush.NoiseFrequency = std::max(0.001f, noiseFreq);
    g_ToolState.Brush.StampRotationDeg = stampRotDeg;
}

KITE_PLUGIN_EXPORT bool kite_terrain_editor_apply_dab_local(std::uint64_t sceneId,
                                                            std::uint64_t entityId,
                                                            float localX,
                                                            float localZ,
                                                            float dt,
                                                            bool invert) noexcept {
    void* comp = LookupTerrainComp(sceneId, entityId);
    if (!comp) return false;
    if (!g_ToolState.StrokeActive || g_ToolState.ActiveSceneId != sceneId || g_ToolState.ActiveEntityId != entityId) {
        g_ToolState.ActiveSceneId = sceneId;
        g_ToolState.ActiveEntityId = entityId;
        g_ToolState.StrokeActive = true;
        g_ToolState.ActiveDelta = {};
        g_ToolState.ActiveDelta.SceneId = sceneId;
        g_ToolState.ActiveDelta.EntityId = entityId;
    }
    return KiteTerrainEditor::TerrainBrushEngine::ApplyDab(
        comp,
        g_ToolState.Brush,
        g_ToolState.HasAlphaStamp ? &g_ToolState.AlphaStamp : nullptr,
        localX,
        localZ,
        dt,
        invert,
        g_ToolState.ActiveDelta);
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_editor_end_stroke(std::uint64_t sceneId,
                                                                 std::uint64_t entityId) noexcept {
    void* comp = LookupTerrainComp(sceneId, entityId);
    if (!comp || !g_ToolState.StrokeActive || g_ToolState.ActiveDelta.IsEmpty()) {
        g_ToolState.StrokeActive = false;
        g_ToolState.ActiveDelta = {};
        return 0u;
    }
    if (!KiteTerrainEditor::TerrainBrushEngine::EndStrokeCommit(comp, g_ToolState.ActiveDelta)) {
        g_ToolState.StrokeActive = false;
        g_ToolState.ActiveDelta = {};
        return 0u;
    }
    const std::uint32_t bytes = g_ToolState.ActiveDelta.EstimatedBytes();
    PushDeltaUndo(sceneId, entityId, "Terrain Sculpt Stroke", std::move(g_ToolState.ActiveDelta));
    g_ToolState.StrokeActive = false;
    g_ToolState.ActiveDelta = {};
    return bytes;
}

KITE_PLUGIN_EXPORT bool kite_terrain_editor_load_alpha_stamp(const char* virtualPath) noexcept {
    g_ToolState.HasAlphaStamp = KiteTerrainEditor::TerrainBrushEngine::LoadAlphaStamp(
        assetIO, g_EditorOwner, virtualPath, g_ToolState.AlphaStamp);
    return g_ToolState.HasAlphaStamp;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_editor_run_autosplat(std::uint64_t sceneId,
                                                                    std::uint64_t entityId) noexcept {
    void* comp = LookupTerrainComp(sceneId, entityId);
    if (!comp) return 0u;
    KiteTerrainEditor::TerrainStrokeDelta delta{};
    delta.SceneId = sceneId;
    delta.EntityId = entityId;
    if (!KiteTerrainEditor::TerrainAutoSplat::GenerateFromHeightAndSlope(comp, delta)) {
        return 0u;
    }
    const std::uint32_t bytes = delta.EstimatedBytes();
    PushDeltaUndo(sceneId, entityId, "Terrain Auto-Splat", std::move(delta));
    return bytes;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_editor_carve_spline(std::uint64_t sceneId,
                                                                   std::uint64_t terrainEntityId,
                                                                   std::uint64_t splineEntityId,
                                                                   float embankmentWidth,
                                                                   std::int32_t roadLayerIndex,
                                                                   float heightOffset) noexcept {
    void* comp = LookupTerrainComp(sceneId, terrainEntityId);
    if (!comp) return 0u;
    void* snap = kite_terrain_carve_spline(comp, splineEntityId, embankmentWidth, roadLayerIndex, heightOffset);
    if (!snap) return 0u;
    const std::uint32_t bytes = kite_terrain_carve_undo_bytes(snap);
    if (viewportTools && viewportTools->PushPluginUndoCommand && g_EditorOwner != 0u) {
        struct CarveUndoPayload {
            std::uint64_t SceneId = 0u;
            std::uint64_t EntityId = 0u;
            void* Snapshot = nullptr;
        };
        auto* payload = new CarveUndoPayload{sceneId, terrainEntityId, snap};
        Kite::SDK::PluginUndoCallbacksPOD cb{};
        cb.StructSize = sizeof(cb);
        cb.Version = Kite::SDK::Version;
        cb.Data = payload;
        cb.EstimatedBytes = bytes;
        cb.Undo = [](void* d) -> bool {
            auto* p = static_cast<CarveUndoPayload*>(d);
            void* c = p ? LookupTerrainComp(p->SceneId, p->EntityId) : nullptr;
            return c && kite_terrain_carve_undo_apply(c, p->Snapshot, false);
        };
        cb.Redo = [](void* d) -> bool {
            auto* p = static_cast<CarveUndoPayload*>(d);
            void* c = p ? LookupTerrainComp(p->SceneId, p->EntityId) : nullptr;
            return c && kite_terrain_carve_undo_apply(c, p->Snapshot, true);
        };
        cb.Destroy = [](void* d) {
            auto* p = static_cast<CarveUndoPayload*>(d);
            if (p) {
                kite_terrain_carve_undo_destroy(p->Snapshot);
                delete p;
            }
        };
        if (viewportTools->PushPluginUndoCommand(
                viewportTools->User, g_EditorOwner, sceneId, "Carve Spline", &cb) !=
            Kite::SDK::EditorViewportToolStatus::Ok) {
            kite_terrain_carve_undo_destroy(snap);
            delete payload;
        }
    } else {
        kite_terrain_carve_undo_destroy(snap);
    }
    return bytes;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_editor_layer_create(std::uint64_t sceneId,
                                                                 std::uint64_t entityId,
                                                                 const char* name,
                                                                 std::uint8_t kind,
                                                                 std::uint8_t blendMode,
                                                                 float opacity) noexcept {
    void* comp = LookupTerrainComp(sceneId, entityId);
    if (!comp) return 0u;
    void* before = kite_terrain_layer_stack_snapshot_capture(comp);
    const std::uint32_t newId = kite_terrain_layer_create(comp, name, kind, blendMode, opacity);
    if (newId != 0u) {
        void* after = kite_terrain_layer_stack_snapshot_capture(comp);
        (void)KiteTerrainEditor::TerrainLayerPanel::PushSnapshotUndo(
            runtime, viewportTools, g_EditorOwner, {sceneId, entityId}, "Create Terrain Layer", before, after);
    } else if (before) {
        kite_terrain_layer_stack_snapshot_destroy(before);
    }
    return newId;
}

KITE_PLUGIN_EXPORT bool kite_terrain_editor_layer_remove(std::uint64_t sceneId,
                                                         std::uint64_t entityId,
                                                         std::uint32_t layerId) noexcept {
    void* comp = LookupTerrainComp(sceneId, entityId);
    if (!comp) return false;
    void* before = kite_terrain_layer_stack_snapshot_capture(comp);
    if (!kite_terrain_layer_remove(comp, layerId)) {
        if (before) kite_terrain_layer_stack_snapshot_destroy(before);
        return false;
    }
    (void)kite_terrain_layer_recomposite_all(comp);
    void* after = kite_terrain_layer_stack_snapshot_capture(comp);
    (void)KiteTerrainEditor::TerrainLayerPanel::PushSnapshotUndo(
        runtime, viewportTools, g_EditorOwner, {sceneId, entityId}, "Delete Terrain Layer", before, after);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_editor_layer_move(std::uint64_t sceneId,
                                                       std::uint64_t entityId,
                                                       std::uint32_t layerId,
                                                       std::uint32_t newIndex) noexcept {
    void* comp = LookupTerrainComp(sceneId, entityId);
    if (!comp) return false;
    void* before = kite_terrain_layer_stack_snapshot_capture(comp);
    if (!kite_terrain_layer_move(comp, layerId, newIndex)) {
        if (before) kite_terrain_layer_stack_snapshot_destroy(before);
        return false;
    }
    (void)kite_terrain_layer_recomposite_all(comp);
    void* after = kite_terrain_layer_stack_snapshot_capture(comp);
    (void)KiteTerrainEditor::TerrainLayerPanel::PushSnapshotUndo(
        runtime, viewportTools, g_EditorOwner, {sceneId, entityId}, "Reorder Terrain Layer", before, after);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_editor_layer_set_props(std::uint64_t sceneId,
                                                            std::uint64_t entityId,
                                                            std::uint32_t layerId,
                                                            std::uint8_t blendMode,
                                                            float opacity,
                                                            std::uint32_t flags) noexcept {
    void* comp = LookupTerrainComp(sceneId, entityId);
    if (!comp) return false;
    void* before = kite_terrain_layer_stack_snapshot_capture(comp);
    if (!kite_terrain_layer_set_props(comp, layerId, blendMode, opacity, flags)) {
        if (before) kite_terrain_layer_stack_snapshot_destroy(before);
        return false;
    }
    (void)kite_terrain_layer_recomposite_all(comp);
    void* after = kite_terrain_layer_stack_snapshot_capture(comp);
    (void)KiteTerrainEditor::TerrainLayerPanel::PushSnapshotUndo(
        runtime, viewportTools, g_EditorOwner, {sceneId, entityId}, "Edit Terrain Layer Props", before, after);
    return true;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_editor_flush_erosion_undo(std::uint64_t sceneId,
                                                                        std::uint64_t entityId) noexcept {
    void* comp = LookupTerrainComp(sceneId, entityId);
    return KiteTerrainEditor::TerrainLayerPanel::FlushPendingErosionUndo(
        runtime, viewportTools, g_EditorOwner, {sceneId, entityId}, comp);
}

namespace {
struct TerrainIconAsset {
    const char* Name;
    const char* Path;
};
constexpr TerrainIconAsset kTerrainIconAssets[] = {
    {"kite.terrain/terrain", "Resources/Icons/terrain.svg"},
    {"kite.terrain/raise",   "Resources/Icons/raise.svg"},
    {"kite.terrain/smooth",  "Resources/Icons/smooth.svg"},
    {"kite.terrain/flatten", "Resources/Icons/flatten.svg"},
    {"kite.terrain/ramp",    "Resources/Icons/ramp.svg"},
    {"kite.terrain/paint",   "Resources/Icons/paint.svg"},
    {"kite.terrain/holes",   "Resources/Icons/holes.svg"},
    {"kite.terrain/noise",   "Resources/Icons/noise.svg"},
    {"kite.terrain/stamp",   "Resources/Icons/stamp.svg"},
    {"kite.terrain/layers",  "Resources/Icons/layers.svg"},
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
        g_EditorOwner = host->owner_id;
        editor = static_cast<const Kite::SDK::EditorServices*>(
            host->get_service(host->user_data, Kite::SDK::EditorService, sizeof(Kite::SDK::EditorServices)));
        if (!editor || editor != KiteEditorHost_GetV1()) return false;
        if (!editor->RegisterInspector(editor->User, g_EditorOwner, "kite.terrain/Terrain", Draw, nullptr)) {
            return false;
        }

        runtime = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        viewportTools = static_cast<const Kite::SDK::EditorViewportToolService*>(
            host->get_service(host->user_data, Kite::SDK::EditorViewportToolServiceId, sizeof(Kite::SDK::EditorViewportToolService)));
        panelService = static_cast<const Kite::SDK::EditorPanelService*>(
            host->get_service(host->user_data, Kite::SDK::EditorPanelServiceId, sizeof(Kite::SDK::EditorPanelService)));
        assetIO = static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data, Kite::SDK::AssetIOServiceId, sizeof(Kite::SDK::AssetIOService)));
        busService = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId, sizeof(Kite::SDK::PluginBusService)));

        if (viewportTools && viewportTools->RegisterViewportTool) {
            Kite::SDK::ViewportToolCallbacksPOD tool{};
            tool.StructSize = sizeof(tool);
            tool.Version = Kite::SDK::Version;
            tool.ToolId = "kite.terrain/SculptTool";
            tool.DisplayName = "Terrain Sculpt Tool";
            tool.IsActive = &ToolIsActive;
            tool.WantsCapture = &ToolWantsCapture;
            tool.OnViewportEvent = &ToolOnViewportEvent;
            tool.OnDrawOverlay = &ToolOnDrawOverlay;
            viewportTools->RegisterViewportTool(viewportTools->User, g_EditorOwner, &tool);
        }

        if (panelService && panelService->RegisterIconFile) {
            for (const auto& icon : kTerrainIconAssets) {
                (void)panelService->RegisterIconFile(panelService->User, g_EditorOwner, icon.Name, icon.Path);
            }
        }

        if (panelService && panelService->RegisterPanel) {
            Kite::SDK::EditorPanelDescPOD panel{};
            panel.StructSize = sizeof(panel);
            panel.Version = Kite::SDK::Version;
            panel.PanelId = kTerrainPanelId;
            panel.Title = "Terrain Sculpt";
            panel.ShortLabel = "Terrain";
            panel.IconName = "kite.terrain/terrain";
            panel.Tooltip = "Terrain heightfield sculpting, non-destructive layers, and world erosion";
            panel.LinkedViewportToolId = "kite.terrain/SculptTool";
            panel.TargetComponentTypeId = "kite.terrain/Terrain";
            panel.Kind = Kite::SDK::EditorPanelKind::ViewportMode;
            panel.DefaultSlot = Kite::SDK::EditorPanelSlot::ViewportToolbar;
            panel.SortOrder = 10;
            panel.Draw = &DrawTerrainLeftToolbar;
            panel.OnActivated = &OnTerrainModeActivated;
            panel.OnDeactivated = &OnTerrainModeDeactivated;
            panel.DrawViewportBottomBar = &DrawTerrainBottomBar;
            (void)panelService->RegisterPanel(panelService->User, g_EditorOwner, &panel);
        }
        if (panelService && panelService->RegisterEntityTemplate) {
            Kite::SDK::EditorEntityTemplateDescPOD tmpl{};
            tmpl.StructSize = sizeof(tmpl);
            tmpl.Version = Kite::SDK::Version;
            tmpl.TemplateId = kTerrainTemplateId;
            tmpl.DisplayName = "Terrain";
            tmpl.Category = nullptr;
            tmpl.IconName = "kite.terrain/terrain";
            tmpl.ComponentTypeId = "kite.terrain/Terrain";
            tmpl.ActivatePanelId = kTerrainPanelId;
            tmpl.DefaultPosition[0] = -128.0f;
            tmpl.DefaultPosition[1] = 0.0f;
            tmpl.DefaultPosition[2] = -128.0f;
            tmpl.SortOrder = 10;
            (void)panelService->RegisterEntityTemplate(panelService->User, g_EditorOwner, &tmpl);
        }
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    if (panelService && panelService->UnregisterEntityTemplate && g_EditorOwner != 0u) {
        panelService->UnregisterEntityTemplate(panelService->User, g_EditorOwner, kTerrainTemplateId);
    }
    if (panelService && panelService->UnregisterPanel && g_EditorOwner != 0u) {
        panelService->UnregisterPanel(panelService->User, g_EditorOwner, kTerrainPanelId);
    }
    if (panelService && panelService->UnregisterIcon && g_EditorOwner != 0u) {
        for (const auto& icon : kTerrainIconAssets) {
            panelService->UnregisterIcon(panelService->User, g_EditorOwner, icon.Name);
        }
    }
    if (viewportTools && viewportTools->UnregisterViewportTool && g_EditorOwner != 0u) {
        viewportTools->UnregisterViewportTool(viewportTools->User, g_EditorOwner, "kite.terrain/SculptTool");
    }
    g_ToolState = {};
    busService = nullptr;
    assetIO = nullptr;
    panelService = nullptr;
    viewportTools = nullptr;
    runtime = nullptr;
    editor = nullptr;
    g_EditorOwner = 0u;
}
