#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <cstdint>
#include <vector>

namespace KiteTerrain {

struct TerrainErosionParams {
    std::uint32_t Seed = 1337u;
    std::uint32_t HydraulicDroplets = 12000u;
    std::uint32_t MaxDropletSteps = 48u;
    float Inertia = 0.08f;
    float SedimentCapacityFactor = 4.0f;
    float MinSedimentCapacity = 0.01f;
    float ErodeSpeed = 0.3f;
    float DepositSpeed = 0.3f;
    float EvaporateSpeed = 0.02f;
    float Gravity = 4.0f;
    std::uint32_t ErosionRadius = 2u;
    std::uint32_t ThermalIterations = 12u;
    float TalusAngleDeg = 38.0f;
    float ThermalRate = 0.35f;
};

struct TerrainErosionOutput {
    std::uint32_t Width = 0u;
    std::uint32_t Depth = 0u;
    std::vector<float> HeightDeltas;
    std::vector<std::uint8_t> FlowMaskR8;
    std::vector<std::uint8_t> DepositionMaskR8;
};

struct TerrainErosion {
    static bool RunDeterministicCPU(std::uint32_t width,
                                    std::uint32_t depth,
                                    float spacing,
                                    const std::vector<float>& inputHeights,
                                    const TerrainErosionParams& params,
                                    TerrainErosionOutput& outResult);

    using ApplyCallbackFn = void (*)(std::uint64_t sceneId,
                                     std::uint64_t entityId,
                                     const TerrainErosionOutput& output);

    // Captures non-erosion base heights on the calling thread and dispatches
    // enkiTS worker job via RuntimeServices::SubmitJob.
    static bool SubmitAsync(const Kite::SDK::RuntimeServices* services,
                            std::uint64_t owner,
                            NativeTerrain& terrain,
                            const TerrainErosionParams& params,
                            ApplyCallbackFn onCompleteMainThread);

    // Applies computed erosion deltas into a non-destructive Erosion edit layer
    // and populates ErosionFlowMask / ErosionDepositionMask on terrain.
    static bool ApplyOutputToTerrain(NativeTerrain& terrain,
                                     const TerrainErosionOutput& output,
                                     float outLocalMin3[3],
                                     float outLocalMax3[3]);
};

} // namespace KiteTerrain
