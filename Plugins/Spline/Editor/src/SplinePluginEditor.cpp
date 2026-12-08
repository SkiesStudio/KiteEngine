#include "SplineEditorInternal.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace KiteSpline::Editor {

const Kite::SDK::EditorServices* EditorSvc = nullptr;
const Kite::SDK::RuntimeServices* RuntimeSvc = nullptr;
const Kite::SDK::EditorViewportToolService* ViewportToolsSvc = nullptr;
const Kite::SDK::EditorPanelService* PanelSvc = nullptr;
const Kite::SDK::WorldQueryService* WorldQuerySvc = nullptr;
std::uint64_t EditorOwner = 0u;
SplineEditorToolState ToolState{};

std::string CaptureSnapshot(void* comp) {
    if (!comp) return {};
    const std::uint32_t needed = kite_spline_serialize_snapshot(comp, nullptr, 0u);
    if (needed == 0u) return {};
    std::string buf(needed + 1u, '\0');
    kite_spline_serialize_snapshot(comp, buf.data(), needed + 1u);
    buf.resize(needed);
    return buf;
}

const std::string& EnsureUndoAnchor(std::uint64_t sceneId, std::uint64_t entityId, void* comp) {
    if (ToolState.UndoAnchor.SceneId != sceneId ||
        ToolState.UndoAnchor.EntityId != entityId ||
        ToolState.UndoAnchor.ComponentPtr != comp ||
        ToolState.UndoAnchor.Snapshot.empty()) {
        ToolState.UndoAnchor.SceneId = sceneId;
        ToolState.UndoAnchor.EntityId = entityId;
        ToolState.UndoAnchor.ComponentPtr = comp;
        ToolState.UndoAnchor.Snapshot = CaptureSnapshot(comp);
    }
    return ToolState.UndoAnchor.Snapshot;
}

namespace {

struct SplineUndoPayload {
    std::uint64_t SceneId = 0u;
    std::uint64_t EntityId = 0u;
    std::string Before;
    std::string After;
};

} // namespace

void PushUndoSnapshot(std::uint64_t sceneId,
                      std::uint64_t entityId,
                      const char* label,
                      std::string before,
                      std::string after) {
    if (!ViewportToolsSvc || !ViewportToolsSvc->PushPluginUndoCommand ||
        before.empty() || after.empty() || before == after) {
        return;
    }
    auto* payload = new SplineUndoPayload{sceneId, entityId, std::move(before), std::move(after)};
    Kite::SDK::PluginUndoCallbacksPOD cb{};
    cb.StructSize = sizeof(cb);
    cb.Version = Kite::SDK::Version;
    cb.Data = payload;
    cb.EstimatedBytes = static_cast<std::uint32_t>(
        payload->Before.size() + payload->After.size() + sizeof(SplineUndoPayload));
    cb.Undo = [](void* d) -> bool {
        auto* p = static_cast<SplineUndoPayload*>(d);
        if (!p || !RuntimeSvc || !RuntimeSvc->GetComponent || EditorOwner == 0u) return false;
        void* comp = RuntimeSvc->GetComponent(RuntimeSvc->User, EditorOwner, {p->SceneId, p->EntityId}, "kite.spline/Spline");
        if (!comp || !kite_spline_apply_snapshot(comp, p->Before.data(), static_cast<std::uint32_t>(p->Before.size()))) {
            return false;
        }
        if (ToolState.UndoAnchor.SceneId == p->SceneId && ToolState.UndoAnchor.EntityId == p->EntityId) {
            ToolState.UndoAnchor.Snapshot = p->Before;
        }
        return true;
    };
    cb.Redo = [](void* d) -> bool {
        auto* p = static_cast<SplineUndoPayload*>(d);
        if (!p || !RuntimeSvc || !RuntimeSvc->GetComponent || EditorOwner == 0u) return false;
        void* comp = RuntimeSvc->GetComponent(RuntimeSvc->User, EditorOwner, {p->SceneId, p->EntityId}, "kite.spline/Spline");
        if (!comp || !kite_spline_apply_snapshot(comp, p->After.data(), static_cast<std::uint32_t>(p->After.size()))) {
            return false;
        }
        if (ToolState.UndoAnchor.SceneId == p->SceneId && ToolState.UndoAnchor.EntityId == p->EntityId) {
            ToolState.UndoAnchor.Snapshot = p->After;
        }
        return true;
    };
    cb.Destroy = [](void* d) {
        delete static_cast<SplineUndoPayload*>(d);
    };
    if (ViewportToolsSvc->PushPluginUndoCommand(ViewportToolsSvc->User, EditorOwner, sceneId, label, &cb) !=
        Kite::SDK::EditorViewportToolStatus::Ok) {
        delete payload;
    }
}

