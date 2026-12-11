#pragma once
#include <Kite/PluginSDK.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <KiteTerrainEditor/TerrainAutoSplat.hpp>
#include <KiteTerrainEditor/TerrainBrushes.hpp>
#include <KiteTerrainEditor/TerrainLayerPanel.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#if defined(_WIN32)
#define MODULE_IMPORT extern "C" __declspec(dllimport)
#else
#define MODULE_IMPORT extern "C"
#endif

MODULE_IMPORT float* kite_terrain_elevation(void*) noexcept;
MODULE_IMPORT float* kite_terrain_spacing(void*) noexcept;
MODULE_IMPORT bool kite_terrain_set_elevation(void*, float) noexcept;
MODULE_IMPORT bool kite_terrain_set_spacing(void*, float) noexcept;
MODULE_IMPORT bool kite_terrain_save_ktdc(void*, const char*) noexcept;
MODULE_IMPORT bool kite_terrain_load_ktdc(void*, const char*) noexcept;
MODULE_IMPORT std::uint32_t kite_terrain_get_chunk_count(const void*) noexcept;
MODULE_IMPORT bool kite_terrain_get_dimensions(const void*, std::uint32_t*, std::uint32_t*, std::uint32_t*,
                                               std::uint32_t*, std::uint32_t*, float*, float*) noexcept;
MODULE_IMPORT bool kite_terrain_get_height(const void*, std::uint32_t, std::uint32_t, float*) noexcept;
MODULE_IMPORT bool kite_terrain_recreate_grid(void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
                                              float, float, bool, bool, std::uint64_t, float, float) noexcept;
MODULE_IMPORT bool kite_terrain_get_layer_material(const void*, std::uint32_t, char*, std::uint32_t, char*, std::uint32_t,
                                                   char*, std::uint32_t, char*, std::uint32_t, char*, std::uint32_t,
                                                   float*, float*, float*, float*) noexcept;
MODULE_IMPORT bool kite_terrain_set_layer_material(void*, std::uint32_t, const char*, const char*, const char*,
                                                   const char*, const char*, const float*, float, float, float) noexcept;
