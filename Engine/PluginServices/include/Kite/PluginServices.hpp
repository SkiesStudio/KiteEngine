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
    void SetSceneTransactionHistory(std::uint64_t sceneId, SceneTransactionHistory* history);
    bool QueryViewportToolCapture(std::uint64_t sceneId, std::uint64_t selectedEntityUUID, const SDK::ViewportMouseStatePOD& mouse) const;
    bool DispatchViewportToolFrame(std::uint64_t sceneId, std::uint64_t selectedEntityUUID, const SDK::ViewportMouseStatePOD& mouse, bool allowInput, bool* outConsumedInput = nullptr);
    void ExtractViewportToolOverlayLines(std::uint64_t sceneId, std::vector<PluginViewportOverlayLine>& outLines) const;
private:
    std::shared_ptr<State> m_State;
};
}