void CommitModifiedSpline(std::uint64_t sceneId, std::uint64_t entityId, void* comp, const char* undoLabel) {
    kite_spline_notify_modified(comp);
    std::string after = CaptureSnapshot(comp);
    std::string before = ToolState.UndoAnchor.Snapshot;
    PushUndoSnapshot(sceneId, entityId, undoLabel, std::move(before), after);
    ToolState.UndoAnchor = {sceneId, entityId, comp, std::move(after)};
}

void SnapPointToTerrainWorld(std::uint64_t sceneId, float inOutWorld3[3]) {
    if (!WorldQuerySvc || !WorldQuerySvc->SampleTerrainSurface || EditorOwner == 0u) return;
    Kite::SDK::WorldTerrainSamplePOD sample{};
    sample.StructSize = sizeof(sample);
    sample.Version = Kite::SDK::Version;
    if (WorldQuerySvc->SampleTerrainSurface(
            WorldQuerySvc->User, EditorOwner, sceneId, inOutWorld3[0], inOutWorld3[2], &sample) ==
            Kite::SDK::WorldQueryStatus::Ok &&
        sample.Valid && !sample.IsHole && std::isfinite(sample.Height)) {
        inOutWorld3[1] = sample.Height;
    }
}

void GetEntityWorldTransform(std::uint64_t sceneId, std::uint64_t entityId, Kite::SDK::Transform& outXf) {
    outXf = {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}};
    if (RuntimeSvc && RuntimeSvc->GetTransform && EditorOwner != 0u) {
        (void)RuntimeSvc->GetTransform(RuntimeSvc->User, EditorOwner, {sceneId, entityId}, &outXf);
    }
}

void LocalToWorld(const Kite::SDK::Transform& t, const float local3[3], float world3[3]) {
    const float v[3]{local3[0] * t.Scale[0], local3[1] * t.Scale[1], local3[2] * t.Scale[2]};
    const auto* q = t.Rotation;
    const float cross[3]{2.0f * (q[2] * v[2] - q[3] * v[1]),
                         2.0f * (q[3] * v[0] - q[1] * v[2]),
                         2.0f * (q[1] * v[1] - q[2] * v[0])};
    world3[0] = t.Position[0] + v[0] + q[0] * cross[0] + q[2] * cross[2] - q[3] * cross[1];
    world3[1] = t.Position[1] + v[1] + q[0] * cross[1] + q[3] * cross[0] - q[1] * cross[2];
    world3[2] = t.Position[2] + v[2] + q[0] * cross[2] + q[1] * cross[1] - q[2] * cross[0];
}

void WorldToLocal(const Kite::SDK::Transform& t, const float world3[3], float local3[3]) {
    const float v[3]{world3[0] - t.Position[0], world3[1] - t.Position[1], world3[2] - t.Position[2]};
    const float qw = t.Rotation[0], qx = -t.Rotation[1], qy = -t.Rotation[2], qz = -t.Rotation[3];
    const float cross[3]{2.0f * (qy * v[2] - qz * v[1]),
                         2.0f * (qz * v[0] - qx * v[2]),
                         2.0f * (qx * v[1] - qy * v[0])};
    const float unrot[3]{
        v[0] + qw * cross[0] + qy * cross[2] - qz * cross[1],
        v[1] + qw * cross[1] + qz * cross[0] - qx * cross[2],
        v[2] + qw * cross[2] + qx * cross[1] - qy * cross[0]
    };
    local3[0] = (std::abs(t.Scale[0]) > 1e-5f) ? (unrot[0] / t.Scale[0]) : unrot[0];
    local3[1] = (std::abs(t.Scale[1]) > 1e-5f) ? (unrot[1] / t.Scale[1]) : unrot[1];
    local3[2] = (std::abs(t.Scale[2]) > 1e-5f) ? (unrot[2] / t.Scale[2]) : unrot[2];
}

void* FindSelectedSplineComponent(std::uint64_t sceneId, std::uint64_t selectedEntityUUID) {
    if (!RuntimeSvc || !RuntimeSvc->GetComponent || EditorOwner == 0u || sceneId == 0u || selectedEntityUUID == 0u) {
        return nullptr;
    }
    return RuntimeSvc->GetComponent(RuntimeSvc->User, EditorOwner, {sceneId, selectedEntityUUID}, "kite.spline/Spline");
}

