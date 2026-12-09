#pragma once

#include <Kite/PluginSDK.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <KiteWater/NativeWater.hpp>

#include <cstdint>
#include <vector>

namespace KiteWater {

struct WaterBuiltMesh {
    std::vector<Kite::SDK::ProceduralVertexPOD> Vertices;
    std::vector<std::uint32_t> Indices;
    float LocalBoundsMin[3]{0.0f, 0.0f, 0.0f};
    float LocalBoundsMax[3]{0.0f, 0.0f, 0.0f};
    double SnappedOriginD[3]{0.0, 0.0, 0.0};
};

// Builds an LWC-snapped camera-centered concentric clipmap mesh with skirt + smooth geomorphing weights.
bool BuildOceanClipmapMesh(const NativeOceanWater& ocean,
                           double cameraWorldX,
                           double cameraWorldZ,
                           WaterBuiltMesh& outMesh);

// Builds a closed concave/convex lake polygon mesh with shoreline edge subdivision and terrain depth attributes.
bool BuildLakeBasinMesh(const NativeLakeWater& lake,
                        const Kite::SDK::WorldQueryService* worldQuery,
                        std::uint64_t ownerId,
                        WaterBuiltMesh& outMesh);

// Non-destructively carves a closed Lake boundary into overlapping Terrain heightmaps via PluginBus.
bool CarveLakeBasinIntoTerrain(const NativeLakeWater& lake,
                               const Kite::SDK::PluginBusService* bus,
                               std::uint64_t ownerId,
                               bool forceRecarve = false);

} // namespace KiteWater
