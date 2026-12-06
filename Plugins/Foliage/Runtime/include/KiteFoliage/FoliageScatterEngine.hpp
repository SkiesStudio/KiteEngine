#pragma once
#include <Kite/PluginSDK.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <KiteFoliage/FoliageContainer.hpp>
#include <KiteFoliage/NativeFoliage.hpp>

#include <array>
#include <cstdint>
#include <vector>

namespace KiteFoliage {

struct ScatterEnvironmentContext {
    const Kite::SDK::PluginBusService* BusService = nullptr;
    const Kite::SDK::WorldQueryService* WorldQuery = nullptr;
    std::uint64_t Owner = 0ull;
    std::uint64_t SceneId = 0ull;

    const Kite::SDK::Contracts::TerrainSurfaceInterfaceV1* TerrainSurface = nullptr;
    const Kite::SDK::Contracts::TerrainWorldGridInterfaceV1* TerrainWorldGrid = nullptr;
    const Kite::SDK::Contracts::TerrainFlowmapInterfaceV1* TerrainFlowmap = nullptr;
    const Kite::SDK::Contracts::SplineCurveInterfaceV1* SplineCurve = nullptr;
    const Kite::SDK::Contracts::SplineJunctionInterfaceV1* SplineJunction = nullptr;

    std::vector<std::uint64_t> SceneSplineIds;
    std::vector<Kite::SDK::Contracts::SplineJunctionFootprintV1> JunctionFootprints;
    std::vector<Kite::SDK::Contracts::FoliageExclusionCorridorV1> ExclusionCorridors;

    float SplineExclusionMargin = 1.0f;
    float JunctionExclusionMargin = 1.0f;
    bool FallbackFlatIfNoTerrain = true;
};

struct ScatterGridSample {
    float Height = 0.0f;
    float Normal[3]{0.0f, 1.0f, 0.0f};
    float GroundAlbedoRGB[3]{0.35f, 0.50f, 0.25f};
    std::array<float, 8> LayerWeights{1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    float FlowWeight = 0.0f;
    bool Valid = false;
    bool IsHole = false;
    bool ExcludedBySpline = false;
};

struct CanopyOccluderDisc {
    float X = 0.0f;
    float Z = 0.0f;
    float Radius = 0.0f;
};

struct ScatterCellEnvironmentGrid {
    std::int32_t CellX = 0;
    std::int32_t CellZ = 0;
    float CellSizeMeters = 64.0f;
    std::uint32_t GridSide = 17u;
    std::vector<ScatterGridSample> Samples;

    ScatterGridSample SampleBilinear(float worldX, float worldZ) const;
};

class FoliageScatterEngine {
public:
    static ScatterEnvironmentContext QueryEnvironmentFromSDK(
        const Kite::SDK::PluginBusService* bus,
        const Kite::SDK::WorldQueryService* worldQuery,
        std::uint64_t owner,
        std::uint64_t sceneId,
        float splineExclusionMargin = 1.0f,
        float junctionExclusionMargin = 1.0f);

    static bool EvaluateWorldPoint(const ScatterEnvironmentContext& env,
                                   float worldX,
                                   float worldZ,
                                   ScatterGridSample& outSample);

    static bool EvaluateWorldPointD(const ScatterEnvironmentContext& env,
                                    double worldX,
                                    double worldZ,
                                    ScatterGridSample& outSample);

    static ScatterCellEnvironmentGrid CaptureCellEnvironmentGrid(const ScatterEnvironmentContext& env,
                                                                 std::int32_t cellX,
                                                                 std::int32_t cellZ,
                                                                 float cellSizeMeters,
                                                                 std::uint32_t gridSide = 17u);

    static bool ScatterCellFromGrid(const ScatterCellEnvironmentGrid& grid,
                                    const std::vector<FoliageSpeciesRuntimeDesc>& palette,
                                    std::uint32_t globalSeedOffset,
                                    FoliageSpatialCell& outCell,
                                    bool includeProceduralOnly = false);

    static bool ScatterCellDirect(const ScatterEnvironmentContext& env,
                                  const std::vector<FoliageSpeciesRuntimeDesc>& palette,
                                  std::int32_t cellX,
                                  std::int32_t cellZ,
                                  float cellSizeMeters,
                                  std::uint32_t globalSeedOffset,
                                  FoliageSpatialCell& outCell,
                                  bool includeProceduralOnly = false);

    static float SampleClumpingNoise2D(float worldX, float worldZ, float scale) noexcept;
    static std::uint32_t PackRGBA8(float r, float g, float b, float a = 1.0f);
    static void BuildTransformRows(float x,
                                   float y,
                                   float z,
                                   float normalX,
                                   float normalY,
                                   float normalZ,
                                   float alignBlend,
                                   float yawRad,
                                   float uniformScale,
                                   Kite::SDK::FoliageInstancePOD& outPod) noexcept;
};

} // namespace KiteFoliage
