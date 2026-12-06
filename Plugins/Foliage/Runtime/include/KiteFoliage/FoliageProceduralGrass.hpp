#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteFoliage/FoliageScatterEngine.hpp>
#include <KiteFoliage/NativeFoliage.hpp>

#include <atomic>
#include <cstdint>
#include <vector>

namespace KiteFoliage {

class FoliageProceduralGrassStreamer {
public:
    static constexpr float kDefaultTileSizeMeters = 16.0f;

    static void CollectCanopyOccluders(const std::vector<FoliageSpatialCell>& cells,
                                       const std::vector<FoliageSpeciesRuntimeDesc>& palette,
                                       std::vector<CanopyOccluderDisc>& outDiscs);

    static bool GenerateTileSync(const ScatterEnvironmentContext& env,
                                 const std::vector<FoliageSpeciesRuntimeDesc>& palette,
                                 const std::vector<CanopyOccluderDisc>& canopyDiscs,
                                 std::int32_t tileX,
                                 std::int32_t tileZ,
                                 float tileSizeMeters,
                                 std::uint32_t seedOffset,
                                 ProceduralGrassTile& outTile);

    static void UpdateRing(NativeFoliageVolume& volume,
                           const Kite::SDK::RuntimeServices* services,
                           const Kite::SDK::ProceduralGeometryService* procGeo,
                           std::uint64_t owner,
                           const ScatterEnvironmentContext& env,
                           double anchorX,
                           double anchorZ,
                           bool asyncWorkers,
                           std::atomic<std::uint32_t>* outPendingJobs = nullptr);
};

} // namespace KiteFoliage
