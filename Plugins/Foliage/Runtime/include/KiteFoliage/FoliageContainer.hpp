#pragma once
#include <Kite/PluginSDK.hpp>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace KiteFoliage {

struct FoliageCellCoord {
    std::int32_t CellX = 0;
    std::int32_t CellZ = 0;
    bool operator==(const FoliageCellCoord&) const = default;
};

struct FoliageCellSpeciesGroup {
    std::string SpeciesId;
    std::string MaterialPath;
    std::array<std::string, 4> MeshPaths{};
    std::array<float, 4> LODDistances{25.0f, 75.0f, 150.0f, 250.0f};
    std::uint32_t LODCount = 1u;
    Kite::SDK::FoliageShadowPolicy ShadowPolicy = Kite::SDK::FoliageShadowPolicy::Full;
    float CullDistance = 250.0f;
    float ScaleToZeroStart = 200.0f;
    float DitherTransitionWidth = 8.0f;
    std::uint64_t SpecHash = 0ull;
    std::vector<Kite::SDK::FoliageInstancePOD> Instances;
    std::vector<std::uint64_t> VisibilityBitmask;
    std::uint64_t BatchId = 0ull;
};

struct FoliageSpatialCell {
    std::int32_t CellX = 0;
    std::int32_t CellZ = 0;
    float CellSizeMeters = 64.0f;
    std::array<float, 3> BoundsMin{0.0f, 0.0f, 0.0f};
    std::array<float, 3> BoundsMax{64.0f, 32.0f, 64.0f};
    std::vector<FoliageCellSpeciesGroup> Species;
    std::uint64_t BatchId = 0ull;
    bool Resident = false;
    bool Dirty = false;
};

struct FoliageCellDirectoryEntry {
    std::int32_t CellX = 0;
    std::int32_t CellZ = 0;
    std::uint32_t PayloadOffset = 0u;
    std::uint32_t StoredSize = 0u;
    std::uint32_t UncompressedSize = 0u;
    std::uint8_t Compressed = 0u;
    std::uint64_t CombinedSpecHash = 0ull;
    std::array<float, 3> BoundsMin{0.0f, 0.0f, 0.0f};
    std::array<float, 3> BoundsMax{64.0f, 32.0f, 64.0f};
};

struct FoliageVfsIndex {
    float CellSizeMeters = 64.0f;
    std::uint64_t CellSectionOffset64 = 0ull;
    std::vector<FoliageCellDirectoryEntry> Cells;
    bool Valid = false;
};

struct FoliageContainer {
    static constexpr float kDefaultCellSizeMeters = 64.0f;

    static bool SerializeCellsToBytes(const std::vector<FoliageSpatialCell>& cells,
                                      float cellSizeMeters,
                                      const Kite::SDK::AssetIOService* assetIO,
                                      std::uint64_t owner,
                                      std::vector<std::uint8_t>& outBytes);

    static bool DeserializeCellsFromBytes(const std::vector<std::uint8_t>& bytes,
                                          const Kite::SDK::AssetIOService* assetIO,
                                          std::uint64_t owner,
                                          float& outCellSizeMeters,
                                          std::vector<FoliageSpatialCell>& outCells);

    static bool ReadIndexFromVfs(const char* projectRelativePath,
                                 const Kite::SDK::AssetIOService* assetIO,
                                 std::uint64_t owner,
                                 FoliageVfsIndex& outIndex);

    static bool LoadCellFromVfs(const char* projectRelativePath,
                                const FoliageVfsIndex& index,
                                std::size_t entryIndex,
                                const Kite::SDK::AssetIOService* assetIO,
                                std::uint64_t owner,
                                FoliageSpatialCell& outCell);

    static bool LoadFromVfsProject(const char* projectRelativePath,
                                   const Kite::SDK::AssetIOService* assetIO,
                                   std::uint64_t owner,
                                   float& outCellSizeMeters,
                                   std::vector<FoliageSpatialCell>& outCells);

    static bool SaveToVfsProject(const char* projectRelativePath,
                                 const std::vector<FoliageSpatialCell>& cells,
                                 float cellSizeMeters,
                                 const Kite::SDK::AssetIOService* assetIO,
                                 std::uint64_t owner);
};

} // namespace KiteFoliage
