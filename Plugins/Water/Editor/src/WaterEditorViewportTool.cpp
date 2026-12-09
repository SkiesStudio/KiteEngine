#include "WaterEditorInternal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

namespace KiteWater::Editor {
namespace {

bool GetEntityWorldTransform(std::uint64_t sceneId, std::uint64_t entityId, Kite::SDK::Transform& outXf) noexcept {
    outXf = {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}};
    if (!RuntimeSvc || !RuntimeSvc->GetTransform || EditorOwner == 0ull) return false;
    return RuntimeSvc->GetTransform(RuntimeSvc->User, EditorOwner, {sceneId, entityId}, &outXf);
}

void* LookupLakeComp(std::uint64_t sceneId, std::uint64_t entityId) noexcept {
    if (!RuntimeSvc || !RuntimeSvc->GetComponent || EditorOwner == 0ull || sceneId == 0ull || entityId == 0ull) {
        return nullptr;
    }
    return RuntimeSvc->GetComponent(RuntimeSvc->User, EditorOwner, {sceneId, entityId}, "kite.water/Lake");
}

void* LookupWaterBodyForPresets(std::uint64_t sceneId, std::uint64_t entityId, std::uint32_t& outKind) noexcept {
    if (!RuntimeSvc || !RuntimeSvc->GetComponent || EditorOwner == 0ull || sceneId == 0ull || entityId == 0ull) {
        return nullptr;
    }
    if (void* lake = RuntimeSvc->GetComponent(RuntimeSvc->User, EditorOwner, {sceneId, entityId}, "kite.water/Lake")) {
        outKind = kWaterCompLake;
        return lake;
    }
    if (void* ocean = RuntimeSvc->GetComponent(RuntimeSvc->User, EditorOwner, {sceneId, entityId}, "kite.water/Ocean")) {
        outKind = kWaterCompOcean;
        return ocean;
    }
    return nullptr;
}

float RayDistToPoint(const float origin[3], const float dir[3], const float pt[3], float& outT) noexcept {
    const float ox = pt[0] - origin[0], oy = pt[1] - origin[1], oz = pt[2] - origin[2];
    outT = ox * dir[0] + oy * dir[1] + oz * dir[2];
    if (outT < 0.0f) return 1e20f;
    const float cx = origin[0] + dir[0] * outT - pt[0];
    const float cy = origin[1] + dir[1] * outT - pt[1];
    const float cz = origin[2] + dir[2] * outT - pt[2];
    return std::sqrt(cx * cx + cy * cy + cz * cz);
}

bool RaycastWaterPlaneOrScene(std::uint64_t sceneId,
                              const Kite::SDK::ViewportMouseStatePOD& mouse,
                              float planeY,
                              float outWorld3[3]) noexcept {
    const float dy = mouse.RayDirection[1];
    if (std::abs(dy) > 1e-5f) {
        const float t = (planeY - mouse.RayOrigin[1]) / dy;
        if (std::isfinite(t) && t > 0.0f && t < 5000.0f) {
            outWorld3[0] = mouse.RayOrigin[0] + mouse.RayDirection[0] * t;
            outWorld3[1] = planeY;
            outWorld3[2] = mouse.RayOrigin[2] + mouse.RayDirection[2] * t;
            return true;
        }
    }
    if (ViewportToolsSvc && ViewportToolsSvc->RaycastViewport) {
        Kite::SDK::ViewportRayHitPOD hit{};
        if (ViewportToolsSvc->RaycastViewport(
                ViewportToolsSvc->User, EditorOwner, sceneId,
                mouse.RayOrigin, mouse.RayDirection, 5000.0f, &hit) == Kite::SDK::EditorViewportToolStatus::Ok &&
            hit.Hit) {
            outWorld3[0] = hit.Position[0];
            outWorld3[1] = hit.Position[1];
            outWorld3[2] = hit.Position[2];
            return true;
        }
    }
    return false;
}

} // namespace

bool WaterToolIsActive(void*, std::uint64_t sceneId, std::uint64_t selectedEntityUUID) {
    if (LookupLakeComp(sceneId, selectedEntityUUID) != nullptr) {
        return true;
    }
    if (PanelSvc && PanelSvc->GetActiveMode && EditorOwner != 0ull) {
        char buf[128]{};
        const std::uint32_t len = PanelSvc->GetActiveMode(PanelSvc->User, EditorOwner, buf, sizeof(buf));
        return len > 0u && std::string(buf, len) == kWaterPanelId;
    }
    return false;
}

