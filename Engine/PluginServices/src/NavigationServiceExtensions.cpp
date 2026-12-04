#include "PluginServicesInternal.hpp"
#include <glm/glm.hpp>

namespace Kite::PluginServicesDetail {

void InitNavigationServiceExtensions(PluginServiceSession::State& state) {
    state.NavApi.InvalidateWalkableBounds = [](void* user,
                                               std::uint64_t owner,
                                               std::uint64_t sceneId,
                                               const float* boundsMin3,
                                               const float* boundsMax3) -> SDK::NavStatus {
        auto* st = static_cast<PluginServiceSession::State*>(user);
        if (!st) return SDK::NavStatus::InactiveScope;
        if (st->Thread != std::this_thread::get_id() || JobSystem::GetActiveTaskDepth() != 0)
            return SDK::NavStatus::WrongThread;
        if (!st->Access(owner)) return SDK::NavStatus::InactiveScope;
        if (!IsFiniteFloat3(boundsMin3) || !IsFiniteFloat3(boundsMax3))
            return SDK::NavStatus::InvalidArgument;

        SceneData* sd = SceneData::FindInstance(sceneId);
        if (!sd) return SDK::NavStatus::SceneMismatchOrReloaded;
        Scene* targetScene = sd->GetRuntimeScene();
        if (!targetScene) targetScene = dynamic_cast<Scene*>(sd);
        if (!targetScene) return SDK::NavStatus::Unavailable;

        const glm::vec3 bmin{ boundsMin3[0], boundsMin3[1], boundsMin3[2] };
        const glm::vec3 bmax{ boundsMax3[0], boundsMax3[1], boundsMax3[2] };
        SceneNavigationBridge::InvalidateWalkableBounds(*targetScene, bmin, bmax);
        return SDK::NavStatus::Ok;
    };
}

} // namespace Kite::PluginServicesDetail
