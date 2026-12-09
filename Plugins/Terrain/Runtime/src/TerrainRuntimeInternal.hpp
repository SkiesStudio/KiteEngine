#pragma once
#include <Kite/PluginSDK.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainContainer.hpp>
#include <KiteTerrain/TerrainDeformCoupling.hpp>
#include <KiteTerrain/TerrainErosion.hpp>
#include <KiteTerrain/TerrainHeightfieldAtlas.hpp>
#include <KiteTerrain/TerrainHeightmapIO.hpp>
#include <KiteTerrain/TerrainMeshBuilder.hpp>
#include <KiteTerrain/TerrainPhysics.hpp>
#include <KiteTerrain/TerrainQuery.hpp>
#include <KiteTerrain/TerrainSplineCarver.hpp>
#include <KiteTerrain/TerrainStreamPager.hpp>
#include <KiteTerrain/TerrainWorldGrid.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace KiteTerrain::detail {

using Data = KiteTerrain::NativeTerrain;

struct SplineRefreshTrack {
    std::uint64_t SceneId = 0u;
    std::uint64_t SplineId = 0u;
    std::chrono::steady_clock::time_point LastRefresh{};
    bool HasRefreshedOnce = false;
    bool Pending = false;
};

struct TrackedTerrain {
    Kite::SDK::EntityRef Entity{};
    Data* Instance = nullptr;
};

struct TerrainRuntimeState {
    const Kite::SDK::RuntimeServices* Services = nullptr;
    const Kite::SDK::ProceduralGeometryService* ProcGeoService = nullptr;
    const Kite::SDK::PhysicsService* PhysicsService = nullptr;
    const Kite::SDK::NavigationService* NavService = nullptr;
    const Kite::SDK::AssetIOService* AssetIOService = nullptr;
    const Kite::SDK::WorldQueryService* WorldQueryService = nullptr;
    const Kite::SDK::PluginBusService* BusService = nullptr;
    const Kite::SDK::SimulationScaleService* SimScaleService = nullptr;
    std::uint64_t Owner = 0u;
    std::uint64_t SplineModifiedSubId = 0u;
    std::uint64_t TerrainDeformSubId = 0u;
    std::mutex InstancesMutex;
    std::vector<TrackedTerrain> TrackedInstances;
    std::unordered_map<Data*, std::unique_ptr<KiteTerrain::TerrainStreamPager>> StreamPagers;
    std::unordered_map<Data*, std::unique_ptr<KiteTerrain::TerrainWorldGrid>> WorldGrids;
    std::unordered_map<Data*, std::unique_ptr<KiteTerrain::TerrainHeightfieldAtlas>> HeightfieldAtlases;
    KiteTerrain::TerrainDeformCouplingManager DeformCoupling;
    std::unordered_map<Data*, std::unique_ptr<KiteTerrain::TerrainErosionUndoPair>> PendingErosionUndo;
    std::unordered_map<std::uint64_t, SplineRefreshTrack> SplineRefreshTracks;
    float SplineRefreshDebounceSec = 0.05f;
    std::uint64_t SplineRefreshExecutedCount = 0u;
    std::uint64_t SplineRefreshCoalescedCount = 0u;
    std::uint32_t DebugOverlayChannelMask = 0u; // Default 0 = no per-frame debug lines submitted unless enabled
    std::vector<Kite::SDK::Transform> ScratchTransforms;
    std::vector<Kite::SDK::DebugLineDesc> ScratchLines;
    std::vector<Kite::SDK::DebugLineDesc> ScratchChunkBoundLines;
    std::vector<Kite::SDK::DebugLineDesc> ScratchLodColorLines;
    std::vector<Kite::SDK::DebugLineDesc> ScratchSlopeLines;
    std::vector<Kite::SDK::DebugLineDesc> ScratchPartitionCellLines;
    std::vector<Kite::SDK::DebugLineDesc> ScratchStreamingRingLines;
};

TerrainRuntimeState& RuntimeState() noexcept;

KiteTerrain::TerrainStreamPager* GetOrCreateStreamPager(Data& data);
KiteTerrain::TerrainStreamPager* FindStreamPager(Data* data) noexcept;
KiteTerrain::TerrainWorldGrid* GetOrCreateWorldGrid(Data& data);
KiteTerrain::TerrainWorldGrid* FindWorldGrid(Data* data) noexcept;
KiteTerrain::TerrainHeightfieldAtlas* GetOrCreateHeightfieldAtlas(Data& data);
KiteTerrain::TerrainHeightfieldAtlas* FindHeightfieldAtlas(Data* data) noexcept;
void DestroyHeightfieldAtlas(Data& data);
void SyncTerrainVisualRepresentation(Data& data,
                                     bool forceAll = false,
                                     const float* optionalLocalMin3 = nullptr,
                                     const float* optionalLocalMax3 = nullptr);

