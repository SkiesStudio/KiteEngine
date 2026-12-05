#pragma once
#include <entt/entt.hpp>
#include <cstdint>
#include <mutex>
#include <string>

namespace Kite {

    class Scene;

    class NavMeshBakerPanel {
    public:
        void OnImGuiRender(Scene* scene, bool* pOpen = nullptr);

    private:
        entt::entity m_SelectedVolume = entt::null;
        std::mutex m_StatusMutex;
        std::string m_StatusMessage = "Ready";
        bool m_LastBakeSucceeded = true;

        bool m_HasStaleCheck = false;
        uint64_t m_CheckedVolumeUuid = 0;
        uint64_t m_CurrentSceneHash = 0;
        uint64_t m_CurrentExternalHash = 0;
        uint64_t m_CurrentConfigHash = 0;
        bool m_HasExternalGeometry = false;
        uint32_t m_LastExtractedTriangles = 0;
    };

} // namespace Kite
