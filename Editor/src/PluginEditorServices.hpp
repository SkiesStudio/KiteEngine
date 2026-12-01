#pragma once
#include <Kite/PluginServices.hpp>
#include <Kite/Entity.hpp>
#include <memory>
namespace Kite {
class PluginEditorServices final {
public:
    struct State;
    PluginEditorServices(PluginServiceSession& runtime, PluginRuntime::RegistrationRegistry& registry);
    ~PluginEditorServices();
    bool Bind(std::string& error);
    void Stop();
    bool DrawComponents(Entity entity);
    bool DrawAddComponents(Entity entity);
private:
    PluginServiceSession& m_Runtime;
    std::shared_ptr<State> m_State;
};
}
