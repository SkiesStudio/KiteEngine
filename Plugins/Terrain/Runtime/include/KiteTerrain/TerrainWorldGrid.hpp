#pragma once
#include <KiteTerrain/TerrainContainer.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace KiteTerrain {

struct TerrainTileCoord {
    std::int32_t X = 0;
    std::int32_t Z = 0;

    bool operator==(const TerrainTileCoord& other) const noexcept {
        return X == other.X && Z == other.Z;
    }

    bool operator<(const TerrainTileCoord& other) const noexcept {
        if (X != other.X) return X < other.X;
        return Z < other.Z;
    }
};

struct TerrainTileCoordHash {
    std::size_t operator()(const TerrainTileCoord& c) const noexcept {
        const std::uint64_t x = static_cast<std::uint32_t>(c.X);
        const std::uint64_t z = static_cast<std::uint32_t>(c.Z);
        std::uint64_t h = (x << 32) ^ z;
        h ^= (h >> 33);
        h *= 0xff51afd7ed558ccduLL;
        h ^= (h >> 33);
        h *= 0xc4ceb9fe1a85ec53uLL;
        h ^= (h >> 33);
        return static_cast<std::size_t>(h);
    }
};

/**
 * @brief Unbounded multi-tile authored + deterministic procedural infinite terrain grid (M43-A1.1).
 */
class TerrainWorldGrid {
public:
    void Configure(const TerrainWorldGridConfig& config);
    const TerrainWorldGridConfig& GetConfig() const noexcept { return m_Config; }

    double TileWorldSpan() const noexcept;
    TerrainTileCoord WorldToTileCoordD(double worldX, double worldZ) const noexcept;
    void GetTileOriginD(TerrainTileCoord coord, double& outOriginX, double& outOriginZ) const noexcept;

    void RegisterAuthoredTile(TerrainTileCoord coord, std::string vfsPath);
    bool UnregisterAuthoredTile(TerrainTileCoord coord);
    bool HasAuthoredTile(TerrainTileCoord coord) const;
    std::string GetAuthoredTilePath(TerrainTileCoord coord) const;
    void ClearAuthoredTiles();
    std::uint32_t GetAuthoredTileCount() const noexcept { return static_cast<std::uint32_t>(m_AuthoredTiles.size()); }

    // Deterministic double-precision procedural evaluation (continuous across arbitrary tile borders)
    float EvaluateProceduralHeightD(double worldX, double worldZ) const noexcept;
    void EvaluateProceduralSurfaceD(double worldX, double worldZ,
                                  float& outHeight,
                                  float outNormal[3],
                                  std::uint8_t outSplat8[8]) const noexcept;

    // Sparse edit deltas for procedural tiles
    void RecordSparseHeightDelta(TerrainTileCoord coord, std::uint32_t vx, std::uint32_t vz, float heightDelta);
    float GetSparseHeightDelta(TerrainTileCoord coord, std::uint32_t vx, std::uint32_t vz) const noexcept;
    bool HasSparseDeltasForTile(TerrainTileCoord coord) const;
    void ClearSparseDeltas();

    // Generate a ready-to-build StreamedChunkPayload for any procedural tile chunk
    bool BuildTileChunkPayload(TerrainTileCoord tileCoord,
                               std::uint32_t chunkX,
                               std::uint32_t chunkZ,
                               StreamedChunkPayload& outPayload) const;

    // Unified double-precision query across registered resident heights + procedural fallback + sparse deltas
    bool SampleWorldD(double worldX,
                      double worldZ,
                      const NativeTerrain* activeFallbackTerrain,
                      const double activeFallbackOriginXZ[2],
                      float& outHeight,
                      float outNormal[3],
                      std::uint8_t* outSplat8 = nullptr) const noexcept;

private:
    struct SparseDeltaKeyHash {
        std::size_t operator()(std::uint64_t v) const noexcept { return static_cast<std::size_t>(v * 11400714819323198485ull); }
    };

    float SampleProceduralRawHeightD(double worldX, double worldZ) const noexcept;

    TerrainWorldGridConfig m_Config{};
    std::unordered_map<TerrainTileCoord, std::string, TerrainTileCoordHash> m_AuthoredTiles;
    std::unordered_map<TerrainTileCoord, std::unordered_map<std::uint64_t, float, SparseDeltaKeyHash>, TerrainTileCoordHash> m_SparseDeltas;
};

} // namespace KiteTerrain
