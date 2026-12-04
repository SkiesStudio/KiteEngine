#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <cstdint>

namespace KiteTerrain {

struct TerrainPhysics {
    static constexpr float kTerrainActiveEdgeCosThreshold = 0.9961947f; // ~5 deg anti-ghosting

    // Creates or incrementally updates per-chunk Jolt HeightFieldShape colliders
    // (or exact-hole MeshShape fallback / edge-chunk MeshShape fallback).
    static void SyncChunkPhysicsBodies(const Kite::SDK::RuntimeServices* services,
                                       const Kite::SDK::PhysicsService* physics,
                                       std::uint64_t owner,
                                       NativeTerrain& terrain,
                                       bool forceAllChunks = false);

    // Destroys all physics bodies owned by terrain.
    static void DestroyPhysicsHandles(const Kite::SDK::PhysicsService* physics,
                                      std::uint64_t owner,
                                      NativeTerrain& terrain);
};

} // namespace KiteTerrain
