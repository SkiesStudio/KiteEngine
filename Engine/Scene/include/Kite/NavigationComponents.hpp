#pragma once
#include <Kite/Navigation/NavTypes.hpp>
#include <Kite/UUID.hpp>

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Kite {

    enum NavGeometrySourceMaskBits : uint32_t {
        NavGeoSource_None              = 0,
        NavGeoSource_Meshes            = 1u << 0,
        NavGeoSource_Colliders         = 1u << 1,
        NavGeoSource_ExternalProviders = 1u << 2,
        NavGeoSource_All               = NavGeoSource_Meshes | NavGeoSource_Colliders | NavGeoSource_ExternalProviders
    };

    enum class NavAgentDriveMode : uint8_t {
        TransformOnly = 0,
        CharacterControllerInput = 1,
        RootMotion = 2
    };

    struct NavSurfaceAreaMapping {
        std::string SurfaceTag = "Default";
        uint32_t AreaId = static_cast<uint32_t>(Navigation::NavAreaId::Walkable);
    };

    /// Tier-2 HookedReflected Navigation Volume component.
    /// BakedNavBytes serves as an immutable O(1) copy-on-write snapshot between Edit and Play scenes.
    struct NavMeshVolumeComponent {
        glm::vec3 HalfExtents{25.0f, 10.0f, 25.0f};
        int32_t Priority = 0;
        bool EnableDynamicObstacles = true;
        uint32_t GeometrySourceMask = NavGeoSource_All;
        std::string BakedAssetPath;
        UUID BakedAssetUUID{0};
        uint32_t MaxTileRebuildsPerTick = 4;

        std::vector<Navigation::NavAgentProfile> AgentProfiles = {
            Navigation::NavAgentProfile{}
        };

        std::array<float, 64> AreaCosts = []() {
            std::array<float, 64> costs{};
            costs.fill(1.0f);
            costs[0] = 0.0f;
            return costs;
        }();

        std::vector<NavSurfaceAreaMapping> SurfaceAreaRules;

        // Transient runtime / Edit<->Play immutable snapshot state (not serialized)
        std::shared_ptr<const std::vector<uint8_t>> BakedNavBytes;
        uint64_t LastLoadedSceneHash = 0;
        uint64_t LastLoadedExternalHash = 0;
        uint64_t LastLoadedConfigHash = 0;
        bool RuntimeMounted = false;
        bool HasDirtyBounds = false;
        glm::vec3 DirtyBoundsMin{0.0f};
        glm::vec3 DirtyBoundsMax{0.0f};
        float DirtyDebounceTimer = 0.0f;
        uint64_t DirtyRebuildCount = 0;

        [[nodiscard]] std::vector<Navigation::SurfaceAreaRule> ResolveSurfaceAreaRules() const {
            std::vector<Navigation::SurfaceAreaRule> resolved;
            resolved.reserve(SurfaceAreaRules.size());
            for (const auto& entry : SurfaceAreaRules) {
                Navigation::SurfaceAreaRule r;
                r.SurfaceTagId = Navigation::ComputeNavSurfaceTagId(entry.SurfaceTag);
                r.AreaId = static_cast<Navigation::NavAreaId>(
                    entry.AreaId < 64u ? entry.AreaId : static_cast<uint32_t>(Navigation::NavAreaId::Walkable));
                resolved.push_back(r);
            }
            return resolved;
        }
    };

    /// Tier-1 PureReflected area modifier volume (e.g. Mud, Water, Null/Blocked).
    struct NavModifierVolumeComponent {
        uint32_t Shape = static_cast<uint32_t>(Navigation::NavModifierShape::Box);
        glm::vec3 HalfExtents{2.0f, 1.0f, 2.0f};
        float Radius = 2.0f;
        float Height = 2.0f;
        uint32_t AreaId = static_cast<uint32_t>(Navigation::NavAreaId::Mud);
        int32_t Priority = 0;
        uint32_t AgentTypeMask = 0xFFFFFFFFu;
    };

    /// Tier-1 PureReflected DetourCrowd navigation agent component.
    struct NavAgentComponent {
        uint32_t AgentTypeId = 0;
        uint32_t DriveMode = static_cast<uint32_t>(NavAgentDriveMode::CharacterControllerInput);
        float Radius = 0.4f;
        float Height = 1.8f;
        float Speed = 3.5f;
        float Acceleration = 8.0f;
        float StoppingDistance = 0.25f;
        bool AutoBrake = true;
        bool YieldToPawnInput = true;
        float RepathDeviationThreshold = 0.75f;
        uint32_t ObstacleAvoidanceQuality = 3;
        float SeparationWeight = 2.0f;

        // Transient runtime steering state (not serialized)
        bool HasDestination = false;
        glm::vec3 Destination{0.0f};
        bool HasSubmittedDestination = false;
        glm::vec3 LastSubmittedDestination{0.0f};
        Navigation::NavCrowdAgentHandle CrowdHandle = Navigation::kInvalidCrowdAgentHandle;
        bool DormantDetached = false;
        uint64_t LastRepathTick = 0;
        Navigation::NavCrowdAgentState LastState{};
        bool WasOnOffMeshLink = false;
        bool PathCompleteEmitted = false;
        bool PathFailedEmitted = false;
    };

    /// Tier-1 PureReflected DetourTileCache dynamic obstacle component.
    struct NavObstacleComponent {
        uint32_t Shape = static_cast<uint32_t>(Navigation::NavObstacleShape::Cylinder);
        glm::vec3 HalfExtents{0.5f, 1.0f, 0.5f};
        float Radius = 0.5f;
        float Height = 2.0f;
        bool CarveEnabled = true;
        float MoveThreshold = 0.1f;

        // Transient sync state (not serialized)
        glm::vec3 LastSyncedPos{0.0f};
        float LastSyncedYaw = 0.0f;
        bool RegisteredInWorld = false;
    };

    /// Tier-1 PureReflected point-to-point off-mesh navigation link.
    struct NavLinkComponent {
        glm::vec3 StartOffset{-1.0f, 0.0f, 0.0f};
        glm::vec3 EndOffset{1.0f, 0.0f, 0.0f};
        float Radius = 0.5f;
        bool Bidirectional = true;
        uint32_t AreaId = static_cast<uint32_t>(Navigation::NavAreaId::Jump);
        uint32_t UserId = 0;
        uint32_t AgentTypeMask = 0xFFFFFFFFu;
    };

} // namespace Kite
