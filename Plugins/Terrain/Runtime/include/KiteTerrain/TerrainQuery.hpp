#pragma once
#include <Kite/PluginSDK.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <cstdint>
#include <string_view>

namespace KiteTerrain {

struct QuadLayerSample {
    std::uint32_t LayerIndex = 0u;
    std::uint32_t SurfaceTagId = 0u;
};

// Matches KiteEngine SurfaceTagRegistry::Hash (FNV-1a lowercase ASCII; "default"/empty -> 0, hash 0 -> 1).
std::uint32_t ComputeSurfaceTagId(std::string_view tagName) noexcept;

// Returns the dominant paint layer index & resolved SurfaceTagId at quad (qx, qz).
QuadLayerSample SampleQuadDominantLayer(const NativeTerrain& terrain,
                                        std::uint32_t qx,
                                        std::uint32_t qz) noexcept;

// Evaluates exact bilinear height, world-space normal, hole mask, top-4 normalized
// splat layers/weights, dominant SurfaceTagId, and M35-ready GroundAlbedoRGB[3].
bool SampleTerrainSurfaceAtWorldXZ(const NativeTerrain& terrain,
                                   const Kite::SDK::Transform& worldTransform,
                                   float worldX,
                                   float worldZ,
                                   Kite::SDK::Contracts::TerrainSurfaceSampleV1& outSample) noexcept;

} // namespace KiteTerrain
