#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <cstdint>
#include <vector>

namespace KiteTerrain {

struct TerrainStreamChunkDirEntry {
    std::uint32_t HeightOffset = 0u;
    std::uint32_t HeightStoredSize = 0u;
    std::uint32_t HeightUncompressedSize = 0u;
    std::uint8_t HeightCompressed = 0u;
    std::uint8_t HasHoles = 0u;
    std::uint32_t HoleOffset = 0u;
    std::uint32_t HoleByteSize = 0u;
    std::uint32_t Splat0Offset = 0u;
    std::uint32_t Splat0StoredSize = 0u;
    std::uint32_t Splat0UncompressedSize = 0u;
    std::uint32_t Splat1Offset = 0u;
    std::uint32_t Splat1StoredSize = 0u;
    std::uint32_t Splat1UncompressedSize = 0u;
    std::uint8_t Splat0Compressed = 0u;
    std::uint8_t Splat1Compressed = 0u;
    float ChunkMinY = 0.0f;
    float ChunkMaxY = 0.0f;
};

struct TerrainStreamIndex {
    std::uint32_t Width = 0u;
    std::uint32_t Depth = 0u;
    std::uint32_t ChunkSize = 33u;
    std::uint32_t ChunksX = 0u;
    std::uint32_t ChunksZ = 0u;
    std::uint32_t SplatResolutionPerChunk = 32u;
    float Spacing = 1.0f;
    float Elevation = 0.0f;
    float MinHeight = 0.0f;
    float MaxHeight = 60.0f;
    float Friction = 0.85f;
    float Restitution = 0.05f;
    std::string SurfaceTag = "Terrain";
    std::string MaterialPath;
    std::vector<TerrainLayerInfo> Layers;
    std::vector<TerrainStreamChunkDirEntry> Chunks;
    std::uint64_t ChkhOffset64 = 0ull;
    std::uint64_t HoleOffset64 = 0ull;
    std::uint64_t SplaOffset64 = 0ull;
    std::uint64_t HlodOffset64 = 0ull;
    std::uint64_t HlodSize64 = 0ull;
    std::uint64_t HaloOffset64 = 0ull;
    std::uint64_t HaloSize64 = 0ull;
    bool Valid = false;
};

struct StreamedChunkPayload {
    std::uint32_t ChunkIndex = 0u;
    std::uint32_t ChunkX = 0u;
    std::uint32_t ChunkZ = 0u;
    std::uint32_t ChunkSide = 0u;
    std::uint32_t SplatResolution = 0u;
    float Spacing = 1.0f;
    float Elevation = 0.0f;
    float MinY = 0.0f;
    float MaxY = 0.0f;
    std::vector<float> LocalHeights;       // ChunkSide * ChunkSide floats
    std::vector<std::uint8_t> LocalHoles;  // (ChunkSide - 1)^2 bytes (0/1)
    std::vector<float> HaloWest;           // Optional 1-vertex neighbor strip x = startX - 1 (size ChunkSide)
    std::vector<float> HaloEast;           // Optional 1-vertex neighbor strip x = endX + 1   (size ChunkSide)
    std::vector<float> HaloSouth;          // Optional 1-vertex neighbor strip z = startZ - 1 (size ChunkSide)
    std::vector<float> HaloNorth;          // Optional 1-vertex neighbor strip z = endZ + 1   (size ChunkSide)
    std::vector<std::uint8_t> Splat0RGBA;
    std::vector<std::uint8_t> Splat1RGBA;
    std::uint64_t RamBytes = 0ull;
};

struct TerrainContainer {
    static bool SerializeToBytes(const NativeTerrain& terrain,
                                 const Kite::SDK::AssetIOService* assetIO,
                                 std::uint64_t owner,
                                 std::vector<std::uint8_t>& outBytes,
                                 const std::vector<std::uint8_t>* optionalHlodSection = nullptr);

    static bool SerializeToBytesWithHlod(const NativeTerrain& terrain,
                                         const Kite::SDK::AssetIOService* assetIO,
                                         std::uint64_t owner,
                                         std::vector<std::uint8_t>& outBytes);

    static bool SaveToVfsProjectWithHlod(const char* projectRelativePath,
                                         const NativeTerrain& terrain,
                                         const Kite::SDK::AssetIOService* assetIO,
                                         std::uint64_t owner);

    static bool DeserializeFromBytes(const std::uint8_t* bytes,
                                     std::size_t byteCount,
                                     const Kite::SDK::AssetIOService* assetIO,
                                     std::uint64_t owner,
                                     NativeTerrain& outTerrain);

    static bool SaveToVfsProject(const char* projectRelativePath,
                                 const NativeTerrain& terrain,
                                 const Kite::SDK::AssetIOService* assetIO,
                                 std::uint64_t owner,
                                 const std::vector<std::uint8_t>* optionalHlodSection = nullptr);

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

    // O(1) header + META directory load via ReadVfsBinaryRange (never reads bulk chunk sections).
    static bool LoadStreamingIndexFromVfs(const char* virtualPath,
                                          const Kite::SDK::AssetIOService* assetIO,
                                          std::uint64_t owner,
                                          TerrainStreamIndex& outIndex);

    // Must run on main thread: reads ONLY chunkIndex's CHKH/HOLE/SPLA ranges via ReadVfsBinaryRange.
    static bool LoadChunkPayloadRangeFromVfs(const char* virtualPath,
                                             const TerrainStreamIndex& index,
                                             std::uint32_t chunkIndex,
                                             const Kite::SDK::AssetIOService* assetIO,
                                             std::uint64_t owner,
                                             StreamedChunkPayload& outPayload);

    static bool ReadHlodSectionFromVfs(const char* virtualPath,
                                       const TerrainStreamIndex& index,
                                       const Kite::SDK::AssetIOService* assetIO,
                                       std::uint64_t owner,
                                       std::vector<std::uint8_t>& outHlodBytes);

    static bool LoadHlodSectionFromManifestOrSidecarVfs(const char* virtualPath,
                                                        const Kite::SDK::AssetIOService* assetIO,
                                                        std::uint64_t owner,
                                                        std::vector<std::uint8_t>& outHlodBytes);
};

} // namespace KiteTerrain
