#pragma once
#include <Kite/SDK/CoreTypes.hpp>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace Kite::SDK {

enum class EditorPanelStatus : std::uint32_t {
    Ok = 0,
    InvalidArgument = 1,
    WrongThread = 2,
    InactiveScope = 3,
    UnsupportedVersion = 4,
    NotAvailable = 5,
    InvalidScene = 6,
    AlreadyRegistered = 7,
    NotFound = 8
};

enum class EditorPanelKind : std::uint32_t {
    ViewportMode = 0,
    UtilityPanel = 1
};

enum class EditorPanelSlot : std::uint32_t {
    LeftToolDrawer = 0,
    RightDock = 1,
    BottomDock = 2
};

enum class EditorPanelTone : std::uint32_t {
    Default = 0,
    Muted = 1,
    Accent = 2,
    Success = 3,
    Warning = 4,
    Error = 5
};

struct EditorPanelContextPOD {
    std::uint32_t StructSize = sizeof(EditorPanelContextPOD);
    std::uint32_t Version = SDK::Version;
    std::uint64_t ActiveSceneId = 0;
    std::uint64_t SelectedEntityUUID = 0;
    std::uint64_t PrimaryTargetEntityUUID = 0;
    std::uint8_t IsPlayMode = 0;
    std::uint8_t Reserved[7]{};
};
static_assert(std::is_standard_layout_v<EditorPanelContextPOD> &&
              std::is_trivially_copyable_v<EditorPanelContextPOD>);

struct EditorPanelDescPOD {
    std::uint32_t StructSize = sizeof(EditorPanelDescPOD);
    std::uint32_t Version = SDK::Version;
    const char* PanelId = nullptr;               // Must start with "<plugin-id>/"
    const char* Title = nullptr;                 // Human-readable window title
    const char* ShortLabel = nullptr;            // 2-3 char fallback label if icon unavailable
    const char* IconName = nullptr;              // e.g. "terrain", "foliage", "spline", "vehicle"
    const char* Tooltip = nullptr;
    const char* LinkedViewportToolId = nullptr;  // Optional exclusive viewport tool for ViewportMode
    const char* TargetComponentTypeId = nullptr; // Optional component auto-discovery type ID
    EditorPanelKind Kind = EditorPanelKind::UtilityPanel;
    EditorPanelSlot DefaultSlot = EditorPanelSlot::LeftToolDrawer;
    std::int32_t SortOrder = 0;
    void* User = nullptr;
    void (*Draw)(void* user, const EditorPanelContextPOD* ctx) = nullptr;
    void (*OnActivated)(void* user, const EditorPanelContextPOD* ctx) = nullptr;
    void (*OnDeactivated)(void* user, const EditorPanelContextPOD* ctx) = nullptr;
    void (*DestroyUser)(void* user) = nullptr;
};
static_assert(std::is_standard_layout_v<EditorPanelDescPOD> &&
              std::is_trivially_copyable_v<EditorPanelDescPOD>);

struct EditorPanelService {
    std::uint32_t StructSize = sizeof(EditorPanelService);
    std::uint32_t Version = SDK::Version;
    const char* SdkFingerprint = nullptr;
    void* User = nullptr;

    // Panel & Exclusive Mode Lifecycle
    EditorPanelStatus (*RegisterPanel)(void* user, std::uint64_t owner, const EditorPanelDescPOD* desc) = nullptr;
    EditorPanelStatus (*UnregisterPanel)(void* user, std::uint64_t owner, const char* panelId) = nullptr;
    EditorPanelStatus (*SetActiveMode)(void* user, std::uint64_t owner, const char* panelId) = nullptr;
    std::uint32_t (*GetActiveMode)(void* user, std::uint64_t owner, char* outPanelId, std::uint32_t bufferBytes) = nullptr;
    EditorPanelStatus (*SetPanelOpen)(void* user, std::uint64_t owner, const char* panelId, bool open) = nullptr;
    bool (*IsPanelOpen)(void* user, std::uint64_t owner, const char* panelId) = nullptr;

