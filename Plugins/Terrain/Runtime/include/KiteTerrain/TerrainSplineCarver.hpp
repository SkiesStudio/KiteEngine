#pragma once
#include <Kite/PluginSDK.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <array>
#include <cstdint>
#include <limits>
#include <vector>

namespace KiteTerrain {

struct SplineCarveSettings {
    float EmbankmentWidth = 4.0f;
    std::int32_t RoadLayerIndex = -1;
    float HeightOffset = 0.0f;
};

struct CarveHeightDelta {
    std::uint32_t X = 0u;
    std::uint32_t Z = 0u;
    float OldHeight = 0.0f;
    float NewHeight = 0.0f;
};

struct CarveSplatDelta {
    std::uint32_t ChunkIdx = 0u;
    std::uint32_t PX = 0u;
    std::uint32_t PY = 0u;
    std::array<std::uint8_t, 8> OldWeights{};
    std::array<std::uint8_t, 8> NewWeights{};
};

struct SplineCarveUndoSnapshot {
    std::uint64_t SceneId = 0u;
    std::uint64_t EntityId = 0u;
    std::uint32_t ModificationMask = 0u;
    float BoundsMin[3]{
        std::numeric_limits<float>::max(),
        std::numeric_limits<float>::max(),
        std::numeric_limits<float>::max()
    };
    float BoundsMax[3]{
        std::numeric_limits<float>::lowest(),
        std::numeric_limits<float>::lowest(),
        std::numeric_limits<float>::lowest()
    };
    std::vector<CarveHeightDelta> HeightDeltas;
    std::vector<CarveSplatDelta> SplatDeltas;

    bool IsEmpty() const noexcept {
        return HeightDeltas.empty() && SplatDeltas.empty();
    }

    std::uint32_t EstimatedBytes() const noexcept {
        return static_cast<std::uint32_t>(
            128u +
            HeightDeltas.size() * sizeof(CarveHeightDelta) +
            SplatDeltas.size() * sizeof(CarveSplatDelta));
    }

    bool Apply(NativeTerrain& terrain, bool redo) const noexcept;
};

struct TerrainSplineCarver {
    // Queries "kite.spline.curve/v1" via PluginBusServiceId = 10 ONLY.
    // Returns false cleanly when kite.spline is disabled or the spline is missing.
    static bool CarveSplineIntoTerrain(const Kite::SDK::RuntimeServices* services,
                                       const Kite::SDK::PluginBusService* bus,
                                       std::uint64_t owner,
                                       NativeTerrain& terrain,
                                       std::uint64_t splineEntityId,
                                       const SplineCarveSettings& settings,
                                       SplineCarveUndoSnapshot& outSnapshot);
};

} // namespace KiteTerrain
