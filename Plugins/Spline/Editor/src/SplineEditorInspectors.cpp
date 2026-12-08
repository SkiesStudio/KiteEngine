#include "SplineEditorInternal.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace KiteSpline::Editor {
namespace {

bool DragOptionalFloat(const char* label, float* ptr, float speed) {
    return (ptr && EditorSvc && EditorSvc->DragFloat) ? EditorSvc->DragFloat(EditorSvc->User, label, ptr, speed) : false;
}

bool PickerField(const char* label, std::uint32_t (*getter)(const void*, char*, std::uint32_t),
                 void (*setter)(void*, const char*), void* value, const char* extFilter) {
    if (!ViewportToolsSvc || !ViewportToolsSvc->AssetPicker) return false;
    char buf[256]{};
    (void)getter(value, buf, sizeof(buf));
    if (ViewportToolsSvc->AssetPicker(ViewportToolsSvc->User, EditorOwner, label, buf, sizeof(buf), extFilter)) {
        setter(value, buf);
        return true;
    }
    return false;
}

} // namespace

void DrawSplineInspector(void*, Kite::SDK::EntityRef entity, void* value) {
    if (!EditorSvc || !value) return;
    EditorSvc->Text(EditorSvc->User, "Spline System 2.0 (v3)");
    const std::string before = EnsureUndoAnchor(entity.Scene, entity.Entity, value);
    bool modified = false;

    modified |= DragOptionalFloat("Default width", kite_spline_width(value), 0.1f);
    modified |= DragOptionalFloat("Step distance", kite_spline_step(value), 0.05f);

    const bool closedLoop = kite_spline_get_closed(value);
    static const char* const kProfiles[] = {"FlatRoad", "CrownedRoadWithCurbs", "TrenchChannel", "CustomPolyline"};
    const std::uint32_t profIdx = std::min<std::uint32_t>(kite_spline_get_profile(value), 3u);
    char infoBuf[128]{};
    std::snprintf(infoBuf, sizeof(infoBuf), "Points: %u | Closed: %s | Profile: %s",
                  kite_spline_get_point_count(value), closedLoop ? "Yes" : "No", kProfiles[profIdx]);
    EditorSvc->Text(EditorSvc->User, infoBuf);

    if (PanelSvc && PanelSvc->SetActiveMode && EditorOwner != 0u &&
        EditorSvc->Button && EditorSvc->Button(EditorSvc->User, "Open Spline Edit Mode")) {
        PanelSvc->SetActiveMode(PanelSvc->User, EditorOwner, kSplinePanelId);
    }

    if (ViewportToolsSvc) {
        static const char* kModes[] = {"Linear", "CatmullRom", "CubicBezier", "Hermite"};
        std::int32_t mode = static_cast<std::int32_t>(kite_spline_get_mode(value));
        if (ViewportToolsSvc->Combo &&
            ViewportToolsSvc->Combo(ViewportToolsSvc->User, EditorOwner, "Interpolation", &mode, kModes, 4u)) {
            kite_spline_set_mode(value, static_cast<std::uint32_t>(mode));
            modified = true;
        }
        std::uint8_t closed = closedLoop ? 1u : 0u;
        if (ViewportToolsSvc->Checkbox &&
            ViewportToolsSvc->Checkbox(ViewportToolsSvc->User, EditorOwner, "Closed Loop", &closed)) {
            kite_spline_set_closed(value, closed != 0u);
            modified = true;
        }
        std::int32_t prof = static_cast<std::int32_t>(profIdx);
        if (ViewportToolsSvc->Combo &&
            ViewportToolsSvc->Combo(ViewportToolsSvc->User, EditorOwner, "Profile", &prof, kProfiles, 4u)) {
            kite_spline_set_profile(value, static_cast<std::uint32_t>(prof));
            modified = true;
        }

        static const char* kSnapModes[] = {"Off", "Terrain", "AnySurface"};
        std::int32_t snapIdx = static_cast<std::int32_t>(ToolState.SnapMode);
        if (ViewportToolsSvc->Combo &&
            ViewportToolsSvc->Combo(ViewportToolsSvc->User, EditorOwner, "Surface Snap", &snapIdx, kSnapModes, 3u)) {
            ToolState.SnapMode = static_cast<SurfaceSnapMode>(std::clamp(snapIdx, 0, 2));
        }

        static const char* kAxes[] = {"-Z", "+Z", "+X", "-X", "+Y", "-Y"};
        std::int32_t fwdAxis = static_cast<std::int32_t>(kite_spline_get_forward_axis(value));
        if (ViewportToolsSvc->Combo &&
            ViewportToolsSvc->Combo(ViewportToolsSvc->User, EditorOwner, "Forward Axis", &fwdAxis, kAxes, 6u)) {
            kite_spline_set_forward_axis(value, static_cast<std::uint32_t>(std::clamp(fwdAxis, 0, 5)));
            modified = true;
        }

        modified |= PickerField("Material", &kite_spline_get_material, &kite_spline_set_material, value, ".kiteasset,.kitemat");

        if (ViewportToolsSvc->SliderFloat) {
            if (float* tension = kite_spline_tension_ptr(value)) {
                modified |= ViewportToolsSvc->SliderFloat(ViewportToolsSvc->User, EditorOwner, "Catmull Tension", tension, 0.0f, 1.0f);
            }
        }

        std::uint32_t flags = kite_spline_get_bool_flags(value);
        auto flagBox = [&](const char* label, std::uint32_t bit) {
            if (!ViewportToolsSvc->Checkbox) return;
            std::uint8_t v = (flags & (1u << bit)) ? 1u : 0u;
            if (ViewportToolsSvc->Checkbox(ViewportToolsSvc->User, EditorOwner, label, &v)) {
                if (v) flags |= (1u << bit);
                else flags &= ~(1u << bit);
                kite_spline_set_bool_flags(value, flags);
                modified = true;
            }
        };
        flagBox("Enable Extrusion", 0u);
        flagBox("Generate Collider", 1u);
        flagBox("Export Nav Road", 2u);
        flagBox("Start Cap", 3u);
        flagBox("End Cap", 4u);

        modified |= DragOptionalFloat("UV Tile Length", kite_spline_uv_tile_ptr(value), 0.1f);
        modified |= DragOptionalFloat("Curvature Tolerance", kite_spline_curvature_tol_ptr(value), 0.002f);
        modified |= DragOptionalFloat("Chunk Length (m)", kite_spline_chunk_length_ptr(value), 1.0f);
        modified |= DragOptionalFloat("Crease Angle (deg)", kite_spline_crease_angle_ptr(value), 0.5f);

        char defBuf[256]{};
        kite_spline_get_deformer_mesh(value, defBuf, sizeof(defBuf));
        if (ViewportToolsSvc->AssetPicker &&
            ViewportToolsSvc->AssetPicker(ViewportToolsSvc->User, EditorOwner, "Deformer Mesh", defBuf, sizeof(defBuf), ".kiteasset,.kite,.kitebin")) {
            kite_spline_set_deformer_mesh(value, defBuf);
            modified = true;
        }
        static const char* kDefAxes[] = {"AutoLongest", "+Z", "-Z", "+X", "-X"};
        std::int32_t defAxis = static_cast<std::int32_t>(kite_spline_get_deformer_axis(value));
        if (ViewportToolsSvc->Combo &&
            ViewportToolsSvc->Combo(ViewportToolsSvc->User, EditorOwner, "Deformer Axis", &defAxis, kDefAxes, 5u)) {
            kite_spline_set_deformer_axis(value, static_cast<std::uint32_t>(std::clamp(defAxis, 0, 4)));
            modified = true;
        }
        modified |= DragOptionalFloat("Deformer Spacing", kite_spline_deformer_spacing_ptr(value), 0.1f);

        const std::uint32_t slotCount = kite_spline_get_material_slot_count(value);
        char slotHdr[64]{};
        std::snprintf(slotHdr, sizeof(slotHdr), "Material Slots: %u", slotCount);
        EditorSvc->Text(EditorSvc->User, slotHdr);
        for (std::uint32_t s = 0u; s < slotCount; ++s) {
            char slotBuf[256]{};
            char lbl[32]{};
            (void)kite_spline_get_material_slot(value, s, slotBuf, sizeof(slotBuf));
            std::snprintf(lbl, sizeof(lbl), "Slot %u", s);
            if (ViewportToolsSvc->AssetPicker &&
                ViewportToolsSvc->AssetPicker(ViewportToolsSvc->User, EditorOwner, lbl, slotBuf, sizeof(slotBuf), ".kiteasset,.kitemat")) {
                (void)kite_spline_set_material_slot(value, s, slotBuf);
                modified = true;
            }
        }
        if (EditorSvc->Button && EditorSvc->Button(EditorSvc->User, "Add Material Slot")) {
            modified |= kite_spline_add_material_slot(value, "");
        }
        if (slotCount > 0u && EditorSvc->Button && EditorSvc->Button(EditorSvc->User, "Remove Last Slot")) {
            modified |= kite_spline_remove_material_slot(value, slotCount - 1u);
        }

        if (profIdx == 3u) {
            const std::uint32_t pCount = kite_spline_get_custom_profile_count(value);
            char pHdr[64]{};
            std::snprintf(pHdr, sizeof(pHdr), "Custom Profile Vertices: %u", pCount);
            EditorSvc->Text(EditorSvc->User, pHdr);
            for (std::uint32_t k = 0u; k < std::min<std::uint32_t>(pCount, 12u); ++k) {
                float px = 0.0f, py = 0.0f, pu = 0.0f;
                std::uint32_t pslot = 0u;
                if (kite_spline_get_custom_profile_vertex(value, k, &px, &py, &pu, &pslot)) {
                    float xyU[3]{px, py, pu};
                    char pLbl[32]{};
                    std::snprintf(pLbl, sizeof(pLbl), "Prof[%u] X/Y/U", k);
                    if (ViewportToolsSvc->DragVec3 &&
                        ViewportToolsSvc->DragVec3(ViewportToolsSvc->User, EditorOwner, pLbl, xyU, 0.05f)) {
                        modified |= kite_spline_set_custom_profile_vertex(value, k, xyU[0], xyU[1], xyU[2], pslot);
                    }
                }
            }
            if (EditorSvc->Button && EditorSvc->Button(EditorSvc->User, "Add Profile Vertex")) {
                modified |= kite_spline_add_custom_profile_vertex(value, 0.0f, 0.0f, 0.5f, 0u);
            }
        }

        const std::uint32_t count = kite_spline_get_point_count(value);
        if (count > 0u) {
            if (ToolState.SelectedPoint >= count) ToolState.SelectedPoint = count - 1u;
            float pos[3]{}, tin[3]{}, tout[3]{};
            float width = 8.0f, roll = 0.0f;
            if (kite_spline_get_point(value, ToolState.SelectedPoint, pos, tin, tout, &width, &roll)) {
                bool ptChanged = false;
                static const char* kKnotModes[] = {"Auto", "Linear", "Mirrored", "Aligned", "Free"};
                std::int32_t kMode = static_cast<std::int32_t>(
                    kite_spline_get_point_tangent_mode(value, ToolState.SelectedPoint));
                if (ViewportToolsSvc->Combo &&
                    ViewportToolsSvc->Combo(ViewportToolsSvc->User, EditorOwner, "Knot Tangent Mode", &kMode, kKnotModes, 5u)) {
                    kite_spline_set_point_tangent_mode(value, ToolState.SelectedPoint, static_cast<std::uint32_t>(std::clamp(kMode, 0, 4)));
                    modified = true;
                }
                if (ViewportToolsSvc->DragVec3 &&
                    ViewportToolsSvc->DragVec3(ViewportToolsSvc->User, EditorOwner, "Point Pos", pos, 0.1f)) {
                    ptChanged = true;
                }
                if (mode >= 2 && ViewportToolsSvc->DragVec3) {
                    if (ViewportToolsSvc->DragVec3(ViewportToolsSvc->User, EditorOwner, "Tangent In", tin, 0.1f)) {
                        kite_spline_set_point_tangent_handle(value, ToolState.SelectedPoint, false, tin);
                        modified = true;
                    }
                    if (ViewportToolsSvc->DragVec3(ViewportToolsSvc->User, EditorOwner, "Tangent Out", tout, 0.1f)) {
                        kite_spline_set_point_tangent_handle(value, ToolState.SelectedPoint, true, tout);
                        modified = true;
                    }
                }
                if (ViewportToolsSvc->SliderFloat &&
                    ViewportToolsSvc->SliderFloat(ViewportToolsSvc->User, EditorOwner, "Point Roll (deg)", &roll, -60.0f, 60.0f)) {
                    ptChanged = true;
                }
                if (EditorSvc->DragFloat(EditorSvc->User, "Point Width", &width, 0.1f)) {
                    ptChanged = true;
                }
                if (ptChanged) {
                    kite_spline_set_point(value, ToolState.SelectedPoint, pos, nullptr, nullptr, width, roll);
                    modified = true;
                }
            }
        }
    }

    if (EditorSvc->Button) {
        if (EditorSvc->Button(EditorSvc->User, "Add Point")) {
            const std::uint32_t count = kite_spline_get_point_count(value);
            float lastPos[3]{0.0f, 0.0f, 0.0f};
            if (count > 0u) kite_spline_get_point(value, count - 1u, lastPos, nullptr, nullptr, nullptr, nullptr);
            lastPos[0] += 5.0f;
            if (kite_spline_insert_point(value, count, lastPos)) {
                ToolState.SelectedPoint = count;
                modified = true;
            }
        }
        if (EditorSvc->Button(EditorSvc->User, "Reverse Spline")) { kite_spline_reverse(value); modified = true; }
        if (EditorSvc->Button(EditorSvc->User, "Smooth Positions")) { modified |= kite_spline_smooth(value, 1u, 0.5f); }
        if (EditorSvc->Button(EditorSvc->User, "Resample Uniform (5m)")) { modified |= kite_spline_resample(value, 5.0f); }
        if (EditorSvc->Button(EditorSvc->User, "Snap Points to Terrain")) {
            SnapAllPointsToTerrain(entity.Scene, entity.Entity, value);
            modified = true;
        }
    }

    if (modified) {
        CommitModifiedSpline(entity.Scene, entity.Entity, value, "Edit Spline");
        (void)before;
    }
}

