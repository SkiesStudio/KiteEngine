#pragma once
#include <Kite/PluginServices.hpp>
#include <Kite/Entity.hpp>
#include <functional>
#include <memory>
#include <string>

namespace Kite {

struct PluginSceneHostCallbacks {
    std::function<bool(std::uint64_t sceneId, std::uint64_t entityUUID)> SelectEntity;
    std::function<bool(std::uint64_t owner, std::uint64_t sceneId, const char* displayName, const char* typeId, std::uint64_t* outEntityUUID)>
        CreateEntityWithComponent;
    std::function<bool(const char* assetPath)> SelectAsset;
};

class PluginEditorServices final {
public:
    struct State;
    PluginEditorServices(PluginServiceSession& runtime, PluginRuntime::RegistrationRegistry& registry);
    ~PluginEditorServices();
    bool Bind(std::string& error);
    void Stop();
    void SetSceneHostCallbacks(PluginSceneHostCallbacks callbacks);
    void SetViewportGizmoContext(const float* view16, const float* proj16,
                                 float rectX, float rectY, float rectW, float rectH,
                                 bool enabled);
    bool DrawComponents(Entity entity);
    bool DrawAddComponents(Entity entity);
private:
    PluginServiceSession& m_Runtime;
    std::shared_ptr<State> m_State;
};

} // namespace Kite
