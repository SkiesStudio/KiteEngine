#pragma once

#include <Axle/AssetSerializer.hpp>
#include <Axle/CryptoHash.hpp>
#include <Axle/Project.hpp>
#include <Axle/StaticMeshLOD.hpp>
#include <Axle/StaticMeshlet.hpp>
#include <Axle/StaticClusterDAG.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Axle {

    struct GeometryCookRequest {
        StaticMeshLODProfile LODProfile{};
        std::vector<StaticMeshMaterialRange> MaterialRanges;
        std::vector<uint8_t> LockedVertexMask;
        StaticMeshletProfile MeshletProfile{};
        StaticClusterDAGProfile ClusterDAGProfile{};
    };

    struct GeometryCookResult {
        bool Success = false;
        uint32_t ProducerSchemaVersion = kStaticMeshLODSchemaVersion;
        uint32_t MeshOptimizerVersion = 0;
        StaticMeshLODChain LODChain;
        StaticMeshletData Meshlets;
        StaticClusterDAGData ClusterDAG;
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

        static SHA256Digest ComputeStaticMeshProductKey(uint64_t canonicalUUID,
                                                        const std::string& normalizedPath,
                                                        const SHA256Digest& sourceContentHash,
                                                        const SHA256Digest& cookProfileHash,
                                                        const StaticMeshLODProfile& lodProfile,
                                                        bool generateLODs = true,
                                                        const StaticMeshletProfile& meshletProfile = {},
                                                        bool generateMeshlets = true,
                                                        const StaticClusterDAGProfile& clusterDAGProfile = {},
                                                        bool generateClusterDAG = true);

        static GeometryCookResult BuildStaticMeshLODs(const AxleMeshSource& source,
                                                      const GeometryCookRequest& request = {});

        static StaticMeshletBuildResult BuildStaticMeshlets(const AxleMeshSource& source,
                                                            const GeometryCookRequest& request = {});

        static StaticClusterDAGBuildResult BuildStaticClusterDAG(const AxleMeshSource& source,
                                                                 const GeometryCookRequest& request = {});

        static bool CookStaticMeshBinary(const AxleMeshSource& source,
                                         const SHA256Digest& productKey,
                                         const GeometryCookRequest& request,
                                         bool generateLODs,
                                         std::vector<uint8_t>& outBytes,
                                         std::string& outError,
                                         StaticMeshLODChain* outChain = nullptr,
                                         bool generateMeshlets = true,
                                         StaticMeshletData* outMeshlets = nullptr,
                                         bool generateClusterDAG = true,
                                         StaticClusterDAGData* outClusterDAG = nullptr);
    };

} // namespace Axle
