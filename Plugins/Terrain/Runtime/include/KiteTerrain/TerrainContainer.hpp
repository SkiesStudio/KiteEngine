#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <cstdint>
#include <vector>

namespace KiteTerrain {

struct TerrainContainer {
    static bool SerializeToBytes(const NativeTerrain& terrain,
                                 const Kite::SDK::AssetIOService* assetIO,
                                 std::uint64_t owner,
                                 std::vector<std::uint8_t>& outBytes);

    static bool DeserializeFromBytes(const std::uint8_t* bytes,
                                     std::size_t byteCount,
                                     const Kite::SDK::AssetIOService* assetIO,
                                     std::uint64_t owner,
                                     NativeTerrain& outTerrain);

    static bool SaveToVfsProject(const char* projectRelativePath,
                                 const NativeTerrain& terrain,
                                 const Kite::SDK::AssetIOService* assetIO,
                                 std::uint64_t owner);

    static bool LoadFromVfs(const char* virtualPath,
                            const Kite::SDK::AssetIOService* assetIO,
                            std::uint64_t owner,
                            NativeTerrain& outTerrain);

    // Partial chunk height streaming via AssetIOService::ReadVfsBinaryRange.
    static bool LoadChunkHeightsRangeFromVfs(const char* virtualPath,
                                             std::uint32_t chunkIndex,
                                             const Kite::SDK::AssetIOService* assetIO,
                                             std::uint64_t owner,
                                             std::vector<float>& outChunkHeights,
                                             std::uint32_t& outChunkSide);
};

} // namespace KiteTerrain
