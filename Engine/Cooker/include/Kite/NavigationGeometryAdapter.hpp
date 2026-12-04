#pragma once
#include <Kite/Export.hpp>
#include <Kite/Navigation/NavGeometryBuilder.hpp>
#include <Kite/Navigation/NavTypes.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace Kite {

    struct ExtractedNavVolume {
        uint64_t VolumeEntityUUID = 0;
        int32_t Priority = 0;
        bool EnableDynamicObstacles = true;
        uint32_t GeometrySourceMask = 0x7u;
        uint32_t MaxTileRebuildsPerTick = 4;
        std::string BakedAssetPath;
        uint64_t BakedAssetUUID = 0;
        glm::vec3 BoundsMin{ 0.0f };
        glm::vec3 BoundsMax{ 0.0f };
        std::vector<Navigation::NavAgentProfile> AgentProfiles;
        std::array<float, static_cast<size_t>(Navigation::NavAreaId::MaxAreas)> AreaCosts{};
        std::vector<Navigation::SurfaceAreaRule> SurfaceRules;
        Navigation::NavGeometryInput Geometry;
    };

    struct ExtractedSceneNavigation {
        bool HasTerrainPluginComponents = false;
        std::unordered_set<uint32_t> ReferencedAgentTypeIds;
        std::vector<ExtractedNavVolume> Volumes;
    };

    class NavigationGeometryAdapter {
    public:
        static bool ExtractFromSceneString(std::string_view sceneText,
                                           const std::filesystem::path& sceneFilePath,
                                           ExtractedSceneNavigation& outResult,
                                           std::string* outError = nullptr);

        static bool ExtractFromSceneFile(const std::filesystem::path& sceneFilePath,
                                         ExtractedSceneNavigation& outResult,
                                         std::string* outError = nullptr);
    };

} // namespace Kite
