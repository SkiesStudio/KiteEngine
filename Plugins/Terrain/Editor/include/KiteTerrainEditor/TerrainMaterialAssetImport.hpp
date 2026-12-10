#pragma once

#include <Kite/SDK/AssetIO.hpp>

#include <cstdint>
#include <string>

namespace KiteTerrainEditor {

/**
 * @brief Terrain layer parameters resolved from a Material or MaterialInstance .kiteasset file.
 */
struct TerrainLayerMaterialResolution {
    std::string Name;
    std::string AlbedoPath;
    std::string NormalPath;
    std::string OrmPath;
    std::string StatusMessage;
    float AlbedoRgb[3]{1.0f, 1.0f, 1.0f};
    float TilingScale = 0.25f;
    float RoughnessScale = 1.0f;
    float MetallicScale = 0.0f;
    bool PackedGeneratedOrm = false;
};

/**
 * @brief Resolves a Material or MaterialInstance .kiteasset file into Terrain layer properties.
 *
 * Reads maps and PBR scalar values through AssetIOService. When the material uses SeparateMaps
 * (occlusionMap / roughnessMap / metallicMap without an ormMap), synthesizes a packed
 * <MatName>_ORM.png (R=AO, G=Roughness, B=Metallic) into the project AssetDirectory.
 */
bool ResolveMaterialAssetForTerrainLayer(const Kite::SDK::AssetIOService* assetIO,
                                         std::uint64_t owner,
                                         const char* materialAssetPath,
                                         TerrainLayerMaterialResolution& outResult,
                                         std::string& outError);

} // namespace KiteTerrainEditor