KiteTerrain::TerrainStreamPager::ChunkEventFn MakeStreamingMountCallback(Data& data);
KiteTerrain::TerrainStreamPager::ChunkEventFn MakeStreamingEvictCallback(Data& data);

void TrackInstance(Kite::SDK::EntityRef entity, Data* instance);
void UntrackInstance(Data* instance);
void TransformPoint(const Kite::SDK::Transform& t, const float* point, float* out) noexcept;
void NotifyTerrainModified(const Data& data, const float localMin3[3], const float localMax3[3], std::uint32_t modMask);

void BuildTerrainDebugOverlayLines(const Data& data,
                                   const Kite::SDK::Transform& t,
                                   const float observerWorld3[3],
                                   std::uint32_t channelMask,
                                   std::vector<Kite::SDK::DebugLineDesc>& outChunkBounds,
                                   std::vector<Kite::SDK::DebugLineDesc>& outLodColors,
                                   std::vector<Kite::SDK::DebugLineDesc>& outSlopeHeatmap,
                                   std::vector<Kite::SDK::DebugLineDesc>& outPartitionCells,
                                   std::vector<Kite::SDK::DebugLineDesc>& outStreamingRings);
std::uint32_t FlushPendingSplineRefreshes(std::uint64_t sceneId, bool forceImmediate);
std::uint32_t SyncLinkedSplineTransforms(Data& terrain);
void ApplySplineRefreshAcrossScene(std::uint64_t sceneId, std::uint64_t splineId);

// Component lifecycle hooks
void* TerrainComponentCreate(void*, Kite::SDK::EntityRef entity, const char* bytes, std::uint32_t count);
void TerrainComponentDestroy(void*, void* value);
bool TerrainComponentSerialize(void*, const void* value, Kite::SDK::TextSink sink, void* user);
void* TerrainComponentClone(void*, const void* value, Kite::SDK::EntityRef entity, const Kite::SDK::EntityRemap*, std::uint32_t);
void TerrainComponentStart(void*, void* value, Kite::SDK::EntityRef entity);
void TerrainComponentStop(void*, void* value, Kite::SDK::EntityRef entity);
void TerrainComponentUpdate(void*, void* value, Kite::SDK::EntityRef entity, Kite::SDK::Phase phase, float);
void TerrainComponentUpdateBatch(void*, void* const* instances, const Kite::SDK::EntityRef* entities,
                                 std::uint32_t count, Kite::SDK::Phase phase, float);

void OnSplineModifiedEvent(void*, std::uint64_t sceneId, const char*, const void* payload, std::uint32_t payloadSize);
void OnTerrainDeformEvent(void*, std::uint64_t sceneId, const char*, const void* payload, std::uint32_t payloadSize);
void OnErosionCompletedMainThread(std::uint64_t sceneId, std::uint64_t entityId, const KiteTerrain::TerrainErosionOutput& output);

// Spatial, WorldQuery, PluginBus & NavMesh walkable queries
bool WorldQuerySampleTerrain(void*, std::uint64_t sceneId, float worldX, float worldZ, Kite::SDK::WorldTerrainSamplePOD* outSample);
bool WorldQuerySampleTerrainD(void*, std::uint64_t sceneId, double worldX, double worldZ, Kite::SDK::WorldTerrainSamplePOD* outSample);
bool PluginBusSampleSurface(void*, std::uint64_t sceneId, float worldX, float worldZ, Kite::SDK::Contracts::TerrainSurfaceSampleV1* outSample);
bool PluginBusSampleFlowmap(void*, std::uint64_t sceneId, float worldX, float worldZ, Kite::SDK::Contracts::TerrainFlowmapSampleV1* outSample);
bool PluginBusCarveLakeBasin(void*, const Kite::SDK::Contracts::WaterBasinCarveRequestV1* request) noexcept;
void EmitWalkableGeometry(void*, std::uint64_t sceneId, const float* clipMin3, const float* clipMax3,
                          Kite::SDK::NavWalkableEmitFn emit, void* emitUser);

} // namespace KiteTerrain::detail
