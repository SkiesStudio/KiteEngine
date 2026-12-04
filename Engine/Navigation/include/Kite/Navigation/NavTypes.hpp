#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Kite::Navigation {

    using NavPolyRef = uint64_t;
    inline constexpr NavPolyRef kInvalidNavPolyRef = 0ull;

    using NavCrowdAgentHandle = uint64_t;
    inline constexpr NavCrowdAgentHandle kInvalidCrowdAgentHandle = 0ull;

    enum class NavAreaId : uint8_t {
        Null = 0,
        Walkable = 1,
        Road = 2,
        Grass = 3,
        Mud = 4,
        Water = 5,
        Jump = 6,
        Door = 7,
        Custom0 = 8,
        MaxAreas = 64
    };

    enum NavPolyFlags : uint16_t {
        NavPolyFlag_None     = 0,
        NavPolyFlag_Walk     = 1u << 0,
        NavPolyFlag_Swim     = 1u << 1,
        NavPolyFlag_Door     = 1u << 2,
        NavPolyFlag_Jump     = 1u << 3,
        NavPolyFlag_Disabled = 1u << 4,
        NavPolyFlag_All      = 0xFFFFu
    };

    [[nodiscard]] inline uint16_t DefaultPolyFlagsForArea(NavAreaId area) noexcept {
        switch (area) {
            case NavAreaId::Null:  return NavPolyFlag_None;
            case NavAreaId::Water: return NavPolyFlag_Swim;
            case NavAreaId::Jump:  return NavPolyFlag_Jump;
            case NavAreaId::Door:  return NavPolyFlag_Door;
            default:               return NavPolyFlag_Walk;
        }
    }

    struct KITE_API NavAgentProfile {
        uint32_t AgentTypeId = 0;
        std::string Name = "Humanoid";

        float Radius = 0.4f;
        float Height = 1.8f;
        float MaxClimb = 0.4f;
        float MaxSlopeDeg = 45.0f;

        float CellSize = 0.2f;
        float CellHeight = 0.2f;
        int32_t TileSizeVoxels = 48;

        uint32_t MaxTiles = 1024;
        uint32_t MaxPolysPerTile = 1024;
        uint32_t MaxAgents = 256;
        uint32_t MaxLayersPerTile = 8;
        uint32_t MaxObstacles = 256;

        float MaxSimplificationError = 1.3f;
        int32_t MinRegionArea = 8;
        int32_t MergeRegionArea = 20;
        float DetailSampleDist = 6.0f;
        float DetailSampleMaxError = 1.0f;

        [[nodiscard]] bool Validate(std::string* outError = nullptr) const;
    };

    struct NavQueryFilter {
        std::array<float, 64> AreaCosts = []() {
            std::array<float, 64> costs{};
            costs.fill(1.0f);
            costs[0] = 0.0f;
            return costs;
        }();
        uint16_t IncludeFlags = NavPolyFlag_All;
        uint16_t ExcludeFlags = NavPolyFlag_Disabled;
    };

    struct SurfaceAreaRule {
        uint32_t SurfaceTagId = 0;
        NavAreaId AreaId = NavAreaId::Walkable;
    };

    /// Computes canonical FNV-1a surface tag ID compatible with Physics SurfaceTagRegistry.
    [[nodiscard]] KITE_API uint32_t ComputeNavSurfaceTagId(std::string_view tagName) noexcept;

    enum class NavModifierShape : uint8_t {
        Box = 0,
        Cylinder = 1
    };

    struct NavModifierInput {
        NavModifierShape Shape = NavModifierShape::Box;
        glm::vec3 Center{0.0f};
        glm::vec3 HalfExtents{1.0f};
        float YawRadians = 0.0f;
        float Radius = 1.0f;
        float Height = 2.0f;
        NavAreaId AreaId = NavAreaId::Null;
        int32_t Priority = 0;
        uint32_t AgentTypeMask = 0xFFFFFFFFu;
        bool FromExternalProvider = false;
    };

    struct NavOffMeshLinkInput {
        glm::vec3 Start{0.0f};
        glm::vec3 End{0.0f};
        float Radius = 0.5f;
        bool Bidirectional = true;
        NavAreaId AreaId = NavAreaId::Jump;
        uint32_t UserId = 0;
        uint32_t AgentTypeMask = 0xFFFFFFFFu;
    };

    enum class NavObstacleShape : uint8_t {
        Cylinder = 0,
        OrientedBox = 1
    };

    struct NavObstacleDesc {
        NavObstacleShape Shape = NavObstacleShape::Cylinder;
        /// Base center for Cylinder; bounding box center for OrientedBox.
        glm::vec3 Position{0.0f};
        glm::vec3 HalfExtents{0.5f};
        float Radius = 0.5f;
        float Height = 2.0f;
        float YawRadians = 0.0f;
    };

    struct NavTileUpdateStats {
        uint32_t RebuiltTiles = 0;
        uint32_t PendingRebuilds = 0;
        bool UpToDate = true;
    };

    enum class NavPathStatus : uint8_t {
        Success = 0,
        Partial = 1,
        Failed = 2,
        Unavailable = 3
    };

    enum NavPointFlagBits : uint8_t {
        NavPointFlag_Straight          = 0,
        NavPointFlag_Start             = 1u << 0,
        NavPointFlag_End               = 1u << 1,
        NavPointFlag_OffMeshConnection = 1u << 2
    };

    struct NavPathResult {
        NavPathStatus Status = NavPathStatus::Unavailable;
        std::vector<glm::vec3> Points;
        std::vector<NavPolyRef> PolyPath;
        std::vector<uint8_t> PointFlags;
    };

    struct NavRaycastHit {
        bool Hit = false;
        float T = 1.0f;
        glm::vec3 HitPoint{0.0f};
        glm::vec3 HitNormal{0.0f};
        NavPolyRef HitPoly = kInvalidNavPolyRef;
    };

    struct NavPointSample {
        bool Valid = false;
        glm::vec3 Position{0.0f};
        NavPolyRef PolyRef = kInvalidNavPolyRef;
        NavAreaId AreaId = NavAreaId::Null;
    };

    struct NavCrowdAgentParams {
        float Radius = 0.4f;
        float Height = 1.8f;
        float MaxAcceleration = 8.0f;
        float MaxSpeed = 3.5f;
        float CollisionQueryRange = 4.8f;
        float PathOptimizationRange = 12.0f;
        float SeparationWeight = 2.0f;
        uint8_t ObstacleAvoidanceType = 3;
        uint8_t QueryFilterType = 0;
        bool AnticipateTurns = true;
        bool OptimizeVisibility = true;
        bool OptimizeTopology = true;
        bool ObstacleAvoidance = true;
        bool Separation = true;
    };

    struct NavCrowdAgentState {
        bool Active = false;
        bool HasTarget = false;
        bool OnOffMeshLink = false;
        glm::vec3 Position{0.0f};
        glm::vec3 Velocity{0.0f};
        glm::vec3 DesiredVelocity{0.0f};
        glm::vec3 TargetPosition{0.0f};
        uint8_t TargetState = 0;
        float DistanceToTarget = 0.0f;
    };

    enum NavDebugDrawMask : uint32_t {
        NavDebugDraw_None         = 0,
        NavDebugDraw_Polys        = 1u << 0,
        NavDebugDraw_TileBorders  = 1u << 1,
        NavDebugDraw_Obstacles    = 1u << 2,
        NavDebugDraw_OffMeshLinks = 1u << 3,
        NavDebugDraw_AgentPaths   = 1u << 4,
        NavDebugDraw_All          = 0x1Fu
    };

    struct NavDebugLine {
        glm::vec3 Start{0.0f};
        glm::vec3 End{0.0f};
        uint32_t ColorABGR = 0xFFFFFFFFu;
    };

    inline constexpr uint32_t kNavMetaFlag_HasDynamicTileCache   = 1u << 0;
    inline constexpr uint32_t kNavMetaFlag_HasExternalProviders  = 1u << 1;

    struct NavMeshMetaV1 {
        uint32_t FormatVersion = 1;
        uint32_t PolyRefBits = 64;
        uint32_t AgentLayerCount = 0;
        uint32_t Flags = 0;
        uint64_t SceneGeometryHash = 0;
        uint64_t ExternalProviderHash = 0;
        uint64_t ConfigAndLinksHash = 0;
        float BoundsMin[3]{};
        float BoundsMax[3]{};
    };

    struct NavBakeTileData {
        int32_t Tx = 0;
        int32_t Ty = 0;
        int32_t TLayer = 0;
        std::vector<uint8_t> Data;
    };

    struct NavMeshLayerData {
        uint32_t AgentTypeId = 0;
        bool IsTileCache = true;
        float Origin[3]{};
        float TileWidth = 0.0f;
        float TileHeight = 0.0f;
        int32_t GridWidth = 0;
        int32_t GridHeight = 0;
        uint32_t MaxTiles = 0;
        uint32_t MaxPolysPerTile = 0;
        uint32_t MaxLayersPerTile = 8;
        uint32_t MaxObstacles = 256;
        float CellSize = 0.2f;
        float CellHeight = 0.2f;
        float WalkableHeight = 1.8f;
        float WalkableRadius = 0.4f;
        float WalkableClimb = 0.4f;
        float MaxSimplificationError = 1.3f;
        std::vector<NavBakeTileData> Tiles;
    };

    struct NavMeshAssetData {
        NavMeshMetaV1 Meta;
        std::vector<NavAgentProfile> Profiles;
        std::array<float, 64> DefaultAreaCosts = []() {
            std::array<float, 64> costs{};
            costs.fill(1.0f);
            costs[0] = 0.0f;
            return costs;
        }();
        std::vector<SurfaceAreaRule> SurfaceRules;
        std::vector<NavOffMeshLinkInput> OffMeshLinks;
        std::vector<NavMeshLayerData> Layers;
    };

} // namespace Kite::Navigation
