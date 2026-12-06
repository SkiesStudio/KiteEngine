#pragma once
#include <Kite/Export.hpp>
#include <Kite/Entity.hpp>
#include <Kite/WorldPartition.hpp>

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
