#pragma once

#include <Kite/AssetSerializer.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/Project.hpp>
#include <Kite/StaticMeshLOD.hpp>
#include <Kite/StaticMeshlet.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/VirtualGeometryPage.hpp>
#include <Kite/StaticRTFallbackProxy.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Kite {

    struct GeometryCookRequest {
        StaticMeshLODProfile LODProfile{};
        std::vector<StaticMeshMaterialRange> MaterialRanges;
        std::vector<uint8_t> LockedVertexMask;
        StaticMeshletProfile MeshletProfile{};
        StaticClusterDAGProfile ClusterDAGProfile{};
        VirtualGeometryPageProfile VPAGProfile{};
        StaticRTFallbackProxyProfile RTProxyProfile{};
        bool GenerateRTFallbackProxy = false;
    };

    struct GeometryCookResult {
        bool Success = false;
        uint32_t ProducerSchemaVersion = kStaticMeshLODSchemaVersion;
        uint32_t MeshOptimizerVersion = 0;
        StaticMeshLODChain LODChain;
        StaticMeshletData Meshlets;
        StaticClusterDAGData ClusterDAG;
        VirtualGeometryPageData VirtualGeometryPages;
        StaticRTFallbackProxyData RTFallbackProxy;
        std::string ErrorMessage;
        std::vector<std::string> Diagnostics;
    };

    // Shared offline/import derived-geometry builder backed by pinned ThirdParty/meshoptimizer.
    class GeometryCooker {
    public:
        static constexpr uint32_t ProducerSchemaVersion = kStaticMeshLODSchemaVersion;

        static uint32_t GetMeshOptimizerVersion();
        static const char* GetMeshOptimizerPinTag();

        static StaticMeshLODProfile MakeLODProfileForCookProfile(const ProjectCookProfileConfig& profile);
        static StaticClusterDAGProfile MakeFoliageClusterDAGProfile(bool preserveArea = true, float areaScale = 1.0f);

        static SHA256Digest ComputeStaticMeshProductKey(uint64_t canonicalUUID,
                                                        const std::string& normalizedPath,
                                                        const SHA256Digest& sourceContentHash,
                                                        const SHA256Digest& cookProfileHash,
                                                        const StaticMeshLODProfile& lodProfile,
                                                        bool generateLODs = true,
                                                        const StaticMeshletProfile& meshletProfile = {},
                                                        bool generateMeshlets = true,
                                                        const StaticClusterDAGProfile& clusterDAGProfile = {},
                                                        bool generateClusterDAG = true,
                                                        const VirtualGeometryPageProfile& vpagProfile = {},
                                                        bool generateVirtualGeometryPages = true);

        static GeometryCookResult BuildStaticMeshLODs(const KiteMeshSource& source,
                                                      const GeometryCookRequest& request = {});

        static StaticMeshletBuildResult BuildStaticMeshlets(const KiteMeshSource& source,
                                                            const GeometryCookRequest& request = {});

        static StaticClusterDAGBuildResult BuildStaticClusterDAG(const KiteMeshSource& source,
                                                                 const GeometryCookRequest& request = {});

        static VirtualGeometryPageBuildResult BuildVirtualGeometryPages(const StaticClusterDAGData& dag,
                                                                        const VirtualGeometryPageProfile& profile = {});

        static StaticRTFallbackProxyBuildResult BuildRTFallbackProxy(const KiteMeshSource& source,
                                                                     const GeometryCookRequest& request = {});

        static bool CookStaticMeshBinary(const KiteMeshSource& source,
                                         const SHA256Digest& productKey,
                                         const GeometryCookRequest& request,
                                         bool generateLODs,
                                         std::vector<uint8_t>& outBytes,
                                         std::string& outError,
                                         StaticMeshLODChain* outChain = nullptr,
                                         bool generateMeshlets = true,
                                         StaticMeshletData* outMeshlets = nullptr,
                                         bool generateClusterDAG = true,
                                         StaticClusterDAGData* outClusterDAG = nullptr,
                                         bool generateVirtualGeometryPages = true,
                                         VirtualGeometryPageData* outVirtualGeometryPages = nullptr,
                                         StaticRTFallbackProxyData* outRTFallbackProxy = nullptr);
    };

} // namespace Kite