bool WaterToolWantsCapture(void*, std::uint64_t sceneId, const Kite::SDK::ViewportMouseStatePOD* mouse) {
    if (!mouse || !mouse->Hovered || sceneId == 0ull) return false;
    return ToolState.Mode == WaterToolMode::AddBoundaryPoint ||
           ToolState.Mode == WaterToolMode::WakeImpulseBrush ||
           ToolState.DraggingBoundaryPoint;
}

bool WaterToolOnViewportEvent(void*,
                              std::uint64_t sceneId,
                              std::uint64_t selectedEntityUUID,
                              const Kite::SDK::ViewportMouseStatePOD* mouse) {
    if (!mouse || !mouse->Hovered || sceneId == 0ull) return false;

    void* lakeComp = LookupLakeComp(sceneId, selectedEntityUUID);
    WaterLakeParamsPOD lakeParams{};
    float waterPlaneY = 0.0f;
    if (lakeComp && kite_water_lake_get(lakeComp, &lakeParams)) {
        Kite::SDK::Transform xf{};
        GetEntityWorldTransform(sceneId, selectedEntityUUID, xf);
        waterPlaneY = static_cast<float>(lakeParams.ElevationY) + xf.Position[1];
    }

    if (ToolState.Mode == WaterToolMode::WakeImpulseBrush) {
        if (mouse->LeftPressed) {
            float hitPos[3]{};
            if (RaycastWaterPlaneOrScene(sceneId, *mouse, waterPlaneY, hitPos)) {
                (void)kite_water_emit_wake_pulse(
                    sceneId, hitPos[0], hitPos[1], hitPos[2], ToolState.WakeBrushRadius, ToolState.WakeBrushStrength);
                return true;
            }
        }
        return false;
    }

    if (!lakeComp) return false;
    Kite::SDK::Transform xf{};
    GetEntityWorldTransform(sceneId, selectedEntityUUID, xf);

    if (ToolState.Mode == WaterToolMode::AddBoundaryPoint && mouse->LeftPressed) {
        float hitPos[3]{};
        if (RaycastWaterPlaneOrScene(sceneId, *mouse, waterPlaneY, hitPos)) {
            const std::string before = CaptureWaterSnapshot(kWaterCompLake, lakeComp);
            const float lx = hitPos[0] - xf.Position[0];
            const float lz = hitPos[2] - xf.Position[2];
            if (kite_water_lake_add_point(lakeComp, lx, lz, 2.0f)) {
                ToolState.SelectedBoundaryIdx = kite_water_lake_get_point_count(lakeComp) - 1u;
                const std::string after = CaptureWaterSnapshot(kWaterCompLake, lakeComp);
                PushWaterUndoSnapshot(kWaterCompLake, sceneId, selectedEntityUUID, "Add Lake Point", before, after);
            }
            return true;
        }
        return false;
    }

    const std::uint32_t ptCount = kite_water_lake_get_point_count(lakeComp);
    if (mouse->LeftPressed && ptCount > 0u) {
        std::uint32_t hitIdx = UINT32_MAX;
        float bestErr = 1e20f;
        for (std::uint32_t i = 0u; i < ptCount; ++i) {
            float xz[2]{};
            if (!kite_water_lake_get_point(lakeComp, i, xz, nullptr)) continue;
            const float wpt[3]{xf.Position[0] + xz[0], waterPlaneY, xf.Position[2] + xz[1]};
            float tRay = 0.0f;
            const float dist = RayDistToPoint(mouse->RayOrigin, mouse->RayDirection, wpt, tRay);
            const float r = std::clamp(tRay * 0.045f, 0.35f, 2.5f);
            if (dist <= r && dist < bestErr) {
                bestErr = dist;
                hitIdx = i;
            }
        }
        if (hitIdx != UINT32_MAX) {
            ToolState.SelectedBoundaryIdx = hitIdx;
            ToolState.DraggingBoundaryPoint = true;
            EnsureWaterUndoAnchor(kWaterCompLake, sceneId, selectedEntityUUID, lakeComp);
            return true;
        }
    }

    if (ToolState.DraggingBoundaryPoint && mouse->LeftDown && ToolState.SelectedBoundaryIdx < ptCount) {
        float hitPos[3]{};
        if (RaycastWaterPlaneOrScene(sceneId, *mouse, waterPlaneY, hitPos)) {
            float curXZ[2]{}, sw = 2.0f;
            if (kite_water_lake_get_point(lakeComp, ToolState.SelectedBoundaryIdx, curXZ, &sw)) {
                const float nextXZ[2]{hitPos[0] - xf.Position[0], hitPos[2] - xf.Position[2]};
                (void)kite_water_lake_set_point(lakeComp, ToolState.SelectedBoundaryIdx, nextXZ, sw);
            }
        }
        return true;
    }

    if (ToolState.DraggingBoundaryPoint && mouse->LeftReleased) {
        ToolState.DraggingBoundaryPoint = false;
        const std::string after = CaptureWaterSnapshot(kWaterCompLake, lakeComp);
        PushWaterUndoSnapshot(
            kWaterCompLake, sceneId, selectedEntityUUID, "Move Lake Point", ToolState.UndoAnchor.Snapshot, after);
        ToolState.UndoAnchor.Snapshot = after;
        return true;
    }

    if ((mouse->KeyFlags & Kite::SDK::kViewportKeyFlagDeletePressed) != 0u &&
        ToolState.SelectedBoundaryIdx < ptCount && ptCount > 3u) {
        const std::string before = CaptureWaterSnapshot(kWaterCompLake, lakeComp);
        if (kite_water_lake_remove_point(lakeComp, ToolState.SelectedBoundaryIdx)) {
            ToolState.SelectedBoundaryIdx = UINT32_MAX;
            const std::string after = CaptureWaterSnapshot(kWaterCompLake, lakeComp);
            PushWaterUndoSnapshot(kWaterCompLake, sceneId, selectedEntityUUID, "Delete Lake Point", before, after);
            return true;
        }
    }

    return false;
}

