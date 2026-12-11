#pragma once
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace Kite {
class Entity;
class SceneTransactionHistory;

struct PluginViewportOverlayLine {
    std::array<float, 3> From{0.0f, 0.0f, 0.0f};
    std::array<float, 3> To{0.0f, 0.0f, 0.0f};
    std::array<float, 4> Color{1.0f, 1.0f, 1.0f, 1.0f};
    bool DepthTest = false;
};

struct EditorViewportToolHostCallbacks {
    void* User = nullptr;
    bool (*CanDraw)(void* user) = nullptr;
    bool (*DragVec3)(void* user, const char* label, float* values3, float speed) = nullptr;
    bool (*SliderFloat)(void* user, const char* label, float* value, float minValue, float maxValue) = nullptr;
    bool (*Checkbox)(void* user, const char* label, std::uint8_t* value) = nullptr;
    bool (*Combo)(void* user, const char* label, std::int32_t* currentItem, const char* const* items, std::uint32_t itemCount) = nullptr;
    bool (*AssetPicker)(void* user, const char* label, char* pathBuffer, std::uint32_t bufferBytes, const char* extensionFilter) = nullptr;
    bool (*ManipulatePointGizmo)(void* user, std::uint32_t op, float* inOutWorldPos3,
                                 std::uint8_t* outActive, std::uint8_t* outFinished) = nullptr;
};

struct EditorPanelHostCallbacks {
    void* User = nullptr;
    bool (*CanDraw)(void* user) = nullptr;
    void (*BeginPanelDrawScope)(void* user, std::uint64_t owner) = nullptr;
    void (*EndPanelDrawScope)(void* user) = nullptr;
    bool (*SelectEntity)(void* user, std::uint64_t sceneId, std::uint64_t entityUUID) = nullptr;
    bool (*CreateEntityWithComponent)(void* user, std::uint64_t owner, std::uint64_t sceneId, const char* displayName,
                                      const char* typeId, std::uint64_t* outEntityUUID) = nullptr;
    bool (*SectionHeader)(void* user, const char* label, bool defaultOpen) = nullptr;
    void (*Separator)(void* user) = nullptr;
    void (*SameLine)(void* user, float spacing) = nullptr;
    void (*Spacing)(void* user) = nullptr;
    void (*BeginDisabled)(void* user, bool disabled) = nullptr;
    void (*EndDisabled)(void* user) = nullptr;
    bool (*BeginTabBar)(void* user, const char* id) = nullptr;
    bool (*BeginTabItem)(void* user, const char* label) = nullptr;
    void (*EndTabItem)(void* user) = nullptr;
    void (*EndTabBar)(void* user) = nullptr;
    void (*Text)(void* user, const char* text) = nullptr;
    void (*TextColored)(void* user, SDK::EditorPanelTone tone, const char* text) = nullptr;
    void (*Tooltip)(void* user, const char* text) = nullptr;
    bool (*Button)(void* user, const char* label) = nullptr;
    bool (*ToggleButton)(void* user, const char* label, std::uint8_t* inOutActive) = nullptr;
    bool (*Checkbox)(void* user, const char* label, std::uint8_t* inOutValue) = nullptr;
    bool (*DragFloat)(void* user, const char* label, float* value, float speed) = nullptr;
    bool (*DragInt)(void* user, const char* label, std::int32_t* value, float speed, std::int32_t minVal, std::int32_t maxVal) = nullptr;
    bool (*SliderFloat)(void* user, const char* label, float* value, float minVal, float maxVal) = nullptr;
    bool (*SliderInt)(void* user, const char* label, std::int32_t* value, std::int32_t minVal, std::int32_t maxVal) = nullptr;
    bool (*Combo)(void* user, const char* label, std::int32_t* currentItem, const char* const* items, std::uint32_t itemCount) = nullptr;
    bool (*SegmentedButtons)(void* user, const char* id, std::int32_t* inOutCurrentIndex,
                             const char* const* labels, std::uint32_t count, std::uint32_t columns) = nullptr;
    bool (*ColorEdit4)(void* user, const char* label, float* rgba4) = nullptr;
    bool (*InputText)(void* user, const char* label, char* buffer, std::uint32_t bufferBytes) = nullptr;
    bool (*AssetDropPicker)(void* user, const char* label, char* pathBuffer, std::uint32_t bufferBytes, const char* extensionFilter) = nullptr;
    bool (*ViewportToolIconButton)(void* user, const char* id, const char* iconName, const char* shortLabel,
                                   const char* tooltip, bool active) = nullptr;
    bool (*RegisterPluginIconSvg)(void* user, const char* iconName, const char* svgContent) = nullptr;
    void (*UnregisterPluginIcon)(void* user, const char* iconName) = nullptr;
    void (*OpenToolPopover)(void* user, const char* id) = nullptr;
    bool (*BeginToolPopover)(void* user, const char* id) = nullptr;
    void (*EndToolPopover)(void* user) = nullptr;
    bool (*CompactSliderFloat)(void* user, const char* label, float* value, float minVal, float maxVal,
                               float width, const char* format) = nullptr;
    bool (*CompactSliderInt)(void* user, const char* label, std::int32_t* value,
                             std::int32_t minVal, std::int32_t maxVal, float width) = nullptr;
    bool (*SelectAsset)(void* user, const char* assetPath) = nullptr;
};

struct RegisteredEditorPanelInfo {
    std::string PanelId;
    std::string Title;
    std::string ShortLabel;
    std::string IconName;
    std::string Tooltip;
    std::string LinkedViewportToolId;
    std::string TargetComponentTypeId;
    SDK::EditorPanelKind Kind = SDK::EditorPanelKind::UtilityPanel;
    SDK::EditorPanelSlot DefaultSlot = SDK::EditorPanelSlot::ViewportToolbar;
    std::int32_t SortOrder = 0;
    std::uint64_t Owner = 0;
    bool Open = false;
    bool ActiveMode = false;
    bool HasViewportBottomBar = false;
};

struct RegisteredEntityTemplateInfo {
    std::string TemplateId;
    std::string DisplayName;
    std::string Category;
    std::string IconName;
    std::string ComponentTypeId;
    std::string ActivatePanelId;
    std::array<float, 3> DefaultPosition{0.0f, 0.0f, 0.0f};
    std::int32_t SortOrder = 0;
    std::uint64_t Owner = 0;
};

struct RegisteredPluginIconInfo {
    std::string IconName;
    std::string SvgContent;
    std::uint64_t Owner = 0;
};

bool ValidatePluginAssetDocument(const std::filesystem::path& path, std::string& error);
class PluginServiceSession final {
public:
    struct State;
    explicit PluginServiceSession(PluginRuntime::RegistrationRegistry& registry);
    ~PluginServiceSession();
    PluginServiceSession(const PluginServiceSession&) = delete;
    PluginServiceSession& operator=(const PluginServiceSession&) = delete;
    bool Bind(std::string& error);
    void Attach(PluginRuntime::LoadRequest& request) const;
    void Drain();
    void RehydrateScenes();
    void Quiesce();
    void ResumeJobs();
    void Stop();
    const SDK::RuntimeServices& Services() const;
    void SetEditorServices(const SDK::EditorServices* services, std::shared_ptr<void> lifetime);
    void SetEditorViewportToolHost(const EditorViewportToolHostCallbacks* host, std::shared_ptr<void> lifetime);
    void SetEditorPanelHost(const EditorPanelHostCallbacks* host, std::shared_ptr<void> lifetime);
    void SetSceneTransactionHistory(std::uint64_t sceneId, SceneTransactionHistory* history);
    bool QueryViewportToolCapture(std::uint64_t sceneId, std::uint64_t selectedEntityUUID, const SDK::ViewportMouseStatePOD& mouse) const;
    bool DispatchViewportToolFrame(std::uint64_t sceneId, std::uint64_t selectedEntityUUID, const SDK::ViewportMouseStatePOD& mouse, bool allowInput, bool* outConsumedInput = nullptr);
    void ExtractViewportToolOverlayLines(std::uint64_t sceneId, std::vector<PluginViewportOverlayLine>& outLines) const;
    void GetRegisteredEditorPanels(std::vector<RegisteredEditorPanelInfo>& outPanels) const;
    std::string GetActiveViewportModePanelId() const;
    std::string GetActiveViewportModeTitle() const;
    bool SetActiveViewportModePanel(const char* panelId, std::uint64_t sceneId, std::uint64_t selectedEntityUUID, bool isPlayMode);
    bool SetEditorPanelOpen(const char* panelId, bool open);
    bool IsEditorPanelOpen(const char* panelId) const;
    void SetViewportModeSuspendedForPlay(bool suspended, std::uint64_t sceneId, std::uint64_t selectedEntityUUID);
    bool IsViewportModeSuspendedForPlay() const;
    std::uint64_t ResolveActiveModeTargetEntity(std::uint64_t sceneId, std::uint64_t selectedEntityUUID) const;
    bool DrawRegisteredEditorPanel(const char* panelId, std::uint64_t sceneId, std::uint64_t selectedEntityUUID, bool isPlayMode);
    bool DrawRegisteredEditorPanelBottomBar(const char* panelId, std::uint64_t sceneId, std::uint64_t selectedEntityUUID, bool isPlayMode);
    void GetRegisteredEntityTemplates(std::vector<RegisteredEntityTemplateInfo>& outTemplates) const;
    void GetRegisteredPluginIcons(std::vector<RegisteredPluginIconInfo>& outIcons) const;
    bool HasComponentOnEntity(std::uint64_t sceneId, std::uint64_t entityUUID, const char* typeId) const;
private:
    std::shared_ptr<State> m_State;
};
}
