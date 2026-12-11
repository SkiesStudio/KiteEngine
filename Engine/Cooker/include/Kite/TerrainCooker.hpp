#pragma once

#include <Kite/CryptoHash.hpp>
#include <Kite/PhysicsShapeCooker.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/VirtualGeometryPage.hpp>

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    inline constexpr std::string_view kTerrainPluginPassiveSection = "KitePlugin_6b6974652e7465727261696e2f5465727261696e";

    struct CookedTerrainLayerInfo {
        std::string Name = "Layer";
        std::string AlbedoPath;
        std::string NormalPath;
        std::string ORMPath;
        std::string SurfaceTag = "Terrain";
        float TilingScale = 0.25f;
        float RoughnessScale = 1.0f;
        float MetallicScale = 0.0f;
        std::array<float, 3> GroundAlbedoRGB{ 0.5f, 0.5f, 0.5f };
        float SlopeMinDeg = 0.0f;
        float SlopeMaxDeg = 90.0f;
        float HeightMin = -10000.0f;
        float HeightMax = 10000.0f;
        // M51 Material 3.0 layer metadata (optional M51L KTDC section)
        std::string MaterialPath;
        std::string HeightPath;
        std::string DetailNormalPath;
        bool SyncFromMaterialAsset = false;
        float NormalStrength = 1.0f;
        float HeightScale = 0.04f;
        float DisplacementMagnitude = 0.0f;
        float DisplacementCenter = 0.5f;
        uint32_t ReliefMode = 0u;
    };

    struct ParsedPassiveTerrainV2 {
        bool IsLegacyV1 = false;
        uint32_t Width = 0;
        uint32_t Depth = 0;
        uint32_t ChunkSize = 33;
        uint32_t SplatResolutionPerChunk = 32;
        float Spacing = 1.0f;
        float Elevation = 0.0f;
        float MinHeight = 0.0f;
        float MaxHeight = 60.0f;
        float Friction = 0.85f;
        float Restitution = 0.05f;
        std::string SurfaceTag = "Terrain";
        std::string AssetPath;
        std::string DataPath;
        std::string MaterialPath;
        std::vector<CookedTerrainLayerInfo> Layers;
        bool EnableStreaming = false;
        float StreamInRadius = 192.0f;
        float StreamOutRadius = 256.0f;
        uint64_t StreamRamBudgetBytes = 64ull * 1024ull * 1024ull;
        uint64_t StreamVramBudgetBytes = 64ull * 1024ull * 1024ull;
        uint32_t StreamMaxConcurrentLoads = 4u;
        bool HasClipmapConfig = false;
        bool ClipmapEnabled = false;
        uint32_t ClipmapHeightFormat = 0u; // 0=R16_UNORM, 1=R32_FLOAT
        uint32_t ClipmapAtlasTileSize = 256u;
        uint32_t ClipmapAtlasTilesPerSide = 8u;
        uint32_t ClipmapRings = 8u;
        float ClipmapBaseCellMeters = 1.0f;
        float ClipmapRadiusMeters = 16384.0f;
        uint32_t DeformResolution = 1024u;
        float DeformGridMeters = 256.0f;
        float CollisionDeformThreshold = 0.15f;
        uint32_t MaxPhysicsPatchesPerStep = 4u;
        float RTProxyRadiusMeters = 128.0f;
    };

    struct ParsedTerrainChunkSplat {
        std::vector<uint8_t> Splat0RGBA;
        std::vector<uint8_t> Splat1RGBA;
    };

    struct ParsedTerrainKtdc {
        uint32_t Width = 0;
        uint32_t Depth = 0;
        uint32_t ChunkSize = 33;
        uint32_t ChunksX = 0;
        uint32_t ChunksZ = 0;
        uint32_t SplatResolutionPerChunk = 32;
        float Spacing = 1.0f;
        float Elevation = 0.0f;
        float MinHeight = 0.0f;
        float MaxHeight = 60.0f;
        float Friction = 0.85f;
        float Restitution = 0.05f;
        std::string SurfaceTag = "Terrain";
        std::string MaterialPath;
        std::vector<CookedTerrainLayerInfo> Layers;
        std::vector<float> Heights;
        std::vector<uint8_t> HoleQuads;
        std::vector<ParsedTerrainChunkSplat> Chunks;
        bool HasLayrSection = false;
        bool HasHlodSection = false;
        bool IsTerrV3 = false;
        bool HasCompactHeightPages = false;
        bool HasClipmapSection = false;
        bool ClipmapEnabled = false;
        uint32_t CompactHeightPageTileSize = 0u;
        uint32_t CompactHeightPageCount = 0u;
        uint64_t CompactHeightPagePayloadBytes = 0ull;
        float ClipmapBaseCellMeters = 1.0f;
        float ClipmapRadiusMeters = 16384.0f;
        float DeformGridMeters = 256.0f;
        uint32_t DeformResolution = 1024u;
        float CollisionDeformThreshold = 0.15f;
        uint32_t MaxPhysicsPatchesPerStep = 4u;
        float RTProxyRadiusMeters = 128.0f;
        SHA256Digest LayrAndHeightHash{};
        SHA256Digest EmbeddedHlodSourceHash{};
    };

    struct TerrainHlodCookResult {
        bool Success = false;
        std::string DerivedPath;
        SHA256Digest ProductKey{};
        SHA256Digest SourceLayrHash{};
        std::vector<uint8_t> CookedBytes;
        uint32_t SuperChunkCount = 0;
        std::string ErrorMessage;
    };

    struct TerrainPhysicsCookResult {
        bool Success = false;
        std::string DerivedPath;
        SHA256Digest ProductKey{};
        std::vector<uint8_t> CookedBytes;
        uint32_t JoltVersion = 0;
        uint32_t JoltFeatures = 0;
        uint32_t TriangleCount = 0;
        uint32_t MaterialSlotCount = 0;
        std::string ErrorMessage;
    };

    struct TerrainNaniteCookOptions {
        int32_t QuantizeStepShift = kStaticClusterDAGDefaultQuantizeStepShift;
        uint32_t TileChunkStride = 1u;
        uint32_t TargetPageBytes = kVirtualGeometryDefaultTargetPageBytes;
        uint32_t MaxPageBytes = kVirtualGeometryMaxPageBytes;
        bool CompressStreamingPages = true;
    };

    struct TerrainNaniteTileRecord {
        uint32_t TileX = 0u;
        uint32_t TileZ = 0u;
        std::string DerivedVfsPath;
        std::vector<uint8_t> CookedKitebinBytes;
        uint32_t PageCount = 0u;
        uint32_t RootPageCount = 0u;
        uint32_t StreamingPageCount = 0u;
        uint32_t ClusterCount = 0u;
        int32_t QuantizeStepShift = kStaticClusterDAGDefaultQuantizeStepShift;
        bool BorderLocked = true;
    };

    struct TerrainNaniteCookResult {
        bool Success = false;
        SHA256Digest ProductKey{};
        std::vector<TerrainNaniteTileRecord> Tiles;
        std::string ErrorMessage;
    };

    /**
     * @brief Headless Level-5 cooker utilities for .kiteterrain (KTDC TERR) and terrain-native-v2 payloads.
     */
    class TerrainCooker {
    public:
        static constexpr uint32_t ProducerSchemaVersion = 1;

        static bool HexDecode(std::string_view hex, std::string& out);
        static bool DecodeHexToken(std::string_view token, std::string& out);

        static bool ParsePassiveTerrainV2Payload(std::string_view payloadText, ParsedPassiveTerrainV2& out);

        static bool ParseKtdcTerrain(std::span<const uint8_t> bytes,
                                     ParsedTerrainKtdc& out,
                                     std::string* outError = nullptr);

        static bool InspectKtdcContainerValidity(std::span<const uint8_t> bytes,
                                                 bool& outHeaderValid,
                                                 std::string* outError = nullptr);

        static void BuildWalkableTriangles(const ParsedTerrainKtdc& terrain,
                                           std::vector<glm::vec3>& outVertices,
                                           std::vector<uint32_t>& outIndices,
                                           std::vector<uint32_t>* outPerTriSurfaceTagIds = nullptr,
                                           bool useNavSurfaceTagHash = false);

        static SHA256Digest ComputeTerrainPhysicsProductKey(uint64_t canonicalAssetUUID,
                                                            const std::string& normalizedDataPath,
                                                            const SHA256Digest& ktdcSourceHash,
                                                            const SHA256Digest& cookProfileHash);

        static bool CookTerrainPhysicsBinary(const ParsedTerrainKtdc& terrain,
                                             const SHA256Digest& productKey,
                                             TerrainPhysicsCookResult& outResult);

        static SHA256Digest ComputeTerrainHlodProductKey(uint64_t canonicalAssetUUID,
                                                         const std::string& normalizedDataPath,
                                                         const SHA256Digest& layrAndHeightHash,
                                                         const SHA256Digest& cookProfileHash);

        static bool CookTerrainHlodBinary(const ParsedTerrainKtdc& terrain,
                                          const SHA256Digest& productKey,
                                          TerrainHlodCookResult& outResult);

        static SHA256Digest ComputeTerrainNaniteProductKey(uint64_t canonicalAssetUUID,
                                                            const std::string& normalizedDataPath,
                                                            const SHA256Digest& layrAndHeightHash,
                                                            const SHA256Digest& cookProfileHash);

        static bool CookTerrainNaniteTiles(const ParsedTerrainKtdc& terrain,
                                           const SHA256Digest& productKey,
                                           const TerrainNaniteCookOptions& options,
                                           TerrainNaniteCookResult& outResult);
    };

} // namespace Kite
