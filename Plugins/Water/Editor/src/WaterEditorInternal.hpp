#pragma once

#include <Kite/PluginSDK.hpp>
#include <KiteWater/WaterEditorCAPI.hpp>
#include <cstdint>
#include <string>

namespace KiteWater::Editor {

enum class WaterToolMode : std::int32_t {
    SelectAndEditBoundary = 0,
    AddBoundaryPoint = 1,
    WakeImpulseBrush = 2
};

struct WaterUndoAnchor {
    std::uint64_t SceneId = 0ull;
    std::uint64_t EntityId = 0ull;
    std::uint32_t CompKind = 0u;
    void* ComponentPtr = nullptr;
    std::string Snapshot;
};

struct WaterEditorToolState {
    WaterToolMode Mode = WaterToolMode::SelectAndEditBoundary;
    std::uint32_t SelectedBoundaryIdx = UINT32_MAX;
    bool DraggingBoundaryPoint = false;
    float WakeBrushRadius = 2.0f;
    float WakeBrushStrength = 1.5f;
    WaterUndoAnchor UndoAnchor{};
};

extern const Kite::SDK::EditorServices* EditorSvc;
extern const Kite::SDK::RuntimeServices* RuntimeSvc;
extern const Kite::SDK::EditorViewportToolService* ViewportToolsSvc;
extern const Kite::SDK::EditorPanelService* PanelSvc;
extern const Kite::SDK::WorldQueryService* WorldQuerySvc;
extern std::uint64_t EditorOwner;
extern WaterEditorToolState ToolState;

inline constexpr const char* kWaterToolId = "kite.water/WaterTool";
inline constexpr const char* kWaterPanelId = "kite.water/WaterToolPanel";

std::string CaptureWaterSnapshot(std::uint32_t kind, const void* comp);
const std::string& EnsureWaterUndoAnchor(std::uint32_t kind, std::uint64_t sceneId, std::uint64_t entityId, void* comp);
void PushWaterUndoSnapshot(std::uint32_t kind,
                           std::uint64_t sceneId,
                           std::uint64_t entityId,
                           const char* label,
                           std::string before,
                           std::string after);

const char* ComponentTypeIdForKind(std::uint32_t kind) noexcept;

void DrawOceanInspector(void*, Kite::SDK::EntityRef entity, void* value);
void DrawLakeInspector(void*, Kite::SDK::EntityRef entity, void* value);
void DrawWaterVolumeInspector(void*, Kite::SDK::EntityRef entity, void* value);
void DrawBuoyancyInspector(void*, Kite::SDK::EntityRef entity, void* value);
void DrawWakeEmitterInspector(void*, Kite::SDK::EntityRef entity, void* value);

bool WaterToolIsActive(void*, std::uint64_t sceneId, std::uint64_t selectedEntityUUID);
bool WaterToolWantsCapture(void*, std::uint64_t sceneId, const Kite::SDK::ViewportMouseStatePOD* mouse);
bool WaterToolOnViewportEvent(void*, std::uint64_t sceneId, std::uint64_t selectedEntityUUID, const Kite::SDK::ViewportMouseStatePOD* mouse);
void WaterToolOnDrawOverlay(void*, std::uint64_t sceneId, std::uint64_t selectedEntityUUID, const Kite::SDK::ViewportMouseStatePOD* mouse);
void DrawWaterToolPanel(void*, const Kite::SDK::EditorPanelContextPOD* ctx);
void OnWaterToolPanelActivated(void*, const Kite::SDK::EditorPanelContextPOD* ctx);
void OnWaterToolPanelDeactivated(void*, const Kite::SDK::EditorPanelContextPOD* ctx);

} // namespace KiteWater::Editor
