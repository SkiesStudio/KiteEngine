#pragma once
#include <Kite/StaticHLODContainer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIDevice.hpp>

namespace Kite {
    struct StaticHLODResources {
        RenderMeshRecord Mesh;
        RenderMaterialData Material;
        std::vector<RHI::RHICompletionToken> Pending;
        SHA256Digest Coverage, Revision;
        bool CastShadow = true;
        KITE_API bool Upload(std::span<const uint8_t> geometry, const std::array<std::span<const uint8_t>,3>& pages,
                             std::string& error);
        KITE_API bool Ready() const;
        KITE_API bool Append(RenderWorld& world, uint32_t pickId, uint64_t stableId, const glm::mat4& localToView) const;
    };
}
