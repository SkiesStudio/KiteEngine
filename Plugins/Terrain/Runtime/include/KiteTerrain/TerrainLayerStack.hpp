#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace KiteTerrain {

struct NativeTerrain;

enum class TerrainEditLayerKind : std::uint8_t {
    Base = 0u,
    Sculpt = 1u,
    Stamp = 2u,
    Erosion = 3u,
    SplineCarve = 4u
};

enum class TerrainLayerBlendMode : std::uint8_t {
    Add = 0u,
    Max = 1u,
    Min = 2u,
    Alpha = 3u
};

enum TerrainLayerFlags : std::uint32_t {
    TerrainLayerFlag_None = 0u,
    TerrainLayerFlag_Visible = 1u << 0,
    TerrainLayerFlag_Solo = 1u << 1,
    TerrainLayerFlag_Locked = 1u << 2
};

struct TerrainChunkHeightTile {
    std::uint32_t ChunkIndex = 0u;
    std::vector<float> Values;
    std::vector<std::uint8_t> Masks; // Empty or ChunkSize*ChunkSize in [0..255]
};

struct TerrainChunkSplatTile {
    std::uint32_t ChunkIndex = 0u;
    std::vector<std::uint8_t> TargetWeights8; // SplatRes * SplatRes * 8
    std::vector<std::uint8_t> Mask;           // SplatRes * SplatRes in [0..255]
};

struct TerrainEditLayer {
    std::uint32_t LayerId = 0u;
    std::string Name = "Sculpt Layer";
    TerrainEditLayerKind Kind = TerrainEditLayerKind::Sculpt;
    TerrainLayerBlendMode BlendMode = TerrainLayerBlendMode::Add;
    float Opacity = 1.0f;
    std::uint32_t Flags = TerrainLayerFlag_Visible;
    std::uint64_t LinkedSplineUUID = 0u;
    float CarveEmbankmentWidth = 4.0f;
    std::int32_t CarveRoadLayerIndex = -1;
    float CarveHeightOffset = 0.0f;
    std::uint8_t CarveMode = 0u; // 0=Both, 1=RaiseOnly, 2=LowerOnly, 3=BridgeClearance, 4=RiverChannel
    std::int32_t CarveBankLayerIndex = -1;
    float CarveRiverDepth = 2.5f;
    float CarveRiverBankSlope = 3.0f;
    float CarveBridgeClearance = 6.0f;
    bool CarvePunchTunnelPortals = false;
    float CarveFoliageMargin = 1.0f;
    bool HasLastSplineTransform = false;
    std::array<float, 10> LastSplineTransform{};
    bool HasLastTerrainTransform = false;
    std::array<float, 10> LastTerrainTransform{};
    std::unordered_map<std::uint32_t, TerrainChunkHeightTile> HeightTiles;
    std::unordered_map<std::uint32_t, TerrainChunkSplatTile> SplatTiles;

    bool IsVisible() const noexcept { return (Flags & TerrainLayerFlag_Visible) != 0u; }
    bool IsSolo() const noexcept { return (Flags & TerrainLayerFlag_Solo) != 0u; }
    bool IsLocked() const noexcept { return (Flags & TerrainLayerFlag_Locked) != 0u; }
};

struct TerrainLayerStack {
    bool Initialized = false;
    std::uint32_t NextLayerId = 1u;
    std::uint32_t ActiveLayerId = 0u; // 0 = Base layer
    std::uint32_t EditBatchDepth = 0u;
    std::vector<float> BaseHeights;
    std::vector<std::vector<std::uint8_t>> BaseSplat0;
    std::vector<std::vector<std::uint8_t>> BaseSplat1;
    std::vector<TerrainEditLayer> EditLayers;
    std::vector<std::uint32_t> BatchDirtyChunks;

    void Clear() noexcept;
    void EnsureBaseCaptured(const NativeTerrain& terrain);
    void EnsureBaseSplatsCaptured(const NativeTerrain& terrain);

    void BeginEditBatch() noexcept;
    void MarkBatchChunkDirty(std::uint32_t chunkIdx);
    void MarkBatchVertexDirty(const NativeTerrain& terrain, std::uint32_t vx, std::uint32_t vz);
    bool IsInEditBatch() const noexcept { return EditBatchDepth > 0u; }
    bool EndEditBatch(NativeTerrain& terrain);

    std::uint32_t CreateLayer(const char* name,
                              TerrainEditLayerKind kind,
                              TerrainLayerBlendMode blendMode,
                              float opacity,
                              std::uint64_t linkedSplineUUID = 0u);
    bool RemoveLayer(std::uint32_t layerId);
    TerrainEditLayer* FindLayer(std::uint32_t layerId) noexcept;
    const TerrainEditLayer* FindLayer(std::uint32_t layerId) const noexcept;
    TerrainEditLayer* FindLayerBySpline(std::uint64_t splineUUID) noexcept;
    const TerrainEditLayer* FindLayerBySpline(std::uint64_t splineUUID) const noexcept;
    bool MoveLayerOrder(std::uint32_t layerId, std::size_t newIndex);

    bool ReadLayerHeightRaw(const NativeTerrain& terrain,
                            std::uint32_t layerId,
                            std::uint32_t vx,
                            std::uint32_t vz,
                            float& outValue,
                            std::uint8_t& outMask) const noexcept;
    bool ReadLayerSplatRaw(const NativeTerrain& terrain,
                           std::uint32_t layerId,
                           std::uint32_t chunkIdx,
                           std::uint32_t px,
                           std::uint32_t py,
                           std::uint8_t outWeights8[8],
                           std::uint8_t& outMask) const noexcept;

    bool WriteHeightDelta(NativeTerrain& terrain,
                          std::uint32_t layerId,
                          std::uint32_t vx,
                          std::uint32_t vz,
                          float value,
                          std::uint8_t mask = 255u);

    bool WriteSplatDelta(NativeTerrain& terrain,
                         std::uint32_t layerId,
                         std::uint32_t chunkIdx,
                         std::uint32_t px,
                         std::uint32_t py,
                         const std::uint8_t* targetWeights8,
                         std::uint8_t mask = 255u);

    std::vector<std::uint32_t> CollectLayerAffectedChunks(const NativeTerrain& terrain,
                                                          const TerrainEditLayer& layer) const;

    void RecompositeChunks(NativeTerrain& terrain, const std::vector<std::uint32_t>& chunkIndices) const;
    void RecompositeAll(NativeTerrain& terrain) const;
};

struct TerrainLayerStackSnapshot {
    TerrainLayerStack Stack;
    std::vector<std::uint8_t> ErosionFlowMask;
    std::vector<std::uint8_t> ErosionDepositionMask;

    std::uint32_t EstimatedBytes() const noexcept;
};

struct TerrainErosionUndoPair {
    TerrainLayerStackSnapshot Before;
    TerrainLayerStackSnapshot After;

    std::uint32_t EstimatedBytes() const noexcept;
};

} // namespace KiteTerrain
