#pragma once
#include <Kite/Export.hpp>

#include <Kite/Types.hpp>
#include <string>
#include <string_view>
#include <vector>
#include <filesystem>
#include <glm/glm.hpp>

namespace Kite {

    struct TerrainAsset {
        std::string Name = "NewTerrain";
        glm::vec2 Size{ 1024.0f, 1024.0f };
        float HeightScale = 60.0f;
        std::string Heightmap;
        std::vector<std::string> Layers;

        KITE_API static bool Load(const std::filesystem::path& filepath, TerrainAsset& outAsset);
        KITE_API static bool Save(const std::filesystem::path& filepath, const TerrainAsset& asset);
        KITE_API static std::string Serialize(const TerrainAsset& asset);
        KITE_API static bool Deserialize(std::string_view source, TerrainAsset& outAsset);
    };

} // namespace Kite