MODULE_IMPORT bool kite_terrain_get_layer_material_asset(const void*, std::uint32_t, char*, std::uint32_t, bool*) noexcept;
MODULE_IMPORT bool kite_terrain_set_layer_material_asset(void*, std::uint32_t, const char*, bool) noexcept;
MODULE_IMPORT bool kite_terrain_sync_linked_materials(void*, bool) noexcept;
MODULE_IMPORT bool kite_terrain_apply_material_asset_to_layer(void*, std::uint32_t, const char*, bool, char*, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_terrain_set_layer_count(void*, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_terrain_get_layer_rules(const void*, std::uint32_t, float*, float*, float*, float*) noexcept;
MODULE_IMPORT bool kite_terrain_set_layer_rules(void*, std::uint32_t, float, float, float, float) noexcept;
MODULE_IMPORT bool kite_terrain_import_heightmap_png16(void*, const char*, float, float) noexcept;
MODULE_IMPORT bool kite_terrain_export_heightmap_png16(const void*, const char*) noexcept;
MODULE_IMPORT bool kite_terrain_import_heightmap_raw16(void*, const char*, std::uint32_t, std::uint32_t, bool, float, float) noexcept;
MODULE_IMPORT bool kite_terrain_export_heightmap_raw16(const void*, const char*, bool) noexcept;
MODULE_IMPORT bool kite_terrain_import_splatmap_rgba8(void*, const char*, std::uint32_t, std::uint32_t, bool) noexcept;
MODULE_IMPORT bool kite_terrain_export_splatmap_rgba8(const void*, const char*, bool, std::uint32_t*, std::uint32_t*) noexcept;
MODULE_IMPORT bool kite_terrain_raycast_local(const void*, const float*, const float*, float, float*, float*) noexcept;
MODULE_IMPORT std::uint32_t kite_terrain_build_debug_overlay_lines(const void*, const float*, std::uint32_t,
                                                                   Kite::SDK::DebugLineDesc*, std::uint32_t) noexcept;
MODULE_IMPORT void* kite_terrain_carve_spline(void*, std::uint64_t, float, std::int32_t, float) noexcept;
MODULE_IMPORT void* kite_terrain_carve_spline_ex(void*, std::uint64_t, std::uint8_t, float, std::int32_t, std::int32_t,
                                                 float, float, float, float, std::uint8_t) noexcept;
MODULE_IMPORT void* kite_terrain_carve_junction_ex(void*, std::uint64_t, std::uint8_t, float, std::int32_t, std::int32_t,
                                                   float, float, float, float) noexcept;
MODULE_IMPORT bool kite_terrain_carve_undo_apply(void*, void*, bool) noexcept;
MODULE_IMPORT void kite_terrain_carve_undo_destroy(void*) noexcept;
MODULE_IMPORT std::uint32_t kite_terrain_carve_undo_bytes(const void*) noexcept;
MODULE_IMPORT std::uint32_t kite_terrain_flush_pending_spline_refreshes(std::uint64_t, bool) noexcept;
MODULE_IMPORT bool kite_terrain_run_erosion_async(void*, std::uint32_t, std::uint32_t, std::uint32_t, float) noexcept;
MODULE_IMPORT std::uint32_t kite_terrain_layer_create(void*, const char*, std::uint8_t, std::uint8_t, float) noexcept;
MODULE_IMPORT bool kite_terrain_layer_remove(void*, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_terrain_layer_set_props(void*, std::uint32_t, std::uint8_t, float, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_terrain_layer_move(void*, std::uint32_t, std::uint32_t) noexcept;
MODULE_IMPORT bool kite_terrain_layer_recomposite_all(void*) noexcept;
MODULE_IMPORT void* kite_terrain_layer_stack_snapshot_capture(const void*) noexcept;
MODULE_IMPORT void kite_terrain_layer_stack_snapshot_destroy(void*) noexcept;
MODULE_IMPORT bool kite_terrain_set_render_mode(void*, std::uint32_t) noexcept;
MODULE_IMPORT std::uint32_t kite_terrain_get_render_mode(const void*) noexcept;
MODULE_IMPORT bool kite_terrain_sync_clipmap_now(void*, double, double, double) noexcept;
MODULE_IMPORT bool kite_terrain_push_deform_stamp(void*,
                                                  double, double, double,
                                                  double, double, double,
                                                  float, float, float, float,
                                                  std::uint32_t, std::uint32_t, bool) noexcept;
MODULE_IMPORT bool kite_terrain_clear_deform_stamps(void*) noexcept;
MODULE_IMPORT bool kite_terrain_get_deform_stats(const void*,
                                                   std::uint32_t*, std::uint32_t*,
                                                   std::uint32_t*, std::uint32_t*) noexcept;
MODULE_IMPORT bool kite_terrain_pump_physics_deform(void*, std::uint32_t, bool) noexcept;
MODULE_IMPORT bool kite_terrain_get_physics_deform_stats(const void*,
                                                           std::uint64_t*, std::uint64_t*, std::uint64_t*,
                                                           std::uint32_t*, std::uint32_t*) noexcept;

namespace KiteTerrainEditor::detail {

struct TerrainEditorState {
    const Kite::SDK::EditorServices* Editor = nullptr;
    const Kite::SDK::RuntimeServices* Runtime = nullptr;
    const Kite::SDK::EditorViewportToolService* ViewportTools = nullptr;
    const Kite::SDK::EditorPanelService* PanelService = nullptr;
    const Kite::SDK::AssetIOService* AssetIO = nullptr;
    const Kite::SDK::PluginBusService* BusService = nullptr;
    std::uint64_t Owner = 0u;

    std::uint8_t SculptEnabled = 0u;
    KiteTerrainEditor::TerrainBrushSettings Brush{};
    KiteTerrainEditor::AlphaStampBuffer AlphaStamp{};
    bool HasAlphaStamp = false;

    std::uint64_t ActiveSceneId = 0u;
    std::uint64_t ActiveEntityId = 0u;
    bool StrokeActive = false;
    KiteTerrainEditor::TerrainStrokeDelta ActiveDelta{};
    bool HasLastStrokeLocalXZ = false;
    std::array<float, 2> LastStrokeLocalXZ{0.0f, 0.0f};
    bool HasLastDeformWorldXZ = false;
    std::array<double, 3> LastDeformWorldPos{0.0, 0.0, 0.0};
    std::chrono::steady_clock::time_point LastStrokeTime{};
    bool HasLastStrokeTime = false;

    bool HasHoverHit = false;
    std::array<float, 3> HoverWorldPos{0.0f, 0.0f, 0.0f};
    std::array<float, 3> HoverWorldNormal{0.0f, 1.0f, 0.0f};
    std::uint32_t DebugOverlayMask = 0u;
    std::vector<Kite::SDK::DebugLineDesc> ScratchOverlayLines;

    // Creation Wizard
    std::int32_t WizardPresetIdx = 1; // 257x257
    std::int32_t WizardChunkIdx = 0;  // 33
    std::int32_t WizardSplatIdx = 0;  // 32
    float WizardSpacing = 2.0f;
    float WizardElevation = 0.0f;
    std::uint8_t WizardEnableStreaming = 0u;
    std::uint8_t WizardProcedural = 0u;
    std::int32_t WizardSeed = 1337;
    float WizardAmplitude = 80.0f;
    float WizardFrequency = 0.0025f;

    // Material Editor
    std::int32_t SelectedMatLayer = 0;
    std::int32_t LoadedMatLayer = -1;
    const void* LoadedMatComp = nullptr;
    char MatAssetBuf[512]{};
    char MatNameBuf[128]{"Grass"};
    char MatTagBuf[64]{"Terrain"};
    char MatAlbedoBuf[512]{};
    char MatNormalBuf[512]{};
    char MatOrmBuf[512]{};
    std::string MatStatusMsg;
    bool MatStatusIsError = false;
    bool MatLinkSyncEnabled = false;
    float MatColorRgba4[4]{0.38f, 0.52f, 0.28f, 1.0f};
    float MatTiling = 0.25f;
    float MatRoughness = 1.0f;
    float MatMetallic = 0.0f;
    float MatSlopeMin = 0.0f;
    float MatSlopeMax = 90.0f;
    float MatHeightMin = -10000.0f;
    float MatHeightMax = 10000.0f;

    // Heightmap/Splatmap I/O & Erosion
    std::string KtdcSavePath = "terrain/edited_terrain.kiteterrain";
    char KtdcPathBuf[260]{"terrain/edited_terrain.kiteterrain"};
    char StampPathBuf[260]{};
    char HeightmapPathBuf[260]{"terrain/heightmap.png"};
    float HeightmapMin = 0.0f;
    float HeightmapMax = 100.0f;
    std::int32_t RawWidth = 257;
    std::int32_t RawDepth = 257;
    std::uint8_t RawBigEndian = 0u;
    char SplatmapPathBuf[260]{"terrain/splat0.raw"};
    std::int32_t SplatWidth = 128;
    std::int32_t SplatHeight = 128;
    std::uint8_t SplatSecondBank = 0u;
    std::int32_t ErosionSeed = 1337;
    std::int32_t ErosionDroplets = 12000;
    std::int32_t ErosionThermalIters = 12;
    float ErosionTalusDeg = 38.0f;

    // Spline Carve 2.0 UI
    std::int32_t CarveMode = 0;
    std::uint64_t SelectedSplineId = 0u;
    std::uint64_t SelectedJunctionId = 0u;
    float CarveEmbankment = 4.0f;
    std::int32_t CarveRoadLayer = 1;
    std::int32_t CarveBankLayer = -1;
    float CarveHeightOffset = 0.0f;
    float CarveRiverDepth = 2.5f;
    float CarveRiverBankSlope = 3.0f;
    float CarveBridgeClearance = 6.0f;
    std::uint8_t CarvePunchPortals = 0u;
};

TerrainEditorState& EdState() noexcept;

void* LookupTerrainComp(std::uint64_t sceneId, std::uint64_t entityId) noexcept;
void GetEntityTransform(std::uint64_t sceneId, std::uint64_t entityId, Kite::SDK::Transform& outXf) noexcept;
void WorldToLocal(const Kite::SDK::Transform& t, const float world3[3], float local3[3]) noexcept;
void LocalToWorld(const Kite::SDK::Transform& t, const float local3[3], float world3[3]) noexcept;
void RotateLocalToWorldDir(const Kite::SDK::Transform& t, const float local3[3], float world3[3]) noexcept;
void WorldToLocalDir(const Kite::SDK::Transform& t, const float world3[3], float local3[3]) noexcept;

void PushDeltaUndo(std::uint64_t sceneId,
                   std::uint64_t entityId,
                   const char* label,
                   KiteTerrainEditor::TerrainStrokeDelta delta);
void PushFloatPropertyUndo(std::uint64_t sceneId,
                           std::uint64_t entityId,
                           bool isSpacing,
                           float oldVal,
                           float newVal);
std::uint32_t PushSplineCarveSnapshotUndo(std::uint64_t sceneId,
                                          std::uint64_t terrainEntityId,
                                          const char* label,
                                          void* snapshot);

// Viewport Tool Callbacks
bool ToolIsActive(void*, std::uint64_t sceneId, std::uint64_t selectedEntityUUID);
bool ToolWantsCapture(void*, std::uint64_t, const Kite::SDK::ViewportMouseStatePOD* mouse);
bool ToolOnViewportEvent(void*, std::uint64_t sceneId, std::uint64_t selectedEntityUUID,
                         const Kite::SDK::ViewportMouseStatePOD* mouse);
void ToolOnDrawOverlay(void*, std::uint64_t sceneId, std::uint64_t selectedEntityUUID,
                       const Kite::SDK::ViewportMouseStatePOD* mouse);

// Modular Popovers
void DrawTerrainCreationWizardPopover(const Kite::SDK::EditorPanelService* panels,
                                      std::uint64_t owner,
                                      std::uint64_t sceneId,
                                      void* terrainComp);
void DrawTerrainMaterialEditorPopover(const Kite::SDK::EditorPanelService* panels,
                                      std::uint64_t owner,
                                      std::uint64_t sceneId,
                                      std::uint64_t entityId,
                                      void* terrainComp);
void DrawTerrainIoAndErosionSection(const Kite::SDK::EditorPanelService* panels,
                                    std::uint64_t owner,
                                    std::uint64_t sceneId,
                                    std::uint64_t entityId,
                                    void* terrainComp);
void DrawTerrainSplineCarvePopover(const Kite::SDK::EditorPanelService* panels,
                                   std::uint64_t owner,
                                   std::uint64_t sceneId,
                                   std::uint64_t entityId,
                                   void* terrainComp);

} // namespace KiteTerrainEditor::detail