void DrawFollowerInspector(void*, Kite::SDK::EntityRef entity, void* value) {
    if (!EditorSvc || !value) return;
    EditorSvc->Text(EditorSvc->User, "Spline Follower 2.0");
    bool previewDirty = false;

    float targetFloat = static_cast<float>(kite_follower_get_target_uuid(value));
    if (EditorSvc->DragFloat(EditorSvc->User, "Target Spline UUID", &targetFloat, 1.0f) && targetFloat >= 0.0f) {
        kite_follower_set_target_uuid(value, static_cast<std::uint64_t>(targetFloat));
        previewDirty = true;
    }
    if (float* sp = kite_follower_speed_ptr(value)) (void)EditorSvc->DragFloat(EditorSvc->User, "Speed (m/s)", sp, 0.2f);
    if (float* dur = kite_follower_duration_ptr(value)) (void)EditorSvc->DragFloat(EditorSvc->User, "Duration (s, >0 overrides Speed)", dur, 0.1f);
    if (float* dist = kite_follower_distance_ptr(value)) {
        previewDirty |= EditorSvc->DragFloat(EditorSvc->User, "Distance (m)", dist, 0.25f);
    }
    if (ViewportToolsSvc && ViewportToolsSvc->SliderFloat) {
        if (float* prog = kite_follower_progress_ptr(value)) {
            previewDirty |= ViewportToolsSvc->SliderFloat(ViewportToolsSvc->User, EditorOwner, "Progress [0..1]", prog, 0.0f, 1.0f);
        }
    }
    if (float* lat = kite_follower_lateral_ptr(value)) {
        previewDirty |= EditorSvc->DragFloat(EditorSvc->User, "Lateral Offset", lat, 0.1f);
    }
    if (float* vert = kite_follower_vertical_ptr(value)) {
        previewDirty |= EditorSvc->DragFloat(EditorSvc->User, "Vertical Offset", vert, 0.1f);
    }

    if (ViewportToolsSvc) {
        static const char* kLoopModes[] = {"Clamp", "Loop", "PingPong"};
        std::int32_t loopMode = static_cast<std::int32_t>(kite_follower_get_loop_mode(value));
        if (ViewportToolsSvc->Combo &&
            ViewportToolsSvc->Combo(ViewportToolsSvc->User, EditorOwner, "Loop Mode", &loopMode, kLoopModes, 3u)) {
            kite_follower_set_loop_mode(value, static_cast<std::uint32_t>(std::clamp(loopMode, 0, 2)));
        }
        static const char* kEaseModes[] = {"Linear", "EaseIn", "EaseOut", "EaseInOut"};
        std::int32_t easeMode = static_cast<std::int32_t>(kite_follower_get_ease_mode(value));
        if (ViewportToolsSvc->Combo &&
            ViewportToolsSvc->Combo(ViewportToolsSvc->User, EditorOwner, "Ease Mode", &easeMode, kEaseModes, 4u)) {
            kite_follower_set_ease_mode(value, static_cast<std::uint32_t>(std::clamp(easeMode, 0, 3)));
            previewDirty = true;
        }
        static const char* kAxes[] = {"-Z", "+Z", "+X", "-X", "+Y", "-Y"};
        std::int32_t fwdAxis = static_cast<std::int32_t>(kite_follower_get_forward_axis(value));
        if (ViewportToolsSvc->Combo &&
            ViewportToolsSvc->Combo(ViewportToolsSvc->User, EditorOwner, "Forward Axis", &fwdAxis, kAxes, 6u)) {
            kite_follower_set_forward_axis(value, static_cast<std::uint32_t>(std::clamp(fwdAxis, 0, 5)));
            previewDirty = true;
        }
        std::uint32_t flags = kite_follower_get_flags(value);
        auto checkBit = [&](const char* lbl, std::uint32_t bit) {
            if (!ViewportToolsSvc->Checkbox) return;
            std::uint8_t v = (flags & (1u << bit)) ? 1u : 0u;
            if (ViewportToolsSvc->Checkbox(ViewportToolsSvc->User, EditorOwner, lbl, &v)) {
                if (v) flags |= (1u << bit);
                else flags &= ~(1u << bit);
                kite_follower_set_flags(value, flags);
                previewDirty = true;
            }
        };
        checkBit("Align To Tangent", 0u);
        checkBit("Apply Banking", 1u);
        checkBit("Use Kinematic Physics", 2u);
        checkBit("Preview in Edit Mode", 3u);

        if ((flags & (1u << 3u)) != 0u && previewDirty) {
            (void)kite_follower_apply_preview(value, entity.Scene, entity.Entity);
        }
    }
    if (EditorSvc->Button && EditorSvc->Button(EditorSvc->User, "Snap Preview to Spline")) {
        (void)kite_follower_apply_preview(value, entity.Scene, entity.Entity);
    }
}

