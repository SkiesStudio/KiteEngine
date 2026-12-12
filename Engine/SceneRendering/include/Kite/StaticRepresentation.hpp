#pragma once
#include <Kite/RenderWorld.hpp>
#include <span>

namespace Kite {
    // Publish one immutable set before the forward, visibility, shadow, picking
    // and velocity lists diverge. No pass in this contract supports a fade.
    enum class StaticRepresentation { Detail, Proxy };

    inline StaticRepresentation AppendStaticRepresentation(
            RenderWorld& world, std::span<const RenderMeshInstance> detail,
            std::span<const RenderMeshInstance> proxy, bool requestProxy, bool proxyReady,
            StaticRepresentation previous) {
        const bool useProxy = requestProxy && proxyReady && !proxy.empty();
        const auto owner = useProxy ? StaticRepresentation::Proxy : StaticRepresentation::Detail;
        const auto selected = useProxy ? proxy : detail;
        for (auto item : selected) {
            item.IsHLODProxy = useProxy;
            if (owner != previous) {
                item.PrevWorldTransform = item.WorldTransform;
                item.HasMotionHistory = false;
            }
            world.Meshes.push_back(item);
        }
        return owner;
    }
}
