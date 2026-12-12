#pragma once
#include <Kite/Export.hpp>
#include <Kite/Entity.hpp>
#include <Kite/WorldPartition.hpp>
#include <Kite/WorldCell.hpp>
#include <map>
#include <set>

#include <glm/glm.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite {

    class Scene;
    class SceneData;
    class PhysicsScene;

    struct WorldSource {
        uint64_t Id = 0;
        glm::dvec3 Position{}, Velocity{};
        double RadiusScale = 1;
        int32_t Priority = 0;
        bool Safety = true;
    };

    struct WorldLimits {
        uint64_t WorkerBytes = 64ull << 20;
        uint32_t Spawn = 128, Teardown = 128, MutationMicros = 4000;
        double LeadSeconds = 2, MaxLead = 512;
    };

    struct WorldDemand {
        std::vector<WorldCellKey> Read, Retire;
        uint64_t Blocked = 0, OldestWait = 0;
        size_t Visited = 0;
    };

    // Scheduling is independent of completion order. Reservations stay charged
    // until the last reader or retiring group explicitly releases its ticket.
    class WorldPartitionPlanner {
    public:
        KITE_API bool Open(WorldManifest manifest, WorldLimits limits = {});
        KITE_API WorldDemand Plan(std::span<const WorldSource> sources);
        KITE_API bool Pin(WorldCellKey key, uint64_t token);
        KITE_API void Unpin(uint64_t token);
        KITE_API bool SetLayers(const std::map<uint8_t, bool>& changes);
        KITE_API void Release(WorldCellKey key);
        KITE_API void ReadFinished(WorldCellKey key);
        void Quarantine(WorldCellKey key) { m_Failed.insert(key); }
        KITE_API bool Reconcile(WorldCellKey key, uint64_t expanded);
        KITE_API const WorldCellSpec* Find(WorldCellKey key) const;
        const WorldManifest& Manifest() const { return m_World; }
        const WorldLimits& Limits() const { return m_Limits; }
        uint64_t Bytes() const { return m_Bytes; }
        uint64_t Peak() const { return m_Peak; }
        uint64_t ReadingBytes() const { return m_Reading; }
        const auto& Layers() const { return m_Layers; }

    private:
        struct Reservation { uint64_t Size, LastUse; bool Reading; };
        WorldManifest m_World;
        WorldLimits m_Limits;
        std::map<WorldCellKey, size_t> m_Index;
        std::map<int32_t, std::map<int32_t, std::vector<size_t>>> m_Tiles;
        std::map<uint8_t, WorldPartitionLayerDefinition> m_Layers;
        // A destination ticket must never release an identically numbered external pin.
        friend class WorldStream;
        enum class PinKind { External, Destination };
        bool Pin(WorldCellKey key, uint64_t token, PinKind kind);
        void Unpin(uint64_t token, PinKind kind);
        std::map<WorldCellKey, std::set<std::pair<PinKind, uint64_t>>> m_Pins;
        std::map<WorldCellKey, Reservation> m_Active;
        std::map<std::string, size_t> m_References;
        std::map<WorldCellKey, uint64_t> m_Wait;
        std::set<WorldCellKey> m_Failed;
        uint64_t m_Tick = 0, m_Bytes = 0, m_Peak = 0, m_Reading = 0;
        uint32_t m_Jobs = 0;
    };

    struct WorldPartitionStats {
        uint32_t RegisteredCellCount = 0u;
        uint32_t ResidentCellCount = 0u;
        uint32_t LoadingCellCount = 0u;
        uint32_t CompletedLoads = 0u;
        uint32_t EvictedCells = 0u;
        uint64_t CurrentRamBytes = 0ull;
    };

    /**
     * @brief Unbounded (TX, TZ) async World Partition cell streamer (KTDC WPAR .kitecell).
     */
    class WorldPartitionSystem {
    public:
        using CellPathResolverFn = std::function<std::string(WorldTileCoord)>;

        struct CompletedCellJob {
            WorldTileCoord Coord{};
            WorldPartitionCellPayload Payload{};
            uint64_t EstimatedRamBytes = 0ull;
            bool Succeeded = false;
        };

        struct SharedState {
            std::atomic<bool> Alive{ true };
            std::atomic<uint32_t> PendingJobs{ 0u };
            std::mutex CompletedMutex;
            std::vector<CompletedCellJob> CompletedQueue;
        };

        KITE_API WorldPartitionSystem();
        KITE_API ~WorldPartitionSystem();

        WorldPartitionSystem(const WorldPartitionSystem&) = delete;
        WorldPartitionSystem& operator=(const WorldPartitionSystem&) = delete;

        KITE_API void Configure(const WorldPartitionConfig& config);
        const WorldPartitionConfig& GetConfig() const noexcept { return m_Config; }

        KITE_API void SetCellPathResolver(CellPathResolverFn resolver);
        KITE_API void RegisterCell(WorldTileCoord coord, std::string virtualPath);
        KITE_API void ClearRegisteredCells();

        KITE_API void Update(SceneData& scene, PhysicsScene* physicsScene = nullptr);
        KITE_API void UpdateWithAnchors(SceneData* scene,
                                        PhysicsScene* physicsScene,
                                        std::span<const glm::dvec3> anchorsD);
        KITE_API void Shutdown(SceneData* scene = nullptr, PhysicsScene* physicsScene = nullptr);

        KITE_API bool IsCellResident(WorldTileCoord coord) const;
        KITE_API const WorldPartitionCellPayload* GetCellPayload(WorldTileCoord coord) const;
        KITE_API WorldPartitionStats GetStats() const;

    private:
        struct CellSlot {
            WorldTileCoord Coord{};
            std::string VirtualPath;
            WorldCellResidencyState State = WorldCellResidencyState::Unloaded;
            uint64_t LastUsedTick = 0ull;
            uint64_t EstimatedRamBytes = 0ull;
            bool HasPayload = false;
            WorldPartitionCellPayload Payload{};
            std::vector<UUID> SpawnedEntityUUIDs;
        };

        std::string ResolveCellPath(WorldTileCoord coord) const;
        void ActivateCompletedJob(const CompletedCellJob& job, SceneData* scene);
        void EvictSlot(CellSlot& slot, SceneData* scene);
        void ReportMemoryTelemetry();

        WorldPartitionConfig m_Config{};
        CellPathResolverFn m_PathResolver;
        std::unordered_map<WorldTileCoord, CellSlot, WorldTileCoordHash> m_Cells;
        std::vector<CompletedCellJob> m_PendingActivations;
        std::shared_ptr<SharedState> m_SharedState;
        uint64_t m_Tick = 0ull;
        uint32_t m_CompletedLoads = 0u;
        uint32_t m_EvictedCells = 0u;
        uint64_t m_CurrentRamBytes = 0ull;
        uint32_t m_MemoryDomainId = UINT32_MAX;
    };

} // namespace Kite
