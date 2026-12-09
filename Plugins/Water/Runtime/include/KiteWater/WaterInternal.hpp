#pragma once

#include <Kite/PluginSDK.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <KiteWater/NativeWater.hpp>
#include <KiteWater/WaterWaveSolver.hpp>

#include <array>
#include <cstdint>
#include <vector>

namespace KiteWater {

struct TrackedRiverSegment {
    double CenterX = 0.0;
    double CenterY = 0.0;
    double CenterZ = 0.0;
    float TangentX = 0.0f;
    float TangentZ = 1.0f;
    float HalfWidth = 4.0f;
    float Depth = 2.0f;
    float FlowSpeed = 1.5f;
    float FluidDensity = 1000.0f;
    std::uint64_t EntityId = 0ull;
};

struct WaterRuntimeHostContext {
    const Kite::SDK::RuntimeServices* Runtime = nullptr;
    const Kite::SDK::PhysicsService* Physics = nullptr;
    const Kite::SDK::EnvironmentService* Environment = nullptr;
    const Kite::SDK::ProceduralGeometryService* ProcGeo = nullptr;
    const Kite::SDK::PluginBusService* Bus = nullptr;
    const Kite::SDK::WorldQueryService* WorldQuery = nullptr;
    const Kite::SDK::SimulationScaleService* SimScale = nullptr;
    std::uint64_t OwnerId = 0ull;
    std::uint64_t TerrainDeformSubId = 0ull;
    double AccumulatedTimeSeconds = 0.0;
};

WaterRuntimeHostContext& GetWaterHostContext() noexcept;

void TrackOceanComponent(NativeOceanWater* comp);
void UntrackOceanComponent(NativeOceanWater* comp);
void TrackLakeComponent(NativeLakeWater* comp);
void UntrackLakeComponent(NativeLakeWater* comp);
void TrackVolumeComponent(NativeWaterVolume* comp);
void UntrackVolumeComponent(NativeWaterVolume* comp);
void TrackBuoyancyComponent(NativeBuoyancyComponent* comp);
void UntrackBuoyancyComponent(NativeBuoyancyComponent* comp);
void TrackWakeComponent(NativeWakeEmitterComponent* comp);
void UntrackWakeComponent(NativeWakeEmitterComponent* comp);

void ClearAllTrackedWaterState();
void AdvanceWaterSceneFrame(std::uint64_t sceneId, float dt);
void FinishWaterSceneFrame(std::uint64_t sceneId);
void SyncWaterSceneSimulationState(std::uint64_t sceneId, double simTimeSeconds);

bool EvaluateLocalWaterSpatialSurfaceD(std::uint64_t sceneId,
                                       double worldX,
                                       double worldZ,
                                       Kite::SDK::WorldWaterSamplePOD* outSample) noexcept;

std::uint32_t BatchEvaluateLocalWaterSpatialSurfaceD(std::uint64_t sceneId,
                                                     const double* worldXZ2,
                                                     std::uint32_t count,
                                                     Kite::SDK::WorldWaterSamplePOD* outSamples) noexcept;

void StepBuoyancyBatch(NativeBuoyancyComponent* const* instances,
                       const Kite::SDK::EntityRef* entities,
                       std::uint32_t count,
                       float dt);

void StepWakeEmitterBatch(NativeWakeEmitterComponent* const* instances,
                          const Kite::SDK::EntityRef* entities,
                          std::uint32_t count,
                          float dt);

void ResetWakeFrameStamps(std::uint64_t sceneId);

void SyncOceanAndLakeBodiesToRenderer(std::uint64_t sceneId);

} // namespace KiteWater
