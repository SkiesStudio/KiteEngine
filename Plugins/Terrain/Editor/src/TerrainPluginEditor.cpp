#include "TerrainEditorInternal.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace KiteTerrainEditor::detail {

TerrainEditorState& EdState() noexcept {
    static TerrainEditorState s_State;
    return s_State;
}

void* LookupTerrainComp(std::uint64_t sceneId, std::uint64_t entityId) noexcept {
    const auto& st = EdState();
    if (!st.Runtime || !st.Runtime->GetComponent || st.Owner == 0u || sceneId == 0u || entityId == 0u) {
        return nullptr;
    }
    return st.Runtime->GetComponent(st.Runtime->User, st.Owner, {sceneId, entityId}, "kite.terrain/Terrain");
}

void GetEntityTransform(std::uint64_t sceneId, std::uint64_t entityId, Kite::SDK::Transform& outXf) noexcept {
    const auto& st = EdState();
    outXf = {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}};
    if (st.Runtime && st.Runtime->GetTransform && st.Owner != 0u) {
        (void)st.Runtime->GetTransform(st.Runtime->User, st.Owner, {sceneId, entityId}, &outXf);
    }
}

void WorldToLocal(const Kite::SDK::Transform& t, const float world3[3], float local3[3]) noexcept {
    const float v[3]{world3[0] - t.Position[0], world3[1] - t.Position[1], world3[2] - t.Position[2]};
    const float qw = t.Rotation[0], qx = -t.Rotation[1], qy = -t.Rotation[2], qz = -t.Rotation[3];
    const float cross[3]{
        2.0f * (qy * v[2] - qz * v[1]),
        2.0f * (qz * v[0] - qx * v[2]),
        2.0f * (qx * v[1] - qy * v[0])
    };
    const float unrot[3]{
        v[0] + qw * cross[0] + qy * cross[2] - qz * cross[1],
        v[1] + qw * cross[1] + qz * cross[0] - qx * cross[2],
        v[2] + qw * cross[2] + qx * cross[1] - qy * cross[0]
    };
    local3[0] = (std::abs(t.Scale[0]) > 1e-6f) ? (unrot[0] / t.Scale[0]) : unrot[0];
    local3[1] = (std::abs(t.Scale[1]) > 1e-6f) ? (unrot[1] / t.Scale[1]) : unrot[1];
    local3[2] = (std::abs(t.Scale[2]) > 1e-6f) ? (unrot[2] / t.Scale[2]) : unrot[2];
}

void LocalToWorld(const Kite::SDK::Transform& t, const float local3[3], float world3[3]) noexcept {
    const float v[3]{local3[0] * t.Scale[0], local3[1] * t.Scale[1], local3[2] * t.Scale[2]};
    const auto* q = t.Rotation;
    const float cross[3]{
        2.0f * (q[2] * v[2] - q[3] * v[1]),
        2.0f * (q[3] * v[0] - q[1] * v[2]),
        2.0f * (q[1] * v[1] - q[2] * v[0])
    };
    world3[0] = t.Position[0] + v[0] + q[0] * cross[0] + q[2] * cross[2] - q[3] * cross[1];
    world3[1] = t.Position[1] + v[1] + q[0] * cross[1] + q[3] * cross[0] - q[1] * cross[2];
    world3[2] = t.Position[2] + v[2] + q[0] * cross[2] + q[1] * cross[1] - q[2] * cross[0];
}

void RotateLocalToWorldDir(const Kite::SDK::Transform& t, const float local3[3], float world3[3]) noexcept {
    const float v[3]{
        local3[0] / (std::abs(t.Scale[0]) > 1e-6f ? t.Scale[0] : 1.0f),
        local3[1] / (std::abs(t.Scale[1]) > 1e-6f ? t.Scale[1] : 1.0f),
        local3[2] / (std::abs(t.Scale[2]) > 1e-6f ? t.Scale[2] : 1.0f)
    };
    const auto* q = t.Rotation;
    const float cross[3]{
        2.0f * (q[2] * v[2] - q[3] * v[1]),
        2.0f * (q[3] * v[0] - q[1] * v[2]),
        2.0f * (q[1] * v[1] - q[2] * v[0])
    };
    world3[0] = v[0] + q[0] * cross[0] + q[2] * cross[2] - q[3] * cross[1];
    world3[1] = v[1] + q[0] * cross[1] + q[3] * cross[0] - q[1] * cross[2];
    world3[2] = v[2] + q[0] * cross[2] + q[1] * cross[1] - q[2] * cross[0];
}

void WorldToLocalDir(const Kite::SDK::Transform& t, const float world3[3], float local3[3]) noexcept {
    const float qw = t.Rotation[0], qx = -t.Rotation[1], qy = -t.Rotation[2], qz = -t.Rotation[3];
    const float cross[3]{
        2.0f * (qy * world3[2] - qz * world3[1]),
        2.0f * (qz * world3[0] - qx * world3[2]),
        2.0f * (qx * world3[1] - qy * world3[0])
    };
    const float unrot[3]{
        world3[0] + qw * cross[0] + qy * cross[2] - qz * cross[1],
        world3[1] + qw * cross[1] + qz * cross[0] - qx * cross[2],
        world3[2] + qw * cross[2] + qx * cross[1] - qy * cross[0]
    };
    local3[0] = (std::abs(t.Scale[0]) > 1e-6f) ? (unrot[0] / t.Scale[0]) : unrot[0];
    local3[1] = (std::abs(t.Scale[1]) > 1e-6f) ? (unrot[1] / t.Scale[1]) : unrot[1];
    local3[2] = (std::abs(t.Scale[2]) > 1e-6f) ? (unrot[2] / t.Scale[2]) : unrot[2];
}

