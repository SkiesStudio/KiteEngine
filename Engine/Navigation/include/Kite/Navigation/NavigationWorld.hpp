#pragma once
#include <Kite/Export.hpp>
#include <Kite/Navigation/NavTypes.hpp>

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Kite::Navigation {

    struct NavVolumeMountDesc {
        uint64_t VolumeId = 0;
        int32_t Priority = 0;
        glm::vec3 BoundsMin{0.0f};
        glm::vec3 BoundsMax{0.0f};
    };

    class KITE_API NavigationWorld {
    public:
        NavigationWorld();
        ~NavigationWorld();

        NavigationWorld(const NavigationWorld&) = delete;
        NavigationWorld& operator=(const NavigationWorld&) = delete;
        NavigationWorld(NavigationWorld&&) noexcept;
        NavigationWorld& operator=(NavigationWorld&&) noexcept;

        // Volume lifecycle
        bool MountVolume(const NavVolumeMountDesc& desc,
                         const NavMeshAssetData& assetData,
                         std::string* outError = nullptr);
        bool UnmountVolume(uint64_t volumeId);
        bool ReplaceVolumeLayerTiles(uint64_t volumeId,
                                     uint32_t agentTypeId,
                                     std::span<const NavBakeTileData> tiles,
                                     std::string* outError = nullptr);
        void Clear();

        [[nodiscard]] size_t GetMountedVolumeCount() const noexcept;
        [[nodiscard]] size_t GetActiveCrowdAgentCount() const noexcept;
        [[nodiscard]] uint64_t GetTotalResidentMemoryBytes() const noexcept;

        // Dynamic obstacles
        void AddOrUpdateObstacle(uint64_t obstacleId, const NavObstacleDesc& desc);
        void RemoveObstacle(uint64_t obstacleId);
        [[nodiscard]] NavTileUpdateStats TickTileUpdates(float dt, uint32_t maxTileRebuildsPerTick = 4);

        // Thread-safe pathfinding & spatial queries
        [[nodiscard]] NavPathResult FindPath(uint32_t agentTypeId,
                                             const glm::vec3& start,
                                             const glm::vec3& end,
                                             const NavQueryFilter& filter = {},
                                             const glm::vec3& halfExtents = {2.0f, 4.0f, 2.0f}) const;

        [[nodiscard]] NavRaycastHit RaycastNavMesh(uint32_t agentTypeId,
                                                   const glm::vec3& start,
                                                   const glm::vec3& end,
                                                   const NavQueryFilter& filter = {},
                                                   const glm::vec3& halfExtents = {2.0f, 4.0f, 2.0f}) const;

        [[nodiscard]] NavPointSample FindNearestPoint(uint32_t agentTypeId,
                                                      const glm::vec3& point,
                                                      const NavQueryFilter& filter = {},
                                                      const glm::vec3& halfExtents = {2.0f, 4.0f, 2.0f}) const;

        [[nodiscard]] NavPointSample FindRandomPoint(uint32_t agentTypeId,
                                                     const NavQueryFilter& filter = {},
                                                     uint32_t seed = 0) const;

        [[nodiscard]] NavPointSample FindRandomPointAroundCircle(uint32_t agentTypeId,
                                                                 const glm::vec3& center,
                                                                 float maxRadius,
                                                                 const NavQueryFilter& filter = {},
                                                                 uint32_t seed = 0,
                                                                 const glm::vec3& halfExtents = {2.0f, 4.0f, 2.0f}) const;

        // DetourCrowd agent management
        [[nodiscard]] NavCrowdAgentHandle AddAgent(uint32_t agentTypeId,
                                                   const glm::vec3& position,
                                                   const NavCrowdAgentParams& params = {});
        bool RemoveAgent(NavCrowdAgentHandle handle);
        bool RequestMoveTarget(NavCrowdAgentHandle handle,
                               const glm::vec3& target,
                               const NavQueryFilter* filter = nullptr);
        bool ResetMoveTarget(NavCrowdAgentHandle handle);
        bool UpdateAgentParams(NavCrowdAgentHandle handle, const NavCrowdAgentParams& params);
        bool SyncAgentPositionAndVelocity(NavCrowdAgentHandle handle,
                                          const glm::vec3& position,
                                          const glm::vec3& velocity,
                                          float repathDeviationThreshold = 0.75f);
        void TickCrowd(float dt);
        bool GetAgentState(NavCrowdAgentHandle handle, NavCrowdAgentState& outState) const;

        // Debug overlay geometry extraction
        void ExtractDebugLines(uint32_t drawMask,
                               std::vector<NavDebugLine>& outLines,
                               uint32_t agentTypeId = 0xFFFFFFFFu) const;

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };

} // namespace Kite::Navigation
