#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainContainer.hpp>
#include <array>
#include <cstdint>
#include <vector>

namespace KiteTerrain {

struct BuiltTerrainLOD {
    std::vector<Kite::SDK::ProceduralVertexPOD> Vertices;
    std::vector<std::uint32_t> Indices;
    float MaxDistance = 0.0f;
};

struct BuiltTerrainChunk {
    std::uint32_t ChunkX = 0u;
    std::uint32_t ChunkZ = 0u;
    std::uint32_t ChunkIndex = 0u;
    std::array<float, 3> LocalBoundsMin{};
    std::array<float, 3> LocalBoundsMax{};
    std::array<BuiltTerrainLOD, 4> LODs{};
    bool HasAnyGeometry = false;
};

struct TerrainMeshBuilder {
    static constexpr std::uint32_t kLodCount = 4u;

    // Builds 4 LODs (strides 1, 2, 4, 8) for chunk (chunkX, chunkZ) with
    // seamless border normals computed on the global grid, hole quad omission,
    // CCW +Y-up winding, and downward boundary skirts to avoid LOD cracks.
    static BuiltTerrainChunk BuildChunk(const NativeTerrain& terrain,
                                      std::uint32_t chunkX,
                                      std::uint32_t chunkZ);

    // Creates/updates active chunk mesh proxies, LOD chains, Texture2DArrays,
    // and per-chunk material/scalar overrides via ProceduralGeometryService.
    // Supports Edit mode and Play mode identically.
    static void SyncChunkMeshesAndMaterials(const Kite::SDK::RuntimeServices* services,
                                            const Kite::SDK::ProceduralGeometryService* procGeo,
                                            std::uint64_t owner,
                                            NativeTerrain& terrain,
                                            bool forceAllChunks = false,
                                            const Kite::SDK::AssetIOService* assetIO = nullptr);

    // Thread-safe standalone builder for streaming workers (builds 4 skirted LODs from copied payload).
    static BuiltTerrainChunk BuildChunkFromPayload(std::uint32_t terrainWidth,
                                                 std::uint32_t terrainDepth,
                                                 const StreamedChunkPayload& payload);

    // Main-thread helper to ensure material Texture2DArrays exist for terrain (with independent per-layer fallback).
    static void EnsureMaterialArrays(const Kite::SDK::ProceduralGeometryService* procGeo,
                                     std::uint64_t owner,
                                     NativeTerrain& terrain,
                                     const Kite::SDK::AssetIOService* assetIO = nullptr);

    // Main-thread helper to allocate/resize bounded LRU Chunk-Splat Pool Texture2DArrays (<= 2048 slices).
    static bool EnsureSplatPoolAllocated(const Kite::SDK::ProceduralGeometryService* procGeo,
                                         std::uint64_t owner,
                                         NativeTerrain& terrain,
                                         std::uint32_t desiredSlices);

    // Main-thread helper to upload or update one streamed chunk render proxy (returns proxyId).
    static std::uint64_t UploadSingleChunkProxy(const Kite::SDK::ProceduralGeometryService* procGeo,
                                                std::uint64_t owner,
                                                NativeTerrain& terrain,
                                                const BuiltTerrainChunk& built,
                                                std::uint64_t existingProxyId,
                                                const StreamedChunkPayload* payload = nullptr,
                                                const Kite::SDK::AssetIOService* assetIO = nullptr);

    static void DestroySingleChunkProxy(const Kite::SDK::ProceduralGeometryService* procGeo,
                                        std::uint64_t owner,
                                        std::uint64_t sceneId,
                                        std::uint64_t& inOutProxyId);

    // Releases all chunk proxies and Texture2DArrays owned by terrain.
    static void DestroyRenderHandles(const Kite::SDK::ProceduralGeometryService* procGeo,
                                     std::uint64_t owner,
                                     NativeTerrain& terrain);
};

} // namespace KiteTerrain
