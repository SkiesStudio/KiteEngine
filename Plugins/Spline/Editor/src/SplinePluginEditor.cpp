#include <Kite/PluginSDK.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#if defined(_WIN32)
#define MODULE_IMPORT extern "C" __declspec(dllimport)
#else
#define MODULE_IMPORT extern "C"
#endif

MODULE_IMPORT float* kite_spline_width(void*) noexcept;
MODULE_IMPORT float* kite_spline_step(void*) noexcept;
MODULE_IMPORT void kite_spline_notify_modified(void*) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_get_point_count(void*) noexcept;
MODULE_IMPORT bool kite_spline_get_point(void*, std::uint32_t, float*, float*, float*, float*, float*) noexcept;
MODULE_IMPORT bool kite_spline_set_point(void*, std::uint32_t, const float*, const float*, const float*, float, float) noexcept;
MODULE_IMPORT bool kite_spline_insert_point(void*, std::uint32_t, const float*) noexcept;
MODULE_IMPORT bool kite_spline_remove_point(void*, std::uint32_t) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_get_mode(void*) noexcept;
MODULE_IMPORT void kite_spline_set_mode(void*, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_spline_get_closed(void*) noexcept;
MODULE_IMPORT void kite_spline_set_closed(void*, bool) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_get_profile(void*) noexcept;
MODULE_IMPORT void kite_spline_set_profile(void*, std::uint32_t) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_get_deformer_mesh(void*, char*, std::uint32_t) noexcept;
MODULE_IMPORT void kite_spline_set_deformer_mesh(void*, const char*) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_serialize_snapshot(void*, char*, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_spline_apply_snapshot(void*, const char*, std::uint32_t) noexcept;
MODULE_IMPORT std::uint8_t kite_junction_get_topology(const void*) noexcept;
MODULE_IMPORT bool kite_junction_set_topology(void*, std::uint8_t) noexcept;
MODULE_IMPORT float* kite_junction_fillet_ptr(void*) noexcept;
MODULE_IMPORT float* kite_junction_island_ptr(void*) noexcept;
MODULE_IMPORT void kite_junction_rebuild_now(void*) noexcept;
MODULE_IMPORT float* kite_water_width_ptr(void*) noexcept;
MODULE_IMPORT float* kite_water_depth_ptr(void*) noexcept;
MODULE_IMPORT float* kite_water_flow_speed_ptr(void*) noexcept;
MODULE_IMPORT float* kite_water_buoyancy_ptr(void*) noexcept;
MODULE_IMPORT float* kite_water_drag_ptr(void*) noexcept;
MODULE_IMPORT void kite_water_rebuild_now(void*) noexcept;

namespace {

const Kite::SDK::EditorServices* editor = nullptr;
const Kite::SDK::RuntimeServices* runtime = nullptr;
const Kite::SDK::EditorViewportToolService* viewportTools = nullptr;
const Kite::SDK::WorldQueryService* worldQuery = nullptr;
std::uint64_t g_EditorOwner = 0u;

struct SplineEditorToolState {
    std::uint32_t SelectedPoint = 0u;
    std::uint8_t SnapToTerrain = 0u;
    bool Dragging = false;
    float DragPlaneY = 0.0f;
    std::string DragStartSnapshot;
} g_ToolState{};

std::string CaptureSnapshot(void* comp) {
    if (!comp) return {};
    const std::uint32_t needed = kite_spline_serialize_snapshot(comp, nullptr, 0u);
    if (needed == 0u) return {};
    std::string buf(needed + 1u, '\0');
    kite_spline_serialize_snapshot(comp, buf.data(), needed + 1u);
    buf.resize(needed);
    return buf;
}

struct SplineUndoPayload {
    std::uint64_t SceneId = 0u;
    std::uint64_t EntityId = 0u;
    std::string Before;
    std::string After;
};

void PushUndoSnapshot(std::uint64_t sceneId,
                      std::uint64_t entityId,
                      const char* label,
                      std::string before,
                      std::string after) {
    if (!viewportTools || !viewportTools->PushPluginUndoCommand || before.empty() || after.empty() || before == after) {
        return;
    }
    auto* payload = new SplineUndoPayload{sceneId, entityId, std::move(before), std::move(after)};
    Kite::SDK::PluginUndoCallbacksPOD cb{};
    cb.StructSize = sizeof(cb);
    cb.Version = Kite::SDK::Version;
    cb.Data = payload;
    cb.EstimatedBytes = static_cast<std::uint32_t>(payload->Before.size() + payload->After.size() + sizeof(SplineUndoPayload));
    cb.Undo = [](void* d) -> bool {
        auto* p = static_cast<SplineUndoPayload*>(d);
        if (!p || !runtime || !runtime->GetComponent || g_EditorOwner == 0u) return false;
        void* comp = runtime->GetComponent(runtime->User, g_EditorOwner, {p->SceneId, p->EntityId}, "kite.spline/Spline");
        return comp && kite_spline_apply_snapshot(comp, p->Before.data(), static_cast<std::uint32_t>(p->Before.size()));
    };
    cb.Redo = [](void* d) -> bool {
        auto* p = static_cast<SplineUndoPayload*>(d);
        if (!p || !runtime || !runtime->GetComponent || g_EditorOwner == 0u) return false;
        void* comp = runtime->GetComponent(runtime->User, g_EditorOwner, {p->SceneId, p->EntityId}, "kite.spline/Spline");
        return comp && kite_spline_apply_snapshot(comp, p->After.data(), static_cast<std::uint32_t>(p->After.size()));
    };
    cb.Destroy = [](void* d) {
        delete static_cast<SplineUndoPayload*>(d);
    };
    if (viewportTools->PushPluginUndoCommand(viewportTools->User, g_EditorOwner, sceneId, label, &cb) !=
        Kite::SDK::EditorViewportToolStatus::Ok) {
        // Not available (e.g. outside transaction history scope); Destroy not registered
        delete payload;
    }
}

void SnapPointToTerrainWorld(std::uint64_t sceneId, float inOutWorld3[3]) {
    if (!worldQuery || !worldQuery->SampleTerrainSurface || g_EditorOwner == 0u) return;
    Kite::SDK::WorldTerrainSamplePOD sample{};
    sample.StructSize = sizeof(sample);
    sample.Version = Kite::SDK::Version;
    if (worldQuery->SampleTerrainSurface(worldQuery->User, g_EditorOwner, sceneId, inOutWorld3[0], inOutWorld3[2], &sample) ==
            Kite::SDK::WorldQueryStatus::Ok &&
        sample.Valid && !sample.IsHole && std::isfinite(sample.Height)) {
        inOutWorld3[1] = sample.Height;
    }
}

void GetEntityWorldTransform(std::uint64_t sceneId, std::uint64_t entityId, Kite::SDK::Transform& outXf) {
    outXf = {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}};
    if (runtime && runtime->GetTransform && g_EditorOwner != 0u) {
        (void)runtime->GetTransform(runtime->User, g_EditorOwner, {sceneId, entityId}, &outXf);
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

float DistanceRayToPoint(const float origin[3], const float dir[3], const float pt[3], float& outT) {
    const float ox = pt[0] - origin[0], oy = pt[1] - origin[1], oz = pt[2] - origin[2];
    outT = ox * dir[0] + oy * dir[1] + oz * dir[2];
    if (outT < 0.0f) return 1e20f;
    const float cx = origin[0] + dir[0] * outT - pt[0];
    const float cy = origin[1] + dir[1] * outT - pt[1];
    const float cz = origin[2] + dir[2] * outT - pt[2];
    return std::sqrt(cx * cx + cy * cy + cz * cz);
}

void* FindSelectedSplineComponent(std::uint64_t sceneId, std::uint64_t selectedEntityUUID) {
    if (!runtime || !runtime->GetComponent || g_EditorOwner == 0u || sceneId == 0u || selectedEntityUUID == 0u) {
        return nullptr;
    }
    return runtime->GetComponent(runtime->User, g_EditorOwner, {sceneId, selectedEntityUUID}, "kite.spline/Spline");
}

bool ToolIsActive(void*, std::uint64_t sceneId, std::uint64_t selectedEntityUUID) {
    return FindSelectedSplineComponent(sceneId, selectedEntityUUID) != nullptr;
}

bool ToolWantsCapture(void*, std::uint64_t, const Kite::SDK::ViewportMouseStatePOD* mouse) {
    return g_ToolState.Dragging || (mouse && mouse->ShiftHeld && mouse->LeftPressed);
}

bool ToolOnViewportEvent(void*,
                         std::uint64_t sceneId,
                         std::uint64_t selectedEntityUUID,
                         const Kite::SDK::ViewportMouseStatePOD* mouse) {
    if (!mouse) return false;
    void* comp = FindSelectedSplineComponent(sceneId, selectedEntityUUID);
    if (!comp) {
        g_ToolState.Dragging = false;
        return false;
    }

    Kite::SDK::Transform entityXf{};
    GetEntityWorldTransform(sceneId, selectedEntityUUID, entityXf);
    const std::uint32_t count = kite_spline_get_point_count(comp);

    if (mouse->LeftPressed != 0u) {
        if (mouse->ShiftHeld != 0u && viewportTools && viewportTools->RaycastViewport) {
            Kite::SDK::ViewportRayHitPOD hit{};
            if (viewportTools->RaycastViewport(
                    viewportTools->User, g_EditorOwner, sceneId,
                    mouse->RayOrigin, mouse->RayDirection, 5000.0f, &hit) ==
                    Kite::SDK::EditorViewportToolStatus::Ok &&
                hit.Hit) {
                if (g_ToolState.SnapToTerrain != 0u) {
                    SnapPointToTerrainWorld(sceneId, hit.Position);
                }
                float localPt[3]{};
                WorldToLocal(entityXf, hit.Position, localPt);
                const std::string before = CaptureSnapshot(comp);
                if (kite_spline_insert_point(comp, count, localPt)) {
                    g_ToolState.SelectedPoint = count;
                    kite_spline_notify_modified(comp);
                    PushUndoSnapshot(sceneId, selectedEntityUUID, "Spline Add Point", before, CaptureSnapshot(comp));
                    return true;
                }
            }
            return false;
        }

        // Control point handle picking
        std::uint32_t hitIdx = UINT32_MAX;
        float bestErr = 1e20f;
        float hitPlaneY = 0.0f;
        for (std::uint32_t i = 0u; i < count; ++i) {
            float localPt[3]{};
            if (!kite_spline_get_point(comp, i, localPt, nullptr, nullptr, nullptr, nullptr)) continue;
            float worldPt[3]{};
            LocalToWorld(entityXf, localPt, worldPt);
            float tRay = 0.0f;
            const float distToRay = DistanceRayToPoint(mouse->RayOrigin, mouse->RayDirection, worldPt, tRay);
            const float pickRadius = std::clamp(tRay * 0.045f, 0.35f, 2.5f);
            if (distToRay <= pickRadius && distToRay < bestErr) {
                bestErr = distToRay;
                hitIdx = i;
                hitPlaneY = worldPt[1];
            }
        }
        if (hitIdx != UINT32_MAX) {
            g_ToolState.SelectedPoint = hitIdx;
            g_ToolState.Dragging = true;
            g_ToolState.DragPlaneY = hitPlaneY;
            g_ToolState.DragStartSnapshot = CaptureSnapshot(comp);
            return true;
        }
    }

    if (g_ToolState.Dragging && mouse->LeftDown != 0u && g_ToolState.SelectedPoint < count) {
        const float dy = mouse->RayDirection[1];
        if (std::abs(dy) > 1e-5f) {
            const float t = (g_ToolState.DragPlaneY - mouse->RayOrigin[1]) / dy;
            if (t > 0.0f && t < 5000.0f) {
                float worldPt[3]{
                    mouse->RayOrigin[0] + mouse->RayDirection[0] * t,
                    g_ToolState.DragPlaneY,
                    mouse->RayOrigin[2] + mouse->RayDirection[2] * t
                };
                if (g_ToolState.SnapToTerrain != 0u) {
                    SnapPointToTerrainWorld(sceneId, worldPt);
                }
                float localPt[3]{};
                WorldToLocal(entityXf, worldPt, localPt);
                kite_spline_set_point(comp, g_ToolState.SelectedPoint, localPt, nullptr, nullptr, -1.0f, std::numeric_limits<float>::quiet_NaN());
                kite_spline_notify_modified(comp);
            }
        }
        return true;
    }

    if (g_ToolState.Dragging && mouse->LeftReleased != 0u) {
        g_ToolState.Dragging = false;
        const std::string after = CaptureSnapshot(comp);
        PushUndoSnapshot(sceneId, selectedEntityUUID, "Move Spline Point", std::move(g_ToolState.DragStartSnapshot), after);
        g_ToolState.DragStartSnapshot.clear();
        return true;
    }

    return false;
}

void ToolOnDrawOverlay(void*,
                       std::uint64_t sceneId,
                       std::uint64_t selectedEntityUUID,
                       const Kite::SDK::ViewportMouseStatePOD*) {
    if (!viewportTools || !viewportTools->DrawGizmoHandle) return;
    void* comp = FindSelectedSplineComponent(sceneId, selectedEntityUUID);
    if (!comp) return;

    Kite::SDK::Transform entityXf{};
    GetEntityWorldTransform(sceneId, selectedEntityUUID, entityXf);
    const std::uint32_t count = kite_spline_get_point_count(comp);
    const std::uint32_t mode = kite_spline_get_mode(comp);

    for (std::uint32_t i = 0u; i < count; ++i) {
        float localPt[3]{}, tin[3]{}, tout[3]{};
        if (!kite_spline_get_point(comp, i, localPt, tin, tout, nullptr, nullptr)) continue;
        float worldPt[3]{};
        LocalToWorld(entityXf, localPt, worldPt);
        const bool selected = (i == g_ToolState.SelectedPoint);
        const float colSel[4]{1.0f, 0.85f, 0.15f, 1.0f};
        const float colNorm[4]{0.2f, 0.85f, 1.0f, 1.0f};
        viewportTools->DrawGizmoHandle(viewportTools->User, g_EditorOwner, sceneId, worldPt,
                                       selected ? 0.45f : 0.3f, selected ? colSel : colNorm, 0u);

        if (selected && (mode == 2u || mode == 3u)) {
            float localIn[3]{localPt[0] + tin[0], localPt[1] + tin[1], localPt[2] + tin[2]};
            float localOut[3]{localPt[0] + tout[0], localPt[1] + tout[1], localPt[2] + tout[2]};
            float wIn[3]{}, wOut[3]{};
            LocalToWorld(entityXf, localIn, wIn);
            LocalToWorld(entityXf, localOut, wOut);
            const float colTan[4]{0.95f, 0.4f, 0.9f, 1.0f};
            viewportTools->DrawGizmoHandle(viewportTools->User, g_EditorOwner, sceneId, wIn, 0.2f, colTan, 2u);
            viewportTools->DrawGizmoHandle(viewportTools->User, g_EditorOwner, sceneId, wOut, 0.2f, colTan, 2u);
        }
    }
}

void Draw(void*, Kite::SDK::EntityRef entity, void* value) {
    if (!editor || !value) return;
    editor->Text(editor->User, "Native Spline v2 (Shift+Click viewport to append)");
    bool modified = false;
    const std::string before = CaptureSnapshot(value);

    if (editor->DragFloat(editor->User, "Default width", kite_spline_width(value), 0.1f)) modified = true;
    if (editor->DragFloat(editor->User, "Step distance", kite_spline_step(value), 0.05f)) modified = true;

    if (viewportTools) {
        static const char* kModes[] = {"Linear", "CatmullRom", "CubicBezier", "Hermite"};
        std::int32_t mode = static_cast<std::int32_t>(kite_spline_get_mode(value));
        if (viewportTools->Combo && viewportTools->Combo(viewportTools->User, g_EditorOwner, "Interpolation", &mode, kModes, 4u)) {
            kite_spline_set_mode(value, static_cast<std::uint32_t>(mode));
            modified = true;
        }

        std::uint8_t closed = kite_spline_get_closed(value) ? 1u : 0u;
        if (viewportTools->Checkbox && viewportTools->Checkbox(viewportTools->User, g_EditorOwner, "Closed Loop", &closed)) {
            kite_spline_set_closed(value, closed != 0u);
            modified = true;
        }

        static const char* kProfiles[] = {"FlatRoad", "CrownedRoadWithCurbs", "TrenchChannel", "CustomPolyline"};
        std::int32_t prof = static_cast<std::int32_t>(kite_spline_get_profile(value));
        if (viewportTools->Combo && viewportTools->Combo(viewportTools->User, g_EditorOwner, "Profile", &prof, kProfiles, 4u)) {
            kite_spline_set_profile(value, static_cast<std::uint32_t>(prof));
            modified = true;
        }

        if (viewportTools->Checkbox) {
            viewportTools->Checkbox(viewportTools->User, g_EditorOwner, "Snap to Terrain", &g_ToolState.SnapToTerrain);
        }

        char meshBuf[256]{};
        kite_spline_get_deformer_mesh(value, meshBuf, sizeof(meshBuf));
        if (viewportTools->AssetPicker &&
            viewportTools->AssetPicker(viewportTools->User, g_EditorOwner, "Deformer Mesh", meshBuf, sizeof(meshBuf), ".kite,.kitebin")) {
            kite_spline_set_deformer_mesh(value, meshBuf);
            modified = true;
        }

        const std::uint32_t count = kite_spline_get_point_count(value);
        if (count > 0u) {
            if (g_ToolState.SelectedPoint >= count) g_ToolState.SelectedPoint = count - 1u;
            float pos[3]{}, tin[3]{}, tout[3]{};
            float width = 8.0f, roll = 0.0f;
            if (kite_spline_get_point(value, g_ToolState.SelectedPoint, pos, tin, tout, &width, &roll)) {
                bool ptChanged = false;
                if (viewportTools->DragVec3 &&
                    viewportTools->DragVec3(viewportTools->User, g_EditorOwner, "Point Pos", pos, 0.1f)) {
                    ptChanged = true;
                }
                if (mode >= 2 && viewportTools->DragVec3 &&
                    viewportTools->DragVec3(viewportTools->User, g_EditorOwner, "Tangent Out", tout, 0.1f)) {
                    ptChanged = true;
                }
                if (viewportTools->SliderFloat &&
                    viewportTools->SliderFloat(viewportTools->User, g_EditorOwner, "Point Roll (deg)", &roll, -60.0f, 60.0f)) {
                    ptChanged = true;
                }
                if (editor->DragFloat(editor->User, "Point Width", &width, 0.1f)) {
                    ptChanged = true;
                }
                if (ptChanged) {
                    kite_spline_set_point(value, g_ToolState.SelectedPoint, pos, tin, tout, width, roll);
                    modified = true;
                }
            }
        }
    }

    if (editor->Button(editor->User, "Add Point")) {
        const std::uint32_t count = kite_spline_get_point_count(value);
        float lastPos[3]{0.0f, 0.0f, 0.0f};
        if (count > 0u) kite_spline_get_point(value, count - 1u, lastPos, nullptr, nullptr, nullptr, nullptr);
        lastPos[0] += 5.0f;
        if (kite_spline_insert_point(value, count, lastPos)) {
            g_ToolState.SelectedPoint = count;
            modified = true;
        }
    }

    if (editor->Button(editor->User, "Snap Points to Terrain")) {
        Kite::SDK::Transform xf{};
        GetEntityWorldTransform(entity.Scene, entity.Entity, xf);
        const std::uint32_t count = kite_spline_get_point_count(value);
        for (std::uint32_t i = 0u; i < count; ++i) {
            float localPt[3]{}, worldPt[3]{};
            if (kite_spline_get_point(value, i, localPt, nullptr, nullptr, nullptr, nullptr)) {
                LocalToWorld(xf, localPt, worldPt);
                SnapPointToTerrainWorld(entity.Scene, worldPt);
                WorldToLocal(xf, worldPt, localPt);
                kite_spline_set_point(value, i, localPt, nullptr, nullptr, -1.0f, std::numeric_limits<float>::quiet_NaN());
                modified = true;
            }
        }
    }

    if (modified) {
        kite_spline_notify_modified(value);
        PushUndoSnapshot(entity.Scene, entity.Entity, "Edit Spline", before, CaptureSnapshot(value));
    }
}

void DrawJunction(void*, Kite::SDK::EntityRef, void* value) {
    if (!editor || !value) return;
    editor->Text(editor->User, "Road Junction (T / X / Y / Roundabout)");
    bool changed = false;
    if (viewportTools && viewportTools->Combo) {
        static const char* kTopos[] = {"T-Junction", "X-Junction", "Y-Junction", "Roundabout"};
        std::int32_t topo = static_cast<std::int32_t>(kite_junction_get_topology(value));
        if (viewportTools->Combo(viewportTools->User, g_EditorOwner, "Topology", &topo, kTopos, 4u)) {
            changed |= kite_junction_set_topology(value, static_cast<std::uint8_t>(std::clamp(topo, 0, 3)));
        }
    }
    if (float* fillet = kite_junction_fillet_ptr(value)) {
        changed |= editor->DragFloat(editor->User, "Fillet Radius", fillet, 0.1f);
    }
    if (float* island = kite_junction_island_ptr(value)) {
        changed |= editor->DragFloat(editor->User, "Inner Island Radius", island, 0.1f);
    }
    if (changed || (editor->Button && editor->Button(editor->User, "Rebuild Junction"))) {
        kite_junction_rebuild_now(value);
    }
}

void DrawWaterRibbon(void*, Kite::SDK::EntityRef, void* value) {
    if (!editor || !value) return;
    editor->Text(editor->User, "Spline Water Ribbon & Buoyancy Volume");
    bool changed = false;
    if (float* w = kite_water_width_ptr(value)) changed |= editor->DragFloat(editor->User, "Override Width", w, 0.2f);
    if (float* d = kite_water_depth_ptr(value)) changed |= editor->DragFloat(editor->User, "Water Depth", d, 0.1f);
    if (float* s = kite_water_flow_speed_ptr(value)) changed |= editor->DragFloat(editor->User, "Flow Speed", s, 0.1f);
    if (float* b = kite_water_buoyancy_ptr(value)) changed |= editor->DragFloat(editor->User, "Buoyancy Density", b, 10.0f);
    if (float* dr = kite_water_drag_ptr(value)) changed |= editor->DragFloat(editor->User, "Drag Coeff", dr, 0.05f);
    if (changed || (editor->Button && editor->Button(editor->User, "Rebuild Water Ribbon"))) {
        kite_water_rebuild_now(value);
    }
}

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
        if (!editor->RegisterInspector(editor->User, g_EditorOwner, "kite.spline/Spline", Draw, nullptr)) {
            return false;
        }
        if (!editor->RegisterInspector(editor->User, g_EditorOwner, "kite.spline/Junction", DrawJunction, nullptr)) {
            return false;
        }
        if (!editor->RegisterInspector(editor->User, g_EditorOwner, "kite.spline/WaterRibbon", DrawWaterRibbon, nullptr)) {
            return false;
        }

        runtime = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        viewportTools = static_cast<const Kite::SDK::EditorViewportToolService*>(
            host->get_service(host->user_data, Kite::SDK::EditorViewportToolServiceId, sizeof(Kite::SDK::EditorViewportToolService)));
        worldQuery = static_cast<const Kite::SDK::WorldQueryService*>(
            host->get_service(host->user_data, Kite::SDK::WorldQueryServiceId, sizeof(Kite::SDK::WorldQueryService)));

        if (viewportTools && viewportTools->RegisterViewportTool) {
            Kite::SDK::ViewportToolCallbacksPOD tool{};
            tool.StructSize = sizeof(tool);
            tool.Version = Kite::SDK::Version;
            tool.ToolId = "kite.spline/SplineEditTool";
            tool.DisplayName = "Spline Editor Tool";
            tool.IsActive = &ToolIsActive;
            tool.WantsCapture = &ToolWantsCapture;
            tool.OnViewportEvent = &ToolOnViewportEvent;
            tool.OnDrawOverlay = &ToolOnDrawOverlay;
            viewportTools->RegisterViewportTool(viewportTools->User, g_EditorOwner, &tool);
        }
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    if (viewportTools && viewportTools->UnregisterViewportTool && g_EditorOwner != 0u) {
        viewportTools->UnregisterViewportTool(viewportTools->User, g_EditorOwner, "kite.spline/SplineEditTool");
    }
    g_ToolState = {};
    worldQuery = nullptr;
    viewportTools = nullptr;
    runtime = nullptr;
    editor = nullptr;
    g_EditorOwner = 0u;
}
