#pragma once
#include <Kite/PluginSDK.hpp>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace KiteFoliage {

struct FoliageSpeciesRuntimeDesc;
struct NativeFoliageVolume;

struct FoliageCellCoord {
    std::int32_t CellX = 0;
    std::int32_t CellZ = 0;
    bool operator==(const FoliageCellCoord&) const = default;
};

struct FoliageOverrideManualEntry {
    std::string SpeciesId;
    Kite::SDK::FoliageInstancePOD Instance{};
    bool Felled = false;
};

struct FoliageSuppressedKey {
    std::string SpeciesId;
    std::uint32_t Seed = 0u;
    bool operator==(const FoliageSuppressedKey&) const = default;
};

struct FoliageEraseZone {
    float CenterX = 0.0f;
    float CenterZ = 0.0f;
    float Radius = 0.0f;
    std::string SpeciesFilterId;
};

struct FoliageCellOverride {
    std::int32_t CellX = 0;
    std::int32_t CellZ = 0;
    std::vector<FoliageOverrideManualEntry> ManualAdditions;
    std::vector<FoliageSuppressedKey> SuppressedKeys;
    std::vector<FoliageEraseZone> EraseZones;

    bool IsEmpty() const noexcept {
        return ManualAdditions.empty() && SuppressedKeys.empty() && EraseZones.empty();
    }
};

struct FoliageCellSpeciesGroup {
    std::string SpeciesId;
    std::string MaterialPath;
    std::array<std::string, 4> MeshPaths{};
    std::array<float, 4> LODDistances{25.0f, 75.0f, 150.0f, 250.0f};
    std::uint32_t LODCount = 1u;
    std::string ImpostorAlbedoPath;
    std::string ImpostorNormalPath;
    std::string ImpostorDepthPath;
    Kite::SDK::FoliageShadowPolicy ShadowPolicy = Kite::SDK::FoliageShadowPolicy::Full;
    float CullDistance = 250.0f;
    float ScaleToZeroStart = 200.0f;
    float DitherTransitionWidth = 8.0f;
    bool EnableNanite = true;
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

    // M45-A0.1: Versioned KTDC FOLI v2 (META + CELL + optional SPEC + optional OVRD)
    static bool SerializeVolumeToBytes(const std::vector<FoliageSpatialCell>& cells,
                                       float cellSizeMeters,
                                       const std::vector<FoliageSpeciesRuntimeDesc>& palette,
                                       const std::vector<FoliageCellOverride>& overrides,
                                       const Kite::SDK::AssetIOService* assetIO,
                                       std::uint64_t owner,
                                       std::vector<std::uint8_t>& outBytes);

    static bool DeserializeVolumeFromBytes(const std::vector<std::uint8_t>& bytes,
                                           const Kite::SDK::AssetIOService* assetIO,
                                           std::uint64_t owner,
                                           float& outCellSizeMeters,
                                           std::vector<FoliageSpatialCell>& outCells,
                                           std::vector<FoliageSpeciesRuntimeDesc>& outPalette,
                                           std::vector<FoliageCellOverride>& outOverrides);

    static bool SaveVolumeToVfsProject(const char* projectRelativePath,
                                       const NativeFoliageVolume& volume,
                                       const Kite::SDK::AssetIOService* assetIO,
                                       std::uint64_t owner);

    static bool LoadVolumeFromVfsProject(const char* projectRelativePath,
                                         const Kite::SDK::AssetIOService* assetIO,
                                         std::uint64_t owner,
                                         NativeFoliageVolume& inOutVolume);

    // M45-A0.1: SDK-pure FoliageSpecies (.kiteasset) DSL helpers & non-destructive layer merge
    static std::uint64_t ComputeSpeciesSpecHash(const FoliageSpeciesRuntimeDesc& species);
    static std::string SerializeSpeciesAssetDSL(const FoliageSpeciesRuntimeDesc& species);
    static bool ParseSpeciesAssetDSL(const char* text,
                                     std::size_t length,
                                     FoliageSpeciesRuntimeDesc& outSpecies);

    static FoliageCellOverride* FindOrCreateOverride(std::vector<FoliageCellOverride>& overrides,
                                                     std::int32_t cellX,
                                                     std::int32_t cellZ,
                                                     bool create);

    static void MergeProceduralCellWithOverrides(FoliageSpatialCell& inOutCell,
                                                 const FoliageCellOverride* cellOverride,
                                                 const std::vector<FoliageSpeciesRuntimeDesc>& palette);

    static std::string SerializeNativeVolumePayloadV2(const NativeFoliageVolume& volume);
    static void ParseNativeVolumePayload(NativeFoliageVolume& volume,
                                         const char* payload,
                                         std::uint32_t bytes);
};

} // namespace KiteFoliage