void DrawJunctionInspector(void*, Kite::SDK::EntityRef, void* value) {
    if (!EditorSvc || !value) return;
    EditorSvc->Text(EditorSvc->User, "Road Junction (T / X / Y / Roundabout)");
    bool changed = false;

    if (ViewportToolsSvc && ViewportToolsSvc->Combo) {
        static const char* kTopos[] = {"T-Junction", "X-Junction", "Y-Junction", "Roundabout"};
        std::int32_t topo = static_cast<std::int32_t>(kite_junction_get_topology(value));
        if (ViewportToolsSvc->Combo(ViewportToolsSvc->User, EditorOwner, "Topology", &topo, kTopos, 4u)) {
            changed |= kite_junction_set_topology(value, static_cast<std::uint8_t>(std::clamp(topo, 0, 3)));
        }
    }
    changed |= DragOptionalFloat("Fillet Radius", kite_junction_fillet_ptr(value), 0.1f);
    changed |= DragOptionalFloat("Inner Island Radius", kite_junction_island_ptr(value), 0.1f);
    changed |= DragOptionalFloat("Default Width", kite_junction_default_width_ptr(value), 0.1f);

    if (ViewportToolsSvc) {
        changed |= PickerField("Material", &kite_junction_get_material, &kite_junction_set_material, value, ".kiteasset,.kitemat");
        changed |= PickerField("Surface Tag", &kite_junction_get_surface_tag, &kite_junction_set_surface_tag, value, "");

        std::uint32_t jFlags = kite_junction_get_flags(value);
        auto jBit = [&](const char* lbl, std::uint32_t bit) {
            if (!ViewportToolsSvc->Checkbox) return;
            std::uint8_t v = (jFlags & (1u << bit)) ? 1u : 0u;
            if (ViewportToolsSvc->Checkbox(ViewportToolsSvc->User, EditorOwner, lbl, &v)) {
                if (v) jFlags |= (1u << bit);
                else jFlags &= ~(1u << bit);
                kite_junction_set_flags(value, jFlags);
                changed = true;
            }
        };
        jBit("Generate Collider", 0u);
        jBit("Export Nav Road", 1u);
    }

    const std::uint32_t armCount = kite_junction_get_arm_count(value);
    char armHdr[64]{};
    std::snprintf(armHdr, sizeof(armHdr), "Junction Arms: %u", armCount);
    EditorSvc->Text(EditorSvc->User, armHdr);
    for (std::uint32_t i = 0u; i < armCount; ++i) {
        std::uint64_t uuid = 0u;
        std::uint8_t attachEnd = 1u, crosswalk = 1u;
        float w = 8.0f, ang = 0.0f, roll = 0.0f;
        if (kite_junction_get_arm(value, i, &uuid, &attachEnd, &w, &ang, &roll, &crosswalk)) {
            float armVals[3]{w, ang, roll};
            char lbl[48]{};
            std::snprintf(lbl, sizeof(lbl), "Arm[%u] W/Ang/Roll", i);
            if (ViewportToolsSvc && ViewportToolsSvc->DragVec3 &&
                ViewportToolsSvc->DragVec3(ViewportToolsSvc->User, EditorOwner, lbl, armVals, 0.25f)) {
                changed |= kite_junction_set_arm(value, i, uuid, attachEnd, armVals[0], armVals[1], armVals[2], crosswalk);
            }
        }
    }
    if (EditorSvc->Button && EditorSvc->Button(EditorSvc->User, "Add Junction Arm")) {
        changed |= kite_junction_add_arm(value, 0u, 1u, 8.0f, static_cast<float>(armCount) * 90.0f, 0.0f);
    }
    if (armCount > 0u && EditorSvc->Button && EditorSvc->Button(EditorSvc->User, "Remove Last Arm")) {
        changed |= kite_junction_remove_arm(value, armCount - 1u);
    }
    if (EditorSvc->Button && EditorSvc->Button(EditorSvc->User, "Snap Arms to Junction")) {
        changed |= kite_junction_snap_connected_arms(value);
    }
    if (changed || (EditorSvc->Button && EditorSvc->Button(EditorSvc->User, "Rebuild Junction"))) {
        kite_junction_rebuild_now(value);
    }
}