void WaterToolOnDrawOverlay(void*,
                            std::uint64_t sceneId,
                            std::uint64_t selectedEntityUUID,
                            const Kite::SDK::ViewportMouseStatePOD* mouse) {
    if (!ViewportToolsSvc || sceneId == 0ull) return;

    void* lakeComp = LookupLakeComp(sceneId, selectedEntityUUID);
    if (lakeComp) {
        WaterLakeParamsPOD lakeParams{};
        if (kite_water_lake_get(lakeComp, &lakeParams)) {
            Kite::SDK::Transform xf{};
            GetEntityWorldTransform(sceneId, selectedEntityUUID, xf);
            const float y = static_cast<float>(lakeParams.ElevationY) + xf.Position[1];
            const std::uint32_t ptCount = kite_water_lake_get_point_count(lakeComp);
            if (ptCount >= 2u && ViewportToolsSvc->DrawOverlayLines) {
                std::vector<Kite::SDK::DebugLineDesc> lines;
                lines.reserve(ptCount);
                for (std::uint32_t i = 0u; i < ptCount; ++i) {
                    float a[2]{}, b[2]{};
                    (void)kite_water_lake_get_point(lakeComp, i, a, nullptr);
                    (void)kite_water_lake_get_point(lakeComp, (i + 1u) % ptCount, b, nullptr);
                    Kite::SDK::DebugLineDesc l{};
                    l.From[0] = xf.Position[0] + a[0]; l.From[1] = y + 0.05f; l.From[2] = xf.Position[2] + a[1];
                    l.To[0]   = xf.Position[0] + b[0]; l.To[1]   = y + 0.05f; l.To[2]   = xf.Position[2] + b[1];
                    l.Color[0] = 0.15f; l.Color[1] = 0.85f; l.Color[2] = 0.98f; l.Color[3] = 1.0f;
                    l.DepthTest = 0u;
                    lines.push_back(l);
                }
                ViewportToolsSvc->DrawOverlayLines(
                    ViewportToolsSvc->User, EditorOwner, sceneId, lines.data(), static_cast<std::uint32_t>(lines.size()));
            }
            if (ViewportToolsSvc->DrawGizmoHandle) {
                for (std::uint32_t i = 0u; i < ptCount; ++i) {
                    float xz[2]{};
                    if (!kite_water_lake_get_point(lakeComp, i, xz, nullptr)) continue;
                    const float wp[3]{xf.Position[0] + xz[0], y + 0.05f, xf.Position[2] + xz[1]};
                    const bool sel = (i == ToolState.SelectedBoundaryIdx);
                    const float col[4]{sel ? 1.0f : 0.15f, sel ? 0.78f : 0.88f, sel ? 0.2f : 1.0f, 1.0f};
                    ViewportToolsSvc->DrawGizmoHandle(ViewportToolsSvc->User, EditorOwner, sceneId, wp, sel ? 0.35f : 0.25f, col, 0u);
                }
            }
        }
    }

    if (ToolState.Mode == WaterToolMode::WakeImpulseBrush && mouse && mouse->Hovered &&
        ViewportToolsSvc->DrawBrushDecalRing) {
        float hitPos[3]{};
        if (RaycastWaterPlaneOrScene(sceneId, *mouse, 0.0f, hitPos)) {
            const float up[3]{0.0f, 1.0f, 0.0f};
            const float col[4]{0.2f, 0.9f, 1.0f, 0.9f};
            ViewportToolsSvc->DrawBrushDecalRing(
                ViewportToolsSvc->User, EditorOwner, sceneId, hitPos, up,
                ToolState.WakeBrushRadius * 0.75f, ToolState.WakeBrushRadius, col);
        }
    }
}

