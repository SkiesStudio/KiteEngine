#pragma once
#include <Kite/PluginSDK.hpp>
#include <array>
#include <cstdint>
#include <string>

namespace KiteTerrain {

struct NativeTerrain;
struct TerrainLayerInfo;

struct ResolvedTerrainMaterialAsset {
    std::string Name;
    std::string AlbedoPath;
    std::string NormalPath;
    std::string OrmPath;
    std::string HeightPath;
    std::string DetailNormalPath;
    std::string RoughnessPath;
    std::string MetallicPath;
    std::string AoPath;

    bool IsPackedOrm = false;
    bool PackedGeneratedOrm = false;
    bool HasHeightMap = false;
    bool PackOrmHeightInAlpha = false;

    std::array<float, 3> AlbedoRgb{1.0f, 1.0f, 1.0f};
    float TilingScale = 0.25f;
    float RoughnessScale = 1.0f;
    float MetallicScale = 0.0f;
    float NormalStrength = 1.0f;
    float HeightScale = 0.04f;
    float DisplacementMagnitude = 0.0f;
    float DisplacementCenter = 0.5f;
    std::uint32_t ReliefMode = 0u;
    std::uint64_t ContentHash = 0ull;
    std::string StatusMessage;
};

bool ResolveMaterialAssetForTerrainLayer(const Kite::SDK::AssetIOService* assetIO,
                                         std::uint64_t owner,
                                         const char* materialAssetPath,
                                         bool writePackedOrmPng,
                                         ResolvedTerrainMaterialAsset& outResult,
                                         std::string& outError);

bool ComputeMaterialAssetChainHash(const Kite::SDK::AssetIOService* assetIO,
                                   std::uint64_t owner,
                                   const std::string& materialAssetPath,
                                   std::uint64_t& outHash);

void ApplyResolvedMaterialAssetToLayer(TerrainLayerInfo& layer,
                                         const ResolvedTerrainMaterialAsset& resolved);

// Refreshes any TerrainLayerInfo whose MaterialPath is non-empty and SyncFromMaterialAsset == true.
// Returns true if one or more layers updated from modified .kiteasset sources.
bool SyncLinkedMaterialAssets(const Kite::SDK::AssetIOService* assetIO,
                              std::uint64_t owner,
                              NativeTerrain& terrain,
                              bool forceResync = false);

} // namespace KiteTerrain
