#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteFoliage/FoliageContainer.hpp>
#include <KiteFoliage/FoliagePhysicsPool.hpp>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace KiteFoliage {

inline constexpr std::uint32_t kFoliageInstanceFlagActive      = 1u << 0;
inline constexpr std::uint32_t kFoliageInstanceFlagManual      = 1u << 1;
inline constexpr std::uint32_t kFoliageInstanceFlagFelled      = 1u << 2;
inline constexpr std::uint32_t kFoliageInstanceFlagMeshSurface = 1u << 3;

struct FoliageSpeciesRuntimeDesc {
    std::string SpeciesId = "OakTree";
    std::string SpeciesAssetPath;
    std::string MaterialPath;
    std::array<std::string, 4> MeshPaths{};
    std::array<float, 4> LODDistances{25.0f, 75.0f, 150.0f, 250.0f};
    std::uint32_t LODCount = 1u;
    std::string ImpostorAlbedoPath;
    std::string ImpostorNormalPath;
    std::string ImpostorDepthPath;
    Kite::SDK::FoliageShadowPolicy ShadowPolicy = Kite::SDK::FoliageShadowPolicy::Full;
    float MinSpacingMeters = 2.5f;
    float DensityPerSqM = 0.05f;
    float MinHeight = -1000.0f;
    float MaxHeight = 10000.0f;
    float MinSlopeDeg = 0.0f;
    float MaxSlopeDeg = 45.0f;
    std::array<float, 8> SplatLayerWeights{1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    float FlowmapWeight = 0.0f;
    float AlignToNormalBlend = 0.15f;
    float MinScale = 0.85f;
    float MaxScale = 1.25f;
    float CullDistance = 250.0f;
    float ScaleToZeroStart = 200.0f;
    float DitherTransitionWidth = 8.0f;
    std::string ParentSpeciesId;
    float ClusterRadiusMin = 1.0f;
    float ClusterRadiusMax = 5.0f;
    std::uint32_t ClusterCountMin = 2u;
    std::uint32_t ClusterCountMax = 6u;
    float NoiseClumpingScale = 0.0f;
    float NoiseClumpingStrength = 0.0f;
    float CanopyRadiusMeters = 0.0f;
    float ShadeTolerance = 1.0f;
    bool IsProceduralOnly = false;
    float ProceduralRingRadius = 60.0f;
    bool EnableTrunkCollider = false;
    float TrunkColliderRadius = 0.35f;
    float TrunkColliderHeight = 4.0f;
    bool EnableNavObstacle = false;
    bool Destructible = false;
    std::string DynamicFellingPrefabPath;
    bool EnableNanite = true;
    bool NanitePreserveArea = true;
    float NanitePreserveAreaScale = 1.0f;
    std::uint64_t SpecHash = 0ull;
};

struct NativeFoliageVolume {
    std::uint64_t SceneId = 0ull;
    std::uint64_t EntityId = 0ull;
    bool Running = false;
    bool Visible = true;
    bool EnableStreaming = false;
    float StreamInRadius = 250.0f;
    float StreamOutRadius = 280.0f;
    float CellSizeMeters = 64.0f;
    std::uint32_t MaxActiveTrunkColliders = 256u;
    float TrunkCollisionRadiusMeters = 45.0f;
    std::string DataPath;
    std::vector<FoliageSpeciesRuntimeDesc> SpeciesPalette;
    std::vector<FoliageSpatialCell> Cells;
    std::vector<FoliageCellOverride> Overrides;
    std::vector<Kite::SDK::FoliageBendStampPOD> InteractionStamps;
    FoliageVfsIndex VfsIndex{};
    std::shared_ptr<std::atomic<bool>> VolumeAlive = std::make_shared<std::atomic<bool>>(true);
    FoliagePhysicsPool PhysicsPool{};
    std::vector<struct ProceduralGrassTile> ProceduralGrassTiles;
    std::uint64_t ContentRevision = 1ull;
    std::uint64_t LastSyncedContentRevision = 0ull;
    std::uint64_t TotalGpuBatchUploads = 0ull;
};

struct ProceduralGrassTile {
    std::int32_t TileX = 0;
    std::int32_t TileZ = 0;
    float TileSizeMeters = 16.0f;
    std::vector<FoliageCellSpeciesGroup> Species;
    bool Resident = false;
};

} // namespace KiteFoliage
