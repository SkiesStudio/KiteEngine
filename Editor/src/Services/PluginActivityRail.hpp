#pragma once

#include <Kite/PluginServices.hpp>
#include <imgui.h>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace Kite {

class PluginActivityRail final {
public:
    static constexpr float kRailWidth = 38.0f;

    float GetRailWidth(const PluginServiceSession* services) const;

    void RenderRail(PluginServiceSession& services,
                    ImVec2 pos,
                    float height,
                    std::uint64_t sceneId,
                    std::uint64_t selectedUUID,
                    bool isPlayMode);

    void RenderOpenPanels(PluginServiceSession& services,
                          ImGuiID leftDockId,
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