void SnapAllPointsToTerrain(std::uint64_t sceneId, std::uint64_t entityId, void* value) {
    if (!value) return;
    Kite::SDK::Transform xf{};
    GetEntityWorldTransform(sceneId, entityId, xf);
    const std::uint32_t count = kite_spline_get_point_count(value);
    for (std::uint32_t i = 0u; i < count; ++i) {
        float localPt[3]{}, worldPt[3]{};
        if (kite_spline_get_point(value, i, localPt, nullptr, nullptr, nullptr, nullptr)) {
            LocalToWorld(xf, localPt, worldPt);
            SnapPointToTerrainWorld(sceneId, worldPt);
            WorldToLocal(xf, worldPt, localPt);
            kite_spline_set_point(value, i, localPt, nullptr, nullptr, -1.0f, std::numeric_limits<float>::quiet_NaN());
        }
    }
}

bool HasViewportToolDrawOverlayLines() noexcept {
    constexpr std::uint32_t kMinSz = static_cast<std::uint32_t>(
        offsetof(Kite::SDK::EditorViewportToolService, DrawOverlayLines) +
        sizeof(Kite::SDK::EditorViewportToolService::DrawOverlayLines));
    return ViewportToolsSvc && ViewportToolsSvc->StructSize >= kMinSz && ViewportToolsSvc->DrawOverlayLines != nullptr;
}

bool HasViewportToolManipulatePointGizmo() noexcept {
    constexpr std::uint32_t kMinSz = static_cast<std::uint32_t>(
        offsetof(Kite::SDK::EditorViewportToolService, ManipulatePointGizmo) +
        sizeof(Kite::SDK::EditorViewportToolService::ManipulatePointGizmo));
    return ViewportToolsSvc && ViewportToolsSvc->StructSize >= kMinSz && ViewportToolsSvc->ManipulatePointGizmo != nullptr;
}

} // namespace KiteSpline::Editor

