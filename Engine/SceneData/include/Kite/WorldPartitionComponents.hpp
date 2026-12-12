#pragma once
#include <Kite/WorldPartitionDocument.hpp>

namespace Kite {
    // The group root can carry policy even when it has no renderable geometry.
    struct WorldPartitionGroupComponent {
        uint32_t WorldPartitionLayer = 0;
        WorldSavePolicy SavePolicy = WorldSavePolicy::ResetOnUnload;
    };

    // Generated static proxy metadata. Bounds are relative to LocalOrigin.
    // Coverage, visibility, residency handles and fences belong to runtime state.
    struct HLODProxyComponent {
        uint64_t SourceGroup = 0;
        WorldTileCoord Tile{};
        int32_t Tier = 0;
        glm::dvec3 LocalOrigin{ 0.0 };
        glm::vec3 BoundsMin{ 0.0f };
        glm::vec3 BoundsMax{ 0.0f };
        std::string ProxyAsset;
        uint64_t SourceHash = 0;

        bool operator==(const HLODProxyComponent&) const = default;
    };
}
