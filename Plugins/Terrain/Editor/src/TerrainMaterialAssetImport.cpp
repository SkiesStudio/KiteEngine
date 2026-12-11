#include <KiteTerrainEditor/TerrainMaterialAssetImport.hpp>
#include <KiteTerrain/TerrainMaterialAssetSync.hpp>

namespace KiteTerrainEditor {

bool ResolveMaterialAssetForTerrainLayer(const Kite::SDK::AssetIOService* assetIO,
                                         std::uint64_t owner,
                                         const char* materialAssetPath,
                                         TerrainLayerMaterialResolution& outResult,
                                         std::string& outError) {
    outResult = {};
    KiteTerrain::ResolvedTerrainMaterialAsset shared{};
    if (!KiteTerrain::ResolveMaterialAssetForTerrainLayer(
            assetIO, owner, materialAssetPath, true, shared, outError)) {
        return false;
    }
    outResult.Name = std::move(shared.Name);
    outResult.AlbedoPath = std::move(shared.AlbedoPath);
    outResult.NormalPath = std::move(shared.NormalPath);
    outResult.OrmPath = std::move(shared.OrmPath);
    outResult.AlbedoRgb = shared.AlbedoRgb;
    outResult.TilingScale = shared.TilingScale;
    outResult.RoughnessScale = shared.RoughnessScale;
    outResult.MetallicScale = shared.MetallicScale;
    outResult.PackedGeneratedOrm = shared.PackedGeneratedOrm;
    outResult.StatusMessage = std::move(shared.StatusMessage);
    return true;
}

} // namespace KiteTerrainEditor
