#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainMeshBuilder.hpp>
#include <array>
#include <cstdint>
#include <vector>

namespace KiteTerrain {

struct TerrainHlodSuperChunk {
    std::uint32_t SuperX = 0u;
    std::uint32_t SuperZ = 0u;
    std::array<float, 3> LocalBoundsMin{0.0f, 0.0f, 0.0f};
    std::array<float, 3> LocalBoundsMax{0.0f, 0.0f, 0.0f};
    std::vector<Kite::SDK::ProceduralVertexPOD> Vertices;
    std::vector<std::uint32_t> Indices;
    std::uint64_t RenderProxyId = 0u;
    std::uint16_t LastResidencyMask = 0xFFFFu;
    std::uint32_t ActiveTriangleCount = 0u;
    bool Visible = false;
};

class TerrainHlodSet {
public:
    static constexpr std::uint32_t kSuperChunkSpan = 4u;   // 4x4 chunks per HLOD superchunk
    static constexpr std::uint32_t kCoarseGridSide = 17u;  // 16x16 quads + perimeter skirts
    static constexpr std::uint32_t kSectionMagic = 0x484C4F44u; // 'DOLD' / 'HLOD'

    // FIPS-180-4 SHA-256 matching Kite::SHA256Hasher byte-for-byte.
    static std::array<std::uint8_t, 32> ComputeSha256Concat(const std::uint8_t* partA,
                                                            std::size_t sizeA,
                                                            const std::uint8_t* partB,
                                                            std::size_t sizeB) noexcept;

    void Clear() noexcept;

    bool BuildFromTerrain(const NativeTerrain& terrain,
                          const std::array<std::uint8_t, 32>& sourceLayrAndHeightHash);

    bool SerializeSection(std::vector<std::uint8_t>& outSectionBytes) const;
    bool DeserializeSection(const std::uint8_t* data, std::size_t size);

    void SyncVisibility(const Kite::SDK::ProceduralGeometryService* procGeo,
                        std::uint64_t owner,
                        const NativeTerrain& terrain,
                        std::uint32_t chunksX,
                        std::uint32_t chunksZ,
                        const std::vector<bool>& chunkResidentMask,
                        std::uint32_t& outVisibleCount);

    void DestroyHandles(const Kite::SDK::ProceduralGeometryService* procGeo,
                        std::uint64_t owner,
                        std::uint64_t sceneId) noexcept;

    const std::array<std::uint8_t, 32>& GetSourceHash() const noexcept { return m_SourceHash; }
    std::uint32_t SuperChunksX() const noexcept { return m_SuperChunksX; }
    std::uint32_t SuperChunksZ() const noexcept { return m_SuperChunksZ; }
    const std::vector<TerrainHlodSuperChunk>& GetSuperChunks() const noexcept { return m_SuperChunks; }

private:
    std::array<std::uint8_t, 32> m_SourceHash{};
    std::uint32_t m_SuperChunksX = 0u;
    std::uint32_t m_SuperChunksZ = 0u;
    std::vector<TerrainHlodSuperChunk> m_SuperChunks;
};

} // namespace KiteTerrain