void DrawWaterRibbonInspector(void*, Kite::SDK::EntityRef, void* value) {
    if (!EditorSvc || !value) return;
    EditorSvc->Text(EditorSvc->User, "Spline Water Ribbon & Buoyancy Volume");
    bool changed = false;

    float targetFloat = static_cast<float>(kite_water_get_target_uuid(value));
    if (EditorSvc->DragFloat(EditorSvc->User, "Target Spline UUID", &targetFloat, 1.0f) && targetFloat >= 0.0f) {
        kite_water_set_target_uuid(value, static_cast<std::uint64_t>(targetFloat));
        changed = true;
    }
    changed |= DragOptionalFloat("Override Width", kite_water_width_ptr(value), 0.2f);
    changed |= DragOptionalFloat("Water Depth", kite_water_depth_ptr(value), 0.1f);
    changed |= DragOptionalFloat("Flow Speed", kite_water_flow_speed_ptr(value), 0.1f);
    changed |= DragOptionalFloat("Buoyancy Density", kite_water_buoyancy_ptr(value), 10.0f);
    changed |= DragOptionalFloat("Drag Coeff", kite_water_drag_ptr(value), 0.05f);
    changed |= DragOptionalFloat("Shoreline Blend Width", kite_water_shoreline_ptr(value), 0.1f);
    changed |= DragOptionalFloat("Surface Offset Y", kite_water_surface_offset_ptr(value), 0.05f);

    if (ViewportToolsSvc) {
        changed |= PickerField("Material", &kite_water_get_material, &kite_water_set_material, value, ".kiteasset,.kitemat");
        changed |= PickerField("Surface Tag", &kite_water_get_surface_tag, &kite_water_set_surface_tag, value, "");

        std::uint32_t wFlags = kite_water_get_flags(value);
        auto wBit = [&](const char* lbl, std::uint32_t bit) {
            if (!ViewportToolsSvc->Checkbox) return;
            std::uint8_t v = (wFlags & (1u << bit)) ? 1u : 0u;
            if (ViewportToolsSvc->Checkbox(ViewportToolsSvc->User, EditorOwner, lbl, &v)) {
                if (v) wFlags |= (1u << bit);
                else wFlags &= ~(1u << bit);
                kite_water_set_flags(value, wFlags);
                changed = true;
            }
        };
        wBit("Enable Sensor", 0u);
        wBit("Export Nav Water", 1u);
    }

    if (changed || (EditorSvc->Button && EditorSvc->Button(EditorSvc->User, "Rebuild Water Ribbon"))) {
        kite_water_rebuild_now(value);
    }
}