void DrawWaterToolPanel(void*, const Kite::SDK::EditorPanelContextPOD* ctx) {
    if (!PanelSvc || !EditorSvc || !ctx) return;
    static const char* const kModeLabels[] = {"Select", "Add Point", "Wake Brush"};
    std::int32_t mode = static_cast<std::int32_t>(ToolState.Mode);
    if (PanelSvc->SegmentedButtons &&
        PanelSvc->SegmentedButtons(PanelSvc->User, EditorOwner, "##WaterToolMode", &mode, kModeLabels, 3u, 1u)) {
        ToolState.Mode = static_cast<WaterToolMode>(std::clamp(mode, 0, 2));
    }

    if (ToolState.Mode == WaterToolMode::WakeImpulseBrush && PanelSvc->CompactSliderFloat) {
        (void)PanelSvc->CompactSliderFloat(PanelSvc->User, EditorOwner, "Radius", &ToolState.WakeBrushRadius, 0.25f, 12.0f, 84.0f, "%.1fm");
        (void)PanelSvc->CompactSliderFloat(PanelSvc->User, EditorOwner, "Force", &ToolState.WakeBrushStrength, 0.1f, 8.0f, 84.0f, "%.1f");
    }

    std::uint32_t presetKind = 0u;
    if (void* bodyComp = LookupWaterBodyForPresets(ctx->ActiveSceneId, ctx->SelectedEntityUUID, presetKind)) {
        if (PanelSvc->Separator) PanelSvc->Separator(PanelSvc->User, EditorOwner);
        static const char* const kPresets[] = {"Calm Lake", "Open Ocean", "Rapid River", "Swamp"};
        for (std::uint32_t i = 0u; i < 4u; ++i) {
            if (PanelSvc->Button && PanelSvc->Button(PanelSvc->User, EditorOwner, kPresets[i])) {
                const std::string before = CaptureWaterSnapshot(presetKind, bodyComp);
                if (kite_water_apply_preset(presetKind, bodyComp, i)) {
                    const std::string after = CaptureWaterSnapshot(presetKind, bodyComp);
                    PushWaterUndoSnapshot(presetKind, ctx->ActiveSceneId, ctx->SelectedEntityUUID, "Apply Water Preset", before, after);
                }
            }
        }
    }
}

void OnWaterToolPanelActivated(void*, const Kite::SDK::EditorPanelContextPOD*) {
    ToolState.DraggingBoundaryPoint = false;
}

void OnWaterToolPanelDeactivated(void*, const Kite::SDK::EditorPanelContextPOD*) {
    ToolState.DraggingBoundaryPoint = false;
}

} // namespace KiteWater::Editor