void PushDeltaUndo(std::uint64_t sceneId,
                   std::uint64_t entityId,
                   const char* label,
                   KiteTerrainEditor::TerrainStrokeDelta delta) {
    const auto& st = EdState();
    if (!st.ViewportTools || !st.ViewportTools->PushPluginUndoCommand || delta.IsEmpty() || st.Owner == 0u) return;
    struct TerrainStrokeUndoPayload {
        std::uint64_t SceneId = 0u;
        std::uint64_t EntityId = 0u;
        KiteTerrainEditor::TerrainStrokeDelta Delta{};
    };
    auto* payload = new TerrainStrokeUndoPayload{sceneId, entityId, std::move(delta)};
    Kite::SDK::PluginUndoCallbacksPOD cb{};
    cb.StructSize = sizeof(cb);
    cb.Version = Kite::SDK::Version;
    cb.Data = payload;
    cb.EstimatedBytes = payload->Delta.EstimatedBytes();
    cb.Undo = [](void* d) -> bool {
        auto* p = static_cast<TerrainStrokeUndoPayload*>(d);
        void* comp = p ? LookupTerrainComp(p->SceneId, p->EntityId) : nullptr;
        return comp && p->Delta.ApplyBefore(comp);
    };
    cb.Redo = [](void* d) -> bool {
        auto* p = static_cast<TerrainStrokeUndoPayload*>(d);
        void* comp = p ? LookupTerrainComp(p->SceneId, p->EntityId) : nullptr;
        return comp && p->Delta.ApplyAfter(comp);
    };
    cb.Destroy = [](void* d) { delete static_cast<TerrainStrokeUndoPayload*>(d); };
    if (st.ViewportTools->PushPluginUndoCommand(st.ViewportTools->User, st.Owner, sceneId, label, &cb) !=
        Kite::SDK::EditorViewportToolStatus::Ok) {
        delete payload;
    }
}

void PushFloatPropertyUndo(std::uint64_t sceneId,
                           std::uint64_t entityId,
                           bool isSpacing,
                           float oldVal,
                           float newVal) {
    const auto& st = EdState();
    if (!st.ViewportTools || !st.ViewportTools->PushPluginUndoCommand || st.Owner == 0u) return;
    struct FloatPropPayload {
        std::uint64_t SceneId = 0u;
        std::uint64_t EntityId = 0u;
        bool IsSpacing = false;
        float OldVal = 0.0f;
        float NewVal = 0.0f;
    };
    auto* payload = new FloatPropPayload{sceneId, entityId, isSpacing, oldVal, newVal};
    Kite::SDK::PluginUndoCallbacksPOD cb{};
    cb.StructSize = sizeof(cb);
    cb.Version = Kite::SDK::Version;
    cb.Data = payload;
    cb.EstimatedBytes = sizeof(FloatPropPayload);
    cb.Undo = [](void* d) -> bool {
        auto* p = static_cast<FloatPropPayload*>(d);
        void* c = p ? LookupTerrainComp(p->SceneId, p->EntityId) : nullptr;
        return c && (p->IsSpacing ? kite_terrain_set_spacing(c, p->OldVal) : kite_terrain_set_elevation(c, p->OldVal));
    };
    cb.Redo = [](void* d) -> bool {
        auto* p = static_cast<FloatPropPayload*>(d);
        void* c = p ? LookupTerrainComp(p->SceneId, p->EntityId) : nullptr;
        return c && (p->IsSpacing ? kite_terrain_set_spacing(c, p->NewVal) : kite_terrain_set_elevation(c, p->NewVal));
    };
    cb.Destroy = [](void* d) { delete static_cast<FloatPropPayload*>(d); };
    const char* label = isSpacing ? "Terrain Grid Spacing" : "Terrain Elevation";
    if (st.ViewportTools->PushPluginUndoCommand(st.ViewportTools->User, st.Owner, sceneId, label, &cb) !=
        Kite::SDK::EditorViewportToolStatus::Ok) {
        delete payload;
    }
}

} // namespace KiteTerrainEditor::detail