void DrawScatterInspector(void*, Kite::SDK::EntityRef, void* value) {
    if (!EditorSvc || !value) return;
    EditorSvc->Text(EditorSvc->User, "GPU-Instanced Spline Scatter");
    bool changed = false;

    float targetFloat = static_cast<float>(kite_scatter_get_target_uuid(value));
    if (EditorSvc->DragFloat(EditorSvc->User, "Target Spline UUID", &targetFloat, 1.0f) && targetFloat >= 0.0f) {
        kite_scatter_set_target_uuid(value, static_cast<std::uint64_t>(targetFloat));
        changed = true;
    }

    if (ViewportToolsSvc && ViewportToolsSvc->Combo) {
        static const char* kScatterModes[] = {"AlongCurve", "ClosedAreaFill"};
        std::int32_t scMode = static_cast<std::int32_t>(kite_scatter_get_mode(value));
        if (ViewportToolsSvc->Combo(ViewportToolsSvc->User, EditorOwner, "Distribution Mode", &scMode, kScatterModes, 2u)) {
            kite_scatter_set_mode(value, static_cast<std::uint32_t>(std::clamp(scMode, 0, 1)));
            changed = true;
        }
    }

    changed |= DragOptionalFloat("Spacing (m)", kite_scatter_spacing_ptr(value), 0.1f);
    changed |= DragOptionalFloat("Area Density (per m2)", kite_scatter_density_ptr(value), 0.005f);
    changed |= DragOptionalFloat("Scale Min", kite_scatter_scale_min_ptr(value), 0.02f);
    changed |= DragOptionalFloat("Scale Max", kite_scatter_scale_max_ptr(value), 0.02f);
    changed |= DragOptionalFloat("Position Jitter", kite_scatter_jitter_ptr(value), 0.05f);
    changed |= DragOptionalFloat("Yaw Random (deg)", kite_scatter_yaw_random_ptr(value), 1.0f);
    changed |= DragOptionalFloat("Cull Distance (m)", kite_scatter_cull_dist_ptr(value), 2.0f);

    if (ViewportToolsSvc) {
        changed |= PickerField("Instance Mesh (.kiteasset)", &kite_scatter_get_mesh, &kite_scatter_set_mesh, value, ".kiteasset,.kite");
        changed |= PickerField("Material (.kiteasset)", &kite_scatter_get_material, &kite_scatter_set_material, value, ".kiteasset,.kitemat");

        std::uint32_t sFlags = kite_scatter_get_flags(value);
        auto sBit = [&](const char* lbl, std::uint32_t bit) {
            if (!ViewportToolsSvc->Checkbox) return;
            std::uint8_t v = (sFlags & (1u << bit)) ? 1u : 0u;
            if (ViewportToolsSvc->Checkbox(ViewportToolsSvc->User, EditorOwner, lbl, &v)) {
                if (v) sFlags |= (1u << bit);
                else sFlags &= ~(1u << bit);
                kite_scatter_set_flags(value, sFlags);
                changed = true;
            }
        };
        sBit("Align To Spline", 0u);
        sBit("Snap To Terrain", 1u);
        sBit("Visible", 2u);
    }

    char countBuf[64]{};
    std::snprintf(countBuf, sizeof(countBuf), "Active Instances: %u", kite_scatter_get_instance_count(value));
    EditorSvc->Text(EditorSvc->User, countBuf);

    if (EditorSvc->Button && EditorSvc->Button(EditorSvc->User, "Reseed Scatter")) {
        if (std::uint32_t* seed = kite_scatter_seed_ptr(value)) {
            *seed = (*seed * 1664525u + 1013904223u);
            changed = true;
        }
    }
    if (changed || (EditorSvc->Button && EditorSvc->Button(EditorSvc->User, "Rebuild Scatter Batch"))) {
        kite_scatter_rebuild_now(value);
    }
}

} // namespace KiteSpline::Editor
