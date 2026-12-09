#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainWorldGrid.hpp>

#include <cstdint>
#include <vector>

namespace KiteTerrain {

struct TerrainHeightfieldAtlasStats {
    std::uint64_t AtlasTextureBytes = 0ull;
    std::uint64_t HoleMaskBytes = 0ull;
    std::uint64_t SplatAtlasBytes = 0ull;
    std::uint64_t EquivalentCpuMeshBytes = 0ull;
    std::uint32_t AtlasWidth = 0u;
    std::uint32_t AtlasHeight = 0u;
    std::uint32_t TileSize = 0u;
    std::uint32_t TilesX = 0u;
    std::uint32_t TilesZ = 0u;
    std::uint32_t BytesPerSample = 2u;
    std::uint32_t TileUploadsTotal = 0u;
    std::uint32_t LastTickTileUploads = 0u;
    std::uint64_t LastTickBytesUploaded = 0ull;
    std::uint64_t ParallelForDispatches = 0ull;
    std::uint64_t StagingSlicesAcquired = 0ull;
    std::uint64_t StagingSlicesCommitted = 0ull;
    std::uint64_t StagingSlicesDiscarded = 0ull;
    std::uint64_t CleanFramesZeroUpload = 0ull;
    double WorldSpanX = 0.0;
    double WorldSpanZ = 0.0;
    double OriginX = 0.0;
    double OriginZ = 0.0;
    float SampleSpacingMeters = 1.0f;
};

/**
 * @brief M49-A1.1 compact GPU heightfield atlas & clipmap descriptor publisher.
 * Streams R16_UNORM (2 B/sample) or R32_FLOAT (4 B/sample) terrain pages directly into
 * Engine-owned DMA Staging Ring slices using RuntimeServices::SubmitParallelFor (enkiTS).
 */
class TerrainHeightfieldAtlas {
public:
    static std::uint16_t EncodeHeightR16Unorm(float localHeight, float minHeight, float maxHeight) noexcept;
    static float DecodeHeightR16Unorm(std::uint16_t encoded, float minHeight, float maxHeight) noexcept;

    // Reference CPU mesh + index + 4-LOD storage for the same sample grid (64 B/vertex + indices across LODs).
    static std::uint64_t ComputeEquivalentCpuMeshBytes(std::uint64_t sampleCount) noexcept;

    bool Sync(const Kite::SDK::RuntimeServices* services,
              const Kite::SDK::ProceduralGeometryService* procGeo,
              const Kite::SDK::AssetIOService* assetIO,
              std::uint64_t owner,
              NativeTerrain& terrain,
              const TerrainWorldGrid* worldGrid,
              const Kite::SDK::Transform& terrainXf,
              const double observerWorldD[3],
              bool forceAll = false);

    bool MarkLocalGridRectDirty(std::uint32_t minVX, std::uint32_t minVZ,
                                std::uint32_t maxVX, std::uint32_t maxVZ);
    bool MarkWorldRectDirty(double minWorldX, double minWorldZ,
                            double maxWorldX, double maxWorldZ);
    void MarkAllDirty() noexcept;

    void Destroy(const Kite::SDK::ProceduralGeometryService* procGeo,
                 std::uint64_t owner,
                 NativeTerrain& terrain);

    const TerrainHeightfieldAtlasStats& GetStats() const noexcept { return m_Stats; }

private:
    struct TileState {
        std::int32_t WorldTileX = INT32_MIN;
        std::int32_t WorldTileZ = INT32_MIN;
        std::uint64_t UploadedGeneration = 0ull;
        bool Dirty = true;
    };

    bool EnsureAtlasTextures(const Kite::SDK::ProceduralGeometryService* procGeo,
                             const Kite::SDK::AssetIOService* assetIO,
                             std::uint64_t owner,
                             NativeTerrain& terrain,
                             std::uint32_t desiredWidth,
                             std::uint32_t desiredHeight,
                             bool needHoleMask,
                             bool needSplatAtlases);

    bool UploadTileViaStaging(const Kite::SDK::RuntimeServices* services,
                              const Kite::SDK::ProceduralGeometryService* procGeo,
                              std::uint64_t owner,
                              NativeTerrain& terrain,
                              const TerrainWorldGrid* worldGrid,
                              const double worldOriginBaseD[2],
                              std::uint32_t texX,
                              std::uint32_t texY,
                              std::uint32_t texW,
                              std::uint32_t texH,
                              bool useR32Float,
                              bool finiteDirect,
                              bool uploadHoles,
                              bool uploadSplats);

    TerrainHeightfieldAtlasStats m_Stats{};
    std::vector<TileState> m_Tiles;
    std::uint64_t m_ContentGeneration = 1ull;
    double m_ConfiguredOriginD[2]{0.0, 0.0};
    float m_ConfiguredMinH = 0.0f;
    float m_ConfiguredMaxH = 0.0f;
    float m_ConfiguredSpacing = 1.0f;
    bool m_ConfiguredUseWorldGrid = false;
    bool m_ClipmapSyncedOnce = false;
};

} // namespace KiteTerrain
