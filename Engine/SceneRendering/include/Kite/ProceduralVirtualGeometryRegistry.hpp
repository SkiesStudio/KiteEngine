#pragma once

#include <Kite/Export.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/SceneExtension.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/StaticMeshlet.hpp>
#include <Kite/VirtualGeometryPage.hpp>

#include <glm/glm.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite {

    class RenderWorld;
    namespace RHI {
        class RHIMesh;
        class RHIMeshView;
        class RHITexture;
    }

    struct ProceduralVirtualGeometryStats {
        uint32_t ActiveTileCount = 0u;
        uint32_t NaniteTileCount = 0u;
        uint32_t PatchLODPreviewCount = 0u;
        uint32_t PendingAsyncBuildCount = 0u;
        uint64_t AtomicSwapCount = 0ull;
    };

    struct ProceduralVirtualGeometryTileKey {
        uint64_t OwnerId = 0ull;
        uint64_t TileId = 0ull;
        bool operator==(const ProceduralVirtualGeometryTileKey&) const = default;
    };

    struct ProceduralVirtualGeometryTileKeyHasher {
        size_t operator()(const ProceduralVirtualGeometryTileKey& k) const noexcept {
            size_t h = std::hash<uint64_t>{}(k.OwnerId);
            h ^= std::hash<uint64_t>{}(k.TileId) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
            return h;
        }
    };

    struct ResolvedVirtualGeometryTileOutput {
        uint64_t OwnerId = 0ull;
        uint64_t TileId = 0ull;
        int32_t TileX = 0;
        int32_t TileZ = 0;
        uint64_t ContentRevision = 0ull;
        uint64_t ProceduralAssetKey = 0ull;
        ExtensionVirtualGeometryTileMode Mode = ExtensionVirtualGeometryTileMode::PatchLODPreview;
        uint32_t Flags = 0u;
        glm::dvec3 WorldOriginD{0.0};
        glm::vec3 LocalBoundsMin{0.0f};
        glm::vec3 LocalBoundsMax{0.0f};
        int32_t QuantizeStepShift = kStaticClusterDAGDefaultQuantizeStepShift;
        std::string MaterialPath;
        std::string CookedVPAGVfsPath;
        std::shared_ptr<const StaticMeshletData> Meshlets;
        std::shared_ptr<const std::vector<uint8_t>> CBVHBlob;
        std::shared_ptr<const VirtualGeometryPageData> InMemoryVPAG;
        std::shared_ptr<RHI::RHIMesh> NativeMesh;
        std::shared_ptr<const RHI::RHIMeshView> NativeView;
        std::vector<ExtensionProceduralScalarOverride> ScalarOverrides;
        std::vector<ExtensionProceduralTextureBinding> TextureBindings;
    };

    class ProceduralVirtualGeometryRegistry {
    public:
        KITE_API static ProceduralVirtualGeometryRegistry& Get();

        /// Builds a border-locked terrain tile ClusterDAG + CBVH + VPAG with consistent integer quantization.
        KITE_API static bool BuildBorderLockedTerrainTileDAG(
            const KiteMeshSource& source,
            uint32_t gridWidth,
            uint32_t gridDepth,
            int32_t quantizeStepShift,
            StaticClusterDAGData& outDAG,
            VirtualGeometryPageData& outVPAG,
            std::vector<uint8_t>& outCBVHBlob,
            StaticMeshletData* outMeshlets = nullptr,
            std::string* outError = nullptr,
            const std::vector<uint8_t>* optionalLockedMask = nullptr);

        /// Builds a grid perimeter lock mask for a gridWidth x gridDepth heightfield mesh.
        KITE_API static std::vector<uint8_t> BuildPerimeterLockMask(uint32_t gridWidth, uint32_t gridDepth);

        /// Verifies that shared border vertices between adjacent quantized ClusterDAG tiles match without cracks.
        KITE_API static bool VerifyAdjacentTileBorderSeam(
            const StaticClusterDAGData& tileA,
            const glm::dvec3& originA,
            const StaticClusterDAGData& tileB,
            const glm::dvec3& originB,
            bool sharedAlongX,
            uint32_t& outMatchedBoundaryVerts,
            float& outMaxPositionDeltaMeters);

        /// Reconciles extracted extension tiles, drives async Patch-LOD <-> Nanite swaps, and outputs renderable tiles.
        KITE_API void SyncTiles(
            const std::vector<ExtensionVirtualGeometryTile>& extractedTiles,
            bool nativeReady,
            uint64_t deviceEpoch,
            std::vector<ResolvedVirtualGeometryTileOutput>& outTiles);

        /// Blocks until all queued background ClusterDAG/VPAG builds complete and merges ready payloads on next SyncTiles.
        KITE_API void FlushPendingAsyncBuildsForTest();

        KITE_API void ResetForTests();
        KITE_API ProceduralVirtualGeometryStats GetStats() const;

    private:
        ProceduralVirtualGeometryRegistry() = default;
        ~ProceduralVirtualGeometryRegistry() = default;
        ProceduralVirtualGeometryRegistry(const ProceduralVirtualGeometryRegistry&) = delete;
        ProceduralVirtualGeometryRegistry& operator=(const ProceduralVirtualGeometryRegistry&) = delete;

        struct AsyncCompletedPayload {
            ProceduralVirtualGeometryTileKey Key{};
            uint64_t ContentRevision = 0ull;
            bool Success = false;
            std::shared_ptr<const KiteMeshSource> MeshSource;
            std::shared_ptr<const StaticMeshletData> Meshlets;
            std::shared_ptr<const std::vector<uint8_t>> CBVHBlob;
            std::shared_ptr<const VirtualGeometryPageData> InMemoryVPAG;
            std::shared_ptr<const std::vector<ExtensionProceduralVertex>> SourceVertices;
            std::shared_ptr<const std::vector<uint32_t>> SourceIndices;
        };

        struct TileEntry {
            ProceduralVirtualGeometryTileKey Key{};
            int32_t TileX = 0;
            int32_t TileZ = 0;
            uint64_t LastSubmittedRevision = 0ull;
            uint64_t ActiveNaniteRevision = 0ull;
            uint64_t ActivePreviewRevision = 0ull;
            uint64_t InFlightAsyncRevision = 0ull;
            ExtensionVirtualGeometryTileMode RequestedMode = ExtensionVirtualGeometryTileMode::PatchLODPreview;
            ExtensionVirtualGeometryTileMode ActiveMode = ExtensionVirtualGeometryTileMode::PatchLODPreview;
            uint32_t Flags = 0u;
            glm::dvec3 WorldOriginD{0.0};
            glm::vec3 LocalBoundsMin{0.0f};
            glm::vec3 LocalBoundsMax{0.0f};
            int32_t QuantizeStepShift = kStaticClusterDAGDefaultQuantizeStepShift;
            std::string MaterialPath;
            std::string CookedVPAGVfsPath;
            std::shared_ptr<const KiteMeshSource> NaniteMeshSource;
            std::shared_ptr<const StaticMeshletData> NaniteMeshlets;
            std::shared_ptr<const std::vector<uint8_t>> NaniteCBVHBlob;
            std::shared_ptr<const VirtualGeometryPageData> NaniteVPAG;
            std::shared_ptr<RHI::RHIMesh> NaniteRHIMesh;
            std::shared_ptr<const RHI::RHIMeshView> NaniteRHIView;
            std::shared_ptr<RHI::RHIMesh> PreviewRHIMesh;
            std::shared_ptr<const RHI::RHIMeshView> PreviewRHIView;
            uint64_t MeshDeviceEpoch = 0ull;
            uint64_t LastSeenTick = 0ull;
            std::vector<ExtensionProceduralScalarOverride> ScalarOverrides;
            std::vector<ExtensionProceduralTextureBinding> TextureBindings;
        };

        struct AsyncSink {
            std::mutex Mutex;
            std::vector<AsyncCompletedPayload> Completed;
            std::atomic<uint32_t> InFlight{0u};
        };

        void DrainCompletedAsyncLocked(bool nativeReady, uint64_t deviceEpoch);
        void DispatchAsyncDAGBuildLocked(
            const ExtensionVirtualGeometryTile& tile,
            const std::shared_ptr<const std::vector<ExtensionProceduralVertex>>& verts,
            const std::shared_ptr<const std::vector<uint32_t>>& indices,
            const std::shared_ptr<const std::vector<uint8_t>>& lockedMask);

        mutable std::mutex m_Mutex;
        std::unordered_map<ProceduralVirtualGeometryTileKey, TileEntry, ProceduralVirtualGeometryTileKeyHasher> m_Tiles;
        std::shared_ptr<AsyncSink> m_AsyncSink = std::make_shared<AsyncSink>();
        uint64_t m_Tick = 0ull;
        uint64_t m_AtomicSwapCount = 0ull;
        uint64_t m_LastDeviceEpoch = 0ull;
    };

} // namespace Kite
