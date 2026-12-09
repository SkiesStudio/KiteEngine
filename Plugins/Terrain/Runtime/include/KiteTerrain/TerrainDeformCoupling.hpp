#pragma once
#include <Kite/PluginSDK.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <KiteTerrain/TerrainPhysics.hpp>

#include <cstdint>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace KiteTerrain {

struct NativeTerrain;
class TerrainWorldGrid;

struct DeformFoliageBendEntry {
    Kite::SDK::FoliageBendStampPOD Stamp{};
    std::uint32_t RemainingFrames = 2u;
};

struct TerrainDeformSceneBucket {
    static constexpr std::size_t kMaxPersistentStamps = 2048u;
    static constexpr double kSpatialCellMeters = 32.0;

    std::deque<Kite::SDK::TerrainDeformStampPOD> PersistentStamps;
    std::uint64_t PersistentEpochOffset = 0ull;
    std::unordered_map<std::uint64_t, std::vector<std::uint64_t>> SpatialCellToGlobalIndex;
    std::vector<Kite::SDK::TerrainDeformStampPOD> PendingFrameStamps;
    std::vector<DeformFoliageBendEntry> ActiveFoliageBends;
    std::vector<Kite::SDK::WaterWakeStampPOD> PendingWaterWakes;
    std::unordered_set<std::uint64_t> EmittedCraterCorridors;

    bool HadFoliageBendsLastFlush = false;
    bool HadWaterWakesLastFlush = false;
    bool DirtyGPUFlush = false;
    bool SuppressBusReentry = false;

    std::uint32_t CoupledFoliageBendCount = 0u;
    std::uint32_t CoupledWaterWakeCount = 0u;
    std::uint32_t CoupledBusEventCount = 0u;

    NativeTerrain* BoundTerrain = nullptr;
    const TerrainWorldGrid* BoundWorldGrid = nullptr;
    std::vector<TerrainChunkPatchRect> PendingPhysicsPatches;
    std::unordered_map<std::uint32_t, std::size_t> PendingPatchIndexByChunk;
    std::uint64_t PhysicsPatchesQueued = 0ull;
    std::uint64_t PhysicsPatchesDispatched = 0ull;
    std::uint64_t PhysicsPatchesSkippedThreshold = 0ull;
};

class TerrainDeformCouplingManager {
public:
    void EnqueueStamp(const Kite::SDK::RuntimeServices* services,
                      const Kite::SDK::ProceduralGeometryService* procGeo,
                      const Kite::SDK::PluginBusService* bus,
                      std::uint64_t owner,
                      std::uint64_t sceneId,
                      NativeTerrain* terrain,
                      TerrainWorldGrid* worldGrid,
                      const Kite::SDK::TerrainDeformStampPOD& stamp,
                      bool fromBusEvent);

    void FlushSceneFrame(const Kite::SDK::ProceduralGeometryService* procGeo,
                         std::uint64_t owner,
                         std::uint64_t sceneId,
                         const double observerAbsXZ[2],
                         float deformGridSpanMeters);

    void FlushPhysicsPatches(const Kite::SDK::RuntimeServices* services,
                             const Kite::SDK::PhysicsService* physics,
                             std::uint64_t owner,
                             std::uint64_t sceneId,
                             std::uint32_t maxPatchesOverride = 0u,
                             bool waitForAsync = false);

    void ClearScene(const Kite::SDK::ProceduralGeometryService* procGeo,
                    std::uint64_t owner,
                    std::uint64_t sceneId);

    void ClearAll();

    float SampleDeformDeltaAtD(std::uint64_t sceneId, double worldX, double worldZ) const noexcept;

    void GetStats(std::uint64_t sceneId,
                  std::uint32_t* outPersistentCount,
                  std::uint32_t* outPendingCount,
                  std::uint32_t* outCoupledFoliageCount,
                  std::uint32_t* outCoupledWaterCount) const noexcept;

    void GetPhysicsDeformStats(const Kite::SDK::PhysicsService* physics,
                               std::uint64_t owner,
                               std::uint64_t sceneId,
                               std::uint64_t* outQueued,
                               std::uint64_t* outDispatched,
                               std::uint64_t* outSkippedThreshold,
                               std::uint32_t* outPendingQueue,
                               std::uint32_t* outInFlightAsync) const noexcept;

private:
    static std::uint64_t CellKey(std::int32_t cx, std::int32_t cz) noexcept;
    void IndexPersistentStamp(TerrainDeformSceneBucket& bucket,
                              std::uint64_t globalIdx,
                              const Kite::SDK::TerrainDeformStampPOD& stamp);

    std::unordered_map<std::uint64_t, TerrainDeformSceneBucket> m_Scenes;
};

} // namespace KiteTerrain
