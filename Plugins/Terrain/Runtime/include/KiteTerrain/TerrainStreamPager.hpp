#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainContainer.hpp>
#include <KiteTerrain/TerrainHLOD.hpp>
#include <KiteTerrain/TerrainMeshBuilder.hpp>
#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace KiteTerrain {

struct TerrainStreamingConfig {
    bool Enabled = false;
    float StreamInRadius = 512.0f;
    float StreamOutRadius = 640.0f;
    std::uint64_t RamBudgetBytes = 64ull * 1024ull * 1024ull;
    std::uint64_t VramBudgetBytes = 64ull * 1024ull * 1024ull;
    std::uint32_t MaxConcurrentLoads = 4u;
    std::uint32_t MaxMountsPerTick = 4u;
};

struct TerrainStreamingStats {
    std::uint32_t ResidentChunkCount = 0u;
    std::uint32_t PendingLoadCount = 0u;
    std::uint32_t LoadedTotalCount = 0u;
    std::uint32_t EvictedTotalCount = 0u;
    std::uint32_t ResidentHlodCount = 0u;
    std::uint32_t Reserved = 0u;
    std::uint64_t CurrentRamBytes = 0ull;
    std::uint64_t CurrentVramBytes = 0ull;
    std::uint64_t PeakRamBytes = 0ull;
    std::uint64_t PeakVramBytes = 0ull;
    std::uint64_t MainThreadIoBytes = 0ull;
    std::uint64_t WorkerIoCount = 0ull;
    std::uint64_t WorkerIoBytes = 0ull;
};

enum class ChunkResidencyState : std::uint8_t {
    Unloaded = 0,
    InFlight = 1,
    ReadyToMount = 2,
    Resident = 3
};

struct StreamedChunkSlot {
    ChunkResidencyState State = ChunkResidencyState::Unloaded;
    std::uint64_t LastUsedTick = 0ull;
    std::uint64_t RamBytes = 0ull;
    std::uint64_t VramBytes = 0ull;
    std::uint64_t ProxyId = 0ull;
    std::uint32_t ChunkX = 0u;
    std::uint32_t ChunkZ = 0u;
    std::array<float, 3> WorldBoundsMin{0.0f, 0.0f, 0.0f};
    std::array<float, 3> WorldBoundsMax{0.0f, 0.0f, 0.0f};
    StreamedChunkPayload Payload{};
};

class TerrainStreamPager {
public:
    using ChunkEventFn = std::function<void(std::uint32_t chunkIdx, const StreamedChunkSlot& slot)>;

    TerrainStreamPager();
    ~TerrainStreamPager();
    TerrainStreamPager(const TerrainStreamPager&) = delete;
    TerrainStreamPager& operator=(const TerrainStreamPager&) = delete;

    bool InitializeFromVfs(const char* virtualPath,
                           const Kite::SDK::AssetIOService* assetIO,
                           std::uint64_t owner,
                           NativeTerrain& terrain,
                           const TerrainStreamingConfig& config);

    bool InitializeInMemory(NativeTerrain& terrain,
                            const TerrainStreamingConfig& config);

    void Configure(const TerrainStreamingConfig& config);
    const TerrainStreamingConfig& GetConfig() const noexcept { return m_Config; }

    void Tick(const Kite::SDK::RuntimeServices* services,
              const Kite::SDK::ProceduralGeometryService* procGeo,
              const Kite::SDK::SimulationScaleService* simScale,
              const Kite::SDK::AssetIOService* assetIO,
              std::uint64_t owner,
              NativeTerrain& terrain,
              const Kite::SDK::Transform& terrainXf,
              const float observerPos3[3],
              const ChunkEventFn& onChunkMounted = {},
              const ChunkEventFn& onChunkEvicted = {});

    void TickD(const Kite::SDK::RuntimeServices* services,
               const Kite::SDK::ProceduralGeometryService* procGeo,
               const Kite::SDK::SimulationScaleService* simScale,
               const Kite::SDK::AssetIOService* assetIO,
               std::uint64_t owner,
               NativeTerrain& terrain,
               const double terrainOriginD[3],
               const Kite::SDK::Transform& terrainXf,
               const double observerPosD[3],
               const ChunkEventFn& onChunkMounted = {},
               const ChunkEventFn& onChunkEvicted = {});

    void Shutdown(const Kite::SDK::ProceduralGeometryService* procGeo,
                  const Kite::SDK::SimulationScaleService* simScale,
                  std::uint64_t owner,
                  NativeTerrain& terrain,
                  const ChunkEventFn& onChunkEvicted = {});

    bool IsInitialized() const noexcept { return m_Initialized; }
    bool IsVfsBacked() const noexcept { return m_VfsBacked; }
    bool IsChunkResident(std::uint32_t chunkIndex) const noexcept;
    const StreamedChunkSlot* GetChunkSlot(std::uint32_t chunkIndex) const noexcept;
    const TerrainStreamIndex& GetStreamIndex() const noexcept { return m_Index; }
    const std::vector<std::uint8_t>& GetRawHlodSectionBytes() const noexcept { return m_RawHlodBytes; }
    std::vector<bool> BuildResidentMask() const;
    float EffectiveStreamOutRadius() const noexcept;
    const TerrainStreamingStats& GetStats() const noexcept { return m_Stats; }
    void SetResidentHlodCount(std::uint32_t count) noexcept { m_Stats.ResidentHlodCount = count; }
    void SyncHlodVisibility(const Kite::SDK::ProceduralGeometryService* procGeo,
                            std::uint64_t owner,
                            const NativeTerrain& terrain);
    const TerrainHlodSet& GetHlodSet() const noexcept { return m_HlodSet; }

    struct CompletedBuildItem {
        std::uint32_t ChunkIndex = 0u;
        StreamedChunkPayload Payload{};
        BuiltTerrainChunk Built{};
        bool Succeeded = false;
    };

    struct SharedAsyncState {
        std::atomic<bool> Alive{true};
        std::uint32_t PendingJobs = 0u;
        std::atomic<std::uint64_t> WorkerIoCount{0ull};
        std::atomic<std::uint64_t> WorkerIoBytes{0ull};
        std::deque<CompletedBuildItem> CompletedQueue;
    };

private:
    bool BuildInMemoryPayload(const NativeTerrain& terrain,
                              std::uint32_t chunkIndex,
                              StreamedChunkPayload& outPayload) const;
    void EvictChunk(std::uint32_t chunkIdx,
                    const Kite::SDK::ProceduralGeometryService* procGeo,
                    std::uint64_t owner,
                    NativeTerrain& terrain,
                    const ChunkEventFn& onChunkEvicted);
    void ReportMemoryTelemetry(const Kite::SDK::SimulationScaleService* simScale, std::uint64_t owner) const;

    TerrainStreamingConfig m_Config{};
    TerrainStreamingStats m_Stats{};
    TerrainStreamIndex m_Index{};
    std::shared_ptr<const TerrainStreamIndex> m_SharedIndex{};
    TerrainHlodSet m_HlodSet{};
    std::string m_VfsPath;
    std::vector<std::uint8_t> m_RawHlodBytes;
    std::vector<StreamedChunkSlot> m_Slots;
    std::shared_ptr<SharedAsyncState> m_AsyncState;
    std::uint64_t m_TickCounter = 0ull;
    float m_ChunkWorldSize = 64.0f;
    bool m_Initialized = false;
    bool m_VfsBacked = false;
};

} // namespace KiteTerrain
