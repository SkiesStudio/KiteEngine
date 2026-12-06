#pragma once
#include <Kite/SDK/CoreTypes.hpp>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace Kite::SDK {

enum class EditorViewportToolStatus : std::uint32_t {
    Ok = 0,
    InvalidArgument = 1,
    WrongThread = 2,
    InactiveScope = 3,
    UnsupportedVersion = 4,
    NotAvailable = 5,
    InvalidScene = 6,
    NoHit = 7,
    AlreadyRegistered = 8,
    NotFound = 9
};

struct ViewportRayHitPOD {
    std::uint32_t Hit = 0;
    std::uint32_t IsProceduralFallback = 0;
    float Distance = 0.0f;
    float Position[3]{0.0f, 0.0f, 0.0f};
    float Normal[3]{0.0f, 1.0f, 0.0f};
    std::uint64_t EntityUUID = 0;
    std::uint64_t ProxyId = 0;
};
static_assert(std::is_standard_layout_v<ViewportRayHitPOD> &&
              std::is_trivially_copyable_v<ViewportRayHitPOD>);

struct ViewportMouseStatePOD {
    std::uint32_t StructSize = sizeof(ViewportMouseStatePOD);
    float ViewportX = 0.0f;
    float ViewportY = 0.0f;
    float ViewportWidth = 0.0f;
    float ViewportHeight = 0.0f;
    float RayOrigin[3]{0.0f, 0.0f, 0.0f};
    float RayDirection[3]{0.0f, 0.0f, -1.0f};
    float MouseWheelDelta = 0.0f;
    std::uint8_t LeftDown = 0;
    std::uint8_t LeftPressed = 0;
    std::uint8_t LeftReleased = 0;
    std::uint8_t RightDown = 0;
    std::uint8_t MiddleDown = 0;
    std::uint8_t ShiftHeld = 0;
    std::uint8_t CtrlHeld = 0;
    std::uint8_t AltHeld = 0;
    std::uint8_t Hovered = 0;
    std::uint8_t KeyFlags = 0;
    std::uint8_t Reserved[2]{0, 0};
};
inline constexpr std::uint8_t kViewportKeyFlagDeletePressed = 1u << 0;
inline constexpr std::uint8_t kViewportKeyFlagEscapePressed = 1u << 1;
inline constexpr std::uint8_t kViewportKeyFlagBracketLeftPressed = 1u << 2;
inline constexpr std::uint8_t kViewportKeyFlagBracketRightPressed = 1u << 3;
static_assert(std::is_standard_layout_v<ViewportMouseStatePOD> &&
              std::is_trivially_copyable_v<ViewportMouseStatePOD>);

struct ViewportToolCallbacksPOD {
    std::uint32_t StructSize = sizeof(ViewportToolCallbacksPOD);
    std::uint32_t Version = SDK::Version;
    const char* ToolId = nullptr;
    const char* DisplayName = nullptr;
    void* User = nullptr;
    bool (*IsActive)(void* user, std::uint64_t sceneId, std::uint64_t selectedEntityUUID) = nullptr;
    bool (*WantsCapture)(void* user, std::uint64_t sceneId, const ViewportMouseStatePOD* mouse) = nullptr;
    bool (*OnViewportEvent)(void* user, std::uint64_t sceneId, std::uint64_t selectedEntityUUID, const ViewportMouseStatePOD* mouse) = nullptr;
    void (*OnDrawOverlay)(void* user, std::uint64_t sceneId, std::uint64_t selectedEntityUUID, const ViewportMouseStatePOD* mouse) = nullptr;
    void (*DestroyUser)(void* user) = nullptr;
};
static_assert(std::is_standard_layout_v<ViewportToolCallbacksPOD> &&
              std::is_trivially_copyable_v<ViewportToolCallbacksPOD>);

struct PluginUndoCallbacksPOD {
    std::uint32_t StructSize = sizeof(PluginUndoCallbacksPOD);
    std::uint32_t Version = SDK::Version;
    void* Data = nullptr;
    bool (*Undo)(void* data) = nullptr;
    bool (*Redo)(void* data) = nullptr;
    void (*Destroy)(void* data) = nullptr;
    std::uint32_t EstimatedBytes = 1024u;
};
static_assert(std::is_standard_layout_v<PluginUndoCallbacksPOD> &&
              std::is_trivially_copyable_v<PluginUndoCallbacksPOD>);

struct EditorViewportToolService {
    std::uint32_t StructSize = sizeof(EditorViewportToolService);
    std::uint32_t Version = SDK::Version;
    const char* SdkFingerprint = nullptr;
    void* User = nullptr;
    EditorViewportToolStatus (*RegisterViewportTool)(void* user, std::uint64_t owner,
        const ViewportToolCallbacksPOD* desc) = nullptr;
    EditorViewportToolStatus (*UnregisterViewportTool)(void* user, std::uint64_t owner,
        const char* toolId) = nullptr;
    EditorViewportToolStatus (*SetActiveViewportTool)(void* user, std::uint64_t owner,
        const char* toolId) = nullptr;
    EditorViewportToolStatus (*RaycastViewport)(void* user, std::uint64_t owner,
        std::uint64_t sceneId, const float* rayOrigin3, const float* rayDir3,
        float maxDistance, ViewportRayHitPOD* outHit) = nullptr;
    EditorViewportToolStatus (*DrawGizmoHandle)(void* user, std::uint64_t owner,
        std::uint64_t sceneId, const float* position3, float radius,
        const float* color4, std::uint32_t kind) = nullptr;
    EditorViewportToolStatus (*DrawBrushDecalRing)(void* user, std::uint64_t owner,
        std::uint64_t sceneId, const float* center3, const float* normal3,
        float innerRadius, float outerRadius, const float* color4) = nullptr;
    bool (*DragVec3)(void* user, std::uint64_t owner, const char* label,
        float* values3, float speed) = nullptr;
    bool (*SliderFloat)(void* user, std::uint64_t owner, const char* label,
        float* value, float minValue, float maxValue) = nullptr;
    bool (*Checkbox)(void* user, std::uint64_t owner, const char* label,
        std::uint8_t* value) = nullptr;
    bool (*Combo)(void* user, std::uint64_t owner, const char* label,
        std::int32_t* currentItem, const char* const* items, std::uint32_t itemCount) = nullptr;
    bool (*AssetPicker)(void* user, std::uint64_t owner, const char* label,
        char* pathBuffer, std::uint32_t bufferBytes, const char* extensionFilter) = nullptr;
    EditorViewportToolStatus (*PushPluginUndoCommand)(void* user, std::uint64_t owner,
        std::uint64_t sceneId, const char* label, const PluginUndoCallbacksPOD* callbacks) = nullptr;
    EditorViewportToolStatus (*DrawOverlayLines)(void* user, std::uint64_t owner,
        std::uint64_t sceneId, const DebugLineDesc* lines, std::uint32_t count) = nullptr;
    bool (*ManipulatePointGizmo)(void* user, std::uint64_t owner,
        std::uint64_t sceneId, std::uint32_t op, float* inOutWorldPos3,
        std::uint8_t* outActive, std::uint8_t* outFinished) = nullptr;
};
inline constexpr std::uint32_t kEditorViewportToolServiceV1Size =
    static_cast<std::uint32_t>(offsetof(EditorViewportToolService, DrawOverlayLines));
static_assert(std::is_standard_layout_v<EditorViewportToolService> &&
              std::is_trivially_copyable_v<EditorViewportToolService>);

} // namespace Kite::SDK
