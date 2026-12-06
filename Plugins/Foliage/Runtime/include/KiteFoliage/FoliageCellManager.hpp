#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteFoliage/FoliageContainer.hpp>
#include <KiteFoliage/FoliageScatterEngine.hpp>
#include <KiteFoliage/NativeFoliage.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace KiteFoliage {

struct CellStreamingStats {
    std::uint32_t TotalCellCount = 0u;
    std::uint32_t ResidentCellCount = 0u;
    std::uint32_t PendingAsyncJobs = 0u;
};

class FoliageCellManager {
public:
    static bool RebuildCellAsync(const Kite::SDK::RuntimeServices* services,
                                 std::uint64_t owner,
                                 NativeFoliageVolume* volume,
                                 const std::shared_ptr<std::atomic<bool>>& volumeAliveFlag,
                                 const ScatterEnvironmentContext& env,
                                 std::int32_t cellX,
                                 std::int32_t cellZ,
                                 std::uint32_t seedOffset,
                                 std::atomic<std::uint32_t>* outCompletedCounter = nullptr);

    static void UpdateStreamingResidency(NativeFoliageVolume& volume,
                                         const Kite::SDK::ProceduralGeometryService* procGeo,
                                         const Kite::SDK::AssetIOService* assetIO,
                                         std::uint64_t owner,
                                         float observerX,
                                         float observerZ);

    static void UpdateStreamingResidencyD(NativeFoliageVolume& volume,
                                          const Kite::SDK::RuntimeServices* services,
                                          const Kite::SDK::ProceduralGeometryService* procGeo,
                                          const Kite::SDK::AssetIOService* assetIO,
                                          std::uint64_t owner,
                                          double observerX,
                                          double observerZ,
                                          bool asyncLoad = false,
                                          std::atomic<std::uint32_t>* outPendingJobs = nullptr);

    static CellStreamingStats ComputeStats(const NativeFoliageVolume& volume,
                                           std::uint32_t pendingAsyncJobs = 0u);

    static FoliageSpatialCell* FindCell(NativeFoliageVolume& volume, std::int32_t cellX, std::int32_t cellZ);
    static void MergeBuiltCell(NativeFoliageVolume& volume, FoliageSpatialCell built);
};

} // namespace KiteFoliage