namespace {

using namespace KiteTerrainEditor::detail;

constexpr const char* kTerrainPanelId = "kite.terrain/SculptMode";
constexpr const char* kTerrainTemplateId = "kite.terrain/TerrainTemplate";

constexpr const char* kTerraceSvg =
    "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24' fill='none' stroke='#d4e8d4' stroke-width='2'>"
    "<path d='M3 18h6v-4h6v-4h6'/></svg>";
constexpr const char* kErosionSvg =
    "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24' fill='none' stroke='#8ed6ff' stroke-width='2'>"
    "<path d='M12 3c-3 5-5 8-5 11a5 5 0 0 0 10 0c0-3-2-6-5-11z'/></svg>";
constexpr const char* kCraterSvg =
    "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24' fill='none' stroke='#ff9e5e' stroke-width='2'>"
    "<circle cx='12' cy='12' r='7'/><path d='M12 2v3M12 19v3M2 12h3M19 12h3'/></svg>";
constexpr const char* kTrackSvg =
    "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24' fill='none' stroke='#d2b48c' stroke-width='2'>"
    "<path d='M7 4v16M17 4v16M5 8h4M15 8h4M5 14h4M15 14h4'/></svg>";

void Draw(void*, Kite::SDK::EntityRef entity, void* value) {
    auto& st = EdState();
    if (!st.Editor || !value) return;

    std::uint32_t w = 0u, d = 0u, cSize = 0u, splatRes = 0u, layers = 0u;
    float spacing = 0.0f, elev = 0.0f;
    if (kite_terrain_get_dimensions(value, &w, &d, &cSize, &splatRes, &layers, &spacing, &elev)) {
        const std::uint32_t chunks = kite_terrain_get_chunk_count(value);
        const float spanX = (w > 1u ? static_cast<float>(w - 1u) * spacing : 0.0f);
        const float spanZ = (d > 1u ? static_cast<float>(d - 1u) * spacing : 0.0f);
        char summary[160]{};
        std::snprintf(summary, sizeof(summary), "Terrain %ux%u (%.0fx%.0f m, %u chunks, %u layers)",
                      w, d, spanX, spanZ, chunks, layers);
        st.Editor->Text(st.Editor->User, summary);
    } else {
        st.Editor->Text(st.Editor->User, "Terrain authored heightfield component");
    }

    float curElev = kite_terrain_elevation(value) ? *kite_terrain_elevation(value) : 0.0f;
    const float prevElev = curElev;
    if (st.Editor->DragFloat(st.Editor->User, "Elevation", &curElev, 0.1f) && std::abs(curElev - prevElev) > 1e-5f) {
        (void)kite_terrain_set_elevation(value, curElev);
        PushFloatPropertyUndo(entity.Scene, entity.Entity, false, prevElev, curElev);
    }
    float curSpacing = kite_terrain_spacing(value) ? *kite_terrain_spacing(value) : 1.0f;
    const float prevSpacing = curSpacing;
    if (st.Editor->DragFloat(st.Editor->User, "Grid spacing", &curSpacing, 0.05f) && std::abs(curSpacing - prevSpacing) > 1e-5f) {
        (void)kite_terrain_set_spacing(value, curSpacing);
        PushFloatPropertyUndo(entity.Scene, entity.Entity, true, prevSpacing, curSpacing);
    }

    if (st.PanelService && st.PanelService->SetActiveMode && st.Owner != 0ull) {
        if (st.Editor->Button && st.Editor->Button(st.Editor->User, "Open Terrain Sculpting Mode")) {
            st.PanelService->SetActiveMode(st.PanelService->User, st.Owner, kTerrainPanelId);
        }
        return;
    }

    if (st.ViewportTools) {
        if (st.ViewportTools->Checkbox) {
            st.ViewportTools->Checkbox(st.ViewportTools->User, st.Owner, "Sculpt Tool Active", &st.SculptEnabled);
        }
        if (st.ViewportTools->Combo) {
            static const char* const kBrushNames[12] = {
                "Raise / Lower", "Smooth", "Flatten", "Ramp", "Paint Layer",
                "Paint Holes", "Noise", "Alpha Stamp", "Terrace", "Erosion",
                "Deform Crater", "Wheel Track"
            };
            std::int32_t modeIdx = static_cast<std::int32_t>(st.Brush.Mode);
            if (st.ViewportTools->Combo(st.ViewportTools->User, st.Owner, "Brush Mode", &modeIdx, kBrushNames, 12u)) {
                st.Brush.Mode = static_cast<KiteTerrainEditor::TerrainBrushMode>(std::clamp(modeIdx, 0, 11));
            }
        }
        if (st.ViewportTools->SliderFloat) {
            st.ViewportTools->SliderFloat(st.ViewportTools->User, st.Owner, "Brush Radius", &st.Brush.Radius, 0.5f, 128.0f);
            st.ViewportTools->SliderFloat(st.ViewportTools->User, st.Owner, "Brush Strength", &st.Brush.Strength, 0.05f, 20.0f);
            st.ViewportTools->SliderFloat(st.ViewportTools->User, st.Owner, "Brush Falloff", &st.Brush.Falloff, 0.0f, 1.0f);
            st.ViewportTools->SliderFloat(st.ViewportTools->User, st.Owner, "Flatten Height", &st.Brush.FlattenHeight, -100.0f, 200.0f);
        }
    }
    if (st.Editor->Button && st.Editor->Button(st.Editor->User, "Auto-Splat (Height/Slope)")) {
        KiteTerrainEditor::TerrainStrokeDelta delta{};
        delta.SceneId = entity.Scene; delta.EntityId = entity.Entity;
        if (KiteTerrainEditor::TerrainAutoSplat::GenerateFromHeightAndSlope(value, delta)) {
            PushDeltaUndo(entity.Scene, entity.Entity, "Terrain Auto-Splat", std::move(delta));
        }
    }
    (void)KiteTerrainEditor::TerrainLayerPanel::FlushPendingErosionUndo(st.Runtime, st.ViewportTools, st.Owner, entity, value);
    KiteTerrainEditor::TerrainLayerPanel::Draw(st.Editor, st.Runtime, st.ViewportTools, st.Owner, entity, value);
}

void OnTerrainModeActivated(void*, const Kite::SDK::EditorPanelContextPOD*) {
    EdState().SculptEnabled = 1u;
}

void OnTerrainModeDeactivated(void*, const Kite::SDK::EditorPanelContextPOD*) {
    auto& st = EdState();
    if (st.StrokeActive) {
        void* comp = LookupTerrainComp(st.ActiveSceneId, st.ActiveEntityId);
        if (comp && !st.ActiveDelta.IsEmpty() &&
            KiteTerrainEditor::TerrainBrushEngine::EndStrokeCommit(comp, st.ActiveDelta)) {
            PushDeltaUndo(st.ActiveSceneId, st.ActiveEntityId, "Terrain Sculpt Stroke", std::move(st.ActiveDelta));
        }
    }
    st.StrokeActive = false;
    st.ActiveDelta = {};
    st.HasLastStrokeLocalXZ = false;
    st.HasLastStrokeTime = false;
    st.Brush.HasRampStart = false;
    st.Brush.HasRampEnd = false;
    st.SculptEnabled = 0u;
    st.HasHoverHit = false;
}

void DrawTerrainLeftToolbar(void*, const Kite::SDK::EditorPanelContextPOD* ctx) {
    auto& st = EdState();
    const auto* panels = st.PanelService;
    if (!panels || st.Owner == 0ull || !ctx) return;

    const std::uint64_t sceneId = ctx->ActiveSceneId;
    const std::uint64_t targetUUID = ctx->PrimaryTargetEntityUUID;
    void* value = LookupTerrainComp(sceneId, targetUUID);
    if (!value) {
        if (panels->ViewportToolIconButton &&
            panels->ViewportToolIconButton(panels->User, st.Owner, "##TerrainCreate",
                                           "plus", "+", "Create Terrain Entity (256x256 m)", false) &&
            panels->CreateEntityWithComponent && sceneId != 0ull) {
            std::uint64_t createdUUID = 0ull;
            panels->CreateEntityWithComponent(
                panels->User, st.Owner, sceneId, "Terrain", "kite.terrain/Terrain", &createdUUID);
        }
        return;
    }

    struct BrushToolItem { const char* Id; const char* IconName; const char* ShortLabel; const char* Tooltip; };
    static constexpr BrushToolItem kTools[12] = {
        {"##TB_Raise",   "kite.terrain/raise",   "R+", "Raise / Lower (Shift: Invert)"},
        {"##TB_Smooth",  "kite.terrain/smooth",  "Sm", "Smooth heightfield"},
        {"##TB_Flatten", "kite.terrain/flatten", "Fl", "Flatten to height (Ctrl+Click: Pick)"},
        {"##TB_Ramp",    "kite.terrain/ramp",    "Rm", "Ramp slope between two points"},
        {"##TB_Paint",   "kite.terrain/paint",   "Pt", "Paint surface splat layer"},
        {"##TB_Holes",   "kite.terrain/holes",   "Hl", "Paint or erase terrain holes"},
        {"##TB_Noise",   "kite.terrain/noise",   "Ns", "Sculpt procedural fractal noise"},
        {"##TB_Stamp",   "kite.terrain/stamp",   "St", "Stamp custom alpha height mask"},
        {"##TB_Terrace", "kite.terrain/terrace", "Tr", "Terrace step plateaus"},
        {"##TB_Erosion", "kite.terrain/erosion", "Er", "Thermal / hydraulic brush erosion"},
        {"##TB_Crater",  "kite.terrain/crater",  "Cr", "Real-time Explosion Crater test stamp (M49)"},
        {"##TB_Track",   "kite.terrain/track",   "Tk", "Real-time Wheel Track test stamp (M49)"},
    };
    for (std::int32_t i = 0; i < 12; ++i) {
        const bool active = (static_cast<std::int32_t>(st.Brush.Mode) == i);
        if (panels->ViewportToolIconButton &&
            panels->ViewportToolIconButton(panels->User, st.Owner, kTools[i].Id,
                                           kTools[i].IconName, kTools[i].ShortLabel, kTools[i].Tooltip, active)) {
            st.Brush.Mode = static_cast<KiteTerrainEditor::TerrainBrushMode>(i);
        }
    }

    if (panels->Separator) panels->Separator(panels->User, st.Owner);

    auto popoverBtn = [&](const char* btnId, const char* icon, const char* sl, const char* tip, const char* popId) {
        if (panels->ViewportToolIconButton &&
            panels->ViewportToolIconButton(panels->User, st.Owner, btnId, icon, sl, tip, false) &&
            panels->OpenToolPopover) {
            panels->OpenToolPopover(panels->User, st.Owner, popId);
        }
    };

    popoverBtn("##TB_Layers", "kite.terrain/layers", "Ly", "Terrain Sculpt & Blend Layers", "TerrainLayersPopover");
    if (panels->BeginToolPopover && panels->BeginToolPopover(panels->User, st.Owner, "TerrainLayersPopover")) {
        if (panels->TextColored) panels->TextColored(panels->User, st.Owner, Kite::SDK::EditorPanelTone::Accent, "Terrain Layers");
        if (panels->Separator) panels->Separator(panels->User, st.Owner);
        (void)KiteTerrainEditor::TerrainLayerPanel::FlushPendingErosionUndo(
            st.Runtime, st.ViewportTools, st.Owner, {sceneId, targetUUID}, value);
        KiteTerrainEditor::TerrainLayerPanel::DrawInPanel(
            panels, st.Runtime, st.ViewportTools, st.Owner, {sceneId, targetUUID}, value);
        if (panels->EndToolPopover) panels->EndToolPopover(panels->User, st.Owner);
    }

    popoverBtn("##TB_Materials", "kite.terrain/paint", "Mt", "8-Layer PBR Materials & Auto-Splat", "TerrainMaterialsPopover");
    if (panels->BeginToolPopover && panels->BeginToolPopover(panels->User, st.Owner, "TerrainMaterialsPopover")) {
        DrawTerrainMaterialEditorPopover(panels, st.Owner, sceneId, targetUUID, value);
        if (panels->EndToolPopover) panels->EndToolPopover(panels->User, st.Owner);
    }

    popoverBtn("##TB_SplineCarve", "kite.terrain/ramp", "Sp", "Spline & River Carve 2.0", "TerrainSplineCarvePopover");
    if (panels->BeginToolPopover && panels->BeginToolPopover(panels->User, st.Owner, "TerrainSplineCarvePopover")) {
        DrawTerrainSplineCarvePopover(panels, st.Owner, sceneId, targetUUID, value);
        if (panels->EndToolPopover) panels->EndToolPopover(panels->User, st.Owner);
    }

    popoverBtn("##TB_Wizard", "plus", "Wz", "Terrain Creation & Infinite Grid Wizard", "TerrainWizardPopover");
    if (panels->BeginToolPopover && panels->BeginToolPopover(panels->User, st.Owner, "TerrainWizardPopover")) {
        DrawTerrainCreationWizardPopover(panels, st.Owner, sceneId, value);
        if (panels->EndToolPopover) panels->EndToolPopover(panels->User, st.Owner);
    }

    popoverBtn("##TB_World", "globe", "Wd", "World, I/O, Erosion & Overlays", "TerrainWorldPopover");
    if (panels->BeginToolPopover && panels->BeginToolPopover(panels->User, st.Owner, "TerrainWorldPopover")) {
        if (panels->TextColored) panels->TextColored(panels->User, st.Owner, Kite::SDK::EditorPanelTone::Accent, "World, I/O & Overlays");
        if (panels->Separator) panels->Separator(panels->User, st.Owner);

        if (panels->DragFloat) {
            float curElev = kite_terrain_elevation(value) ? *kite_terrain_elevation(value) : 0.0f;
            const float prevE = curElev;
            if (panels->DragFloat(panels->User, st.Owner, "Elevation", &curElev, 0.1f) && std::abs(curElev - prevE) > 1e-5f) {
                (void)kite_terrain_set_elevation(value, curElev);
                PushFloatPropertyUndo(sceneId, targetUUID, false, prevE, curElev);
            }
            float curSp = kite_terrain_spacing(value) ? *kite_terrain_spacing(value) : 1.0f;
            const float prevS = curSp;
            if (panels->DragFloat(panels->User, st.Owner, "Grid Spacing", &curSp, 0.05f) && std::abs(curSp - prevS) > 1e-5f) {
                (void)kite_terrain_set_spacing(value, curSp);
                PushFloatPropertyUndo(sceneId, targetUUID, true, prevS, curSp);
            }
        }
        if (panels->Checkbox) {
            auto maskChk = [&](const char* lbl, std::uint32_t bit) {
                std::uint8_t on = ((st.DebugOverlayMask & bit) != 0u) ? 1u : 0u;
                if (panels->Checkbox(panels->User, st.Owner, lbl, &on)) {
                    if (on) st.DebugOverlayMask |= bit; else st.DebugOverlayMask &= ~bit;
                }
            };
            maskChk("Overlay: Chunk Bounds", 0x1u);
            maskChk("Overlay: Real LOD Colors", 0x2u);
            maskChk("Overlay: Slope Heatmap", 0x4u);
            maskChk("Overlay: WorldPartition Cells", 0x8u);
        }
        DrawTerrainIoAndErosionSection(panels, st.Owner, sceneId, targetUUID, value);
        if (panels->Separator) panels->Separator(panels->User, st.Owner);
        if (panels->InputText && panels->InputText(panels->User, st.Owner, "KTDC Save Path", st.KtdcPathBuf, sizeof(st.KtdcPathBuf))) {
            st.KtdcSavePath = st.KtdcPathBuf;
        }
        if (panels->Button && panels->Button(panels->User, st.Owner, "Save KTDC Terrain")) {
            (void)kite_terrain_save_ktdc(value, st.KtdcSavePath.c_str());
        }
        if (panels->Separator) panels->Separator(panels->User, st.Owner);
        if (panels->TextColored) panels->TextColored(panels->User, st.Owner, Kite::SDK::EditorPanelTone::Accent, "GPU Clipmap & Real-Time Deform (M49)");
        std::uint8_t clipmapOn = (kite_terrain_get_render_mode(value) == 1u) ? 1u : 0u;
        if (panels->Checkbox && panels->Checkbox(panels->User, st.Owner, "GPU Heightfield Clipmap Mode", &clipmapOn)) {
            (void)kite_terrain_set_render_mode(value, clipmapOn ? 1u : 0u);
            if (clipmapOn) {
                (void)kite_terrain_sync_clipmap_now(value, 0.0, 0.0, 0.0);
            }
        }
        if (panels->Button && panels->Button(panels->User, st.Owner, "Stamp Test Crater")) {
            Kite::SDK::Transform xf{};
            GetEntityTransform(sceneId, targetUUID, xf);
            const double cx = static_cast<double>(xf.Position[0]) + 16.0;
            const double cy = static_cast<double>(xf.Position[1]);
            const double cz = static_cast<double>(xf.Position[2]) + 16.0;
            (void)kite_terrain_push_deform_stamp(value, cx, cy, cz, cx, cy, cz,
                                                 std::max(1.5f, st.Brush.Radius * 0.5f),
                                                 -1.25f, 0.25f, 1.0f, 0u, 0x3u, true);
            (void)kite_terrain_pump_physics_deform(value, 4u, false);
        }
        if (panels->SameLine) panels->SameLine(panels->User, st.Owner, 6.0f);
        if (panels->Button && panels->Button(panels->User, st.Owner, "Clear Deforms")) {
            (void)kite_terrain_clear_deform_stamps(value);
        }
        {
            std::uint32_t persistentCnt = 0u, pendingCnt = 0u, foliageCnt = 0u, waterCnt = 0u;
            (void)kite_terrain_get_deform_stats(value, &persistentCnt, &pendingCnt, &foliageCnt, &waterCnt);
            std::uint64_t qCnt = 0ull, dCnt = 0ull, skipCnt = 0ull;
            std::uint32_t qPending = 0u, inFlight = 0u;
            (void)kite_terrain_get_physics_deform_stats(value, &qCnt, &dCnt, &skipCnt, &qPending, &inFlight);
            char m49Line[192]{};
            std::snprintf(m49Line, sizeof(m49Line),
                          "Stamps: %u persistent (%u pending) | PhysPatches: Q=%llu D=%llu Skip=%llu Pending=%u",
                          persistentCnt, pendingCnt,
                          static_cast<unsigned long long>(qCnt),
                          static_cast<unsigned long long>(dCnt),
                          static_cast<unsigned long long>(skipCnt),
                          qPending);
            if (panels->TextColored) {
                panels->TextColored(panels->User, st.Owner, Kite::SDK::EditorPanelTone::Muted, m49Line);
            }
        }
        if (panels->EndToolPopover) panels->EndToolPopover(panels->User, st.Owner);
    }

    if (panels->Separator) panels->Separator(panels->User, st.Owner);
    if (panels->ViewportToolIconButton &&
        panels->ViewportToolIconButton(panels->User, st.Owner, "##TB_Exit", "select", "SL", "Exit Sculpt (Esc)", false) &&
        panels->SetActiveMode) {
        panels->SetActiveMode(panels->User, st.Owner, nullptr);
    }
}

void DrawTerrainBottomBar(void*, const Kite::SDK::EditorPanelContextPOD* ctx) {
    auto& st = EdState();
    const auto* panels = st.PanelService;
    if (!panels || st.Owner == 0ull || !ctx) return;
    void* value = LookupTerrainComp(ctx->ActiveSceneId, ctx->PrimaryTargetEntityUUID);
    if (!value) {
        if (panels->TextColored) {
            panels->TextColored(panels->User, st.Owner, Kite::SDK::EditorPanelTone::Muted, "Select or create Terrain to sculpt.");
        }
        return;
    }

    static constexpr const char* kNames[12] = {
        "Raise/Lower", "Smooth", "Flatten", "Ramp", "Paint Layer", "Paint Holes", "Noise", "Alpha Stamp", "Terrace", "Erosion",
        "Deform Crater", "Wheel Track"
    };
    const int modeIdx = std::clamp(static_cast<int>(st.Brush.Mode), 0, 11);
    if (panels->TextColored) panels->TextColored(panels->User, st.Owner, Kite::SDK::EditorPanelTone::Accent, kNames[modeIdx]);
    if (panels->SameLine) panels->SameLine(panels->User, st.Owner, 10.0f);
    if (panels->CompactSliderFloat) {
        panels->CompactSliderFloat(panels->User, st.Owner, "Size", &st.Brush.Radius, 0.5f, 128.0f, 100.0f, "%.1f m");
        if (panels->SameLine) panels->SameLine(panels->User, st.Owner, 8.0f);
        panels->CompactSliderFloat(panels->User, st.Owner, "Strength", &st.Brush.Strength, 0.05f, 20.0f, 90.0f, "%.2f");
        if (panels->SameLine) panels->SameLine(panels->User, st.Owner, 8.0f);
        panels->CompactSliderFloat(panels->User, st.Owner, "Falloff", &st.Brush.Falloff, 0.0f, 1.0f, 75.0f, "%.2f");
    }

    switch (st.Brush.Mode) {
    case KiteTerrainEditor::TerrainBrushMode::Flatten:
        if (panels->SameLine) panels->SameLine(panels->User, st.Owner, 8.0f);
        if (panels->CompactSliderFloat) {
            panels->CompactSliderFloat(panels->User, st.Owner, "Height", &st.Brush.FlattenHeight, -100.0f, 200.0f, 85.0f, "%.1f m");
        }
        break;
    case KiteTerrainEditor::TerrainBrushMode::PaintLayer:
        if (panels->SameLine) panels->SameLine(panels->User, st.Owner, 8.0f);
        if (panels->CompactSliderInt) panels->CompactSliderInt(panels->User, st.Owner, "Layer", &st.Brush.TargetLayerIndex, 0, 7, 65.0f);
        break;
    case KiteTerrainEditor::TerrainBrushMode::PaintHoles:
        if (panels->SameLine) panels->SameLine(panels->User, st.Owner, 8.0f);
        if (panels->Checkbox) panels->Checkbox(panels->User, st.Owner, "Erase Holes", &st.Brush.EraseHoles);
        break;
    case KiteTerrainEditor::TerrainBrushMode::Noise:
        if (panels->SameLine) panels->SameLine(panels->User, st.Owner, 8.0f);
        if (panels->CompactSliderFloat) {
            panels->CompactSliderFloat(panels->User, st.Owner, "Freq", &st.Brush.NoiseFrequency, 0.005f, 1.0f, 75.0f, "%.3f");
        }
        break;
    case KiteTerrainEditor::TerrainBrushMode::CustomAlphaStamp:
        if (panels->SameLine) panels->SameLine(panels->User, st.Owner, 8.0f);
        if (panels->CompactSliderFloat) {
            panels->CompactSliderFloat(panels->User, st.Owner, "Rot", &st.Brush.StampRotationDeg, -180.0f, 180.0f, 70.0f, "%.0f deg");
        }
        break;
    case KiteTerrainEditor::TerrainBrushMode::Terrace:
        if (panels->SameLine) panels->SameLine(panels->User, st.Owner, 8.0f);
        if (panels->CompactSliderFloat) {
            panels->CompactSliderFloat(panels->User, st.Owner, "Step", &st.Brush.TerraceStepHeight, 0.5f, 32.0f, 75.0f, "%.1f m");
        }
        break;
    case KiteTerrainEditor::TerrainBrushMode::Erosion:
        if (panels->SameLine) panels->SameLine(panels->User, st.Owner, 8.0f);
        if (panels->CompactSliderFloat) {
            panels->CompactSliderFloat(panels->User, st.Owner, "Talus", &st.Brush.ErosionTalusAngleDeg, 10.0f, 75.0f, 75.0f, "%.0f deg");
        }
        break;
    default:
        break;
    }

    if (panels->SameLine) panels->SameLine(panels->User, st.Owner, 12.0f);
    if (panels->TextColored) {
        panels->TextColored(panels->User, st.Owner, Kite::SDK::EditorPanelTone::Muted,
                            "[ / ]: Size | Ctrl+LMB: Eyedrop | Shift: Invert | Alt: Orbit");
    }
}

struct TerrainIconAsset { const char* Name; const char* Path; };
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

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_editor_layer_create(std::uint64_t sceneId,
                                                                 std::uint64_t entityId,
                                                                 const char* name,
                                                                 std::uint8_t kind,
                                                                 std::uint8_t blendMode,
                                                                 float opacity) noexcept {
    auto& st = KiteTerrainEditor::detail::EdState();
    void* comp = LookupTerrainComp(sceneId, entityId);
    if (!comp) return 0u;
    void* before = kite_terrain_layer_stack_snapshot_capture(comp);
    const std::uint32_t newId = kite_terrain_layer_create(comp, name, kind, blendMode, opacity);
    if (newId != 0u) {
        void* after = kite_terrain_layer_stack_snapshot_capture(comp);
        (void)KiteTerrainEditor::TerrainLayerPanel::PushSnapshotUndo(
            st.Runtime, st.ViewportTools, st.Owner, {sceneId, entityId}, "Create Terrain Layer", before, after);
    } else if (before) {
        kite_terrain_layer_stack_snapshot_destroy(before);
    }
    return newId;
}

KITE_PLUGIN_EXPORT bool kite_terrain_editor_layer_remove(std::uint64_t sceneId,
                                                         std::uint64_t entityId,
                                                         std::uint32_t layerId) noexcept {
    auto& st = KiteTerrainEditor::detail::EdState();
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
        st.Runtime, st.ViewportTools, st.Owner, {sceneId, entityId}, "Delete Terrain Layer", before, after);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_editor_layer_move(std::uint64_t sceneId,
                                                       std::uint64_t entityId,
                                                       std::uint32_t layerId,
                                                       std::uint32_t newIndex) noexcept {
    auto& st = KiteTerrainEditor::detail::EdState();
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
        st.Runtime, st.ViewportTools, st.Owner, {sceneId, entityId}, "Reorder Terrain Layer", before, after);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_editor_layer_set_props(std::uint64_t sceneId,
                                                            std::uint64_t entityId,
                                                            std::uint32_t layerId,
                                                            std::uint8_t blendMode,
                                                            float opacity,
                                                            std::uint32_t flags) noexcept {
    auto& st = KiteTerrainEditor::detail::EdState();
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
        st.Runtime, st.ViewportTools, st.Owner, {sceneId, entityId}, "Edit Terrain Layer Props", before, after);
    return true;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_editor_flush_erosion_undo(std::uint64_t sceneId,
                                                                        std::uint64_t entityId) noexcept {
    const auto& st = KiteTerrainEditor::detail::EdState();
    void* comp = LookupTerrainComp(sceneId, entityId);
    return KiteTerrainEditor::TerrainLayerPanel::FlushPendingErosionUndo(
        st.Runtime, st.ViewportTools, st.Owner, {sceneId, entityId}, comp);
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
        auto& st = EdState();
        st.Owner = host->owner_id;
        st.Editor = static_cast<const Kite::SDK::EditorServices*>(
            host->get_service(host->user_data, Kite::SDK::EditorService, sizeof(Kite::SDK::EditorServices)));
        if (!st.Editor || st.Editor != KiteEditorHost_GetV1()) return false;
        if (!st.Editor->RegisterInspector(st.Editor->User, st.Owner, "kite.terrain/Terrain", Draw, nullptr)) return false;

        st.Runtime = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        st.ViewportTools = static_cast<const Kite::SDK::EditorViewportToolService*>(
            host->get_service(host->user_data, Kite::SDK::EditorViewportToolServiceId, sizeof(Kite::SDK::EditorViewportToolService)));
        st.PanelService = static_cast<const Kite::SDK::EditorPanelService*>(
            host->get_service(host->user_data, Kite::SDK::EditorPanelServiceId, sizeof(Kite::SDK::EditorPanelService)));
        st.AssetIO = static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data, Kite::SDK::AssetIOServiceId, sizeof(Kite::SDK::AssetIOService)));
        st.BusService = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId, sizeof(Kite::SDK::PluginBusService)));

        if (st.ViewportTools && st.ViewportTools->RegisterViewportTool) {
            Kite::SDK::ViewportToolCallbacksPOD tool{};
            tool.StructSize = sizeof(tool); tool.Version = Kite::SDK::Version;
            tool.ToolId = "kite.terrain/SculptTool"; tool.DisplayName = "Terrain Sculpt Tool";
            tool.IsActive = &ToolIsActive; tool.WantsCapture = &ToolWantsCapture;
            tool.OnViewportEvent = &ToolOnViewportEvent; tool.OnDrawOverlay = &ToolOnDrawOverlay;
            st.ViewportTools->RegisterViewportTool(st.ViewportTools->User, st.Owner, &tool);
        }
        if (st.PanelService && st.PanelService->RegisterIconFile) {
            for (const auto& icon : kTerrainIconAssets) {
                (void)st.PanelService->RegisterIconFile(st.PanelService->User, st.Owner, icon.Name, icon.Path);
            }
            if (st.PanelService->RegisterIconSvg) {
                (void)st.PanelService->RegisterIconSvg(st.PanelService->User, st.Owner, "kite.terrain/terrace", kTerraceSvg);
                (void)st.PanelService->RegisterIconSvg(st.PanelService->User, st.Owner, "kite.terrain/erosion", kErosionSvg);
                (void)st.PanelService->RegisterIconSvg(st.PanelService->User, st.Owner, "kite.terrain/crater", kCraterSvg);
                (void)st.PanelService->RegisterIconSvg(st.PanelService->User, st.Owner, "kite.terrain/track", kTrackSvg);
            }
        }
        if (st.PanelService && st.PanelService->RegisterPanel) {
            Kite::SDK::EditorPanelDescPOD panel{};
            panel.StructSize = sizeof(panel); panel.Version = Kite::SDK::Version;
            panel.PanelId = kTerrainPanelId; panel.Title = "Terrain Sculpt"; panel.ShortLabel = "Terrain";
            panel.IconName = "kite.terrain/terrain";
            panel.Tooltip = "Terrain sculpting, 8-layer PBR materials, and Spline Carve 2.0";
            panel.LinkedViewportToolId = "kite.terrain/SculptTool";
            panel.TargetComponentTypeId = "kite.terrain/Terrain";
            panel.Kind = Kite::SDK::EditorPanelKind::ViewportMode;
            panel.DefaultSlot = Kite::SDK::EditorPanelSlot::ViewportToolbar;
            panel.SortOrder = 10;
            panel.Draw = &DrawTerrainLeftToolbar;
            panel.OnActivated = &OnTerrainModeActivated;
            panel.OnDeactivated = &OnTerrainModeDeactivated;
            panel.DrawViewportBottomBar = &DrawTerrainBottomBar;
            (void)st.PanelService->RegisterPanel(st.PanelService->User, st.Owner, &panel);
        }
        if (st.PanelService && st.PanelService->RegisterEntityTemplate) {
            Kite::SDK::EditorEntityTemplateDescPOD tmpl{};
            tmpl.StructSize = sizeof(tmpl); tmpl.Version = Kite::SDK::Version;
            tmpl.TemplateId = kTerrainTemplateId; tmpl.DisplayName = "Terrain";
            tmpl.IconName = "kite.terrain/terrain"; tmpl.ComponentTypeId = "kite.terrain/Terrain";
            tmpl.ActivatePanelId = kTerrainPanelId;
            tmpl.DefaultPosition[0] = -128.0f; tmpl.DefaultPosition[2] = -128.0f;
            tmpl.SortOrder = 10;
            (void)st.PanelService->RegisterEntityTemplate(st.PanelService->User, st.Owner, &tmpl);
        }
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    auto& st = EdState();
    if (st.PanelService && st.PanelService->UnregisterEntityTemplate && st.Owner != 0u) {
        st.PanelService->UnregisterEntityTemplate(st.PanelService->User, st.Owner, kTerrainTemplateId);
    }
    if (st.PanelService && st.PanelService->UnregisterPanel && st.Owner != 0u) {
        st.PanelService->UnregisterPanel(st.PanelService->User, st.Owner, kTerrainPanelId);
    }
    if (st.PanelService && st.PanelService->UnregisterIcon && st.Owner != 0u) {
        for (const auto& icon : kTerrainIconAssets) {
            st.PanelService->UnregisterIcon(st.PanelService->User, st.Owner, icon.Name);
        }
        st.PanelService->UnregisterIcon(st.PanelService->User, st.Owner, "kite.terrain/terrace");
        st.PanelService->UnregisterIcon(st.PanelService->User, st.Owner, "kite.terrain/erosion");
    }
    if (st.ViewportTools && st.ViewportTools->UnregisterViewportTool && st.Owner != 0u) {
        st.ViewportTools->UnregisterViewportTool(st.ViewportTools->User, st.Owner, "kite.terrain/SculptTool");
    }
    st = TerrainEditorState{};
}
