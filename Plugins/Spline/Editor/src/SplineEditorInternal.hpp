#pragma once
#include <Kite/PluginSDK.hpp>
#include <cstdint>
#include <string>
#include <vector>

#if defined(_WIN32)
#define MODULE_IMPORT extern "C" __declspec(dllimport)
#else
#define MODULE_IMPORT extern "C"
#endif

// Core Spline C-ABI imports from SplineRuntime
MODULE_IMPORT float* kite_spline_width(void*) noexcept;
MODULE_IMPORT float* kite_spline_step(void*) noexcept;
MODULE_IMPORT void kite_spline_notify_modified(void*) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_get_point_count(void*) noexcept;
MODULE_IMPORT bool kite_spline_get_point(void*, std::uint32_t, float*, float*, float*, float*, float*) noexcept;
MODULE_IMPORT bool kite_spline_set_point(void*, std::uint32_t, const float*, const float*, const float*, float, float) noexcept;
MODULE_IMPORT bool kite_spline_insert_point(void*, std::uint32_t, const float*) noexcept;
MODULE_IMPORT bool kite_spline_remove_point(void*, std::uint32_t) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_get_point_tangent_mode(const void*, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_spline_set_point_tangent_mode(void*, std::uint32_t, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_spline_set_point_tangent_handle(void*, std::uint32_t, bool, const float*) noexcept;
MODULE_IMPORT bool kite_spline_split_at_distance(void*, float, std::uint32_t*) noexcept;
MODULE_IMPORT void kite_spline_reverse(void*) noexcept;
MODULE_IMPORT bool kite_spline_resample(void*, float) noexcept;
MODULE_IMPORT bool kite_spline_simplify(void*, float) noexcept;
MODULE_IMPORT bool kite_spline_smooth(void*, std::uint32_t, float) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_sample_curve_polyline(void*, std::uint32_t, float*, float*, float*, float*) noexcept;
MODULE_IMPORT bool kite_spline_closest_local_distance(void*, const float*, float*, float*) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_get_mode(void*) noexcept;
MODULE_IMPORT void kite_spline_set_mode(void*, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_spline_get_closed(void*) noexcept;
MODULE_IMPORT void kite_spline_set_closed(void*, bool) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_get_profile(void*) noexcept;
MODULE_IMPORT void kite_spline_set_profile(void*, std::uint32_t) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_get_deformer_mesh(void*, char*, std::uint32_t) noexcept;
MODULE_IMPORT void kite_spline_set_deformer_mesh(void*, const char*) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_get_material(const void*, char*, std::uint32_t) noexcept;
MODULE_IMPORT void kite_spline_set_material(void*, const char*) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_get_material_slot_count(const void*) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_get_material_slot(const void*, std::uint32_t, char*, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_spline_set_material_slot(void*, std::uint32_t, const char*) noexcept;
MODULE_IMPORT bool kite_spline_add_material_slot(void*, const char*) noexcept;
MODULE_IMPORT bool kite_spline_remove_material_slot(void*, std::uint32_t) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_get_custom_profile_count(const void*) noexcept;
MODULE_IMPORT bool kite_spline_get_custom_profile_vertex(const void*, std::uint32_t, float*, float*, float*, std::uint32_t*) noexcept;
MODULE_IMPORT bool kite_spline_set_custom_profile_vertex(void*, std::uint32_t, float, float, float, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_spline_add_custom_profile_vertex(void*, float, float, float, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_spline_remove_custom_profile_vertex(void*, std::uint32_t) noexcept;
MODULE_IMPORT float* kite_spline_uv_tile_ptr(void*) noexcept;
MODULE_IMPORT float* kite_spline_curvature_tol_ptr(void*) noexcept;
MODULE_IMPORT float* kite_spline_tension_ptr(void*) noexcept;
MODULE_IMPORT float* kite_spline_chunk_length_ptr(void*) noexcept;
MODULE_IMPORT float* kite_spline_crease_angle_ptr(void*) noexcept;
MODULE_IMPORT float* kite_spline_deformer_spacing_ptr(void*) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_get_bool_flags(const void*) noexcept;
MODULE_IMPORT void kite_spline_set_bool_flags(void*, std::uint32_t) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_get_forward_axis(const void*) noexcept;
MODULE_IMPORT void kite_spline_set_forward_axis(void*, std::uint32_t) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_get_deformer_axis(const void*) noexcept;
MODULE_IMPORT void kite_spline_set_deformer_axis(void*, std::uint32_t) noexcept;
MODULE_IMPORT std::uint32_t kite_spline_serialize_snapshot(void*, char*, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_spline_apply_snapshot(void*, const char*, std::uint32_t) noexcept;

// SplineFollower imports
MODULE_IMPORT std::uint64_t kite_follower_get_target_uuid(const void*) noexcept;
MODULE_IMPORT void kite_follower_set_target_uuid(void*, std::uint64_t) noexcept;
MODULE_IMPORT float* kite_follower_speed_ptr(void*) noexcept;
MODULE_IMPORT float* kite_follower_distance_ptr(void*) noexcept;
MODULE_IMPORT float* kite_follower_lateral_ptr(void*) noexcept;
MODULE_IMPORT float* kite_follower_vertical_ptr(void*) noexcept;
MODULE_IMPORT std::uint32_t kite_follower_get_loop_mode(const void*) noexcept;
MODULE_IMPORT void kite_follower_set_loop_mode(void*, std::uint32_t) noexcept;
MODULE_IMPORT std::uint32_t kite_follower_get_flags(const void*) noexcept;
MODULE_IMPORT void kite_follower_set_flags(void*, std::uint32_t) noexcept;
MODULE_IMPORT float* kite_follower_duration_ptr(void*) noexcept;
MODULE_IMPORT float* kite_follower_progress_ptr(void*) noexcept;
MODULE_IMPORT std::uint32_t kite_follower_get_ease_mode(const void*) noexcept;
MODULE_IMPORT void kite_follower_set_ease_mode(void*, std::uint32_t) noexcept;
MODULE_IMPORT std::uint32_t kite_follower_get_forward_axis(const void*) noexcept;
MODULE_IMPORT void kite_follower_set_forward_axis(void*, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_follower_apply_preview(void*, std::uint64_t, std::uint64_t) noexcept;

// Junction imports
MODULE_IMPORT std::uint8_t kite_junction_get_topology(const void*) noexcept;
MODULE_IMPORT bool kite_junction_set_topology(void*, std::uint8_t) noexcept;
MODULE_IMPORT float* kite_junction_fillet_ptr(void*) noexcept;
MODULE_IMPORT float* kite_junction_island_ptr(void*) noexcept;
MODULE_IMPORT float* kite_junction_default_width_ptr(void*) noexcept;
MODULE_IMPORT void kite_junction_rebuild_now(void*) noexcept;
MODULE_IMPORT std::uint32_t kite_junction_get_material(const void*, char*, std::uint32_t) noexcept;
MODULE_IMPORT void kite_junction_set_material(void*, const char*) noexcept;
MODULE_IMPORT std::uint32_t kite_junction_get_surface_tag(const void*, char*, std::uint32_t) noexcept;
MODULE_IMPORT void kite_junction_set_surface_tag(void*, const char*) noexcept;
MODULE_IMPORT std::uint32_t kite_junction_get_flags(const void*) noexcept;
MODULE_IMPORT void kite_junction_set_flags(void*, std::uint32_t) noexcept;
MODULE_IMPORT std::uint32_t kite_junction_get_arm_count(const void*) noexcept;
MODULE_IMPORT bool kite_junction_get_arm(const void*, std::uint32_t, std::uint64_t*, std::uint8_t*, float*, float*, float*, std::uint8_t*) noexcept;
MODULE_IMPORT bool kite_junction_set_arm(void*, std::uint32_t, std::uint64_t, std::uint8_t, float, float, float, std::uint8_t) noexcept;
MODULE_IMPORT bool kite_junction_add_arm(void*, std::uint64_t, std::uint8_t, float, float, float) noexcept;
MODULE_IMPORT bool kite_junction_remove_arm(void*, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_junction_snap_connected_arms(void*) noexcept;

// WaterRibbon imports
MODULE_IMPORT void kite_water_rebuild_now(void*) noexcept;
MODULE_IMPORT float* kite_water_width_ptr(void*) noexcept;
MODULE_IMPORT float* kite_water_depth_ptr(void*) noexcept;
MODULE_IMPORT float* kite_water_flow_speed_ptr(void*) noexcept;
MODULE_IMPORT float* kite_water_buoyancy_ptr(void*) noexcept;
MODULE_IMPORT float* kite_water_drag_ptr(void*) noexcept;
MODULE_IMPORT std::uint64_t kite_water_get_target_uuid(const void*) noexcept;
MODULE_IMPORT void kite_water_set_target_uuid(void*, std::uint64_t) noexcept;
MODULE_IMPORT float* kite_water_shoreline_ptr(void*) noexcept;
MODULE_IMPORT float* kite_water_surface_offset_ptr(void*) noexcept;
MODULE_IMPORT std::uint32_t kite_water_get_material(const void*, char*, std::uint32_t) noexcept;
MODULE_IMPORT void kite_water_set_material(void*, const char*) noexcept;
MODULE_IMPORT std::uint32_t kite_water_get_surface_tag(const void*, char*, std::uint32_t) noexcept;
MODULE_IMPORT void kite_water_set_surface_tag(void*, const char*) noexcept;
MODULE_IMPORT std::uint32_t kite_water_get_flags(const void*) noexcept;
MODULE_IMPORT void kite_water_set_flags(void*, std::uint32_t) noexcept;

// SplineScatter imports
MODULE_IMPORT std::uint64_t kite_scatter_get_target_uuid(const void*) noexcept;
MODULE_IMPORT void kite_scatter_set_target_uuid(void*, std::uint64_t) noexcept;
MODULE_IMPORT std::uint32_t kite_scatter_get_mode(const void*) noexcept;
MODULE_IMPORT void kite_scatter_set_mode(void*, std::uint32_t) noexcept;
MODULE_IMPORT float* kite_scatter_spacing_ptr(void*) noexcept;
MODULE_IMPORT float* kite_scatter_density_ptr(void*) noexcept;
MODULE_IMPORT std::uint32_t* kite_scatter_seed_ptr(void*) noexcept;
MODULE_IMPORT float* kite_scatter_scale_min_ptr(void*) noexcept;
MODULE_IMPORT float* kite_scatter_scale_max_ptr(void*) noexcept;
MODULE_IMPORT float* kite_scatter_jitter_ptr(void*) noexcept;
MODULE_IMPORT float* kite_scatter_yaw_random_ptr(void*) noexcept;
MODULE_IMPORT float* kite_scatter_cull_dist_ptr(void*) noexcept;
MODULE_IMPORT std::uint32_t kite_scatter_get_flags(const void*) noexcept;
MODULE_IMPORT void kite_scatter_set_flags(void*, std::uint32_t) noexcept;
MODULE_IMPORT std::uint32_t kite_scatter_get_mesh(const void*, char*, std::uint32_t) noexcept;
MODULE_IMPORT void kite_scatter_set_mesh(void*, const char*) noexcept;
MODULE_IMPORT std::uint32_t kite_scatter_get_material(const void*, char*, std::uint32_t) noexcept;
MODULE_IMPORT void kite_scatter_set_material(void*, const char*) noexcept;
MODULE_IMPORT std::uint32_t kite_scatter_get_instance_count(const void*) noexcept;
MODULE_IMPORT void kite_scatter_rebuild_now(void*) noexcept;

namespace KiteSpline::Editor {

inline constexpr const char* kSplinePanelId = "kite.spline/EditMode";
inline constexpr const char* kSplineTemplateId = "kite.spline/SplineTemplate";
inline constexpr const char* kFollowerTemplateId = "kite.spline/FollowerTemplate";
inline constexpr const char* kJunctionTemplateId = "kite.spline/JunctionTemplate";
inline constexpr const char* kWaterTemplateId = "kite.spline/WaterRibbonTemplate";
inline constexpr const char* kScatterTemplateId = "kite.spline/ScatterTemplate";

enum class SurfaceSnapMode : std::uint8_t {
    Off = 0,
    Terrain = 1,
    AnySurface = 2
};

enum class DragHandleKind : std::uint8_t {
    None = 0,
    Point = 1,
    TangentIn = 2,
    TangentOut = 3
};

struct SplineUndoAnchor {
    std::uint64_t SceneId = 0u;
    std::uint64_t EntityId = 0u;
    void* ComponentPtr = nullptr;
    std::string Snapshot;
};

struct SplineEditorToolState {
    std::uint32_t SelectedPoint = 0u;
    std::vector<std::uint32_t> SelectedPoints;
    SurfaceSnapMode SnapMode = SurfaceSnapMode::Terrain;
    DragHandleKind ActiveDrag = DragHandleKind::None;
    bool GizmoActiveLastFrame = false;
    bool IsExtrudeDrag = false;
    float DragPlaneY = 0.0f;
    std::string DragStartSnapshot;
    std::string GizmoDragStartSnapshot;
    SplineUndoAnchor UndoAnchor{};
    bool ShowAdvancedExtrusion = false;
};

extern const Kite::SDK::EditorServices* EditorSvc;
extern const Kite::SDK::RuntimeServices* RuntimeSvc;
extern const Kite::SDK::EditorViewportToolService* ViewportToolsSvc;
extern const Kite::SDK::EditorPanelService* PanelSvc;
extern const Kite::SDK::WorldQueryService* WorldQuerySvc;
extern std::uint64_t EditorOwner;
extern SplineEditorToolState ToolState;

std::string CaptureSnapshot(void* comp);
const std::string& EnsureUndoAnchor(std::uint64_t sceneId, std::uint64_t entityId, void* comp);
void PushUndoSnapshot(std::uint64_t sceneId, std::uint64_t entityId, const char* label,
                      std::string before, std::string after);
void CommitModifiedSpline(std::uint64_t sceneId, std::uint64_t entityId, void* comp, const char* undoLabel);

void SnapPointToTerrainWorld(std::uint64_t sceneId, float inOutWorld3[3]);
void GetEntityWorldTransform(std::uint64_t sceneId, std::uint64_t entityId, Kite::SDK::Transform& outXf);
void LocalToWorld(const Kite::SDK::Transform& t, const float local3[3], float world3[3]);
void WorldToLocal(const Kite::SDK::Transform& t, const float world3[3], float local3[3]);
void* FindSelectedSplineComponent(std::uint64_t sceneId, std::uint64_t selectedEntityUUID);
void SnapAllPointsToTerrain(std::uint64_t sceneId, std::uint64_t entityId, void* value);
bool HasViewportToolDrawOverlayLines() noexcept;
bool HasViewportToolManipulatePointGizmo() noexcept;

bool ToolIsActive(void*, std::uint64_t sceneId, std::uint64_t selectedEntityUUID);
bool ToolWantsCapture(void*, std::uint64_t sceneId, const Kite::SDK::ViewportMouseStatePOD* mouse);
bool ToolOnViewportEvent(void*, std::uint64_t sceneId, std::uint64_t selectedEntityUUID,
                         const Kite::SDK::ViewportMouseStatePOD* mouse);
void ToolOnDrawOverlay(void*, std::uint64_t sceneId, std::uint64_t selectedEntityUUID,
                       const Kite::SDK::ViewportMouseStatePOD* mouse);
void OnSplineModeDeactivated(void*, const Kite::SDK::EditorPanelContextPOD* ctx);

void DrawSplineInspector(void*, Kite::SDK::EntityRef entity, void* value);
void DrawFollowerInspector(void*, Kite::SDK::EntityRef entity, void* value);
void DrawJunctionInspector(void*, Kite::SDK::EntityRef entity, void* value);
void DrawWaterRibbonInspector(void*, Kite::SDK::EntityRef entity, void* value);
void DrawScatterInspector(void*, Kite::SDK::EntityRef entity, void* value);

} // namespace KiteSpline::Editor
