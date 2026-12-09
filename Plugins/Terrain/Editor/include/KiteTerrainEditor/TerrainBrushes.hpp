#pragma once
#include <Kite/PluginSDK.hpp>
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

namespace KiteTerrainEditor {

enum class TerrainBrushMode : std::int32_t {
    RaiseLower = 0,
    Smooth = 1,
    Flatten = 2,
    Ramp = 3,
    PaintLayer = 4,
    PaintHoles = 5,
    Noise = 6,
    CustomAlphaStamp = 7,
    Terrace = 8,
    Erosion = 9,
    DeformCrater = 10,
    DeformTrack = 11
};

struct TerrainBrushSettings {
    TerrainBrushMode Mode = TerrainBrushMode::RaiseLower;
    float Radius = 10.0f;
    float Strength = 2.0f;
    float Falloff = 0.5f;
    float FlattenHeight = 0.0f;
    std::int32_t TargetLayerIndex = 1;
    std::uint8_t EraseHoles = 0u;
    float NoiseFrequency = 0.08f;
    float StampRotationDeg = 0.0f;
    float TerraceStepHeight = 4.0f;
    float TerraceSharpness = 0.7f;
    float ErosionTalusAngleDeg = 35.0f;
    float StrokeSpacingFraction = 0.25f;
    bool HasRampStart = false;
    std::array<float, 3> RampStartLocal{0.0f, 0.0f, 0.0f};
    bool HasRampEnd = false;
    std::array<float, 3> RampEndLocal{0.0f, 0.0f, 0.0f};
};

struct AlphaStampBuffer {
    std::uint32_t Width = 0u;
    std::uint32_t Height = 0u;
    std::vector<float> Values; // [0..1]
    std::string SourcePath;

    bool Empty() const noexcept { return Width == 0u || Height == 0u || Values.size() != std::size_t(Width) * Height; }
    float SampleRotated(float u, float v, float rotationDeg) const noexcept;
};

struct HeightDeltaEntry {
    std::uint32_t X = 0u;
    std::uint32_t Z = 0u;
    float OldHeight = 0.0f;
    float NewHeight = 0.0f;
    std::uint8_t OldMask = 255u;
    std::uint8_t NewMask = 255u;
};

struct HoleDeltaEntry {
    std::uint32_t QX = 0u;
    std::uint32_t QZ = 0u;
    std::uint8_t OldHole = 0u;
    std::uint8_t NewHole = 0u;
};

struct SplatDeltaEntry {
    std::uint32_t ChunkIdx = 0u;
    std::uint32_t PX = 0u;
    std::uint32_t PY = 0u;
    std::array<std::uint8_t, 8> OldWeights{};
    std::array<std::uint8_t, 8> NewWeights{};
    std::uint8_t OldMask = 255u;
    std::uint8_t NewMask = 255u;
};

// Deduplicated sparse chunk-delta record (< 64 KB typical stroke footprint).
struct TerrainStrokeDelta {
    std::uint64_t SceneId = 0u;
    std::uint64_t EntityId = 0u;
    std::uint32_t ModificationMask = 0u;
    std::uint32_t TargetLayerId = 0u;
    bool HasTargetLayer = false;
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
    std::vector<HeightDeltaEntry> HeightDeltas;
    std::vector<HoleDeltaEntry> HoleDeltas;
    std::vector<SplatDeltaEntry> SplatDeltas;

    std::unordered_map<std::uint64_t, std::size_t> HeightLookup;
    std::unordered_map<std::uint64_t, std::size_t> HoleLookup;
    std::unordered_map<std::uint64_t, std::size_t> SplatLookup;

    bool IsEmpty() const noexcept {
        return HeightDeltas.empty() && HoleDeltas.empty() && SplatDeltas.empty();
    }

    std::uint32_t EstimatedBytes() const noexcept {
        return static_cast<std::uint32_t>(
            128u +
            HeightDeltas.size() * sizeof(HeightDeltaEntry) +
            HoleDeltas.size() * sizeof(HoleDeltaEntry) +
            SplatDeltas.size() * sizeof(SplatDeltaEntry));
    }

    void ExpandBounds(float minX, float minY, float minZ, float maxX, float maxY, float maxZ) noexcept;
    void RecordHeight(std::uint32_t x,
                      std::uint32_t z,
                      float oldH,
                      float newH,
                      std::uint8_t oldMask = 255u,
                      std::uint8_t newMask = 255u);
    void RecordHole(std::uint32_t qx, std::uint32_t qz, bool oldHole, bool newHole);
    void RecordSplat(std::uint32_t chunkIdx,
                     std::uint32_t px,
                     std::uint32_t py,
                     const std::uint8_t oldW[8],
                     const std::uint8_t newW[8],
                     std::uint8_t oldMask = 255u,
                     std::uint8_t newMask = 255u);
    void FinalizeCompact() noexcept;

    bool ApplyBefore(void* terrainComp) const noexcept;
    bool ApplyAfter(void* terrainComp) const noexcept;
};

struct TerrainBrushEngine {
    static bool LoadAlphaStamp(const Kite::SDK::AssetIOService* assetIO,
                               std::uint64_t owner,
                               const char* virtualPath,
                               AlphaStampBuffer& outStamp);

    // Applies a single brush dab in terrain local coordinates, mutating arrays via
    // C-ABI, recording deduplicated undo deltas, and syncing ONLY live render
    // previews (< 2 ms/dab). Physics & nav are deferred until EndStrokeCommit().
    static bool ApplyDab(void* terrainComp,
                         const TerrainBrushSettings& settings,
                         const AlphaStampBuffer* optionalStamp,
                         float localX,
                         float localZ,
                         float dt,
                         bool invert,
                         TerrainStrokeDelta& ioDelta);

    // Distance-spaced continuous stroke segment interpolation along (from -> to).
    static bool ApplyStrokeSegment(void* terrainComp,
                                   const TerrainBrushSettings& settings,
                                   const AlphaStampBuffer* optionalStamp,
                                   float fromLocalX,
                                   float fromLocalZ,
                                   float toLocalX,
                                   float toLocalZ,
                                   float dt,
                                   bool invert,
                                   TerrainStrokeDelta& ioDelta);

    // Mouse-up commit: updates Jolt HeightField/MeshShape & invalidates NavMesh bounds.
    static bool EndStrokeCommit(void* terrainComp, TerrainStrokeDelta& delta);
};

} // namespace KiteTerrainEditor
