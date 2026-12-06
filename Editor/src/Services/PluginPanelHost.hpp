#pragma once

#include <Kite/PluginServices.hpp>
#include <imgui.h>
#include <cstdint>
#include <string>
#include <unordered_set>

namespace Kite {

class PluginPanelHost final {
public:
    void RenderUtilityPanels(PluginServiceSession& services,
                             ImGuiID rightDockId,
                             ImGuiID bottomDockId,
                             std::uint64_t sceneId,
                             std::uint64_t selectedUUID,
                             bool isPlayMode);

    void DrawWindowMenuItems(PluginServiceSession& services,
                             std::uint64_t sceneId,
                             std::uint64_t selectedUUID,
                             bool isPlayMode);

    void ResetDockCache() { m_DockedOnce.clear(); }

private:
    std::unordered_set<std::string> m_DockedOnce;
};

} // namespace Kite
