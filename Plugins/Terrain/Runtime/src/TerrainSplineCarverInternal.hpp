#pragma once
#include <KiteTerrain/TerrainSplineCarver.hpp>
#include <array>
#include <cstdint>
#include <vector>

namespace KiteTerrain::detail {

void CarverTransformPoint(const Kite::SDK::Transform& t, const float* point, float* out) noexcept;
void CarverWorldToLocal(const Kite::SDK::Transform& t, const float* world3, float* local3) noexcept;
void CarverExpandBounds3(float min3[3], float max3[3],
                         float minX, float minY, float minZ,
                         float maxX, float maxY, float maxZ) noexcept;
std::array<std::uint8_t, 8> CarverQuantizeWeights(const std::array<float, 8>& weights, std::uint32_t activeLayers) noexcept;
void PublishFoliageExclusionCorridor(const Kite::SDK::PluginBusService* bus,
                                     std::uint64_t owner,
                                     std::uint64_t sceneId,
                                     std::uint64_t sourceEntityId,
                                     float halfWidthMeters,
                                     float verticalClearanceMeters,
                                     const float worldMin3[3],
                                     const float worldMax3[3]) noexcept;
void ComputeWorldBoundsFromLocal(const Kite::SDK::Transform& t,
                                 const float localMin3[3],
                                 const float localMax3[3],
                                 float outWorldMin3[3],
                                 float outWorldMax3[3]) noexcept;
void CaptureCarveEntityTransforms(const Kite::SDK::RuntimeServices* services,
                                  std::uint64_t owner,
                                  const NativeTerrain& terrain,
                                  std::uint64_t linkedEntityId,
                                  TerrainEditLayer& layer) noexcept;

bool PopulateSplineLayerTiles(const Kite::SDK::RuntimeServices* services,
                              const Kite::SDK::Contracts::SplineCurveInterfaceV1* splineApi,
                              std::uint64_t owner,
                              NativeTerrain& terrain,
                              std::uint64_t targetSpline,
                              TerrainEditLayer& layer,
                              float outLocalMin3[3],
                              float outLocalMax3[3],
                              std::uint32_t& outModMask,
                              std::vector<SplineCarveHoleDelta>* outHoleDeltas);

bool PopulateJunctionLayerTiles(const Kite::SDK::RuntimeServices* services,
                                const Kite::SDK::Contracts::SplineJunctionFootprintV1& fp,
                                const Kite::SDK::Contracts::SplineCurveInterfaceV1* splineApi,
                                std::uint64_t owner,
                                NativeTerrain& terrain,
                                TerrainEditLayer& layer,
                                float outLocalMin3[3],
                                float outLocalMax3[3],
                                std::uint32_t& outModMask);

} // namespace KiteTerrain::detail
