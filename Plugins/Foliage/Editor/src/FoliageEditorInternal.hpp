#pragma once

#include <Kite/PluginSDK.hpp>
#include <Kite/SDK/WorldQuery.hpp>
#include <KiteFoliage/NativeFoliage.hpp>
#include <KiteFoliageEditor/FoliageBrushes.hpp>

#include <array>
#include <cstdint>
#include <vector>

#if defined(_WIN32)
#define MODULE_IMPORT extern "C" __declspec(dllimport)
#else
#define MODULE_IMPORT extern "C"
#endif

MODULE_IMPORT std::uint32_t kite_foliage_get_api_version() noexcept;
MODULE_IMPORT void kite_foliage_sync_batches(void*) noexcept;
MODULE_IMPORT void* kite_foliage_find_volume(std::uint64_t, std::uint64_t) noexcept;
MODULE_IMPORT bool kite_foliage_scatter_region(void* compPtr,
                                               std::int32_t minCellX,
                                               std::int32_t minCellZ,
                                               std::int32_t maxCellX,
                                               std::int32_t maxCellZ,
                                               std::uint32_t seedOffset) noexcept;
MODULE_IMPORT bool kite_foliage_save_volume_data(void* compPtr, const char* projectRelativePath) noexcept;
MODULE_IMPORT bool kite_foliage_load_species_asset(void* compPtr, const char* projectRelativePath) noexcept;
MODULE_IMPORT void kite_foliage_mark_content_dirty(void* compPtr) noexcept;

namespace KiteFoliageEditor {

inline constexpr const char* kFoliagePanelId = "kite.foliage/PaintMode";
inline constexpr const char* kFoliageStudioPanelId = "kite.foliage/SpeciesStudio";
inline constexpr const char* kFoliageToolId = "kite.foliage/PaintTool";
inline constexpr const char* kFoliageTemplateId = "kite.foliage/FoliageVolumeTemplate";

struct FoliageEditorServices {
    const Kite::SDK::EditorServices* Editor = nullptr;
    const Kite::SDK::RuntimeServices* Runtime = nullptr;
    const Kite::SDK::EditorViewportToolService* ViewportTools = nullptr;
    const Kite::SDK::EditorPanelService* PanelService = nullptr;
    const Kite::SDK::PluginBusService* BusService = nullptr;
    const Kite::SDK::WorldQueryService* WorldQuery = nullptr;
    std::uint64_t EditorOwner = 0ull;
};

struct FoliageEditorState {
    FoliageBrushSettings Brush{};
    FoliageBrushOverlayFlags Overlays{};
    FoliageStrokeDelta LastDelta{};
    std::size_t LastUndoEstimatedBytes = 0u;

    bool PaintModeActive = false;
    bool HasHoverHit = false;
    std::array<float, 3> HoverWorldPos{0.0f, 0.0f, 0.0f};
    std::array<float, 3> HoverWorldNormal{0.0f, 1.0f, 0.0f};
    bool HoverIsMeshSurface = false;

    bool StrokeActive = false;
    bool HasLastDab = false;
    std::array<float, 3> LastDabPos{0.0f, 0.0f, 0.0f};
    std::vector<FoliageStrokeDelta> StrokeDabs{};
    char SpeciesFilterBuf[128]{};

    std::int32_t SelectedSpeciesIndex = 0;
    FoliageSelectedInstance SelectedInstance{};
    bool GizmoDragActive = false;
    std::array<float, 3> GizmoPos{0.0f, 0.0f, 0.0f};
    FoliageStrokeDelta GizmoPendingDelta{};

    std::vector<float> LassoVerticesXZ{};
    bool LassoEraseMode = false;

    bool UseDensityTargetInDensityMode = true;
    float TargetDensitySlider = 0.4f;

    char SavePathBuf[256]{"Content/Foliage/DefaultVolume.kitefoliage"};
    char SpeciesAssetPathBuf[256]{"Content/Foliage/Oak.kitefoliagespecies"};
    std::int32_t ScatterMinX = -1;
    std::int32_t ScatterMinZ = -1;
    std::int32_t ScatterMaxX = 1;
    std::int32_t ScatterMaxZ = 1;
    std::int32_t ScatterSeedOffset = 0;
};

struct FoliageVolumeSnapshot {
    bool Visible = true;
    bool EnableStreaming = false;
    float StreamInRadius = 250.0f;
    float StreamOutRadius = 280.0f;
    float CellSizeMeters = 64.0f;
    std::uint32_t MaxActiveTrunkColliders = 256u;
    float TrunkCollisionRadiusMeters = 45.0f;
    std::string DataPath;
    std::vector<KiteFoliage::FoliageSpeciesRuntimeDesc> SpeciesPalette;
    std::vector<KiteFoliage::FoliageSpatialCell> Cells;
    std::vector<KiteFoliage::FoliageCellOverride> Overrides;
    std::uint64_t ContentRevision = 1ull;
    bool IncludeCellsAndOverrides = false;
};

FoliageEditorServices& GetEditorServices() noexcept;
FoliageEditorState& GetEditorState() noexcept;

KiteFoliage::NativeFoliageVolume* LookupFoliageVolume(std::uint64_t sceneId, std::uint64_t entityId);

void PushFoliageCompoundUndo(std::uint64_t sceneId,
                             std::uint64_t entityId,
                             const char* label,
                             std::vector<FoliageStrokeDelta> dabs);

void PushFoliageDeltaUndo(std::uint64_t sceneId,
                          std::uint64_t entityId,
                          const char* label,
                          FoliageStrokeDelta delta);

FoliageVolumeSnapshot CaptureVolumeSnapshot(const KiteFoliage::NativeFoliageVolume& vol,
                                            bool includeCellsAndOverrides);

void PushFoliageVolumeSnapshotUndo(std::uint64_t sceneId,
                                   std::uint64_t entityId,
                                   const char* label,
                                   FoliageVolumeSnapshot before,
                                   FoliageVolumeSnapshot after);

void DrawSpeciesStudioContent(KiteFoliage::NativeFoliageVolume* vol,
                              std::uint64_t sceneId,
                              std::uint64_t entityId);

void DrawSpeciesStudioPanel(void* user, const Kite::SDK::EditorPanelContextPOD* ctx);
void DrawFoliageInspectorFull(void* user, Kite::SDK::EntityRef entity, void* component);

} // namespace KiteFoliageEditor
