#pragma once
#include <Kite/Export.hpp>
#include <Kite/Navigation/NavTypes.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <string>

namespace Kite::Navigation {

    struct NavMeshTileCacheInternal;

    class KITE_API NavMeshTileCache {
    public:
        NavMeshTileCache();
        ~NavMeshTileCache();

        NavMeshTileCache(const NavMeshTileCache&) = delete;
        NavMeshTileCache& operator=(const NavMeshTileCache&) = delete;
        NavMeshTileCache(NavMeshTileCache&&) noexcept;
        NavMeshTileCache& operator=(NavMeshTileCache&&) noexcept;

        bool InitializeFromLayer(const NavMeshLayerData& layerData,
                                 std::span<const NavOffMeshLinkInput> offMeshLinks,
                                 std::string* outError = nullptr);

        bool ReplaceTiles(std::span<const NavBakeTileData> tiles,
                          std::string* outError = nullptr);

        void Clear();

        [[nodiscard]] bool IsInitialized() const noexcept;
        [[nodiscard]] bool IsDynamicTileCache() const noexcept;
        [[nodiscard]] uint32_t GetAgentTypeId() const noexcept;
        [[nodiscard]] uint32_t GetLoadedTileCount() const noexcept;
        [[nodiscard]] uint32_t GetPolygonCount() const noexcept;
        [[nodiscard]] uint64_t GetResidentMemoryBytes() const noexcept;

        void AddOrUpdateObstacle(uint64_t obstacleId, const NavObstacleDesc& desc);
        void RemoveObstacle(uint64_t obstacleId);
        [[nodiscard]] NavTileUpdateStats TickUpdates(float dt, uint32_t maxTileRebuildsPerTick = 4);

        [[nodiscard]] uint32_t GetActiveObstacleCount() const noexcept;
        void AppendObstacleDebugLines(std::vector<NavDebugLine>& outLines) const;

    private:
        friend struct NavMeshTileCacheInternal;
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };

} // namespace Kite::Navigation
