#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace KiteTerrain {

struct TerrainNaniteTileSubmission {
    std::uint64_t TileId = 0ull;
    std::int32_t TileX = 0;
    std::int32_t TileZ = 0;
    std::uint64_t ContentRevision = 1ull;
    bool PreviewMode = false;
    bool CastsShadows = true;
    std::int32_t QuantizeStepShift = -13;
    std::string MaterialPath;
    std::string CookedVPAGVfsPath;
};

/// Plugin-side SDK bridge for registering border-locked Nanite Landscape tiles
/// and live dual-mode sculpt transitions (PatchLODPreview <-> NaniteVirtualTile).
class TerrainNaniteBridge {
public:
    static std::uint64_t MakeTileId(std::uint64_t entityId, std::uint32_t chunkIdx) noexcept {
        return (entityId & 0xFFFFFFFFull) << 32u | static_cast<std::uint64_t>(chunkIdx + 1u);
    }

    static bool SubmitChunkAsNaniteTile(
        const Kite::SDK::ProceduralGeometryService* procGeo,
        std::uint64_t owner,
        const NativeTerrain& terrain,
        std::uint32_t chunkX,
        std::uint32_t chunkZ,
        const double terrainOriginD[3],
        const TerrainNaniteTileSubmission& submission);

    static bool UpdateChunkSplatPage(
        const Kite::SDK::ProceduralGeometryService* procGeo,
        std::uint64_t owner,
        const NativeTerrain& terrain,
        std::uint32_t chunkX,
        std::uint32_t chunkZ,
        std::int32_t logicalTileX,
        std::int32_t logicalTileZ,
        std::uint64_t revision);

    static bool BeginSculptStroke(
        const Kite::SDK::ProceduralGeometryService* procGeo,
        std::uint64_t owner,
        NativeTerrain& terrain,
        std::uint32_t chunkIdx,
        const double terrainOriginD[3]);

    static bool EndSculptStroke(
        const Kite::SDK::ProceduralGeometryService* procGeo,
        std::uint64_t owner,
        NativeTerrain& terrain,
        std::uint32_t chunkIdx,
        const double terrainOriginD[3],
        std::uint64_t revision);

    static bool UnregisterChunkTile(
        const Kite::SDK::ProceduralGeometryService* procGeo,
        std::uint64_t owner,
        std::uint64_t sceneId,
        std::uint64_t tileId);

    static bool TryResolveCookedTileVfsPath(
        const Kite::SDK::AssetIOService* assetIO,
        std::uint64_t owner,
        const char* keyHex16,
        std::uint32_t tileX,
        std::uint32_t tileZ,
        std::string& outVfsPath);
};

} // namespace KiteTerrain