namespace {

using namespace KiteSpline::Editor;

void DrawSplineLeftToolbar(void*, const Kite::SDK::EditorPanelContextPOD* ctx) {
    if (!PanelSvc || EditorOwner == 0u || !ctx) return;

    const std::uint64_t sceneId = ctx->ActiveSceneId;
    const std::uint64_t targetUUID = ctx->PrimaryTargetEntityUUID;
    void* value = FindSelectedSplineComponent(sceneId, targetUUID);
    if (!value) {
        if (PanelSvc->ViewportToolIconButton &&
            PanelSvc->ViewportToolIconButton(PanelSvc->User, EditorOwner, "##SplineCreate",
                                             "plus", "+", "Create Spline Entity", false) &&
            PanelSvc->CreateEntityWithComponent && sceneId != 0ull) {
            std::uint64_t createdUUID = 0ull;
            PanelSvc->CreateEntityWithComponent(PanelSvc->User, EditorOwner, sceneId, "Spline", "kite.spline/Spline", &createdUUID);
        }
        return;
    }

    (void)EnsureUndoAnchor(sceneId, targetUUID, value);
    bool modified = false;

    struct CurveToolItem { const char* Id; const char* IconName; const char* ShortLabel; const char* Tooltip; };
    static constexpr CurveToolItem kCurveTools[4] = {
        {"##SB_Linear",  "kite.spline/linear",  "Ln", "Linear Spline Interpolation"},
        {"##SB_Catmull", "kite.spline/catmull", "Cm", "Centripetal Catmull-Rom Spline"},
        {"##SB_Bezier",  "kite.spline/bezier",  "Bz", "Cubic Bezier Spline (Tangent Handles)"},
        {"##SB_Hermite", "kite.spline/hermite", "Hm", "Hermite Spline (Tangent Handles)"},
    };
    const std::uint32_t currentMode = std::min<std::uint32_t>(kite_spline_get_mode(value), 3u);
    for (std::uint32_t i = 0u; i < 4u; ++i) {
        if (PanelSvc->ViewportToolIconButton &&
            PanelSvc->ViewportToolIconButton(PanelSvc->User, EditorOwner, kCurveTools[i].Id,
                                             kCurveTools[i].IconName, kCurveTools[i].ShortLabel,
                                             kCurveTools[i].Tooltip, currentMode == i)) {
            kite_spline_set_mode(value, i);
            modified = true;
        }
    }

    if (PanelSvc->Separator) PanelSvc->Separator(PanelSvc->User, EditorOwner);

    if (PanelSvc->ViewportToolIconButton &&
        PanelSvc->ViewportToolIconButton(PanelSvc->User, EditorOwner, "##SB_AddPt",
                                         "kite.spline/add_point", "+P", "Append Control Point (Shift+Click)", false)) {
        const std::uint32_t ptCount = kite_spline_get_point_count(value);
        float lastPos[3]{0.0f, 0.0f, 0.0f};
        if (ptCount > 0u) kite_spline_get_point(value, ptCount - 1u, lastPos, nullptr, nullptr, nullptr, nullptr);
        lastPos[0] += 5.0f;
        if (kite_spline_insert_point(value, ptCount, lastPos)) {
            ToolState.SelectedPoint = ptCount;
            ToolState.SelectedPoints.assign(1u, ptCount);
            modified = true;
        }
    }

    if (PanelSvc->ViewportToolIconButton &&
        PanelSvc->ViewportToolIconButton(PanelSvc->User, EditorOwner, "##SB_RemovePt",
                                         "kite.spline/remove_point", "-P", "Remove Selected Control Point (Del)", false)) {
        const std::uint32_t ptCount = kite_spline_get_point_count(value);
        if (ptCount > 2u && ToolState.SelectedPoint < ptCount &&
            kite_spline_remove_point(value, ToolState.SelectedPoint)) {
            ToolState.SelectedPoint = std::min(ToolState.SelectedPoint, ptCount - 2u);
            ToolState.SelectedPoints.assign(1u, ToolState.SelectedPoint);
            modified = true;
        }
    }

    const bool closed = kite_spline_get_closed(value);
    if (PanelSvc->ViewportToolIconButton &&
        PanelSvc->ViewportToolIconButton(PanelSvc->User, EditorOwner, "##SB_Closed",
                                         "kite.spline/closed_loop", "Lp", "Toggle Closed Spline Loop", closed)) {
        kite_spline_set_closed(value, !closed);
        modified = true;
    }

    const char* snapTip = (ToolState.SnapMode == SurfaceSnapMode::Terrain)
        ? "Surface Snap: Terrain (Click to cycle)"
        : ((ToolState.SnapMode == SurfaceSnapMode::AnySurface)
               ? "Surface Snap: Any Surface (Click to cycle)"
               : "Surface Snap: Off (Click to cycle)");
    if (PanelSvc->ViewportToolIconButton &&
        PanelSvc->ViewportToolIconButton(PanelSvc->User, EditorOwner, "##SB_Snap",
                                         "kite.spline/snap_terrain", "Sn", snapTip,
                                         ToolState.SnapMode != SurfaceSnapMode::Off)) {
        ToolState.SnapMode = static_cast<SurfaceSnapMode>((static_cast<int>(ToolState.SnapMode) + 1) % 3);
    }

    if (PanelSvc->Separator) PanelSvc->Separator(PanelSvc->User, EditorOwner);

    if (PanelSvc->ViewportToolIconButton &&
        PanelSvc->ViewportToolIconButton(PanelSvc->User, EditorOwner, "##SB_Settings",
                                         "kite.spline/profile", "Pr", "Profile, Material, Knot Tangents & Curve Ops", false) &&
        PanelSvc->OpenToolPopover) {
        PanelSvc->OpenToolPopover(PanelSvc->User, EditorOwner, "SplineSettingsPopover");
    }
    if (PanelSvc->BeginToolPopover && PanelSvc->BeginToolPopover(PanelSvc->User, EditorOwner, "SplineSettingsPopover")) {
        if (PanelSvc->TextColored) {
            PanelSvc->TextColored(PanelSvc->User, EditorOwner, Kite::SDK::EditorPanelTone::Accent, "Spline 2.0 Settings");
        }
        if (PanelSvc->Separator) PanelSvc->Separator(PanelSvc->User, EditorOwner);

        if (PanelSvc->FindEntitiesWithComponent && PanelSvc->SelectEntity) {
            std::array<std::uint64_t, 16> uuids{};
            std::uint32_t total = 0u;
            if (PanelSvc->FindEntitiesWithComponent(PanelSvc->User, EditorOwner, sceneId, "kite.spline/Spline",
                                                    uuids.data(), static_cast<std::uint32_t>(uuids.size()), &total) ==
                    Kite::SDK::EditorPanelStatus::Ok &&
                total > 1u) {
                const std::uint32_t count = std::min<std::uint32_t>(total, static_cast<std::uint32_t>(uuids.size()));
                std::int32_t currentIdx = 0;
                std::vector<std::string> labels(count);
                std::vector<const char*> ptrs(count);
                for (std::uint32_t i = 0u; i < count; ++i) {
                    char buf[64]{};
                    std::snprintf(buf, sizeof(buf), "Spline #%llu", static_cast<unsigned long long>(uuids[i]));
                    labels[i] = buf;
                    ptrs[i] = labels[i].c_str();
                    if (uuids[i] == targetUUID) currentIdx = static_cast<std::int32_t>(i);
                }
                if (PanelSvc->Combo &&
                    PanelSvc->Combo(PanelSvc->User, EditorOwner, "Target Spline", &currentIdx, ptrs.data(), count) &&
                    currentIdx >= 0 && static_cast<std::uint32_t>(currentIdx) < count) {
                    PanelSvc->SelectEntity(PanelSvc->User, EditorOwner, sceneId, uuids[static_cast<std::uint32_t>(currentIdx)]);
                }
            }
        }

        static const char* const kProfiles[] = {"Flat", "Crowned", "Trench", "Custom"};
        std::int32_t prof = static_cast<std::int32_t>(kite_spline_get_profile(value));
        if (PanelSvc->SegmentedButtons &&
            PanelSvc->SegmentedButtons(PanelSvc->User, EditorOwner, "##SplineProfile", &prof, kProfiles, 4u, 2u)) {
            kite_spline_set_profile(value, static_cast<std::uint32_t>(std::clamp(prof, 0, 3)));
            modified = true;
        }
        if (PanelSvc->DragFloat) {
            if (float* w = kite_spline_width(value)) modified |= PanelSvc->DragFloat(PanelSvc->User, EditorOwner, "Default Width", w, 0.1f);
            if (float* s = kite_spline_step(value)) modified |= PanelSvc->DragFloat(PanelSvc->User, EditorOwner, "Step Distance", s, 0.05f);
        }
        if (PanelSvc->AssetDropPicker) {
            char matBuf[256]{};
            kite_spline_get_material(value, matBuf, sizeof(matBuf));
            if (PanelSvc->AssetDropPicker(PanelSvc->User, EditorOwner, "Road Material", matBuf, sizeof(matBuf), ".kiteasset,.kitemat")) {
                kite_spline_set_material(value, matBuf);
                modified = true;
            }
            char meshBuf[256]{};
            kite_spline_get_deformer_mesh(value, meshBuf, sizeof(meshBuf));
            if (PanelSvc->AssetDropPicker(PanelSvc->User, EditorOwner, "Deformer Mesh", meshBuf, sizeof(meshBuf), ".kiteasset,.kite,.kitebin")) {
                kite_spline_set_deformer_mesh(value, meshBuf);
                modified = true;
            }
        }

        const std::uint32_t count = kite_spline_get_point_count(value);
        if (count > 0u) {
            if (ToolState.SelectedPoint >= count) ToolState.SelectedPoint = count - 1u;
            static const char* kKnotModes[] = {"Auto", "Linear", "Mirrored", "Aligned", "Free"};
            std::int32_t kMode = static_cast<std::int32_t>(kite_spline_get_point_tangent_mode(value, ToolState.SelectedPoint));
            if (PanelSvc->Combo &&
                PanelSvc->Combo(PanelSvc->User, EditorOwner, "Knot Mode", &kMode, kKnotModes, 5u)) {
                kite_spline_set_point_tangent_mode(value, ToolState.SelectedPoint, static_cast<std::uint32_t>(std::clamp(kMode, 0, 4)));
                modified = true;
            }
            float pos[3]{}, tin[3]{}, tout[3]{};
            float width = 8.0f, roll = 0.0f;
            if (kite_spline_get_point(value, ToolState.SelectedPoint, pos, tin, tout, &width, &roll)) {
                bool ptChanged = false;
                if (PanelSvc->DragFloat) {
                    ptChanged |= PanelSvc->DragFloat(PanelSvc->User, EditorOwner, "Point X", &pos[0], 0.1f);
                    ptChanged |= PanelSvc->DragFloat(PanelSvc->User, EditorOwner, "Point Y", &pos[1], 0.1f);
                    ptChanged |= PanelSvc->DragFloat(PanelSvc->User, EditorOwner, "Point Z", &pos[2], 0.1f);
                    if (kite_spline_get_mode(value) >= 2u) {
                        if (PanelSvc->DragFloat(PanelSvc->User, EditorOwner, "Tangent In X", &tin[0], 0.1f) ||
                            PanelSvc->DragFloat(PanelSvc->User, EditorOwner, "Tangent In Y", &tin[1], 0.1f) ||
                            PanelSvc->DragFloat(PanelSvc->User, EditorOwner, "Tangent In Z", &tin[2], 0.1f)) {
                            kite_spline_set_point_tangent_handle(value, ToolState.SelectedPoint, false, tin);
                            modified = true;
                        }
                        if (PanelSvc->DragFloat(PanelSvc->User, EditorOwner, "Tangent Out X", &tout[0], 0.1f) ||
                            PanelSvc->DragFloat(PanelSvc->User, EditorOwner, "Tangent Out Y", &tout[1], 0.1f) ||
                            PanelSvc->DragFloat(PanelSvc->User, EditorOwner, "Tangent Out Z", &tout[2], 0.1f)) {
                            kite_spline_set_point_tangent_handle(value, ToolState.SelectedPoint, true, tout);
                            modified = true;
                        }
                    }
                    ptChanged |= PanelSvc->DragFloat(PanelSvc->User, EditorOwner, "Point Width", &width, 0.1f);
                }
                if (PanelSvc->SliderFloat &&
                    PanelSvc->SliderFloat(PanelSvc->User, EditorOwner, "Point Roll (deg)", &roll, -60.0f, 60.0f)) {
                    ptChanged = true;
                }
                if (ptChanged) {
                    kite_spline_set_point(value, ToolState.SelectedPoint, pos, nullptr, nullptr, width, roll);
                    modified = true;
                }
            }
        }
        if (PanelSvc->Button) {
            if (PanelSvc->Button(PanelSvc->User, EditorOwner, "Reverse Spline")) { kite_spline_reverse(value); modified = true; }
            if (PanelSvc->Button(PanelSvc->User, EditorOwner, "Smooth Positions")) { modified |= kite_spline_smooth(value, 1u, 0.5f); }
            if (PanelSvc->Button(PanelSvc->User, EditorOwner, "Resample Uniform (5m)")) { modified |= kite_spline_resample(value, 5.0f); }
            if (PanelSvc->Button(PanelSvc->User, EditorOwner, "Snap All Points to Terrain")) {
                SnapAllPointsToTerrain(sceneId, targetUUID, value);
                modified = true;
            }
        }
        if (PanelSvc->EndToolPopover) PanelSvc->EndToolPopover(PanelSvc->User, EditorOwner);
    }

    if (PanelSvc->Separator) PanelSvc->Separator(PanelSvc->User, EditorOwner);

    if (PanelSvc->ViewportToolIconButton &&
        PanelSvc->ViewportToolIconButton(PanelSvc->User, EditorOwner, "##SB_Exit",
                                         "select", "SL", "Exit Spline Edit Mode (Esc)", false) &&
        PanelSvc->SetActiveMode) {
        PanelSvc->SetActiveMode(PanelSvc->User, EditorOwner, nullptr);
    }

    if (modified) CommitModifiedSpline(sceneId, targetUUID, value, "Edit Spline");
}

void DrawSplineBottomBar(void*, const Kite::SDK::EditorPanelContextPOD* ctx) {
    if (!PanelSvc || EditorOwner == 0u || !ctx) return;
    const std::uint64_t sceneId = ctx->ActiveSceneId;
    const std::uint64_t targetUUID = ctx->PrimaryTargetEntityUUID;
    void* value = FindSelectedSplineComponent(sceneId, targetUUID);
    if (!value) {
        if (PanelSvc->TextColored) {
            PanelSvc->TextColored(PanelSvc->User, EditorOwner, Kite::SDK::EditorPanelTone::Muted,
                                  "Select or create a Spline entity to edit.");
        }
        return;
    }

    (void)EnsureUndoAnchor(sceneId, targetUUID, value);
    bool modified = false;
    static constexpr const char* kCurveDisplayNames[4] = {"Linear", "Catmull-Rom", "Bezier", "Hermite"};
    const int modeIdx = std::clamp(static_cast<int>(kite_spline_get_mode(value)), 0, 3);
    if (PanelSvc->TextColored) {
        PanelSvc->TextColored(PanelSvc->User, EditorOwner, Kite::SDK::EditorPanelTone::Accent, kCurveDisplayNames[modeIdx]);
    }
    if (PanelSvc->SameLine) PanelSvc->SameLine(PanelSvc->User, EditorOwner, 10.0f);
    if (PanelSvc->CompactSliderFloat) {
        if (float* w = kite_spline_width(value)) {
            modified |= PanelSvc->CompactSliderFloat(PanelSvc->User, EditorOwner, "Width", w, 0.5f, 50.0f, 90.0f, "%.1f m");
            if (PanelSvc->SameLine) PanelSvc->SameLine(PanelSvc->User, EditorOwner, 8.0f);
        }
        if (float* s = kite_spline_step(value)) {
            modified |= PanelSvc->CompactSliderFloat(PanelSvc->User, EditorOwner, "Step", s, 0.25f, 10.0f, 80.0f, "%.2f m");
        }
    }
    const std::uint32_t count = kite_spline_get_point_count(value);
    if (count > 0u) {
        if (ToolState.SelectedPoint >= count) ToolState.SelectedPoint = count - 1u;
        std::int32_t ptIdx = static_cast<std::int32_t>(ToolState.SelectedPoint);
        if (PanelSvc->SameLine) PanelSvc->SameLine(PanelSvc->User, EditorOwner, 8.0f);
        if (PanelSvc->CompactSliderInt &&
            PanelSvc->CompactSliderInt(PanelSvc->User, EditorOwner, "Pt", &ptIdx, 0, static_cast<std::int32_t>(count - 1u), 60.0f)) {
            ToolState.SelectedPoint = static_cast<std::uint32_t>(std::clamp(ptIdx, 0, static_cast<int>(count - 1u)));
            ToolState.SelectedPoints.assign(1u, ToolState.SelectedPoint);
        }
    }
    if (PanelSvc->SameLine) PanelSvc->SameLine(PanelSvc->User, EditorOwner, 10.0f);
    if (PanelSvc->TextColored) {
        PanelSvc->TextColored(PanelSvc->User, EditorOwner, Kite::SDK::EditorPanelTone::Muted,
                              "Shift+Click: Add | Ctrl+Click: Split | Alt+Drag: Extrude | Del: Remove");
    }
    if (modified) CommitModifiedSpline(sceneId, targetUUID, value, "Edit Spline");
}

struct SplineIconAsset { const char* Name; const char* Path; };
constexpr SplineIconAsset kSplineIconAssets[] = {
    {"kite.spline/spline",       "Resources/Icons/spline.svg"},
    {"kite.spline/linear",       "Resources/Icons/linear.svg"},
    {"kite.spline/catmull",      "Resources/Icons/catmull.svg"},
    {"kite.spline/bezier",       "Resources/Icons/bezier.svg"},
    {"kite.spline/hermite",      "Resources/Icons/hermite.svg"},
    {"kite.spline/add_point",    "Resources/Icons/add_point.svg"},
    {"kite.spline/remove_point", "Resources/Icons/remove_point.svg"},
    {"kite.spline/snap_terrain", "Resources/Icons/snap_terrain.svg"},
    {"kite.spline/closed_loop",  "Resources/Icons/closed_loop.svg"},
    {"kite.spline/profile",      "Resources/Icons/profile.svg"},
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
        EditorOwner = host->owner_id;
        EditorSvc = static_cast<const Kite::SDK::EditorServices*>(
            host->get_service(host->user_data, Kite::SDK::EditorService, sizeof(Kite::SDK::EditorServices)));
        if (!EditorSvc || EditorSvc != KiteEditorHost_GetV1()) return false;

        // Keep kite.spline/Spline registered first for deterministic Inspector order.
        if (!EditorSvc->RegisterInspector(EditorSvc->User, EditorOwner, "kite.spline/Spline", DrawSplineInspector, nullptr) ||
            !EditorSvc->RegisterInspector(EditorSvc->User, EditorOwner, "kite.spline/SplineFollower", DrawFollowerInspector, nullptr) ||
            !EditorSvc->RegisterInspector(EditorSvc->User, EditorOwner, "kite.spline/Junction", DrawJunctionInspector, nullptr) ||
            !EditorSvc->RegisterInspector(EditorSvc->User, EditorOwner, "kite.spline/WaterRibbon", DrawWaterRibbonInspector, nullptr) ||
            !EditorSvc->RegisterInspector(EditorSvc->User, EditorOwner, "kite.spline/SplineScatter", DrawScatterInspector, nullptr)) {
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
            tool.ToolId = "kite.spline/SplineEditTool";
            tool.DisplayName = "Spline Editor Tool";
            tool.IsActive = &ToolIsActive;
            tool.WantsCapture = &ToolWantsCapture;
            tool.OnViewportEvent = &ToolOnViewportEvent;
            tool.OnDrawOverlay = &ToolOnDrawOverlay;
            ViewportToolsSvc->RegisterViewportTool(ViewportToolsSvc->User, EditorOwner, &tool);
        }

        if (PanelSvc && PanelSvc->RegisterIconFile) {
            for (const auto& icon : kSplineIconAssets) {
                (void)PanelSvc->RegisterIconFile(PanelSvc->User, EditorOwner, icon.Name, icon.Path);
            }
        }
        if (PanelSvc && PanelSvc->RegisterPanel) {
            Kite::SDK::EditorPanelDescPOD panel{};
            panel.StructSize = sizeof(panel);
            panel.Version = Kite::SDK::Version;
            panel.PanelId = kSplinePanelId;
            panel.Title = "Spline Edit";
            panel.ShortLabel = "Spline";
            panel.IconName = "kite.spline/spline";
            panel.Tooltip = "Interactive spline point placement, tangents, and terrain snapping";
            panel.LinkedViewportToolId = "kite.spline/SplineEditTool";
            panel.TargetComponentTypeId = "kite.spline/Spline";
            panel.Kind = Kite::SDK::EditorPanelKind::ViewportMode;
            panel.DefaultSlot = Kite::SDK::EditorPanelSlot::ViewportToolbar;
            panel.SortOrder = 30;
            panel.Draw = &DrawSplineLeftToolbar;
            panel.OnDeactivated = &OnSplineModeDeactivated;
            panel.DrawViewportBottomBar = &DrawSplineBottomBar;
            (void)PanelSvc->RegisterPanel(PanelSvc->User, EditorOwner, &panel);
        }
        if (PanelSvc && PanelSvc->RegisterEntityTemplate) {
            auto regTmpl = [&](const char* id, const char* name, const char* comp, const char* panel, std::int32_t order) {
                Kite::SDK::EditorEntityTemplateDescPOD tmpl{};
                tmpl.StructSize = sizeof(tmpl);
                tmpl.Version = Kite::SDK::Version;
                tmpl.TemplateId = id;
                tmpl.DisplayName = name;
                tmpl.IconName = "kite.spline/spline";
                tmpl.ComponentTypeId = comp;
                tmpl.ActivatePanelId = panel;
                tmpl.SortOrder = order;
                (void)PanelSvc->RegisterEntityTemplate(PanelSvc->User, EditorOwner, &tmpl);
            };
            regTmpl(kSplineTemplateId, "Spline", "kite.spline/Spline", kSplinePanelId, 30);
            regTmpl(kFollowerTemplateId, "Spline Follower", "kite.spline/SplineFollower", nullptr, 31);
            regTmpl(kJunctionTemplateId, "Road Junction", "kite.spline/Junction", nullptr, 32);
            regTmpl(kWaterTemplateId, "Water Ribbon", "kite.spline/WaterRibbon", nullptr, 33);
            regTmpl(kScatterTemplateId, "Spline Scatter", "kite.spline/SplineScatter", nullptr, 34);
        }
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    if (PanelSvc && PanelSvc->UnregisterEntityTemplate && EditorOwner != 0u) {
        PanelSvc->UnregisterEntityTemplate(PanelSvc->User, EditorOwner, kSplineTemplateId);
        PanelSvc->UnregisterEntityTemplate(PanelSvc->User, EditorOwner, kFollowerTemplateId);
        PanelSvc->UnregisterEntityTemplate(PanelSvc->User, EditorOwner, kJunctionTemplateId);
        PanelSvc->UnregisterEntityTemplate(PanelSvc->User, EditorOwner, kWaterTemplateId);
        PanelSvc->UnregisterEntityTemplate(PanelSvc->User, EditorOwner, kScatterTemplateId);
    }
    if (PanelSvc && PanelSvc->UnregisterPanel && EditorOwner != 0u) {
        PanelSvc->UnregisterPanel(PanelSvc->User, EditorOwner, kSplinePanelId);
    }
    if (PanelSvc && PanelSvc->UnregisterIcon && EditorOwner != 0u) {
        for (const auto& icon : kSplineIconAssets) {
            PanelSvc->UnregisterIcon(PanelSvc->User, EditorOwner, icon.Name);
        }
    }
    if (ViewportToolsSvc && ViewportToolsSvc->UnregisterViewportTool && EditorOwner != 0u) {
        ViewportToolsSvc->UnregisterViewportTool(ViewportToolsSvc->User, EditorOwner, "kite.spline/SplineEditTool");
    }
    ToolState = {};
    WorldQuerySvc = nullptr;
    PanelSvc = nullptr;
    ViewportToolsSvc = nullptr;
    RuntimeSvc = nullptr;
    EditorSvc = nullptr;
    EditorOwner = 0u;
}
