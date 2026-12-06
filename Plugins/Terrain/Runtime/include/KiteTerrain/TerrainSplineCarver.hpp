#pragma once
#include <Kite/PluginSDK.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <array>
#include <cstdint>
#include <limits>
#include <vector>

namespace KiteTerrain {

enum class SplineCarveMode : std::uint8_t {
    Both = 0u,
    RaiseOnly = 1u,
    LowerOnly = 2u,
    BridgeClearance = 3u,
    RiverChannel = 4u
};

struct SplineCarveSettings {
    float EmbankmentWidth = 4.0f;
    std::int32_t RoadLayerIndex = -1;
    float HeightOffset = 0.0f;
    SplineCarveMode Mode = SplineCarveMode::Both;
    std::int32_t BankLayerIndex = -1;
    float RiverDepthMeters = 2.5f;
    float RiverBankSlopeWidth = 3.0f;
    float BridgeClearanceMeters = 6.0f;
    bool PunchTunnelPortals = false;
    float FoliageExclusionExtraMargin = 1.0f;
};

struct SplineCarveHoleDelta {
    std::uint32_t QX = 0u;
    std::uint32_t QZ = 0u;
    std::uint8_t OldHole = 0u;
    std::uint8_t NewHole = 0u;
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

    bool HadBeforeLayer = false;
    TerrainEditLayer BeforeLayer{};
    bool HasAfterLayer = false;
    TerrainEditLayer AfterLayer{};
    std::vector<std::uint32_t> AffectedChunks;
    std::vector<SplineCarveHoleDelta> HoleDeltas;

    bool IsEmpty() const noexcept {
        return AffectedChunks.empty() && !HasAfterLayer && HoleDeltas.empty();
    }

    std::uint32_t EstimatedBytes() const noexcept {
        std::size_t total = 256u + AffectedChunks.size() * sizeof(std::uint32_t) +
            HoleDeltas.size() * sizeof(SplineCarveHoleDelta);
        auto addLayerBytes = [&](const TerrainEditLayer& l) {
            for (const auto& [_, tile] : l.HeightTiles) {
                total += tile.Values.size() * sizeof(float) + tile.Masks.size();
            }
            for (const auto& [_, stile] : l.SplatTiles) {
                total += stile.TargetWeights8.size() + stile.Mask.size();
            }
        };
        if (HadBeforeLayer) addLayerBytes(BeforeLayer);
        if (HasAfterLayer) addLayerBytes(AfterLayer);
        return static_cast<std::uint32_t>(std::min<std::size_t>(total, std::numeric_limits<std::uint32_t>::max()));
    }

    bool Apply(NativeTerrain& terrain, bool redo) const noexcept;
};

struct TerrainSplineCarver {
    // Queries "kite.spline.curve/v1" via PluginBusServiceId = 10 ONLY.
    // Writes non-destructively into a SplineCarve layer keyed by LinkedSplineUUID.
    static bool CarveSplineIntoTerrain(const Kite::SDK::RuntimeServices* services,
                                       const Kite::SDK::PluginBusService* bus,
                                       std::uint64_t owner,
                                       NativeTerrain& terrain,
                                       std::uint64_t splineEntityId,
                                       const SplineCarveSettings& settings,
                                       SplineCarveUndoSnapshot& outSnapshot);

    // Queries "kite.spline.junction/v1" via PluginBusServiceId = 10 ONLY.
    // Flattens the road junction hub + arm fillets into a non-destructive SplineCarve layer.
    static bool CarveJunctionIntoTerrain(const Kite::SDK::RuntimeServices* services,
                                         const Kite::SDK::PluginBusService* bus,
                                         std::uint64_t owner,
                                         NativeTerrain& terrain,
                                         std::uint64_t junctionEntityId,
                                         const SplineCarveSettings& settings,
                                         SplineCarveUndoSnapshot& outSnapshot);

    // Recomputes any existing SplineCarve layer linked to splineEntityId when the spline
    // is edited, moved, or deleted, restoring underlying BaseHeights cleanly.
    static bool RefreshLinkedSplineLayer(const Kite::SDK::RuntimeServices* services,
                                         const Kite::SDK::PluginBusService* bus,
                                         std::uint64_t owner,
                                         NativeTerrain& terrain,
                                         std::uint64_t splineEntityId,
                                         float outLocalMin3[3],
                                         float outLocalMax3[3],
                                         std::uint32_t& outModMask);
};

} // namespace KiteTerrain