    // Scene Auto-Discovery & Undo-Safe Entity Actions
    EditorPanelStatus (*FindEntitiesWithComponent)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                   const char* typeId, std::uint64_t* outEntityUUIDs,
                                                   std::uint32_t maxCount, std::uint32_t* outTotalCount) = nullptr;
    EditorPanelStatus (*SelectEntity)(void* user, std::uint64_t owner, std::uint64_t sceneId, std::uint64_t entityUUID) = nullptr;
    EditorPanelStatus (*CreateEntityWithComponent)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                   const char* displayName, const char* typeId,
                                                   std::uint64_t* outEntityUUID) = nullptr;

    // Host-Drawn M40 Widgets (Valid inside Panel Draw & Inspector Draw)
    bool (*SectionHeader)(void* user, std::uint64_t owner, const char* label, bool defaultOpen) = nullptr;
    void (*Separator)(void* user, std::uint64_t owner) = nullptr;
    void (*SameLine)(void* user, std::uint64_t owner, float spacing) = nullptr;
    void (*Spacing)(void* user, std::uint64_t owner) = nullptr;
    void (*BeginDisabled)(void* user, std::uint64_t owner, bool disabled) = nullptr;
    void (*EndDisabled)(void* user, std::uint64_t owner) = nullptr;
    bool (*BeginTabBar)(void* user, std::uint64_t owner, const char* id) = nullptr;
    bool (*BeginTabItem)(void* user, std::uint64_t owner, const char* label) = nullptr;
    void (*EndTabItem)(void* user, std::uint64_t owner) = nullptr;
    void (*EndTabBar)(void* user, std::uint64_t owner) = nullptr;
    void (*Text)(void* user, std::uint64_t owner, const char* text) = nullptr;
    void (*TextColored)(void* user, std::uint64_t owner, EditorPanelTone tone, const char* text) = nullptr;
    void (*Tooltip)(void* user, std::uint64_t owner, const char* text) = nullptr;
    bool (*Button)(void* user, std::uint64_t owner, const char* label) = nullptr;
    bool (*ToggleButton)(void* user, std::uint64_t owner, const char* label, std::uint8_t* inOutActive) = nullptr;
    bool (*Checkbox)(void* user, std::uint64_t owner, const char* label, std::uint8_t* inOutValue) = nullptr;
    bool (*DragFloat)(void* user, std::uint64_t owner, const char* label, float* value, float speed) = nullptr;
    bool (*DragInt)(void* user, std::uint64_t owner, const char* label, std::int32_t* value, float speed,
                    std::int32_t minVal, std::int32_t maxVal) = nullptr;
    bool (*SliderFloat)(void* user, std::uint64_t owner, const char* label, float* value, float minVal, float maxVal) = nullptr;
    bool (*SliderInt)(void* user, std::uint64_t owner, const char* label, std::int32_t* value,
                      std::int32_t minVal, std::int32_t maxVal) = nullptr;
    bool (*Combo)(void* user, std::uint64_t owner, const char* label, std::int32_t* currentItem,
                  const char* const* items, std::uint32_t itemCount) = nullptr;
    bool (*SegmentedButtons)(void* user, std::uint64_t owner, const char* id, std::int32_t* inOutCurrentIndex,
                             const char* const* labels, std::uint32_t count, std::uint32_t columns) = nullptr;
    bool (*ColorEdit4)(void* user, std::uint64_t owner, const char* label, float* rgba4) = nullptr;
    bool (*InputText)(void* user, std::uint64_t owner, const char* label, char* buffer, std::uint32_t bufferBytes) = nullptr;
    bool (*AssetDropPicker)(void* user, std::uint64_t owner, const char* label, char* pathBuffer,
                            std::uint32_t bufferBytes, const char* extensionFilter) = nullptr;
};
static_assert(std::is_standard_layout_v<EditorPanelService> &&
              std::is_trivially_copyable_v<EditorPanelService>);

} // namespace Kite::SDK
