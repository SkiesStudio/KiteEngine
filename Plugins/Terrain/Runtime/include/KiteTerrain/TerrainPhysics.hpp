#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainContainer.hpp>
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

    // Streaming-friendly single-chunk Jolt collider mount from full chunk payload (with per-quad SurfaceTagId & edge-chunk MeshShape fallback).
    static void SyncSingleChunkPhysicsBodyFromPayload(const Kite::SDK::RuntimeServices* services,
                                                      const Kite::SDK::PhysicsService* physics,
                                                      std::uint64_t owner,
                                                      NativeTerrain& terrain,
                                                      const StreamedChunkPayload& payload);

    // Legacy wrapper forwarding height/hole spans without splat payload.
    static void SyncSingleChunkPhysicsBodyFromPayload(const Kite::SDK::RuntimeServices* services,
                                                      const Kite::SDK::PhysicsService* physics,
                                                      std::uint64_t owner,
                                                      NativeTerrain& terrain,
                                                      std::uint32_t chunkIdx,
                                                      std::uint32_t chunkX,
                                                      std::uint32_t chunkZ,
                                                      std::uint32_t chunkSide,
                                                      const std::vector<float>& localHeights,
                                                      const std::vector<std::uint8_t>& localHoles);

    static void DestroySingleChunkPhysicsBody(const Kite::SDK::PhysicsService* physics,
                                              std::uint64_t owner,
                                              NativeTerrain& terrain,
                                              std::uint32_t chunkIdx) noexcept;

    // Destroys all physics bodies owned by terrain.
    static void DestroyPhysicsHandles(const Kite::SDK::PhysicsService* physics,
                                      std::uint64_t owner,
                                      NativeTerrain& terrain);
};

} // namespace KiteTerrain
